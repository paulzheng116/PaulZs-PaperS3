#include "net.h"

#include <M5Unified.hpp>
#include <cJSON.h>
#include <esp_event.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_netif.h>
#include <esp_netif_sntp.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <freertos/queue.h>
#include <lwip/inet.h>
#include <lwip/sockets.h>
#include <sys/time.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "hal.h"

namespace {

const char* TAG = "net";
constexpr int BEACON_PORT = 47821;      // 与 passport_bridge.py 的 BEACON_PORT 一致
constexpr uint32_t IDLE_OFF_MS = 60000;  // 没有页面要用网络 60 秒后关 Wi-Fi（省电）
constexpr int MAX_RETRY = 3;
constexpr int HTTP_TIMEOUT_MS = 20000;   // 小服务第一次读日历要编译小工具，给足时间
constexpr size_t RESP_MAX = 64 * 1024;

struct Saved {
    char ssid[33];
    char pass[65];
};
Saved s_saved = {};
bool s_have_saved = false;
Saved s_try = {};             // 正在连的（可能是刚输入、还没存的）
volatile bool s_try_new = false;

volatile net::Link s_link = net::Link::Off;
bool s_inited = false;
volatile bool s_started = false;
volatile bool s_scanning = false;
volatile int s_retry = 0;
char s_fail[64] = "";
volatile uint32_t s_last_use = 0;
volatile int s_inflight = 0;

EventGroupHandle_t s_ev = nullptr;
constexpr EventBits_t BIT_UP = 1, BIT_FAIL = 2;
QueueHandle_t s_queue = nullptr;

portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
net::Ap s_aps[24];
int s_ap_count = 0;

// Mac 小服务的地址：找到后存 NVS，下次开机直接用，连不上再重新听广播
struct Bridge {
    char ip[16];
    int32_t port;
};
char s_bridge_ip[16] = "";
int s_bridge_port = 0;

volatile bool s_ntp_ok = false;
volatile bool s_rtc_pending = false;
bool s_sntp_inited = false;

void setFail(int reason)
{
    switch (reason) {
        case WIFI_REASON_NO_AP_FOUND:
        case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
            snprintf(s_fail, sizeof(s_fail), "找不到这个网络");
            break;
        case WIFI_REASON_AUTH_FAIL:
        case WIFI_REASON_AUTH_EXPIRE:
        case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
        case WIFI_REASON_HANDSHAKE_TIMEOUT:
        case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
        case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
            snprintf(s_fail, sizeof(s_fail), "密码不对");
            break;
        default:
            snprintf(s_fail, sizeof(s_fail), "连不上（代码 %d）", reason);
            break;
    }
}

void onTimeSync(struct timeval*)
{
    s_ntp_ok = true;
    s_rtc_pending = true;  // RTC 在主循环里写（I2C 不和别的任务抢）
    ESP_LOGI(TAG, "网络对时完成");
}

void collectScan()
{
    static wifi_ap_record_t recs[30];
    uint16_t n = 30;
    if (esp_wifi_scan_get_ap_records(&n, recs) != ESP_OK) n = 0;
    std::sort(recs, recs + n, [](const wifi_ap_record_t& a, const wifi_ap_record_t& b) { return a.rssi > b.rssi; });
    net::Ap tmp[24];
    int m = 0;
    for (int i = 0; i < n && m < 24; i++) {
        const char* s = (const char*)recs[i].ssid;
        if (!s[0]) continue;  // 隐藏网络
        bool dup = false;
        for (int k = 0; k < m; k++)
            if (!strcmp(tmp[k].ssid, s)) dup = true;
        if (dup) continue;
        strlcpy(tmp[m].ssid, s, sizeof(tmp[m].ssid));
        tmp[m].rssi = recs[i].rssi;
        tmp[m].secure = recs[i].authmode != WIFI_AUTH_OPEN;
        m++;
    }
    taskENTER_CRITICAL(&s_mux);
    memcpy(s_aps, tmp, sizeof(net::Ap) * m);
    s_ap_count = m;
    taskEXIT_CRITICAL(&s_mux);
}

void onEvent(void*, esp_event_base_t base, int32_t id, void* data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        s_started = true;
        if (s_link == net::Link::Connecting) esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_STOP) {
        s_started = false;
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        auto* d = (wifi_event_sta_disconnected_t*)data;
        ESP_LOGI(TAG, "断开，原因 %d", d->reason);
        if (s_link == net::Link::Off) return;  // 自己关的
        if (s_link == net::Link::Up) {         // 用着用着断了：重连
            xEventGroupClearBits(s_ev, BIT_UP);
            s_link = net::Link::Connecting;
            s_retry = 0;
            esp_wifi_connect();
            return;
        }
        if (s_link == net::Link::Connecting && s_retry < MAX_RETRY) {
            s_retry = s_retry + 1;
            esp_wifi_connect();
            return;
        }
        setFail(d->reason);
        s_link = net::Link::Failed;
        s_try_new = false;
        xEventGroupSetBits(s_ev, BIT_FAIL);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        collectScan();
        s_scanning = false;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_retry = 0;
        if (s_try_new) {  // 新输入的网络连上了才存
            s_saved = s_try;
            s_have_saved = true;
            hal::kvSetBlob("wifi", &s_saved, sizeof(s_saved));
            s_try_new = false;
        }
        s_link = net::Link::Up;
        s_fail[0] = 0;
        xEventGroupClearBits(s_ev, BIT_FAIL);
        xEventGroupSetBits(s_ev, BIT_UP);
        ESP_LOGI(TAG, "已连上 %s", s_saved.ssid);
        if (!s_sntp_inited) {
            esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("ntp.aliyun.com");
            cfg.sync_cb = onTimeSync;
            esp_netif_sntp_init(&cfg);
            s_sntp_inited = true;
        }
    }
}

