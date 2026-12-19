// 手冲台：选配方 → 调粉量 → 分段计时（倒数提示音）→ 五维打分 → 风味卡。
// 配方、流程和版式按 sim/index.html 里的「手冲台」移植；「喂给小豆」（BLE）暂不做。
#include <cmath>
#include <cstdio>

#include "app.h"
#include "hal.h"
#include "ui.h"

namespace {

struct Step {
    int at;  // 秒
    const char* name;
    float to;  // 注水到总水量的比例
};
struct Recipe {
    const char* name;
    const char* sub;
    int dose, ratio, temp;
    const char* grind;
    int end;  // 总时长（秒）
    const Step* steps;
    int n;
};

const Step V60[] = {{0, "闷蒸", .2f}, {35, "第二段注水", .6f}, {70, "第三段注水", 1}, {110, "等待滴滤", 1}};
const Step K46[] = {{0, "第 1 投 · 甜", .2f}, {45, "第 2 投 · 酸", .4f}, {90, "第 3 投", .6f},
                    {130, "第 4 投", .8f},    {165, "第 5 投 · 浓", 1}};
const Step CLEVER[] = {{0, "一次注满", 1}, {30, "轻搅 3 圈", 1}, {120, "放上杯子开始滤", 1}};
const Recipe RECIPES[] = {
    {"V60 三段式", "清爽明亮 · 新手友好", 15, 15, 92, "中细（白砂糖）", 150, V60, 4},
    {"粕谷哲 4:6", "前 40% 调甜酸，后 60% 调浓淡", 20, 15, 93, "粗（粗砂糖）", 210, K46, 5},
    {"聪明杯浸泡", "不挑手法 · 一次注满", 18, 15, 94, "中（细砂糖）", 180, CLEVER, 3},
};
const char* const DIMS[] = {"酸度", "甜感", "苦感", "醇厚", "余韵"};

enum class Scr { Home, Detail, Brewing, Done, Card };

struct LastBrew {
    uint8_t recipe = 0xFF, dose = 0;
    uint16_t secs = 0;
    uint8_t rating[5] = {};
    int32_t date = 0;
};

void fmtTime(int secs, char* out, size_t n) { snprintf(out, n, "%02d:%02d", secs / 60, secs % 60); }

void drip(int x, int y)
{
    auto& g = ui::d();
    g.drawWideLine(x - 26, y - 20, x + 26, y - 20, 1.5f, ui::BLACK);
    g.drawWideLine(x + 26, y - 20, x + 8, y + 10, 1.5f, ui::BLACK);
    g.drawWideLine(x + 8, y + 10, x - 8, y + 10, 1.5f, ui::BLACK);
    g.drawWideLine(x - 8, y + 10, x - 26, y - 20, 1.5f, ui::BLACK);
    g.drawWideLine(x - 30, y - 20, x + 30, y - 20, 1.5f, ui::BLACK);
    ui::frame(x - 20, y + 16, 40, 28, 6, 3, ui::BLACK);
    g.fillRect(x - 14, y + 30, 28, 8, ui::MID);
}

class Brew : public App {
public:
    const char* name() const override { return "手冲台"; }

    void onEnter() override
    {
        hal::kvGetBlob("brew_last", &_last, sizeof(_last));
        go(_scr == Scr::Brewing ? Scr::Detail : _scr == Scr::Done || _scr == Scr::Card ? Scr::Home : _scr);
    }

    bool onBack() override
    {
        switch (_scr) {
            case Scr::Home: return false;
            case Scr::Brewing: go(Scr::Detail); return true;
            default: go(Scr::Home); return true;
        }
    }

    void onTouch(int x, int y) override
    {
        switch (_scr) {
            case Scr::Home:
                for (int i = 0; i < 3; i++) {
                    if (ui::hit(x, y, 40, 226 + i * 196, 460, 180)) {
                        hal::click();
                        _ri = i;
                        _dose = RECIPES[i].dose;
                        go(Scr::Detail);
                        return;
                    }
                }
                break;
            case Scr::Detail:
                if (ui::hit(x, y, 50, 266, 80, 80)) setDose(_dose - 1);
                else if (ui::hit(x, y, 206, 266, 80, 80)) setDose(_dose + 1);
                else if (ui::hit(x, y, 40, 840, 460, 84)) startBrew();
                break;
            case Scr::Brewing:
                if (ui::hit(x, y, 40, 830, 220, 84)) togglePause();
                else if (ui::hit(x, y, 280, 830, 220, 84)) finishBrew();
                break;
            case Scr::Done:
                for (int i = 0; i < 5; i++)
                    for (int k = 0; k < 5; k++)
                        if (ui::hit(x, y, 200 + k * 64 - 30, 310 + i * 92 - 34, 60, 68) && _rating[i] != k + 1) {
                            hal::click();
                            _rating[i] = k + 1;
                            ui::partBegin(epd_mode_t::epd_fast);
                            drawRatingRow(i);
                            ui::partEnd();
                            return;
                        }
                if (ui::hit(x, y, 40, 830, 460, 84)) makeCard();
                break;
            case Scr::Card:
                if (ui::hit(x, y, 40, 830, 460, 84)) {
                    hal::click();
                    go(Scr::Home);
                }
                break;
        }
    }

