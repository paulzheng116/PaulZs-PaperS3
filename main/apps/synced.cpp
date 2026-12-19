#include "synced.h"

#include <cstdio>
#include <cstring>

#include "net.h"
#include "ui.h"

namespace synced {

const char* const WEEK[7] = {"日", "一", "二", "三", "四", "五", "六"};

time_t dayStart(time_t t)
{
    tm x;
    localtime_r(&t, &x);
    x.tm_hour = x.tm_min = x.tm_sec = 0;
    x.tm_isdst = 0;
    return mktime(&x);
}

int weekdayMon0(time_t t)
{
    tm x;
    localtime_r(&t, &x);
    return (x.tm_wday + 6) % 7;
}

void cleanTitle(char* s)
{
    unsigned char* r = (unsigned char*)s;
    unsigned char* w = r;
    while (*r) {
        unsigned char c = r[0];
        int n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 1;
        bool drop = n == 4;
        if (n == 3 && r[1] && r[2]) {
            unsigned cp = ((c & 0x0F) << 12) | ((r[1] & 0x3F) << 6) | (r[2] & 0x3F);
            drop = (cp >= 0x2600 && cp <= 0x27BF) || (cp >= 0x2B00 && cp <= 0x2BFF) || cp == 0xFE0F ||
                   cp == 0xFE0E || cp == 0x200D || cp == 0x20E3;
        }
        for (int i = 0; i < n && *r; i++, r++)
            if (!drop) *w++ = *r;
    }
    *w = 0;
    // 去掉首尾空格（emoji 后面常跟一个空格）
    char* p = s;
    while (*p == ' ') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t len = strlen(s);
    while (len && s[len - 1] == ' ') s[--len] = 0;
}

const char* status(bool busy, int err, time_t synced, char* buf, int len)
{
    if (busy) return "同步中…";
    if (err) return "没同步上";
    if (!synced) return "";
    tm x;
    localtime_r(&synced, &x);
    time_t today = dayStart(time(nullptr));
    if (synced >= today) snprintf(buf, len, "%02d:%02d 同步", x.tm_hour, x.tm_min);
    else snprintf(buf, len, "%d月%d日同步", x.tm_mon + 1, x.tm_mday);
    return buf;
}

bool problem(int err, const char* bridge_err, const char* what, char* title, int tl, char* hint, int hl)
{
    bool wifi = false;
    if (err == 1) {
        if (!strcmp(bridge_err, "denied")) {
            snprintf(title, tl, "Mac 没给%s权限", what);
            snprintf(hint, hl, "在 Mac「系统设置 > 隐私与安全性 > %s」里允许「终端」，再重新运行小服务。", what);
        } else if (!strcmp(bridge_err, "no_tools")) {
            snprintf(title, tl, "Mac 缺开发工具");
            snprintf(hint, hl, "在 Mac 终端运行 xcode-select --install 装好命令行工具。");
        } else if (!strcmp(bridge_err, "no_location")) {  // 天气
            snprintf(title, tl, "小服务没设城市");
            snprintf(hint, hl, "运行小服务时加上 --city 城市名，或者 --lat / --lon。");
        } else if (!strcmp(bridge_err, "upstream")) {
            snprintf(title, tl, "Mac 拉不到%s", what);
            if (!strcmp(what, "天气")) snprintf(hint, hl, "Mac 连不上 Open-Meteo，过一会儿再试。");
            else snprintf(hint, hl, "Mac 连不上%s的服务器，过一会儿再试。", what);
        } else if (!strcmp(bridge_err, "no_key")) {  // 微信读书
            snprintf(title, tl, "还没设微信读书 API Key");
            snprintf(hint, hl, "在 Mac 上打开 weread.qq.com/r/weread-skills 扫码拿到 Key，存进 ~/.config/passport-bridge/weread_key。");
        } else if (!strcmp(bridge_err, "auth")) {
            snprintf(title, tl, "微信读书 API Key 不对或失效了");
            snprintf(hint, hl, "到 weread.qq.com/r/weread-skills 重新扫码拿一个，替换 Mac 上的 weread_key。");
        } else if (!strcmp(bridge_err, "disabled")) {
            snprintf(title, tl, "小服务没开%s", what);
            snprintf(hint, hl, "运行小服务时去掉 --no-eventkit。");
        } else {
            snprintf(title, tl, "Mac 读%s出错", what);
            snprintf(hint, hl, "看一眼 Mac 终端里小服务的输出。");
        }
        return false;
    }
    if (err == 2) {
        snprintf(title, tl, "数据看不懂");
        snprintf(hint, hl, "Mac 小服务的版本可能和设备不匹配。");
        return false;
    }
    snprintf(title, tl, "%s", net::errText(err));
    switch (err) {
        case net::E_NO_CONFIG:
            snprintf(hint, hl, "%s从 Mac 同步，先连上和 Mac 同一个 Wi-Fi。", what);
            wifi = true;
            break;
        case net::E_WIFI:
            snprintf(hint, hl, "「%s」%s。", net::ssid(), net::failText()[0] ? net::failText() : "没连上");
            wifi = true;
            break;
        case net::E_NO_BRIDGE:
            snprintf(hint, hl, "在 Mac 的「终端」里运行 passport_bridge.py，并和这台设备连同一个网络。");
            break;
        case 404:
            snprintf(hint, hl, "更新 Mac 上的 passport_bridge.py，再重新运行。");
            break;
        default:
            snprintf(hint, hl, "过一会儿再试。");
            break;
    }
    return wifi;
}

int drawProblem(int x, int y, int w, int err, const char* bridge_err, const char* what)
{
    char title[64], hint[160];
    bool wifi = problem(err, bridge_err, what, title, sizeof(title), hint, sizeof(hint));
    ui::text(title, x, y, ui::Size::S32, ui::BLACK);
    char lines[4][96];
    int n = ui::wrap(hint, ui::Size::S24, w, lines, 4);
    for (int i = 0; i < n; i++) ui::text(lines[i], x, y + 56 + i * 36, ui::Size::S24, ui::DARK);
    if (!wifi) return -1;
    int by = y + 56 + n * 36 + 28;
    ui::button(x, by, BTN_W, BTN_H, "去设置 Wi-Fi", true);
    return by;
}

}  // namespace synced
