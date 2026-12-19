// 数独：本机现场生成（保证唯一解），三档难度；点格子再点数字；冲突格标灰；进度掉电保存。
#include <esp_log.h>
#include <esp_random.h>

#include <cstdio>
#include <cstring>

#include "app.h"
#include "hal.h"
#include "ui.h"

namespace {

// ---------- 生成器 ----------
uint16_t candidates(const uint8_t* g, int i)
{
    int r = i / 9, c = i % 9, br = r / 3 * 3, bc = c / 3 * 3;
    uint16_t used = 0;
    for (int k = 0; k < 9; k++) {
        used |= 1 << g[r * 9 + k];
        used |= 1 << g[k * 9 + c];
        used |= 1 << g[(br + k / 3) * 9 + bc + k % 3];
    }
    return (uint16_t)(~used & 0x3FE);  // 第 1–9 位
}

// 数解的个数，数到 limit 就停（limit=2 用来判唯一解）
int countSolutions(uint8_t* g, int limit)
{
    int best = -1, best_n = 10;
    uint16_t best_mask = 0;
    for (int i = 0; i < 81; i++) {
        if (g[i]) continue;
        uint16_t m = candidates(g, i);
        int n = __builtin_popcount(m);
        if (n == 0) return 0;
        if (n < best_n) {
            best = i;
            best_n = n;
            best_mask = m;
            if (n == 1) break;
        }
    }
    if (best < 0) return 1;
    int total = 0;
    for (int d = 1; d <= 9 && total < limit; d++) {
        if (!(best_mask & (1 << d))) continue;
        g[best] = d;
        total += countSolutions(g, limit - total);
    }
    g[best] = 0;
    return total;
}

bool fillRandom(uint8_t* g)
{
    int best = -1, best_n = 10;
    uint16_t best_mask = 0;
    for (int i = 0; i < 81; i++) {
        if (g[i]) continue;
        uint16_t m = candidates(g, i);
        int n = __builtin_popcount(m);
        if (n == 0) return false;
        if (n < best_n) { best = i; best_n = n; best_mask = m; }
    }
    if (best < 0) return true;
    uint8_t order[9];
    for (int k = 0; k < 9; k++) order[k] = k + 1;
    for (int k = 8; k > 0; k--) {
        int j = esp_random() % (k + 1);
        uint8_t t = order[k]; order[k] = order[j]; order[j] = t;
    }
    for (int k = 0; k < 9; k++) {
        int d = order[k];
        if (!(best_mask & (1 << d))) continue;
        g[best] = d;
        if (fillRandom(g)) return true;
    }
    g[best] = 0;
    return false;
}

void generate(uint8_t* puzzle, int clues)
{
    uint8_t full[81] = {};
    fillRandom(full);
    memcpy(puzzle, full, 81);
    uint8_t order[81];
    for (int i = 0; i < 81; i++) order[i] = i;
    for (int k = 80; k > 0; k--) {
        int j = esp_random() % (k + 1);
        uint8_t t = order[k]; order[k] = order[j]; order[j] = t;
    }
    int left = 81;
    for (int k = 0; k < 81 && left > clues; k++) {
        int i = order[k];
        uint8_t keep = puzzle[i];
        puzzle[i] = 0;
        uint8_t tmp[81];
        memcpy(tmp, puzzle, 81);
        if (countSolutions(tmp, 2) != 1) puzzle[i] = keep;
        else left--;
    }
}

// ---------- 界面 ----------
const char* const LEVEL_NAME[] = {"简单", "中等", "困难"};
const int LEVEL_CLUES[] = {40, 32, 26};

constexpr int GX = 18, GY = 186, CELL = 56, GRID = CELL * 9;
constexpr int PAD_Y = 716, PAD_W = 92, PAD_H = 78, PAD_GAP = 8, PAD_X = 24;
constexpr int BOT_Y = 892, BOT_H = 58;

struct Save {
    uint8_t magic = 0x5D;
    uint8_t level = 1;
    uint8_t done = 0;
    uint8_t pad = 0;
    uint32_t elapsed = 0;  // 秒
    uint8_t given[81] = {};
    uint8_t cur[81] = {};
};

class Sudoku : public App {
public:
    const char* name() const override { return "数独"; }

    void onEnter() override
    {
        if (!_loaded) {
            _loaded = true;
            if (!hal::kvGetBlob("sudoku", &_s, sizeof(_s)) || _s.magic != 0x5D || _s.level > 2) newGame(1, false);
            _level_pick = _s.level;
        }
        _sel = -1;
        _tick = hal::now();
        computeConflicts();
        ui::pageBegin();
        drawAll();
        ui::pageEnd();
    }

