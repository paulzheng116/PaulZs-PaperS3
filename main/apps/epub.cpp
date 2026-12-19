// EPUB 转纯文本：ZIP（芯片 ROM 自带的 tinfl 解压）→ container.xml → OPF（书名、阅读顺序）→ NCX / nav 目录 → 逐个 XHTML 去标签。
#include "epub.h"

#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_log.h>
#include <fcntl.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "miniz.h"


namespace epub {
namespace {

const char* TAG = "epub";
constexpr uint32_t META_MAGIC = 0x4154454D;  // "META"
constexpr size_t BOUNCE = 16384;             // 从 SD 卡读：先进内部 RAM（能 DMA）再拷到 PSRAM
constexpr size_t OUTBUF = 16384;
constexpr uint32_t MAX_ENTRY = 8u << 20;     // 单个文件解压后最多 8MB

struct Entry {
    std::string name;
    uint16_t method;
    uint32_t csize, usize, lofs;
};

struct TocItem {
    std::string path, frag, title;
    bool used = false;
};

// ---------- 小工具 ----------

uint16_t le16(const uint8_t* p) { return p[0] | p[1] << 8; }
uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

void putUtf8(std::string& s, uint32_t cp)
{
    if (cp < 0x80) s += (char)cp;
    else if (cp < 0x800) { s += (char)(0xC0 | cp >> 6); s += (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { s += (char)(0xE0 | cp >> 12); s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F)); }
    else { s += (char)(0xF0 | cp >> 18); s += (char)(0x80 | ((cp >> 12) & 0x3F)); s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F)); }
}

uint32_t utf8Next(const char*& p, const char* e)
{
    uint8_t b = (uint8_t)*p++;
    if (b < 0x80) return b;
    int n = (b & 0xE0) == 0xC0 ? 1 : (b & 0xF0) == 0xE0 ? 2 : (b & 0xF8) == 0xF0 ? 3 : 0;
    if (!n) return 0xFFFD;
    uint32_t cp = b & (0x3F >> n);
    for (int i = 0; i < n; i++) {
        if (p >= e || ((uint8_t)*p & 0xC0) != 0x80) return 0xFFFD;
        cp = cp << 6 | ((uint8_t)*p++ & 0x3F);
    }
    return cp;
}

// &amp; &#12288; &#x3000; 之类；认不出的原样返回 '&'
uint32_t entity(const char*& p, const char* e)
{
    const char* q = p + 1;
    const char* semi = q;
    while (semi < e && semi - q < 12 && *semi != ';') semi++;
    if (semi >= e || *semi != ';') { p++; return '&'; }
    std::string name(q, semi);
    uint32_t cp = 0;
    if (!name.empty() && name[0] == '#') {
        cp = (name.size() > 1 && (name[1] == 'x' || name[1] == 'X')) ? strtoul(name.c_str() + 2, nullptr, 16) : strtoul(name.c_str() + 1, nullptr, 10);
    } else {
        static const struct { const char* n; uint32_t c; } NAMED[] = {
            {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"nbsp", ' '}, {"ensp", ' '},
            {"emsp", 0x3000}, {"thinsp", ' '}, {"mdash", 0x2014}, {"ndash", 0x2013}, {"hellip", 0x2026},
            {"ldquo", 0x201C}, {"rdquo", 0x201D}, {"lsquo", 0x2018}, {"rsquo", 0x2019}, {"middot", 0xB7},
            {"copy", 0xA9}, {"times", 0xD7}, {"laquo", 0xAB}, {"raquo", 0xBB},
        };
        for (auto& x : NAMED)
            if (name == x.n) cp = x.c;
    }
    if (!cp) { p++; return '&'; }
    p = semi + 1;
    return cp;
}

std::string decodeText(const char* p, const char* e)
{
    std::string s;
    while (p < e) putUtf8(s, *p == '&' ? entity(p, e) : utf8Next(p, e));
    return s;
}

bool isCJK(uint32_t c) { return c >= 0x2E80; }  // 中日韩文字、全角标点：两边不加空格

