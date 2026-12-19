// Wi-Fi 设置：扫描附近的网络 → 点一个 → 屏幕键盘输密码 → 连上才保存。
// 只存一个网络；日历、提醒等联网页面用到时自动连，没人用 60 秒后自动关（省电）。
#include <M5Unified.hpp>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "app.h"
#include "hal.h"
#include "net.h"
#include "ui.h"

namespace {

constexpr int LIST_Y = 300, ROW_H = 70, MAX_ROWS = 8;
constexpr int KB_TOP = 486, KEY_H = 84, KEY_GAP = 8;
constexpr float UNIT = 52.8f;  // 一行 10 个单位宽，含键间距 5
constexpr int KEY_SPACING = 5, KB_MARGIN = 6;

// 键盘：每行用空格分开；特殊键：SHIFT BS SYM ABC SPACE OK，后面的数字是宽度（单位）
const char* const LETTERS[] = {
    "1 2 3 4 5 6 7 8 9 0",
    "q w e r t y u i o p",
    "a s d f g h j k l",
    "SHIFT:1.5 z x c v b n m BS:1.5",
    "SYM:2.5 SPACE:4.5 OK:3",
};
const char* const SYMBOLS[] = {
    "1 2 3 4 5 6 7 8 9 0",
    "! @ # $ % ^ & * ( )",
    "- _ = + [ ] { } \\ |",
    "ABC:1.5 ~ ` < > ; : ' BS:1.5",
    "\" , . / ? SPACE:2 OK:3",
};

struct Key {
    char tok[8];
    float units;
    int x, y, w, h;
};

class Wifi : public App {
public:
    const char* name() const override { return "Wi-Fi"; }

    void onEnter() override
    {
        _kb = false;
        _connecting = false;
        _partials = 0;
        net::scanStart();
        _scan_retry_at = hal::now() + 2000;
        _last_link = net::link();
        _last_scanning = net::scanning();
        render(true);
    }

    bool onBack() override
    {
        if (!_kb) return false;
        _kb = false;
        _connecting = false;
        render(true);
        return true;
    }

    void onTouch(int x, int y) override
    {
        if (_kb) return touchKeyboard(x, y);
        // 列表页
        if (net::configured() && ui::hit(x, y, 360, 186, 160, 70)) {  // 忘记这个网络
            hal::click();
            net::forget();
            render(false);
            return;
        }
        if (ui::hit(x, y, 160, 870, 220, 70) && !net::scanning()) {  // 重新扫描
            hal::click();
            net::scanStart();
            render(false);
            return;
        }
        for (int i = 0; i < _n; i++) {
            int ry = LIST_Y + i * ROW_H;
            if (!ui::hit(x, y, 0, ry, ui::W, ROW_H)) continue;
            hal::click();
            strlcpy(_ssid, _aps[i].ssid, sizeof(_ssid));
            if (!_aps[i].secure) {  // 开放网络：直接连
                net::tryConnect(_ssid, "");
                _connecting = true;
                render(false);
                return;
            }
            _kb = true;
            _sym = false;
            _caps = false;
            _show = true;
            _pass[0] = 0;
            _msg[0] = 0;
            render(true);
            return;
        }
    }

    void onLoop() override
    {
        net::keepAlive();
        // 扫描失败（比如正在连）就过一会儿再扫
        if (!_kb && !net::scanning() && _n == 0 && hal::now() > _scan_retry_at) {
            _scan_retry_at = hal::now() + 3000;
            net::scanStart();
        }
        bool sc = net::scanning();
        net::Link lk = net::link();
        if (sc != _last_scanning || lk != _last_link) {
            bool just_up = lk == net::Link::Up && _last_link != net::Link::Up;
            bool just_failed = lk == net::Link::Failed && _last_link != net::Link::Failed;
            _last_scanning = sc;
            _last_link = lk;
            if (_kb) {
                if (just_up && _connecting) {
                    hal::chimeDone();
                    snprintf(_msg, sizeof(_msg), "连上了");
                    drawMsg();
                    _back_at = hal::now() + 1200;
                } else if (just_failed && _connecting) {
                    _connecting = false;
                    snprintf(_msg, sizeof(_msg), "连不上：%s", net::failText());
                    hal::beep(500, 120);
                    drawMsg();
                }
            } else {
                if (just_up && _connecting) hal::chimeDone();
                if (just_up || just_failed) _connecting = false;
                render(false);
            }
        }
        if (_back_at && hal::now() > _back_at) {  // 连上后回到列表
            _back_at = 0;
            _kb = false;
            _connecting = false;
            render(true);
        }
    }

private:
    net::Ap _aps[MAX_ROWS];
    int _n = 0, _partials = 0;
    bool _kb = false, _sym = false, _caps = false, _show = true, _connecting = false, _last_scanning = false;
    net::Link _last_link = net::Link::Off;
    char _ssid[33] = "", _pass[65] = "", _msg[64] = "";
    uint32_t _scan_retry_at = 0, _back_at = 0;

