// Paper S3 应用合集：首页 + 各个小应用。功能逐个往里加。
#include <M5Unified.hpp>
#include <esp_log.h>

#include "app.h"
#include "debug.h"
#include "hal.h"
#include "net.h"
#include "ui.h"

namespace {
App* s_current = nullptr;
App* s_pending = nullptr;
}  // namespace

void appOpen(App* app) { s_pending = app; }
void appHome() { s_pending = homeApp(); }

extern "C" void app_main(void)
{
    auto cfg = M5.config();
    cfg.internal_spk = true;  // 板载无源蜂鸣器（GPIO21）
    M5.begin(cfg);
    dbg::init();

    // 竖屏 540×960；若驱动默认是横的就转一下
    M5.Display.setRotation(0);
    if (M5.Display.width() > M5.Display.height()) M5.Display.setRotation(1);
    ESP_LOGI("main", "display %dx%d, rotation %d", (int)M5.Display.width(), (int)M5.Display.height(),
             M5.Display.getRotation());

    hal::init();
    net::init();
    appOpen(homeApp());

    while (true) {
        M5.update();
        hal::loop();
        net::loop();

        // 锁着时别的页面（番茄钟到点）不许跳出来，解锁后再去
        if (s_pending && s_current == lockApp() && s_pending != s_current && lockSwallow(s_pending)) s_pending = nullptr;
        if (s_pending) {
            if (s_current && s_current != s_pending) s_current->onLeave();
            s_current = s_pending;
            s_pending = nullptr;
            s_current->onEnter();
            dbg::pageShown(s_current->name());
        }

        int tx = 0, ty = 0;
        bool tapped = false;
        auto t = M5.Touch.getDetail();
        if (t.wasClicked()) {
            tx = t.x;
            ty = t.y;
            tapped = true;
        } else if (dbg::poll(tx, ty)) {
            tapped = true;
        }
        int swipe = dbg::swipe();
        if (t.wasFlicked()) {
            int dx = t.distanceX(), dy = t.distanceY();
            if (abs(dx) >= 80 && abs(dx) > 2 * abs(dy)) swipe = dx < 0 ? -1 : 1;
        }
        if (swipe) s_current->onSwipe(swipe);
        if (tapped) {
            if (s_current->hasBack() && ui::hit(tx, ty, 0, 0, ui::BACK_W, ui::BACK_H)) {
                hal::click();
                if (!s_current->onBack()) appHome();
            } else {
                s_current->onTouch(tx, ty);
            }
        }

        if (!s_pending) s_current->onLoop();
        pomodoroTick();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
