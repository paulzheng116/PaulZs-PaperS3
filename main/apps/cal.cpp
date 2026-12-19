// 日历：从 Mac 小服务同步 Mac「日历」里的日程（iCloud 等账户同步过来的也算）。
// 竖着拿：一天的时间轴，左右划换一天；横过来（或点右上角「周」）：本周七天。
// 一次同步本周一起 14 天；结果存一份到 SD 卡，开机没联网也能先看上次的。
// 版式按 HTML 原型 sim/papers3.html 的日历页。
#include <M5Unified.hpp>
#include <cJSON.h>
#include <esp_log.h>
#include <sys/stat.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <vector>

#include "app.h"
#include "hal.h"
#include "net.h"
#include "synced.h"
#include "ui.h"

namespace {

using synced::dayStart;

struct Ev {
    time_t s;
    int dur;  // 分钟
    bool all;
    char t[100];
    char loc[64];
};

struct {
    std::vector<Ev> evs;
    time_t from = 0;  // 数据覆盖 [from, from + days 天)
    int days = 0;
    time_t synced = 0;
    bool loaded = false, tried_disk = false, fallback = false;
    int err = 0;  // 0 好；1 小服务回了错误（见 bridge_err）；2 数据看不懂；负数 / HTTP 码见 net
    char bridge_err[24] = "";
    int version = 0;
} D;

net::Req s_req;
const char* const CACHE_DIR = "/sdcard/.papers3";
const char* const CACHE = "/sdcard/.papers3/cal.json";
constexpr int SYNC_DAYS = 14;

double num(const cJSON* o, const char* k)
{
    const cJSON* v = cJSON_GetObjectItem(o, k);
    return cJSON_IsNumber(v) ? v->valuedouble : 0;
}

void str(const cJSON* o, const char* k, char* out, int len)
{
    const cJSON* v = cJSON_GetObjectItem(o, k);
    strlcpy(out, cJSON_IsString(v) ? v->valuestring : "", len);
}

bool parse(const char* json, bool from_disk)
{
    cJSON* j = cJSON_Parse(json);
    if (!j) return false;
    const cJSON* e = cJSON_GetObjectItem(j, "error");
    const cJSON* arr = cJSON_GetObjectItem(j, "events");
    if (cJSON_IsString(e) || !cJSON_IsArray(arr)) {
        strlcpy(D.bridge_err, cJSON_IsString(e) ? e->valuestring : "", sizeof(D.bridge_err));
        cJSON_Delete(j);
        return false;
    }
    std::vector<Ev> v;
    v.reserve(cJSON_GetArraySize(arr));
    const cJSON* it;
    cJSON_ArrayForEach(it, arr)
    {
        Ev ev = {};
        ev.s = (time_t)num(it, "s");
        ev.dur = (int)num(it, "dur");
        ev.all = cJSON_IsTrue(cJSON_GetObjectItem(it, "all"));
        str(it, "t", ev.t, sizeof(ev.t));
        str(it, "loc", ev.loc, sizeof(ev.loc));
        synced::cleanTitle(ev.t);
        synced::cleanTitle(ev.loc);
        v.push_back(ev);
    }
    // 排版和「下一个日程」都假定按开始时间排好（小服务已经排过，这里保险再排一次）
    std::stable_sort(v.begin(), v.end(), [](const Ev& a, const Ev& b) { return a.s < b.s; });
    time_t now_b = (time_t)num(j, "now");
    time_t from = (time_t)num(j, "from");
    int days = (int)num(j, "days");
    if (!from) {  // 旧版小服务：只有今天、不含全天日程
        from = dayStart(now_b ? now_b : time(nullptr));
        days = 1;
    }
    if (!from_disk && now_b) net::syncFromBridge(now_b);
    D.evs.swap(v);
    D.from = from;
    D.days = days;
    D.synced = now_b ? now_b : time(nullptr);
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
    FILE* f = fopen(CACHE, "r");
    if (!f) return;
    std::string s;
    char buf[1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0 && s.size() < 128 * 1024) s.append(buf, n);
    fclose(f);
    parse(s.c_str(), true);
}

bool covers(time_t day) { return D.loaded && day >= D.from && day < D.from + D.days * 86400; }

// 某天的日程（时间轴上的 / 全天的），按开始时间排
void eventsOn(time_t day, std::vector<const Ev*>& timed, std::vector<const Ev*>* all)
{
    time_t end = day + 86400;
    for (auto& e : D.evs) {
        time_t ee = e.s + std::max(e.dur, 1) * 60;
        if (e.s >= end || ee <= day) continue;
        if (e.all) {
            if (all) all->push_back(&e);
        } else {
            timed.push_back(&e);
        }
    }
}

// 互相重叠的日程并排放：给每个算出第几列、一共几列
struct Slot {
    const Ev* e;
    int col, ncol;
    int s, en;  // 当天的第几分钟
};

std::vector<Slot> layout(const std::vector<const Ev*>& es, time_t day)
{
    std::vector<Slot> out;
    std::vector<int> col_end;
    size_t cluster = 0;
    int max_end = -1;
    for (auto* e : es) {
        int s = std::max(0, (int)((e->s - day) / 60));
        int en = std::min(24 * 60, (int)((e->s - day) / 60) + std::max(e->dur, 20));
        if (s >= max_end && !out.empty()) {
            for (size_t i = cluster; i < out.size(); i++) out[i].ncol = col_end.size();
            col_end.clear();
            cluster = out.size();
        }
        int c = -1;
        for (int k = 0; k < (int)col_end.size(); k++)
            if (col_end[k] <= s) {
                c = k;
                break;
            }
        if (c < 0) {
            c = col_end.size();
            col_end.push_back(en);
        } else {
            col_end[c] = en;
        }
        out.push_back({e, c, 1, s, en});
        max_end = std::max(max_end, en);
    }
    for (size_t i = cluster; i < out.size(); i++) out[i].ncol = col_end.size();
    return out;
}

void hourRange(const std::vector<Slot>& slots, int& h0, int& h1)
{
    h0 = 8;
    h1 = 21;
    for (auto& s : slots) {
        h0 = std::min(h0, s.s / 60);
        h1 = std::max(h1, (s.en + 59) / 60);
    }
    h0 = std::max(0, h0);
    h1 = std::min(24, h1);
}

const char* hm(time_t t, char* buf, int len)
{
    tm x;
    localtime_r(&t, &x);
    snprintf(buf, len, "%02d:%02d", x.tm_hour, x.tm_min);
    return buf;
}

// 竖屏手持时「朝上」的是陀螺仪哪根轴：第一次竖着拿稳时记下来（存 NVS）。
// 横过来时据此判断往哪边转：芯片 z 轴朝背面（平放屏幕朝上 az≈-1），右手系推出屏幕「右」方向。
// M5GFX 的 rotation 每 +1 内容顺时针转 90°：设备逆时针转 → r0+1，顺时针转 → r0+3。
constexpr int ORIENT_STABLE_MS = 700;

class Cal : public App {
public:
    const char* name() const override { return "日历"; }

