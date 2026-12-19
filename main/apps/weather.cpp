// 天气：从 Mac 小服务同步（小服务向 Open-Meteo 要，自己缓存 10 分钟）。现在 + 逐小时 + 几天预报。
// 新版小服务给 12 小时 / 7 天 / 风 / 降水概率 / 日出日落；旧版只给 6 小时 / 3 天，设备自动退回。
// 结果存一份到 SD 卡，开机没联网也能先看上次的（按时间跳过已经过去的小时和天）。
// 版式按 HTML 原型 sim/papers3.html 的天气页。
#include <M5Unified.hpp>
#include <cJSON.h>
#include <sys/stat.h>

#include <algorithm>
#include <cmath>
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

// ---------- 天气代码（WMO 4677，Open-Meteo 用的子集；文字和 AI Passport 一致） ----------
enum Kind { SUN, PARTLY, CLOUD, FOG, DRIZZLE, RAIN, SNOW, THUNDER };

struct Wx {
    int code;
    Kind kind;
    const char* text;
};

const Wx WX[] = {
    {0, SUN, "晴"},           {1, SUN, "晴"},           {2, PARTLY, "多云"},      {3, CLOUD, "阴"},
    {45, FOG, "雾"},          {48, FOG, "雾凇"},        {51, DRIZZLE, "毛毛雨"},  {53, DRIZZLE, "毛毛雨"},
    {55, DRIZZLE, "毛毛雨"},  {56, DRIZZLE, "冻毛毛雨"}, {57, DRIZZLE, "冻毛毛雨"}, {61, RAIN, "小雨"},
    {63, RAIN, "中雨"},       {65, RAIN, "大雨"},       {66, RAIN, "冻雨"},       {67, RAIN, "冻雨"},
    {71, SNOW, "小雪"},       {73, SNOW, "中雪"},       {75, SNOW, "大雪"},       {77, SNOW, "雪粒"},
    {80, RAIN, "阵雨"},       {81, RAIN, "阵雨"},       {82, RAIN, "强阵雨"},     {85, SNOW, "阵雪"},
    {86, SNOW, "阵雪"},       {95, THUNDER, "雷阵雨"},  {96, THUNDER, "雷阵雨冰雹"}, {99, THUNDER, "雷阵雨冰雹"},
};

const Wx& wx(int code)
{
    for (auto& w : WX)
        if (w.code == code) return w;
    static const Wx unknown = {-1, CLOUD, ""};
    return unknown;
}

// ---------- 数据 ----------
constexpr int MAX_H = 24, MAX_D = 7;

struct Weather {
    time_t at;  // 小服务拉数据的时间（旧版没有，用收到 / 存盘的时间）
    char city[48];
    int now, feel, hum, code;
    int wind, wdir;     // km/h、度（风从哪来）；旧版没有 = -1
    int rise, set;      // 今天日出日落，分钟；旧版没有 = -1
    int hour0, nh, nd;  // 第一个小时是几点；小时数；天数（第 0 天 = at 那天）
    int h_code[MAX_H], h_t[MAX_H], h_pop[MAX_H];  // pop = 降水概率 %，没有 = -1
    int d_code[MAX_D], d_lo[MAX_D], d_hi[MAX_D], d_pop[MAX_D];
};

struct {
    Weather w;
    time_t synced = 0;
    bool loaded = false, tried_disk = false, fallback = false;
    int err = 0;
    char bridge_err[24] = "";
    int version = 0;
} D;

net::Req s_req;
const char* const CACHE_DIR = "/sdcard/.papers3";
const char* const CACHE = "/sdcard/.papers3/weather.json";
constexpr int SYNC_HOURS = 12, SYNC_DAYS = 7;
constexpr int REFRESH_S = 10 * 60;  // 进页面时，数据比这旧就重新同步
constexpr int AUTO_S = 30 * 60;     // 一直开着页面时，多久自动同步一次

int num(const cJSON* o, const char* k, int def)
{
    const cJSON* f = cJSON_GetObjectItem(o, k);
    return cJSON_IsNumber(f) ? (int)lround(f->valuedouble) : def;
}

