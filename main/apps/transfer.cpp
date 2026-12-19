// 无线传书：设备在局域网里开一个网页（端口 80），电脑浏览器打开设备的地址，
// 把 EPUB / TXT 拖进网页就存进 SD 卡的 books 文件夹；网页上也能看书单、删书。
// 只在这个页面开着时运行：离开就关服务器，Wi-Fi 闲置 60 秒后照常自动关。
#include <M5Unified.hpp>
#include <cJSON.h>
#include <dirent.h>
#include <esp_heap_caps.h>
#include <esp_http_server.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <esp_vfs_fat.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "app.h"
#include "hal.h"
#include "net.h"
#include "transfer_page.h"
#include "ui.h"

namespace {
const char* TAG = "xfer";
constexpr const char* SD_ROOT = "/sdcard";
constexpr const char* BOOK_DIR = "/sdcard/books";
constexpr const char* CACHE_DIR = "/sdcard/books/.cache";
constexpr const char* TMP_PATH = "/sdcard/books/.upload.part";  // 点开头：书库扫描会跳过
constexpr size_t CHUNK = 32 * 1024;  // 攒满再写卡：一次写得越多越快（零碎小块写卡实测只有 530 KB/s）
constexpr size_t NAME_MAX_BYTES = 240;
constexpr uint64_t SPARE = 256 * 1024;  // 传完至少还留这么多空间
constexpr int RECENT = 4;

// 和 reader.cpp 的 fnv1a 一样：书的转换缓存、阅读进度都按文件名的这个哈希存
uint32_t fnv1a(const char* s)
{
    uint32_t h = 2166136261u;
    while (*s) {
        h ^= (uint8_t)*s++;
        h *= 16777619u;
    }
    return h;
}

// ---- 服务器任务和页面之间共享的状态 ----
enum Kind : uint8_t { GOT, REPLACED, DELETED, FAILED };
struct Event {
    char name[NAME_MAX_BYTES + 1];
    Kind kind;
};
struct State {
    bool active;  // 正在收一本
    char cur[NAME_MAX_BYTES + 1];
    uint32_t done, total;
    Event recent[RECENT];  // 最新的在前
    int n_recent;
    int count;  // 这次收到几本
    int ver;    // 变了页面就局刷
};
portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
State s_st = {};
httpd_handle_t s_server = nullptr;
volatile bool s_stopping = false;

int pctOf(uint32_t done, uint32_t total) { return total ? (int)((uint64_t)done * 100 / total) : 0; }

void stBegin(const char* name, uint32_t total)
{
    portENTER_CRITICAL(&s_mux);
    s_st.active = true;
    strlcpy(s_st.cur, name, sizeof(s_st.cur));
    s_st.done = 0;
    s_st.total = total;
    s_st.ver++;
    portEXIT_CRITICAL(&s_mux);
}

void stProgress(uint32_t done)
{
    portENTER_CRITICAL(&s_mux);
    if (pctOf(done, s_st.total) != pctOf(s_st.done, s_st.total)) s_st.ver++;
    s_st.done = done;
    portEXIT_CRITICAL(&s_mux);
}

void stEvent(const char* name, Kind kind)
{
    portENTER_CRITICAL(&s_mux);
    if (kind != DELETED) s_st.active = false;
    for (int i = RECENT - 1; i > 0; i--) s_st.recent[i] = s_st.recent[i - 1];
    strlcpy(s_st.recent[0].name, name, sizeof(s_st.recent[0].name));
    s_st.recent[0].kind = kind;
    s_st.n_recent = std::min(RECENT, s_st.n_recent + 1);
    bool again = false;  // 这次已经收过同名的（又传了一遍）不重复计数
    for (int i = 1; i < s_st.n_recent; i++)
        if (s_st.recent[i].kind != DELETED && s_st.recent[i].kind != FAILED && !strcmp(s_st.recent[i].name, name)) again = true;
    if ((kind == GOT || kind == REPLACED) && !again) s_st.count++;
    s_st.ver++;
    portEXIT_CRITICAL(&s_mux);
}

// ---- 请求处理（在服务器自己的任务里跑）----
int hexv(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void urlDecode(const char* in, char* out, size_t cap)
{
    size_t o = 0;
    for (size_t i = 0; in[i] && o + 1 < cap; i++) {
        char c = in[i];
        if (c == '%' && hexv(in[i + 1]) >= 0 && hexv(in[i + 2]) >= 0) {
            c = (char)(hexv(in[i + 1]) * 16 + hexv(in[i + 2]));
            i += 2;
        } else if (c == '+') {
            c = ' ';
        }
        out[o++] = c;
    }
    out[o] = 0;
}

bool bookName(const char* n)
{
    size_t len = strlen(n);
    if (n[0] == '.') return false;  // Mac 的 ._ 文件、我们自己的临时文件
    return (len >= 5 && !strcasecmp(n + len - 4, ".txt")) || (len >= 6 && !strcasecmp(n + len - 5, ".epub"));
}

// 从 ?name=… 取文件名：只要 .epub / .txt，不能带路径；FAT 不认的字符换成 _
bool queryName(httpd_req_t* req, char* name, size_t cap)
{
    size_t qlen = httpd_req_get_url_query_len(req);
    if (qlen == 0 || qlen > 1000) return false;
    char* q = (char*)malloc(qlen + 1);
    char* raw = (char*)malloc(qlen + 1);
    bool ok = q && raw && httpd_req_get_url_query_str(req, q, qlen + 1) == ESP_OK &&
              httpd_query_key_value(q, "name", raw, qlen + 1) == ESP_OK;
    if (ok) urlDecode(raw, name, cap);
    free(q);
    free(raw);
    if (!ok) return false;
    size_t len = strlen(name);
    if (len == 0 || len > NAME_MAX_BYTES) return false;
    for (char* p = name; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c == '/' || c == '\\') return false;
        if (strchr(":*?\"<>|", c)) *p = '_';
    }
    return bookName(name);
}

void dropCache(uint32_t h)
{
    char p[64];
    snprintf(p, sizeof(p), "%s/%08x.txt", CACHE_DIR, (unsigned)h);
    unlink(p);
    snprintf(p, sizeof(p), "%s/%08x.meta", CACHE_DIR, (unsigned)h);
    unlink(p);
    for (int lv = 0; lv < 8; lv++) {  // 每个字号一份分页索引
        snprintf(p, sizeof(p), "%s/%08x-%d.idx", CACHE_DIR, (unsigned)h, lv);
        unlink(p);
    }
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
    snprintf(buf, sizeof(buf), "{\"ok\":false,\"error\":\"%s\"}", msg);  // msg 都是下面写死的中文，不含引号
    return sendJson(req, status, buf);
}

esp_err_t hPage(httpd_req_t* req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, TRANSFER_PAGE, HTTPD_RESP_USE_STRLEN);
}