void wifiInit()
{
    if (s_inited) return;
    esp_netif_init();
    esp_err_t e = esp_event_loop_create_default();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) ESP_LOGE(TAG, "事件循环建不起来 %d", e);
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    esp_wifi_set_storage(WIFI_STORAGE_RAM);  // 网络名 / 密码我们自己存
    esp_wifi_set_mode(WIFI_MODE_STA);
    // 不开 Wi-Fi 省电：省电模式下偶尔收不到 Mac 小服务的广播（2026-12-11 实测连上几分钟后一直找不到）。
    // Wi-Fi 只在联网页面用、闲置 60 秒就关，多耗的电有限。
    esp_wifi_set_ps(WIFI_PS_NONE);
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, onEvent, nullptr);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, onEvent, nullptr);
    s_inited = true;
}

void startConnect(const Saved& s, bool is_new)
{
    wifiInit();
    s_last_use = hal::now();
    s_try = s;
    s_try_new = is_new;
    s_retry = 0;
    s_fail[0] = 0;
    xEventGroupClearBits(s_ev, BIT_UP | BIT_FAIL);
    bool was_on = s_link == net::Link::Up || s_link == net::Link::Connecting;
    s_link = net::Link::Connecting;

    wifi_config_t wc = {};
    strlcpy((char*)wc.sta.ssid, s.ssid, sizeof(wc.sta.ssid));
    strlcpy((char*)wc.sta.password, s.pass, sizeof(wc.sta.password));
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    if (was_on) esp_wifi_disconnect();
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    if (s_started) esp_wifi_connect();
    else esp_wifi_start();  // STA_START 事件里再 connect
}

void wifiStop()
{
    if (!s_inited) return;
    s_link = net::Link::Off;
    xEventGroupClearBits(s_ev, BIT_UP | BIT_FAIL);
    esp_wifi_stop();
    s_started = false;
    s_scanning = false;
    ESP_LOGI(TAG, "Wi-Fi 已关（没人用）");
}

int ensureLink()
{
    if (s_link == net::Link::Up) return 0;
    if (s_link != net::Link::Connecting) {
        if (!s_have_saved) return net::E_NO_CONFIG;
        startConnect(s_saved, false);
    }
    EventBits_t b = xEventGroupWaitBits(s_ev, BIT_UP | BIT_FAIL, pdFALSE, pdFALSE, pdMS_TO_TICKS(25000));
    return (b & BIT_UP) ? 0 : net::E_WIFI;
}

