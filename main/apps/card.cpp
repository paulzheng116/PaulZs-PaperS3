// 每日日签：大号日期 + 一句古文 + 宜忌。每天按日期自动换，摇一摇换一签。
// 句子、宜忌和版式按 HTML 原型 sim/papers3.html 移植。
#include <esp_random.h>

#include <cstdio>

#include "app.h"
#include "hal.h"
#include "ui.h"

namespace {

struct Quote {
    const char* text;
    const char* src;
};
const Quote QUOTES[] = {
    {"学而不思则罔，思而不学则殆。", "《论语·为政》"},
    {"工欲善其事，必先利其器。", "《论语·卫灵公》"},
    {"知之者不如好之者，好之者不如乐之者。", "《论语·雍也》"},
    {"合抱之木，生于毫末；九层之台，起于累土。", "《道德经》"},
    {"大巧若拙，大辩若讷。", "《道德经》"},
    {"吾生也有涯，而知也无涯。", "《庄子·养生主》"},
    {"不积跬步，无以至千里。", "《荀子·劝学》"},
    {"博观而约取，厚积而薄发。", "苏轼"},
    {"采菊东篱下，悠然见南山。", "陶渊明《饮酒》"},
    {"行到水穷处，坐看云起时。", "王维《终南别业》"},
    {"纸上得来终觉浅，绝知此事要躬行。", "陆游"},
    {"问渠那得清如许？为有源头活水来。", "朱熹《观书有感》"},
};
constexpr int NQ = sizeof(QUOTES) / sizeof(QUOTES[0]);
const char* const YI[] = {"出图", "手冲", "读书", "早睡", "整理桌面", "散步", "备份", "画草图", "断舍离", "看展"};
const char* const JI[] = {"开会", "加需求", "熬夜", "改 logo", "临时改稿", "刷手机", "拖延", "喝第四杯咖啡"};
const char* const WEEK[] = {"日", "一", "二", "三", "四", "五", "六"};

struct CardSave {
    int32_t day = 0;
    uint8_t q = 0, yi[2] = {0, 1}, ji[2] = {0, 1}, no = 1;
};

int randInt(int n) { return (int)(esp_random() % (uint32_t)n); }

class Card : public App {
public:
    const char* name() const override { return "日签"; }

    void onEnter() override
    {
        _motion.reset();
        loadToday();
        ui::pageBegin();
        draw();
        ui::pageEnd();
    }

    void onTouch(int x, int y) override
    {
        if (ui::hit(x, y, 0, 890, ui::W, 70)) newCard();
    }

    void onLoop() override
    {
        _motion.update();
        if (_motion.shakeStarted()) newCard();
        // 过了午夜自动换成新一天的签
        if (hal::now() - _last_check > 60000) {
            _last_check = hal::now();
            if (hal::dateKey() != _c.day) onEnter();
        }
    }

private:
    CardSave _c;
    hal::Motion _motion;
    uint32_t _last_check = 0;

    void loadToday()
    {
        int k = hal::dateKey();
        if (hal::kvGetBlob("card", &_c, sizeof(_c)) && _c.day == k && _c.q < NQ) return;
        auto d = M5.Rtc.getDate();
        int day = hal::dayOfYear(d.year, d.month, d.date);
        _c.day = k;
        _c.q = day % NQ;
        _c.yi[0] = day % 10;
        _c.yi[1] = (day * 3 + 1) % 10;
        _c.ji[0] = day % 8;
        _c.ji[1] = (day * 5 + 2) % 8;
        if (_c.yi[0] == _c.yi[1]) _c.yi[1] = (day + 4) % 10;
        if (_c.ji[0] == _c.ji[1]) _c.ji[1] = (day + 3) % 8;
        _c.no = day % 100 + 1;
        hal::kvSetBlob("card", &_c, sizeof(_c));
    }

