// 提醒事项：从 Mac 小服务同步 Mac「提醒事项」里 7 天内到期的（含逾期），点一下打勾，写回 Mac。
// 没有到期日的提醒不显示（太多，放不下）。结果存一份到 SD 卡，开机没联网也能先看上次的。
// 版式按 HTML 原型 sim/papers3.html 的提醒页。
#include <M5Unified.hpp>
#include <cJSON.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <vector>

#include "app.h"
#include "hal.h"
#include "net.h"
#include "synced.h"
#include "ui.h"

namespace {

using synced::dayStart;

struct Item {
    char id[64];
    char t[100];
    char due[16];  // 旧版小服务给的现成标签
    bool done;
    bool has_ts, tm;
    time_t ts;
};

struct {
    std::vector<Item> items;
    time_t synced = 0;
    bool loaded = false, tried_disk = false, fallback = false;
    int err = 0;
    char bridge_err[24] = "";
    int version = 0;
} D;

net::Req s_req;
const char* const CACHE_DIR = "/sdcard/.papers3";
const char* const CACHE = "/sdcard/.papers3/remind.json";
constexpr int SYNC_DAYS = 7;

bool parse(const char* json, bool from_disk)
{
    cJSON* j = cJSON_Parse(json);
    if (!j) return false;
    const cJSON* e = cJSON_GetObjectItem(j, "error");
    const cJSON* arr = cJSON_GetObjectItem(j, "items");
    if (cJSON_IsString(e) || !cJSON_IsArray(arr)) {
        strlcpy(D.bridge_err, cJSON_IsString(e) ? e->valuestring : "", sizeof(D.bridge_err));
        cJSON_Delete(j);
        return false;
    }
    std::vector<Item> v;
    const cJSON* it;
    cJSON_ArrayForEach(it, arr)
    {
        Item x = {};
        const cJSON* f;
        if (cJSON_IsString(f = cJSON_GetObjectItem(it, "id"))) strlcpy(x.id, f->valuestring, sizeof(x.id));
        if (cJSON_IsString(f = cJSON_GetObjectItem(it, "t"))) strlcpy(x.t, f->valuestring, sizeof(x.t));
        if (cJSON_IsString(f = cJSON_GetObjectItem(it, "due"))) strlcpy(x.due, f->valuestring, sizeof(x.due));
        x.done = cJSON_IsTrue(cJSON_GetObjectItem(it, "done"));
        if (cJSON_IsNumber(f = cJSON_GetObjectItem(it, "ts"))) {
            x.has_ts = true;
            x.ts = (time_t)f->valuedouble;
        }
        x.tm = cJSON_IsTrue(cJSON_GetObjectItem(it, "tm"));
        synced::cleanTitle(x.t);
        v.push_back(x);
    }
    // 没完成的在前（按到期顺序），今天完成的放最后
    std::stable_sort(v.begin(), v.end(), [](const Item& a, const Item& b) { return !a.done && b.done; });
    D.items.swap(v);
    D.synced = time(nullptr);
    D.loaded = true;
    D.bridge_err[0] = 0;
    (void)from_disk;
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
    FILE* f = fopen(CACHE, "r");
    if (!f) return;
    std::string s;
    char buf[1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0 && s.size() < 64 * 1024) s.append(buf, n);
    fclose(f);
    struct stat st;
    if (parse(s.c_str(), true) && stat(CACHE, &st) == 0) D.synced = st.st_mtime;
}

// 分组：0 已逾期 1 今天 2 明天 3 之后 4 今天完成
int group(const Item& x, time_t t0)
{
    if (x.done) return 4;
    if (!x.has_ts) return x.due[0] && strchr(x.due, '.') ? 0 : 1;  // 旧版小服务：「12.03」= 逾期
    if (x.ts < t0) return 0;
    if (x.ts < t0 + 86400) return 1;
    if (x.ts < t0 + 2 * 86400) return 2;
    return 3;
}

const char* const GROUP_NAME[] = {"已逾期", "今天", "明天", "之后几天", "今天完成"};

void dueLabel(const Item& x, time_t t0, char* out, int len)
{
    if (x.done) {
        snprintf(out, len, "已完成");
        return;
    }
    if (!x.has_ts) {
        snprintf(out, len, "%s", x.due);
        return;
    }
    tm a;
    localtime_r(&x.ts, &a);
    char hm[8] = "";
    if (x.tm) snprintf(hm, sizeof(hm), " %02d:%02d", a.tm_hour, a.tm_min);
    int g = group(x, t0);
    if (g == 0) {
        int days = (int)((t0 - dayStart(x.ts)) / 86400);
        snprintf(out, len, days <= 1 ? "已逾期 1 天" : "已逾期 %d 天", days);
    } else if (g == 1) {
        snprintf(out, len, "今天%s", hm);
    } else if (g == 2) {
        snprintf(out, len, "明天%s", hm);
    } else {
        snprintf(out, len, "周%s%s", synced::WEEK[a.tm_wday], hm);
    }
}

// 列表排版：分组标题 + 条目，按高度分页
struct Row {
    int kind;  // 0 分组标题，1 条目，2 「还有 N 项」
    int idx;   // 条目下标 / 分组号 / 隐藏数
    int y, h;
};
constexpr int LIST_Y = 190, LIST_BOTTOM = 880, ROW_H = 80, HEAD_H = 44;
constexpr int DONE_SHOW = 3;  // 今天完成的只列前几项

// 打勾回写：一次一条，后面的排队
struct Pending {
    char id[64];
    bool done;
};

class Remind : public App {
public:
    const char* name() const override { return "提醒事项"; }