    void onLoop() override
    {
        if (_scr != Scr::Brewing || _paused) {
            if (_scr == Scr::Brewing && _invert && hal::now() >= _invert_until) redrawBody(false);
            return;
        }
        const Recipe& r = RECIPES[_ri];
        uint32_t ms = elapsedMs();
        int sec = (int)(ms / 1000);
        if (ms >= (uint32_t)r.end * 1000) {
            finishBrew();
            return;
        }
        int st = stepAt(ms / 1000.0f);
        if (st != _step) {
            _step = st;
            _invert = true;
            _invert_until = hal::now() + 900;
            hal::beep(2000, 400);
            redrawBody(true);
            return;
        }
        if (_step + 1 < r.n) {  // 下一步前 3、2、1 秒各响一下
            int left = (int)ceilf(r.steps[_step + 1].at - ms / 1000.0f);
            if (left >= 1 && left <= 3 && left != _beeped_left) {
                _beeped_left = left;
                hal::beep(2400, 60);
            }
        }
        if (_invert && hal::now() >= _invert_until) {
            redrawBody(false);
            return;
        }
        if (sec != _shown_sec) redrawBody(false);
    }

private:
    Scr _scr = Scr::Home;
    int _ri = 0, _dose = 15;
    // 冲煮计时
    uint32_t _acc_ms = 0, _run_since = 0, _invert_until = 0;
    bool _paused = false, _invert = false;
    int _step = 0, _beeped_left = -1, _shown_sec = -1, _final_secs = 0;
    uint8_t _rating[5] = {3, 3, 3, 3, 3};
    LastBrew _last;

    const Recipe& rec() const { return RECIPES[_ri]; }
    int water() const { return (int)lroundf(_dose * rec().ratio); }

    uint32_t elapsedMs() const { return _acc_ms + (_paused ? 0 : hal::now() - _run_since); }

    int stepAt(float sec) const
    {
        const Recipe& r = rec();
        int i = 0;
        while (i + 1 < r.n && r.steps[i + 1].at <= sec) i++;
        return i;
    }

    void go(Scr s)
    {
        _scr = s;
        ui::pageBegin();
        switch (s) {
            case Scr::Home: drawHome(); break;
            case Scr::Detail: drawDetail(); break;
            case Scr::Brewing: drawBrewing(); break;
            case Scr::Done: drawDone(); break;
            case Scr::Card: drawCard(); break;
        }
        ui::pageEnd();
    }

    void setDose(int d)
    {
        if (d < 10) d = 10;
        if (d > 30) d = 30;
        if (d == _dose) return;
        _dose = d;
        hal::click();
        ui::partBegin(epd_mode_t::epd_fast);
        drawDoseBox();
        drawSteps();
        ui::partEnd();
    }

    void startBrew()
    {
        _acc_ms = 0;
        _run_since = hal::now();
        _paused = false;
        _step = 0;
        _beeped_left = -1;
        _shown_sec = -1;
        _invert = false;
        hal::beep(2000, 400);
        go(Scr::Brewing);
    }

    void togglePause()
    {
        hal::click();
        if (_paused) {
            _run_since = hal::now();
            _paused = false;
        } else {
            _acc_ms += hal::now() - _run_since;
            _paused = true;
        }
        ui::partBegin(epd_mode_t::epd_fast);
        drawBrewButtons();
        ui::partEnd();
        redrawBody(false);
    }

    void finishBrew()
    {
        int secs = (int)(elapsedMs() / 1000);
        if (secs > rec().end) secs = rec().end;
        _final_secs = secs;
        for (auto& v : _rating) v = 3;
        hal::chimeDone();
        go(Scr::Done);
    }

    void makeCard()
    {
        hal::click();
        _last.recipe = _ri;
        _last.dose = _dose;
        _last.secs = _final_secs;
        for (int i = 0; i < 5; i++) _last.rating[i] = _rating[i];
        _last.date = hal::dateKey();
        hal::kvSetBlob("brew_last", &_last, sizeof(_last));
        go(Scr::Card);
    }

