// 锁屏壁纸（首页右下角的壁纸图标进）：设备在局域网开网页（端口 80），电脑浏览器打开设备地址，
// 拖一张图进去，浏览器里转成墨水屏风格（网页见 wallpaper_page.h）再传过来，存进 SD 卡。
// 壁纸文件：540×720（锁屏顶上 240 高留白放时间，壁纸只占下面），每像素 4 位（0 黑 … 15 白，
// 高 4 位是左边的像素），194400 字节，锁屏直接画。旧版 540×960 的文件大小对不上，当作没有壁纸。
// 只在这个页面开着时有服务：离开就关，Wi-Fi 闲置 60 秒后照常自动关。
#include <M5Unified.hpp>
#include <esp_heap_caps.h>
#include <esp_http_server.h>
#include <esp_log.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "app.h"
#include "hal.h"
#include "net.h"
#include "ui.h"
#include "wallpaper_page.h"

namespace {
const char* TAG = "wall";
constexpr const char* DIR_PATH = "/sdcard/.papers3";
constexpr const char* WALL_PATH = "/sdcard/.papers3/wall.g4";
constexpr const char* TMP_PATH = "/sdcard/.papers3/wall.part";
constexpr int WALL_W = 540, WALL_H = 720, ROW = WALL_W / 2;
constexpr size_t WALL_BYTES = (size_t)ROW * WALL_H;  // 194400

// Panel_EPD 在 quality 模式下写灰度时自己还会叠一层 4×4 Bayer：(v + b - 8) >> 4。
// 只有 v = 16L + 8 时，不管 b 是几都正好落在第 L 级，所以按这个值写，壁纸的抖动原样上屏。
inline lgfx::grayscale_t level(int l) { return lgfx::grayscale_t((uint8_t)(l * 16 + 8)); }

// ---- 服务器任务和页面之间共享的状态 ----
enum Kind : uint8_t { NONE, GOT, DELETED, FAILED };
portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
Kind s_last = NONE;
int s_ver = 0;  // 变了页面就重画
httpd_handle_t s_server = nullptr;
volatile bool s_stopping = false;

void stEvent(Kind k)
{
    portENTER_CRITICAL(&s_mux);
    s_last = k;
    s_ver++;
    portEXIT_CRITICAL(&s_mux);
}

esp_err_t sendJson(httpd_req_t* req, const char* status, const char* body)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, body);
}

esp_err_t fail(httpd_req_t* req, const char* status, const char* msg)
{
    char buf[160];
    snprintf(buf, sizeof(buf), "{\"ok\":false,\"error\":\"%s\"}", msg);  // msg 都是下面写死的中文
    return sendJson(req, status, buf);
}

esp_err_t hPage(httpd_req_t* req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, WALLPAPER_PAGE, HTTPD_RESP_USE_STRLEN);
}

esp_err_t hNoIcon(httpd_req_t* req)
{
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, nullptr, 0);
}

// 现在的壁纸原样发回去（网页上显示缩略图）
esp_err_t hGet(httpd_req_t* req)
{
    FILE* f = fopen(WALL_PATH, "rb");
    if (!f) return fail(req, "404 Not Found", "还没有壁纸");
    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    constexpr size_t N = 4096;
    char* buf = (char*)malloc(N);
    esp_err_t r = buf ? ESP_OK : ESP_FAIL;
    size_t n;
    while (r == ESP_OK && (n = fread(buf, 1, N, f)) > 0) r = httpd_resp_send_chunk(req, buf, n);
    fclose(f);
    free(buf);
    if (r == ESP_OK) r = httpd_resp_send_chunk(req, nullptr, 0);
    return r;
}