    void render(bool full)
    {
        if (full || ++_partials >= 6) {
            _partials = 0;
            ui::pageBegin();
        } else {
            ui::partBegin(epd_mode_t::epd_text);
            ui::d().fillScreen(ui::WHITE);
        }
        if (_kb) drawKeyboardPage();
        else drawList();
        if (_partials == 0) ui::pageEnd();
        else ui::partEnd();
    }

    // ---------- 列表 ----------
    void drawList()
    {
        ui::header("Wi-Fi");
        char buf[96], t[96];
        net::Link lk = net::link();
        const char* saved = net::ssid();
        uint32_t fg = ui::BLACK;
        if (_connecting || lk == net::Link::Connecting) {
            snprintf(buf, sizeof(buf), "正在连「%s」…", _connecting ? _ssid : saved);
        } else if (lk == net::Link::Up) {
            snprintf(buf, sizeof(buf), "已连上「%s」", saved);
        } else if (lk == net::Link::Failed) {
            snprintf(buf, sizeof(buf), "连不上：%s", net::failText());
        } else if (net::configured()) {
            snprintf(buf, sizeof(buf), "已保存「%s」", saved);
            fg = ui::DARK;
        } else {
            snprintf(buf, sizeof(buf), "还没设置，选一个网络");
            fg = ui::DARK;
        }
        ui::text(ui::fit(buf, ui::Size::S24, net::configured() ? 320 : 476, t, sizeof(t)), 32, 200, ui::Size::S24, fg);
        if (net::configured()) {
            ui::text(lk == net::Link::Up ? "日历、提醒会用它同步" : "用到网络时自动连，不用时关掉", 32, 236,
                     ui::Size::S16, ui::gray(7));
            ui::button(380, 194, 128, 52, "忘记", false);
        }

        ui::text("附近的网络", 32, LIST_Y - 30, ui::Size::S16, ui::gray(7));
        ui::d().drawFastHLine(32, LIST_Y - 4, ui::W - 64, ui::gray(12));
        _n = net::scanResults(_aps, MAX_ROWS);
        for (int i = 0; i < _n; i++) drawAp(i);
        if (_n == 0) ui::text(net::scanning() ? "正在扫描…" : "没扫到网络", 32, LIST_Y + 24, ui::Size::S24, ui::MID);

        if (net::scanning() && _n > 0) ui::text("正在扫描…", ui::W / 2, 900, ui::Size::S24, ui::MID, ui::WHITE, middle_center);
        else if (!net::scanning()) ui::button(160, 870, 220, 60, "重新扫描", false);
    }

    void drawAp(int i)
    {
        const net::Ap& a = _aps[i];
        int y = LIST_Y + i * ROW_H;
        bool cur = !strcmp(a.ssid, net::ssid()) && net::link() == net::Link::Up;
        char t[96];
        ui::text(ui::fit(a.ssid, ui::Size::S24, 330, t, sizeof(t)), 32, y + ROW_H / 2, ui::Size::S24, ui::BLACK,
                 ui::WHITE, middle_left);
        if (cur) ui::text("已连接", 400, y + ROW_H / 2, ui::Size::S16, ui::DARK, ui::WHITE, middle_center);
        else if (a.secure) drawLock(422, y + ROW_H / 2);
        // 信号：4 格
        int bars = a.rssi > -55 ? 4 : a.rssi > -65 ? 3 : a.rssi > -75 ? 2 : 1;
        for (int b = 0; b < 4; b++) {
            int bh = 8 + b * 6;
            ui::d().fillRect(462 + b * 12, y + ROW_H / 2 + 13 - bh, 8, bh, b < bars ? ui::BLACK : ui::gray(12));
        }
        ui::d().drawFastHLine(32, y + ROW_H - 1, ui::W - 64, ui::gray(14));
    }