    void onEnter() override
    {
        _r0 = ui::d().getRotation();
        _land = false;
        _day_off = 0;
        _week_off = 0;
        _cand = 0;
        _stable = 0;
        _partials = 0;
        _up = hal::kvGetInt("imu_up", 0);
        loadDisk();
        _seen = D.version;
        if (net::configured() && (!D.loaded || time(nullptr) - D.synced > 60)) calSync();
        render(true);
    }

    void onLeave() override
    {
        if (_land) ui::d().setRotation(_r0);
        _land = false;
    }

    bool onBack() override
    {
        if (!_land) return false;
        setLand(false, _r0);
        return true;
    }

    void onSwipe(int dir) override
    {
        // 手指往左划（dir = -1）= 往后翻
        if (_land) {
            int w = _week_off - dir;
            if (w < 0 || !covers(monday() + w * 7 * 86400)) return hal::beep(600, 40);
            _week_off = w;
        } else {
            int d = _day_off - dir;
            if (!covers(today() + d * 86400) && !(d == 0)) return hal::beep(600, 40);
            _day_off = d;
        }
        hal::click();
        render(false);
    }

    void onTouch(int x, int y) override
    {
        if (_btn_wifi >= 0 && ui::hit(x, y, _btn_x, _btn_wifi, synced::BTN_W, synced::BTN_H)) {
            hal::click();
            appOpen(wifiApp());
            return;
        }
        if (_land) return;
        if (ui::hit(x, y, 400, 90, 140, 80)) {  // 右上：回今天 / 周
            hal::click();
            if (_day_off != 0) {
                _day_off = 0;
                render(false);
            } else {
                setLand(true, (_r0 + 1) & 3);
            }
            return;
        }
        if (ui::hit(x, y, 300, 0, 240, 86)) {  // 右上角状态：点一下立刻同步
            if (net::configured() && !s_req.busy()) {
                hal::click();
                calSync();
                render(false);
            }
        }
    }