int at(const cJSON* arr, int i, int def)
{
    const cJSON* f = cJSON_GetArrayItem(arr, i);
    return cJSON_IsNumber(f) ? (int)lround(f->valuedouble) : def;
}

int minutes(const cJSON* o, const char* k)  // "06:53" → 413
{
    const cJSON* f = cJSON_GetObjectItem(o, k);
    int h, m;
    if (!cJSON_IsString(f) || sscanf(f->valuestring, "%d:%d", &h, &m) != 2) return -1;
    return h * 60 + m;
}

bool parse(const char* json, time_t received)
{
    cJSON* j = cJSON_Parse(json);
    if (!j) return false;
    const cJSON* e = cJSON_GetObjectItem(j, "error");
    const cJSON* hours = cJSON_GetObjectItem(j, "hours");
    const cJSON* days = cJSON_GetObjectItem(j, "days");
    if (cJSON_IsString(e) || !cJSON_IsArray(hours) || !cJSON_IsArray(days) ||
        !cJSON_IsNumber(cJSON_GetObjectItem(j, "now"))) {
        strlcpy(D.bridge_err, cJSON_IsString(e) ? e->valuestring : "", sizeof(D.bridge_err));
        cJSON_Delete(j);
        return false;
    }
    Weather w = {};
    const cJSON* f = cJSON_GetObjectItem(j, "at");
    w.at = cJSON_IsNumber(f) ? (time_t)f->valuedouble : received;
    if (cJSON_IsString(f = cJSON_GetObjectItem(j, "city"))) strlcpy(w.city, f->valuestring, sizeof(w.city));
    synced::cleanTitle(w.city);
    w.now = num(j, "now", 0);
    w.feel = num(j, "feel", w.now);
    w.hum = num(j, "hum", -1);
    w.code = num(j, "code", -1);
    w.wind = num(j, "wind", -1);
    w.wdir = num(j, "wdir", -1);
    w.rise = minutes(j, "rise");
    w.set = minutes(j, "set");
    w.hour0 = num(j, "hour0", 0);
    const cJSON* it;
    cJSON_ArrayForEach(it, hours)
    {
        if (w.nh >= MAX_H) break;
        w.h_code[w.nh] = at(it, 0, -1);
        w.h_t[w.nh] = at(it, 1, 0);
        w.h_pop[w.nh] = at(it, 2, -1);
        w.nh++;
    }
    cJSON_ArrayForEach(it, days)
    {
        if (w.nd >= MAX_D) break;
        w.d_code[w.nd] = at(it, 0, -1);
        w.d_lo[w.nd] = at(it, 1, 0);
        w.d_hi[w.nd] = at(it, 2, 0);
        w.d_pop[w.nd] = at(it, 3, -1);
        w.nd++;
    }
    D.w = w;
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
    if (stat(CACHE, &st) != 0 || st.st_size > 16 * 1024) return;
    FILE* f = fopen(CACHE, "r");
    if (!f) return;
    std::string s(st.st_size, '\0');
    s.resize(fread(&s[0], 1, s.size(), f));
    fclose(f);
    parse(s.c_str(), st.st_mtime);
}

// 数据是 at 时拉的：现在已经过去了几个小时 / 几天
int hourSkip(time_t now) { return std::max(0, (int)(now / 3600 - D.w.at / 3600)); }
int daySkip(time_t now) { return std::max(0, (int)lround((double)(dayStart(now) - dayStart(D.w.at)) / 86400)); }

bool isNight(int hour)
{
    int rise = D.w.rise >= 0 ? D.w.rise : 6 * 60;
    int set = D.w.set >= 0 ? D.w.set : 18 * 60;
    int m = hour * 60 + 30;
    return m < rise || m > set;
}

// ---------- 图标：都用基础图元拼（和原型一样），中心 (x, y)，s = 缩放 ----------
void cloudShape(float x, float y, float s, float inset, uint32_t c)
{
    auto& g = ui::d();
    g.fillCircle(x - 14 * s, y + 4 * s, 12 * s - inset, c);
    g.fillCircle(x + 2 * s, y - 6 * s, 16 * s - inset, c);
    g.fillCircle(x + 17 * s, y + 4 * s, 11 * s - inset, c);
    g.fillRoundRect(x - 26 * s + inset, y + 2 * s + inset, 54 * s - 2 * inset, 14 * s - 2 * inset,
                    std::max(1.f, 7 * s - inset), c);
}

