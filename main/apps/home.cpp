// 首页：日期时间 + 电量 + 锁 + 12 个应用格子（1-bit 像素图标 + 名字 + 一行状态）；底部进硬件自检、Wi-Fi、壁纸。
// 右上角的锁点一下进锁屏；停在首页 3 分钟没碰也自动锁（口袋里乱按不会点开应用）。
// 格子样式定在 Figma「Paper S3 · 首页像素图标」方案 A：无框，图标放大 3 倍，按下时图标和名字反白。
#include <cstdio>
#include <cstring>
#include <initializer_list>

#include <ctime>

#include "app.h"
#include "hal.h"
#include "home_icons.h"
#include "net.h"
#include "ui.h"

namespace {

struct Tile {
    const char* name;
    App* (*open)();          // nullptr = 还没做
    const char* (*glance)();  // 格子上的一行小字，可为 nullptr
    const char* sub;          // 没有 glance 时显示的固定小字
    const uint32_t* icon;     // 32×32 像素图标
};

const Tile TILES[] = {
    {"读书", readApp, readGlance, "本地书库", icons::READ},
    {"Token", tokenApp, tokenGlance, "点开同步", icons::TOKEN},
    {"日历", calApp, calGlance, "点开同步", icons::CAL},
    {"提醒", remindApp, remindGlance, "点开同步", icons::REMIND},
    {"日签", cardApp, nullptr, "每天一句", icons::CARD},
    {"吃什么", eatApp, nullptr, "摇一摇", icons::EAT},
    {"木鱼", muyuApp, muyuGlance, nullptr, icons::MUYU},
    {"摇骰子", diceApp, nullptr, "1-5 颗", icons::DICE},
    {"番茄钟", pomodoroApp, pomodoroGlance, nullptr, icons::POMODORO},
    {"天气", weatherApp, weatherGlance, "点开同步", icons::WEATHER},
    {"数独", sudokuApp, nullptr, "三档难度", icons::SUDOKU},
    {"手冲台", brewApp, nullptr, "3 个配方", icons::BREW},
};
constexpr int COLS = 3;
constexpr int TILE_W = 180, TILE_H = 154, GRID_Y = 248;  // 三列铺满 540 宽，四行到 y=864
constexpr int ICON_SCALE = 3, ICON = icons::N * ICON_SCALE;  // 图标 96×96
constexpr int NAME_Y = ICON + 4, NAME_H = 30, SUB_CY = NAME_Y + NAME_H + 14;
constexpr int FOOTER_Y = 890;
// 底部三个入口的文字左边 x 和点击范围（[起, 止)）
constexpr int FT_CHECK_X = 32, FT_WIFI_X = 196, FT_WALL_X = 324;
constexpr int FT_WIFI_HIT = 176, FT_WALL_HIT = 304, FT_END_HIT = 420;
// 右上角的锁：图标放大 2 倍（64×64），点击范围比图标大一圈
constexpr int LOCK_SCALE = 2, LOCK_SIZE = icons::N * LOCK_SCALE;
constexpr int LOCK_X = ui::W - 32 - LOCK_SIZE, LOCK_Y = 112;
constexpr int LOCK_HIT_X = 400, LOCK_HIT_Y = 80, LOCK_HIT_H = 142;
constexpr uint32_t AUTO_LOCK_MS = 3 * 60 * 1000;  // 停在首页这么久没碰就锁
constexpr int SYNC_EVERY_S = 30 * 60;  // 停在首页时，Token / 日历 / 提醒 / 天气每半小时后台同步一次
constexpr int TILE_TOKEN = 1, TILE_CAL = 2, TILE_REMIND = 3, TILE_WEATHER = 9;

const char* WEEK[] = {"日", "一", "二", "三", "四", "五", "六"};

class Home : public App {
public:
    const char* name() const override { return "首页"; }
    bool hasBack() const override { return false; }

    void onEnter() override
    {
        ui::pageBegin();
        drawClock();
        drawLock();
        ui::d().fillRect(32, 226, ui::W - 64, 3, ui::BLACK);
        for (int i = 0; i < 12; i++) drawTile(i);
        ui::text("硬件自检 >", FT_CHECK_X, FOOTER_Y, ui::Size::S24, ui::DARK);
        ui::text("Wi-Fi >", FT_WIFI_X, FOOTER_Y, ui::Size::S24, ui::DARK);
        ui::text("壁纸 >", FT_WALL_X, FOOTER_Y, ui::Size::S24, ui::DARK);
        ui::text("v0.12", ui::W - 32, FOOTER_Y, ui::Size::S24, ui::MID, ui::WHITE, top_right);
        ui::pageEnd();
        _last_touch = hal::now();
        _seen = calVersion() + remindVersion() + weatherVersion() + tokenVersion();
        backgroundSync(false);
    }

