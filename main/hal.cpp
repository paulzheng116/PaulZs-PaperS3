#include "hal.h"

#include <M5Unified.hpp>
#include <dirent.h>
#include <driver/sdspi_host.h>
#include <driver/spi_common.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <esp_vfs_fat.h>
#include <nvs.h>
#include <nvs_flash.h>
#include <sdmmc_cmd.h>

#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

const char* TAG = "hal";

// SD 卡 SPI 引脚（官方 UserDemo / M5Unified 一致）
constexpr gpio_num_t PIN_SD_MISO = GPIO_NUM_40;
constexpr gpio_num_t PIN_SD_MOSI = GPIO_NUM_38;
constexpr gpio_num_t PIN_SD_SCLK = GPIO_NUM_39;
constexpr gpio_num_t PIN_SD_CS = GPIO_NUM_47;
constexpr const char* MOUNT_POINT = "/sdcard";

sdmmc_card_t* s_card = nullptr;
nvs_handle_t s_nvs = 0;

// 蜂鸣序列
const hal::Note* s_notes = nullptr;
int s_note_count = 0, s_note_idx = 0;
uint32_t s_note_until = 0;
bool s_spi_ready = false;
hal::SdInfo s_sd;

bool sdMount()
{
    if (s_card) return true;

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    if (!s_spi_ready) {
        spi_bus_config_t bus = {};
        bus.mosi_io_num = PIN_SD_MOSI;
        bus.miso_io_num = PIN_SD_MISO;
        bus.sclk_io_num = PIN_SD_SCLK;
        bus.quadwp_io_num = -1;
        bus.quadhd_io_num = -1;
        bus.max_transfer_sz = 4000;
        if (spi_bus_initialize((spi_host_device_t)host.slot, &bus, SDSPI_DEFAULT_DMA) != ESP_OK) {
            ESP_LOGE(TAG, "SD 卡 SPI 总线初始化失败");
            return false;
        }
        s_spi_ready = true;
    }

    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.gpio_cs = PIN_SD_CS;
    slot.host_id = (spi_host_device_t)host.slot;

    esp_vfs_fat_sdmmc_mount_config_t mount = {};
    mount.format_if_mount_failed = false;  // 绝不自动格式化
    mount.max_files = 5;
    mount.allocation_unit_size = 16 * 1024;

    esp_err_t err = esp_vfs_fat_sdspi_mount(MOUNT_POINT, &host, &slot, &mount, &s_card);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SD 卡挂载失败：%s", esp_err_to_name(err));
        s_card = nullptr;
        return false;
    }
    sdmmc_card_print_info(stdout, s_card);
    return true;
}

// 构建时间："Dec 10 2026" + "02:31:00"
void rtcInitFromBuildTime()
{
    auto dt = M5.Rtc.getDateTime();
    if (dt.date.year >= 2025 && dt.date.year < 2070) return;  // 已经是合理时间，不动

    static const char* months = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char mon[4] = {};
    int day = 1, year = 2026, hh = 0, mm = 0, ss = 0;
    sscanf(__DATE__, "%3s %d %d", mon, &day, &year);
    sscanf(__TIME__, "%d:%d:%d", &hh, &mm, &ss);
    const char* p = strstr(months, mon);
    int month = p ? (int)(p - months) / 3 + 1 : 1;

    m5::rtc_datetime_t set;
    set.date.year = year;
    set.date.month = month;
    set.date.date = day;
    // 蔡勒公式算星期（0 = 周日）
    int y = year, m = month;
    if (m < 3) { m += 12; y -= 1; }
    int w = (day + 13 * (m + 1) / 5 + y % 100 + (y % 100) / 4 + (y / 100) / 4 + 5 * (y / 100)) % 7;
    set.date.weekDay = (w + 6) % 7;
    set.time.hours = hh;
    set.time.minutes = mm;
    set.time.seconds = ss;
    M5.Rtc.setDateTime(set);
    ESP_LOGI(TAG, "RTC 用构建时间初始化：%04d-%02d-%02d %02d:%02d", year, month, day, hh, mm);
}

}  // namespace

namespace hal {

void init()
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err == ESP_OK) nvs_open("papers3", NVS_READWRITE, &s_nvs);
    M5.Speaker.setVolume(160);
    rtcInitFromBuildTime();
    sdRefresh();
}

void beep(int freq_hz, int ms)
{
    M5.Speaker.tone(freq_hz, ms);
}

void click()
{
    beep(3200, 25);
}

void sdRefresh()
{
    s_sd = SdInfo{};
    if (!sdMount()) return;

    s_sd.mounted = true;
    s_sd.name = s_card->cid.name;
    s_sd.type = (s_card->ocr & (1 << 30)) ? "SDHC/SDXC" : "SDSC";

    uint64_t total = 0, free = 0;
    if (esp_vfs_fat_info(MOUNT_POINT, &total, &free) == ESP_OK) {
        s_sd.total = total;
        s_sd.free = free;
    }

    if (DIR* dir = opendir(MOUNT_POINT)) {
        int n = 0;
        while (struct dirent* e = readdir(dir)) {
            if (e->d_name[0] != '.') n++;
        }
        closedir(dir);
        s_sd.root_entries = n;
    }
}

const SdInfo& sd()
{
    return s_sd;
}

uint32_t now()
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

