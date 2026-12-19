// 硬件自检：屏幕、触摸、陀螺仪、SD 卡、电池、RTC、蜂鸣器，一页看完。
#include <cmath>
#include <cstdio>

#include "app.h"
#include "hal.h"
#include "ui.h"

namespace {

constexpr int ROW_Y = 200, ROW_H = 78, LABEL_X = 32, VALUE_X = 150;
enum Row { R_SCREEN, R_TOUCH, R_IMU, R_SD, R_SD2, R_BAT, R_RTC, R_COUNT };
const char* LABELS[R_COUNT] = {"屏幕", "触摸", "陀螺仪", "SD 卡", "", "电池", "时钟"};
constexpr int BTN_Y = 780, BTN_H = 90;

class SysCheck : public App {
public:
    const char* name() const override { return "硬件自检"; }

    void onEnter() override
    {
        ui::pageBegin();
        ui::header("硬件自检");
        ui::text("v0.12", ui::W - 32, 130, ui::Size::S24, ui::MID, ui::WHITE, top_right);
        for (int i = 0; i < R_COUNT; i++) {
            ui::text(LABELS[i], LABEL_X, rowY(i), ui::Size::S24, ui::MID);
            ui::d().fillRect(LABEL_X, rowY(i) + ROW_H - 26, ui::W - 64, 1, ui::PALE);
        }
        char buf[64];
        snprintf(buf, sizeof(buf), "%d×%d · 16 级灰", (int)ui::d().width(), (int)ui::d().height());
        value(R_SCREEN, buf);
        value(R_TOUCH, "点屏幕任意位置");
        drawSd();
        drawLive(true);
        ui::button(32, BTN_Y, 220, BTN_H, "响一下", false);
        ui::button(ui::W - 252, BTN_Y, 220, BTN_H, "重读 SD 卡", false);
        ui::pageEnd();
    }

    void onTouch(int x, int y) override
    {
        if (ui::hit(x, y, 32, BTN_Y, 220, BTN_H)) {
            hal::beep(2000, 120);
            return;
        }
        if (ui::hit(x, y, ui::W - 252, BTN_Y, 220, BTN_H)) {
            hal::click();
            hal::sdRefresh();
            ui::partBegin();
            drawSd();
            ui::partEnd();
            return;
        }
        char buf[48];
        snprintf(buf, sizeof(buf), "x = %d   y = %d", x, y);
        ui::partBegin(epd_mode_t::epd_fastest);
        value(R_TOUCH, buf);
        ui::partEnd();
    }

    void onLoop() override
    {
        M5.Imu.update();
        float ax, ay, az;
        if (M5.Imu.getAccel(&ax, &ay, &az)) {
            float dev = fabsf(sqrtf(ax * ax + ay * ay + az * az) - 1.0f);
            if (dev > 0.9f) _shake_until = M5.millis() + 800;
            _ax = ax; _ay = ay; _az = az;
        }
        if (M5.millis() - _last_live > 1000) {
            ui::partBegin(epd_mode_t::epd_fastest);
            drawLive(false);
            ui::partEnd();
        }
    }

private:
    float _ax = 0, _ay = 0, _az = 0;
    uint32_t _shake_until = 0, _last_live = 0;

    static int rowY(int i) { return ROW_Y + i * ROW_H; }

    static void value(int row, const char* s, uint32_t color = ui::BLACK)
    {
        ui::d().fillRect(VALUE_X, rowY(row) - 4, ui::W - VALUE_X - 32, 40, ui::WHITE);
        ui::text(s, VALUE_X, rowY(row), ui::Size::S24, color);
    }

    void drawSd()
    {
        const auto& sd = hal::sd();
        char buf[64];
        if (!sd.mounted) {
            value(R_SD, "没读到卡（没插或不是 FAT32）", ui::DARK);
            value(R_SD2, "");
            return;
        }
        snprintf(buf, sizeof(buf), "%s · %s", sd.type.c_str(), sd.name.c_str());
        value(R_SD, buf);
        snprintf(buf, sizeof(buf), "可用 %.1f/%.1fGB · 根目录 %d 项", sd.free / 1e9, sd.total / 1e9,
                 sd.root_entries);
        value(R_SD2, buf);
    }

    void drawLive(bool first)
    {
        _last_live = M5.millis();
        char buf[64];
        bool shaking = M5.millis() < _shake_until;
        snprintf(buf, sizeof(buf), "%+.2f %+.2f %+.2f g%s", _ax, _ay, _az, shaking ? "  摇动!" : "");
        value(R_IMU, buf);

        int pct = hal::batteryPercent();
        snprintf(buf, sizeof(buf), "%d%% · %.2fV%s", pct, hal::batteryMilliVolt() / 1000.0f,
                 hal::isCharging() ? " · 充电中" : "");
        value(R_BAT, buf);

        auto dt = M5.Rtc.getDateTime();
        snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d", dt.date.year, dt.date.month, dt.date.date,
                 dt.time.hours, dt.time.minutes, dt.time.seconds);
        value(R_RTC, buf);
        (void)first;
    }
};

SysCheck s_check;

}  // namespace

App* sysCheckApp() { return &s_check; }