esp_err_t hNoIcon(httpd_req_t* req)
{
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, nullptr, 0);
}

esp_err_t hList(httpd_req_t* req)
{
    if (!hal::sd().mounted) return fail(req, "503 Service Unavailable", "Paper S3 没有读到 SD 卡");
    cJSON* root = cJSON_CreateObject();
    uint64_t total = 0, freeb = 0;
    esp_vfs_fat_info(SD_ROOT, &total, &freeb);
    cJSON_AddNumberToObject(root, "free", (double)freeb);
    cJSON_AddNumberToObject(root, "total", (double)total);
    cJSON* arr = cJSON_AddArrayToObject(root, "books");
    if (DIR* dir = opendir(BOOK_DIR)) {
        while (dirent* e = readdir(dir)) {
            if (!bookName(e->d_name)) continue;
            char path[300];
            snprintf(path, sizeof(path), "%s/%s", BOOK_DIR, e->d_name);
            struct stat st;
            if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
            char key[12];
            snprintf(key, sizeof(key), "bp%08x", (unsigned)fnv1a(e->d_name));
            cJSON* b = cJSON_CreateObject();
            cJSON_AddStringToObject(b, "name", e->d_name);
            cJSON_AddNumberToObject(b, "size", (double)st.st_size);
            cJSON_AddNumberToObject(b, "mtime", (double)st.st_mtime);
            cJSON_AddNumberToObject(b, "pct", hal::kvGetInt(key, -1));
            cJSON_AddItemToArray(arr, b);
        }
        closedir(dir);
    }
    char* out = cJSON_PrintUnformatted(root);
    esp_err_t r = sendJson(req, "200 OK", out ? out : "{}");
    cJSON_free(out);
    cJSON_Delete(root);
    return r;
}