esp_err_t hUpload(httpd_req_t* req)
{
    if (!hal::sd().mounted) return fail(req, "503 Service Unavailable", "Paper S3 没有读到 SD 卡");
    if (req->content_len != WALL_BYTES) return fail(req, "400 Bad Request", "壁纸大小不对");
    mkdir(DIR_PATH, 0775);
    FILE* f = fopen(TMP_PATH, "wb");
    // SD 卡驱动只对内部内存做整块 DMA，PSRAM 里的缓冲会被拆成一扇区一扇区写
    size_t cap = 16 * 1024;
    char* buf = (char*)heap_caps_malloc(cap, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!buf) buf = (char*)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);  // 慢一些但能收
    if (!f || !buf) {
        if (f) fclose(f);
        free(buf);
        return fail(req, "500 Internal Server Error", "SD 卡写不进去");
    }
    size_t done = 0, fill = 0;
    int timeouts = 0;
    bool broken = false, wfail = false;
    while (done < WALL_BYTES && !s_stopping) {
        int n = httpd_req_recv(req, buf + fill, std::min(cap - fill, WALL_BYTES - done));
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 4) continue;
        if (n <= 0) {
            broken = true;
            break;
        }
        timeouts = 0;
        fill += n;
        done += n;
        if (fill == cap || done == WALL_BYTES) {
            if (fwrite(buf, 1, fill, f) != fill) {
                wfail = true;
                break;
            }
            fill = 0;
        }
        net::keepAlive();
    }
    free(buf);
    if (fclose(f) != 0) wfail = true;
    if (done < WALL_BYTES || wfail) {
        unlink(TMP_PATH);
        stEvent(FAILED);
        ESP_LOGW(TAG, "壁纸没收完：%u / %u", (unsigned)done, (unsigned)WALL_BYTES);
        if (broken || s_stopping) return ESP_FAIL;  // 连接已经断了，不用回话
        fail(req, "500 Internal Server Error", "SD 卡写不进去");
        return ESP_FAIL;
    }
    unlink(WALL_PATH);
    if (rename(TMP_PATH, WALL_PATH) != 0) {
        unlink(TMP_PATH);
        stEvent(FAILED);
        return fail(req, "500 Internal Server Error", "SD 卡写不进去");
    }
    stEvent(GOT);
    ESP_LOGI(TAG, "收到新壁纸");
    return sendJson(req, "200 OK", "{\"ok\":true}");
}

esp_err_t hDelete(httpd_req_t* req)
{
    bool had = unlink(WALL_PATH) == 0;
    if (had) stEvent(DELETED);
    return sendJson(req, "200 OK", had ? "{\"ok\":true}" : "{\"ok\":true,\"none\":true}");
}

bool startServer()
{
    if (s_server) return true;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 80;
    cfg.stack_size = 8192;
    cfg.max_open_sockets = 4;  // 给联网模块的 HTTP / UDP 留 socket
    cfg.lru_purge_enable = true;
    cfg.recv_wait_timeout = 10;
    cfg.send_wait_timeout = 10;
    s_stopping = false;
    if (httpd_start(&s_server, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "网页服务开不起来");
        s_server = nullptr;
        return false;
    }
    const httpd_uri_t uris[] = {
        {"/", HTTP_GET, hPage, nullptr},
        {"/favicon.ico", HTTP_GET, hNoIcon, nullptr},
        {"/api/wall", HTTP_GET, hGet, nullptr},
        {"/api/wall", HTTP_POST, hUpload, nullptr},
        {"/api/wall/delete", HTTP_POST, hDelete, nullptr},
    };
    for (const auto& u : uris) httpd_register_uri_handler(s_server, &u);
    ESP_LOGI(TAG, "网页服务已开：http://%s/", net::ip());
    return true;
}

void stopServer()
{
    if (!s_server) return;
    s_stopping = true;
    httpd_stop(s_server);
    s_server = nullptr;
}

// ---- 设备上的页面 ----
enum class View { NoSd, NoConfig, Connecting, Failed, ServerFail, Ready };
constexpr int BTN_X = 150, BTN_Y = 520, BTN_W = 240, BTN_H = 64;
constexpr int QR_X = 50, QR_Y = 390, QR = 200;
constexpr int TH_X = 310, TH_Y = 390, TH_W = WALL_W / 3, TH_H = WALL_H / 3;  // 缩略图 180×240

class Wallpaper : public App {
public:
    const char* name() const override { return "壁纸"; }

    void onEnter() override
    {
        portENTER_CRITICAL(&s_mux);
        s_last = NONE;
        _drawn_ver = s_ver;
        portEXIT_CRITICAL(&s_mux);
        _server_failed = false;
        if (hal::sd().mounted) net::up();
        _view = current();
        strlcpy(_ip, net::ip(), sizeof(_ip));
        drawAll();
    }

