// 日历 / 提醒共用：日期换算、同步状态的文字、联网失败时的提示块。
#pragma once
#include <ctime>

namespace synced {

time_t dayStart(time_t t);    // 当天 0 点（本地时间）
int weekdayMon0(time_t t);    // 周一 = 0 … 周日 = 6
extern const char* const WEEK[7];  // 「日」「一」…「六」（下标 = tm_wday）

// 去掉屏幕字库里没有的 emoji（4 字节字符、☀–➿、⬀–⯿、变体选择符、零宽连接符），首尾空格也去掉
void cleanTitle(char* s);

// 右上角的同步状态：「同步中…」「09:30 同步」「没同步上」
const char* status(bool busy, int err, time_t synced, char* buf, int len);

// 同步失败的说明：err 是 net::Err / HTTP 状态码；err == 1 表示小服务回了错误，bridge_err 是它的代码
// what：「日历」「提醒事项」。返回 true 表示问题出在 Wi-Fi 设置（该给「去设置 Wi-Fi」按钮）
bool problem(int err, const char* bridge_err, const char* what, char* title, int tl, char* hint, int hl);

// 在 y 处画一块失败提示（标题 + 说明 + 可能有的按钮），返回按钮的 y（没有按钮返回 -1）
int drawProblem(int x, int y, int w, int err, const char* bridge_err, const char* what);
constexpr int BTN_W = 260, BTN_H = 72;

}  // namespace synced