void loop()
{
    if (!s_notes || now() < s_note_until) return;
    if (s_note_idx >= s_note_count) {
        s_notes = nullptr;
        return;
    }
    const Note& n = s_notes[s_note_idx++];
    if (n.freq) M5.Speaker.tone(n.freq, n.ms);
    s_note_until = now() + n.ms;
}

bool playingNotes() { return s_notes || M5.Speaker.isPlaying(); }

void playNotes(const Note* notes, int count)
{
    s_notes = notes;
    s_note_count = count;
    s_note_idx = 0;
    s_note_until = 0;
    loop();
}

void chimeDone()
{
    static const Note DONE[] = {{2000, 140}, {0, 110}, {2000, 140}, {0, 110}, {2600, 320}};
    playNotes(DONE, 5);
}

int32_t kvGetInt(const char* key, int32_t def)
{
    int32_t v = def;
    if (s_nvs && nvs_get_i32(s_nvs, key, &v) != ESP_OK) v = def;
    return v;
}

void kvSetInt(const char* key, int32_t value)
{
    if (!s_nvs) return;
    nvs_set_i32(s_nvs, key, value);
    nvs_commit(s_nvs);
}

bool kvGetBlob(const char* key, void* buf, size_t len)
{
    if (!s_nvs) return false;
    size_t got = 0;
    if (nvs_get_blob(s_nvs, key, nullptr, &got) != ESP_OK || got != len) return false;
    return nvs_get_blob(s_nvs, key, buf, &got) == ESP_OK;
}

void kvErase(const char* key)
{
    if (!s_nvs) return;
    nvs_erase_key(s_nvs, key);
    nvs_commit(s_nvs);
}

void kvSetBlob(const char* key, const void* buf, size_t len)
{
    if (!s_nvs) return;
    nvs_set_blob(s_nvs, key, buf, len);
    nvs_commit(s_nvs);
}

int dateKey()
{
    auto d = M5.Rtc.getDate();
    return d.year * 10000 + d.month * 100 + d.date;
}

int dayOfYear(int y, int m, int d)
{
    static const int CUM[] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    if (m < 1 || m > 12) return d;
    return CUM[m - 1] + d + (leap && m > 2 ? 1 : 0);
}

// ---------- 动作识别 ----------
namespace {
constexpr float SHAKE_DEV_G = 0.9f;     // |加速度| 偏离 1g 超过它算在摇（和骰子一致）
constexpr uint32_t SHAKE_END_MS = 350;  // 停摇这么久算摇完
constexpr float KNOCK_JERK_G = 0.15f;   // 平放时相邻两次读数差超过它算敲了一下（待实测）
constexpr uint32_t KNOCK_GAP_MS = 180;
constexpr uint32_t FACE_STABLE_MS = 800;
}  // namespace

void Motion::reset()
{
    *this = Motion();
}

void Motion::update()
{
    uint32_t t = now();
    auto td = M5.Touch.getDetail();
    if (td.isPressed() || td.wasReleased()) _last_touch = t;

    M5.Imu.update();
    float ax, ay, az;
    if (!M5.Imu.getAccel(&ax, &ay, &az)) return;

    float mag = sqrtf(ax * ax + ay * ay + az * az);
    if (fabsf(mag - 1.0f) > SHAKE_DEV_G) {
        _last_shake = t;
        if (!_shaking) {
            _shaking = true;
            _ev_start = true;
        }
    } else if (_shaking && t - _last_shake > SHAKE_END_MS) {
        _shaking = false;
        _ev_end = true;
    }

    // 朝向：z 轴垂直于屏幕。2026-12-10 平放（推测屏幕朝上）读到 az≈-1，说明芯片 z 轴朝背面，所以取反
    int cand = az < -0.8f ? 1 : az > 0.8f ? -1 : 0;
    if (cand != _face_cand) {
        _face_cand = cand;
        _face_since = t;
    } else if (cand != _face && t - _face_since > FACE_STABLE_MS) {
        _face = cand;
        _ev_face = true;
    }

    // 敲桌子：平放、没在摇、最近没碰屏幕时，读数突然跳一下
    if (_have_prev && _face == 1 && !_shaking && t - _last_touch > 400 && t - _last_knock > KNOCK_GAP_MS) {
        float dx = ax - _px, dy = ay - _py, dz = az - _pz;
        if (sqrtf(dx * dx + dy * dy + dz * dz) > KNOCK_JERK_G) {
            _last_knock = t;
            _ev_knock = true;
        }
    }
    _px = ax;
    _py = ay;
    _pz = az;
    _have_prev = true;
}

bool Motion::shakeStarted()
{
    bool e = _ev_start;
    _ev_start = false;
    return e;
}

bool Motion::shakeEnded()
{
    bool e = _ev_end;
    _ev_end = false;
    return e;
}

bool Motion::knocked()
{
    bool e = _ev_knock;
    _ev_knock = false;
    return e;
}

bool Motion::faceChanged()
{
    bool e = _ev_face;
    _ev_face = false;
    return e;
}

int batteryPercent()
{
    return M5.Power.getBatteryLevel();
}

int batteryMilliVolt()
{
    return M5.Power.getBatteryVoltage();
}

bool isCharging()
{
    return M5.Power.isCharging() == m5::Power_Class::is_charging_t::is_charging;
}

}  // namespace hal