    void onTouch(int x, int y) override
    {
        _last_touch = hal::now();
        if (ui::hit(x, y, LOCK_HIT_X, LOCK_HIT_Y, ui::W - LOCK_HIT_X, LOCK_HIT_H)) {
            hal::click();
            ui::partBegin(epd_mode_t::epd_fast);  // 按下反白，和格子一样
            ui::d().fillRect(LOCK_X, LOCK_Y, LOCK_SIZE, LOCK_SIZE, ui::BLACK);
            drawIcon(icons::LOCK, LOCK_X, LOCK_Y, ui::WHITE, LOCK_SCALE);
            ui::partEnd();
            ui::d().waitDisplay();
            appOpen(lockApp());
            return;
        }
        if (ui::hit(x, y, 0, FOOTER_Y - 20, FT_WIFI_HIT, 70)) {
            hal::click();
            appOpen(sysCheckApp());
            return;
        }
        if (ui::hit(x, y, FT_WIFI_HIT, FOOTER_Y - 20, FT_WALL_HIT - FT_WIFI_HIT, 70)) {
            hal::click();
            appOpen(wifiApp());
            return;
        }
        if (ui::hit(x, y, FT_WALL_HIT, FOOTER_Y - 20, FT_END_HIT - FT_WALL_HIT, 70)) {
            hal::click();
            appOpen(wallpaperApp());
            return;
        }
        for (int i = 0; i < 12; i++) {
            int tx, ty;
            tilePos(i, tx, ty);
            if (ui::hit(x, y, tx, ty, TILE_W, TILE_H)) {
                hal::click();
                // 按下反白：纯黑白，快刷一下再进应用
                ui::partBegin(epd_mode_t::epd_fast);
                drawTile(i, true);
                ui::partEnd();
                ui::d().waitDisplay();
                appOpen(TILES[i].open ? TILES[i].open() : placeholderApp(TILES[i].name));
                return;
            }
        }
    }

    void onSwipe(int) override { _last_touch = hal::now(); }

    void onLoop() override
    {
        if (hal::now() - _last_touch >= AUTO_LOCK_MS) {
            appOpen(lockApp());
            return;
        }
        // 每分钟只局部刷新时间区域
        auto t = M5.Rtc.getTime();
        if (t.minutes != _last_min) {
            ui::partBegin(epd_mode_t::epd_fast);
            ui::d().fillRect(0, 0, LOCK_HIT_X, 222, ui::WHITE);  // 锁图标不动，不用重画
            ui::d().fillRect(LOCK_HIT_X, 0, ui::W - LOCK_HIT_X, LOCK_Y - 4, ui::WHITE);
            drawClock();
            ui::partEnd();
            // 过了零点：日历图标换日期
            if (M5.Rtc.getDate().date != _cal_day) redrawTiles({TILE_CAL});
        }
        // 后台同步回来了：只局刷联网的几格
        calPoll();
        remindPoll();
        weatherPoll();
        tokenPoll();
        int v = calVersion() + remindVersion() + weatherVersion() + tokenVersion();
        if (v != _seen) {
            _seen = v;
            redrawTiles({TILE_TOKEN, TILE_CAL, TILE_REMIND, TILE_WEATHER});
        }
        backgroundSync(false);
    }

private:
    int _last_min = -1;
    int _cal_day = -1;  // 日历图标上画的是几号
    int _seen = 0;
    time_t _last_sync = 0;
    uint32_t _last_touch = 0;

    void backgroundSync(bool force)
    {
        if (!net::configured()) return;
        time_t now = time(nullptr);
        if (!force && _last_sync && now - _last_sync < SYNC_EVERY_S) return;
        _last_sync = now;
        calSync();
        remindSync();
        weatherSync();
        tokenSync();
    }

    static void tilePos(int i, int& x, int& y)
    {
        x = (i % COLS) * TILE_W;
        y = GRID_Y + (i / COLS) * TILE_H;
    }

    // 局刷几格（状态行是灰字，用 epd_text）
    void redrawTiles(std::initializer_list<int> ids)
    {
        ui::partBegin(epd_mode_t::epd_text);
        for (int i : ids) {
            int tx, ty;
            tilePos(i, tx, ty);
            ui::d().fillRect(tx, ty, TILE_W, TILE_H, ui::WHITE);
            drawTile(i);
        }
        ui::partEnd();
    }

