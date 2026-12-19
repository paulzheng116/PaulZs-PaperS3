// 联网：Wi-Fi（在屏幕上选网络、输密码）、对时、找 Mac 小服务、HTTP 请求。
// Mac 小服务就是 AI Passport 那个 tools/passport_bridge.py：每 3 秒往局域网广播 UDP 47821，
// 设备听到广播就知道 Mac 的地址，不用手填 IP。
// 所有耗时操作（连 Wi-Fi、找 Mac、HTTP）都在后台任务里做，主循环只看状态，不会卡住触摸。
#pragma once
#include <cstdint>
#include <string>

namespace net {

void init();  // 开机调一次：时区、用 RTC 设系统时间、读已存的 Wi-Fi
bool loop(bool locked);  // 锁屏时同步完成即关 Wi-Fi，返回是否可休眠

enum class Link { Off, Connecting, Up, Failed };
Link link();
bool configured();       // 存过 Wi-Fi
const char* ssid();      // 已存的网络名（没存为 ""）
const char* failText();  // 最近一次连不上的原因（给人看的中文）
void keepAlive();        // 联网页面每轮调一次：保持 Wi-Fi 开着（离开 60 秒后自动关）
// 设备自己当服务器的页面（无线传书）用：开 Wi-Fi 连已存的网络，已连上 / 正在连就不动；没存过网络返回 false
bool up();
const char* ip();        // 本机在局域网里的 IP（没连上为 ""）

// ---- Wi-Fi 设置页用 ----
struct Ap {
    char ssid[33];
    int8_t rssi;
    bool secure;
};
void scanStart();
bool scanning();
int scanResults(Ap* out, int max);  // 按信号强弱排好、同名合并
// 用新的网络名 / 密码连；连上才存下来（原来存的不动）
void tryConnect(const char* ssid, const char* pass);
void forget();

// ---- 请求 Mac 小服务（后台排队，一次一个）----
enum Err {
    E_NO_CONFIG = -1,  // 还没设置 Wi-Fi
    E_WIFI = -2,       // 连不上 Wi-Fi
    E_NO_BRIDGE = -3,  // 局域网里没听到 Mac 小服务的广播
    E_HTTP = -4,       // 找到了但请求失败（超时、断开）
};
struct Req {
    std::string path;  // 如 "/v1/remind?days=7"
    std::string body;  // 空 = GET，否则 POST JSON
    volatile int state = 0;  // 0 空闲，1 排队 / 进行中，2 完成
    int status = 0;          // HTTP 状态码，失败时是负的 Err
    std::string resp;        // 回应正文
    bool busy() const { return state == 1; }
};
// r 要一直有效（各应用用静态对象）；已在排队的不会重复提交
bool submit(Req* r);

// Mac 小服务回应里的 "now"（epoch 秒）：和系统时间差太多时拿它校准（网络对时失败的后备）
void syncFromBridge(int64_t epoch);
bool timeValid();  // 系统时间可信（RTC 是合理年份，或联网对过时）

// 中文的错误说明，给联网应用共用
const char* errText(int status);

}  // namespace net