// 收一段文字：连续空白合成一个空格，段首空白去掉；
// 两个中文字之间的源码换行（排版软件折的行）去掉，不然会多出空格
struct Line {
    std::string s;
    bool pend = false, pend_nl = false;
    uint32_t last = 0;
    bool put(uint32_t cp)
    {
        if (cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == 0xA0) {
            if (!s.empty()) pend = true;
            if (cp == '\n' || cp == '\r') pend_nl = true;
            return false;
        }
        if (cp < 0x20 || cp == 0xFEFF) return false;
        if (pend && !(pend_nl && isCJK(last) && isCJK(cp))) s += ' ';
        pend = pend_nl = false;
        putUtf8(s, cp);
        last = cp;
        return true;
    }
    // 普通字符成段原样拷贝，只有空白、控制字符、实体逐个处理（逐字 put 太慢，1MB 要 1 秒多）
    bool putText(const char* p, const char* e)
    {
        bool vis = false;
        const char* run = nullptr;  // 正在原样拷贝的一段的起点
        auto flush = [&](const char* end) {
            if (run) s.append(run, end - run);
            run = nullptr;
        };
        while (p < e) {
            const char* at = p;
            if (*p == '&') {
                flush(at);
                vis |= put(entity(p, e));
                continue;
            }
            uint32_t cp = utf8Next(p, e);
            if (cp <= ' ' || cp == 0xA0 || cp == 0xFEFF || cp == 0xFFFD) {  // 空白、控制字符、坏字节
                flush(at);
                vis |= put(cp);
                continue;
            }
            if (!run) {
                if (pend && !(pend_nl && isCJK(last) && isCJK(cp))) s += ' ';
                pend = pend_nl = false;
                run = at;
            }
            last = cp;
            vis = true;
        }
        flush(p);
        return vis;
    }
    void clear()
    {
        s.clear();
        pend = pend_nl = false;
        last = 0;
    }
};

std::string stripSpace(const std::string& s)
{
    std::string r;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == ' ') continue;
        if (!s.compare(i, 3, "\xE3\x80\x80")) { i += 2; continue; }  // 全角空格
        r += s[i];
    }
    return r;
}

// s 是标题 t 本身或其中一截（比如标题拆成「第一章」「风起」两段写）
bool partOfTitle(const std::string& t, const std::string& s)
{
    std::string x = stripSpace(t), y = stripSpace(s);
    return !y.empty() && y.size() <= x.size() && x.find(y) != std::string::npos;
}

// s 把标题 t 写得更全（目录只写「第一章」，正文写「第一章 风起」）
bool extendsTitle(const std::string& t, const std::string& s)
{
    std::string x = stripSpace(t), y = stripSpace(s);
    return x.size() >= 6 && y.size() > x.size() && y.size() <= x.size() + 30 && !y.compare(0, x.size(), x);
}

// ---------- 路径 ----------

std::string dirOf(const std::string& p)
{
    size_t i = p.rfind('/');
    return i == std::string::npos ? "" : p.substr(0, i + 1);
}

std::string urlDecode(const std::string& s)
{
    std::string r;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size() && isxdigit((uint8_t)s[i + 1]) && isxdigit((uint8_t)s[i + 2])) {
            r += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        } else {
            r += s[i];
        }
    }
    return r;
}

// 相对 base_dir 的 href → 压缩包里的完整路径（处理 ../ 和 %20），# 后面的锚点放进 frag
std::string resolve(const std::string& base_dir, std::string href, std::string* frag = nullptr)
{
    size_t h = href.find('#');
    if (frag) *frag = h == std::string::npos ? "" : href.substr(h + 1);
    if (h != std::string::npos) href.resize(h);
    href = urlDecode(href);
    std::string full = (!href.empty() && href[0] == '/') ? href.substr(1) : base_dir + href;
    std::vector<std::string> parts;
    size_t i = 0;
    while (i <= full.size()) {
        size_t j = full.find('/', i);
        if (j == std::string::npos) j = full.size();
        std::string seg = full.substr(i, j - i);
        if (seg == "..") {
            if (!parts.empty()) parts.pop_back();
        } else if (!seg.empty() && seg != ".") {
            parts.push_back(seg);
        }
        i = j + 1;
    }
    std::string r;
    for (auto& p : parts) r += (r.empty() ? "" : "/") + p;
    return r;
}

// ---------- XML 小扫描器（够用就好：标签、属性、文字、注释、CDATA） ----------

