// Token 用量：从 Mac 小服务同步本机 Claude Code / Codex 日志的汇总（和 AI Passport 同一个接口 /v1/token）。
// 今天 / 本周 / 本月的总量（点上面切换）、两边占比、Claude Code 5 小时额度窗口、近 7 天柱状图。
// 数字写法和 Passport 一致（1.84M、71.2M、1,351M）。结果存一份到 SD 卡，开机没联网也能先看上次的。
#include <M5Unified.hpp>
#include <cJSON.h>
#include <sys/stat.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>

#include "app.h"
#include "hal.h"
#include "net.h"
#include "synced.h"
#include "ui.h"

namespace {

using synced::dayStart;

constexpr int VIEWS = 3, DAYS = 7;
const char* const VIEW_NAME[VIEWS] = {"今天", "本周", "本月"};
constexpr int WINDOW_S = 5 * 3600;  // Claude Code 额度窗口

struct View {
    uint64_t total, claude, codex;
    double cost;  // 美元；小服务没有价格文件时 < 0
};

struct Usage {
    View views[VIEWS];
    uint64_t days[DAYS];  // 近 7 天，最后一个是今天
    int today_wday;       // 0 = 周日
    bool has_window;
    int left_s;  // 拉数据那一刻窗口还剩几秒
    float frac;  // 窗口已过去的比例
};

struct {
    Usage u;
    time_t synced = 0;  // 收到 / 存盘的时间（窗口倒计时从这里算）
    bool loaded = false, tried_disk = false;
    int err = 0;
    char bridge_err[24] = "";
    int version = 0;
} D;

net::Req s_req;
const char* const CACHE_DIR = "/sdcard/.papers3";
const char* const CACHE = "/sdcard/.papers3/token.json";
constexpr int REFRESH_S = 60;   // 进页面时，数据比这旧就重新同步
constexpr int AUTO_S = 5 * 60;  // 一直开着页面时，多久自动同步一次

uint64_t u64(const cJSON* f) { return cJSON_IsNumber(f) && f->valuedouble > 0 ? (uint64_t)f->valuedouble : 0; }

bool parse(const char* json, time_t received)
{
    cJSON* j = cJSON_Parse(json);
    if (!j) return false;
    const cJSON* e = cJSON_GetObjectItem(j, "error");
    const cJSON* views = cJSON_GetObjectItem(j, "views");
    const cJSON* days = cJSON_GetObjectItem(j, "days");
    if (cJSON_IsString(e) || !cJSON_IsArray(views) || cJSON_GetArraySize(views) < VIEWS || !cJSON_IsArray(days)) {
        strlcpy(D.bridge_err, cJSON_IsString(e) ? e->valuestring : "", sizeof(D.bridge_err));
        cJSON_Delete(j);
        return false;
    }
    Usage u = {};
    for (int i = 0; i < VIEWS; i++) {
        const cJSON* v = cJSON_GetArrayItem(views, i);
        u.views[i].total = u64(cJSON_GetObjectItem(v, "total"));
        u.views[i].claude = u64(cJSON_GetObjectItem(v, "claude"));
        u.views[i].codex = u64(cJSON_GetObjectItem(v, "codex"));
        const cJSON* c = cJSON_GetObjectItem(v, "cost");
        u.views[i].cost = cJSON_IsNumber(c) ? c->valuedouble : -1;
    }
    int n = std::min(cJSON_GetArraySize(days), DAYS);
    for (int i = 0; i < n; i++) u.days[DAYS - n + i] = u64(cJSON_GetArrayItem(days, cJSON_GetArraySize(days) - n + i));
    const cJSON* f = cJSON_GetObjectItem(j, "today_wday");
    u.today_wday = cJSON_IsNumber(f) ? ((int)f->valuedouble % 7 + 7) % 7 : 0;
    const cJSON* w = cJSON_GetObjectItem(j, "window");
    if (cJSON_IsObject(w)) {
        u.has_window = true;
        u.left_s = cJSON_IsNumber(f = cJSON_GetObjectItem(w, "left_s")) ? (int)f->valuedouble : 0;
        u.frac = cJSON_IsNumber(f = cJSON_GetObjectItem(w, "frac")) ? (float)f->valuedouble : 0;
    }
    D.u = u;
    D.synced = received;
    D.loaded = true;
    D.bridge_err[0] = 0;
    cJSON_Delete(j);
    return true;
}

void saveDisk(const std::string& s)
{
    if (!hal::sd().mounted) return;
    mkdir(CACHE_DIR, 0775);
    FILE* f = fopen(CACHE, "w");
    if (!f) return;
    fwrite(s.data(), 1, s.size(), f);
    fclose(f);
}

void loadDisk()
{
    if (D.loaded || D.tried_disk) return;
    D.tried_disk = true;
    if (!hal::sd().mounted) return;
    struct stat st;
    if (stat(CACHE, &st) != 0 || st.st_size > 8 * 1024) return;
    FILE* f = fopen(CACHE, "r");
    if (!f) return;
    std::string s(st.st_size, '\0');
    s.resize(fread(&s[0], 1, s.size(), f));
    fclose(f);
    parse(s.c_str(), st.st_mtime);
}

// ---------- 数字写法（照 AI Passport 的 token_logic.c） ----------
void group(uint64_t n, char* buf, int len)  // 1351 → "1,351"
{
    char d[24];
    int nd = snprintf(d, sizeof(d), "%llu", (unsigned long long)n), out = 0;
    for (int i = 0; i < nd && out + 1 < len; i++) {
        buf[out++] = d[i];
        int left = nd - 1 - i;
        if (left > 0 && left % 3 == 0 && out + 1 < len) buf[out++] = ',';
    }
    buf[out] = 0;
}

const char* fmt(uint64_t n, char* buf, int len)  // 999 / 1.84K / 71.2M / 351M / 1,351M
{
    if (n < 1000) {
        snprintf(buf, len, "%u", (unsigned)n);
        return buf;
    }
    static const struct {
        uint64_t unit;
        char sfx;
    } U[] = {{1000u, 'K'}, {1000000u, 'M'}};
    for (auto& x : U) {
        uint64_t h = (n * 100 + x.unit / 2) / x.unit;
        if (h < 1000) {
            snprintf(buf, len, "%u.%02u%c", (unsigned)(h / 100), (unsigned)(h % 100), x.sfx);
            return buf;
        }
        uint64_t t = (n * 10 + x.unit / 2) / x.unit;
        if (t < 1000) {
            snprintf(buf, len, "%u.%u%c", (unsigned)(t / 10), (unsigned)(t % 10), x.sfx);
            return buf;
        }
        uint64_t w = (n + x.unit / 2) / x.unit;
        if (w < 1000) {
            snprintf(buf, len, "%u%c", (unsigned)w, x.sfx);
            return buf;
        }
    }
    group((n + 500000u) / 1000000u, buf, len - 1);
    strlcat(buf, "M", len);
    return buf;
}

const char* fmtCost(double usd, char* buf, int len)  // $4.12 / $123.4 / $12,345
{
    uint64_t cents = (uint64_t)(std::max(0.0, usd) * 100 + 0.5);
    if (cents < 10000u) snprintf(buf, len, "$%u.%02u", (unsigned)(cents / 100), (unsigned)(cents % 100));
    else if ((cents + 5) / 10 < 10000u)
        snprintf(buf, len, "$%u.%u", (unsigned)((cents + 5) / 100), (unsigned)((cents + 5) / 10 % 10));
    else {
        buf[0] = '$';
        group((cents + 50) / 100, buf + 1, len - 1);
    }
    return buf;
}

// 窗口倒计时：拉数据时还剩 left_s 秒，按收到后过去的时间往下扣
int windowLeft(time_t now) { return D.u.has_window ? D.u.left_s - (int)(now - D.synced) : 0; }

// ---------- 页面 ----------
constexpr int TAB_Y = 176, TAB_W = 148, TAB_H = 60, NUM_Y = 268, SRC_Y = 410, WIN_Y = 540, DAYS_Y = 650;
constexpr int BAR_X = 32, BAR_W = ui::W - 64;
constexpr int CHART_BOTTOM = 860, CHART_H = 150;

int s_view = 0;  // 离开再进来还停在上次看的那一档

class TokenApp : public App {
public:
    const char* name() const override { return "Token"; }