// 听 Mac 小服务的广播（每 3 秒一条），记下它的地址和端口
bool discover()
{
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) return false;
    int on = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons(BEACON_PORT);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, (sockaddr*)&a, sizeof(a)) < 0) {
        close(sock);
        return false;
    }
    timeval tv = {1, 0};
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    bool found = false;
    uint32_t t0 = hal::now();
    char buf[256];
    while (!found && hal::now() - t0 < 10000) {
        sockaddr_in from = {};
        socklen_t fl = sizeof(from);
        int n = recvfrom(sock, buf, sizeof(buf) - 1, 0, (sockaddr*)&from, &fl);
        if (n <= 0) continue;
        buf[n] = 0;
        cJSON* j = cJSON_Parse(buf);
        if (!j) continue;
        const cJSON* svc = cJSON_GetObjectItem(j, "svc");
        const cJSON* port = cJSON_GetObjectItem(j, "port");
        if (cJSON_IsString(svc) && !strcmp(svc->valuestring, "passport-bridge") && cJSON_IsNumber(port)) {
            inet_ntoa_r(from.sin_addr, s_bridge_ip, sizeof(s_bridge_ip));
            s_bridge_port = port->valueint;
            found = true;
            ESP_LOGI(TAG, "找到 Mac 小服务 %s:%d", s_bridge_ip, s_bridge_port);
            Bridge b = {};
            strlcpy(b.ip, s_bridge_ip, sizeof(b.ip));
            b.port = s_bridge_port;
            hal::kvSetBlob("bridge", &b, sizeof(b));
        }
        cJSON_Delete(j);
    }
    close(sock);
    if (!found) ESP_LOGW(TAG, "10 秒内没听到 Mac 小服务的广播（UDP %d）", BEACON_PORT);
    return found;
}

int httpOnce(net::Req* r)
{
    char url[200];
    snprintf(url, sizeof(url), "http://%s:%d%s", s_bridge_ip, s_bridge_port, r->path.c_str());
    esp_http_client_config_t c = {};
    c.url = url;
    c.timeout_ms = HTTP_TIMEOUT_MS;
    c.method = r->body.empty() ? HTTP_METHOD_GET : HTTP_METHOD_POST;
    c.buffer_size = 2048;
    esp_http_client_handle_t h = esp_http_client_init(&c);
    if (!h) return net::E_HTTP;
    if (!r->body.empty()) esp_http_client_set_header(h, "Content-Type", "application/json");
    int status = net::E_HTTP;
    if (esp_http_client_open(h, r->body.size()) == ESP_OK) {
        if (!r->body.empty()) esp_http_client_write(h, r->body.data(), r->body.size());
        if (esp_http_client_fetch_headers(h) >= 0) {
            status = esp_http_client_get_status_code(h);
            r->resp.clear();
            char buf[1024];
            int n;
            while ((n = esp_http_client_read(h, buf, sizeof(buf))) > 0 && r->resp.size() < RESP_MAX)
                r->resp.append(buf, n);
            if (n < 0) status = net::E_HTTP;
        }
        esp_http_client_close(h);
    }
    esp_http_client_cleanup(h);
    return status;
}

int doRequest(net::Req* r)
{
    int e = ensureLink();
    if (e) return e;
    if (!s_bridge_ip[0] && !discover()) return net::E_NO_BRIDGE;
    int st = httpOnce(r);
    if (st == net::E_HTTP) {  // Mac 换了地址、小服务重启过：重新找一次
        s_bridge_ip[0] = 0;
        if (!discover()) return net::E_NO_BRIDGE;
        st = httpOnce(r);
    }
    return st;
}

void worker(void*)
{
    for (;;) {
        net::Req* r = nullptr;
        if (xQueueReceive(s_queue, &r, portMAX_DELAY) != pdTRUE || !r) continue;
        s_inflight = 1;
        r->status = doRequest(r);
        ESP_LOGI(TAG, "%s → %d（%u 字节）", r->path.c_str(), r->status, (unsigned)r->resp.size());
        s_last_use = hal::now();
        r->state = 2;
        s_inflight = 0;
    }
}

void setSystemFromRtc()
{
    auto dt = M5.Rtc.getDateTime();
    tm t = {};
    t.tm_year = dt.date.year - 1900;
    t.tm_mon = dt.date.month - 1;
    t.tm_mday = dt.date.date;
    t.tm_hour = dt.time.hours;
    t.tm_min = dt.time.minutes;
    t.tm_sec = dt.time.seconds;
    t.tm_isdst = 0;
    timeval tv = {mktime(&t), 0};
    settimeofday(&tv, nullptr);
}

}  // namespace

