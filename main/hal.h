// 板级功能：SD 卡、RTC、蜂鸣器、电池。屏幕 / 触摸 / 陀螺仪直接用 M5Unified。
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace hal {

void init();

// 蜂鸣器（非阻塞）
void beep(int freq_hz, int ms);
void click();  // 点按反馈

// SD 卡（挂载在 /sdcard，FAT32）
struct SdInfo {
    bool mounted = false;
    std::string type;       // SDHC/SDXC / SDSC
    std::string name;       // 卡片型号
    uint64_t total = 0;     // 字节
    uint64_t free = 0;      // 字节
    int root_entries = -1;  // 根目录条目数
};
void sdRefresh();
const SdInfo& sd();

// 电池
int batteryPercent();  // 0–100，读不到为 -1
int batteryMilliVolt();
bool isCharging();

// 每轮主循环调用一次：推进蜂鸣序列
void loop();
// 蜂鸣序列：{频率, 毫秒} 成对，频率 0 = 停顿；新序列会打断旧的
struct Note {
    uint16_t freq;
    uint16_t ms;
};
bool playingNotes();
void playNotes(const Note* notes, int count);
void chimeDone();  // 完成提示（番茄、手冲、数独通关）

// 掉电保存（NVS）：功德、番茄数、数独进度等
int32_t kvGetInt(const char* key, int32_t def = 0);
void kvSetInt(const char* key, int32_t value);
bool kvGetBlob(const char* key, void* buf, size_t len);  // 长度不符或没有 → false
void kvSetBlob(const char* key, const void* buf, size_t len);
void kvErase(const char* key);

// 日期（读 RTC）
int dateKey();                         // 今天 yyyymmdd
int dayOfYear(int y, int m, int d);    // 1 月 1 日 = 1
uint32_t now();                        // 开机毫秒

// 动作识别（BMI270），需要的页面每轮调用 update()
class Motion {
public:
    void update();
    void reset();
    bool shaking() const { return _shaking; }
    bool shakeStarted();  // 读一次就清掉
    bool shakeEnded();
    bool knocked();       // 平放时敲桌子（实验性，阈值待实测）
    int face() const { return _face; }  // 1 屏幕朝上，-1 扣下，0 竖着 / 不确定
    bool faceChanged();

private:
    bool _shaking = false, _ev_start = false, _ev_end = false, _ev_knock = false, _ev_face = false;
    uint32_t _last_shake = 0, _last_knock = 0, _last_touch = 0, _face_since = 0;
    int _face = 0, _face_cand = 0;
    float _px = 0, _py = 0, _pz = 0;
    bool _have_prev = false;
};

}  // namespace hal