    void onEnter() override
    {
        loadDisk();
        _partials = 0;
        _seen = D.version;
        _last_try = 0;
        _min = time(nullptr) / 60;
        if (net::configured() && (!D.loaded || time(nullptr) - D.synced > REFRESH_S)) sync();
        render(true);
    }

    void onTouch(int x, int y) override
    {
        if (_btn_wifi >= 0 && ui::hit(x, y, 32, _btn_wifi, synced::BTN_W, synced::BTN_H)) {
            hal::click();
            appOpen(wifiApp());
            return;
        }
        if (ui::hit(x, y, 300, 0, 240, 86)) {  // 右上角：立刻同步
            if (net::configured() && !s_req.busy()) {
                hal::click();
                sync();
                render(false);
            }
            return;
        }
        if (!D.loaded) return;
        for (int i = 0; i < VIEWS; i++) {
            if (!ui::hit(x, y, 32 + i * (TAB_W + 16), TAB_Y - 10, TAB_W, TAB_H + 20)) continue;
            if (i != s_view) {
                hal::click();
                s_view = i;
                render(false);
            }
            return;
        }
    }

    void onLoop() override
    {
        tokenPoll();
        time_t now = time(nullptr);
        if (D.version != _seen) {
            _seen = D.version;
            render(false);
        } else if (now / 60 != _min && D.loaded && D.u.has_window && windowLeft(now) > -60) {
            // 每分钟只局刷额度窗口那一块（倒计时）
            ui::partBegin(epd_mode_t::epd_text);
            ui::d().fillRect(0, WIN_Y - 8, ui::W, DAYS_Y - WIN_Y - 8, ui::WHITE);
            drawWindow(now);
            ui::partEnd();
        }
        _min = now / 60;
        if (net::configured() && !s_req.busy() && now - std::max(D.synced, _last_try) > AUTO_S) {
            sync();
            render(false);
        }
    }

private:
    int _partials = 0, _seen = 0, _btn_wifi = -1;
    time_t _last_try = 0, _min = 0;