    void onLeave() override
    {
        accumulate();
        save();
    }

    void onTouch(int x, int y) override
    {
        if (ui::hit(x, y, 24, BOT_Y, 240, BOT_H)) {  // 切难度（下次新局生效）
            hal::click();
            _level_pick = (_level_pick + 1) % 3;
            ui::partBegin(epd_mode_t::epd_fast);
            drawBottom();
            ui::partEnd();
            return;
        }
        if (ui::hit(x, y, 276, BOT_Y, 240, BOT_H)) {
            hal::click();
            ui::partBegin(epd_mode_t::epd_fastest);
            drawInfo("生成中…");
            ui::partEnd();
            newGame(_level_pick, true);
            onEnter();
            return;
        }
        if (_s.done) return;
        if (ui::hit(x, y, GX, GY, GRID, GRID)) {
            int c = (x - GX) / CELL, r = (y - GY) / CELL;
            int i = r * 9 + c;
            if (i == _sel) return;
            hal::click();
            int old = _sel;
            _sel = i;
            ui::partBegin(epd_mode_t::epd_fast);
            if (old >= 0) drawCell(old);
            drawCell(_sel);
            ui::partEnd();
            return;
        }
        for (int k = 0; k < 10; k++) {
            int px = PAD_X + (k % 5) * (PAD_W + PAD_GAP), py = PAD_Y + (k / 5) * (PAD_H + 10);
            if (ui::hit(x, y, px, py, PAD_W, PAD_H)) {
                put(k < 9 ? k + 1 : 0);
                return;
            }
        }
    }

    void onLoop() override
    {
        if (hal::now() - _tick >= 1000) accumulate();
    }

private:
    Save _s;
    bool _loaded = false;
    int _sel = -1;
    int _level_pick = 1;
    uint32_t _tick = 0;
    bool _conf[81] = {};

    void accumulate()
    {
        uint32_t t = hal::now();
        uint32_t secs = (t - _tick) / 1000;
        if (!_s.done) _s.elapsed += secs;
        _tick += secs * 1000;
    }

    void save() { hal::kvSetBlob("sudoku", &_s, sizeof(_s)); }

    void newGame(int level, bool persist)
    {
        Save s;
        s.level = level;
        uint32_t t0 = hal::now();
        generate(s.given, LEVEL_CLUES[level]);
        memcpy(s.cur, s.given, 81);
        _s = s;
        _sel = -1;
        _tick = hal::now();
        ESP_LOGI("sudoku", "生成 %s 用时 %lu ms", LEVEL_NAME[level], (unsigned long)(hal::now() - t0));
        if (persist) save();
    }

    int filled() const
    {
        int n = 0;
        for (int i = 0; i < 81; i++) n += _s.cur[i] != 0;
        return n;
    }

    void computeConflicts()
    {
        memset(_conf, 0, sizeof(_conf));
        for (int i = 0; i < 81; i++) {
            if (!_s.cur[i]) continue;
            int r = i / 9, c = i % 9;
            for (int j = 0; j < 81; j++) {
                if (j == i || _s.cur[j] != _s.cur[i]) continue;
                int r2 = j / 9, c2 = j % 9;
                if (r2 == r || c2 == c || (r2 / 3 == r / 3 && c2 / 3 == c / 3)) {
                    _conf[i] = true;
                    break;
                }
            }
        }
    }

    void put(int digit)
    {
        if (_sel < 0 || _s.given[_sel] || _s.cur[_sel] == digit) return;
        hal::click();
        bool before[81];
        memcpy(before, _conf, sizeof(before));
        _s.cur[_sel] = digit;
        computeConflicts();
        bool solved = filled() == 81;
        for (int i = 0; i < 81 && solved; i++) solved = !_conf[i];

        // 自己填的数字、冲突底色都是灰的；epd_fast 的波形只驱动纯黑 / 纯白，灰色不上屏，要用 epd_text
        ui::partBegin(epd_mode_t::epd_text);
        for (int i = 0; i < 81; i++)
            if (i == _sel || before[i] != _conf[i]) drawCell(i);
        if (solved) {
            accumulate();
            _s.done = 1;
            hal::chimeDone();
            drawPad();
        }
        drawInfo(nullptr);
        ui::partEnd();
        save();
    }

    void cellXY(int i, int& x, int& y) const
    {
        x = GX + (i % 9) * CELL;
        y = GY + (i / 9) * CELL;
    }