    void onLoop() override
    {
        net::keepAlive();
        calPoll();
        if (D.version != _seen) {
            _seen = D.version;
            render(false);
        }
        checkOrientation();
        // 看今天时每 5 分钟挪一下「现在」那条线
        time_t now = time(nullptr);
        if (now / 300 != _last_tick) {
            bool first = _last_tick == 0;
            _last_tick = now / 300;
            if (!first && _day_off == 0 && !_land) render(false);
        }
    }

private:
    int _r0 = 0, _seen = 0, _day_off = 0, _week_off = 0, _partials = 0;
    bool _land = false;
    int _btn_wifi = -1, _btn_x = 32;
    int _up = 0;  // 0 未知；1 +x、2 -x、3 +y、4 -y 朝上
    int _cand = 0;
    int _stable = 0;  // 上一次已处理的稳定朝向：只在它变了时才自动切，手动点「周」不会被立刻切回去
    uint32_t _cand_since = 0, _last_imu = 0;
    time_t _last_tick = 0;

    static time_t today() { return dayStart(time(nullptr)); }
    static time_t monday()
    {
        time_t t = today();
        return t - synced::weekdayMon0(t) * 86400;
    }

    void setLand(bool land, int rot)
    {
        _land = land;
        ui::d().setRotation(land ? rot : _r0);
        _partials = 99;  // 换方向必须整页全刷
        render(true);
    }

    void checkOrientation()
    {
        uint32_t t = hal::now();
        if (t - _last_imu < 100) return;
        _last_imu = t;
        M5.Imu.update();
        float a[3];
        if (!M5.Imu.getAccel(&a[0], &a[1], &a[2])) return;
        if (fabsf(a[2]) > 0.55f) {  // 平放：不判断
            _cand = 0;
            return;
        }
        // 哪根轴朝上：1 +x、2 -x、3 +y、4 -y
        int axis = fabsf(a[0]) > fabsf(a[1]) ? 0 : 1;
        if (fabsf(a[axis]) < 0.8f) {
            _cand = 0;
            return;
        }
        int up_now = axis * 2 + (a[axis] > 0 ? 1 : 2);
        if (up_now != _cand) {
            _cand = up_now;
            _cand_since = t;
            return;
        }
        if (t - _cand_since < ORIENT_STABLE_MS || up_now == _stable) return;
        _stable = up_now;

        if (!_up) {  // 第一次竖着拿稳：记下「竖屏朝上」的轴
            if (_land) return;
            _up = up_now;
            hal::kvSetInt("imu_up", _up);
            ESP_LOGI("cal", "记下竖屏朝上的轴：%d（加速度 %.2f %.2f %.2f）", _up, a[0], a[1], a[2]);
            return;
        }
        int want_land = 0;  // 0 竖屏；1 设备逆时针转；2 顺时针转；-1 倒过来（不管）
        if (up_now == _up) want_land = 0;
        else if ((up_now - 1) / 2 == (_up - 1) / 2) want_land = -1;
        else {
            // 屏幕「右」方向 R：U 在 y 轴时 R = -sU·x，U 在 x 轴时 R = sU·y（芯片 z 朝背面）
            int u_axis = (_up - 1) / 2, u_sign = (_up % 2) ? 1 : -1;
            int r_sign = u_axis == 1 ? -u_sign : u_sign;  // R 在另一根轴上
            int g_sign = (up_now % 2) ? 1 : -1;
            want_land = (g_sign == r_sign) ? 1 : 2;  // 「右」朝上 = 逆时针转了
        }
        if (want_land < 0) return;
        if (want_land == 0 && _land) setLand(false, _r0);
        else if (want_land > 0) {
            int rot = (_r0 + (want_land == 1 ? 1 : 3)) & 3;
            if (!_land || ui::d().getRotation() != rot) setLand(true, rot);
        }
    }