    void sync()
    {
        _last_try = time(nullptr);
        tokenSync();
    }

    void render(bool full)
    {
        if (full || ++_partials >= 6) {
            _partials = 0;
            ui::pageBegin();
        } else {
            ui::partBegin(epd_mode_t::epd_text);
            ui::d().fillScreen(ui::WHITE);
        }
        draw();
        if (_partials == 0) ui::pageEnd();
        else ui::partEnd();
    }

    void draw()
    {
        _btn_wifi = -1;
        ui::backButton();
        char buf[64];
        const char* st = synced::status(s_req.busy(), D.err, D.synced, buf, sizeof(buf));
        ui::text(st, ui::W - 32, 44, ui::Size::S16, D.err ? ui::BLACK : ui::gray(7), ui::WHITE, top_right);
        ui::text("Token 用量", 32, 100, ui::Size::S48, ui::BLACK);

        if (!D.loaded) {
            if (D.err) _btn_wifi = synced::drawProblem(32, 230, ui::W - 64, D.err, D.bridge_err, "Token 用量");
            else if (!net::configured())
                _btn_wifi = synced::drawProblem(32, 230, ui::W - 64, net::E_NO_CONFIG, "", "Token 用量");
            else {
                ui::text("正在从 Mac 同步…", 32, 230, ui::Size::S32, ui::DARK);
                ui::text("第一次要读完用量日志，可能要十几秒", 32, 286, ui::Size::S24, ui::MID);
            }
            return;
        }

        for (int i = 0; i < VIEWS; i++)
            ui::button(32 + i * (TAB_W + 16), TAB_Y, TAB_W, TAB_H, VIEW_NAME[i], i == s_view);
        drawTotal();
        drawSource();
        drawWindow(time(nullptr));
        drawDays();

        if (D.err) {  // 有旧数据但这次没同步上
            char title[64], hint[160], line[112];
            synced::problem(D.err, D.bridge_err, "Token 用量", title, sizeof(title), hint, sizeof(hint));
            snprintf(line, sizeof(line), "%s（显示的是上次的）", title);
            ui::text(line, ui::W / 2, 918, ui::Size::S16, ui::BLACK, ui::WHITE, middle_center);
        } else {
            ui::text("点上面切换今天 / 本周 / 本月", ui::W / 2, 918, ui::Size::S16, ui::gray(7), ui::WHITE,
                     middle_center);
        }
    }