struct Tok {
    enum Kind { Text, Open, Close, Empty } kind;
    const char *b, *e;    // 文字内容，或标签名
    const char *ab, *ae;  // 属性区
};

class Xml {
public:
    Xml(const char* b, const char* e) : _p(b), _end(e) {}

    bool next(Tok& t)
    {
        while (_p < _end) {
            if (*_p != '<') {
                t.kind = Tok::Text;
                t.b = _p;
                const char* q = (const char*)memchr(_p, '<', _end - _p);
                _p = q ? q : _end;
                t.e = _p;
                return true;
            }
            if (starts("<!--")) { skipPast("-->"); continue; }
            if (starts("<![CDATA[")) {
                t.kind = Tok::Text;
                t.b = _p + 9;
                static const char END[] = "]]>";
                const char* q = std::search(t.b, _end, END, END + 3);
                t.e = q;
                _p = q < _end ? q + 3 : _end;
                return true;
            }
            if (_p + 1 < _end && (_p[1] == '?' || _p[1] == '!')) { skipPast(">"); continue; }
            const char* q = _p + 1;
            bool closing = q < _end && *q == '/';
            if (closing) q++;
            t.b = q;
            while (q < _end && !isspace((uint8_t)*q) && *q != '>' && *q != '/') q++;
            t.e = q;
            t.ab = q;
            char quote = 0;
            while (q < _end) {
                if (quote) {
                    if (*q == quote) quote = 0;
                } else if (*q == '"' || *q == '\'') {
                    quote = *q;
                } else if (*q == '>') {
                    break;
                }
                q++;
            }
            bool self = q > t.ab && q[-1] == '/';
            t.ae = self ? q - 1 : q;
            _p = q < _end ? q + 1 : _end;
            t.kind = closing ? Tok::Close : self ? Tok::Empty : Tok::Open;
            return true;
        }
        return false;
    }

private:
    const char *_p, *_end;
    bool starts(const char* s) const
    {
        size_t n = strlen(s);
        return (size_t)(_end - _p) >= n && !memcmp(_p, s, n);
    }
    void skipPast(const char* s)
    {
        const char* q = std::search(_p, _end, s, s + strlen(s));
        _p = q < _end ? q + strlen(s) : _end;
    }
};

// 标签名（忽略 dc: 这样的前缀，不分大小写）
bool nameIs(const Tok& t, const char* n)
{
    const char* b = t.b;
    for (const char* c = t.b; c < t.e; c++)
        if (*c == ':') b = c + 1;
    size_t len = strlen(n);
    return (size_t)(t.e - b) == len && !strncasecmp(b, n, len);
}

bool attr(const Tok& t, const char* name, std::string& out)
{
    size_t len = strlen(name);
    const char* q = t.ab;
    while (q < t.ae) {
        while (q < t.ae && isspace((uint8_t)*q)) q++;
        const char* nb = q;
        while (q < t.ae && *q != '=' && !isspace((uint8_t)*q)) q++;
        const char* ne = q;
        while (q < t.ae && isspace((uint8_t)*q)) q++;
        if (q < t.ae && *q == '=') {
            q++;
            while (q < t.ae && isspace((uint8_t)*q)) q++;
            const char *vb, *ve;
            if (q < t.ae && (*q == '"' || *q == '\'')) {
                char quote = *q++;
                vb = q;
                while (q < t.ae && *q != quote) q++;
                ve = q;
                if (q < t.ae) q++;
            } else {
                vb = q;
                while (q < t.ae && !isspace((uint8_t)*q)) q++;
                ve = q;
            }
            if ((size_t)(ne - nb) == len && !strncasecmp(nb, name, len)) {
                out = decodeText(vb, ve);
                return true;
            }
        } else if (nb == ne) {
            q++;
        }
    }
    return false;
}

bool anyName(const Tok& t, const char* const* names)
{
    for (; *names; names++)
        if (nameIs(t, *names)) return true;
    return false;
}

const char* const SKIP_TAGS[] = {"head", "script", "style", "title", "rt", "rp", "svg", nullptr};
const char* const BLOCK_TAGS[] = {"p",      "div",    "br",     "hr",     "li",     "ul",      "ol",   "dl",
                                  "dt",     "dd",     "blockquote", "section", "article", "aside", "header",
                                  "footer", "nav",    "figure", "figcaption", "table", "tr",    "td",   "th",
                                  "caption", "pre",   "address", "body",  "main",   "center",  nullptr};