    void newCard()
    {
        int q = _c.q;
        while (q == _c.q) q = randInt(NQ);
        _c.q = q;
        _c.yi[0] = randInt(10);
        do { _c.yi[1] = randInt(10); } while (_c.yi[1] == _c.yi[0]);
        _c.ji[0] = randInt(8);
        do { _c.ji[1] = randInt(8); } while (_c.ji[1] == _c.ji[0]);
        _c.no = randInt(100) + 1;
        hal::kvSetBlob("card", &_c, sizeof(_c));
        hal::beep(2400, 60);
        ui::pageBegin();
        draw();
        ui::pageEnd();
    }

    void draw()
    {
        auto& g = ui::d();
        auto d = M5.Rtc.getDate();
        int doy = hal::dayOfYear(d.year, d.month, d.date);
        char buf[64];

        ui::backButton();
        snprintf(buf, sizeof(buf), "%d · 第 %d 天", d.year, doy);
        ui::text(buf, ui::W / 2, 40, ui::Size::S24, ui::gray(6), ui::WHITE, top_center);
        snprintf(buf, sizeof(buf), "第 %d 签", _c.no);
        ui::text(buf, ui::W - 32, 40, ui::Size::S24, ui::gray(6), ui::WHITE, top_right);

        snprintf(buf, sizeof(buf), "%d", d.date);
        ui::number(buf, ui::W / 2, 225, 4.0f, ui::BLACK, ui::WHITE, middle_center);
        snprintf(buf, sizeof(buf), "%d月 · 星期%s", d.month, WEEK[d.weekDay % 7]);
        ui::text(buf, ui::W / 2, 360, ui::Size::S24, ui::gray(3), ui::WHITE, middle_center);
        g.fillRect(240, 398, 60, 3, ui::BLACK);

        const Quote& q = QUOTES[_c.q];
        char lines[5][96];
        int n = ui::wrap(q.text, ui::Size::S48, 420, lines, 5);
        int qy = 420 + (330 - (n * 62 + 48)) / 2;
        for (int i = 0; i < n; i++)
            ui::text(lines[i], ui::W / 2, qy + i * 62, ui::Size::S48, ui::BLACK, ui::WHITE, top_center);
        // 出处前的破折号：efont 没有「—」，画一条短线代替
        int sy = qy + n * 62 + 18, sw = ui::textWidth(q.src, ui::Size::S24);
        ui::text(q.src, 480, sy, ui::Size::S24, ui::gray(5), ui::WHITE, top_right);
        g.fillRect(480 - sw - 40, sy + 11, 30, 2, ui::gray(5));

        for (int i = 0; i < 2; i++) {
            int x = 30 + i * 248, y = 770;
            bool solid = i == 0;
            ui::frame(x, y, 232, 110, 16, 2, ui::gray(10));
            if (solid) g.fillCircle(x + 46, y + 55, 26, ui::BLACK);
            else g.fillArc(x + 46, y + 55, 26, 23, 0, 360, ui::BLACK);
            ui::text(solid ? "宜" : "忌", x + 46, y + 55, ui::Size::S24, solid ? ui::WHITE : ui::BLACK,
                     solid ? ui::BLACK : ui::WHITE, middle_center);
            const char* a = solid ? YI[_c.yi[0]] : JI[_c.ji[0]];
            const char* b = solid ? YI[_c.yi[1]] : JI[_c.ji[1]];
            // 框内可用宽度约 134px，「喝第四杯咖啡」这种长词退到小一号
            auto fit = [](const char* s) { return ui::textWidth(s, ui::Size::S24) <= 134 ? ui::Size::S24 : ui::Size::S16; };
            ui::text(a, x + 88, y + 36, fit(a), ui::BLACK, ui::WHITE, middle_left);
            ui::text(b, x + 88, y + 74, fit(b), ui::BLACK, ui::WHITE, middle_left);
        }
        ui::text("摇一摇换一签（或点这里）", ui::W / 2, 915, ui::Size::S16, ui::MID, ui::WHITE, top_center);
    }
};

Card s_card;

}  // namespace

App* cardApp() { return &s_card; }
