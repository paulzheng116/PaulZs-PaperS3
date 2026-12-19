// 把 OTF/TTF 字体预渲染成阅读器用的点阵字库（16 级灰度，每个字单独 deflate 压缩），烧进 flash 的 font 分区。
// 只在 Mac 上跑（用系统自带的 CoreText，不用装别的）：
//   swiftc -O tools/gen_font.swift -o build/gen_font
//   build/gen_font fonts/src/SourceHanSerifCN-Medium.otf fonts/src/通用规范汉字表-8105.txt fonts/bookfont.bin 28 32 38
//
// 文件格式（小端）：
//   文件头 32 字节：magic "PFN1"、版本、字号数、总长度、名字[16]
//   每个字号 32 字节：px、行高(=px)、ascent、保留、字数、索引偏移、数据偏移、数据长度、最大未压缩字节数、保留
//   索引：每字 16 字节，按码位排序：cp(u32) adv w h x(i8) y(i8) enc len(u16) off(u32)
//     x / y 是字形左上角相对「笔位置 / 字身框顶」的偏移；enc 0 = 未压缩，1 = raw deflate
//     点阵每行 (w+1)/2 字节，一像素 4 位、高半字节在左；0 = 没墨，15 = 全黑
import CoreGraphics
import CoreText
import Foundation

let args = CommandLine.arguments
guard args.count >= 5 else {
    print("用法: gen_font 字体.otf 字表.txt 输出.bin 字号...")
    exit(1)
}
let fontURL = URL(fileURLWithPath: args[1])
let listText = try! String(contentsOfFile: args[2], encoding: .utf8)
let outPath = args[3]
let sizes = args[4...].map { Int($0)! }

// 字表里的汉字 + 标点、英文、数字、常用符号
var cps = Set<UInt32>()
for s in listText.unicodeScalars where !CharacterSet.whitespacesAndNewlines.contains(s) { cps.insert(s.value) }
let ranges: [ClosedRange<UInt32>] = [
    0x20...0x7E, 0xA0...0xFF, 0x391...0x3A9, 0x3B1...0x3C9, 0x2010...0x2027, 0x2030...0x203B, 0x2116...0x2116,
    0x2160...0x216B, 0x2190...0x2193, 0x2460...0x2473, 0x25A0...0x25A1, 0x25B2...0x25B3, 0x25C6...0x25C7,
    0x25CB...0x25CB, 0x25CE...0x25CF, 0x2605...0x2606, 0x3000...0x303F, 0x3040...0x30FF, 0xFF01...0xFF5E,
    0xFFE0...0xFFE5,
]
for r in ranges { for c in r { cps.insert(c) } }
let sorted = cps.sorted()

guard let provider = CGDataProvider(url: fontURL as CFURL), let cgFont = CGFont(provider) else {
    print("打不开字体 \(args[1])")
    exit(1)
}
let cs = CGColorSpaceCreateDeviceGray()

struct Entry { var cp: UInt32; var adv, w, h: UInt8; var x, y: Int8; var enc: UInt8; var data: [UInt8] }

func le16(_ v: UInt16) -> [UInt8] { [UInt8(v & 0xFF), UInt8(v >> 8)] }
func le32(_ v: UInt32) -> [UInt8] { [UInt8(v & 0xFF), UInt8((v >> 8) & 0xFF), UInt8((v >> 16) & 0xFF), UInt8(v >> 24)] }

