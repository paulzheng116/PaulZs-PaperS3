// 锁屏：首页右上角的锁点一下，或停在首页 3 分钟没碰，就进来。
// 顶上 240 高留白放时间日期（每分钟局刷），下面 540×720 是壁纸（首页右下角的壁纸图标上传，没有就画默认样子），
// 底下滑轨压在壁纸上。
// 只认一种解锁：按住滑轨左端的圆钮、一路拖到右端。中途松手、出轨、两指以上、触摸点乱跳都作废，
// 口袋里乱按、布料蹭过去都解不开。锁着时番茄钟到点不跳出来（照样响），解锁后再去番茄钟。
// 留白高度、滑轨位置要和网页 wallpaper_page.h 里的 TOP / TRACK 一致（网页拿来预览构图）。
#include <M5Unified.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "app.h"
#include "debug.h"
#include "hal.h"
#include "home_icons.h"
#include "ui.h"

namespace {
constexpr int TOP = 240;  // 顶上留白（时间日期），壁纸从这往下
constexpr int TRACK_X = 30, TRACK_Y = 850, TRACK_W = 480, TRACK_H = 80, TRACK_R = 40;
constexpr int KNOB_R = 30;
constexpr int KNOB_X0 = TRACK_X + TRACK_R;            // 圆钮起点（圆心）
constexpr int KNOB_X1 = TRACK_X + TRACK_W - TRACK_R;  // 终点
constexpr int KNOB_CY = TRACK_Y + TRACK_H / 2;
constexpr int GRAB = 56;           // 按下点离圆心这么近才算按住圆钮
constexpr int OFF_TRACK = 90;      // 手指离滑轨中线超过这么多算出轨
constexpr int MAX_STEP = 140;      // 两次采样之间跳太远：触摸误报，作废
constexpr int UNLOCK_AT = KNOB_X1 - 12;
constexpr uint32_t MIN_MS = 150;   // 起点到终点快过这个：不像手拖的，不算
constexpr uint32_t DRAW_EVERY = 120;  // 拖动时圆钮最多这么久局刷一次
constexpr int ICON_SCALE = 5;      // 没有壁纸时中间的大锁

const char* HINT = "滑动解锁";
const char* WEEK[] = {"日", "一", "二", "三", "四", "五", "六"};

class Lock : public App {
public:
    const char* name() const override { return "锁屏"; }
    bool hasBack() const override { return false; }

    void onEnter() override
    {
        _checkDelay = 1000;
        _lastCheck = hal::now();
        _engaged = true;
        _drag = false;
        _knob = KNOB_X0;
        _was = true;  // 进来时手指可能还按着（点锁图标那一下）：先等松开
        ui::pageBegin();
        if (!wallpaperDraw(0, TOP, 1)) drawDefault();
        _last_min = _lastDate = -1;
        drawClock(M5.Rtc.getDateTime());
        drawTrack(KNOB_X0, true);
        ui::pageEnd();
    }

    void onLoop() override
    {
        gesture();
        if (!_engaged || _drag || hal::now() - _lastCheck < _checkDelay) return;
        _lastCheck = hal::now();
        m5::rtc_datetime_t dt;
        _checkDelay = 1000;
        if (!M5.Rtc.getDateTime(&dt)) return;
        // 距整分还早时跳过 I²C 读取，最后一秒再复查。
        if (dt.time.seconds >= 0 && dt.time.seconds < 58) _checkDelay = (59 - dt.time.seconds) * 1000u;
        if (dt.time.hours * 60 + dt.time.minutes != _last_min || dt.date.month * 100 + dt.date.date != _lastDate) {
            ui::partBegin(epd_mode_t::epd_fast);
            drawClock(dt);
            ui::partEnd();
        }
    }

    // 锁着时别的页面要出来：记下，解锁后再去
    bool swallow(App* next)
    {
        if (!_engaged) return false;
        if (next != this) _after = next;
        return true;
    }

private:
    uint32_t _lastCheck = 0, _checkDelay = 1000;
    bool _engaged = false;
    App* _after = nullptr;
    int _last_min = -1, _lastDate = -1;
    // 拖动状态
    bool _drag = false, _was = false;
    int _grab_dx = 0, _lx = 0, _knob = KNOB_X0;
    uint32_t _t0 = 0, _drawn = 0;

