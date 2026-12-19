// 读书：SD 卡 /books 里的 TXT / EPUB 书架 + 阅读器。
// TXT 编码自动识别（UTF-8 / GBK / UTF-16）；EPUB 第一次打开时转成纯文本（epub.cpp）。
// 按屏幕排版分页；转换结果和分页缓存在 /books/.cache，阅读进度存 NVS。
// 「微信读书」标签页是微信读书伴侣（weread.cpp）：进度、时长、划线，从 Mac 小服务同步。
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <esp_heap_caps.h>
#include <esp_memory_utils.h>
#include <esp_log.h>
#include <strings.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "app.h"
#include "bookfont.h"
#include "epub.h"
#include "hal.h"
#include "ui.h"
#include "weread.h"

namespace {

#include "../gbk_table.inc"

const char* TAG = "read";
constexpr const char* BOOK_DIR = "/sdcard/books";
constexpr const char* CACHE_DIR = "/sdcard/books/.cache";
constexpr uint16_t LAYOUT_VER = 3;  // 排版规则改了就加 1，旧的分页缓存自动作废（3：字库破折号改成整字宽）

// ---------- 小工具 ----------

uint32_t fnv1a(const char* s)
{
    uint32_t h = 2166136261u;
    while (*s) {
        h ^= (uint8_t)*s++;
        h *= 16777619u;
    }
    return h;
}

int utf8Encode(uint32_t cp, char* out)
{
    int n;
    if (cp < 0x80) { out[0] = (char)cp; n = 1; }
    else if (cp < 0x800) { out[0] = (char)(0xC0 | (cp >> 6)); out[1] = (char)(0x80 | (cp & 0x3F)); n = 2; }
    else if (cp < 0x10000) { out[0] = (char)(0xE0 | (cp >> 12)); out[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[2] = (char)(0x80 | (cp & 0x3F)); n = 3; }
    else { out[0] = (char)(0xF0 | (cp >> 18)); out[1] = (char)(0x80 | ((cp >> 12) & 0x3F)); out[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[3] = (char)(0x80 | (cp & 0x3F)); n = 4; }
    out[n] = 0;
    return n;
}

int utf8CharLen(uint8_t c) { return c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1; }

// 复制字符串，放不下时在整字处截断（不切半个汉字）
void copyUtf8(char* dst, size_t cap, const char* src)
{
    size_t n = 0;
    while (src[n]) {
        size_t l = utf8CharLen((uint8_t)src[n]);
        if (n + l >= cap) break;
        n += l;
    }
    memcpy(dst, src, n);
    dst[n] = 0;
}

// 放不下就截断加「…」
void fitText(const char* s, ui::Size size, int max_w, char* out, size_t cap)
{
    snprintf(out, cap, "%s", s);
    if (ui::textWidth(out, size) <= max_w) return;
    std::vector<int> cuts;  // 每个字的起点
    for (int i = 0, len = (int)strlen(out); i < len;) { cuts.push_back(i); i += utf8CharLen((uint8_t)out[i]); }
    for (int k = (int)cuts.size() - 1; k > 0; k--) {
        snprintf(out, cap, "%.*s…", cuts[k], s);
        if (ui::textWidth(out, size) <= max_w) return;
    }
}

void dashRect(int x, int y, int w, int h, uint32_t color)
{
    auto& d = ui::d();
    for (int i = 0; i < w; i += 18) {
        int l = std::min(10, w - i);
        d.fillRect(x + i, y, l, 2, color);
        d.fillRect(x + i, y + h - 2, l, 2, color);
    }
    for (int i = 0; i < h; i += 18) {
        int l = std::min(10, h - i);
        d.fillRect(x, y + i, 2, l, color);
        d.fillRect(x + w - 2, y + i, 2, l, color);
    }
}

void progressKey(char* key, const char* prefix, uint32_t hash) { snprintf(key, 12, "%s%08x", prefix, (unsigned)hash); }

// ---------- 读文件 + 解码 ----------

enum class Enc : uint8_t { UTF8, GBK, U16LE, U16BE };

class Source {
public:
    // 缓冲要在内部 RAM（能直接 DMA），放 PSRAM 的话 SD 驱动要逐扇区中转
    Source() { _buf = (uint8_t*)heap_caps_malloc(BUF, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL); }

    bool open(const char* path)
    {
        close();
        struct stat st;
        if (stat(path, &st) != 0) return false;
        // 用 POSIX read 直接读进自己的 8KB 缓冲：FILE 关掉缓冲（_IONBF）后这里的 libc 只有 26KB/s
        // 构造时（第一次进读书）若开着 Wi-Fi，内部 RAM 常凑不出连续 32KB，缓冲没分到就再也打不开书（2026-12-11 实测）。
        // 这里补分：先试内部 RAM，不行放 PSRAM（SD 驱动逐扇区中转，慢些但能读）；之前放在 PSRAM 的也趁机换回内部
        if (!_buf || !esp_ptr_internal(_buf)) {
            if (void* p = heap_caps_malloc(BUF, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)) {
                free(_buf);
                _buf = (uint8_t*)p;
            } else if (!_buf) {
                ESP_LOGW(TAG, "内部 RAM 凑不出 %u 字节（最大块 %u），读书缓冲改放 PSRAM", (unsigned)BUF,
                         (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
                _buf = (uint8_t*)heap_caps_malloc(BUF, MALLOC_CAP_SPIRAM);
            }
            _buf_off = _buf_len = 0;
        }
        _fd = ::open(path, O_RDONLY);
        if (_fd < 0 || !_buf) return false;
        _size = st.st_size;
        _mtime = (uint32_t)st.st_mtime;
        _buf_off = _buf_len = 0;
        detect();
        _pos = _start;
        return true;
    }
    void close()
    {
        if (_fd >= 0) ::close(_fd);
        _fd = -1;
    }

    uint32_t size() const { return _size; }
    uint32_t mtime() const { return _mtime; }
    uint32_t dataStart() const { return _start; }
    Enc enc() const { return _enc; }
    uint32_t pos() const { return _pos; }
    void seek(uint32_t off) { _pos = off < _start ? _start : off; }

    // 这个位置是不是一行（段落）的开头
    bool atLineStart(uint32_t off)
    {
        if (off <= _start) return true;
        bool wide = _enc == Enc::U16LE || _enc == Enc::U16BE;
        uint32_t p = off - (wide ? 2 : 1);
        if (!fill(p, wide ? 2 : 1)) return true;
        uint32_t c = _buf[p - _buf_off];
        if (wide) c = _enc == Enc::U16LE ? (c | _buf[p + 1 - _buf_off] << 8) : (c << 8 | _buf[p + 1 - _buf_off]);
        return c == '\n' || c == '\r';
    }

    // 读一个字符；到文件尾返回 false
    bool next(uint32_t& cp)
    {
        if (_pos >= _size) return false;
        uint32_t avail = std::min<uint32_t>(4, _size - _pos);
        if (!fill(_pos, avail)) return false;
        const uint8_t* p = _buf + (_pos - _buf_off);
        int len = 1;
        cp = 0xFFFD;
        switch (_enc) {
            case Enc::UTF8: {
                uint8_t b = p[0];
                auto cont = [&](int i) { return i < (int)avail && (p[i] & 0xC0) == 0x80; };
                if (b < 0x80) cp = b;
                else if ((b & 0xE0) == 0xC0 && cont(1)) { cp = (b & 0x1F) << 6 | (p[1] & 0x3F); len = 2; }
                else if ((b & 0xF0) == 0xE0 && cont(1) && cont(2)) { cp = (b & 0x0F) << 12 | (p[1] & 0x3F) << 6 | (p[2] & 0x3F); len = 3; }
                else if ((b & 0xF8) == 0xF0 && cont(1) && cont(2) && cont(3)) {  // U+10000 以上：通用规范汉字表里有 196 个
                    cp = (b & 0x07) << 18 | (p[1] & 0x3F) << 12 | (p[2] & 0x3F) << 6 | (p[3] & 0x3F);
                    len = 4;
                }
                break;
            }
            case Enc::GBK: {
                uint8_t b = p[0];
                if (b < 0x80) cp = b;
                else if (b >= 0x81 && b <= 0xFE && avail >= 2) {
                    uint8_t t = p[1];
                    if (t >= 0x30 && t <= 0x39 && avail >= 4) len = 4;  // GB18030 四字节，字库没有
                    else if (t >= 0x40 && t <= 0xFE && t != 0x7F) {
                        uint16_t u = GBK2U[(b - 0x81) * 191 + (t - 0x40)];
                        if (u) cp = u;
                        len = 2;
                    }
                }
                break;
            }
            case Enc::U16LE:
            case Enc::U16BE: {
                if (avail < 2) { len = avail; break; }
                auto unit = [&](int i) { return _enc == Enc::U16LE ? (uint32_t)(p[i] | p[i + 1] << 8) : (uint32_t)(p[i] << 8 | p[i + 1]); };
                uint32_t u = unit(0);
                len = 2;
                if (u >= 0xD800 && u <= 0xDBFF && avail >= 4) {  // 代理对
                    uint32_t lo = unit(2);
                    if (lo >= 0xDC00 && lo <= 0xDFFF) { cp = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00); len = 4; }
                } else {
                    cp = u;
                }
                break;
            }
        }
        _pos += len;
        return true;
    }

private:
    static constexpr uint32_t BUF = 32768;

    bool fill(uint32_t off, uint32_t need)
    {
        if (off >= _buf_off && off + need <= _buf_off + _buf_len) return true;
        if (_fd < 0 || off >= _size) return false;
        lseek(_fd, off, SEEK_SET);
        ssize_t r = ::read(_fd, _buf, BUF);
        _buf_len = r > 0 ? (uint32_t)r : 0;
        _buf_off = off;
        return _buf_len >= need;
    }

    void detect()
    {
        _start = 0;
        _enc = Enc::UTF8;
        if (!fill(0, std::min<uint32_t>(_size, 3)) || _size < 2) return;
        const uint8_t* p = _buf;
        if (_size >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) { _start = 3; return; }
        if (p[0] == 0xFF && p[1] == 0xFE) { _enc = Enc::U16LE; _start = 2; return; }
        if (p[0] == 0xFE && p[1] == 0xFF) { _enc = Enc::U16BE; _start = 2; return; }
        // 没有 BOM：开头 8KB 里有不合法的 UTF-8 就当 GBK
        uint32_t n = _buf_len;
        for (uint32_t i = 0; i < n;) {
            uint8_t b = p[i];
            int len = b < 0x80 ? 1 : (b & 0xE0) == 0xC0 ? 2 : (b & 0xF0) == 0xE0 ? 3 : (b & 0xF8) == 0xF0 ? 4 : 0;
            if (!len) { _enc = Enc::GBK; return; }
            if (i + len > n) break;  // 截在半个字上，不算错
            for (int k = 1; k < len; k++)
                if ((p[i + k] & 0xC0) != 0x80) { _enc = Enc::GBK; return; }
            i += len;
        }
    }

    int _fd = -1;
    uint8_t* _buf = nullptr;
    uint32_t _size = 0, _mtime = 0, _start = 0, _pos = 0, _buf_off = 0, _buf_len = 0;
    Enc _enc = Enc::UTF8;
};

// ---------- 排版 ----------

// 字号档：efont 只有 16 / 24 两种点阵，按整数倍放大
struct FontLevel {
    const lgfx::IFont* cn;
    const lgfx::IFont* tw;  // 简体字库缺的字从繁体字库借
    float scale;
    int px;
};
const FontLevel LEVELS[] = {
    {&fonts::efontCN_24, &fonts::efontTW_24, 1, 24},
    {&fonts::efontCN_16, &fonts::efontTW_16, 2, 32},
    {&fonts::efontCN_24, &fonts::efontTW_24, 2, 48},
};
constexpr int LEVEL_COUNT = sizeof(LEVELS) / sizeof(LEVELS[0]);
constexpr int BF_PX[LEVEL_COUNT] = {28, 32, 38};  // 烧了思源宋体字库（bookfont）时的三档

constexpr int X0 = 36, CW = ui::W - 2 * X0;  // 正文左边距、宽度
constexpr int TOP = 84, BOTTOM = 886;         // 正文上下边界
constexpr int MAX_GLYPHS = 1200;

struct Glyph {
    uint32_t cp;
    int16_t x, y;  // x 相对正文左边
    uint8_t flags;  // 1 = efont 繁体字形，2 = 加粗（章节标题），4 = 思源宋体缺字、用 efont 简体补
};

bool isClosePunct(uint32_t c)
{
    static const uint16_t P[] = {0xFF0C, 0x3002, 0x3001, 0xFF1B, 0xFF1A, 0xFF1F, 0xFF01, 0xFF09, 0x300B, 0x300D,
                                 0x300F, 0x201D, 0x2019, 0x2026, 0x00B7, ',', '.', ';', ':', '?', '!', ')', ']'};
    for (auto p : P)
        if (c == p) return true;
    return false;
}

bool isWordChar(uint32_t c)
{
    return (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') || (c >= 0xC0 && c < 0x250) || c == '\'' ||
           c == '-';
}

bool isNumChar(uint32_t c)
{
    static const char16_t* const NUM = u"零〇一二三四五六七八九十百千万两壹贰叁肆伍陆柒捌玖拾佰仟";
    if ((c >= '0' && c <= '9') || (c >= 0xFF10 && c <= 0xFF19)) return true;
    for (const char16_t* p = NUM; *p; p++)
        if (c == *p) return true;
    return false;
}

bool isUnitChar(uint32_t c)
{
    for (const char16_t* p = u"章回节卷篇部集幕"; *p; p++)
        if (c == *p) return true;
    return false;
}

class Layout {
public:
    Source src;
    Glyph g[MAX_GLYPHS];
    int n = 0;
    bool has_heading = false;
    char heading[64] = "";
    bool marked = false;  // EPUB 转出来的文本：只认 \x01 开头的行是章节标题，不猜

    void setLevel(int lv)
    {
        _level = lv;
        _face = bookfont::ready() ? bookfont::face(BF_PX[lv]) : nullptr;
        _has_emdash = _face && bookfont::find(_face, 0x2014);
        if (!_wc) _wc = (uint8_t*)heap_caps_malloc(65536, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);  // 内部 RAM 更快
        if (!_wc) _wc = (uint8_t*)heap_caps_malloc(65536, MALLOC_CAP_SPIRAM);
        if (_wc) memset(_wc, 0, 65536);
    }
    int level() const { return _level; }
    int px() const { return _face ? BF_PX[_level] : LEVELS[_level].px; }
    int lineH() const { return px() * 7 / 4; }

    // 从 start 起排一页到 g[]，返回下一页的起点
    uint32_t page(uint32_t start)
    {
        n = 0;
        has_heading = false;
        heading[0] = 0;
        const int lh = lineH(), gap = lh / 4, P = px();
        int y = TOP;
        bool any = false;
        src.seek(start);
        bool para = src.atLineStart(start);
        while (true) {
            uint32_t para_off = src.pos();
            bool head = false;
            int indent = 0;
            if (para) {
                uint32_t cp, at;
                while (true) {  // 跳过空行和段首空白
                    at = src.pos();
                    if (!src.next(cp)) return src.size();
                    if (cp == '\n' || cp == '\r' || cp == ' ' || cp == '\t' || cp == 0x3000 || cp == 0xFEFF) continue;
                    break;
                }
                src.seek(at);
                head = isHeading(at);
                if (head) {
                    if (any) return para_off;  // 章节标题总是另起一页
                    has_heading = true;
                    y += lh / 2;
                } else {
                    indent = 2 * P;  // 段首空两格
                }
            }
            bool first = true;
            while (true) {  // 一段里逐行
                if (y + lh > BOTTOM) return (first && para) ? para_off : src.pos();
                int g0 = n, x = indent, count = 0, last_w = 0;
                uint32_t prev_at = src.pos();
                int sp_n = -1, sp_x = 0;
                uint32_t sp_after = 0;
                bool para_end = false, eof = false;
                while (true) {
                    uint32_t at = src.pos(), cp;
                    if (!src.next(cp)) { eof = true; break; }
                    if (cp == '\r') {
                        uint32_t a2 = src.pos(), c2;
                        if (src.next(c2) && c2 != '\n') src.seek(a2);
                        para_end = true;
                        break;
                    }
                    if (cp == '\n') { para_end = true; break; }
                    if (cp == '\t') cp = ' ';
                    if (cp < 0x20 || cp == 0xFEFF) continue;
                    if (cp == 0x2014 && !_has_emdash) cp = 0x2015;  // efontCN 没有「—」，换成同样一横的「―」
                    if (cp == ' ' && count == 0 && !first) continue;  // 折行后的行首空格不要
                    uint8_t fl;
                    int w = adv(cp, fl);
                    if (head) fl |= 2;
                    if (x + w > CW && count > 0) {
                        if (isClosePunct(cp) && x + w <= CW + P) {  // 标点悬挂到右边距里，不放行首
                            push(cp, x, y, fl);
                            x += w;
                            count++;
                        } else if (isClosePunct(cp) && count >= 2) {  // 前一个字带着标点一起换行
                            n--;
                            count--;
                            x -= last_w;
                            src.seek(prev_at);
                        } else if (isWordChar(cp) && isWordChar(g[n - 1].cp) && sp_n > g0) {  // 英文按词折行
                            n = sp_n;
                            count = n - g0;
                            x = sp_x;
                            src.seek(sp_after);
                        } else {
                            src.seek(at);
                        }
                        break;
                    }
                    if (n >= MAX_GLYPHS) { src.seek(at); break; }
                    if (cp == ' ') { sp_n = n; sp_x = x; sp_after = src.pos(); }
                    push(cp, x, y, fl);
                    prev_at = at;
                    last_w = w;
                    x += w;
                    count++;
                }
                // 两端对齐：中途折行的行，把剩下的空当均分到字间
                if (!para_end && !eof && count > 1 && x < CW && CW - x < 3 * P) {
                    int extra = CW - x;
                    for (int i = 1; i < count; i++) g[g0 + i].x += extra * i / (count - 1);
                }
                if (count > 0) {
                    y += lh;
                    any = true;
                }
                if (eof) return src.size();
                if (para_end) {
                    y += head ? lh / 2 : gap;
                    para = true;
                    break;
                }
                first = false;
                indent = 0;
            }
        }
    }

    void draw()
    {
        auto& d = ui::d();
        d.setTextColor(ui::BLACK);
        d.setTextDatum(top_left);
        char u[5];
        for (int i = 0; i < n; i++) {
            const Glyph& gl = g[i];
            if (gl.cp == ' ' || gl.cp == 0x3000) continue;
            bool bold = gl.flags & 2;
            if (_face && !(gl.flags & 5)) {  // 思源宋体
                if (const bookfont::Glyph* bg = bookfont::find(_face, gl.cp)) bookfont::draw(_face, bg, X0 + gl.x, gl.y, bold);
                continue;
            }
            utf8Encode(gl.cp, u);
            d.setFont((gl.flags & 1) ? fbTW() : fbCN());
            d.setTextSize(fbScale());
            d.drawString(u, X0 + gl.x, gl.y);
            if (bold) d.drawString(u, X0 + gl.x + 1, gl.y);
        }
    }

private:
    int _level = 0;
    const bookfont::Face* _face = nullptr;  // 当前字号的思源宋体；没烧字库时为空，全用 efont
    bool _has_emdash = false;
    uint8_t* _wc = nullptr;  // 字宽缓存：0 = 没量过；高 2 位 = 字形来源（0 主字库，1 efont 繁体，2 efont 简体补字）；低 6 位 = 宽度 + 1

    // efont（主字库或补字用）：有思源宋体时按 24 号放大到当前字号
    const lgfx::IFont* fbCN() const { return _face ? &fonts::efontCN_24 : LEVELS[_level].cn; }
    const lgfx::IFont* fbTW() const { return _face ? &fonts::efontTW_24 : LEVELS[_level].tw; }
    float fbScale() const { return _face ? px() / 24.0f : LEVELS[_level].scale; }

    int adv(uint32_t cp, uint8_t& flags)
    {
        uint8_t v = (cp <= 0xFFFF && _wc) ? _wc[cp] : 0;
        if (!v) {
            int a = 0, src = 0;
            const bookfont::Glyph* bg = _face ? bookfont::find(_face, cp) : nullptr;
            if (bg) {
                a = bg->adv;
            } else {
                lgfx::FontMetrics m = {};
                float sc = fbScale();
                if (cp <= 0xFFFF && fbCN()->updateFontMetric(&m, cp)) { a = m.x_advance; src = _face ? 2 : 0; }
                else if (cp <= 0xFFFF && fbTW()->updateFontMetric(&m, cp)) { a = m.x_advance; src = 1; }
                else { a = (int)(px() / sc); src = _face ? 2 : 0; }  // 哪套字库都没有：占一个全角位（画出来是方框）
                a = (int)(a * sc + 0.5f);
            }
            v = (uint8_t)(src << 6 | (std::min(62, a) + 1));
            if (cp <= 0xFFFF && _wc) _wc[cp] = v;
        }
        int src = v >> 6;
        flags = src == 1 ? 1 : src == 2 ? 4 : 0;
        return (v & 0x3F) - 1;
    }

    void push(uint32_t cp, int x, int y, uint8_t fl)
    {
        if (n >= MAX_GLYPHS) return;
        g[n++] = Glyph{cp, (int16_t)x, (int16_t)y, fl};
    }

    // 「第十二章 …」「楔子」「Chapter 3」这样的短行算章节标题
    bool isHeading(uint32_t at)
    {
        uint32_t cps[44];
        int k = 0;
        uint32_t cp;
        bool ended = false;
        while (k < 44) {
            if (!src.next(cp) || cp == '\n' || cp == '\r') { ended = true; break; }
            cps[k++] = cp;
        }
        src.seek(at);
        if (k > 0 && cps[0] == 1) {  // EPUB 转换时标好的标题（\x01 在排版时当控制字符跳过）
            char line[160];
            int len = 0;
            for (int i = 1; i < k && len < (int)sizeof(line) - 4; i++) len += utf8Encode(cps[i], line + len);
            line[len] = 0;
            copyUtf8(heading, sizeof(heading), line);
            return true;
        }
        if (marked || !ended) return false;
        while (k > 0 && (cps[k - 1] == ' ' || cps[k - 1] == 0x3000 || cps[k - 1] == '\t')) k--;
        if (k == 0 || k > 30) return false;
        char line[160];
        int len = 0;
        for (int i = 0; i < k && len < (int)sizeof(line) - 4; i++) len += utf8Encode(cps[i], line + len);
        line[len] = 0;
        bool yes = false;
        if (cps[0] == u'第') {
            int i = 1;
            while (i < k && i <= 9 && isNumChar(cps[i])) i++;
            yes = i > 1 && i < k && isUnitChar(cps[i]);
        } else if (k <= 12) {
            static const char* const WORDS[] = {"序章", "序言", "序", "楔子", "引子", "前言", "后记", "尾声", "番外", "终章", "自序"};
            for (auto w : WORDS)
                if (!strncmp(line, w, strlen(w))) yes = true;
        }
        if (!yes && k >= 9 && !strncasecmp(line, "chapter ", 8) && line[8] >= '0' && line[8] <= '9') yes = true;
        if (yes) copyUtf8(heading, sizeof(heading), line);
        return yes;
    }
};

// ---------- 应用 ----------

struct TocEntry {
    uint32_t page;
    char title[60];
};

struct IdxHead {
    uint32_t magic;
    uint16_t ver;
    uint8_t level, enc;
    uint32_t fsize, mtime, npages, ntoc;
};
constexpr uint32_t IDX_MAGIC = 0x58444952;  // "RIDX"

struct Book {
    std::string file, title;
    uint32_t size, hash;
    int pct;  // -1 = 没读过
    bool epub;
};

// EPUB 转出来的纯文本和书名信息，按文件名哈希放在缓存目录
void epubPaths(uint32_t hash, char* txt, char* meta)
{
    snprintf(txt, 48, "%s/%08x.txt", CACHE_DIR, (unsigned)hash);
    snprintf(meta, 48, "%s/%08x.meta", CACHE_DIR, (unsigned)hash);
}

constexpr int LIB_Y = 270, CARD_H = 128, CARD_STEP = 146, PER_PAGE = 4;
constexpr int TAB_Y = 186;
constexpr int XFER_X = 330, XFER_Y = 102, XFER_W = 180, XFER_H = 56;  // 标题右边的「无线传书」
constexpr int MENU_Y = 420, TOC_ROWS = 5, TOC_Y = MENU_Y + 80, TOC_H = 54;
constexpr int PROG_Y = TOC_Y + TOC_ROWS * TOC_H + 16, BAR_X = 190, BAR_W = 314;
constexpr int BTN_Y = 866;
constexpr int FULL_EVERY = 10;  // 每翻 10 页用高质量模式刷一次，减少残影

enum class Mode { Library, Converting, Indexing, Reading };

class Reader : public App {
public:
    const char* name() const override { return "读书"; }

    void onEnter() override
    {
        bookfont::begin();  // 有思源宋体字库默认 32 号，否则 efont 24 号
        _level = std::min(LEVEL_COUNT - 1, std::max(0, (int)hal::kvGetInt("rd_size", bookfont::ready() ? 1 : 0)));
        _mode = Mode::Library;
        _menu = false;
        _lib_page = 0;
        _msg[0] = 0;
        scanBooks();
        if (_tab == 1) weread::enter();
        drawLibrary(true);
    }

    void onLeave() override
    {
        if (_mode != Mode::Library) saveProgress();
        stopConvert();
        _lay.src.close();
    }

    bool onBack() override
    {
        if (_mode == Mode::Library) return false;
        if (_menu) {
            _menu = false;
            drawPage(epd_mode_t::epd_text);
            return true;
        }
        saveProgress();
        stopConvert();
        _lay.src.close();
        _mode = Mode::Library;
        scanBooks();
        drawLibrary(true);
        return true;
    }

    void onSwipe(int dir) override
    {
        if (_mode == Mode::Reading && !_menu) turn(dir < 0 ? 1 : -1);  // 手指往左划 = 下一页
    }

    void onTouch(int x, int y) override
    {
        if (_mode == Mode::Library) libraryTouch(x, y);
        else if (_mode == Mode::Reading) {
            if (_menu) menuTouch(x, y);
            else if (x > 180 && x < 360 && y > 300 && y < 660) {
                hal::click();
                openMenu();
            } else {
                turn(x < 180 ? -1 : 1);
            }
        }
    }

    void onLoop() override
    {
        if (_mode == Mode::Converting) stepConvert();
        if (_mode == Mode::Indexing) stepIndex();
        if (_dirty && hal::now() - _dirty_at > 2000) saveProgress();
        if (_mode == Mode::Library && _tab == 1 && weread::loop()) drawLibrary(false);
    }

private:
    Layout _lay;
    Mode _mode = Mode::Library;
    bool _menu = false;
    int _level = 0, _tab = 0, _lib_page = 0;
    std::vector<Book> _books;
    char _msg[64] = "";
    epub::Converter _conv;
    const char* _busy = "正在排版";

    std::string _file, _title;
    uint32_t _hash = 0;
    std::vector<uint32_t> _pages;
    std::vector<TocEntry> _toc;
    uint32_t _scan = 0, _target = 0, _idx_t0 = 0;
    bool _idx_shown = false;
    int _idx_drawn = 0;
    int _pg = 0, _turns = 0, _toc_page = 0;
    bool _dirty = false;
    uint32_t _dirty_at = 0;

    // ----- 书架 -----

    void scanBooks()
    {
        _books.clear();
        if (!hal::sd().mounted) return;
        mkdir(BOOK_DIR, 0775);  // 没有就建一个，方便往里放书
        DIR* dir = opendir(BOOK_DIR);
        if (!dir) return;
        while (dirent* e = readdir(dir)) {
            const char* nm = e->d_name;
            size_t len = strlen(nm);
            if (nm[0] == '.') continue;  // 跳过 Mac 的 ._ 文件
            bool is_txt = len >= 5 && !strcasecmp(nm + len - 4, ".txt");
            bool is_epub = len >= 6 && !strcasecmp(nm + len - 5, ".epub");
            if (!is_txt && !is_epub) continue;
            std::string path = std::string(BOOK_DIR) + "/" + nm;
            struct stat st;
            if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
            Book b{nm, std::string(nm, len - (is_epub ? 5 : 4)), (uint32_t)st.st_size, fnv1a(nm), -1, is_epub};
            if (is_epub) {  // 转换过的用书里写的书名
                char txt[48], meta[48];
                epubPaths(b.hash, txt, meta);
                epub::Meta m;
                if (epub::loadMeta(meta, b.size, (uint32_t)st.st_mtime, m) && m.title[0]) b.title = m.title;
            }
            char key[12];
            progressKey(key, "bp", b.hash);
            b.pct = hal::kvGetInt(key, -1);
            _books.push_back(b);
        }
        closedir(dir);
        char last[128] = "";
        hal::kvGetBlob("bk_last", last, sizeof(last));
        last[127] = 0;
        std::sort(_books.begin(), _books.end(), [&](const Book& a, const Book& b) {
            bool la = a.file == last, lb = b.file == last;  // 上次读的排第一
            if (la != lb) return la;
            return a.title < b.title;
        });
    }

    void drawLibrary(bool full)
    {
        if (full) {
            ui::pageBegin();
            ui::header("读书");
            ui::button(XFER_X, XFER_Y, XFER_W, XFER_H, "无线传书", false, ui::Size::S24);
        } else {
            ui::partBegin(epd_mode_t::epd_text);
            ui::d().fillRect(0, TAB_Y - 6, ui::W, ui::H - TAB_Y + 6, ui::WHITE);
        }
        ui::button(30, TAB_Y, 230, 56, "书库 · SD 卡", _tab == 0, ui::Size::S24);
        ui::button(280, TAB_Y, 230, 56, "微信读书", _tab == 1, ui::Size::S24);
        if (_tab == 1) {
            weread::draw();
        } else if (!hal::sd().mounted) {
            ui::text("没有读到 SD 卡", ui::W / 2, 420, ui::Size::S32, ui::gray(4), ui::WHITE, top_center);
            ui::text("插好后到「硬件自检」点「重读 SD 卡」", ui::W / 2, 486, ui::Size::S24, ui::gray(7), ui::WHITE, top_center);
        } else {
            int pages = std::max(1, ((int)_books.size() + PER_PAGE - 1) / PER_PAGE);
            _lib_page = std::min(_lib_page, pages - 1);
            int shown = 0;
            for (int k = 0; k < PER_PAGE; k++) {
                int i = _lib_page * PER_PAGE + k;
                if (i >= (int)_books.size()) break;
                drawCard(_books[i], LIB_Y + k * CARD_STEP, i);
                shown++;
            }
            if (pages > 1) {
                char buf[32];
                snprintf(buf, sizeof(buf), "%d / %d", _lib_page + 1, pages);
                ui::button(30, 856, 150, 56, "上一页", false, ui::Size::S24);
                ui::text(buf, ui::W / 2, 884, ui::Size::S24, ui::DARK, ui::WHITE, middle_center);
                ui::button(360, 856, 150, 56, "下一页", false, ui::Size::S24);
            } else if (shown < PER_PAGE) {
                int y = LIB_Y + shown * CARD_STEP;
                dashRect(30, y, 480, 128, ui::gray(9));
                ui::text("把 TXT / EPUB 放进 books 文件夹", ui::W / 2, y + 40, ui::Size::S24, ui::gray(5), ui::WHITE, top_center);
                ui::text("在 SD 卡根目录 · TXT 支持 UTF-8、GBK 编码", ui::W / 2, y + 80, ui::Size::S16, ui::gray(7), ui::WHITE, top_center);
            }
            if (_msg[0])  // 出错提示占用底部提示那一行，不和翻页按钮重叠
                ui::text(_msg, ui::W / 2, 922, ui::Size::S24, ui::BLACK, ui::WHITE, top_center);
            else
                ui::text("读的时候：点右边翻页 · 点左边上一页 · 点中间出菜单", ui::W / 2, 926, ui::Size::S16, ui::MID, ui::WHITE,
                         top_center);
        }
        if (full) ui::pageEnd();
        else ui::partEnd();
    }

    void drawCard(const Book& b, int y, int i)
    {
        auto& d = ui::d();
        ui::frame(30, y, 480, CARD_H, 18, 2, ui::BLACK);
        d.fillRoundRect(54, y + 17, 62, 94, 6, ui::gray(i % 2 ? 6 : 2));
        d.fillRect(62, y + 17, 3, 94, ui::gray(10));
        char buf[160];
        fitText(b.title.c_str(), ui::Size::S32, 350, buf, sizeof(buf));
        ui::text(buf, 140, y + 18, ui::Size::S32);
        const char* kind = b.epub ? "EPUB" : "TXT";
        if (b.size >= 1024 * 1024) snprintf(buf, sizeof(buf), "%s · %.1f MB", kind, b.size / 1048576.0);
        else snprintf(buf, sizeof(buf), "%s · %u KB", kind, (unsigned)((b.size + 1023) / 1024));
        ui::text(buf, 140, y + 62, ui::Size::S16, ui::gray(5));
        if (b.pct < 0) {
            ui::text("未读", 140, y + 90, ui::Size::S16, ui::gray(8));
        } else {
            d.fillRoundRect(140, y + 96, 270, 8, 4, ui::gray(12));
            d.fillRoundRect(140, y + 96, std::max(8, 270 * std::min(100, b.pct) / 100), 8, 4, ui::BLACK);
            snprintf(buf, sizeof(buf), b.pct >= 100 ? "读完" : "%d%%", b.pct);
            ui::text(buf, 488, y + 92, ui::Size::S16, ui::BLACK, ui::WHITE, top_right);
        }
    }

    void libraryTouch(int x, int y)
    {
        if (ui::hit(x, y, XFER_X, XFER_Y, XFER_W, XFER_H)) {
            hal::click();
            appOpen(transferApp());
            return;
        }
        for (int t = 0; t < 2; t++) {
            if (ui::hit(x, y, 30 + t * 250, TAB_Y, 230, 56) && _tab != t) {
                hal::click();
                _tab = t;
                if (_tab == 1) weread::enter();
                drawLibrary(false);
                return;
            }
        }
        if (_tab == 1) {
            if (weread::touch(x, y)) drawLibrary(false);
            return;
        }
        if (_tab != 0) return;
        int pages = std::max(1, ((int)_books.size() + PER_PAGE - 1) / PER_PAGE);
        if (pages > 1 && y >= 846 && y < 922) {
            int np = _lib_page + (x < ui::W / 2 ? -1 : 1);
            if (np >= 0 && np < pages) {
                hal::click();
                _lib_page = np;
                drawLibrary(false);
            }
            return;
        }
        for (int k = 0; k < PER_PAGE; k++) {
            int i = _lib_page * PER_PAGE + k;
            if (i < (int)_books.size() && ui::hit(x, y, 30, LIB_Y + k * CARD_STEP, 480, CARD_H)) {
                hal::click();
                openBook(_books[i]);
                return;
            }
        }
    }

    // ----- 打开、分页 -----

    void openBook(const Book& b)
    {
        std::string path = std::string(BOOK_DIR) + "/" + b.file;
        _file = b.file;
        _title = b.title;
        _hash = b.hash;
        _lay.marked = b.epub;
        if (b.epub) {
            openEpub(path);
            return;
        }
        if (!_lay.src.open(path.c_str())) {
            snprintf(_msg, sizeof(_msg), "打不开这本书");
            drawLibrary(false);
            return;
        }
        openReady();
    }

    // EPUB：转换过且没改过就直接读转好的文本，否则先转换
    void openEpub(const std::string& path)
    {
        char txt[48], meta[48];
        epubPaths(_hash, txt, meta);
        struct stat st;
        epub::Meta m;
        if (stat(path.c_str(), &st) == 0 && epub::loadMeta(meta, st.st_size, st.st_mtime, m) && _lay.src.open(txt)) {
            if (m.title[0]) _title = m.title;
            openReady();
            return;
        }
        mkdir(CACHE_DIR, 0775);
        if (!_conv.begin(path.c_str(), txt)) {
            copyUtf8(_msg, sizeof(_msg), _conv.error());
            drawLibrary(false);
            return;
        }
        _msg[0] = 0;
        if (_conv.meta().title[0]) _title = _conv.meta().title;
        _mode = Mode::Converting;
        _busy = "正在解析 EPUB";
        _idx_t0 = hal::now();
        _idx_shown = false;
        _idx_drawn = 0;
    }

    void stepConvert()
    {
        uint32_t t0 = hal::now();
        int left = 1;
        while (hal::now() - t0 < 60 && left > 0) left = _conv.step();
        if (left > 0) {
            busyProgress(_conv.percent());
            return;
        }
        char txt[48], meta[48];
        epubPaths(_hash, txt, meta);
        bool ok = left == 0 && _conv.finish(meta);
        ESP_LOGI(TAG, "EPUB 转换%s，用时 %u ms", ok ? "完成" : "失败", (unsigned)(hal::now() - _idx_t0));
        if (ok) {
            for (int lv = 0; lv < LEVEL_COUNT; lv++) {  // 文本重新生成了，旧的分页作废
                char idx[64];
                snprintf(idx, sizeof(idx), "%s/%08x-%d.idx", CACHE_DIR, (unsigned)_hash, lv);
                remove(idx);
            }
            ok = _lay.src.open(txt);
        }
        if (!ok) {
            copyUtf8(_msg, sizeof(_msg), _conv.error()[0] ? _conv.error() : "打不开这本书");
            _conv.abort();
            remove(txt);
            _mode = Mode::Library;
            drawLibrary(true);
            return;
        }
        openReady();
    }

    // 中途退出：丢掉没转完的文本
    void stopConvert()
    {
        if (_mode != Mode::Converting) return;
        _conv.abort();
        char txt[48], meta[48];
        epubPaths(_hash, txt, meta);
        remove(txt);
    }

    // 文件已经打开（TXT 原文件或 EPUB 转好的文本）：记下上次读的书，开始分页
    void openReady()
    {
        _msg[0] = 0;
        char last[128] = "";
        snprintf(last, sizeof(last), "%s", _file.c_str());
        hal::kvSetBlob("bk_last", last, sizeof(last));
        char key[12];
        progressKey(key, "bo", _hash);
        _target = (uint32_t)hal::kvGetInt(key, 0);
        ESP_LOGI(TAG, "打开 %s：%u 字节，编码 %d", _file.c_str(), (unsigned)_lay.src.size(), (int)_lay.src.enc());
        startIndex();
    }

    void startIndex()
    {
        _lay.setLevel(_level);
        _menu = false;
        if (loadCache()) {
            enterReading();
            return;
        }
        _pages.clear();
        _toc.clear();
        _pages.reserve(_lay.src.size() / 700 + 16);
        _scan = _lay.src.dataStart();
        _pages.push_back(_scan);
        _mode = Mode::Indexing;
        _busy = "正在排版";
        _idx_t0 = hal::now();
        _idx_shown = false;
        _idx_drawn = 0;
    }

    void stepIndex()
    {
        uint32_t t0 = hal::now();
        bool done = false;
        while (hal::now() - t0 < 60) {
            uint32_t next = _lay.page(_scan);
            if (_lay.has_heading && _toc.size() < 4000) {
                TocEntry e{(uint32_t)_pages.size() - 1, ""};
                copyUtf8(e.title, sizeof(e.title), _lay.heading);
                _toc.push_back(e);
            }
            if (next >= _lay.src.size() || next <= _scan) {
                done = true;
                break;
            }
            _pages.push_back(next);
            _scan = next;
        }
        if (done) {
            ESP_LOGI(TAG, "分页完成：%u 页，%u 章，用时 %u ms", (unsigned)_pages.size(), (unsigned)_toc.size(),
                     (unsigned)(hal::now() - _idx_t0));
            saveCache();
            enterReading();
            return;
        }
        busyProgress((int)((uint64_t)_scan * 100 / std::max<uint32_t>(1, _lay.src.size())));
    }

    // 超过 0.4 秒才出等待页，之后每涨 10% 刷一次进度条
    void busyProgress(int pct)
    {
        if (!_idx_shown && hal::now() - _idx_t0 > 400) {
            _idx_shown = true;
            _idx_drawn = pct;
            drawIndexing(pct, true);
        } else if (_idx_shown && pct >= _idx_drawn + 10) {
            _idx_drawn = pct;
            drawIndexing(pct, false);
        }
    }

    void drawIndexing(int pct, bool full)
    {
        auto& d = ui::d();
        if (full) {
            ui::partBegin(epd_mode_t::epd_text);
            d.fillScreen(ui::WHITE);
            char buf[160];
            fitText(_title.c_str(), ui::Size::S32, 460, buf, sizeof(buf));
            ui::text(buf, ui::W / 2, 360, ui::Size::S32, ui::BLACK, ui::WHITE, top_center);
            ui::text(_busy, ui::W / 2, 430, ui::Size::S24, ui::DARK, ui::WHITE, top_center);
            ui::text("大文件第一次打开要等一会，之后就快了", ui::W / 2, 560, ui::Size::S16, ui::MID, ui::WHITE, top_center);
        } else {
            ui::partBegin(epd_mode_t::epd_fast);
        }
        ui::frame(90, 490, 360, 20, 4, 2, ui::BLACK);
        d.fillRect(94, 494, 352 * pct / 100, 12, ui::BLACK);
        ui::partEnd();
    }

    // 分页结果和字库有关：用不用思源宋体分开记
    static uint16_t layoutVer() { return LAYOUT_VER | (bookfont::ready() ? 0x8000 : 0); }

    void cachePath(char* out, size_t cap) { snprintf(out, cap, "%s/%08x-%d.idx", CACHE_DIR, (unsigned)_hash, _level); }

    bool loadCache()
    {
        char path[64];
        cachePath(path, sizeof(path));
        FILE* f = fopen(path, "rb");
        if (!f) return false;
        IdxHead h{};
        bool ok = fread(&h, sizeof(h), 1, f) == 1 && h.magic == IDX_MAGIC && h.ver == layoutVer() && h.level == _level &&
                  h.enc == (uint8_t)_lay.src.enc() && h.fsize == _lay.src.size() && h.mtime == _lay.src.mtime() &&
                  h.npages > 0 && h.npages < 2000000 && h.ntoc <= 4000;
        if (ok) {
            _pages.resize(h.npages);
            _toc.resize(h.ntoc);
            ok = fread(_pages.data(), 4, h.npages, f) == h.npages &&
                 (h.ntoc == 0 || fread(_toc.data(), sizeof(TocEntry), h.ntoc, f) == h.ntoc);
        }
        fclose(f);
        if (!ok) {
            _pages.clear();
            _toc.clear();
        }
        return ok;
    }

    void saveCache()
    {
        mkdir(CACHE_DIR, 0775);
        char path[64];
        cachePath(path, sizeof(path));
        FILE* f = fopen(path, "wb");
        if (!f) return;
        IdxHead h{IDX_MAGIC, layoutVer(), (uint8_t)_level, (uint8_t)_lay.src.enc(), _lay.src.size(), _lay.src.mtime(),
                  (uint32_t)_pages.size(), (uint32_t)_toc.size()};
        fwrite(&h, sizeof(h), 1, f);
        fwrite(_pages.data(), 4, _pages.size(), f);
        if (!_toc.empty()) fwrite(_toc.data(), sizeof(TocEntry), _toc.size(), f);
        fclose(f);
    }

    // ----- 阅读 -----

    int pageOf(uint32_t off)
    {
        auto it = std::upper_bound(_pages.begin(), _pages.end(), off);
        return std::max(0, (int)(it - _pages.begin()) - 1);
    }

    int chapterOf(int pg)
    {
        int c = -1;
        for (int i = 0; i < (int)_toc.size() && (int)_toc[i].page <= pg; i++) c = i;
        return c;
    }

    void enterReading()
    {
        _pg = pageOf(_target);
        _mode = Mode::Reading;
        _menu = false;
        _turns = 0;
        markDirty();  // 打开过就算读过，书架上显示进度
        ui::pageBegin();
        drawPageContent();
        ui::pageEnd();
    }

    void drawPage(epd_mode_t mode)
    {
        ui::partBegin(mode);
        ui::d().fillScreen(ui::WHITE);
        drawPageContent();
        ui::partEnd();
    }

    void drawPageContent()
    {
        _lay.page(_pages[_pg]);
        _lay.draw();
        // 顶部：书名 · 章节（点左上角回书架），右上角电量
        char head[200], buf[200];
        int c = chapterOf(_pg);
        if (c >= 0) snprintf(head, sizeof(head), "< %s · %s", _title.c_str(), _toc[c].title);
        else snprintf(head, sizeof(head), "< %s", _title.c_str());
        fitText(head, ui::Size::S16, 400, buf, sizeof(buf));
        ui::text(buf, 24, 30, ui::Size::S16, ui::gray(6));
        int pct = hal::batteryPercent();
        if (pct >= 0) {
            snprintf(buf, sizeof(buf), "%d%%", pct);
            ui::text(buf, ui::W - 24, 30, ui::Size::S16, ui::gray(6), ui::WHITE, top_right);
        }
        // 底部：进度条 + 页码
        int total = (int)_pages.size();
        ui::d().fillRect(X0, 910, CW, 2, ui::gray(12));
        ui::d().fillRect(X0, 910, CW * (_pg + 1) / total, 2, ui::BLACK);
        snprintf(buf, sizeof(buf), "%d / %d", _pg + 1, total);
        ui::text(buf, ui::W / 2, 922, ui::Size::S16, ui::gray(6), ui::WHITE, top_center);
    }

    void turn(int dir)
    {
        int np = _pg + dir;
        if (np < 0 || np >= (int)_pages.size()) {
            hal::beep(800, 60);  // 第一页 / 最后一页
            return;
        }
        _pg = np;
        _turns++;
        markDirty();
        drawPage(_turns % FULL_EVERY == 0 ? epd_mode_t::epd_quality : epd_mode_t::epd_text);
    }

    void markDirty()
    {
        _dirty = true;
        _dirty_at = hal::now();
    }

    void saveProgress()
    {
        _dirty = false;
        if (_pages.empty() || _mode != Mode::Reading) return;
        char key[12];
        progressKey(key, "bo", _hash);
        hal::kvSetInt(key, (int32_t)_pages[_pg]);
        progressKey(key, "bp", _hash);
        hal::kvSetInt(key, (_pg + 1) * 100 / (int)_pages.size());
    }

    // ----- 菜单：目录 / 进度 / 字号 -----

    void openMenu()
    {
        _menu = true;
        int c = chapterOf(_pg);
        _toc_page = c < 0 ? 0 : c / TOC_ROWS;
        drawMenu();
    }

    void drawMenu()
    {
        auto& d = ui::d();
        ui::partBegin(epd_mode_t::epd_text);
        d.fillRect(0, MENU_Y, ui::W, ui::H - MENU_Y, ui::WHITE);
        d.fillRect(0, MENU_Y, ui::W, 3, ui::BLACK);
        ui::text("目录", 36, MENU_Y + 26, ui::Size::S24, ui::gray(6));
        int groups = std::max(1, ((int)_toc.size() + TOC_ROWS - 1) / TOC_ROWS);
        char buf[96];
        if (groups > 1) {
            snprintf(buf, sizeof(buf), "%d / %d", _toc_page + 1, groups);
            ui::text(buf, 360, MENU_Y + 30, ui::Size::S16, ui::gray(6), ui::WHITE, top_right);
            ui::button(376, MENU_Y + 16, 60, 48, "<", false, ui::Size::S24);
            ui::button(448, MENU_Y + 16, 60, 48, ">", false, ui::Size::S24);
        }
        if (_toc.empty()) {
            ui::text("没有识别到章节", 36, TOC_Y + 14, ui::Size::S24, ui::gray(8));
        } else {
            int cur = chapterOf(_pg);
            for (int r = 0; r < TOC_ROWS; r++) {
                int i = _toc_page * TOC_ROWS + r;
                if (i >= (int)_toc.size()) break;
                fitText(_toc[i].title, ui::Size::S24, 420, buf, sizeof(buf));
                int y = TOC_Y + r * TOC_H + 14;
                if (i == cur) d.fillCircle(46, y + 12, 6, ui::BLACK);
                ui::text(buf, 68, y, ui::Size::S24, i == cur ? ui::BLACK : ui::gray(5));
            }
        }
        // 进度：点条上任意位置跳过去
        int pct = (_pg + 1) * 100 / (int)_pages.size();
        snprintf(buf, sizeof(buf), "进度 %d%%", pct);
        ui::text(buf, 36, PROG_Y + 8, ui::Size::S24, ui::gray(6));
        d.fillRoundRect(BAR_X, PROG_Y + 14, BAR_W, 12, 6, ui::gray(12));
        int kx = BAR_X + BAR_W * _pg / std::max(1, (int)_pages.size() - 1);
        d.fillRoundRect(BAR_X, PROG_Y + 14, std::max(12, kx - BAR_X), 12, 6, ui::BLACK);
        d.fillCircle(kx, PROG_Y + 20, 14, ui::BLACK);
        // 字号 + 回书架
        ui::button(36, BTN_Y, 100, 64, "A-", false, ui::Size::S24);
        snprintf(buf, sizeof(buf), "%d", _lay.px());
        ui::text(buf, 186, BTN_Y + 32, ui::Size::S24, ui::BLACK, ui::WHITE, middle_center);
        ui::button(236, BTN_Y, 100, 64, "A+", false, ui::Size::S24);
        ui::button(356, BTN_Y, 148, 64, "回书架", true, ui::Size::S24);
        ui::partEnd();
    }

    void menuTouch(int x, int y)
    {
        if (y < MENU_Y) {  // 点上半屏 = 收起菜单
            _menu = false;
            drawPage(epd_mode_t::epd_text);
            return;
        }
        int groups = std::max(1, ((int)_toc.size() + TOC_ROWS - 1) / TOC_ROWS);
        if (groups > 1 && ui::hit(x, y, 370, MENU_Y + 8, 150, 64)) {
            int np = _toc_page + (x < 442 ? -1 : 1);
            if (np >= 0 && np < groups) {
                hal::click();
                _toc_page = np;
                drawMenu();
            }
            return;
        }
        if (y >= TOC_Y && y < TOC_Y + TOC_ROWS * TOC_H) {
            int i = _toc_page * TOC_ROWS + (y - TOC_Y) / TOC_H;
            if (i < (int)_toc.size()) {
                hal::click();
                jumpTo((int)_toc[i].page);
            }
            return;
        }
        if (y >= PROG_Y - 10 && y < PROG_Y + 50 && x >= BAR_X - 20) {
            hal::click();
            int pg = (int)((int64_t)std::min(BAR_W, std::max(0, x - BAR_X)) * ((int)_pages.size() - 1) / BAR_W);
            jumpTo(pg);
            return;
        }
        if (ui::hit(x, y, 36, BTN_Y, 100, 64)) setLevel(_level - 1);
        else if (ui::hit(x, y, 236, BTN_Y, 100, 64)) setLevel(_level + 1);
        else if (ui::hit(x, y, 356, BTN_Y, 148, 64)) {
            hal::click();
            _menu = false;
            onBack();
        }
    }

    void jumpTo(int pg)
    {
        _pg = std::min((int)_pages.size() - 1, std::max(0, pg));
        _menu = false;
        markDirty();
        drawPage(epd_mode_t::epd_quality);
    }

    void setLevel(int lv)
    {
        if (lv < 0 || lv >= LEVEL_COUNT || lv == _level) {
            hal::beep(800, 60);
            return;
        }
        hal::click();
        _target = _pages[_pg];  // 换字号后回到同一处
        _level = lv;
        hal::kvSetInt("rd_size", _level);
        startIndex();
    }
};

}  // namespace

App* readApp()
{
    static Reader app;
    return &app;
}

// 首页格子上的小字：上次读到哪
const char* readGlance()
{
    static char buf[32];
    char last[128] = "";
    if (!hal::kvGetBlob("bk_last", last, sizeof(last)) || !last[0]) return nullptr;
    last[127] = 0;
    char key[12];
    progressKey(key, "bp", fnv1a(last));
    int pct = hal::kvGetInt(key, -1);
    if (pct < 0) return nullptr;
    snprintf(buf, sizeof(buf), pct >= 100 ? "读完了" : "读到 %d%%", pct);
    return buf;
}