    void drawTotal()
    {
        const View& v = D.u.views[s_view];
        char num[24], buf[48];
        fmt(v.total, num, sizeof(num));
        ui::number(num, 28, NUM_Y, 2.2f);
        int w = ui::d().textWidth(num);  // number() 刚设好字体和缩放
        ui::text("tokens", 28 + w + 14, NUM_Y + 54, ui::Size::S24, ui::DARK);
        if (v.cost >= 0) {
            char cost[24];
            snprintf(buf, sizeof(buf), "估算费用 %s", fmtCost(v.cost, cost, sizeof(cost)));
            ui::text(buf, 32, NUM_Y + 88, ui::Size::S24, ui::DARK);
        }
    }

    void drawSource()
    {
        const View& v = D.u.views[s_view];
        char num[24], buf[48];
        ui::text("来源", 32, SRC_Y, ui::Size::S16, ui::gray(7));
        int y = SRC_Y + 26;
        uint64_t parts = v.claude + v.codex;
        ui::d().fillRoundRect(BAR_X, y, BAR_W, 24, 6, ui::gray(13));
        if (parts) {
            int wc = (int)((v.claude * BAR_W + parts / 2) / parts);
            if (wc < BAR_W) ui::d().fillRoundRect(BAR_X, y, BAR_W, 24, 6, ui::gray(9));
            if (wc > 0) {
                ui::d().fillRoundRect(BAR_X, y, std::max(wc, 12), 24, 6, ui::BLACK);
                if (wc < BAR_W) ui::d().fillRect(BAR_X + wc, y, 2, 24, ui::WHITE);  // 两段之间留一道白缝
            }
        }
        y += 40;
        ui::d().fillRect(32, y + 4, 16, 16, ui::BLACK);
        snprintf(buf, sizeof(buf), "Claude Code %s", fmt(v.claude, num, sizeof(num)));
        ui::text(buf, 58, y, ui::Size::S24, ui::BLACK);
        ui::d().fillRect(300, y + 4, 16, 16, ui::gray(9));
        snprintf(buf, sizeof(buf), "Codex %s", fmt(v.codex, num, sizeof(num)));
        ui::text(buf, 326, y, ui::Size::S24, ui::BLACK);
    }

