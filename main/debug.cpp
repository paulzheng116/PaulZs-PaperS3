#include "debug.h"

#include <M5Unified.hpp>
#include <driver/usb_serial_jtag.h>
#include <driver/usb_serial_jtag_vfs.h>

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include "app.h"
#include "hal.h"

namespace dbg {
namespace {

bool s_ok = false;
char s_line[640];  // w 命令一行最多 300 字节数据（600 个十六进制字符）
int s_len = 0;
uint8_t s_rx[256];
int s_rx_len = 0, s_rx_pos = 0;
int s_swipe = 0;
struct Drag {
    int x0, y0, x1, y1, steps, i;  // i：已走几步，-1 = 没在拖
} s_drag = {0, 0, 0, 0, 0, -1};
FILE* s_put = nullptr;  // 正在写的文件
size_t s_put_n = 0;

int hexVal(char c) { return c >= '0' && c <= '9' ? c - '0' : (c | 0x20) >= 'a' && (c | 0x20) <= 'f' ? (c | 0x20) - 'a' + 10 : -1; }

// 逐级建目录（只在 /sdcard 下）
void mkdirs(const char* path)
{
    char p[256];
    snprintf(p, sizeof(p), "%s", path);
    for (char* s = p + 8; *s; s++) {
        if (*s != '/') continue;
        *s = 0;
        mkdir(p, 0775);
        *s = '/';
    }
}

void fileCommand(const char* line)
{
    if (!strncmp(line, "put ", 4)) {
        if (s_put) fclose(s_put);
        mkdirs(line + 4);
        s_put = fopen(line + 4, "wb");
        s_put_n = 0;
        printf(s_put ? "@@OK put\n" : "@@ERR put\n");
    } else if (!strncmp(line, "w ", 2)) {
        if (!s_put) return;
        uint8_t bytes[320];
        int n = 0;
        for (const char* p = line + 2; p[0] && p[1] && n < (int)sizeof(bytes); p += 2) {
            int hi = hexVal(p[0]), lo = hexVal(p[1]);
            if (hi < 0 || lo < 0) break;
            bytes[n++] = (uint8_t)(hi << 4 | lo);
        }
        s_put_n += fwrite(bytes, 1, n, s_put);
        printf("@@W %u\n", (unsigned)s_put_n);  // 每行回一次，电脑端据此控制发送速度
        fflush(stdout);
    } else if (!strcmp(line, "end")) {
        if (s_put) fclose(s_put);
        s_put = nullptr;
        printf("@@OK end %u\n", (unsigned)s_put_n);
    } else if (!strncmp(line, "rm ", 3)) {
        printf(unlink(line + 3) == 0 ? "@@OK rm\n" : "@@ERR rm\n");
    } else if (!strncmp(line, "ls ", 3)) {
        if (DIR* dir = opendir(line + 3)) {
            while (dirent* e = readdir(dir)) {
                char path[300];
                struct stat st = {};
                snprintf(path, sizeof(path), "%s/%s", line + 3, e->d_name);
                stat(path, &st);
                printf("@@LS %s %ld\n", e->d_name, (long)st.st_size);
            }
            closedir(dir);
            printf("@@OK ls\n");
        } else {
            printf("@@ERR ls\n");
        }
    }
}

// 写满为止；电脑没在读时最多等 200ms 就放弃，不会卡住设备
void writeAll(const char* p, size_t n)
{
    while (n) {
        int w = usb_serial_jtag_write_bytes(p, n, pdMS_TO_TICKS(200));
        if (w <= 0) return;
        p += w;
        n -= w;
    }
}

// 画面导出：每像素 1 个十六进制字符（0 黑 … f 白），读的是帧缓冲（要画的内容），不是墨水屏实际显示
void dumpScreen()
{
    auto& g = M5.Display;
    int w = g.width(), h = g.height();
    char head[40];
    int n = snprintf(head, sizeof(head), "\n@@SHOT %d %d\n", w, h);
    fflush(stdout);
    writeAll(head, n);
    static const char HEX[] = "0123456789abcdef";
    std::vector<uint8_t> rgb(w * 3);
    std::vector<char> line(w + 1);
    for (int y = 0; y < h; y++) {
        g.readRectRGB(0, y, w, 1, rgb.data());
        for (int x = 0; x < w; x++) line[x] = HEX[rgb[x * 3] >> 4];
        line[w] = '\n';
        writeAll(line.data(), w + 1);
    }
    writeAll("@@END\n", 6);
}

}  // namespace

void init()
{
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    cfg.rx_buffer_size = 8192;  // 驱动收满就直接丢数据，传文件时要留够余量
    cfg.tx_buffer_size = 4096;
    if (usb_serial_jtag_driver_install(&cfg) == ESP_OK) {
        usb_serial_jtag_vfs_use_driver();
        s_ok = true;
    }
}

void pageShown(const char* name)
{
    printf("@@PAGE %s\n", name);
    fflush(stdout);
}

int swipe()
{
    int d = s_swipe;
    s_swipe = 0;
    return d;
}

bool dragSample(int& x, int& y, bool& pressed)
{
    Drag& g = s_drag;
    if (g.i < 0) return false;
    int k = std::min(g.i, g.steps);
    x = g.x0 + (g.x1 - g.x0) * k / g.steps;
    y = g.y0 + (g.y1 - g.y0) * k / g.steps;
    pressed = g.i <= g.steps;  // 最后多一帧松手
    if (++g.i > g.steps + 1) g.i = -1;
    return true;
}

bool poll(int& tx, int& ty)
{
    if (!s_ok) return false;
    while (true) {
        if (s_rx_pos >= s_rx_len) {
            // 传文件时多等一会儿把数据收完，平时不等
            int n = usb_serial_jtag_read_bytes(s_rx, sizeof(s_rx), s_put ? pdMS_TO_TICKS(30) : 0);
            s_rx_pos = 0;
            s_rx_len = n > 0 ? n : 0;
            if (!s_rx_len) break;
        }
        uint8_t c = s_rx[s_rx_pos++];
        if (c == '\r') continue;
        if (c != '\n') {
            if (s_len < (int)sizeof(s_line) - 1) s_line[s_len++] = (char)c;
            continue;
        }
        s_line[s_len] = 0;
        s_len = 0;
        int x, y;
        if (!strncmp(s_line, "w ", 2) || !strncmp(s_line, "put ", 4) || !strcmp(s_line, "end") ||
            !strncmp(s_line, "rm ", 3) || !strncmp(s_line, "ls ", 3)) {
            fileCommand(s_line);
            fflush(stdout);
            continue;
        }
        int x1, y1, steps = 20;
        if (sscanf(s_line, "drag %d %d %d %d %d", &x, &y, &x1, &y1, &steps) >= 4) {
            s_drag = {x, y, x1, y1, std::max(1, steps), 0};
            printf("@@OK drag %d %d %d %d %d\n", x, y, x1, y1, s_drag.steps);
            fflush(stdout);
            return false;
        }
        if (sscanf(s_line, "swipe %d", &x) == 1) {
            s_swipe = x < 0 ? -1 : 1;
            printf("@@OK swipe %d\n", s_swipe);
            fflush(stdout);
            return false;
        }
        if (sscanf(s_line, "tap %d %d", &x, &y) == 2) {
            printf("@@OK tap %d %d\n", x, y);
            tx = x;
            ty = y;
            return true;
        }
        if (!strcmp(s_line, "shot")) {
            dumpScreen();
        } else if (!strcmp(s_line, "home")) {
            appHome();
            printf("@@OK home\n");
        } else if (!strncmp(s_line, "kvdel ", 6)) {  // 清掉测试时写进去的存档
            hal::kvErase(s_line + 6);
            printf("@@OK kvdel %s\n", s_line + 6);
        } else if (!strcmp(s_line, "imu")) {
            M5.Imu.update();
            float ax = 0, ay = 0, az = 0;
            M5.Imu.getAccel(&ax, &ay, &az);
            printf("@@IMU %.3f %.3f %.3f\n", ax, ay, az);
        } else if (s_line[0]) {
            printf("@@ERR %s\n", s_line);
        }
        fflush(stdout);
    }
    return false;
}

}  // namespace dbg