    void onEnter() override
    {
        loadDisk();
        _page = 0;
        _partials = 0;
        _toast[0] = 0;
        _seen = D.version;
        if (net::configured() && (!D.loaded || time(nullptr) - D.synced > 30)) remindSync();
        paginate();
        render(true);
    }

    void onSwipe(int dir) override
    {
        int p = _page - dir;
        if (p < 0 || p >= _pages) return hal::beep(600, 40);
        hal::click();
        _page = p;
        _toast[0] = 0;
        render(false);
    }

    void onTouch(int x, int y) override
    {
        if (_btn_wifi >= 0 && ui::hit(x, y, 32, _btn_wifi, synced::BTN_W, synced::BTN_H)) {
            hal::click();
            appOpen(wifiApp());
            return;
        }
        if (ui::hit(x, y, 300, 0, 240, 86)) {  // 右上角状态：点一下立刻同步
            if (net::configured() && !s_req.busy()) {
                hal::click();
                remindSync();
                render(false);
            }
            return;
        }
        for (auto& r : _rows) {
            if (r.kind != 1 || !ui::hit(x, y, 0, r.y, ui::W, r.h)) continue;
            toggle(r);
            return;
        }
    }

    void onLoop() override
    {
        net::keepAlive();
        remindPoll();
        if (D.version != _seen) {  // 同步回来了：按新数据重排
            _seen = D.version;
            paginate();
            if (_page >= _pages) _page = std::max(0, _pages - 1);
            render(false);
        }
        pumpPost();
    }

private:
    std::vector<Row> _rows;  // 当前页
    std::vector<std::vector<Row>> _all_pages;
    int _page = 0, _pages = 1, _partials = 0, _seen = 0, _btn_wifi = -1;
    char _toast[48] = "";
    net::Req _post;
    Pending _pend[8];
    int _pend_n = 0;
    char _post_id[64] = "";
    bool _post_done = false;

    void paginate()
    {
        _all_pages.clear();
        std::vector<Row> page;
        time_t t0 = dayStart(time(nullptr));
        int y = LIST_Y, last_group = -1, done_shown = 0, done_total = 0;
        for (auto& x : D.items)
            if (x.done) done_total++;
        auto push = [&](Row r) {
            if (y + r.h > LIST_BOTTOM && !page.empty()) {
                _all_pages.push_back(page);
                page.clear();
                y = LIST_Y;
            }
            r.y = y;
            y += r.h;
            page.push_back(r);
        };
        for (int i = 0; i < (int)D.items.size(); i++) {
            const Item& x = D.items[i];
            int g = group(x, t0);
            if (g == 4 && done_shown >= DONE_SHOW) continue;
            if (g != last_group) {
                // 分组标题不要落在页底：放不下标题 + 一行就换页
                if (y + HEAD_H + ROW_H > LIST_BOTTOM && !page.empty()) {
                    _all_pages.push_back(page);
                    page.clear();
                    y = LIST_Y;
                }
                push({0, g, 0, HEAD_H});
                last_group = g;
            }
            push({1, i, 0, ROW_H});
            if (g == 4) done_shown++;
        }
        if (done_total > DONE_SHOW) push({2, done_total - DONE_SHOW, 0, HEAD_H});
        if (!page.empty() || _all_pages.empty()) _all_pages.push_back(page);
        _pages = _all_pages.size();
    }

