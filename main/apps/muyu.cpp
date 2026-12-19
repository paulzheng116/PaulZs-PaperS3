// 敲木鱼：点屏幕或敲桌子 +1 功德，蜂鸣器「嗒」一声。按 HTML 原型 sim/papers3.html 移植。
#include <cstdio>

#include "app.h"
#include "hal.h"
#include "ui.h"

namespace {

constexpr int CX = 260, CY = 590;           // 木鱼中心
constexpr int DYN_Y = 205, DYN_H = 565;     // 敲一下要重画的区域（功德数 + 木鱼 + 槌）
constexpr int STATS_Y = 800;
constexpr uint32_t REFRESH_GAP_MS = 220;    // 墨水屏局刷跟不上连敲：最多 220ms 刷一次，中间合并

void fmtThousands(int32_t v, char* out, size_t n)
{
    char raw[16];
    snprintf(raw, sizeof(raw), "%ld", (long)v);
    int len = 0;
    while (raw[len]) len++;
    size_t o = 0;
    for (int i = 0; i < len && o + 2 < n; i++) {
        out[o++] = raw[i];
        int left = len - 1 - i;
        if (left > 0 && left % 3 == 0) out[o++] = ',';
    }
    out[o] = 0;
}

class Muyu : public App {
public:
    const char* name() const override { return "敲木鱼"; }

    void onEnter() override
    {
        load();
        _motion.reset();
        _mallet = false;
        _flash_until = 0;
        _dirty = false;
        ui::pageBegin();
        ui::header("敲木鱼");
        drawDynamic();
        drawStats();
        ui::text("点屏幕或敲桌子（敲桌子在试验，灵敏度待调）", ui::W / 2, 905, ui::Size::S16, ui::MID, ui::WHITE,
                 top_center);
        ui::pageEnd();
    }

    void onLeave() override
    {
        if (_save_pending) save();
    }

    void onTouch(int x, int y) override
    {
        if (ui::hit(x, y, 30, 300, 480, 480)) knock();
    }

    void onLoop() override
    {
        _motion.update();
        if (_motion.knocked()) knock();

        uint32_t t = hal::now();
        if (_mallet && t >= _mallet_until) {
            _mallet = false;
            _dirty = true;
        }
        if (_flash_shown && t >= _flash_until) _dirty = true;
        if (_dirty && t - _last_refresh >= REFRESH_GAP_MS) {
            _dirty = false;
            _last_refresh = t;
            ui::partBegin(epd_mode_t::epd_fastest);
            ui::d().fillRect(0, DYN_Y, ui::W, DYN_H, ui::WHITE);
            drawDynamic();
            drawStats();
            ui::partEnd();
        }
        if (_save_pending && t - _last_knock > 1500) save();
    }

    const char* glance()
    {
        load();
        char num[20];
        fmtThousands(_total, num, sizeof(num));
        snprintf(_glance, sizeof(_glance), "功德 %s", num);
        return _glance;
    }

private:
    int32_t _total = 0, _today = 0, _day = 0;
    bool _loaded = false, _save_pending = false;
    bool _mallet = false, _dirty = false, _flash_shown = false;
    uint32_t _mallet_until = 0, _flash_until = 0, _last_knock = 0, _last_refresh = 0;
    int _combo = 0;
    char _glance[32] = "";
    hal::Motion _motion;

    void load()
    {
        if (_loaded) return;
        _total = hal::kvGetInt("fish_total");
        _today = hal::kvGetInt("fish_today");
        _day = hal::kvGetInt("fish_day");
        _loaded = true;
        rollDay();
    }

    void rollDay()
    {
        int k = hal::dateKey();
        if (k != _day) {
            _day = k;
            _today = 0;
        }
    }

    void save()
    {
        hal::kvSetInt("fish_total", _total);
        hal::kvSetInt("fish_today", _today);
        hal::kvSetInt("fish_day", _day);
        _save_pending = false;
    }

    void knock()
    {
        uint32_t t = hal::now();
        rollDay();
        _total++;
        _today++;
        _combo = (t - _last_knock < 700) ? _combo + 1 : 1;
        _last_knock = t;
        _flash_until = t + 450;
        _mallet = true;
        _mallet_until = t + 170;
        _dirty = true;
        _save_pending = true;
        hal::beep(1800, 22);
    }

    void drawDynamic()
    {
        auto& g = ui::d();
        ui::text("功德", ui::W / 2, 186, ui::Size::S24, ui::MID, ui::WHITE, top_center);
        char num[20];
        fmtThousands(_total, num, sizeof(num));
        ui::number(num, ui::W / 2, 222, 1.6f, ui::BLACK, ui::WHITE, top_center);

        _flash_shown = hal::now() < _flash_until;
        if (_flash_shown) {
            char buf[48];
            if (_combo >= 5) snprintf(buf, sizeof(buf), "功德 +1  连击 x%d", _combo);
            else snprintf(buf, sizeof(buf), "功德 +1");
            ui::text(buf, ui::W / 2, 350, ui::Size::S32, ui::gray(3), ui::WHITE, middle_center);
        }

        // 木鱼本体
        g.fillEllipse(CX + 6, CY + 128, 190, 18, ui::gray(13));
        g.fillEllipse(CX, CY, 190, 132, ui::BLACK);
        g.fillEllipse(CX, CY, 182, 124, ui::gray(6));
        g.fillArc(CX, CY, 150, 144, 200, 250, ui::gray(10));
        g.fillArc(CX, CY, 120, 115, 205, 245, ui::gray(9));
        g.fillRoundRect(CX - 150, CY + 20, 250, 26, 13, ui::BLACK);
        g.fillCircle(CX + 150, CY - 40, 14, ui::gray(3));

        // 木槌：敲下 / 抬起
        if (_mallet) {
            g.drawWideLine(CX + 210, CY - 250, CX + 80, CY - 128, 7, ui::gray(2));
            g.fillEllipse(CX + 70, CY - 132, 34, 24, ui::gray(1));
        } else {
            g.drawWideLine(CX + 250, CY - 300, CX + 150, CY - 196, 7, ui::gray(2));
            g.fillEllipse(CX + 140, CY - 196, 34, 24, ui::gray(1));
        }
    }

    void drawStats()
    {
        ui::d().fillRect(0, STATS_Y - 4, ui::W, 40, ui::WHITE);
        char t1[20], t2[20], buf[64];
        fmtThousands(_today, t1, sizeof(t1));
        fmtThousands(_total, t2, sizeof(t2));
        snprintf(buf, sizeof(buf), "今日 %s  ·  总计 %s", t1, t2);
        ui::text(buf, ui::W / 2, STATS_Y, ui::Size::S24, ui::gray(5), ui::WHITE, top_center);
    }
};

Muyu s_muyu;

}  // namespace

App* muyuApp() { return &s_muyu; }
const char* muyuGlance() { return s_muyu.glance(); }