    float lastAvg() const
    {
        float s = 0;
        for (int i = 0; i < 5; i++) s += _last.rating[i];
        return s / 5;
    }

    // ---------- 首页 ----------
    void drawHome()
    {
        ui::header("手冲台");
        ui::text("今天冲什么？", 40, 178, ui::Size::S24, ui::DARK);
        char buf[64];
        for (int i = 0; i < 3; i++) {
            const Recipe& r = RECIPES[i];
            int y = 226 + i * 196;
            ui::frame(40, y, 460, 180, 18, 3, ui::BLACK);
            ui::text(r.name, 68, y + 26, ui::Size::S32, ui::BLACK);
            ui::text(r.sub, 68, y + 80, ui::Size::S24, ui::gray(4));
            snprintf(buf, sizeof(buf), "%dg · 1:%d · %d°C", r.dose, r.ratio, r.temp);
            ui::text(buf, 68, y + 130, ui::Size::S24, ui::BLACK);
            fmtTime(r.end, buf, sizeof(buf));
            ui::text(buf, 472, y + 130, ui::Size::S24, ui::DARK, ui::WHITE, top_right);
            drip(444, y + 52);
        }
        ui::d().fillRect(40, 830, 460, 2, ui::LIGHT);
        if (_last.recipe < 3) {
            snprintf(buf, sizeof(buf), "上一杯：%s · %.1f 分", RECIPES[_last.recipe].name, lastAvg());
            ui::text(buf, 40, 852, ui::Size::S24, ui::DARK);
        } else {
            ui::text("还没有冲煮记录", 40, 852, ui::Size::S24, ui::DARK);
        }
    }

    // ---------- 配方详情 ----------
    void drawDoseBox()
    {
        auto& g = ui::d();
        g.fillRoundRect(40, 214, 460, 160, 18, ui::PALE);
        ui::text("粉量", 68, 228, ui::Size::S24, ui::DARK, ui::PALE);
        ui::text("水量", 300, 228, ui::Size::S24, ui::DARK, ui::PALE);
        for (int k = 0; k < 2; k++) {
            int bx = k ? 216 : 60;
            g.fillRoundRect(bx, 276, 60, 60, 12, ui::WHITE);
            ui::frame(bx, 276, 60, 60, 12, 2, ui::BLACK);
            ui::text(k ? "+" : "-", bx + 30, 306, ui::Size::S48, ui::BLACK, ui::WHITE, middle_center);
        }
        char buf[16];
        snprintf(buf, sizeof(buf), "%dg", _dose);
        ui::number(buf, 168, 306, 0.9f, ui::BLACK, ui::PALE, middle_center);
        snprintf(buf, sizeof(buf), "%dg", water());
        ui::number(buf, 300, 306, 0.9f, ui::BLACK, ui::PALE, middle_left);
        snprintf(buf, sizeof(buf), "1:%d", rec().ratio);
        ui::text(buf, 472, 306, ui::Size::S24, ui::DARK, ui::PALE, middle_right);
    }

    void drawSteps()
    {
        const Recipe& r = rec();
        ui::d().fillRect(0, 600, ui::W, 220, ui::WHITE);
        char buf[32];
        for (int i = 0; i < r.n; i++) {
            int y = 610 + i * 40;
            fmtTime(r.steps[i].at, buf, sizeof(buf));
            ui::text(buf, 40, y, ui::Size::S24, ui::DARK);
            ui::text(r.steps[i].name, 130, y, ui::Size::S24, ui::BLACK);
            snprintf(buf, sizeof(buf), "→ %dg", (int)lroundf(r.steps[i].to * water()));
            ui::text(buf, 500, y, ui::Size::S24, ui::BLACK, ui::WHITE, top_right);
        }
    }

    void drawDetail()
    {
        const Recipe& r = rec();
        ui::header(r.name);
        ui::text(r.sub, 32, 172, ui::Size::S24, ui::DARK);
        drawDoseBox();
        char buf[32];
        fmtTime(r.end, buf, sizeof(buf));
        char temp[16];
        snprintf(temp, sizeof(temp), "%d°C", r.temp);
        const char* rows[3][2] = {{"水温", temp}, {"研磨", r.grind}, {"总时长", buf}};
        for (int i = 0; i < 3; i++) {
            int y = 404 + i * 50;
            ui::text(rows[i][0], 40, y, ui::Size::S24, ui::DARK);
            ui::text(rows[i][1], 500, y, ui::Size::S24, ui::BLACK, ui::WHITE, top_right);
            ui::d().fillRect(40, y + 36, 460, 2, ui::PALE);
        }
        ui::text("步骤", 40, 570, ui::Size::S24, ui::DARK);
        drawSteps();
        ui::button(40, 840, 460, 84, "开始冲煮", true, ui::Size::S32);
    }