    // 全刷（换页 / 第一次进）或局刷（日期切换、同步完成）；局刷 6 次后来一次全刷清残影
    void render(bool full)
    {
        if (full || ++_partials >= 6) {
            _partials = 0;
            ui::pageBegin();
        } else {
            ui::partBegin(epd_mode_t::epd_text);
            ui::d().fillScreen(ui::WHITE);
        }
        _btn_wifi = -1;
        if (_land) drawWeek();
        else drawDay();
        if (full || _partials == 0) ui::pageEnd();
        else ui::partEnd();
    }

    void drawStatus(int right_x)
    {
        char buf[32];
        const char* s = synced::status(s_req.busy(), D.err, D.synced, buf, sizeof(buf));
        ui::text(s, right_x, 44, ui::Size::S16, D.err ? ui::BLACK : ui::gray(7), ui::WHITE, top_right);
    }

    // 没数据时的提示（同步中 / 失败）；有数据返回 false
    bool drawEmptyState(int x, int y, int w)
    {
        if (D.loaded) return false;
        _btn_x = x;
        if (D.err) {
            _btn_wifi = synced::drawProblem(x, y, w, D.err, D.bridge_err, "日历");
        } else if (!net::configured()) {
            _btn_wifi = synced::drawProblem(x, y, w, net::E_NO_CONFIG, "", "日历");
        } else {
            ui::text("正在从 Mac 同步…", x, y, ui::Size::S32, ui::DARK);
            ui::text("第一次可能要十几秒", x, y + 56, ui::Size::S24, ui::MID);
        }
        return true;
    }

