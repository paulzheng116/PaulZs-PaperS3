// 应用框架：每个功能是一个 App，首页也是。以后加功能 = 新建一个 App 子类 + 在首页登记。
#pragma once

struct App {
    virtual ~App() = default;
    virtual const char* name() const = 0;
    virtual void onEnter() = 0;          // 进入时全刷画整页
    virtual void onLeave() {}            // 离开前（存档等）
    virtual void onTouch(int x, int y) {}  // 点击（返回键由框架处理）
    virtual void onSwipe(int dir) {}     // 左右划：-1 手指往左，1 往右
    virtual void onLoop() {}             // 每 10ms 调一次
    virtual bool hasBack() const { return true; }
    virtual bool onBack() { return false; }  // 应用内多级页面：返回 true 表示自己处理了「返回」
};

// 框架提供
void appOpen(App* app);
void appHome();

// 各应用实例（apps/*.cpp）
App* homeApp();
App* diceApp();
App* sysCheckApp();
App* placeholderApp(const char* name);
App* muyuApp();
App* pomodoroApp();
App* eatApp();
App* cardApp();
App* sudokuApp();
App* brewApp();
App* readApp();
App* calApp();
App* remindApp();
App* wifiApp();
App* weatherApp();
App* tokenApp();
App* transferApp();  // 无线传书（从读书的书库进）
App* wallpaperApp();  // 锁屏壁纸（首页底部进）：设备开网页，电脑传图
App* lockApp();       // 锁屏（首页右上角的锁 / 首页闲置自动锁）

// 锁着时别的页面要跳出来（番茄钟到点）：记下来解锁后再去，返回 true；没锁返回 false
bool lockSwallow(App* next);
// 锁屏壁纸画到 (x, y)：div = 1 原大 540×720，3 = 缩成 180×240；没有壁纸返回 false
bool wallpaperDraw(int x, int y, int div);

// 首页格子上的一行小字（如「功德 1,024」），没有就返回 nullptr
const char* muyuGlance();
const char* pomodoroGlance();
const char* readGlance();

// 日历 / 提醒：后台同步（首页定时调）、处理同步结果（首页和应用自己的 onLoop 调）、
// 数据版本号（变了说明有新结果，首页据此局刷格子）
const char* calGlance();
const char* remindGlance();
void calSync();
void calPoll();
int calVersion();
void remindSync();
void remindPoll();
int remindVersion();
const char* weatherGlance();
void weatherSync();
void weatherPoll();
int weatherVersion();
const char* tokenGlance();
void tokenSync();
void tokenPoll();
int tokenVersion();

// 番茄钟在任何页面都要计时，到点时把它叫到前台
void pomodoroTick();