// 描边云：黑云里面套一朵往里缩一圈的浅色云
void cloud(float x, float y, float s, uint32_t fill)
{
    float t = std::max(2.f, roundf(2.4f * s));
    cloudShape(x, y, s, 0, ui::BLACK);
    cloudShape(x, y, s, t, fill);
}

void sun(float x, float y, float r, float s)
{
    auto& g = ui::d();
    g.fillCircle(x, y, r, ui::BLACK);
    for (int i = 0; i < 8; i++) {
        float a = i * (float)M_PI / 4;
        g.drawWideLine(x + cosf(a) * (r + 4 * s), y + sinf(a) * (r + 4 * s), x + cosf(a) * (r + 9 * s),
                       y + sinf(a) * (r + 9 * s), std::max(1.f, 1.1f * s), ui::BLACK);
    }
}

void moon(float x, float y, float r)
{
    ui::d().fillCircle(x, y, r, ui::BLACK);
    ui::d().fillCircle(x + r * 0.5f, y - r * 0.35f, r * 0.82f, ui::WHITE);
}

void icon(int code, bool night, float x, float y, float s)
{
    auto& g = ui::d();
    float w = std::max(1.f, 1.2f * s);  // 雨丝 / 雾线的半宽
    switch (wx(code).kind) {
        case SUN:
            night ? moon(x, y, 14 * s) : sun(x, y, 12 * s, s);
            break;
        case PARTLY:
            night ? moon(x + 12 * s, y - 14 * s, 10 * s) : sun(x + 12 * s, y - 14 * s, 9 * s, s);
            cloud(x - 2 * s, y + 4 * s, s * 0.9f, ui::WHITE);
            break;
        case CLOUD:
            cloud(x, y, s, ui::gray(11));
            break;
        case FOG:
            cloud(x, y - 8 * s, s, ui::WHITE);
            g.drawWideLine(x - 24 * s, y + 16 * s, x + 18 * s, y + 16 * s, w, ui::BLACK);
            g.drawWideLine(x - 16 * s, y + 24 * s, x + 26 * s, y + 24 * s, w, ui::BLACK);
            break;
        case DRIZZLE:
        case RAIN: {
            cloud(x, y - 8 * s, s, ui::WHITE);
            bool heavy = wx(code).kind == RAIN;
            for (int i = heavy ? -1 : 0; i <= 1; i++) {
                float dx = heavy ? i * 12 * s : (i ? 7 : -7) * s;
                float len = heavy ? 11 * s : 7 * s;
                g.drawWideLine(x + dx, y + 14 * s, x + dx - 4 * s, y + 14 * s + len, w, ui::BLACK);
            }
            break;
        }
        case SNOW:
            cloud(x, y - 8 * s, s, ui::WHITE);
            g.fillCircle(x - 12 * s, y + 17 * s, 2.6f * s, ui::BLACK);
            g.fillCircle(x, y + 24 * s, 2.6f * s, ui::BLACK);
            g.fillCircle(x + 12 * s, y + 17 * s, 2.6f * s, ui::BLACK);
            break;
        case THUNDER:
            cloud(x, y - 8 * s, s, ui::gray(11));
            g.drawWideLine(x + 4 * s, y + 10 * s, x - 4 * s, y + 20 * s, w, ui::BLACK);
            g.drawWideLine(x - 4 * s, y + 20 * s, x + 5 * s, y + 20 * s, w, ui::BLACK);
            g.drawWideLine(x + 5 * s, y + 20 * s, x - 3 * s, y + 31 * s, w, ui::BLACK);
            break;
    }
}

// 风：「东北风 3 级」（风速 km/h 换算蒲福风级）
void windText(char* out, int len)
{
    static const int LIM[] = {1, 6, 12, 20, 29, 39, 50, 62, 75, 89, 103, 118};
    static const char* const DIR[] = {"北", "东北", "东", "东南", "南", "西南", "西", "西北"};
    int b = 0;
    while (b < 12 && D.w.wind >= LIM[b]) b++;
    if (b == 0) snprintf(out, len, "无风");
    else snprintf(out, len, "%s风 %d 级", DIR[((D.w.wdir % 360 + 360 + 22) % 360) / 45], b);
}

