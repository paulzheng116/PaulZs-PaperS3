// EPUB → 阅读器能直接排版的 UTF-8 纯文本：一段一行，章节标题行以 \x01 开头。
// 第一次打开时转一次，结果缓存在 SD 卡，之后和 TXT 走同一套分页。
#pragma once
#include <cstdint>

namespace epub {

constexpr uint32_t CONV_VER = 1;  // 转换规则改了就加 1，旧的转换结果自动作废

struct Meta {
    uint32_t magic, ver, size, mtime;  // size / mtime 是 EPUB 文件的，用来判断缓存是否过期
    char title[128];
    char author[64];
};

// 读转换时写下的书名、作者；和 EPUB 文件的大小、修改时间对得上才算有效
bool loadMeta(const char* path, uint32_t size, uint32_t mtime, Meta& out);

class Converter {
public:
    ~Converter() { abort(); }
    // 读压缩包目录、OPF、目录（NCX / nav），准备输出文件；失败时 error() 是给人看的原因
    bool begin(const char* epub_path, const char* txt_path);
    // 转一个章节文件；返回还剩几个，0 = 全部完成，-1 = 出错
    int step();
    // 收尾：关文件、检查有没有文字、写 meta
    bool finish(const char* meta_path);
    void abort();
    int percent() const;  // 按压缩后的字节数算的进度，0..100
    const char* error() const { return _err; }
    const Meta& meta() const { return _meta; }

private:
    struct Impl;
    Impl* _p = nullptr;
    char _err[80] = "";
    Meta _meta{};
};

}  // namespace epub
