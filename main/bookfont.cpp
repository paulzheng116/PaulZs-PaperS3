#include "bookfont.h"

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_partition.h>

#include <cstring>

#include "miniz.h"
#include "ui.h"

namespace bookfont {

namespace {

const char* TAG = "bookfont";
constexpr uint8_t SUBTYPE = 0x40;  // partitions.csv 里 font 分区的子类型
constexpr int MAX_FACES = 8;
constexpr uint32_t POOL = 1 << 20;  // 解压过的字形缓存在 PSRAM（常用字翻几页就都在里面了）

struct FileHead {
    char magic[4];
    uint32_t ver, nsizes, total;
    char name[16];
};
struct SizeHead {
    uint16_t px, line, ascent, rsv;
    uint32_t n, index_off, data_off, data_len, max_raw, rsv2;
};

bool s_tried = false, s_ready = false;
uint8_t* s_buf = nullptr;           // 解压一个字的缓冲
uint8_t* s_pool = nullptr;          // 字形缓存：满了就整个清空重来
uint32_t s_pool_used = 0;
tinfl_decompressor* s_inf = nullptr;
lgfx::bgr888_t s_pal[16];           // 墨量 0..15 → 白..黑

}  // namespace

struct Face {
    SizeHead h;
    const Glyph* idx;
    const uint8_t* data;
    uint32_t* slot;  // 每个字在缓存里的位置 + 1，0 = 没缓存
};

namespace {
Face s_faces[MAX_FACES];
int s_nfaces = 0;
}  // namespace

bool begin()
{
    if (s_tried) return s_ready;
    s_tried = true;
    const esp_partition_t* p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)SUBTYPE, "font");
    if (!p) {
        ESP_LOGW(TAG, "没有 font 分区");
        return false;
    }
    FileHead fh;
    if (esp_partition_read(p, 0, &fh, sizeof(fh)) != ESP_OK || memcmp(fh.magic, "PFN1", 4) || fh.ver != 1 ||
        fh.total > p->size || fh.nsizes == 0 || fh.nsizes > MAX_FACES) {
        ESP_LOGW(TAG, "font 分区里没有字库（要先跑 tools/flash_font.sh）");
        return false;
    }
    const void* ptr = nullptr;
    esp_partition_mmap_handle_t handle;
    if (esp_partition_mmap(p, 0, fh.total, ESP_PARTITION_MMAP_DATA, &ptr, &handle) != ESP_OK) {
        ESP_LOGW(TAG, "映射字库失败");
        return false;
    }
    const uint8_t* base = (const uint8_t*)ptr;
    uint32_t max_raw = 0;
    for (uint32_t i = 0; i < fh.nsizes; i++) {
        Face& f = s_faces[s_nfaces];
        memcpy(&f.h, base + sizeof(FileHead) + i * sizeof(SizeHead), sizeof(SizeHead));
        if (f.h.index_off + f.h.n * sizeof(Glyph) > fh.total || f.h.data_off + f.h.data_len > fh.total) continue;
        f.idx = (const Glyph*)(base + f.h.index_off);
        f.data = base + f.h.data_off;
        if (f.h.max_raw > max_raw) max_raw = f.h.max_raw;
        f.slot = nullptr;
        s_nfaces++;
    }
    s_buf = (uint8_t*)heap_caps_malloc(max_raw + 16, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    s_inf = (tinfl_decompressor*)heap_caps_malloc(sizeof(tinfl_decompressor), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!s_buf || !s_inf || !s_nfaces) return false;
    for (int v = 0; v < 16; v++) {
        uint8_t l = 255 - v * 17;
        s_pal[v] = lgfx::bgr888_t(l, l, l);
    }
    s_ready = true;
    ESP_LOGI(TAG, "字库 %.16s：%d 个字号，%u 字节", fh.name, s_nfaces, (unsigned)fh.total);
    return true;
}

bool ready() { return s_ready; }

const Face* face(int px)
{
    for (int i = 0; i < s_nfaces; i++)
        if (s_faces[i].h.px == px) return &s_faces[i];
    return nullptr;
}

const Glyph* find(const Face* f, uint32_t cp)
{
    if (!f) return nullptr;
    int lo = 0, hi = (int)f->h.n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        uint32_t c = f->idx[mid].cp;
        if (c == cp) return &f->idx[mid];
        if (c < cp) lo = mid + 1;
        else hi = mid - 1;
    }
    return nullptr;
}

namespace {

// 第一次画字时才分配缓存（不读书不占 PSRAM）
void allocCache()
{
    static bool tried = false;
    if (tried) return;
    tried = true;
    s_pool = (uint8_t*)heap_caps_malloc(POOL, MALLOC_CAP_SPIRAM);
    for (int i = 0; s_pool && i < s_nfaces; i++)
        s_faces[i].slot = (uint32_t*)heap_caps_calloc(s_faces[i].h.n, 4, MALLOC_CAP_SPIRAM);
}

void cachePut(const Face* f, uint32_t i, size_t raw)
{
    if (!s_pool || !f->slot) return;
    if (s_pool_used + raw > POOL) {
        for (int k = 0; k < s_nfaces; k++)
            if (s_faces[k].slot) memset(s_faces[k].slot, 0, s_faces[k].h.n * 4);
        s_pool_used = 0;
    }
    memcpy(s_pool + s_pool_used, s_buf, raw);
    f->slot[i] = s_pool_used + 1;
    s_pool_used += (raw + 3) & ~3u;
}

}  // namespace

void draw(const Face* f, const Glyph* g, int x, int y, bool bold)
{
    if (!g->w || !g->h) return;
    const uint8_t* bits = f->data + g->off;
    size_t raw = (size_t)((g->w + 1) / 2) * g->h;
    allocCache();
    uint32_t gi = g - f->idx;
    if (g->enc == 1 && f->slot && f->slot[gi]) {
        bits = s_pool + f->slot[gi] - 1;
    } else if (g->enc == 1) {
        if (raw > f->h.max_raw) return;
        tinfl_init(s_inf);
        size_t in = g->len, out = raw;
        tinfl_status st = tinfl_decompress(s_inf, bits, &in, s_buf, s_buf, &out, TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
        if (st != TINFL_STATUS_DONE || out != raw) return;
        bits = s_buf;
        cachePut(f, gi, raw);
    }
    // 4 位调色板图，0 = 透明：只画有墨的像素（比整块贴快，也不盖住旁边的字）
    auto& d = ui::d();
    d.pushImage(x + g->x, y + g->y, g->w, g->h, bits, 0, lgfx::palette_4bit, s_pal);
    if (bold) d.pushImage(x + g->x + 1, y + g->y, g->w, g->h, bits, 0, lgfx::palette_4bit, s_pal);
}

}  // namespace bookfont