var sizeBlocks: [(px: Int, asc: Int, entries: [Entry], maxRaw: Int)] = []
for px in sizes {
    let font = CTFontCreateWithGraphicsFont(cgFont, CGFloat(px), nil, nil)
    let asc = Int((Double(px) * 0.88).rounded())  // 思源的汉字字身框：基线上 0.88em、下 0.12em
    let pad = px / 2
    let W = px * 2 + pad * 2, H = px * 2
    var entries: [Entry] = []
    var maxRaw = 0, missing = 0
    for cp in sorted {
        var units: [UniChar] = Array(String(UnicodeScalar(cp)!).utf16)
        var glyphs = [CGGlyph](repeating: 0, count: units.count)
        if !CTFontGetGlyphsForCharacters(font, &units, &glyphs, units.count) || glyphs[0] == 0 {
            missing += 1
            continue
        }
        var g = glyphs[0]
        var adv = CGSize.zero
        CTFontGetAdvancesForGlyphs(font, .horizontal, &g, &adv, 1)
        let ctx = CGContext(data: nil, width: W, height: H, bitsPerComponent: 8, bytesPerRow: W, space: cs,
                            bitmapInfo: CGImageAlphaInfo.none.rawValue)!
        ctx.setFillColor(gray: 0, alpha: 1)
        ctx.fill(CGRect(x: 0, y: 0, width: W, height: H))
        ctx.setFillColor(gray: 1, alpha: 1)
        ctx.setShouldAntialias(true)
        ctx.setAllowsFontSmoothing(false)
        ctx.setShouldSmoothFonts(false)
        ctx.setAllowsFontSubpixelPositioning(false)
        ctx.setShouldSubpixelPositionFonts(false)
        var pos = CGPoint(x: CGFloat(pad), y: CGFloat(H - pad - asc))  // CG 坐标原点在左下
        CTFontDrawGlyphs(font, &g, &pos, 1, ctx)
        let d = ctx.data!.bindMemory(to: UInt8.self, capacity: W * H)  // 内存第 0 行是最上面
        var x0 = W, y0 = H, x1 = -1, y1 = -1
        for y in 0..<H {
            for x in 0..<W where d[y * W + x] >= 9 {  // 量化后至少是 1
                x0 = min(x0, x); x1 = max(x1, x); y0 = min(y0, y); y1 = max(y1, y)
            }
        }
        // 破折号「——」：思源宋体里比一个汉字窄、两边还留空，两个连着会断开。
        // 改成占满一个字宽、左右不留空的横线（每行取原字形这一行最深的墨），两个就连成一条
        let isDash = cp == 0x2014 || cp == 0x2015
        var rowMax = [UInt8](repeating: 0, count: H)
        if isDash && x1 >= 0 {
            for y in y0...y1 { rowMax[y] = (x0...x1).map { d[y * W + $0] }.max()! }
            x0 = pad; x1 = pad + px - 1
        }
        var e = Entry(cp: cp, adv: UInt8(min(255, isDash ? px : Int(adv.width.rounded()))), w: 0, h: 0, x: 0, y: 0, enc: 0, data: [])
        if x1 >= 0 {  // 空格之类没有墨的字只记宽度
            let w = x1 - x0 + 1, h = y1 - y0 + 1
            let stride = (w + 1) / 2
            var b = [UInt8](repeating: 0, count: stride * h)
            for y in 0..<h {
                for x in 0..<w {
                    let a = isDash ? rowMax[y0 + y] : d[(y0 + y) * W + x0 + x]
                    let v = UInt8((Int(a) * 15 + 127) / 255)
                    b[y * stride + x / 2] |= (x % 2 == 0) ? v << 4 : v
                }
            }
            e.w = UInt8(w); e.h = UInt8(h); e.x = Int8(x0 - pad); e.y = Int8(y0 - pad)
            maxRaw = max(maxRaw, b.count)
            let z = try! (Data(b) as NSData).compressed(using: .zlib) as Data  // Apple 的 zlib = raw deflate
            if z.count < b.count { e.enc = 1; e.data = [UInt8](z) } else { e.data = b }
        }
        entries.append(e)
    }
    let bytes = entries.reduce(0) { $0 + $1.data.count }
    print("\(px)px：\(entries.count) 字（字体里缺 \(missing) 个），点阵 \(bytes / 1024) KB")
    sizeBlocks.append((px, asc, entries, maxRaw))
}

// 拼文件
let headLen = 32 + 32 * sizeBlocks.count
var out = [UInt8](repeating: 0, count: headLen)
var sizeHeads: [UInt8] = []
for blk in sizeBlocks {
    let indexOff = out.count
    var data: [UInt8] = []
    var index: [UInt8] = []
    for e in blk.entries {
        index += le32(e.cp) + [e.adv, e.w, e.h, UInt8(bitPattern: e.x), UInt8(bitPattern: e.y), e.enc]
        index += le16(UInt16(e.data.count)) + le32(UInt32(data.count))
        data += e.data
    }
    out += index
    while out.count % 4 != 0 { out.append(0) }
    let dataOff = out.count
    out += data
    while out.count % 4 != 0 { out.append(0) }
    sizeHeads += le16(UInt16(blk.px)) + le16(UInt16(blk.px)) + le16(UInt16(blk.asc)) + le16(0)
    sizeHeads += le32(UInt32(blk.entries.count)) + le32(UInt32(indexOff)) + le32(UInt32(dataOff))
    sizeHeads += le32(UInt32(data.count)) + le32(UInt32(blk.maxRaw)) + le32(0)
}
var head = Array("PFN1".utf8) + le32(1) + le32(UInt32(sizeBlocks.count)) + le32(UInt32(out.count))
var name = Array(fontURL.deletingPathExtension().lastPathComponent.utf8.prefix(15))
name += [UInt8](repeating: 0, count: 16 - name.count)
head += name
out.replaceSubrange(0..<headLen, with: head + sizeHeads)
try! Data(out).write(to: URL(fileURLWithPath: outPath))
print("写好 \(outPath)：\(out.count) 字节（\(String(format: "%.2f", Double(out.count) / 1048576)) MB）")