    void onLeave() override { stopServer(); }

    void onTouch(int x, int y) override
    {
        if (!ui::hit(x, y, BTN_X, BTN_Y, BTN_W, BTN_H)) return;
        if (_view == View::NoConfig) {
            hal::click();
            appOpen(wifiApp());
        } else if (_view == View::Failed || _view == View::ServerFail) {
            hal::click();
            _server_failed = false;
            net::up();
            refresh();
        }
    }

    void onLoop() override
    {
        net::keepAlive();
        if (net::link() == net::Link::Up && !s_server && !_server_failed && hal::sd().mounted)
            _server_failed = !startServer();
        refresh();
        int ver;
        portENTER_CRITICAL(&s_mux);
        ver = s_ver;
        portEXIT_CRITICAL(&s_mux);
        if (_view == View::Ready && ver != _drawn_ver) drawAll();  // 收到 / 删了壁纸：缩略图要换，整页重画
    }

private:
    View _view = View::Connecting;
    char _ip[16] = "";
    bool _server_failed = false;
    int _drawn_ver = 0;

    View current() const
    {
        if (!hal::sd().mounted) return View::NoSd;
        if (!net::configured()) return View::NoConfig;
        switch (net::link()) {
            case net::Link::Failed: return View::Failed;
            case net::Link::Up:
                if (_server_failed) return View::ServerFail;
                return s_server && net::ip()[0] ? View::Ready : View::Connecting;
            default: return View::Connecting;
        }
    }

    void refresh()
    {
        View v = current();
        const char* ip = net::ip();
        if (v == _view && (v != View::Ready || !strcmp(ip, _ip))) return;
        _view = v;
        strlcpy(_ip, ip, sizeof(_ip));
        drawAll();
    }

    void drawAll()
    {
        Kind last;
        portENTER_CRITICAL(&s_mux);
        last = s_last;
        _drawn_ver = s_ver;
        portEXIT_CRITICAL(&s_mux);

        ui::pageBegin();
        ui::header("壁纸");
        const int cx = ui::W / 2;
        switch (_view) {
            case View::NoSd:
                ui::text("没有读到 SD 卡", cx, 400, ui::Size::S32, ui::gray(4), ui::WHITE, top_center);
                ui::text("壁纸要存进 SD 卡，插好后再来", cx, 460, ui::Size::S24, ui::gray(7), ui::WHITE, top_center);
                break;
            case View::NoConfig:
                ui::text("还没连过 Wi-Fi", cx, 400, ui::Size::S32, ui::gray(4), ui::WHITE, top_center);
                ui::text("Paper S3 和电脑要在同一个 Wi-Fi 里", cx, 460, ui::Size::S24, ui::gray(7), ui::WHITE, top_center);
                ui::button(BTN_X, BTN_Y, BTN_W, BTN_H, "去连 Wi-Fi", true, ui::Size::S24);
                break;
            case View::Connecting: {
                char buf[96], line[96];
                snprintf(buf, sizeof(buf), "网络：%s", net::ssid());
                ui::text("正在连 Wi-Fi…", cx, 400, ui::Size::S32, ui::gray(4), ui::WHITE, top_center);
                ui::text(ui::fit(buf, ui::Size::S24, 460, line, sizeof(line)), cx, 460, ui::Size::S24, ui::gray(7), ui::WHITE,
                         top_center);
                break;
            }
            case View::Failed:
                ui::text("连不上 Wi-Fi", cx, 400, ui::Size::S32, ui::gray(4), ui::WHITE, top_center);
                ui::text(net::failText(), cx, 460, ui::Size::S24, ui::gray(7), ui::WHITE, top_center);
                ui::button(BTN_X, BTN_Y, BTN_W, BTN_H, "再试一次", true, ui::Size::S24);
                break;
            case View::ServerFail:
                ui::text("网页服务开不起来", cx, 400, ui::Size::S32, ui::gray(4), ui::WHITE, top_center);
                ui::text("退出这页再进来试试", cx, 460, ui::Size::S24, ui::gray(7), ui::WHITE, top_center);
                ui::button(BTN_X, BTN_Y, BTN_W, BTN_H, "再试一次", true, ui::Size::S24);
                break;
            case View::Ready: drawReady(last); break;
        }
        ui::pageEnd();
    }