    int openCount(bool today_only) const
    {
        time_t t0 = dayStart(time(nullptr));
        int n = 0;
        for (auto& x : D.items)
            if (!x.done && (!today_only || group(x, t0) <= 1)) n++;
        return n;
    }

    void render(bool full)
    {
        if (full || ++_partials >= 6) {
            _partials = 0;
            ui::pageBegin();
        } else {
            ui::partBegin(epd_mode_t::epd_text);
            ui::d().fillScreen(ui::WHITE);
        }
        draw();
        if (_partials == 0) ui::pageEnd();
        else ui::partEnd();
    }

    void draw()
    {
        _btn_wifi = -1;
        ui::backButton();
        char buf[64];
        const char* st = synced::status(s_req.busy(), D.err, D.synced, buf, sizeof(buf));
        ui::text(st, ui::W - 32, 44, ui::Size::S16, D.err ? ui::BLACK : ui::gray(7), ui::WHITE, top_right);
        ui::text("提醒事项", 32, 106, ui::Size::S48, ui::BLACK);
        if (D.loaded) {
            snprintf(buf, sizeof(buf), "%d 项待办", openCount(false));
            ui::text(buf, ui::W - 32, 122, ui::Size::S24, ui::DARK, ui::WHITE, top_right);
        }

        _rows.clear();
        if (!D.loaded) {
            if (D.err) _btn_wifi = synced::drawProblem(32, 230, ui::W - 64, D.err, D.bridge_err, "提醒事项");
            else if (!net::configured())
                _btn_wifi = synced::drawProblem(32, 230, ui::W - 64, net::E_NO_CONFIG, "", "提醒事项");
            else {
                ui::text("正在从 Mac 同步…", 32, 230, ui::Size::S32, ui::DARK);
                ui::text("第一次可能要十几秒", 32, 286, ui::Size::S24, ui::MID);
            }
            return;
        }

        if (D.items.empty()) {
            ui::text("7 天内没有要做的", ui::W / 2, 460, ui::Size::S32, ui::MID, ui::WHITE, middle_center);
        } else {
            _rows = _all_pages[std::min(_page, _pages - 1)];
            time_t t0 = dayStart(time(nullptr));
            for (auto& r : _rows) drawRow(r, t0);
        }

        drawFooter();
    }

    // 底部：回写失败 / 同步失败 / 页码 / 提示
    void drawFooter()
    {
        char buf[96];
        if (_toast[0]) {
            snprintf(buf, sizeof(buf), "%s", _toast);
        } else if (D.err && D.loaded) {
            char title[64], hint[160];
            synced::problem(D.err, D.bridge_err, "提醒事项", title, sizeof(title), hint, sizeof(hint));
            snprintf(buf, sizeof(buf), "%s（显示的是上次的）", title);
        } else if (!D.loaded) {
            return;
        } else if (_pages > 1) {
            snprintf(buf, sizeof(buf), "%d / %d · 左右划翻页 · 点一下打勾", _page + 1, _pages);
        } else {
            snprintf(buf, sizeof(buf), "点一下打勾，会写回 Mac 的提醒事项");
        }
        ui::text(buf, ui::W / 2, 918, ui::Size::S16, _toast[0] ? ui::BLACK : ui::gray(7), ui::WHITE, middle_center);
    }

    void drawRow(const Row& r, time_t t0)
    {
        if (r.kind == 0) {
            ui::text(GROUP_NAME[r.idx], 32, r.y + HEAD_H - 10, ui::Size::S16, r.idx == 0 ? ui::BLACK : ui::gray(7),
                     ui::WHITE, bottom_left);
            return;
        }
        if (r.kind == 2) {
            char buf[48];
            snprintf(buf, sizeof(buf), "今天还完成了 %d 项", r.idx);
            ui::text(buf, 96, r.y + HEAD_H / 2, ui::Size::S16, ui::gray(8), ui::WHITE, middle_left);
            return;
        }
        const Item& x = D.items[r.idx];
        int cy = r.y + ROW_H / 2;
        if (x.done) {
            ui::d().fillCircle(56, cy, 18, ui::BLACK);
            ui::d().drawWideLine(47, cy + 1, 54, cy + 8, 3, ui::WHITE);
            ui::d().drawWideLine(54, cy + 8, 66, cy - 6, 3, ui::WHITE);
        } else {
            for (int k = 0; k < 3; k++) ui::d().drawCircle(56, cy, 18 - k, ui::BLACK);
        }
        char t[100];
        ui::fit(x.t, ui::Size::S24, ui::W - 32 - 96, t, sizeof(t));
        uint32_t fg = x.done ? ui::gray(8) : ui::BLACK;
        ui::text(t, 96, r.y + 14, ui::Size::S24, fg);
        if (x.done) ui::d().fillRect(96, r.y + 26, ui::textWidth(t, ui::Size::S24), 2, ui::gray(8));
        char due[32];
        dueLabel(x, t0, due, sizeof(due));
        bool over = !x.done && group(x, t0) == 0;
        ui::text(due, 96, r.y + 46, ui::Size::S16, over ? ui::BLACK : ui::gray(7));
        if (r.y + ROW_H < LIST_BOTTOM) ui::d().drawFastHLine(96, r.y + ROW_H - 1, ui::W - 128, ui::gray(14));
    }

