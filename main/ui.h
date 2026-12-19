// 墨水屏绘制工具：竖屏 540×960，16 级灰。
#pragma once
#include <M5Unified.hpp>

namespace ui {

constexpr int W = 540;
constexpr int H = 960;

// 16 级灰里挑 6 个常用档（e-ink 会量化到 16 级）
constexpr uint32_t BLACK = 0x000000;
constexpr uint32_t DARK = 0x444444;
constexpr uint32_t MID = 0x888888;
constexpr uint32_t LIGHT = 0xBBBBBB;
constexpr uint32_t PALE = 0xEEEEEE;
constexpr uint32_t WHITE = 0xFFFFFF;
// 0 = 黑 … 15 = 白（和 HTML 原型的灰阶编号一致）
constexpr uint32_t gray(int level)
{
    return (uint32_t)(level * 17) * 0x010101u;
}

// 文字字号：中文用 efont（16 / 24，按整数倍放大），数字可用 Sans
enum class Size { S16, S24, S32, S48, S72 };

inline M5GFX& d() { return M5.Display; }

// 换页：高质量全刷（会闪一次，顺便清残影）
void pageBegin();
void pageEnd();
// 局部刷新：只更新一块区域，不闪
void partBegin(epd_mode_t mode = epd_mode_t::epd_fast);
void partEnd();

void setFont(Size size);
int textWidth(const char* s, Size size);
void text(const char* s, int x, int y, Size size, uint32_t fg = BLACK, uint32_t bg = WHITE,
          textdatum_t datum = top_left);
// 按宽度折行（中文逐字，标点不放行首），返回行数；lines 里是每行的 UTF-8 字符串
int wrap(const char* s, Size size, int max_w, char lines[][96], int max_lines);
// 放不下就截断加「…」（按 UTF-8 字符截），结果写进 out
const char* fit(const char* s, Size size, int max_w, char* out, int out_len);
// 当天第几分钟。白底首次绘制传 -1，局刷时只更新变化的数字。
constexpr int CLOCK_DOT = 11, CLOCK_WIDTH = 24 * CLOCK_DOT;
void clockTime(int minute, int x, int top, int previous);
// 大号数字（时间、点数）：用平滑的 Sans 字体
void number(const char* s, int x, int y, float scale, uint32_t fg = BLACK, uint32_t bg = WHITE,
            textdatum_t datum = top_left);

void button(int x, int y, int w, int h, const char* label, bool filled);
void button(int x, int y, int w, int h, const char* label, bool filled, Size size);
// 圆角描边框（线宽 t）
void frame(int x, int y, int w, int h, int r, int t, uint32_t color);
// 左上角「‹ 返回」，由框架统一响应
constexpr int BACK_W = 170;
constexpr int BACK_H = 90;
void backButton();
void header(const char* title);  // 返回键 + 标题 + 右上角电量

bool hit(int tx, int ty, int x, int y, int w, int h);

}  // namespace ui