    // ---------- 竖屏：一天 ----------
    void drawDay()
    {
        ui::backButton();
        drawStatus(ui::W - 32);
        time_t day = today() + _day_off * 86400;
        tm x;
        localtime_r(&day, &x);
        char buf[160];
        snprintf(buf, sizeof(buf), "%d月%d日 周%s", x.tm_mon + 1, x.tm_mday, synced::WEEK[x.tm_wday]);
        ui::text(buf, 32, 106, ui::Size::S48, ui::BLACK);
        ui::button(400, 104, 108, 56, _day_off ? "今天" : "周", false);

        if (drawEmptyState(32, 230, ui::W - 64)) return;

        std::vector<const Ev*> timed, all;
        eventsOn(day, timed, &all);
        bool have = covers(day);

        int y0 = 190;
        if (!all.empty()) {  // 全天日程：时间轴上面一排小条
            int cx = 32, cy = 182;
            for (auto* e : all) {
                char t[100];
                ui::fit(e->t, ui::Size::S16, 220, t, sizeof(t));
                int w = ui::textWidth(t, ui::Size::S16) + 28;
                if (cx + w > ui::W - 32) {
                    cx = 32;
                    cy += 40;
                    if (cy > 222) break;
                }
                ui::d().fillRoundRect(cx, cy, w, 32, 8, ui::gray(13));
                ui::text(t, cx + 14, cy + 16, ui::Size::S16, ui::BLACK, ui::gray(13), middle_left);
                cx += w + 10;
            }
            y0 = cy + 52;
        }
        const int y1 = 880;
        auto slots = layout(timed, day);
        int h0, h1;
        hourRange(slots, h0, h1);
        float pxh = (float)(y1 - y0) / (h1 - h0);

        for (int h = h0; h <= h1; h++) {
            int y = y0 + (int)((h - h0) * pxh);
            ui::d().drawFastHLine(100, y, ui::W - 132, ui::gray(13));
            snprintf(buf, sizeof(buf), "%02d:00", h);
            if (h < h1) ui::text(buf, 32, y, ui::Size::S16, ui::gray(8), ui::WHITE, middle_left);
        }

        time_t now = time(nullptr);
        const int x0 = 108, xw = ui::W - 32 - x0;
        for (auto& s : slots) {
            int w = (xw - (s.ncol - 1) * 6) / s.ncol;
            int x = x0 + s.col * (w + 6);
            int y = y0 + (int)((s.s / 60.0f - h0) * pxh);
            int h = std::max(30, (int)((s.en - s.s) / 60.0f * pxh) - 3);
            if (y + h > y1) h = y1 - y;
            if (h < 20) continue;
            time_t es = s.e->s, ee = s.e->s + s.e->dur * 60;
            bool cur = now >= es && now < ee, past = ee <= now;
            uint32_t bg = cur ? ui::BLACK : past ? ui::gray(14) : ui::gray(13);
            uint32_t fg = cur ? ui::WHITE : past ? ui::gray(7) : ui::BLACK;
            ui::d().fillRoundRect(x, y, w, h, 6, bg);
            if (!cur) ui::d().fillRect(x, y, 5, h, past ? ui::gray(10) : ui::BLACK);
            char t[100];
            bool big = h >= 40 && w > 150;
            ui::Size ts = big ? ui::Size::S24 : ui::Size::S16;
            ui::fit(s.e->t, ts, w - 24, t, sizeof(t));
            int ty = h >= 64 ? y + 8 : y + (h - (big ? 24 : 16)) / 2;
            ui::text(t, x + 16, ty, ts, fg, bg);
            if (h >= 64) {
                char a[8], b[8], line[100];
                snprintf(line, sizeof(line), "%s - %s%s%s", hm(es, a, 8), hm(ee, b, 8), s.e->loc[0] ? " · " : "",
                         s.e->loc);
                ui::fit(line, ui::Size::S16, w - 24, t, sizeof(t));
                ui::text(t, x + 16, y + 40, ui::Size::S16, cur ? ui::gray(12) : ui::gray(6), bg);
            }
        }

        // 「现在」：一条黑线
        if (_day_off == 0) {
            float hn = (now - day) / 3600.0f;
            if (hn >= h0 && hn <= h1) {
                int y = y0 + (int)((hn - h0) * pxh);
                ui::d().fillRect(100, y - 1, ui::W - 132, 3, ui::BLACK);
                ui::d().fillCircle(100, y, 6, ui::BLACK);
            }
        }

        if (!have) {
            ui::text("这天的日程还没同步", ui::W / 2, (y0 + y1) / 2, ui::Size::S24, ui::MID, ui::WHITE, middle_center);
        } else if (timed.empty() && all.empty()) {
            ui::text(_day_off ? "这天没有日程" : "今天没有日程", ui::W / 2, (y0 + y1) / 2, ui::Size::S32, ui::MID,
                     ui::WHITE, middle_center);
        }

        const char* foot = D.days > 1 ? "左右划换一天 · 横过来看一周" : "Mac 小服务是旧版：只有今天";
        if (D.err && D.loaded) {
            char title[64], hint[160];
            synced::problem(D.err, D.bridge_err, "日历", title, sizeof(title), hint, sizeof(hint));
            snprintf(buf, sizeof(buf), "%s（显示的是上次的）", title);
            foot = buf;
        }
        ui::text(foot, ui::W / 2, 918, ui::Size::S16, ui::gray(7), ui::WHITE, middle_center);
    }