esp_err_t hUpload(httpd_req_t* req)
{
    char name[NAME_MAX_BYTES + 8];
    if (!queryName(req, name, sizeof(name))) return fail(req, "400 Bad Request", "只收 EPUB 和 TXT 文件");
    if (!hal::sd().mounted) return fail(req, "503 Service Unavailable", "Paper S3 没有读到 SD 卡");
    size_t total = req->content_len;
    if (total == 0) return fail(req, "400 Bad Request", "文件是空的");
    uint64_t tb = 0, fb = 0;
    if (esp_vfs_fat_info(SD_ROOT, &tb, &fb) == ESP_OK && fb < total + SPARE)
        return fail(req, "507 Insufficient Storage", "SD 卡空间不够");

    mkdir(BOOK_DIR, 0775);
    FILE* f = fopen(TMP_PATH, "wb");
    // SD 卡驱动只对内部内存做整块 DMA，PSRAM 里的缓冲会被拆成一扇区一扇区写
    size_t cap = CHUNK;
    char* buf = (char*)heap_caps_malloc(cap, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!buf) {
        cap = 8 * 1024;
        buf = (char*)heap_caps_malloc(cap, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    }
    if (!buf) buf = (char*)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);  // 慢一些但能收
    if (!f || !buf) {
        if (f) fclose(f);
        free(buf);
        return fail(req, "500 Internal Server Error", "SD 卡写不进去");
    }
    ESP_LOGI(TAG, "开始收 %s（%u 字节）", name, (unsigned)total);
    stBegin(name, total);
    size_t done = 0, fill = 0;
    int timeouts = 0;
    int64_t t0 = esp_timer_get_time(), wus = 0;
    bool broken = false, wfail = false;
    while (done < total && !s_stopping) {
        int n = httpd_req_recv(req, buf + fill, std::min(cap - fill, total - done));
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 4) continue;
        if (n <= 0) {
            broken = true;
            break;
        }
        timeouts = 0;
        fill += n;
        done += n;
        if (fill == cap || done == total) {
            int64_t w0 = esp_timer_get_time();
            if (fwrite(buf, 1, fill, f) != fill) {
                wfail = true;
                break;
            }
            wus += esp_timer_get_time() - w0;
            fill = 0;
        }
        stProgress(done);
        net::keepAlive();
    }
    free(buf);
    if (fclose(f) != 0) wfail = true;
    if (done < total || wfail) {
        unlink(TMP_PATH);
        stEvent(name, FAILED);
        ESP_LOGW(TAG, "没收完 %s：%u / %u", name, (unsigned)done, (unsigned)total);
        if (broken || s_stopping) return ESP_FAIL;  // 连接已经断了，不用回话
        fail(req, "500 Internal Server Error", "SD 卡写不进去");
        return ESP_FAIL;
    }

    char path[300];
    snprintf(path, sizeof(path), "%s/%s", BOOK_DIR, name);
    struct stat st;
    bool replaced = stat(path, &st) == 0;
    if (replaced) unlink(path);
    dropCache(fnv1a(name));  // 同名换了新文件：旧的转换结果、分页索引作废（阅读进度保留）
    if (rename(TMP_PATH, path) != 0) {
        unlink(TMP_PATH);
        stEvent(name, FAILED);
        return fail(req, "500 Internal Server Error", "SD 卡写不进去");
    }
    stEvent(name, replaced ? REPLACED : GOT);
    ESP_LOGI(TAG, "收好了 %s：用时 %d ms，其中写卡 %d ms", name, (int)((esp_timer_get_time() - t0) / 1000), (int)(wus / 1000));
    return sendJson(req, "200 OK", replaced ? "{\"ok\":true,\"replaced\":true}" : "{\"ok\":true}");
}

esp_err_t hDelete(httpd_req_t* req)
{
    char name[NAME_MAX_BYTES + 8];
    if (!queryName(req, name, sizeof(name))) return fail(req, "400 Bad Request", "文件名不对");
    char path[300];
    snprintf(path, sizeof(path), "%s/%s", BOOK_DIR, name);
    if (unlink(path) != 0) return fail(req, "404 Not Found", "Paper S3 上没有这本书");
    uint32_t h = fnv1a(name);
    dropCache(h);
    char key[12];
    snprintf(key, sizeof(key), "bp%08x", (unsigned)h);
    hal::kvErase(key);
    snprintf(key, sizeof(key), "bo%08x", (unsigned)h);
    hal::kvErase(key);
    char last[128] = "";  // 「继续读」指着这本就清掉
    if (hal::kvGetBlob("bk_last", last, sizeof(last)) && !strcmp(last, name)) hal::kvErase("bk_last");
    stEvent(name, DELETED);
    ESP_LOGI(TAG, "删了 %s", name);
    return sendJson(req, "200 OK", "{\"ok\":true}");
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
        {"/api/books", HTTP_GET, hList, nullptr},
        {"/api/upload", HTTP_POST, hUpload, nullptr},
        {"/api/delete", HTTP_POST, hDelete, nullptr},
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
    ESP_LOGI(TAG, "网页服务已关");
}

// ---- 设备上的页面 ----
enum class View { NoSd, NoConfig, Connecting, Failed, ServerFail, Ready };
constexpr int STATUS_Y = 700, STATUS_B = 906;
constexpr int BTN_X = 150, BTN_Y = 520, BTN_W = 240, BTN_H = 64;

class Transfer : public App {
public:
    const char* name() const override { return "无线传书"; }

    void onEnter() override
    {
        portENTER_CRITICAL(&s_mux);
        s_st = {};
        portEXIT_CRITICAL(&s_mux);
        _server_failed = false;
        if (hal::sd().mounted) net::up();
        _view = current();
        strlcpy(_ip, net::ip(), sizeof(_ip));
        drawAll();
    }