    // ---------- 冲煮中 ----------
    void drawBrewButtons()
    {
        ui::d().fillRect(30, 826, 480, 92, ui::WHITE);
        ui::button(40, 830, 220, 84, _paused ? "继续" : "暂停", false, ui::Size::S32);
        ui::button(280, 830, 220, 84, "结束", true, ui::Size::S32);
    }

    void drawBrewHead()
    {
        char buf[32];
        ui::d().fillRect(300, 36, 220, 36, ui::WHITE);
        snprintf(buf, sizeof(buf), "第 %d / %d 步", _step + 1, rec().n);
        ui::text(buf, ui::W - 32, 40, ui::Size::S24, ui::DARK, ui::WHITE, top_right);
    }

    void drawBrewBody()
    {
        auto& g = ui::d();
        const Recipe& r = rec();
        uint32_t ms = elapsedMs();
        float el = ms / 1000.0f;
        _shown_sec = (int)(ms / 1000);
        char buf[64];

        fmtTime(_shown_sec, buf, sizeof(buf));
        ui::number(buf, ui::W / 2, 205, 2.2f, ui::BLACK, ui::WHITE, middle_center);
        ui::text(_paused ? "已暂停" : "已用时", ui::W / 2, 292, ui::Size::S24, ui::MID, ui::WHITE, middle_center);

        const Step& cur = r.steps[_step];
        const Step* next = _step + 1 < r.n ? &r.steps[_step + 1] : nullptr;
        uint32_t box = _invert ? ui::BLACK : ui::PALE, fg = _invert ? ui::WHITE : ui::BLACK,
                 fg2 = _invert ? ui::LIGHT : ui::DARK;
        g.fillRoundRect(40, 330, 460, 250, 22, box);
        ui::text(cur.name, 72, 360, ui::Size::S48, fg, box);
        int target = (int)lroundf(cur.to * water());
        int prev_to = _step ? (int)lroundf(r.steps[_step - 1].to * water()) : 0;
        snprintf(buf, sizeof(buf), target > prev_to ? "注水至 %dg" : "保持 %dg", target);
        ui::text(buf, 72, 440, ui::Size::S48, fg, box);
        int left = (int)ceilf((next ? next->at : r.end) - el);
        snprintf(buf, sizeof(buf), next ? "%d 秒后下一步" : "%d 秒后完成", left);
        ui::text(buf, 72, 530, ui::Size::S24, fg2, box);

        // 时间轴
        const int x0 = 40, x1 = 500, ty = 640;
        g.fillRect(x0, ty, x1 - x0, 8, ui::LIGHT);
        float frac = el / r.end;
        if (frac > 1) frac = 1;
        g.fillRect(x0, ty, (int)((x1 - x0) * frac), 8, ui::BLACK);
        for (int i = 0; i < r.n; i++) {
            int x = x0 + (x1 - x0) * r.steps[i].at / r.end;
            g.fillRect(x - 2, ty - 10, 4, 28, ui::BLACK);
        }
        ui::text("0:00", x0, ty + 34, ui::Size::S16, ui::MID);
        fmtTime(r.end, buf, sizeof(buf));
        ui::text(buf, x1, ty + 34, ui::Size::S16, ui::MID, ui::WHITE, top_right);

        if (next) {
            char t[8];
            fmtTime(next->at, t, sizeof(t));
            if (next->to > cur.to)
                snprintf(buf, sizeof(buf), "下一步  %s  %s → %dg", t, next->name, (int)lroundf(next->to * water()));
            else
                snprintf(buf, sizeof(buf), "下一步  %s  %s", t, next->name);
            ui::text(buf, 40, 740, ui::Size::S24, ui::DARK);
        }
    }

    void redrawBody(bool step_changed)
    {
        if (_invert && hal::now() >= _invert_until) _invert = false;
        ui::partBegin(step_changed || !_invert ? epd_mode_t::epd_fast : epd_mode_t::epd_fastest);
        if (step_changed) drawBrewHead();
        ui::d().fillRect(0, 140, ui::W, 670, ui::WHITE);
        drawBrewBody();
        ui::partEnd();
    }

    void drawBrewing()
    {
        ui::backButton();
        drawBrewHead();
        drawBrewBody();
        drawBrewButtons();
    }

