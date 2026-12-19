// 微信读书伴侣：本周阅读时长（按天的小柱子）、在读的书和进度、每天一条划线（思源宋体排）。
// 数据来自 Mac 小服务 /v1/weread（小服务用微信读书官方 Agent Skill 网关，API Key 只在 Mac 上）。
// 结果存一份到 SD 卡，开机没联网也能先看上次的。版式按 HTML 原型 sim/papers3.html 的微信读书页。
#include "weread.h"

#include <M5Unified.hpp>
#include <cJSON.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include "app.h"
#include "bookfont.h"
#include "hal.h"
#include "net.h"
#include "synced.h"
#include "ui.h"

namespace weread {
namespace {

using synced::dayStart;

constexpr int READING_MAX = 3;

struct Book {
    char title[96], author[64];
    int progress, sec;
};

struct Data {
    int total, days[7], read_days;  // 秒；days 是周一到周日
    Book reading[READING_MAX];
    int nreading;
    bool has_hl;
    char hl_text[640], hl_book[96], hl_chapter[96];
    time_t hl_ts;
};

struct {
    Data d;
    time_t synced = 0;
    bool loaded = false, tried_disk = false;
    int err = 0;
    char bridge_err[24] = "";
    int version = 0;
} D;

net::Req s_req;
int s_seen = 0, s_btn_wifi = -1;
const char* const CACHE_DIR = "/sdcard/.papers3";
const char* const CACHE = "/sdcard/.papers3/weread.json";
constexpr int REFRESH_S = 10 * 60;  // 切到这一页时，数据比这旧就重新同步

const char* WHAT = "微信读书";

void str(const cJSON* o, const char* k, char* out, int len)
{
    const cJSON* f = cJSON_GetObjectItem(o, k);
    strlcpy(out, cJSON_IsString(f) ? f->valuestring : "", len);
}

int num(const cJSON* o, const char* k)
{
    const cJSON* f = cJSON_GetObjectItem(o, k);
    return cJSON_IsNumber(f) ? (int)f->valuedouble : 0;
}

bool parse(const char* json, time_t received)
{
    cJSON* j = cJSON_Parse(json);
    if (!j) return false;
    const cJSON* e = cJSON_GetObjectItem(j, "error");
    const cJSON* week = cJSON_GetObjectItem(j, "week");
    if (cJSON_IsString(e) || !cJSON_IsObject(week)) {
        strlcpy(D.bridge_err, cJSON_IsString(e) ? e->valuestring : "", sizeof(D.bridge_err));
        cJSON_Delete(j);
        return false;
    }
    Data d = {};
    d.total = num(week, "total");
    d.read_days = num(week, "read_days");
    const cJSON* days = cJSON_GetObjectItem(week, "days");
    for (int i = 0; i < 7; i++) {
        const cJSON* f = cJSON_GetArrayItem(days, i);
        d.days[i] = cJSON_IsNumber(f) ? (int)f->valuedouble : 0;
    }
    const cJSON* it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItem(j, "reading"))
    {
        if (d.nreading >= READING_MAX) break;
        Book& b = d.reading[d.nreading++];
        str(it, "title", b.title, sizeof(b.title));
        str(it, "author", b.author, sizeof(b.author));
        synced::cleanTitle(b.title);
        synced::cleanTitle(b.author);
        b.progress = std::min(100, std::max(0, num(it, "progress")));
        b.sec = num(it, "sec");
    }
    const cJSON* hl = cJSON_GetObjectItem(j, "hl");
    if (cJSON_IsObject(hl)) {
        d.has_hl = true;
        str(hl, "text", d.hl_text, sizeof(d.hl_text));
        str(hl, "book", d.hl_book, sizeof(d.hl_book));
        str(hl, "chapter", d.hl_chapter, sizeof(d.hl_chapter));
        synced::cleanTitle(d.hl_text);
        synced::cleanTitle(d.hl_book);
        synced::cleanTitle(d.hl_chapter);
        d.hl_ts = (time_t)num(hl, "ts");
        for (char* p = d.hl_text; *p; p++)
            if (*p == '\n' || *p == '\r' || *p == '\t') *p = ' ';
    }
    D.d = d;
    D.synced = received;
    D.loaded = true;
    D.bridge_err[0] = 0;
    cJSON_Delete(j);
    return true;
}

void saveDisk(const std::string& s)
{
    if (!hal::sd().mounted) return;
    mkdir(CACHE_DIR, 0775);
    FILE* f = fopen(CACHE, "w");
    if (!f) return;
    fwrite(s.data(), 1, s.size(), f);
    fclose(f);
}

void loadDisk()
{
    if (D.loaded || D.tried_disk) return;
    D.tried_disk = true;
    if (!hal::sd().mounted) return;
    struct stat st;
    if (stat(CACHE, &st) != 0 || st.st_size > 16 * 1024) return;
    FILE* f = fopen(CACHE, "r");
    if (!f) return;
    std::string s(st.st_size, '\0');
    s.resize(fread(&s[0], 1, s.size(), f));
    fclose(f);
    parse(s.c_str(), st.st_mtime);
}

void sync()
{
    if (s_req.busy() || !net::configured()) return;
    s_req.path = "/v1/weread";
    s_req.body.clear();
    net::submit(&s_req);
}

void poll()
{
    if (s_req.state != 2) return;
    s_req.state = 0;
    int st = s_req.status;
    if (st == 200) {
        if (parse(s_req.resp.c_str(), time(nullptr))) {
            D.err = 0;
            saveDisk(s_req.resp);
        } else {
            D.err = D.bridge_err[0] ? 1 : 2;
        }
    } else {
        D.err = st;
    }
    std::string().swap(s_req.resp);
    D.version++;
}

// 「3 小时 12 分」「45 分钟」
const char* dur(int sec, char* buf, int len)
{
    int m = (sec + 30) / 60;
    if (m < 60) snprintf(buf, len, "%d 分钟", m);
    else if (m % 60 == 0) snprintf(buf, len, "%d 小时", m / 60);
    else snprintf(buf, len, "%d 小时 %d 分", m / 60, m % 60);
    return buf;
}

// ---------- 引文：用阅读器的思源宋体排，逐字折行，标点不放行首 ----------
uint32_t nextCp(const char*& p)
{
    const unsigned char* s = (const unsigned char*)p;
    uint32_t c = s[0];
    int n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 1;
    if (n == 2) c = ((c & 0x1F) << 6) | (s[1] & 0x3F);
    else if (n == 3) c = ((c & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F);
    else if (n == 4) c = ((c & 0x07) << 18) | ((s[1] & 0x3F) << 12) | ((s[2] & 0x3F) << 6) | (s[3] & 0x3F);
    for (int i = 0; i < n && *p; i++) p++;
    return c;
}

bool noLineStart(uint32_t c)
{
    static const uint32_t P[] = {0xFF0C, 0x3002, 0x3001, 0xFF1B, 0xFF1A, 0xFF1F, 0xFF01, 0xFF09, 0x300D,
                                 0x300F, 0x300B, 0x3009, 0x2019, 0x201D, 0x2026, ',', '.', ';', ':', '?', '!', ')'};
    for (uint32_t p : P)
        if (c == p) return true;
    return false;
}

// 在 (x, y) 起排 s，宽 w、行高 lh，最多 max_lines 行（放不下最后加「…」）。返回用了几行
int drawQuote(const char* s, int x, int y, int w, int lh, int max_lines)
{
    const bookfont::Face* f = bookfont::ready() ? bookfont::face(28) : nullptr;
    std::vector<const bookfont::Glyph*> gs;
    for (const char* p = s; f && *p;) {
        const bookfont::Glyph* g = bookfont::find(f, nextCp(p));
        if (!g) f = nullptr;  // 有字库里没有的字：整段退回 efont
        else gs.push_back(g);
    }
    if (!f) {
        char lines[6][96];
        int n = ui::wrap(s, ui::Size::S24, w, lines, std::min(max_lines, 6));
        for (int i = 0; i < n; i++) ui::text(lines[i], x, y + i * lh, ui::Size::S24, ui::BLACK);
        return n;
    }
    // 先断行
    std::vector<std::pair<int, int>> lines;  // [起, 止)
    int start = 0, width = 0;
    for (int i = 0; i < (int)gs.size(); i++) {
        if (i > start && width + gs[i]->adv > w && !noLineStart(gs[i]->cp)) {
            lines.push_back({start, i});
            start = i;
            width = 0;
        }
        width += gs[i]->adv;
    }
    if (start < (int)gs.size()) lines.push_back({start, (int)gs.size()});
    bool cut = (int)lines.size() > max_lines;
    if (cut) lines.resize(max_lines);
    const bookfont::Glyph* ell = bookfont::find(f, 0x2026);
    for (int li = 0; li < (int)lines.size(); li++) {
        int a = lines[li].first, b = lines[li].second;
        bool last_cut = cut && li == (int)lines.size() - 1;
        if (last_cut && ell) {  // 末行留出「…」的位置
            int wsum = 0;
            for (int i = a; i < b; i++) wsum += gs[i]->adv;
            while (b > a && wsum + ell->adv > w) wsum -= gs[--b]->adv;
        }
        int cx = x;
        for (int i = a; i < b; i++) {
            bookfont::draw(f, gs[i], cx, y + li * lh, false);
            cx += gs[i]->adv;
        }
        if (last_cut && ell) bookfont::draw(f, ell, cx, y + li * lh, false);
    }
    return lines.size();
}

// ---------- 版式（标签按钮在 186–242） ----------
constexpr int TOP = 262, WEEK_Y = 286, SUB_Y = 366, READ_Y = 412, HL_Y = 662, FRAME_Y = 690, FRAME_H = 212;
constexpr int BAR_X0 = 322, BAR_STEP = 27, BAR_W = 16, BAR_BOTTOM = 344, BAR_H = 56;

void drawWeek(time_t now)
{
    const Data& d = D.d;
    char buf[64], t[32];
    ui::text("本周阅读", 32, TOP, ui::Size::S16, ui::gray(7));
    ui::text(dur(d.total, t, sizeof(t)), 32, WEEK_Y + 8, ui::Size::S32, ui::BLACK);

    // 周一到周日的小柱子，今天是黑的
    int mx = *std::max_element(d.days, d.days + 7);
    bool this_week = dayStart(D.synced) + (7 - synced::weekdayMon0(D.synced)) * 86400 > now;
    int today = this_week ? synced::weekdayMon0(now) : -1;
    static const char* const WD[7] = {"一", "二", "三", "四", "五", "六", "日"};
    for (int i = 0; i < 7; i++) {
        int x = BAR_X0 + i * BAR_STEP;
        int h = mx ? std::max(d.days[i] ? 4 : 2, d.days[i] * BAR_H / mx) : 2;
        ui::d().fillRoundRect(x, BAR_BOTTOM - h, BAR_W, h, 4, i == today ? ui::BLACK : ui::gray(i > today && today >= 0 ? 13 : 9));
        ui::text(WD[i], x + BAR_W / 2, BAR_BOTTOM + 6, ui::Size::S16, i == today ? ui::BLACK : ui::gray(7), ui::WHITE,
                 top_center);
    }

    int today_sec = today >= 0 ? d.days[today] : 0;
    if (today < 0) snprintf(buf, sizeof(buf), "本周读了 %d 天", d.read_days);
    else if (today_sec < 60) snprintf(buf, sizeof(buf), "今天还没读 · 本周读了 %d 天", d.read_days);
    else snprintf(buf, sizeof(buf), "今天 %s · 本周读了 %d 天", dur(today_sec, t, sizeof(t)), d.read_days);
    ui::text(buf, 32, SUB_Y, ui::Size::S16, ui::gray(6));
}

void drawReading()
{
    const Data& d = D.d;
    char buf[128], t[32];
    ui::d().fillRect(32, READ_Y - 18, ui::W - 64, 2, ui::gray(13));
    ui::text("在读", 32, READ_Y, ui::Size::S16, ui::gray(7));
    if (!d.nreading) {
        ui::text("书架上没有在读的书", 32, READ_Y + 40, ui::Size::S24, ui::MID);
        return;
    }
    for (int i = 0; i < d.nreading; i++) {
        const Book& b = d.reading[i];
        int y = READ_Y + 30 + i * 70;
        char title[200];
        snprintf(title, sizeof(title), "《%s》", b.title);
        ui::fit(title, ui::Size::S24, 290, buf, sizeof(buf));
        ui::text(buf, 22, y, ui::Size::S24, ui::BLACK);
        if (b.sec >= 60) snprintf(title, sizeof(title), "%s · 读了 %s", b.author, dur(b.sec, t, sizeof(t)));
        else snprintf(title, sizeof(title), "%s", b.author);
        ui::fit(title, ui::Size::S16, 270, buf, sizeof(buf));
        ui::text(buf, 34, y + 32, ui::Size::S16, ui::gray(7));
        ui::d().fillRoundRect(336, y + 12, 112, 8, 4, ui::gray(12));
        if (b.progress > 0) ui::d().fillRoundRect(336, y + 12, std::max(8, 112 * b.progress / 100), 8, 4, ui::BLACK);
        snprintf(buf, sizeof(buf), "%d%%", b.progress);
        ui::text(buf, ui::W - 32, y + 4, ui::Size::S24, ui::BLACK, ui::WHITE, top_right);
    }
}

void drawHighlight(time_t now)
{
    const Data& d = D.d;
    ui::d().fillRect(32, HL_Y - 18, ui::W - 64, 2, ui::gray(13));
    ui::text("今日回顾 · 一条划线", 32, HL_Y, ui::Size::S16, ui::gray(7));
    ui::frame(32, FRAME_Y, ui::W - 64, FRAME_H, 18, 2, ui::BLACK);
    if (!d.has_hl) {
        ui::text("还没有划线", ui::W / 2, FRAME_Y + FRAME_H / 2, ui::Size::S24, ui::MID, ui::WHITE, middle_center);
        return;
    }
    drawQuote(d.hl_text, 60, FRAME_Y + 22, ui::W - 64 - 56, 38, 4);
    char src[256], when[40], buf[256];
    int days = d.hl_ts ? (int)((dayStart(now) - dayStart(d.hl_ts)) / 86400) : -1;
    if (days < 0) when[0] = 0;
    else if (days == 0) snprintf(when, sizeof(when), " · 今天划线");
    else if (days == 1) snprintf(when, sizeof(when), " · 昨天划线");
    else if (days <= 60) snprintf(when, sizeof(when), " · %d 天前划线", days);
    else {
        tm t;
        localtime_r(&d.hl_ts, &t);
        snprintf(when, sizeof(when), " · %d年%d月划线", t.tm_year + 1900, t.tm_mon + 1);
    }
    if (d.hl_chapter[0]) snprintf(src, sizeof(src), "《%s》· %s%s", d.hl_book, d.hl_chapter, when);
    else snprintf(src, sizeof(src), "《%s》%s", d.hl_book, when);
    ui::fit(src, ui::Size::S16, ui::W - 64 - 56, buf, sizeof(buf));
    ui::text(buf, 60, FRAME_Y + FRAME_H - 32, ui::Size::S16, ui::gray(6));
}

}  // namespace

void enter()
{
    loadDisk();
    s_seen = D.version;
    if (net::configured() && (!D.loaded || time(nullptr) - D.synced > REFRESH_S)) sync();
}

void draw()
{
    s_btn_wifi = -1;
    char buf[64];
    const char* st = synced::status(s_req.busy(), D.err, D.synced, buf, sizeof(buf));
    ui::text(st, ui::W - 32, TOP, ui::Size::S16, D.err ? ui::BLACK : ui::gray(7), ui::WHITE, top_right);

    if (!D.loaded) {
        if (D.err) s_btn_wifi = synced::drawProblem(32, 320, ui::W - 64, D.err, D.bridge_err, WHAT);
        else if (!net::configured()) s_btn_wifi = synced::drawProblem(32, 320, ui::W - 64, net::E_NO_CONFIG, "", WHAT);
        else {
            ui::text("正在从 Mac 同步…", 32, 320, ui::Size::S32, ui::DARK);
            ui::text("要读书架和划线，可能要十几秒", 32, 376, ui::Size::S24, ui::MID);
        }
        return;
    }

    time_t now = time(nullptr);
    drawWeek(now);
    drawReading();
    drawHighlight(now);

    if (D.err) {  // 有旧数据但这次没同步上
        char title[64], hint[160], line[112];
        synced::problem(D.err, D.bridge_err, WHAT, title, sizeof(title), hint, sizeof(hint));
        snprintf(line, sizeof(line), "%s（显示的是上次的）", title);
        ui::text(line, ui::W / 2, 926, ui::Size::S16, ui::BLACK, ui::WHITE, top_center);
    } else {
        ui::text("数据来自微信读书，只有进度、时长和划线", ui::W / 2, 926, ui::Size::S16, ui::MID, ui::WHITE, top_center);
    }
}

bool touch(int x, int y)
{
    if (s_btn_wifi >= 0 && ui::hit(x, y, 32, s_btn_wifi, synced::BTN_W, synced::BTN_H)) {
        hal::click();
        appOpen(wifiApp());
        return false;
    }
    if (ui::hit(x, y, 300, TOP - 20, 240, 56) && net::configured() && !s_req.busy()) {  // 同步状态：点一下立刻同步
        hal::click();
        sync();
        return true;
    }
    return false;
}

bool loop()
{
    poll();
    if (D.version == s_seen) return false;
    s_seen = D.version;
    return true;
}

}  // namespace weread