// 大号温度：数字用 Sans，「°」画个圈（Sans 字体里没有）
void bigTemp(int t, int x, int y, float scale)
{
    char buf[8];
    snprintf(buf, sizeof(buf), "%d", t);
    ui::number(buf, x, y, scale);
    int tw = ui::d().textWidth(buf);  // number() 刚设好字体和缩放
    int cx = x + tw + (int)(7 * scale), cy = y + (int)(12 * scale), r = (int)(4.5f * scale);
    ui::d().fillCircle(cx, cy, r, ui::BLACK);
    ui::d().fillCircle(cx, cy, r - (int)(1.8f * scale), ui::WHITE);
}

// ---------- 页面 ----------
constexpr int CITY_Y = 100, BIG_Y = 146, STATS_Y = 336, HOURS_Y = 420, DAYS_Y = 650, ROW_H = 34;

class WeatherApp : public App {
public:
    const char* name() const override { return "天气"; }

    void onEnter() override
    {
        loadDisk();
        _partials = 0;
        _seen = D.version;
        _hour = time(nullptr) / 3600;
        _last_try = 0;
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
        if (ui::hit(x, y, 300, 0, 240, 86) && net::configured() && !s_req.busy()) {  // 右上角：立刻同步
            hal::click();
            sync();
            render(false);
        }
    }

    void onLoop() override
    {
        weatherPoll();
        time_t now = time(nullptr);
        if (D.version != _seen) {
            _seen = D.version;
            render(false);
        } else if (now / 3600 != _hour && D.loaded) {  // 过了整点：逐小时往前挪一格
            render(false);
        }
        _hour = now / 3600;
        if (net::configured() && !s_req.busy() && now - std::max(D.synced, _last_try) > AUTO_S) {
            sync();
            render(false);
        }
    }

private:
    int _partials = 0, _seen = 0, _btn_wifi = -1;
    time_t _hour = 0, _last_try = 0;

    void sync()
    {
        _last_try = time(nullptr);
        weatherSync();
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

        if (!D.loaded) {
            ui::text("天气", 32, 106, ui::Size::S48, ui::BLACK);
            if (D.err) _btn_wifi = synced::drawProblem(32, 230, ui::W - 64, D.err, D.bridge_err, "天气");
            else if (!net::configured())
                _btn_wifi = synced::drawProblem(32, 230, ui::W - 64, net::E_NO_CONFIG, "", "天气");
            else {
                ui::text("正在从 Mac 同步…", 32, 230, ui::Size::S32, ui::DARK);
                ui::text("第一次可能要十几秒", 32, 286, ui::Size::S24, ui::MID);
            }
            return;
        }

        time_t now = time(nullptr);
        int hs = hourSkip(now), ds = daySkip(now);
        drawNow(ds, hs);
        drawHours(hs);
        drawDays(ds);

        if (D.err) {  // 有旧数据但这次没同步上
            char title[64], hint[160], line[112];
            synced::problem(D.err, D.bridge_err, "天气", title, sizeof(title), hint, sizeof(hint));
            snprintf(line, sizeof(line), "%s（显示的是上次的）", title);
            ui::text(line, ui::W / 2, 940, ui::Size::S16, ui::BLACK, ui::WHITE, middle_center);
        }
    }

