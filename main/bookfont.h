// 阅读器正文用的点阵字库（思源宋体预渲染，tools/gen_font.swift 生成），放在 flash 的 font 分区。
// 直接映射到地址空间读，不占 PSRAM；没烧字库时 ready() 为 false，阅读器退回 efont。
#pragma once
#include <cstdint>

namespace bookfont {

struct Glyph {
    uint32_t cp;
    uint8_t adv, w, h;
    int8_t x, y;  // 字形左上角相对「笔位置 / 字身框顶」
    uint8_t enc;  // 0 = 未压缩，1 = raw deflate
    uint16_t len;
    uint32_t off;
};
static_assert(sizeof(Glyph) == 16, "和 gen_font.swift 的索引格式一致");

struct Face;  // 一个字号

bool begin();  // 可以重复调用
bool ready();
const Face* face(int px);  // 没有这个字号返回 nullptr
const Glyph* find(const Face* f, uint32_t cp);
// (x, y) = 笔位置 / 字身框顶；bold 往右错 1 像素再画一遍
void draw(const Face* f, const Glyph* g, int x, int y, bool bold);

}  // namespace bookfont
