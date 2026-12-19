// 番茄钟：设分钟数 → 专注 → 到点蜂鸣。扣在桌上开始、翻起暂停（加速度计），也可以点按钮。
// 屏幕只按分钟更新；在别的页面时也照常计时，到点自动跳回来。按 HTML 原型 sim/papers3.html 移植。
#include <cstdio>

#include "app.h"
#include "hal.h"
#include "ui.h"

namespace {

enum class St { Idle, Focus, Paused, Done };
constexpr int CX = 270, CY = 400, R0 = 172, R1 = 152;

struct State {
    St st = St::Idle;
    uint32_t end_at = 0;   // hal::now() 毫秒
    uint32_t remain = 0;   // 暂停时剩余毫秒
    int minutes = 25;
    bool loaded = false;
    bool on_screen = false;
    bool need_redraw = false;
    bool by_face = false;  // 这次专注是不是扣下开始的（翻起才暂停）
} P;

void loadSettings()
{
    if (P.loaded) return;
    P.minutes = hal::kvGetInt("pomo_min", 25);
    if (P.minutes < 5 || P.minutes > 60) P.minutes = 25;
    P.loaded = true;
}

int todayCount()
{
    return hal::kvGetInt("pomo_d") == hal::dateKey() ? hal::kvGetInt("pomo_n") : 0;
}

void addToday()
{
    int n = todayCount() + 1;
    hal::kvSetInt("pomo_d", hal::dateKey());
    hal::kvSetInt("pomo_n", n);
}

uint32_t remainMs()
{
    if (P.st == St::Paused) return P.remain;
    uint32_t t = hal::now();
    return P.end_at > t ? P.end_at - t : 0;
}

void start(bool by_face)
{
    P.st = St::Focus;
    P.end_at = hal::now() + (uint32_t)P.minutes * 60000u;
    P.by_face = by_face;
    hal::beep(2400, 80);
}

void resume(bool by_face)
{
    P.st = St::Focus;
    P.end_at = hal::now() + P.remain;
    P.by_face = by_face;
    hal::beep(2400, 80);
}

void pause()
{
    P.remain = remainMs();
    P.st = St::Paused;
    hal::beep(1600, 80);
}

class Pomodoro : public App {
public:
    const char* name() const override { return "番茄钟"; }

    void onEnter() override
    {
        loadSettings();
        P.on_screen = true;
        P.need_redraw = false;
        _motion.reset();
        ui::pageBegin();
        drawAll();
        ui::pageEnd();
    }

    void onLeave() override { P.on_screen = false; }

    void onTouch(int x, int y) override
    {
        switch (P.st) {
            case St::Idle:
                if (ui::hit(x, y, 10, CY - 46, 92, 92)) setMinutes(P.minutes - 5);
                else if (ui::hit(x, y, 438, CY - 46, 92, 92)) setMinutes(P.minutes + 5);
                else if (ui::hit(x, y, 170, 700, 200, 76)) go([] { start(false); });
                break;
            case St::Focus:
                if (ui::hit(x, y, 170, 760, 200, 76)) go(pause);
                break;
            case St::Paused:
                if (ui::hit(x, y, 50, 700, 210, 76)) go([] { resume(false); });
                else if (ui::hit(x, y, 280, 700, 210, 76)) go([] { P.st = St::Idle; hal::click(); });
                break;
            case St::Done:
                if (ui::hit(x, y, 50, 760, 210, 76)) go([] { start(false); });
                else if (ui::hit(x, y, 280, 760, 210, 76)) go([] { P.st = St::Idle; hal::click(); });
                break;
        }
    }

    void onLoop() override
    {
        _motion.update();
        if (_motion.faceChanged()) {
            if (_motion.face() == -1) {  // 扣下
                if (P.st == St::Idle || P.st == St::Done) go([] { start(true); });
                else if (P.st == St::Paused) go([] { resume(true); });
            } else if (P.st == St::Focus && P.by_face) {  // 翻起
                go(pause);
            }
        }
        if (P.need_redraw) {
            P.need_redraw = false;
            onEnter();
            return;
        }
        if (P.st == St::Focus) {
            int shown = (int)((remainMs() + 59999) / 60000);
            if (shown != _shown) {
                ui::partBegin(epd_mode_t::epd_fast);
                ui::d().fillRect(0, CY - R0 - 4, ui::W, 2 * R0 + 8, ui::WHITE);
                drawRing();
                ui::partEnd();
            }
        }
    }

private:
    hal::Motion _motion;
    int _shown = -1;

    void go(void (*action)())
    {
        action();
        onEnter();
    }

    void setMinutes(int m)
    {
        if (m < 5) m = 5;
        if (m > 60) m = 60;
        if (m == P.minutes) return;
        P.minutes = m;
        hal::kvSetInt("pomo_min", m);
        hal::click();
        ui::partBegin(epd_mode_t::epd_fast);
        ui::d().fillRect(CX - 100, CY - 70, 200, 156, ui::WHITE);  // 四角要落在内圆（半径 152）里，别擦到圆环
        char buf[8];
        snprintf(buf, sizeof(buf), "%d", P.minutes);
        ui::number(buf, CX, CY - 12, 2.4f, ui::BLACK, ui::WHITE, middle_center);
        ui::text("分钟", CX, CY + 66, ui::Size::S24, ui::gray(5), ui::WHITE, middle_center);
        ui::partEnd();
    }