    void drawNow(int ds, int hs)
    {
        const Weather& w = D.w;
        char buf[64];
        ui::text(w.city[0] ? w.city : "天气", 32, CITY_Y, ui::Size::S24, ui::DARK);

        // 大图标 + 温度 + 天气 + 今天最高最低
        tm lt;
        time_t now = time(nullptr);
        localtime_r(&now, &lt);
        icon(w.code, isNight(lt.tm_hour), 122, BIG_Y + 82, 2.3f);
        bigTemp(w.now, 236, BIG_Y, 2.2f);
        ui::text(wx(w.code).text, 240, BIG_Y + 96, ui::Size::S32, ui::BLACK);
        if (ds < w.nd) {
            snprintf(buf, sizeof(buf), "最高 %d°  最低 %d°", w.d_hi[ds], w.d_lo[ds]);
            ui::text(buf, 240, BIG_Y + 140, ui::Size::S24, ui::DARK);
        }

        // 体感 / 湿度 / 风
        const char* label[3];
        char val[3][24];
        int n = 0;
        label[n] = "体感";
        snprintf(val[n++], sizeof(val[0]), "%d°", w.feel);
        if (w.hum >= 0) {
            label[n] = "湿度";
            snprintf(val[n++], sizeof(val[0]), "%d%%", w.hum);
        }
        if (w.wind >= 0) {
            label[n] = "风";
            windText(val[n++], sizeof(val[0]));
        }
        int col = (ui::W - 64) / 3;
        for (int i = 0; i < n; i++) {
            int x = 32 + i * col;
            if (i) ui::d().fillRect(x - 16, STATS_Y + 4, 2, 48, ui::gray(13));
            ui::text(label[i], x, STATS_Y, ui::Size::S16, ui::gray(7));
            ui::text(val[i], x, STATS_Y + 26, ui::Size::S24, ui::BLACK);
        }
        (void)hs;
    }

    void drawHours(int hs)
    {
        const Weather& w = D.w;
        int n = std::min(w.nh - hs, SYNC_HOURS);
        char buf[48];
        snprintf(buf, sizeof(buf), "未来 %d 小时", std::max(n, 0));
        ui::text(n >= 2 ? buf : "逐小时", 32, HOURS_Y, ui::Size::S16, ui::gray(7));
        if (w.rise >= 0 && w.set >= 0) {
            snprintf(buf, sizeof(buf), "日出 %02d:%02d · 日落 %02d:%02d", w.rise / 60, w.rise % 60, w.set / 60,
                     w.set % 60);
            ui::text(buf, ui::W - 32, HOURS_Y, ui::Size::S16, ui::gray(7), ui::WHITE, top_right);
        }
        if (n < 2) {
            ui::text("逐小时预报过期了，等下次同步", ui::W / 2, HOURS_Y + 100, ui::Size::S24, ui::MID, ui::WHITE,
                     middle_center);
            return;
        }
        const int* t = w.h_t + hs;
        int mn = *std::min_element(t, t + n) - 1, mx = *std::max_element(t, t + n) + 1;
        float step = (ui::W - 64 - 40) / (float)(n - 1);
        auto px = [&](int i) { return 52 + i * step; };
        auto py = [&](int v) { return HOURS_Y + 146 - (v - mn) * 44.f / (mx - mn); };
        for (int i = 1; i < n; i++) ui::d().drawWideLine(px(i - 1), py(t[i - 1]), px(i), py(t[i]), 1.2f, ui::BLACK);
        for (int i = 0; i < n; i++) {
            int hour = (w.hour0 + hs + i) % 24;
            icon(w.h_code[hs + i], isNight(hour), px(i), HOURS_Y + 48, n > 8 ? 0.5f : 0.62f);
            ui::d().fillCircle(px(i), py(t[i]), 5, ui::BLACK);
            ui::d().fillCircle(px(i), py(t[i]), 2, ui::WHITE);
            snprintf(buf, sizeof(buf), "%d°", t[i]);
            ui::text(buf, px(i) + 3, py(t[i]) - 10, ui::Size::S16, ui::BLACK, ui::WHITE, bottom_center);
            if (i == 0) snprintf(buf, sizeof(buf), "现在");
            else snprintf(buf, sizeof(buf), "%d时", hour);
            ui::text(buf, px(i), HOURS_Y + 164, ui::Size::S16, ui::gray(7), ui::WHITE, top_center);
            int pop = w.h_pop[hs + i];
            if (pop >= 10) {
                snprintf(buf, sizeof(buf), "%d%%", pop);
                ui::text(buf, px(i), HOURS_Y + 186, ui::Size::S16, ui::gray(8), ui::WHITE, top_center);
            }
        }
    }