    // 1-bit 图标按行程画成色块，每个像素放大 scale 倍
    static void drawIcon(const uint32_t* rows, int x, int y, uint32_t fg, int scale = ICON_SCALE)
    {
        for (int r = 0; r < icons::N; r++) {
            uint32_t v = rows[r];
            int c = 0;
            while (c < icons::N) {
                if (!(v & (0x80000000u >> c))) { c++; continue; }
                int c0 = c;
                while (c < icons::N && (v & (0x80000000u >> c))) c++;
                ui::d().fillRect(x + c0 * scale, y + r * scale, (c - c0) * scale, scale, fg);
            }
        }
    }

    // 日历图标上的当天日期：5×7 点阵放大 2 倍，在图标里水平居中
    void drawCalDay(int x, int y, uint32_t fg)
    {
        _cal_day = M5.Rtc.getDate().date;
        char buf[12];
        snprintf(buf, sizeof(buf), "%d", _cal_day % 100);
        int n = strlen(buf);
        int px = (icons::N - (n * 10 + (n - 1) * 2)) / 2;  // 每个数字 10 宽，间隔 2
        for (int k = 0; k < n; k++, px += 12) {
            const uint8_t* g = icons::DIGIT57[buf[k] - '0'];
            for (int rr = 0; rr < 7; rr++)
                for (int cc = 0; cc < 5; cc++)
                    if (g[rr] & (0x10 >> cc))
                        ui::d().fillRect(x + (px + cc * 2) * ICON_SCALE, y + (icons::CAL_DIGIT_Y + rr * 2) * ICON_SCALE,
                                         2 * ICON_SCALE, 2 * ICON_SCALE, fg);
        }
    }

    void drawClock()
    {
        auto dt = M5.Rtc.getDateTime();
        _last_min = dt.time.minutes;
        char buf[48];
        snprintf(buf, sizeof(buf), "%d月%d日 周%s", dt.date.month, dt.date.date, WEEK[dt.date.weekDay % 7]);
        ui::text(buf, 32, 40, ui::Size::S32, ui::BLACK);

        int pct = hal::batteryPercent();
        if (pct >= 0) snprintf(buf, sizeof(buf), "%s%d%%", hal::isCharging() ? "充电 " : "", pct);
        else snprintf(buf, sizeof(buf), "--");
        ui::text(buf, ui::W - 32, 44, ui::Size::S24, ui::DARK, ui::WHITE, top_right);

        snprintf(buf, sizeof(buf), "%02d:%02d", dt.time.hours, dt.time.minutes);
        ui::number(buf, 28, 96, 2.2f);
    }

    static void drawLock() { drawIcon(icons::LOCK, LOCK_X, LOCK_Y, ui::BLACK, LOCK_SCALE); }

    // 无框格子：图标 + 名字 + 一行状态；pressed = 图标和名字反白（只在按下时局刷用）
    void drawTile(int i, bool pressed = false)
    {
        int x, y;
        tilePos(i, x, y);
        const Tile& t = TILES[i];
        uint32_t fg = t.open ? ui::BLACK : ui::LIGHT;
        uint32_t bg = ui::WHITE;
        int ix = x + (TILE_W - ICON) / 2;
        if (pressed) {
            fg = ui::WHITE;
            bg = ui::BLACK;
            ui::d().fillRect(ix, y, ICON, ICON, bg);
        }
        drawIcon(t.icon, ix, y, fg);
        if (t.icon == icons::CAL) drawCalDay(ix, y, fg);

        int bw = ui::textWidth(t.name, ui::Size::S24) + 16;
        if (pressed) ui::d().fillRect(x + (TILE_W - bw) / 2, y + NAME_Y, bw, NAME_H, bg);
        ui::text(t.name, x + TILE_W / 2, y + NAME_Y + NAME_H / 2, ui::Size::S24, fg, bg, middle_center);
        if (pressed) return;  // 状态行不变，不用重画

        const char* sub = t.glance ? t.glance() : nullptr;
        if (!sub) sub = t.sub;  // glance 没内容时用固定小字
        if (sub) ui::text(sub, x + TILE_W / 2, y + SUB_CY, ui::Size::S16, ui::gray(6), ui::WHITE, middle_center);
    }
};

class Placeholder : public App {
public:
    const char* name() const override { return _name; }
    void set(const char* n) { _name = n; }
    void onEnter() override
    {
        ui::pageBegin();
        ui::header(_name);
        ui::text("这个功能还没做", 32, 230, ui::Size::S32, ui::DARK);
        ui::text("按清单一个一个加，", 32, 300, ui::Size::S24, ui::MID);
        ui::text("每加一个就烧录一次。", 32, 340, ui::Size::S24, ui::MID);
        ui::pageEnd();
    }

private:
    const char* _name = "";
};

Home s_home;
Placeholder s_placeholder;

}  // namespace

App* homeApp() { return &s_home; }

App* placeholderApp(const char* name)
{
    s_placeholder.set(name);
    return &s_placeholder;
}