    // 只重画一行（局刷，不闪）
    void redrawRow(const Row& r)
    {
        ui::partBegin(epd_mode_t::epd_text);
        ui::d().fillRect(0, r.y, ui::W, r.h, ui::WHITE);
        drawRow(r, dayStart(time(nullptr)));
        ui::d().fillRect(0, 900, ui::W, 40, ui::WHITE);
        drawFooter();
        ui::partEnd();
    }

    void toggle(const Row& r)
    {
        Item& x = D.items[r.idx];
        if (!x.id[0]) return;
        if (_pend_n >= (int)(sizeof(_pend) / sizeof(_pend[0]))) return hal::beep(600, 40);
        hal::click();
        x.done = !x.done;
        _toast[0] = 0;
        strlcpy(_pend[_pend_n].id, x.id, sizeof(_pend[0].id));
        _pend[_pend_n].done = x.done;
        _pend_n++;
        redrawRow(r);
    }

    void pumpPost()
    {
        if (_post.state == 2) {  // 回写结果
            _post.state = 0;
            bool ok = _post.status == 200 && _post.resp.find("\"ok\":true") != std::string::npos;
            if (!ok) {
                for (int i = 0; i < (int)D.items.size(); i++) {
                    if (strcmp(D.items[i].id, _post_id)) continue;
                    D.items[i].done = !_post_done;  // 退回原样
                    snprintf(_toast, sizeof(_toast), "没同步上，已恢复");
                    for (auto& r : _rows)
                        if (r.kind == 1 && r.idx == i) redrawRow(r);
                }
            }
        }
        if (_post.busy() || _pend_n == 0) return;
        Pending p = _pend[0];
        memmove(_pend, _pend + 1, sizeof(Pending) * (_pend_n - 1));
        _pend_n--;
        strlcpy(_post_id, p.id, sizeof(_post_id));
        _post_done = p.done;
        char body[128];
        snprintf(body, sizeof(body), "{\"id\":\"%s\",\"done\":%s}", p.id, p.done ? "true" : "false");
        _post.path = "/v1/remind/done";
        _post.body = body;
        net::submit(&_post);
    }
};

Remind s_remind;

}  // namespace

App* remindApp() { return &s_remind; }

void remindSync()
{
    if (s_req.busy() || !net::configured()) return;
    char p[48];
    snprintf(p, sizeof(p), "/v1/remind?days=%d", SYNC_DAYS);
    s_req.path = p;
    s_req.body.clear();
    D.fallback = false;
    net::submit(&s_req);
}

void remindPoll()
{
    if (s_req.state != 2) return;
    s_req.state = 0;
    int st = s_req.status;
    if (st == 200) {
        if (parse(s_req.resp.c_str(), false)) {
            D.err = 0;
            saveDisk(s_req.resp);
        } else {
            D.err = D.bridge_err[0] ? 1 : 2;
        }
    } else if ((st == 404 || st == 400) && !D.fallback) {  // 旧版小服务不认参数：退回只要今天
        D.fallback = true;
        s_req.path = "/v1/remind";
        net::submit(&s_req);
        return;
    } else {
        D.err = st;
    }
    std::string().swap(s_req.resp);
    D.version++;
}

int remindVersion() { return D.version; }

const char* remindGlance()
{
    loadDisk();
    static char buf[32];
    if (!D.loaded) return net::configured() ? nullptr : "先设 Wi-Fi";
    time_t t0 = dayStart(time(nullptr));
    int n = 0;
    for (auto& x : D.items)
        if (!x.done && group(x, t0) <= 1) n++;
    if (!n) return "今天没待办";
    snprintf(buf, sizeof(buf), "%d 项待办", n);
    return buf;
}