    static void drawLock(int cx, int cy)
    {
        ui::d().fillRoundRect(cx - 9, cy - 2, 18, 14, 3, ui::DARK);  // 锁身
        ui::d().fillArc(cx, cy - 2, 7, 5, 180, 360, ui::DARK);        // 锁梁
    }

    // ---------- 键盘页 ----------
    void drawKeyboardPage()
    {
        ui::backButton();
        ui::text("输入密码", 32, 100, ui::Size::S32, ui::BLACK);
        char t[96], buf[96];
        snprintf(buf, sizeof(buf), "「%s」", _ssid);
        ui::text(ui::fit(buf, ui::Size::S24, 476, t, sizeof(t)), 24, 150, ui::Size::S24, ui::DARK);
        drawField();
        drawMsgBody();
        drawKeys();
    }

    void drawField()
    {
        ui::d().fillRect(32, 200, ui::W - 64, 80, ui::WHITE);
        ui::frame(32, 200, ui::W - 64, 80, 12, 3, ui::BLACK);
        ui::text(_show ? "隐藏" : "显示", ui::W - 52, 240, ui::Size::S16, ui::DARK, ui::WHITE, middle_right);
        char shown[70];
        int n = strlen(_pass);
        if (_show) strlcpy(shown, _pass, sizeof(shown));
        else {
            memset(shown, '*', n);
            shown[n] = 0;
        }
        // 太长时只显示后面一截
        const int max_w = ui::W - 64 - 16 - 80;
        const char* p = shown;
        while (*p && ui::textWidth(p, ui::Size::S32) > max_w) p++;
        ui::text(p, 48, 240, ui::Size::S32, ui::BLACK, ui::WHITE, middle_left);
        int cx = 48 + ui::textWidth(p, ui::Size::S32) + 2;
        ui::d().fillRect(cx, 222, 3, 36, ui::BLACK);  // 光标
    }

    void drawMsgBody()
    {
        ui::d().fillRect(0, 296, ui::W, 60, ui::WHITE);
        const char* m = _msg[0] ? _msg : _connecting ? "正在连接…" : "区分大小写；输完点「连接」";
        ui::text(m, 32, 314, ui::Size::S24, _msg[0] ? ui::BLACK : ui::gray(7));
    }

    void drawMsg()
    {
        ui::partBegin(epd_mode_t::epd_text);
        drawMsgBody();
        ui::partEnd();
    }

    int layoutRow(int r, Key* keys)
    {
        const char* row = (_sym ? SYMBOLS : LETTERS)[r];
        int n = 0;
        float units = 0;
        char buf[64];
        strlcpy(buf, row, sizeof(buf));
        // 拆 token（「\」也是键，所以按空格手动拆）
        char* p = buf;
        while (*p && n < 12) {
            char* e = strchr(p, ' ');
            if (e) *e = 0;
            Key& k = keys[n];
            char* colon = strrchr(p, ':');
            k.units = 1;
            if (colon && colon != p && strlen(p) > 2) {  // 「SHIFT:1.5」；单个「:」是符号键
                *colon = 0;
                k.units = atof(colon + 1);
            }
            strlcpy(k.tok, p, sizeof(k.tok));
            units += k.units;
            n++;
            if (!e) break;
            p = e + 1;
        }
        float x = KB_MARGIN + (10 - units) / 2 * UNIT;
        int y = KB_TOP + r * (KEY_H + KEY_GAP);
        for (int i = 0; i < n; i++) {
            keys[i].x = (int)x;
            keys[i].w = (int)(keys[i].units * UNIT) - KEY_SPACING;
            keys[i].y = y;
            keys[i].h = KEY_H;
            x += keys[i].units * UNIT;
        }
        return n;
    }