    void onLeave() override { stopServer(); }

    bool onBack() override
    {
        appOpen(readApp());  // 回书库，重新扫一遍书
        return true;
    }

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
        if (_view != View::Ready) return;
        int ver;
        portENTER_CRITICAL(&s_mux);
        ver = s_st.ver;
        portEXIT_CRITICAL(&s_mux);
        uint32_t now = hal::now();
        if (ver != _drawn_ver && now - _drawn_at >= 1500) {
            ui::partBegin(epd_mode_t::epd_text);
            drawStatus();
            ui::partEnd();
        }
    }

private:
    View _view = View::Connecting;
    char _ip[16] = "";
    bool _server_failed = false;
    int _drawn_ver = -1;
    uint32_t _drawn_at = 0;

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
        ui::pageBegin();
        ui::header("无线传书");
        const int cx = ui::W / 2;
        switch (_view) {
            case View::NoSd:
                ui::text("没有读到 SD 卡", cx, 400, ui::Size::S32, ui::gray(4), ui::WHITE, top_center);
                ui::text("书要存进 SD 卡，插好后再来", cx, 460, ui::Size::S24, ui::gray(7), ui::WHITE, top_center);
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
            case View::Ready: drawReady(); break;
        }
        ui::pageEnd();
        _drawn_at = hal::now();
    }

    void drawReady()
    {
        const int cx = ui::W / 2;
        ui::text("在电脑浏览器的地址栏输入", cx, 196, ui::Size::S24, ui::gray(6), ui::WHITE, top_center);
        ui::number(_ip, cx, 238, 1.3f, ui::BLACK, ui::WHITE, top_center);
        ui::text("把 EPUB / TXT 拖进网页就行", cx, 322, ui::Size::S24, ui::DARK, ui::WHITE, top_center);
        char url[32];
        snprintf(url, sizeof(url), "http://%s/", _ip);
        ui::d().qrcode(url, cx - 100, 386, 200, 2);
        ui::text("手机扫码也能传", cx, 600, ui::Size::S16, ui::gray(7), ui::WHITE, top_center);
        ui::d().drawFastHLine(30, STATUS_Y - 24, ui::W - 60, ui::gray(12));
        drawStatus();
        ui::text("这页开着 Wi-Fi 不会关 · 传完点返回，书库里就有了", cx, 926, ui::Size::S16, ui::MID, ui::WHITE, top_center);
    }

    void drawStatus()
    {
        State st;
        portENTER_CRITICAL(&s_mux);
        st = s_st;
        portEXIT_CRITICAL(&s_mux);
        _drawn_ver = st.ver;
        _drawn_at = hal::now();

        auto& d = ui::d();
        d.fillRect(0, STATUS_Y - 4, ui::W, STATUS_B - STATUS_Y + 4, ui::WHITE);
        char buf[NAME_MAX_BYTES + 32];
        int y = STATUS_Y;
        if (st.active) {
            ui::text("正在接收", 30, y, ui::Size::S16, ui::gray(6));
            ui::text(ui::fit(st.cur, ui::Size::S24, 480, buf, sizeof(buf)), 30, y + 26, ui::Size::S24);
            int p = pctOf(st.done, st.total);
            d.fillRoundRect(30, y + 70, 380, 10, 5, ui::gray(12));
            d.fillRoundRect(30, y + 70, std::max(10, 380 * p / 100), 10, 5, ui::BLACK);
            snprintf(buf, sizeof(buf), "%d%%", p);
            ui::text(buf, 510, y + 64, ui::Size::S24, ui::BLACK, ui::WHITE, top_right);
            y += 106;
        } else if (st.n_recent == 0) {
            ui::text("等电脑传书过来", ui::W / 2, y + 30, ui::Size::S24, ui::gray(7), ui::WHITE, top_center);
            return;
        }
        if (st.n_recent == 0) return;
        snprintf(buf, sizeof(buf), "这次收到 %d 本", st.count);
        ui::text(buf, 30, y, ui::Size::S16, ui::gray(6));
        y += 28;
        int rows = std::min(st.n_recent, st.active ? 2 : RECENT);
        for (int i = 0; i < rows; i++) {
            const Event& e = st.recent[i];
            const char* tag = e.kind == GOT ? "收到" : e.kind == REPLACED ? "替换" : e.kind == DELETED ? "删掉" : "没传完";
            ui::text(tag, 30, y + 4, ui::Size::S16, e.kind == FAILED ? ui::BLACK : ui::gray(6));
            ui::text(ui::fit(e.name, ui::Size::S24, 400, buf, sizeof(buf)), 110, y, ui::Size::S24,
                     e.kind == DELETED ? ui::gray(7) : ui::BLACK);
            y += 40;
        }
    }
};
}  // namespace

App* transferApp()
{
    static Transfer app;
    return &app;
}