    // ---------- 横屏：一周 ----------
    void drawWeek()
    {
        const int W = ui::d().width(), H = ui::d().height();  // 960 × 540
        ui::backButton();
        drawStatus(W - 24);
        time_t mon = monday() + _week_off * 7 * 86400;
        time_t sun = mon + 6 * 86400;
        tm a, b;
        localtime_r(&mon, &a);
        localtime_r(&sun, &b);
        char buf[64];
        if (a.tm_mon == b.tm_mon)
            snprintf(buf, sizeof(buf), "%s %d月%d日 - %d日", _week_off ? "下周" : "本周", a.tm_mon + 1, a.tm_mday,
                     b.tm_mday);
        else
            snprintf(buf, sizeof(buf), "%s %d月%d日 - %d月%d日", _week_off ? "下周" : "本周", a.tm_mon + 1, a.tm_mday,
                     b.tm_mon + 1, b.tm_mday);
        ui::text(buf, W / 2, 50, ui::Size::S24, ui::BLACK, ui::WHITE, middle_center);

        if (drawEmptyState(200, 140, W - 400)) return;

        const int x0 = 64, cw = (W - x0 - 16) / 7;
        time_t now = time(nullptr), t0 = today();
        std::vector<Slot> slots[7];
        std::vector<const Ev*> alls[7];
        int h0 = 8, h1 = 21;
        bool any_all = false;
        for (int d = 0; d < 7; d++) {
            std::vector<const Ev*> timed;
            eventsOn(mon + d * 86400, timed, &alls[d]);
            slots[d] = layout(timed, mon + d * 86400);
            int a0, a1;
            hourRange(slots[d], a0, a1);
            h0 = std::min(h0, a0);
            h1 = std::max(h1, a1);
            if (!alls[d].empty()) any_all = true;
        }

        // 今天那一列铺浅灰
        for (int d = 0; d < 7; d++) {
            time_t day = mon + d * 86400;
            int x = x0 + d * cw;
            if (day == t0) ui::d().fillRect(x, 80, cw, H - 84, ui::gray(14));
            uint32_t bg = day == t0 ? ui::gray(14) : ui::WHITE;
            tm x_;
            localtime_r(&day, &x_);
            snprintf(buf, sizeof(buf), "周%s", synced::WEEK[x_.tm_wday]);
            ui::text(buf, x + cw / 2, 96, ui::Size::S16, ui::gray(6), bg, middle_center);
            snprintf(buf, sizeof(buf), "%d", x_.tm_mday);
            ui::text(buf, x + cw / 2, 124, ui::Size::S24, ui::BLACK, bg, middle_center);
        }

        int y0 = 150;
        if (any_all) {
            for (int d = 0; d < 7; d++) {
                if (alls[d].empty()) continue;
                int x = x0 + d * cw + 3;
                char t[100], raw[128];
                if (alls[d].size() > 1) snprintf(raw, sizeof(raw), "%s +%d", alls[d][0]->t, (int)alls[d].size() - 1);
                else strlcpy(raw, alls[d][0]->t, sizeof(raw));
                ui::fit(raw, ui::Size::S16, cw - 14, t, sizeof(t));
                ui::d().fillRoundRect(x, 146, cw - 6, 26, 5, ui::gray(11));
                ui::text(t, x + 6, 159, ui::Size::S16, ui::BLACK, ui::gray(11), middle_left);
            }
            y0 = 182;
        }
        const int y1 = H - 10;
        float pxh = (float)(y1 - y0) / (h1 - h0);
        for (int h = h0; h <= h1; h++) {
            int y = y0 + (int)((h - h0) * pxh);
            ui::d().drawFastHLine(x0, y, W - x0 - 16, ui::gray(13));
            snprintf(buf, sizeof(buf), "%d", h);
            if (h < h1) ui::text(buf, x0 - 12, y, ui::Size::S16, ui::gray(8), ui::WHITE, middle_right);
        }

        for (int d = 0; d < 7; d++) {
            for (auto& s : slots[d]) {
                int inner = cw - 6;
                int w = (inner - (s.ncol - 1) * 3) / s.ncol;
                int x = x0 + d * cw + 3 + s.col * (w + 3);
                int y = y0 + (int)((s.s / 60.0f - h0) * pxh);
                int h = std::max(22, (int)((s.en - s.s) / 60.0f * pxh) - 2);
                if (y + h > y1) h = y1 - y;
                if (h < 14) continue;
                time_t es = s.e->s, ee = es + s.e->dur * 60;
                bool cur = now >= es && now < ee, past = ee <= now;
                uint32_t bg = cur ? ui::BLACK : past ? ui::gray(13) : ui::gray(11);
                uint32_t fg = cur ? ui::WHITE : past ? ui::gray(6) : ui::BLACK;
                ui::d().fillRoundRect(x, y, w, h, 4, bg);
                char lines[3][96];
                int max_lines = std::max(1, std::min(3, (h - 4) / 19));
                int n = ui::wrap(s.e->t, ui::Size::S16, w - 8, lines, max_lines);
                for (int i = 0; i < n; i++) {
                    if (i == n - 1 && n == max_lines && ui::textWidth(s.e->t, ui::Size::S16) > (w - 8) * n) {
                        char t[100];
                        ui::fit(lines[i], ui::Size::S16, w - 8 - ui::textWidth("…", ui::Size::S16), t, sizeof(t));
                        strlcpy(lines[i], t, sizeof(lines[i]));
                    }
                    ui::text(lines[i], x + 4, y + 3 + i * 19, ui::Size::S16, fg, bg);
                }
            }
        }

        // 「现在」
        if (_week_off == 0) {
            int d = synced::weekdayMon0(now);
            float hn = (now - t0) / 3600.0f;
            if (hn >= h0 && hn <= h1) {
                int y = y0 + (int)((hn - h0) * pxh);
                ui::d().fillRect(x0 + d * cw, y - 1, cw, 3, ui::BLACK);
            }
        }
        if (!covers(mon)) ui::text("这周的日程还没同步", W / 2, (y0 + y1) / 2, ui::Size::S24, ui::MID, ui::WHITE,
                                   middle_center);
    }
};

Cal s_cal;

}  // namespace