int headingLevel(const Tok& t)
{
    const char* b = t.b;
    for (const char* c = t.b; c < t.e; c++)
        if (*c == ':') b = c + 1;
    if (t.e - b == 2 && (b[0] == 'h' || b[0] == 'H') && b[1] >= '1' && b[1] <= '6') return b[1] - '0';
    return 0;
}

// 读写 SD 卡的缓冲：优先放内部 RAM（SD 卡驱动能整块 DMA，快）。开着 Wi-Fi 时内部 RAM 常凑不出连续 16KB
// （2026-12-11 实测最大块只剩 15KB，转换直接报「SD 卡写不进去」），这时退回 PSRAM：驱动逐扇区中转，慢一些但能用
void* sdBuf(size_t n)
{
    void* p = heap_caps_malloc(n, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (p) return p;
    ESP_LOGW(TAG, "内部 RAM 凑不出 %u 字节（最大块 %u），缓冲改放 PSRAM", (unsigned)n,
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    return heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
}

// ---------- 写输出 ----------

class Out {
public:
    bool open(const char* path)
    {
        _buf = (char*)sdBuf(OUTBUF);
        _fd = ::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0664);
        if (_fd < 0) ESP_LOGW(TAG, "输出文件开不了：%s（errno %d）", path, errno);
        return _buf && _fd >= 0;
    }
    void close()
    {
        para();
        flush();
        if (_fd >= 0) ::close(_fd);
        _fd = -1;
        free(_buf);
        _buf = nullptr;
    }
    // 结束当前段落
    void para()
    {
        if (cur.s.empty()) return;
        raw(cur.s.data(), cur.s.size());
        raw("\n", 1);
        text_bytes += cur.s.size();
        cur.clear();
    }
    void heading(const std::string& t)
    {
        para();
        raw("\x01", 1);
        raw(t.data(), t.size());
        raw("\n", 1);
    }
    Line cur;
    size_t text_bytes = 0;

private:
    int _fd = -1;
    char* _buf = nullptr;
    size_t _n = 0;
    void raw(const char* p, size_t n)
    {
        while (n) {
            size_t k = std::min(n, OUTBUF - _n);
            memcpy(_buf + _n, p, k);
            _n += k;
            p += k;
            n -= k;
            if (_n == OUTBUF) flush();
        }
    }
    void flush()
    {
        if (_fd >= 0 && _n) ::write(_fd, _buf, _n);
        _n = 0;
    }
};

}  // namespace

// ---------- 转换器 ----------

struct Converter::Impl {
    int fd = -1;
    uint32_t zsize = 0;
    std::vector<Entry> entries;
    std::vector<std::string> spine;  // 阅读顺序里每个 XHTML 的完整路径
    std::vector<TocItem> toc;
    std::vector<uint32_t> spine_sz;  // 每个 XHTML 压缩后的大小，算进度用
    uint32_t total_sz = 0, done_sz = 0, chunks = 0;
    size_t next = 0;
    Out out;
    uint8_t* bounce = nullptr;

    ~Impl()
    {
        if (fd >= 0) ::close(fd);
        free(bounce);
    }

    bool readAt(uint32_t off, uint8_t* dst, uint32_t len)
    {
        if (lseek(fd, off, SEEK_SET) < 0) return false;
        while (len) {
            uint32_t k = std::min<uint32_t>(len, BOUNCE);
            if (::read(fd, bounce, k) != (ssize_t)k) return false;
            memcpy(dst, bounce, k);
            dst += k;
            len -= k;
            if (++chunks % 8 == 0) vTaskDelay(1);  // 大文件一口气读好几秒，让一下空闲任务，免得看门狗报警
        }
        return true;
    }