    void drawDays(int ds)
    {
        const Weather& w = D.w;
        int n = w.nd - ds;
        char buf[48];
        ui::d().fillRect(32, DAYS_Y - 18, ui::W - 64, 2, ui::gray(13));
        if (n <= 0) {
            ui::text("预报过期了，等下次同步", ui::W / 2, DAYS_Y + 100, ui::Size::S24, ui::MID, ui::WHITE,
                     middle_center);
            return;
        }
        snprintf(buf, sizeof(buf), "%d 天预报", n);
        ui::text(buf, 32, DAYS_Y, ui::Size::S16, ui::gray(7));
        int lo = 99, hi = -99;
        for (int i = ds; i < w.nd; i++) {
            lo = std::min(lo, w.d_lo[i]);
            hi = std::max(hi, w.d_hi[i]);
        }
        lo = std::min(lo, w.now);
        hi = std::max(hi, w.now);
        if (hi <= lo) hi = lo + 1;
        constexpr int BAR_X = 276, BAR_W = 176;
        auto bx = [&](int v) { return BAR_X + (v - lo) * BAR_W / (hi - lo); };
        bool pops = false;
        for (int i = ds; i < w.nd; i++) pops |= w.d_pop[i] >= 0;
        time_t today = dayStart(time(nullptr));
        for (int k = 0; k < n; k++) {
            int i = ds + k, cy = DAYS_Y + 30 + k * ROW_H + ROW_H / 2;
            if (k == 0) snprintf(buf, sizeof(buf), "今天");
            else if (k == 1) snprintf(buf, sizeof(buf), "明天");
            else {
                time_t d = today + k * 86400 + 3600;
                tm x;
                localtime_r(&d, &x);
                snprintf(buf, sizeof(buf), "周%s", synced::WEEK[x.tm_wday]);
            }
            ui::text(buf, 32, cy, ui::Size::S24, ui::BLACK, ui::WHITE, middle_left);
            icon(w.d_code[i], false, 128, cy + 1, 0.5f);
            if (pops && w.d_pop[i] >= 10) {
                snprintf(buf, sizeof(buf), "%d%%", w.d_pop[i]);
                ui::text(buf, 160, cy, ui::Size::S16, ui::gray(7), ui::WHITE, middle_left);
            }
            snprintf(buf, sizeof(buf), "%d°", w.d_lo[i]);
            ui::text(buf, BAR_X - 12, cy, ui::Size::S24, ui::gray(6), ui::WHITE, middle_right);
            ui::d().fillRoundRect(BAR_X, cy - 4, BAR_W, 8, 4, ui::gray(13));
            ui::d().fillRoundRect(bx(w.d_lo[i]), cy - 4, std::max(8, bx(w.d_hi[i]) - bx(w.d_lo[i])), 8, 4,
                                  ui::BLACK);
            if (k == 0) {  // 今天这一行：标出现在的温度
                ui::d().fillCircle(bx(w.now), cy, 7, ui::WHITE);
                ui::d().fillCircle(bx(w.now), cy, 5, ui::BLACK);
                ui::d().fillCircle(bx(w.now), cy, 2, ui::WHITE);
            }
            snprintf(buf, sizeof(buf), "%d°", w.d_hi[i]);
            ui::text(buf, ui::W - 32, cy, ui::Size::S24, ui::BLACK, ui::WHITE, middle_right);
        }
    }
};

WeatherApp s_weather;

}  // namespace

App* weatherApp() { return &s_weather; }

void weatherSync()
{
    if (s_req.busy() || !net::configured()) return;
    char p[48];
    snprintf(p, sizeof(p), "/v1/weather?hours=%d&days=%d", SYNC_HOURS, SYNC_DAYS);
    s_req.path = p;
    s_req.body.clear();
    D.fallback = false;
    net::submit(&s_req);
}

void weatherPoll()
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
    } else if ((st == 404 || st == 400) && !D.fallback) {  // 旧版小服务不认参数：退回 6 小时 / 3 天
        D.fallback = true;
        s_req.path = "/v1/weather";
        net::submit(&s_req);
        return;
    } else {
        D.err = st;
    }
    std::string().swap(s_req.resp);
    D.version++;
}

int weatherVersion() { return D.version; }

const char* weatherGlance()
{
    loadDisk();
    static char buf[48];
    if (!D.loaded) return net::configured() ? nullptr : "先设 Wi-Fi";
    snprintf(buf, sizeof(buf), "%d° %s", D.w.now, wx(D.w.code).text);
    return buf;
}
