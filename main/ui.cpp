#include "ui.h"

#include <cstdio>
#include <cstring>

#include "hal.h"

namespace ui {

void pageBegin()
{
    d().setEpdMode(epd_mode_t::epd_quality);
    d().startWrite();
    d().fillScreen(WHITE);
}

void pageEnd()
{
    d().endWrite();
    d().display();
}

// M5GFX 在 epd_fast / epd_fastest 下「画的时候」就把灰色抖动成纯黑白（Panel_EPD::writeFillRectPreclipped）。
// 所以局刷时先用 quality 画（帧缓冲里保留真灰阶），endWrite 前再切回要用的刷新波形。
// 注意 Panel_EPD 默认 auto display：endWrite 时就按当前模式刷新，所以模式要在 endWrite 之前切。
static epd_mode_t s_part_mode = epd_mode_t::epd_fast;

void partBegin(epd_mode_t mode)
{
    s_part_mode = mode;
    d().setEpdMode(epd_mode_t::epd_quality);
    d().startWrite();
}

void partEnd()
{
    d().setEpdMode(s_part_mode);
    d().endWrite();
    d().display();
}

void setFont(Size size)
{
    switch (size) {
        case Size::S16: d().setFont(&fonts::efontCN_16); d().setTextSize(1); break;
        case Size::S24: d().setFont(&fonts::efontCN_24); d().setTextSize(1); break;
        case Size::S32: d().setFont(&fonts::efontCN_16); d().setTextSize(2); break;
        case Size::S48: d().setFont(&fonts::efontCN_24); d().setTextSize(2); break;
        case Size::S72: d().setFont(&fonts::efontCN_24); d().setTextSize(3); break;
    }
}

// efontCN（GB2312 范围）缺的字，借 efontTW 的字形画。用 tools 外的脚本扫过源码，目前只缺「粿」。
static const char* const TW_FALLBACK[] = {"粿"};

static const lgfx::IFont* twFont(Size size)
{
    return (size == Size::S16 || size == Size::S32) ? (const lgfx::IFont*)&fonts::efontTW_16
                                                    : (const lgfx::IFont*)&fonts::efontTW_24;
}

static bool needsFallback(const char* s)
{
    for (auto f : TW_FALLBACK)
        if (strstr(s, f)) return true;
    return false;
}

// 把字符串切成「普通段」和「借字段」，逐段回调
template <typename F>
static void forEachSegment(const char* s, F fn)
{
    char seg[128];
    int n = 0;
    while (*s) {
        const char* hit = nullptr;
        for (auto f : TW_FALLBACK)
            if (!strncmp(s, f, strlen(f))) hit = f;
        if (hit) {
            if (n) { seg[n] = 0; fn(seg, false); n = 0; }
            fn(hit, true);
            s += strlen(hit);
        } else if (n < (int)sizeof(seg) - 1) {
            seg[n++] = *s++;
        } else {
            s++;
        }
    }
    if (n) { seg[n] = 0; fn(seg, false); }
}

static int mixedWidth(const char* s, Size size)
{
    int w = 0;
    forEachSegment(s, [&](const char* seg, bool tw) {
        setFont(size);
        if (tw) d().setFont(twFont(size));
        w += d().textWidth(seg);
    });
    setFont(size);
    return w;
}

int textWidth(const char* s, Size size)
{
    if (needsFallback(s)) return mixedWidth(s, size);
    setFont(size);
    return d().textWidth(s);
}

static int utf8Len(unsigned char c)
{
    return c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 1;
}

static bool isNoLineStart(const char* p, int n)
{
    static const char* PUNCT[] = {"，", "。", "；", "：", "？", "！", "、", "）", "》", "」", "…"};
    for (auto q : PUNCT)
        if ((int)strlen(q) == n && !strncmp(p, q, n)) return true;
    return false;
}

static bool isWordChar(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
           c == '.' || c == '/';
}

int wrap(const char* s, Size size, int max_w, char lines[][96], int max_lines)
{
    setFont(size);
    int count = 0;
    char cur[96] = "";
    int cur_len = 0;
    const char* p = s;
    while (*p && count < max_lines) {
        int n = utf8Len((unsigned char)*p);
        char cand[96];
        if (cur_len + n >= (int)sizeof(cand)) break;
        memcpy(cand, cur, cur_len);
        memcpy(cand + cur_len, p, n);
        cand[cur_len + n] = 0;
        if (cur_len > 0 && d().textWidth(cand) > max_w && !isNoLineStart(p, n)) {
            // 英文单词 / 文件名（如 Wi-Fi、bridge.py）不从中间断：整个词挪到下一行
            int k = cur_len;
            if (isWordChar(*p))
                while (k > 0 && isWordChar(cur[k - 1])) k--;
            if (k > 0 && k < cur_len) {
                char rest[96];
                strcpy(rest, cur + k);
                while (k > 0 && cur[k - 1] == ' ') k--;
                cur[k] = 0;
                strcpy(lines[count++], cur);
                strcpy(cur, rest);
                cur_len = strlen(cur);
                continue;
            }
            strcpy(lines[count++], cur);
            cur_len = 0;
            cur[0] = 0;
            continue;  // 这个字放到新行
        }
        strcpy(cur, cand);
        cur_len += n;
        p += n;
    }
    if (cur_len > 0 && count < max_lines) strcpy(lines[count++], cur);
    return count;
}

const char* fit(const char* s, Size size, int max_w, char* out, int out_len)
{
    strlcpy(out, s, out_len);
    if (textWidth(out, size) <= max_w) return out;
    int ell_w = textWidth("…", size);
    int n = strlen(out);
    while (n > 0) {
        // 退一个 UTF-8 字符
        do { n--; } while (n > 0 && ((unsigned char)out[n] & 0xC0) == 0x80);
        out[n] = 0;
        if (textWidth(out, size) + ell_w <= max_w) break;
    }
    // 去掉末尾空格再加省略号
    while (n > 0 && out[n - 1] == ' ') out[--n] = 0;
    strlcat(out, "…", out_len);
    return out;
}

void text(const char* s, int x, int y, Size size, uint32_t fg, uint32_t bg, textdatum_t datum)
{
    setFont(size);
    d().setTextColor(fg, bg);
    if (!needsFallback(s)) {
        d().setTextDatum(datum);
        d().drawString(s, x, y);
        return;
    }
    // 有借字：自己按水平对齐算起点，逐段左对齐画（竖直对齐方式不变）
    int total = mixedWidth(s, size);
    int h = datum & 3;  // 0 左 / 1 中 / 2 右
    int cx = x - (h == 1 ? total / 2 : h == 2 ? total : 0);
    textdatum_t seg_datum = (textdatum_t)(datum & ~3);
    forEachSegment(s, [&](const char* seg, bool tw) {
        setFont(size);
        if (tw) d().setFont(twFont(size));
        d().setTextDatum(seg_datum);
        d().drawString(seg, cx, y);
        cx += d().textWidth(seg);
    });
}

void clockTime(int minute, int x, int top, int previous)
{
    if (minute < 0 || minute >= 1440) return;
    char buf[12], old[12];
    snprintf(buf, sizeof(buf), "%02d:%02d", minute / 60, minute % 60);
    if (previous >= 0) snprintf(old, sizeof(old), "%02d:%02d", previous / 60, previous % 60);
    // assets/DinkieBitmap-9pxDemo.ttf 的原始数字点阵，每行低 4 位。
    // Demo 不含冒号，用两个同笔宽的方点补齐，保持 5 格等宽字距。
    static constexpr uint8_t digits[10][7] = {
        {6, 9, 9, 9, 9, 9, 6}, {2, 6, 2, 2, 2, 2, 2},
        {6, 9, 1, 2, 4, 8, 15}, {6, 9, 1, 6, 1, 9, 6},
        {2, 4, 5, 9, 9, 15, 1}, {15, 8, 14, 1, 1, 9, 6},
        {6, 8, 14, 9, 9, 9, 6}, {15, 1, 2, 2, 4, 4, 4},
        {6, 9, 9, 6, 9, 9, 6}, {6, 9, 9, 7, 1, 9, 6},
    };
    constexpr int dot = CLOCK_DOT;
    for (const char* c = buf; *c; ++c, x += 5 * dot) {
        if (previous >= 0 && *c == old[c - buf]) continue;
        if (previous >= 0) d().fillRect(x, top, 4 * dot, 7 * dot, WHITE);
        if (*c == ':') {
            for (int r : {2, 4})
                ui::d().fillRect(x + 3 * dot / 2, top + r * dot, dot, dot, ui::BLACK);
        } else if (*c >= '0' && *c <= '9') {
            const auto& rows = digits[*c - '0'];
            for (int r = 0; r < 7; ++r)
                for (int col = 0; col < 4; ++col)
                    if (rows[r] & (8 >> col))
                        ui::d().fillRect(x + col * dot, top + r * dot, dot, dot, ui::BLACK);
        }
    }
}

void number(const char* s, int x, int y, float scale, uint32_t fg, uint32_t bg, textdatum_t datum)
{
    d().setFont(&fonts::FreeSansBold24pt7b);
    d().setTextSize(scale);
    d().setTextColor(fg, bg);
    d().setTextDatum(datum);
    d().drawString(s, x, y);
}

void button(int x, int y, int w, int h, const char* label, bool filled)
{
    button(x, y, w, h, label, filled, Size::S24);
}

void button(int x, int y, int w, int h, const char* label, bool filled, Size size)
{
    int r = h / 2;
    if (filled) {
        d().fillRoundRect(x, y, w, h, r, BLACK);
        text(label, x + w / 2, y + h / 2, size, WHITE, BLACK, middle_center);
    } else {
        d().fillRoundRect(x, y, w, h, r, WHITE);
        frame(x, y, w, h, r, 3, BLACK);
        text(label, x + w / 2, y + h / 2, size, BLACK, WHITE, middle_center);
    }
}

void frame(int x, int y, int w, int h, int r, int t, uint32_t color)
{
    for (int i = 0; i < t; i++) d().drawRoundRect(x + i, y + i, w - 2 * i, h - 2 * i, r > i ? r - i : 0, color);
}

void backButton()
{
    text("< 返回", 32, 40, Size::S24, DARK);
}

void header(const char* title)
{
    backButton();
    int pct = hal::batteryPercent();
    char buf[24];
    if (pct >= 0) snprintf(buf, sizeof(buf), "%s%d%%", hal::isCharging() ? "充电 " : "", pct);
    else snprintf(buf, sizeof(buf), "--");
    text(buf, W - 32, 40, Size::S24, DARK, WHITE, top_right);
    text(title, 32, 110, Size::S48, BLACK);
}

bool hit(int tx, int ty, int x, int y, int w, int h)
{
    return tx >= x && tx < x + w && ty >= y && ty < y + h;
}

}  // namespace ui