    bool readCentral()
    {
        uint32_t tail = std::min<uint32_t>(zsize, 65557);
        std::vector<uint8_t> buf(tail);
        if (tail < 22 || !readAt(zsize - tail, buf.data(), tail)) return false;
        int eocd = -1;
        for (int i = (int)tail - 22; i >= 0; i--)
            if (le32(&buf[i]) == 0x06054b50) { eocd = i; break; }
        if (eocd < 0) return false;
        uint32_t cd_size = le32(&buf[eocd + 12]), cd_off = le32(&buf[eocd + 16]);
        if (cd_off + cd_size > zsize || cd_size > (4u << 20)) return false;
        std::vector<uint8_t> cd(cd_size);
        if (!readAt(cd_off, cd.data(), cd_size)) return false;
        for (uint32_t p = 0; p + 46 <= cd_size && le32(&cd[p]) == 0x02014b50;) {
            uint16_t nlen = le16(&cd[p + 28]), xlen = le16(&cd[p + 30]), clen = le16(&cd[p + 32]);
            if (p + 46 + nlen > cd_size) break;
            entries.push_back(Entry{std::string((const char*)&cd[p + 46], nlen), le16(&cd[p + 10]), le32(&cd[p + 20]),
                                    le32(&cd[p + 24]), le32(&cd[p + 42])});
            p += 46 + nlen + xlen + clen;
        }
        return !entries.empty();
    }

    const Entry* find(const std::string& name) const
    {
        for (auto& e : entries)
            if (e.name == name) return &e;
        for (auto& e : entries)
            if (!strcasecmp(e.name.c_str(), name.c_str())) return &e;
        return nullptr;
    }