    void drawWindow(time_t now)
    {
        char buf[48];
        ui::text("Claude Code 5 小时额度窗口", 32, WIN_Y, ui::Size::S16, ui::gray(7));
        int left = windowLeft(now);
        int y = WIN_Y + 32;
        ui::frame(BAR_X, y, BAR_W, 18, 9, 2, ui::BLACK);
        if (left <= 0) {
            ui::text("未开始", ui::W - 32, WIN_Y - 6, ui::Size::S24, ui::MID, ui::WHITE, top_right);
            ui::text("下次用 Claude Code 时从整点开始算", 32, y + 28, ui::Size::S16, ui::gray(8));
            return;
        }
        snprintf(buf, sizeof(buf), "剩 %d:%02d", left / 3600, left % 3600 / 60);
        ui::text(buf, ui::W - 32, WIN_Y - 6, ui::Size::S24, ui::BLACK, ui::WHITE, top_right);
        float frac = std::min(1.f, std::max(0.f, 1.f - left / (float)WINDOW_S));
        int fw = (int)(BAR_W * frac + 0.5f);
        if (fw > 4) ui::d().fillRoundRect(BAR_X, y, fw, 18, 9, ui::BLACK);
        time_t reset = now + left;
        tm r;
        localtime_r(&reset, &r);
        snprintf(buf, sizeof(buf), "%02d:%02d 重置", r.tm_hour, r.tm_min);
        ui::text(buf, ui::W - 32, y + 28, ui::Size::S16, ui::gray(7), ui::WHITE, top_right);
    }

    void drawDays()
    {
        char num[24], buf[16];
        ui::text("最近 7 天", 32, DAYS_Y, ui::Size::S16, ui::gray(7));
        uint64_t mx = 0;
        for (auto d : D.u.days) mx = std::max(mx, d);
        bool stale = dayStart(D.synced) != dayStart(time(nullptr));  // 缓存不是今天的：最后一根不叫「今天」
        constexpr int STEP = (ui::W - 64) / DAYS, BW = 40;
        for (int i = 0; i < DAYS; i++) {
            int cx = 32 + STEP * i + STEP / 2;
            bool today = i == DAYS - 1;
            uint64_t v = D.u.days[i];
            int h = mx ? (int)((v * CHART_H * 2 + mx) / (2 * mx)) : 0;
            if (v && h < 3) h = 3;
            if (h) ui::d().fillRoundRect(cx - BW / 2, CHART_BOTTOM - h, BW, h + 4, 6, today ? ui::BLACK : ui::gray(10));
            ui::text(fmt(v, num, sizeof(num)), cx, CHART_BOTTOM - h - 8, ui::Size::S16, today ? ui::BLACK : ui::gray(6),
                     ui::WHITE, bottom_center);
            int wday = ((D.u.today_wday - (DAYS - 1) + i) % 7 + 7) % 7;
            if (today && !stale) snprintf(buf, sizeof(buf), "今天");
            else snprintf(buf, sizeof(buf), "周%s", synced::WEEK[wday]);
            ui::text(buf, cx, CHART_BOTTOM + 12, ui::Size::S16, today ? ui::BLACK : ui::gray(7), ui::WHITE,
                     top_center);
        }
        ui::d().fillRect(32, CHART_BOTTOM, ui::W - 64, 2, ui::BLACK);
    }
};

TokenApp s_token;

}  // namespace

App* tokenApp() { return &s_token; }

void tokenSync()
{
    if (s_req.busy() || !net::configured()) return;
    s_req.path = "/v1/token";
    s_req.body.clear();
    net::submit(&s_req);
}

void tokenPoll()
{
    if (s_req.state != 2) return;
    s_req.state = 0;
    int st = s_req.status;
    if (st == 200) {
        if (parse(s_req.resp.c_str(), time(nullptr))) {
            D.err = 0;
            saveDisk(s_req.resp);
        } else {
            D.err = D.bridge_err[0] ? 1 : 2;
        }
    } else {
        D.err = st;
    }
    std::string().swap(s_req.resp);
    D.version++;
}

int tokenVersion() { return D.version; }

const char* tokenGlance()
{
    loadDisk();
    static char buf[32];
    if (!D.loaded) return net::configured() ? nullptr : "先设 Wi-Fi";
    if (dayStart(D.synced) != dayStart(time(nullptr))) return nullptr;  // 缓存不是今天的
    char num[24];
    snprintf(buf, sizeof(buf), "今天 %s", fmt(D.u.views[0].total, num, sizeof(num)));
    return buf;
}
