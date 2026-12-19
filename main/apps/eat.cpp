// 吃什么：按时段（早 / 午 / 晚 / 夜宵）摇一摇随机选，避开最近吃过的。
// 菜单和交互按 HTML 原型 sim/papers3.html 移植。
#include <esp_random.h>

#include <cstdio>
#include <cstring>

#include "app.h"
#include "hal.h"
#include "ui.h"

namespace {

const char* const BREAKFAST[] = {"肠粉", "猪肠粉配豆浆", "蒸饺", "煎饼果子", "牛肉粿条汤", "白粥油条"};
const char* const LUNCH[] = {"猪脚饭", "烧腊双拼饭", "潮汕牛肉粿条", "黄焖鸡米饭", "兰州拉面",
                             "螺蛳粉", "煲仔饭",     "麻辣烫",       "咖喱饭",     "轻食沙拉"};
const char* const DINNER[] = {"椰子鸡", "潮汕牛肉火锅", "烤鱼", "湘菜小炒", "砂锅粥", "寿司", "韩式烤肉", "酸菜鱼"};
const char* const SUPPER[] = {"生蚝烧烤", "砂锅粥", "云吞面", "炒河粉", "糖水", "关东煮"};

struct Meal {
    const char* name;
    const char* const* items;
    int n;
};
const Meal MEALS[] = {
    {"早餐", BREAKFAST, 6}, {"午餐", LUNCH, 10}, {"晚餐", DINNER, 8}, {"夜宵", SUPPER, 6},
};

constexpr int TAB_Y = 186, TAB_W = 110, TAB_H = 56, TAB_GAP = 10, TAB_X0 = 35;
constexpr int BODY_Y = 244, BODY_H = 492;  // 中间结果区（标签页底边 242 以下）
constexpr int HIST_Y = 750;
constexpr int HIST_MAX = 6;

int randInt(int n) { return (int)(esp_random() % (uint32_t)n); }

// 最近吃过：存 (时段 << 4 | 序号)
struct History {
    uint8_t count = 0;
    uint8_t items[HIST_MAX] = {};
};

class Eat : public App {
public:
    const char* name() const override { return "吃什么"; }

    void onEnter() override
    {
        if (!hal::kvGetBlob("eat_hist", &_hist, sizeof(_hist)) || _hist.count > HIST_MAX) _hist = History();
        _meal = mealNow();
        _result = -1;
        _rolling = false;
        _motion.reset();
        ui::pageBegin();
        ui::header("吃什么");
        drawTabs();
        drawBody();
        drawHistory();
        ui::text("摇一摇 · 会避开最近吃过的", ui::W / 2, 910, ui::Size::S16, ui::MID, ui::WHITE, top_center);
        ui::pageEnd();
    }

    void onTouch(int x, int y) override
    {
        if (_rolling) return;
        for (int i = 0; i < 4; i++) {
            if (ui::hit(x, y, TAB_X0 + i * (TAB_W + TAB_GAP), TAB_Y, TAB_W, TAB_H) && i != _meal) {
                hal::click();
                _meal = i;
                _result = -1;
                ui::partBegin(epd_mode_t::epd_fast);
                drawTabs();
                drawBody();
                ui::partEnd();
                return;
            }
        }
        if (_result < 0) {
            if (ui::hit(x, y, 170, 610, 200, 72)) startRoll();
        } else {
            if (ui::hit(x, y, 50, 580, 210, 80)) accept();
            else if (ui::hit(x, y, 280, 580, 210, 80)) startRoll();
        }
    }

    void onLoop() override
    {
        _motion.update();
        if (_motion.shakeStarted() && !_rolling) startRoll();
        if (_rolling && hal::now() >= _next_step) step();
    }

private:
    int _meal = 0, _result = -1, _alt[2] = {0, 0};
    bool _rolling = false;
    int _roll_n = 0, _roll_show = 0;
    uint32_t _next_step = 0;
    History _hist;
    hal::Motion _motion;

    static int mealNow()
    {
        int h = M5.Rtc.getTime().hours;
        return (h < 5 || h >= 21) ? 3 : h < 10 ? 0 : h < 15 ? 1 : 2;
    }

    const Meal& meal() const { return MEALS[_meal]; }

    bool recentlyEaten(int idx) const
    {
        uint8_t code = (uint8_t)(_meal << 4 | idx);
        for (int i = _hist.count - 2; i < _hist.count; i++)  // 只避开最近两顿
            if (i >= 0 && _hist.items[i] == code) return true;
        return false;
    }

    void startRoll()
    {
        _rolling = true;
        _roll_n = 0;
        _next_step = 0;
    }