App* calApp() { return &s_cal; }

void calSync()
{
    if (s_req.busy() || !net::configured()) return;
    time_t t = dayStart(time(nullptr));
    time_t mon = t - synced::weekdayMon0(t) * 86400;
    char p[80];
    snprintf(p, sizeof(p), "/v1/cal?from=%lld&days=%d", (long long)mon, SYNC_DAYS);
    s_req.path = p;
    s_req.body.clear();
    D.fallback = false;
    net::submit(&s_req);
}

void calPoll()
{
    if (s_req.state != 2) return;
    s_req.state = 0;
    int st = s_req.status;
    if (st == 200) {
        if (parse(s_req.resp.c_str(), false)) {
            D.err = 0;
            saveDisk(s_req.resp);
        } else {
            D.err = D.bridge_err[0] ? 1 : 2;
        }
    } else if ((st == 404 || st == 400) && !D.fallback) {  // 旧版小服务不认参数：退回只要今天
        D.fallback = true;
        s_req.path = "/v1/cal";
        net::submit(&s_req);
        return;
    } else {
        D.err = st;
    }
    std::string().swap(s_req.resp);
    D.version++;
}

int calVersion() { return D.version; }

const char* calGlance()
{
    loadDisk();
    static char buf[64];
    if (!D.loaded) return net::configured() ? nullptr : "先设 Wi-Fi";
    time_t now = time(nullptr), t0 = dayStart(now);
    if (!covers(t0)) return nullptr;
    std::vector<const Ev*> timed;
    eventsOn(t0, timed, nullptr);
    for (auto* e : timed) {
        if (e->s + e->dur * 60 <= now) continue;
        char raw[120], a[8];
        snprintf(raw, sizeof(raw), "%s %s", hm(e->s, a, sizeof(a)), e->t);
        return ui::fit(raw, ui::Size::S16, 136, buf, sizeof(buf));
    }
    return timed.empty() ? "今天没日程" : "今天的已结束";
}
