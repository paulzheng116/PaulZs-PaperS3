// 摇骰子：摇一摇设备（陀螺仪加速度计）或点「掷一次」；1–5 颗。
#include <esp_random.h>

#include <cmath>
#include <cstdio>
#include <cstring>

#include "app.h"
#include "hal.h"
#include "ui.h"

namespace {

constexpr int AREA_X = 32, AREA_Y = 240, AREA_W = ui::W - 64, AREA_H = 380;
constexpr int TOTAL_Y = 650;
constexpr int CTRL_Y = 750, CTRL_H = 90;
constexpr int ROLL_Y = 860;

// 摇动判定：合加速度偏离 1g 超过阈值算在摇；停下 350ms 后出结果
constexpr float SHAKE_G = 0.9f;
constexpr uint32_t SETTLE_MS = 350;

class Dice : public App {
public:
    const char* name() const override { return "摇骰子"; }

    void onEnter() override
    {
        if (!_has_result) roll(false);
        ui::pageBegin();
        ui::header("摇骰子");
        ui::text("摇一摇设备，或点「掷一次」", 32, 180, ui::Size::S24, ui::MID);
        drawDice();
        drawTotal();
        drawControls();
        ui::button(32, ROLL_Y, ui::W - 64, CTRL_H, "掷一次", true);
        ui::pageEnd();
    }

    void onTouch(int x, int y) override
    {
        if (ui::hit(x, y, 32, CTRL_Y, 110, CTRL_H) && _count > 1) {
            _count--;
            hal::click();
            roll(true);
        } else if (ui::hit(x, y, ui::W - 142, CTRL_Y, 110, CTRL_H) && _count < 5) {
            _count++;
            hal::click();
            roll(true);
        } else if (ui::hit(x, y, 32, ROLL_Y, ui::W - 64, CTRL_H)) {
            roll(true);
        }
    }

    void onLoop() override
    {
        M5.Imu.update();
        float ax, ay, az;
        if (!M5.Imu.getAccel(&ax, &ay, &az)) return;
        float dev = fabsf(sqrtf(ax * ax + ay * ay + az * az) - 1.0f);
        uint32_t now = M5.millis();

        if (dev > SHAKE_G) {
            if (!_shaking) {
                _shaking = true;
                ui::partBegin(epd_mode_t::epd_fastest);
                ui::d().fillRect(AREA_X, AREA_Y, AREA_W, AREA_H, ui::WHITE);
                ui::text("哗啦哗啦……", ui::W / 2, AREA_Y + AREA_H / 2, ui::Size::S48, ui::DARK, ui::WHITE,
                         middle_center);
                ui::partEnd();
            }
            _last_shake = now;
            if (now - _last_tick > 90) {
                hal::beep(2400 + (esp_random() % 1200), 15);
                _last_tick = now;
            }
        } else if (_shaking && now - _last_shake > SETTLE_MS) {
            _shaking = false;
            roll(true);
        }
    }

private:
    int _count = 2;
    int _val[5] = {1, 1, 1, 1, 1};
    int _prev[5] = {};
    int _prev_count = 0;
    bool _has_result = false;
    bool _shaking = false;
    uint32_t _last_shake = 0, _last_tick = 0;

    void roll(bool redraw)
    {
        if (_has_result) {
            for (int i = 0; i < 5; i++) _prev[i] = _val[i];
            _prev_count = _count;
        }
        for (int i = 0; i < _count; i++) _val[i] = 1 + esp_random() % 6;
        _has_result = true;
        if (!redraw) return;

        hal::beep(1800, 60);
        ui::partBegin(epd_mode_t::epd_fast);
        drawDice();
        drawTotal();
        drawControls();
        ui::partEnd();
    }

    // 骰子布局：1–2 颗一排；3 颗一排；4 颗 2×2；5 颗上 3 下 2
    void drawDice()
    {
        ui::d().fillRect(AREA_X, AREA_Y, AREA_W, AREA_H, ui::WHITE);
        int s, rows[2], nrow;
        if (_count <= 2) { s = 190; rows[0] = _count; nrow = 1; }
        else if (_count == 3) { s = 140; rows[0] = 3; nrow = 1; }
        else if (_count == 4) { s = 160; rows[0] = 2; rows[1] = 2; nrow = 2; }
        else { s = 140; rows[0] = 3; rows[1] = 2; nrow = 2; }
        int gap = 24;
        int total_h = nrow * s + (nrow - 1) * gap;
        int y = AREA_Y + (AREA_H - total_h) / 2;
        int k = 0;
        for (int r = 0; r < nrow; r++) {
            int n = rows[r];
            int row_w = n * s + (n - 1) * gap;
            int x = AREA_X + (AREA_W - row_w) / 2;
            for (int c = 0; c < n; c++, k++) drawDie(x + c * (s + gap), y, s, _val[k]);
            y += s + gap;
        }
    }

    static void drawDie(int x, int y, int s, int v)
    {
        auto& g = ui::d();
        int r = s / 7;
        g.fillRoundRect(x, y, s, s, r, ui::WHITE);
        for (int k = 0; k < 5; k++) g.drawRoundRect(x + k, y + k, s - 2 * k, s - 2 * k, r - k, ui::BLACK);
        int pr = s / 11;
        auto pip = [&](float fx, float fy) { g.fillCircle(x + (int)(s * fx), y + (int)(s * fy), pr, ui::BLACK); };
        const float L = 0.27f, M = 0.5f, R = 0.73f;
        if (v % 2 == 1) pip(M, M);
        if (v >= 2) { pip(L, L); pip(R, R); }
        if (v >= 4) { pip(R, L); pip(L, R); }
        if (v == 6) { pip(L, M); pip(R, M); }
    }

    void drawTotal()
    {
        ui::d().fillRect(0, TOTAL_Y - 10, ui::W, 90, ui::WHITE);
        int sum = 0;
        for (int i = 0; i < _count; i++) sum += _val[i];
        char buf[32];
        snprintf(buf, sizeof(buf), "合计 %d", sum);
        ui::text(buf, ui::W / 2, TOTAL_Y + 20, ui::Size::S48, ui::BLACK, ui::WHITE, middle_center);
        if (_prev_count > 0) {
            char p[64] = "上一把 ";
            for (int i = 0; i < _prev_count; i++) {
                char d[8];
                snprintf(d, sizeof(d), i ? "·%d" : "%d", _prev[i]);
                strlcat(p, d, sizeof(p));
            }
            ui::text(p, ui::W / 2, TOTAL_Y + 64, ui::Size::S16, ui::MID, ui::WHITE, middle_center);
        }
    }

    void drawControls()
    {
        ui::d().fillRect(0, CTRL_Y, ui::W, CTRL_H, ui::WHITE);
        ui::button(32, CTRL_Y, 110, CTRL_H, "-", false);
        ui::button(ui::W - 142, CTRL_Y, 110, CTRL_H, "+", false);
        char buf[16];
        snprintf(buf, sizeof(buf), "%d 颗", _count);
        ui::text(buf, ui::W / 2, CTRL_Y + CTRL_H / 2, ui::Size::S32, ui::BLACK, ui::WHITE, middle_center);
    }
};

Dice s_dice;

}  // namespace

App* diceApp() { return &s_dice; }