    // ---------- 打分 ----------
    void drawRatingRow(int i)
    {
        auto& g = ui::d();
        int y = 310 + i * 92;
        g.fillRect(0, y - 40, ui::W, 80, ui::WHITE);
        ui::text(DIMS[i], 40, y, ui::Size::S32, ui::BLACK, ui::WHITE, middle_left);
        for (int k = 0; k < 5; k++) {
            int x = 200 + k * 64;
            g.fillCircle(x, y, 22, ui::BLACK);
            if (k >= _rating[i]) g.fillCircle(x, y, 19, ui::WHITE);
        }
    }

    void drawDone()
    {
        ui::backButton();
        ui::text("冲好了", 40, 100, ui::Size::S48, ui::BLACK);
        char buf[96], t[8];
        fmtTime(_final_secs, t, sizeof(t));
        snprintf(buf, sizeof(buf), "%s · %dg / %dg · %s", rec().name, _dose, water(), t);
        ui::text(buf, 40, 172, ui::Size::S24, ui::DARK);
        ui::text("这杯怎么样？点圆点打分", 40, 228, ui::Size::S24, ui::BLACK);
        for (int i = 0; i < 5; i++) drawRatingRow(i);
        ui::button(40, 830, 460, 84, "生成风味卡", true, ui::Size::S32);
    }

    // ---------- 风味卡 ----------
    void drawCard()
    {
        auto& g = ui::d();
        ui::backButton();
        ui::text("风味卡", 40, 100, ui::Size::S48, ui::BLACK);
        char buf[96], t[8];
        snprintf(buf, sizeof(buf), "%04ld-%02ld-%02ld", (long)(_last.date / 10000), (long)(_last.date / 100 % 100),
                 (long)(_last.date % 100));
        ui::text(buf, 500, 116, ui::Size::S24, ui::DARK, ui::WHITE, top_right);
        fmtTime(_last.secs, t, sizeof(t));
        snprintf(buf, sizeof(buf), "%s · %dg / %dg · %s", RECIPES[_last.recipe].name, _last.dose,
                 (int)lroundf(_last.dose * RECIPES[_last.recipe].ratio), t);
        ui::text(buf, 40, 172, ui::Size::S24, ui::DARK);

        const int cx = 270, cy = 440, R = 160;
        auto pt = [&](int i, float rr, int& x, int& y) {
            float a = -M_PI / 2 + i * 2 * M_PI / 5;
            x = cx + (int)lroundf(cosf(a) * rr);
            y = cy + (int)lroundf(sinf(a) * rr);
        };
        // 评分多边形（从中心切成三角形填充）
        for (int i = 0; i < 5; i++) {
            int x0, y0, x1, y1;
            pt(i, R * _last.rating[i] / 5.0f, x0, y0);
            pt((i + 1) % 5, R * _last.rating[(i + 1) % 5] / 5.0f, x1, y1);
            g.fillTriangle(cx, cy, x0, y0, x1, y1, ui::LIGHT);
        }
        for (int ring = 1; ring <= 5; ring++) {
            for (int i = 0; i < 5; i++) {
                int x0, y0, x1, y1;
                pt(i, R * ring / 5.0f, x0, y0);
                pt((i + 1) % 5, R * ring / 5.0f, x1, y1);
                g.drawWideLine(x0, y0, x1, y1, 1, ring == 5 ? ui::MID : ui::gray(11));
            }
        }
        for (int i = 0; i < 5; i++) {
            int x0, y0, x1, y1;
            pt(i, R * _last.rating[i] / 5.0f, x0, y0);
            pt((i + 1) % 5, R * _last.rating[(i + 1) % 5] / 5.0f, x1, y1);
            g.drawWideLine(x0, y0, x1, y1, 2, ui::BLACK);
            int lx, ly;
            pt(i, R + 46, lx, ly);
            snprintf(buf, sizeof(buf), "%s %d", DIMS[i], _last.rating[i]);
            ui::text(buf, lx, ly, ui::Size::S24, ui::BLACK, ui::WHITE, middle_center);
        }
        snprintf(buf, sizeof(buf), "%.1f", lastAvg());
        ui::number(buf, ui::W / 2, 712, 2.0f, ui::BLACK, ui::WHITE, middle_center);
        ui::text("综合", ui::W / 2, 776, ui::Size::S24, ui::MID, ui::WHITE, middle_center);
        ui::button(40, 830, 460, 84, "回手冲台", true, ui::Size::S32);
    }
};

Brew s_brew;

}  // namespace

App* brewApp() { return &s_brew; }