    void drawRing()
    {
        auto& g = ui::d();
        char buf[16];
        if (P.st == St::Idle) {
            g.fillArc(CX, CY, R0, R1, 0, 360, ui::gray(12));
            snprintf(buf, sizeof(buf), "%d", P.minutes);
            ui::number(buf, CX, CY - 12, 2.4f, ui::BLACK, ui::WHITE, middle_center);
            ui::text("分钟", CX, CY + 66, ui::Size::S24, ui::gray(5), ui::WHITE, middle_center);
        } else if (P.st == St::Focus || P.st == St::Paused) {
            uint32_t rem = remainMs();
            float frac = 1.0f - (float)rem / ((float)P.minutes * 60000.0f);
            g.fillArc(CX, CY, R0, R1, 0, 360, ui::gray(13));
            if (frac > 0.002f) g.fillArc(CX, CY, R0, R1, -90, -90 + 360 * frac, ui::BLACK);
            _shown = (int)((rem + 59999) / 60000);
            snprintf(buf, sizeof(buf), "%d", _shown);
            ui::number(buf, CX, CY - 12, 2.4f, ui::BLACK, ui::WHITE, middle_center);
            ui::text("分钟后结束", CX, CY + 66, ui::Size::S24, ui::gray(5), ui::WHITE, middle_center);
        } else {
            g.fillCircle(CX, CY, R0, ui::BLACK);
            g.drawWideLine(CX - 70, CY, CX - 20, CY + 50, 11, ui::WHITE);
            g.drawWideLine(CX - 20, CY + 50, CX + 80, CY - 60, 11, ui::WHITE);
        }
    }

    void drawAll()
    {
        ui::header("番茄钟");
        char buf[48];
        snprintf(buf, sizeof(buf), "今日 %d 个", todayCount());
        ui::text(buf, ui::W - 32, 126, ui::Size::S24, ui::DARK, ui::WHITE, top_right);
        drawRing();

        switch (P.st) {
            case St::Idle:
                ui::button(20, CY - 36, 72, 72, "-", false, ui::Size::S48);  // 圆环外沿 x=98…442，按钮放在两侧不压环
                ui::button(448, CY - 36, 72, 72, "+", false, ui::Size::S48);
                ui::text("把设备扣在桌上，开始专注", CX, 640, ui::Size::S24, ui::BLACK, ui::WHITE, middle_center);
                ui::button(170, 700, 200, 76, "开始", true);
                break;
            case St::Focus: {
                auto tm = M5.Rtc.getTime();
                int end_min = tm.hours * 60 + tm.minutes + _shown;
                snprintf(buf, sizeof(buf), "专注到 %02d:%02d", (end_min / 60) % 24, end_min % 60);
                ui::text(buf, CX, 640, ui::Size::S32, ui::BLACK, ui::WHITE, middle_center);
                ui::text(P.by_face ? "翻起来 = 暂停  ·  屏幕只按分钟更新" : "屏幕只按分钟更新", CX, 700,
                         ui::Size::S16, ui::gray(6), ui::WHITE, middle_center);
                ui::button(170, 760, 200, 76, "暂停", false);
                break;
            }
            case St::Paused:
                ui::text("已暂停", CX, 640, ui::Size::S32, ui::BLACK, ui::WHITE, middle_center);
                ui::button(50, 700, 210, 76, "继续", true);
                ui::button(280, 700, 210, 76, "放弃", false);
                break;
            case St::Done:
                ui::text("完成一个番茄", CX, 640, ui::Size::S48, ui::BLACK, ui::WHITE, middle_center);
                ui::text("起来走走，喝口水", CX, 700, ui::Size::S24, ui::gray(5), ui::WHITE, middle_center);
                ui::button(50, 760, 210, 76, "再来一个", true);
                ui::button(280, 760, 210, 76, "好的", false);
                break;
        }
        ui::text("扣下开始 · 翻起暂停 · 离开这页也照常计时", CX, 910, ui::Size::S16, ui::MID, ui::WHITE,
                 top_center);
    }
};

Pomodoro s_pomo;
char s_glance[24];

}  // namespace

App* pomodoroApp() { return &s_pomo; }

const char* pomodoroGlance()
{
    if (P.st == St::Focus) {
        snprintf(s_glance, sizeof(s_glance), "专注中 %d 分", (int)((remainMs() + 59999) / 60000));
    } else {
        snprintf(s_glance, sizeof(s_glance), "今日 %d 个", todayCount());
    }
    return s_glance;
}

uint32_t pomodoroSleepMs(uint32_t limit)
{
    if (P.st != St::Focus) return limit;
    const uint32_t remaining = remainMs();
    return remaining < limit ? remaining : limit;
}

void pomodoroTick()
{
    if (P.st != St::Focus || remainMs() > 0) return;
    P.st = St::Done;
    addToday();
    hal::chimeDone();
    if (P.on_screen) P.need_redraw = true;
    else appOpen(pomodoroApp());
}