    // 解压一个文件到 PSRAM（调用方 free），失败返回 nullptr
    char* extract(const Entry& e, uint32_t& len)
    {
        len = 0;
        if (e.usize > MAX_ENTRY || (e.method != 0 && e.method != 8)) return nullptr;
        uint8_t lh[30];
        if (!readAt(e.lofs, lh, 30) || le32(lh) != 0x04034b50) return nullptr;
        uint32_t data = e.lofs + 30 + le16(lh + 26) + le16(lh + 28);
        char* out = (char*)heap_caps_malloc(e.usize + 1, MALLOC_CAP_SPIRAM);
        if (!out) return nullptr;
        bool ok = false;
        if (e.method == 0) {
            ok = e.csize == e.usize && readAt(data, (uint8_t*)out, e.usize);
        } else {
            uint8_t* in = (uint8_t*)heap_caps_malloc(e.csize + 1, MALLOC_CAP_SPIRAM);
            auto* d = (tinfl_decompressor*)malloc(sizeof(tinfl_decompressor));
            if (in && d && readAt(data, in, e.csize)) {
                tinfl_init(d);
                size_t in_sz = e.csize, out_sz = e.usize;
                tinfl_status st = tinfl_decompress(d, in, &in_sz, (mz_uint8*)out, (mz_uint8*)out, &out_sz,
                                                   TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
                ok = st == TINFL_STATUS_DONE && out_sz == e.usize;
            }
            free(d);
            free(in);
        }
        if (!ok) {
            free(out);
            return nullptr;
        }
        out[e.usize] = 0;
        len = e.usize;
        return out;
    }

    char* extract(const std::string& name, uint32_t& len)
    {
        const Entry* e = find(name);
        return e ? extract(*e, len) : nullptr;
    }

    // ----- 目录 -----

    void parseNcx(const char* b, const char* e, const std::string& dir)
    {
        Xml x(b, e);
        Tok t;
        bool cap = false;
        Line label;
        std::string last;
        while (x.next(t)) {
            if (t.kind == Tok::Text) {
                if (cap) label.putText(t.b, t.e);
            } else if (nameIs(t, "text")) {
                if (t.kind == Tok::Open) { cap = true; label.clear(); }
                else if (t.kind == Tok::Close && cap) { cap = false; last = label.s; }
            } else if (nameIs(t, "content") && t.kind != Tok::Close) {
                std::string src, frag;
                if (attr(t, "src", src) && !last.empty()) {
                    std::string path = resolve(dir, src, &frag);
                    toc.push_back(TocItem{path, frag, last});
                }
            }
        }
    }

    void parseNav(const char* b, const char* e, const std::string& dir, bool any_nav)
    {
        Xml x(b, e);
        Tok t;
        int in_nav = 0;  // 在目录 nav 里的嵌套层数
        bool cap = false;
        Line label;
        std::string href;
        while (x.next(t)) {
            if (t.kind == Tok::Text) {
                if (cap) label.putText(t.b, t.e);
                continue;
            }
            if (nameIs(t, "nav")) {
                if (t.kind == Tok::Open) {
                    std::string type;
                    if (in_nav) in_nav++;
                    else if (any_nav || ((attr(t, "epub:type", type) || attr(t, "type", type)) && type.find("toc") != std::string::npos)) in_nav = 1;
                } else if (t.kind == Tok::Close && in_nav) {
                    if (--in_nav == 0) return;
                }
            } else if (in_nav && nameIs(t, "a")) {
                if (t.kind == Tok::Open && attr(t, "href", href)) { cap = true; label.clear(); }
                else if (t.kind == Tok::Close && cap) {
                    cap = false;
                    std::string frag;
                    if (!label.s.empty()) toc.push_back(TocItem{resolve(dir, href, &frag), frag, label.s});
                }
            }
        }
    }

    // ----- 正文 -----

    // 目录标题先挂起（pend）：正文紧跟着的标题或短段落就是它本身时，合成一个（取写得全的那个），不重复显示
    void convertXhtml(const char* b, const char* e, const std::string& path)
    {
        std::vector<std::string> starts;  // 指向这个文件开头的目录项
        std::vector<TocItem*> frags;      // 指向文件里某个锚点的目录项
        for (auto& t : toc) {
            if (t.path != path || t.used) continue;
            if (t.frag.empty()) {
                t.used = true;
                if (starts.size() < 3) starts.push_back(t.title);
            } else {
                frags.push_back(&t);
            }
        }
        std::string pend, shown;  // shown = 刚写出的标题，后面跟着它的一截（副标题）就丢掉
        bool file_heading = false, text_seen = false;
        auto emit = [&](const std::string& h) {
            out.heading(h);
            file_heading = true;
            shown = h;
        };
        auto flushPend = [&]() {
            if (!pend.empty()) emit(pend);
            pend.clear();
        };
        // 结束一段：先看它是不是标题本身
        auto endPara = [&]() {
            std::string& s = out.cur.s;
            if (s.empty()) return;
            if (!pend.empty() && (partOfTitle(pend, s) || extendsTitle(pend, s))) {
                std::string h = s.size() > pend.size() ? s : pend;
                out.cur.clear();  // 先清掉：heading() 会把当前段落先写出去
                pend.clear();
                emit(h);
                return;
            }
            flushPend();
            if (!shown.empty() && partOfTitle(shown, s)) {
                out.cur.clear();
                return;
            }
            shown.clear();
            out.para();
            text_seen = true;
        };
        for (auto& st : starts) {
            flushPend();
            pend = st;
        }
        Xml x(b, e);
        Tok t;
        int skip = 0, cap = 0;
        uint32_t toks = 0;
        Line head;
        while (x.next(t)) {
            if (++toks % 4096 == 0) vTaskDelay(1);
            if (t.kind == Tok::Text) {
                if (skip) continue;
                if (cap) head.putText(t.b, t.e);
                else out.cur.putText(t.b, t.e);
                continue;
            }
            if (anyName(t, SKIP_TAGS)) {
                if (t.kind == Tok::Open) skip++;
                else if (t.kind == Tok::Close && skip) skip--;
                continue;
            }
            if (skip) continue;
            if (t.kind != Tok::Close && !frags.empty()) {  // 目录指向的锚点：章节从这里开始
                std::string id;
                if (attr(t, "id", id)) {
                    for (auto* f : frags) {
                        if (!f->used && f->frag == id) {
                            f->used = true;
                            endPara();
                            flushPend();
                            pend = f->title;
                        }
                    }
                }
            }
            int hl = headingLevel(t);
            if (hl) {
                if (t.kind == Tok::Open) {
                    endPara();
                    cap = hl;
                    head.clear();
                } else if (t.kind == Tok::Close && cap) {
                    cap = 0;
                    const std::string& h = head.s;
                    if (h.empty()) continue;
                    if (!pend.empty() && (partOfTitle(pend, h) || extendsTitle(pend, h))) {
                        emit(h.size() > pend.size() ? h : pend);
                        pend.clear();
                    } else if (!shown.empty() && partOfTitle(shown, h)) {
                        // 标题的后半截，前面已经写了
                    } else if (hl <= 2 && pend.empty() && (toc.empty() || (!file_heading && !text_seen))) {
                        emit(h);  // 没有目录时 h1/h2 都当章节；有目录时只认文件开头的
                    } else {
                        flushPend();  // 其余小标题当普通一段
                        shown.clear();
                        out.cur = head;
                        out.para();
                        text_seen = true;
                    }
                }
                continue;
            }
            if (anyName(t, BLOCK_TAGS)) {
                if (cap) head.put(' ');
                else endPara();
            }
        }
        endPara();
        flushPend();
    }
};

bool loadMeta(const char* path, uint32_t size, uint32_t mtime, Meta& out)
{
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    bool ok = fread(&out, sizeof(out), 1, f) == 1 && out.magic == META_MAGIC && out.ver == CONV_VER && out.size == size &&
              out.mtime == mtime;
    fclose(f);
    if (ok) {
        out.title[sizeof(out.title) - 1] = 0;
        out.author[sizeof(out.author) - 1] = 0;
    }
    return ok;
}

bool Converter::begin(const char* epub_path, const char* txt_path)
{
    abort();
    _err[0] = 0;
    _meta = Meta{};
    auto fail = [&](const char* why) {
        snprintf(_err, sizeof(_err), "%s", why);
        ESP_LOGW(TAG, "%s：%s", epub_path, why);
        abort();
        return false;
    };
    struct stat st;
    if (stat(epub_path, &st) != 0) return fail("打不开这本书");
    _p = new Impl();
    _p->bounce = (uint8_t*)sdBuf(BOUNCE);
    _p->fd = ::open(epub_path, O_RDONLY);
    if (_p->fd < 0 || !_p->bounce) return fail("打不开这本书");
    _p->zsize = st.st_size;
    _meta.magic = META_MAGIC;
    _meta.ver = CONV_VER;
    _meta.size = st.st_size;
    _meta.mtime = st.st_mtime;
    if (!_p->readCentral()) return fail("不是有效的 EPUB（压缩包坏了）");

    // DRM：encryption.xml 里加密了正文就读不了（只加密字体的不影响）
    uint32_t len;
    if (char* enc = _p->extract(std::string("META-INF/encryption.xml"), len)) {
        bool drm = strstr(enc, ".xhtml") || strstr(enc, ".html") || strstr(enc, ".htm");
        free(enc);
        if (drm) return fail("这本 EPUB 有 DRM 加密，读不了");
    }

    // container.xml → OPF 路径
    std::string opf_path;
    if (char* c = _p->extract(std::string("META-INF/container.xml"), len)) {
        Xml x(c, c + len);
        Tok t;
        while (x.next(t))
            if (nameIs(t, "rootfile") && t.kind != Tok::Close && attr(t, "full-path", opf_path)) break;
        free(c);
    }
    if (opf_path.empty()) return fail("不是有效的 EPUB（找不到 OPF）");
    opf_path = resolve("", opf_path);
    char* opf = _p->extract(opf_path, len);
    if (!opf) return fail("不是有效的 EPUB（OPF 读不出来）");

    // OPF：书名、作者、清单、阅读顺序
    struct Item {
        std::string id, href, type, props;
    };
    std::vector<Item> items;
    std::vector<std::string> order;
    std::string toc_id;
    {
        Xml x(opf, opf + len);
        Tok t;
        int cap = 0;  // 1 书名，2 作者
        Line val;
        while (x.next(t)) {
            if (t.kind == Tok::Text) {
                if (cap) val.putText(t.b, t.e);
                continue;
            }
            bool is_title = nameIs(t, "title"), is_creator = nameIs(t, "creator");
            if ((is_title && !_meta.title[0]) || (is_creator && !_meta.author[0])) {
                if (t.kind == Tok::Open) { cap = is_title ? 1 : 2; val.clear(); }
                else if (t.kind == Tok::Close && cap) {
                    char* dst = cap == 1 ? _meta.title : _meta.author;
                    size_t cap_sz = cap == 1 ? sizeof(_meta.title) : sizeof(_meta.author);
                    size_t n = 0;  // 整字截断
                    while (n < val.s.size()) {
                        uint8_t c = val.s[n];
                        size_t l = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
                        if (n + l >= cap_sz) break;
                        n += l;
                    }
                    memcpy(dst, val.s.data(), n);
                    dst[n] = 0;
                    cap = 0;
                }
            } else if (nameIs(t, "item") && t.kind != Tok::Close) {
                Item it;
                attr(t, "id", it.id);
                attr(t, "href", it.href);
                attr(t, "media-type", it.type);
                attr(t, "properties", it.props);
                items.push_back(it);
            } else if (nameIs(t, "itemref") && t.kind != Tok::Close) {
                std::string idref, linear;
                if (attr(t, "idref", idref) && !(attr(t, "linear", linear) && linear == "no")) order.push_back(idref);
            } else if (nameIs(t, "spine") && t.kind == Tok::Open) {
                attr(t, "toc", toc_id);
            }
        }
    }
    free(opf);
    std::string opf_dir = dirOf(opf_path);
    for (auto& id : order)
        for (auto& it : items)
            if (it.id == id) {
                _p->spine.push_back(resolve(opf_dir, it.href));
                const Entry* en = _p->find(_p->spine.back());
                _p->spine_sz.push_back(en ? en->csize : 0);
                _p->total_sz += _p->spine_sz.back();
            }
    if (_p->spine.empty()) return fail("这本 EPUB 没有正文目录（spine）");

    // 目录：优先 NCX，没有再用 EPUB3 的 nav
    const Item* ncx = nullptr;
    const Item* nav = nullptr;
    for (auto& it : items) {
        if ((!toc_id.empty() && it.id == toc_id) || it.type == "application/x-dtbncx+xml") ncx = &it;
        if (it.props.find("nav") != std::string::npos) nav = &it;
    }
    if (ncx) {
        std::string p = resolve(opf_dir, ncx->href);
        if (char* c = _p->extract(p, len)) {
            _p->parseNcx(c, c + len, dirOf(p));
            free(c);
        }
    }
    if (_p->toc.empty() && nav) {
        std::string p = resolve(opf_dir, nav->href);
        if (char* c = _p->extract(p, len)) {
            _p->parseNav(c, c + len, dirOf(p), false);
            if (_p->toc.empty()) _p->parseNav(c, c + len, dirOf(p), true);
            free(c);
        }
    }
    ESP_LOGI(TAG, "《%s》%s：%u 个文件，阅读顺序 %u 个，目录 %u 条", _meta.title, _meta.author, (unsigned)_p->entries.size(),
             (unsigned)_p->spine.size(), (unsigned)_p->toc.size());
    if (!_p->out.open(txt_path)) return fail("SD 卡写不进去");
    return true;
}

int Converter::step()
{
    if (!_p) return -1;
    if (_p->next < _p->spine.size()) {
        _p->done_sz += _p->spine_sz[_p->next];
        const std::string& path = _p->spine[_p->next++];
        uint32_t len;
        if (char* c = _p->extract(path, len)) {
            const char* b = c;
            if (len >= 3 && !memcmp(b, "\xEF\xBB\xBF", 3)) b += 3;
            _p->convertXhtml(b, c + len, path);
            free(c);
        } else {
            ESP_LOGW(TAG, "跳过读不出的文件 %s", path.c_str());
        }
    }
    return (int)(_p->spine.size() - _p->next);
}

bool Converter::finish(const char* meta_path)
{
    if (!_p) return false;
    _p->out.close();
    size_t text = _p->out.text_bytes;
    delete _p;
    _p = nullptr;
    if (text == 0) {
        snprintf(_err, sizeof(_err), "这本 EPUB 没有文字（可能是漫画或扫描版）");
        return false;
    }
    FILE* f = fopen(meta_path, "wb");
    if (!f) {
        snprintf(_err, sizeof(_err), "SD 卡写不进去");
        return false;
    }
    fwrite(&_meta, sizeof(_meta), 1, f);
    fclose(f);
    return true;
}

void Converter::abort()
{
    if (!_p) return;
    _p->out.close();
    delete _p;
    _p = nullptr;
}

int Converter::percent() const
{
    if (!_p || !_p->total_sz) return 0;
    return (int)((uint64_t)_p->done_sz * 100 / _p->total_sz);
}

}  // namespace epub