    void gesture()
    {
        int x = 0, y = 0, n = 0;
        bool pressed;
        if (dbg::dragSample(x, y, pressed)) {
            n = pressed ? 1 : 0;
        } else {
            auto t = M5.Touch.getDetail();
            pressed = t.isPressed();
            x = t.x;
            y = t.y;
            n = M5.Touch.getCount();
        }
        uint32_t now = hal::now();
        if (!_drag) {
            // 只认「新按下、单指、按在圆钮上」
            if (pressed && !_was && n == 1 && abs(x - KNOB_X0) <= GRAB && abs(y - KNOB_CY) <= GRAB) {
                _drag = true;
                _grab_dx = x - KNOB_X0;
                _lx = x;
                _t0 = now;
                _drawn = now;
            }
        } else if (!pressed || n != 1 || abs(y - KNOB_CY) > OFF_TRACK || abs(x - _lx) > MAX_STEP) {
            cancel();
        } else {
            _lx = x;
            int k = std::max(KNOB_X0, std::min(KNOB_X1, x - _grab_dx));
            if (k >= UNLOCK_AT && now - _t0 >= MIN_MS) {
                unlock();
                return;
            }
            if (k != _knob && now - _drawn >= DRAW_EVERY) {
                ui::partBegin(epd_mode_t::epd_fastest);  // 滑轨里只有黑白
                drawTrack(k, false);
                ui::partEnd();
                _knob = k;
                _drawn = now;
            }
        }
        _was = pressed;
    }

    void cancel()
    {
        _drag = false;
        if (_knob == KNOB_X0) return;
        _knob = KNOB_X0;
        ui::partBegin(epd_mode_t::epd_text);  // 提示字是灰的，快刷波形画不出来
        drawTrack(KNOB_X0, false);
        ui::partEnd();
    }

    void unlock()
    {
        hal::click();
        _engaged = false;
        _drag = false;
        App* next = _after ? _after : homeApp();
        _after = nullptr;
        appOpen(next);
    }

    void drawClock(const m5::rtc_datetime_t& dt)
    {
        int minute = dt.time.hours * 60 + dt.time.minutes;
        ui::clockTime(minute, (ui::W - ui::CLOCK_WIDTH) / 2, 56, _last_min);
        _last_min = minute;
        int date = dt.date.month * 100 + dt.date.date;
        if (date == _lastDate) return;
        if (_lastDate >= 0) ui::d().fillRect(0, 160, ui::W, 48, ui::WHITE);
        _lastDate = date;
        char buf[48];
        snprintf(buf, sizeof(buf), "%d月%d日 周%s", dt.date.month, dt.date.date, WEEK[dt.date.weekDay % 7]);
        ui::text(buf, ui::W / 2, 164, ui::Size::S32, ui::BLACK, ui::WHITE, top_center);
    }

    // full = 连外框一起画；拖动时只重画框里面
    void drawTrack(int kx, bool full)
    {
        auto& d = ui::d();
        if (full) {
            d.fillRoundRect(TRACK_X, TRACK_Y, TRACK_W, TRACK_H, TRACK_R, ui::WHITE);
            ui::frame(TRACK_X, TRACK_Y, TRACK_W, TRACK_H, TRACK_R, 3, ui::BLACK);
        } else {
            d.fillRoundRect(TRACK_X + 3, TRACK_Y + 3, TRACK_W - 6, TRACK_H - 6, TRACK_R - 3, ui::WHITE);
        }
        if (kx == KNOB_X0)
            ui::text(HINT, TRACK_X + TRACK_W / 2 + KNOB_R, KNOB_CY, ui::Size::S24, ui::gray(6), ui::WHITE, middle_center);
        d.fillCircle(kx, KNOB_CY, KNOB_R, ui::BLACK);
        d.drawWideLine(kx - 6, KNOB_CY - 12, kx + 6, KNOB_CY, 2.5f, ui::WHITE);
        d.drawWideLine(kx + 6, KNOB_CY, kx - 6, KNOB_CY + 12, 2.5f, ui::WHITE);
    }

    // 没有壁纸：白底 + 中间一把大像素锁 + 一行提示
    void drawDefault()
    {
        const int s = ICON_SCALE, size = icons::N * s;
        const int x = (ui::W - size) / 2, y = 330;
        for (int r = 0; r < icons::N; r++) {
            uint32_t v = icons::LOCK[r];
            int c = 0;
            while (c < icons::N) {
                if (!(v & (0x80000000u >> c))) { c++; continue; }
                int c0 = c;
                while (c < icons::N && (v & (0x80000000u >> c))) c++;
                ui::d().fillRect(x + c0 * s, y + r * s, (c - c0) * s, s, ui::BLACK);
            }
        }
        ui::text("点首页右下角的图片图标换壁纸", ui::W / 2, y + size + 40, ui::Size::S24, ui::gray(7), ui::WHITE, top_center);
    }
};

Lock s_lock;
}  // namespace

App* lockApp() { return &s_lock; }

bool lockSwallow(App* next) { return s_lock.swallow(next); }