    void drawCell(int i)
    {
        auto& g = ui::d();
        int x, y;
        cellXY(i, x, y);
        uint32_t bg = _conf[i] ? ui::LIGHT : ui::WHITE;
        g.fillRect(x + 2, y + 2, CELL - 3, CELL - 3, bg);
        if (_s.cur[i]) {
            char b[2] = {(char)('0' + _s.cur[i]), 0};
            if (_s.given[i]) g.setFont(&fonts::FreeSansBold24pt7b);
            else g.setFont(&fonts::FreeSans24pt7b);
            g.setTextSize(0.9f);
            g.setTextColor(_s.given[i] ? ui::BLACK : ui::gray(5), bg);
            g.setTextDatum(middle_center);
            g.drawString(b, x + CELL / 2, y + CELL / 2 + 1);
        }
        if (i == _sel)
            for (int t = 0; t < 4; t++) g.drawRect(x + 2 + t, y + 2 + t, CELL - 3 - 2 * t, CELL - 3 - 2 * t, ui::BLACK);
    }

    void drawGrid()
    {
        auto& g = ui::d();
        for (int k = 0; k <= 9; k++) {
            int p = k * CELL;
            if (k % 3 == 0) {
                g.fillRect(GX + p - 1, GY - 1, 3, GRID + 3, ui::BLACK);
                g.fillRect(GX - 1, GY + p - 1, GRID + 3, 3, ui::BLACK);
            } else {
                g.fillRect(GX + p, GY, 1, GRID, ui::gray(9));
                g.fillRect(GX, GY + p, GRID, 1, ui::gray(9));
            }
        }
        for (int i = 0; i < 81; i++) drawCell(i);
    }

    void drawInfo(const char* override_text)
    {
        ui::d().fillRect(250, 118, 270, 50, ui::WHITE);
        char buf[48];
        if (override_text) snprintf(buf, sizeof(buf), "%s", override_text);
        else snprintf(buf, sizeof(buf), "%s · 已填 %d/81", LEVEL_NAME[_s.level], filled());
        ui::text(buf, ui::W - 32, 126, ui::Size::S24, ui::DARK, ui::WHITE, top_right);
    }

    void drawPad()
    {
        auto& g = ui::d();
        g.fillRect(0, PAD_Y - 4, ui::W, 2 * PAD_H + 22, ui::WHITE);
        if (_s.done) {
            g.fillRoundRect(PAD_X, PAD_Y, 5 * PAD_W + 4 * PAD_GAP, 2 * PAD_H + 10, 24, ui::BLACK);
            char buf[48];
            snprintf(buf, sizeof(buf), "完成！用时 %lu:%02lu", (unsigned long)(_s.elapsed / 60),
                     (unsigned long)(_s.elapsed % 60));
            ui::text(buf, ui::W / 2, PAD_Y + 62, ui::Size::S48, ui::WHITE, ui::BLACK, middle_center);
            ui::text("点「新局」再来一盘", ui::W / 2, PAD_Y + 124, ui::Size::S24, ui::LIGHT, ui::BLACK,
                     middle_center);
            return;
        }
        for (int k = 0; k < 10; k++) {
            int px = PAD_X + (k % 5) * (PAD_W + PAD_GAP), py = PAD_Y + (k / 5) * (PAD_H + 10);
            ui::frame(px, py, PAD_W, PAD_H, 16, 3, ui::BLACK);
            if (k < 9) {
                char b[2] = {(char)('1' + k), 0};
                ui::number(b, px + PAD_W / 2, py + PAD_H / 2 + 2, 1.0f, ui::BLACK, ui::WHITE, middle_center);
            } else {
                ui::text("擦除", px + PAD_W / 2, py + PAD_H / 2, ui::Size::S24, ui::BLACK, ui::WHITE, middle_center);
            }
        }
    }

    void drawBottom()
    {
        ui::d().fillRect(0, BOT_Y - 2, ui::W, BOT_H + 4, ui::WHITE);
        char buf[32];
        snprintf(buf, sizeof(buf), "难度：%s", LEVEL_NAME[_level_pick]);
        ui::button(24, BOT_Y, 240, BOT_H, buf, false);
        ui::button(276, BOT_Y, 240, BOT_H, "新局", true);
    }

    void drawAll()
    {
        ui::header("数独");
        drawInfo(nullptr);
        drawGrid();
        drawPad();
        drawBottom();
    }
};

Sudoku s_sudoku;

}  // namespace

App* sudokuApp() { return &s_sudoku; }