    void step()
    {
        const Meal& m = meal();
        if (_roll_n < 4) {
            _roll_show = randInt(m.n);
            _roll_n++;
            _next_step = hal::now() + (_roll_n < 4 ? 140 : 160);
            hal::beep(3000, 12);
            ui::partBegin(epd_mode_t::epd_fastest);
            ui::d().fillRect(0, BODY_Y, ui::W, BODY_H, ui::WHITE);
            ui::text(m.items[_roll_show], ui::W / 2, 450, dishSize(m.items[_roll_show]), ui::gray(6), ui::WHITE,
                     middle_center);
            ui::text("摇…", ui::W / 2, 540, ui::Size::S24, ui::MID, ui::WHITE, middle_center);
            ui::partEnd();
            return;
        }
        // 出结果：避开当前结果和最近两顿
        int pool[16], np = 0;
        for (int i = 0; i < m.n; i++)
            if (i != _result && !recentlyEaten(i)) pool[np++] = i;
        _result = np ? pool[randInt(np)] : randInt(m.n);
        do { _alt[0] = randInt(m.n); } while (_alt[0] == _result);
        do { _alt[1] = randInt(m.n); } while (_alt[1] == _result || _alt[1] == _alt[0]);
        _rolling = false;
        hal::beep(2400, 60);
        ui::partBegin(epd_mode_t::epd_quality);
        drawBody();
        ui::partEnd();
    }

    void accept()
    {
        if (_hist.count == HIST_MAX) {
            memmove(_hist.items, _hist.items + 1, HIST_MAX - 1);
            _hist.count--;
        }
        _hist.items[_hist.count++] = (uint8_t)(_meal << 4 | _result);
        hal::kvSetBlob("eat_hist", &_hist, sizeof(_hist));
        hal::beep(2400, 60);
        _result = -1;
        ui::partBegin(epd_mode_t::epd_fast);
        drawBody();
        drawHistory();
        ui::partEnd();
    }

    static ui::Size dishSize(const char* s)
    {
        return ui::textWidth(s, ui::Size::S72) <= 480 ? ui::Size::S72 : ui::Size::S48;
    }

    void drawTabs()
    {
        for (int i = 0; i < 4; i++) {
            int x = TAB_X0 + i * (TAB_W + TAB_GAP);
            ui::d().fillRect(x, TAB_Y, TAB_W, TAB_H, ui::WHITE);
            ui::button(x, TAB_Y, TAB_W, TAB_H, MEALS[i].name, i == _meal);
        }
    }

    void drawBowl(int cx, int cy)
    {
        auto& g = ui::d();
        // 热气
        for (int k = -1; k <= 1; k++) {
            int x = cx + k * 44;
            g.drawWideLine(x, cy - 40, x + 10, cy - 70, 3, ui::gray(8));
            g.drawWideLine(x + 10, cy - 70, x, cy - 100, 3, ui::gray(8));
        }
        g.fillArc(cx, cy, 0, 120, 0, 180, ui::BLACK);           // 碗身
        g.fillRoundRect(cx - 132, cy - 10, 264, 20, 10, ui::BLACK);  // 碗沿
        g.fillRoundRect(cx - 44, cy + 112, 88, 18, 8, ui::BLACK);    // 碗底
        g.drawWideLine(cx + 40, cy - 16, cx + 140, cy - 130, 5, ui::gray(4));  // 筷子（顶端别伸进标签页）
        g.drawWideLine(cx + 72, cy - 12, cx + 166, cy - 112, 5, ui::gray(4));
    }

    void drawBody()
    {
        ui::d().fillRect(0, BODY_Y, ui::W, BODY_H, ui::WHITE);
        const Meal& m = meal();
        if (_result < 0) {
            drawBowl(ui::W / 2, 405);
            ui::text("摇一摇", ui::W / 2, 575, ui::Size::S48, ui::BLACK, ui::WHITE, middle_center);
            ui::button(170, 620, 200, 72, "帮我选", false);
            return;
        }
        ui::text("就吃", ui::W / 2, 310, ui::Size::S24, ui::gray(6), ui::WHITE, middle_center);
        ui::text(m.items[_result], ui::W / 2, 400, dishSize(m.items[_result]), ui::BLACK, ui::WHITE, middle_center);
        char buf[96];
        snprintf(buf, sizeof(buf), "或者 %s · %s", m.items[_alt[0]], m.items[_alt[1]]);
        ui::text(buf, ui::W / 2, 485, ui::Size::S24, ui::gray(5), ui::WHITE, middle_center);
        ui::button(50, 580, 210, 80, "就它了", true);
        ui::button(280, 580, 210, 80, "换一个", false);
    }

    void drawHistory()
    {
        ui::d().fillRect(0, HIST_Y, ui::W, 120, ui::WHITE);
        ui::text("最近吃过", 30, HIST_Y, ui::Size::S24, ui::gray(6));
        if (_hist.count == 0) {
            ui::text("还没有记录，点「就它了」会记下来", 30, HIST_Y + 50, ui::Size::S16, ui::MID);
            return;
        }
        int x = 30;
        for (int i = _hist.count - 1; i >= 0 && i >= _hist.count - 4; i--) {
            int mi = _hist.items[i] >> 4, ii = _hist.items[i] & 15;
            if (mi > 3 || ii >= MEALS[mi].n) continue;
            const char* s = MEALS[mi].items[ii];
            int w = ui::textWidth(s, ui::Size::S24) + 28;
            if (x + w > ui::W - 20) break;
            ui::frame(x, HIST_Y + 42, w, 44, 22, 2, ui::gray(9));
            ui::text(s, x + w / 2, HIST_Y + 64, ui::Size::S24, ui::gray(3), ui::WHITE, middle_center);
            x += w + 10;
        }
    }
};

Eat s_eat;

}  // namespace

App* eatApp() { return &s_eat; }
