#pragma once

#include <QSize>
#include <QtGlobal>

#ifdef _WIN32
#include <windows.h>
#endif

// 全量解码门限（BUG-20261127-02：亿级单色 TIF/BMP 闪退兜底）。
//
// 背景两条，缺一不可：
//   1) Qt 6 的 QImageReader 有一个**全局**「单次解码分配上限」（Qt 6.11 默认 256 MB，
//      见 QImageReader::allocationLimit）。超过它的图直接被拒，而且只说一句
//      「Unable to read image data」——SoleView 过去把它当成「文件可能已损坏」，
//      1.44 亿像素的单色 TIF 就是这么被误判的；门限内的 6400 万～1 亿像素的大图
//      也因此根本打不开。
//   2) 但只要把这个上限一味抬高而不设门限，32768×32768 的 1-bit TIFF 展开成 32 位
//      就是 4.3 GB 的 QImage，投哪台机器都是 OOM 闪退（用户报的就是这个）。
//
// 所以这里给一套显式口径，和 ExtraImageLoader / HdrExrDecode 一直用的门限同源：
//   * 门限内：把分配上限抬到 kAllocationLimitMb，一律正常解码（不再有 256 MB 暗礁）；
//   * 门限外：解码前按 TooLarge 拒绝并说明尺寸，绝不去申请那块内存。
// 每个「会整图解码用户文件」的入口都必须在 read() 之前调用 exceeds()。
namespace DecodeLimits {

// 单边像素上限。65536 覆盖 PNG / JPEG / BMP / TIFF 的常见安全线（BUG-20261202-05）。
// 原先的 30000 会误伤「很长但不高」的长条图——材质库总览拼图、施工图长图、
// webtoon 长条等，这类图总像素远低于 kMaxPixels，却因长边超线被整张拒掉。
// 放开单边不会放宽内存：单边长度本身不增加内存需求（W×H 与 H×W 等价），真正的
// 约束是 kMaxPixels 与 estimateMemory()——65536² 有 43 亿像素，仍会在解码前被拦。
constexpr int kMaxDim = 65536;
// 总像素上限 4.5 亿：16K HDR（16384×8192 = 1.34 亿）、32000×9038 的材质总览拼图
// （2.89 亿）都要能开；32768×32768（10.7 亿）仍在限外，不会去申请那块内存。
constexpr quint64 kMaxPixels = 450000000ULL;
// 单次解码分配上限（MB）：4.5 亿像素按 32 位算 1.8 GB，再留 Qt 内部缓冲余量，
// 取 3072（decode_limits_test 有一条断言要求它大于 kMaxPixels × 4）。
constexpr int kAllocationLimitMb = 3072;


// 可用物理内存预检（GB 级大图「不卡死」的兜底）。
// 尺寸在门限内不代表真能放下：Windows 允许超量提交，申请成功后会疯狂换页，
// 界面直接冻住。解码前按 4 B/px 估需求，超过可用物理内存的 60% 就拒绝，
// 让用户看到「需要约 X GB，当前可用 Y GB」，而不是整机卡住。
struct MemoryEstimate
{
    quint64 needBytes = 0;
    quint64 availBytes = 0;
    bool short_ = false;   // true = 放不下，应在解码前拒绝
};

inline MemoryEstimate estimateMemory(const QSize &size, int bytesPerPixel = 4)
{
    MemoryEstimate e;
    if (size.width() <= 0 || size.height() <= 0) {
        return e;
    }
    e.needBytes = quint64(size.width()) * quint64(size.height()) * quint64(bytesPerPixel);
#ifdef _WIN32
    MEMORYSTATUSEX st;
    st.dwLength = sizeof(st);
    if (GlobalMemoryStatusEx(&st)) {
        e.availBytes = quint64(st.ullAvailPhys);
    }
#endif
    if (e.availBytes == 0) {
        e.availBytes = quint64(2) << 30;   // 拿不到就按 2 GB 保守估
    }
    e.short_ = e.needBytes > (e.availBytes * 6 / 10);
    return e;
}

// —— 瓦片管线准入（与整图门限解耦）——
//
// 条带 TIFF / 分块 TIFF 走瓦片时从不整图驻留：任一时刻只持有一条带（或一块）的
// 解码缓冲 + 一张 256×256 的瓦片，内存与「源图总像素」无关。因此瓦片管线的门限
// 必须与上面那套整图门限彻底分开，否则 40000×30131（12 亿像素）这类巨图会被
// exceeds() 拦在整图门外，永远开不了。
//   * 单边 262144：libtiff 的 uint32 行号远未触顶，同 size_t 行缓冲的 64 位寻址
//     也留足余量；真正约束仍是下面的总像素上限。
//   * 160 亿像素：262144² 即 687 亿，仍会被总像素上限拦下，不会出现病态尺寸
//     把 int 行号/字节预算撑爆。
constexpr int kMaxTileDim = 262144;
constexpr quint64 kMaxTilePixels = 16000000000ULL;   // 160 亿像素

// 尺寸是否超出**瓦片管线**准入。语义与 exceeds() 一致：越界 true、未知 false。
inline bool exceedsTilePipeline(const QSize &size)
{
    if (!size.isValid() || size.width() <= 0 || size.height() <= 0) {
        return false;
    }
    if (size.width() > kMaxTileDim || size.height() > kMaxTileDim) {
        return true;
    }
    return quint64(size.width()) * quint64(size.height()) > kMaxTilePixels;
}

// 尺寸是否超出全量解码门限。尺寸未知（无效 / 0）时返回 false：读不到头部就判死
// 太激进，交给解码器自己给结论。
inline bool exceeds(const QSize &size)
{
    if (!size.isValid() || size.width() <= 0 || size.height() <= 0) {
        return false;
    }
    if (size.width() > kMaxDim || size.height() > kMaxDim) {
        return true;
    }
    return quint64(size.width()) * quint64(size.height()) > kMaxPixels;
}

// 某条整图解码路径的统一前置判定：尺寸门限 + 按该路径真实每像素字节数做的
// 可用内存预检。各 loader 不再自己硬编码 30000/1 亿像素：pass 进来的 bpp 必须是
// 这条路径实际会分配的口径（QImage 4 B/px、libheif RGB 3/6 B/px、RAW 16bit 6 B/px…），
// 否则「能放下」的结论是假的。
struct Gate
{
    bool tooLarge = false;     // 尺寸 / 总像素超门限
    bool shortMemory = false;  // 门限内，但当前可用物理内存放不下
    quint64 needBytes = 0;
    quint64 availBytes = 0;
};

inline Gate evaluate(const QSize &size, int bytesPerPixel = 4)
{
    Gate g;
    if (!size.isValid() || size.width() <= 0 || size.height() <= 0) {
        return g;
    }
    g.tooLarge = exceeds(size);
    const MemoryEstimate est = estimateMemory(size, bytesPerPixel > 0 ? bytesPerPixel : 4);
    g.needBytes = est.needBytes;
    g.availBytes = est.availBytes;
    g.shortMemory = !g.tooLarge && est.short_;
    return g;
}

}   // namespace DecodeLimits