    void label(const Key& k, char* out, int len, bool& filled, ui::Size& size)
    {
        filled = false;
        size = ui::Size::S32;
        const char* t = k.tok;
        if (!strcmp(t, "SHIFT")) { snprintf(out, len, "大写"); filled = _caps; size = ui::Size::S24; }
        else if (!strcmp(t, "BS")) { snprintf(out, len, "删除"); size = ui::Size::S24; }
        else if (!strcmp(t, "SYM")) { snprintf(out, len, "符号"); size = ui::Size::S24; }
        else if (!strcmp(t, "ABC")) { snprintf(out, len, "abc"); size = ui::Size::S24; }
        else if (!strcmp(t, "SPACE")) { snprintf(out, len, "空格"); size = ui::Size::S24; }
        else if (!strcmp(t, "OK")) { snprintf(out, len, "连接"); filled = true; size = ui::Size::S24; }
        else if (_caps && t[0] >= 'a' && t[0] <= 'z' && !t[1]) snprintf(out, len, "%c", t[0] - 32);
        else snprintf(out, len, "%s", t);
    }

    void drawKeys()
    {
        ui::d().fillRect(0, KB_TOP - 6, ui::W, ui::H - KB_TOP + 6, ui::WHITE);
        for (int r = 0; r < 5; r++) {
            Key keys[12];
            int n = layoutRow(r, keys);
            for (int i = 0; i < n; i++) {
                char lab[16];
                bool filled;
                ui::Size size;
                label(keys[i], lab, sizeof(lab), filled, size);
                const Key& k = keys[i];
                if (filled) {
                    ui::d().fillRoundRect(k.x, k.y, k.w, k.h, 10, ui::BLACK);
                    ui::text(lab, k.x + k.w / 2, k.y + k.h / 2, size, ui::WHITE, ui::BLACK, middle_center);
                } else {
                    ui::frame(k.x, k.y, k.w, k.h, 10, 2, ui::DARK);
                    ui::text(lab, k.x + k.w / 2, k.y + k.h / 2, size, ui::BLACK, ui::WHITE, middle_center);
                }
            }
        }
    }

    void touchKeyboard(int x, int y)
    {
        if (ui::hit(x, y, ui::W - 140, 200, 108, 80)) {  // 显示 / 隐藏
            hal::click();
            _show = !_show;
            partial([&] { drawField(); });
            return;
        }
        if (y < KB_TOP - 4) return;
        for (int r = 0; r < 5; r++) {
            Key keys[12];
            int n = layoutRow(r, keys);
            for (int i = 0; i < n; i++) {
                const Key& k = keys[i];
                // 键间缝隙也算进左右两边的键，手指不用点得太准
                if (!ui::hit(x, y, k.x - 3, k.y - 4, k.w + 6, k.h + 8)) continue;
                press(k);
                return;
            }
        }
    }

    template <typename F>
    void partial(F fn)
    {
        ui::partBegin(epd_mode_t::epd_text);
        fn();
        ui::partEnd();
    }

    void press(const Key& k)
    {
        const char* t = k.tok;
        size_t n = strlen(_pass);
        if (!strcmp(t, "OK")) {
            if (_connecting) return;
            hal::click();
            _msg[0] = 0;
            _connecting = true;
            net::tryConnect(_ssid, _pass);
            drawMsg();
            return;
        }
        hal::click();
        if (!strcmp(t, "SHIFT")) {
            _caps = !_caps;
            partial([&] { drawKeys(); });
            return;
        }
        if (!strcmp(t, "SYM") || !strcmp(t, "ABC")) {
            _sym = !_sym;
            partial([&] { drawKeys(); });
            return;
        }
        if (!strcmp(t, "BS")) {
            if (n) _pass[n - 1] = 0;
        } else if (n < 63) {
            char c = !strcmp(t, "SPACE") ? ' ' : t[0];
            if (_caps && c >= 'a' && c <= 'z') c -= 32;
            _pass[n] = c;
            _pass[n + 1] = 0;
        }
        if (_msg[0] && !_connecting) {  // 改密码时清掉上次的失败提示
            _msg[0] = 0;
            partial([&] { drawField(); drawMsgBody(); });
            return;
        }
        partial([&] { drawField(); });
    }
};

Wifi s_wifi;

}  // namespace

App* wifiApp() { return &s_wifi; }