namespace net {

void init()
{
    setenv("TZ", "CST-8", 1);  // 北京时间；RTC 里存的是本地时间
    tzset();
    setSystemFromRtc();
    s_ev = xEventGroupCreate();
    s_queue = xQueueCreate(8, sizeof(Req*));
    s_have_saved = hal::kvGetBlob("wifi", &s_saved, sizeof(s_saved)) && s_saved.ssid[0];
    Bridge b = {};
    if (hal::kvGetBlob("bridge", &b, sizeof(b)) && b.ip[0] && b.port > 0) {
        strlcpy(s_bridge_ip, b.ip, sizeof(s_bridge_ip));
        s_bridge_port = b.port;
    }
    xTaskCreatePinnedToCore(worker, "net", 8192, nullptr, 4, nullptr, 0);
}

bool loop(bool locked)
{
    if (s_rtc_pending) {
        s_rtc_pending = false;
        time_t now = time(nullptr);
        tm t;
        localtime_r(&now, &t);
        M5.Rtc.setDateTime(&t);
        ESP_LOGI(TAG, "RTC 已校准：%04d-%02d-%02d %02d:%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
                 t.tm_hour, t.tm_min);
    }
    if (s_inflight || s_scanning || uxQueueMessagesWaiting(s_queue)) return false;
    if (s_started && (locked || hal::now() - s_last_use > IDLE_OFF_MS)) wifiStop();
    return !s_started;
}

Link link() { return s_link; }
bool configured() { return s_have_saved; }
const char* ssid() { return s_have_saved ? s_saved.ssid : ""; }
const char* failText() { return s_fail; }
void keepAlive() { s_last_use = hal::now(); }

bool up()
{
    s_last_use = hal::now();
    if (s_link == Link::Up || s_link == Link::Connecting) return true;
    if (!s_have_saved) return false;
    startConnect(s_saved, false);
    return true;
}

const char* ip()
{
    static char buf[16];
    buf[0] = 0;
    if (s_link != Link::Up) return buf;
    esp_netif_t* n = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t info;
    if (n && esp_netif_get_ip_info(n, &info) == ESP_OK && info.ip.addr)
        snprintf(buf, sizeof(buf), IPSTR, IP2STR(&info.ip));
    return buf;
}

void scanStart()
{
    wifiInit();
    s_last_use = hal::now();
    if (!s_started) {
        esp_wifi_start();
        s_started = true;
    }
    wifi_scan_config_t sc = {};
    sc.show_hidden = false;
    s_scanning = esp_wifi_scan_start(&sc, false) == ESP_OK;
}

bool scanning() { return s_scanning; }

int scanResults(Ap* out, int max)
{
    taskENTER_CRITICAL(&s_mux);
    int n = std::min(max, s_ap_count);
    memcpy(out, s_aps, sizeof(Ap) * n);
    taskEXIT_CRITICAL(&s_mux);
    return n;
}

void tryConnect(const char* ssid, const char* pass)
{
    Saved s = {};
    strlcpy(s.ssid, ssid, sizeof(s.ssid));
    strlcpy(s.pass, pass, sizeof(s.pass));
    startConnect(s, true);
}

void forget()
{
    hal::kvErase("wifi");
    s_have_saved = false;
    memset(&s_saved, 0, sizeof(s_saved));
    s_bridge_ip[0] = 0;
    wifiStop();
}

bool submit(Req* r)
{
    if (!r || r->state == 1 || !s_queue) return false;
    r->state = 1;
    r->status = 0;
    s_last_use = hal::now();
    if (xQueueSend(s_queue, &r, 0) != pdTRUE) {
        r->state = 0;
        return false;
    }
    return true;
}

void syncFromBridge(int64_t epoch)
{
    if (s_ntp_ok || epoch < 1700000000) return;
    time_t now = time(nullptr);
    if (llabs((long long)(epoch - now)) < 120) return;
    timeval tv = {(time_t)epoch, 0};
    settimeofday(&tv, nullptr);
    s_rtc_pending = true;
    ESP_LOGI(TAG, "用 Mac 的时间校准（差 %lld 秒）", (long long)(epoch - now));
}

bool timeValid()
{
    if (s_ntp_ok) return true;
    tm t;
    time_t now = time(nullptr);
    localtime_r(&now, &t);
    return t.tm_year + 1900 >= 2025;
}

const char* errText(int status)
{
    static char buf[48];
    switch (status) {
        case E_NO_CONFIG: return "还没设置 Wi-Fi";
        case E_WIFI: return "连不上 Wi-Fi";
        case E_NO_BRIDGE: return "没找到 Mac 小服务";
        case E_HTTP: return "Mac 小服务没回应";
        case 404: return "Mac 小服务版本太旧";
        default: snprintf(buf, sizeof(buf), "同步失败（%d）", status); return buf;
    }
}

}  // namespace net