    void drawReady(Kind last)
    {
        auto& d = ui::d();
        const int cx = ui::W / 2;
        ui::text("在电脑浏览器的地址栏输入", cx, 196, ui::Size::S24, ui::gray(6), ui::WHITE, top_center);
        ui::number(_ip, cx, 238, 1.3f, ui::BLACK, ui::WHITE, top_center);
        ui::text("拖一张图进网页，调好再传过来", cx, 322, ui::Size::S24, ui::DARK, ui::WHITE, top_center);

        char url[32];
        snprintf(url, sizeof(url), "http://%s/", _ip);
        d.qrcode(url, QR_X, QR_Y, QR, 2);
        ui::text("手机扫码也能打开", QR_X + QR / 2, QR_Y + QR + 14, ui::Size::S16, ui::gray(7), ui::WHITE, top_center);

        ui::frame(TH_X - 3, TH_Y - 3, TH_W + 6, TH_H + 6, 0, 2, ui::BLACK);
        if (!wallpaperDraw(TH_X, TH_Y, 3)) {
            d.fillRect(TH_X, TH_Y, TH_W, TH_H, ui::gray(14));
            ui::text("还没有", TH_X + TH_W / 2, TH_Y + TH_H / 2, ui::Size::S24, ui::gray(6), ui::gray(14), middle_center);
        }
        ui::text("现在的壁纸", TH_X + TH_W / 2, TH_Y + TH_H + 14, ui::Size::S16, ui::gray(7), ui::WHITE, top_center);

        const char* st = last == GOT       ? "收到新壁纸，点首页右上角的锁看看"
                         : last == DELETED ? "壁纸删了，锁屏换回默认样子"
                         : last == FAILED  ? "上一张没传完，再传一次"
                                           : nullptr;
        if (st) ui::text(st, cx, 780, ui::Size::S24, last == FAILED ? ui::BLACK : ui::DARK, ui::WHITE, top_center);
        ui::text("这页开着 Wi-Fi 不会关 · 传完点返回", cx, 926, ui::Size::S16, ui::MID, ui::WHITE, top_center);
    }
};
}  // namespace

bool wallpaperDraw(int x0, int y0, int div)
{
    FILE* f = fopen(WALL_PATH, "rb");
    if (!f) return false;
    struct stat st;
    if (fstat(fileno(f), &st) != 0 || st.st_size != (off_t)WALL_BYTES) {
        fclose(f);
        return false;
    }
    const int band = div == 1 ? 16 : div;  // 一次读几行（720 能被 16、3 整除）
    const int ow = WALL_W / div;
    uint8_t* in = (uint8_t*)malloc(ROW * band);
    auto* px = (lgfx::grayscale_t*)malloc(sizeof(lgfx::grayscale_t) * ow * (div == 1 ? band : 1));
    bool ok = in && px;
    for (int y = 0; ok && y < WALL_H; y += band) {
        if (fread(in, 1, ROW * band, f) != (size_t)(ROW * band)) {
            ok = false;
            break;
        }
        if (div == 1) {
            for (int i = 0; i < ROW * band; i++) {
                px[2 * i] = level(in[i] >> 4);
                px[2 * i + 1] = level(in[i] & 15);
            }
            ui::d().pushImage(x0, y0 + y, WALL_W, band, px);
        } else {  // 缩小：每 div×div 个像素取平均
            for (int ox = 0; ox < ow; ox++) {
                int sum = 0;
                for (int r = 0; r < div; r++)
                    for (int c = 0; c < div; c++) {
                        int x = ox * div + c;
                        uint8_t b = in[r * ROW + x / 2];
                        sum += (x & 1) ? (b & 15) : (b >> 4);
                    }
                px[ox] = level((sum + div * div / 2) / (div * div));
            }
            ui::d().pushImage(x0, y0 + y / div, ow, 1, px);
        }
    }
    free(in);
    free(px);
    fclose(f);
    return ok;
}

App* wallpaperApp()
{
    static Wallpaper app;
    return &app;
}
