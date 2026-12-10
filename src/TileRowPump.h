#pragma once

// #25 D3-1：统一流式行源（短方案 §5）。
//
// 所有「流式建层」格式的唯一出口：只吐紧密排列的行带（RGB888 或 RGBA8888），
// 不认识 TileStore、不认识 QWidget。M1 落地 PNG，M2 增 JPEG/BMP，
// M3 的 TiffStripRowPump 同样挂在这里，不再复制第三条解码管线。
//
// 线程契约：在后台车道创建与读取；open() 只读文件头，readRows() 逐行解码。

#include <QColorSpace>
#include <QImage>
#include <QSize>
#include <QString>

#include <atomic>
#include <memory>

namespace TileRowPump {

// 与 RegionProvider/TileBuilder 共用的行带高度（256 行）。
constexpr int kBandRows = 256;

// 探测结果里格式只用于选行源与命中判据，不参与像素口径。
enum class Format
{
    Unknown = 0,
    Png,
    Jpeg,
    Bmp,
    Tiff
};

class RowPump
{
public:
    virtual ~RowPump() = default;

    // 打开并完成头解析；失败返回 false 并填 err。
    virtual bool open(QString *err) = 0;

    virtual QSize size() const = 0;

    // 源色彩空间；无效 == sRGB 直通（PNG 第一刀仍由 tileEligible 排除 ICC）。
    virtual QColorSpace colorSpace() const { return QColorSpace(); }

    // 行带每像素字节数：3=RGB888，4=RGBA8888（内存序 R,G,B,A）。
    virtual int channels() const = 0;

    // 读至多 want 行到 dst（每行 width()*channels() 字节，紧密无 padding）。
    // 返回实际读到的行数；0=EOF；-1=错误（err 填原因）。
    virtual int readRows(int want, uchar *dst, QString *err) = 0;

    // 已读行里是否出现过 alpha<255（RGBA 头不等于真有透明像素）。
    virtual bool alphaSeen() const { return false; }
};

// PNG 逐行 inflate → 直接按目标通道装带，不整图驻留。
// wantAlpha=true 时保留 alpha 输出 4ch RGBA8888；否则不透明图输出 3ch RGB888
// （libpng 展开态直接进带缓冲，零额外拷贝，PBRMAX 不退化）。
class PngRowPump : public RowPump
{
public:
    PngRowPump(const QString &path, bool wantAlpha);
    ~PngRowPump() override;

    PngRowPump(const PngRowPump &) = delete;
    PngRowPump &operator=(const PngRowPump &) = delete;

    bool open(QString *err) override;
    QSize size() const override;
    QColorSpace colorSpace() const override;
    int channels() const override;
    int readRows(int want, uchar *dst, QString *err) override;
    bool alphaSeen() const override;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// —— M2：JPEG / BMP 头事实与资格（纯函数，单测直接构造 facts 断言） ——

// JPEG 白名单只看头：baseline、1/3 分量、Orientation==1、非算术编码。
// hasIcc 只表示「存在可解析且非 sRGB 的 ICC」；useIcc==false 时带这种 ICC 的图
// 必须回落整图，避免关闭 ICC 的视图误命中按 sRGB 转换过的瓦片缓存。
struct JpegFacts
{
    bool valid = false;
    int width = 0;
    int height = 0;
    int components = 0;        // 1=灰度，3=YCbCr/RGB；其余（CMYK/YCCK）回落
    bool progressive = false;  // jpeg_has_multiple_scans（系数缓冲不可流式）
    bool arithmetic = false;   // arith_code
    int colorSpace = 0;        // libjpeg J_COLOR_SPACE（JCS_GRAYSCALE/YCbCr/RGB）
    int orientation = 1;       // EXIF 0x0112；无 EXIF 或读不到按 1
    bool hasIcc = false;       // 可解析且 != sRGB
    QColorSpace icc;
};

// BMP 白名单事实。headerSize>=108 时额外检查 V4/V5 的 alpha 掩码与色彩空间标记。
struct BmpFacts
{
    bool valid = false;
    int width = 0;
    int height = 0;            // 绝对值
    bool topDown = false;      // 原始高度 < 0
    int bitsPerPixel = 0;
    quint32 compression = 0;   // 只接受 BI_RGB(0)
    quint32 headerSize = 0;
    quint32 colorsUsed = 0;
    bool hasAlphaMask = false;
    bool nonSrgbColorSpace = false;
    bool embeddedJpegPng = false;
    qint64 pixelOffset = 0;
};

bool jpegTileEligible(const JpegFacts &facts, bool useIcc);
bool bmpTileEligible(const BmpFacts &facts);

JpegFacts probeJpeg(const QString &path);
BmpFacts probeBmp(const QString &path);

// 统一探测入口（M2）：按扩展名 + 文件头判格式，返回资格与命中判据所需信息。
// useIcc 即当前「使用 ICC」开关；PNG 第一刀的 !hasIcc 规则不随它变化。
struct SourceInfo
{
    bool valid = false;        // 文件头可解析
    bool eligible = false;     // 可走流式瓦片
    Format format = Format::Unknown;
    int width = 0;
    int height = 0;
    int requiredChannels = 3;  // 0=PNG 动态判定；JPEG/BMP 静态 3；TIFF 按 spp 定 3/4
    int pngColorType = 0;      // 仅 PNG
    int bmpBitsPerPixel = 0;   // 仅 BMP（1/4/8/24/32）
    bool hasNonSrgbIcc = false;
    QColorSpace colorSpace;    // JPEG 的 ICC；PNG/BMP 无效
    bool multiPage = false;    // 仅 TIFF：目录链上存在多页/基准非目录 0
    // EXIF/TIFF 方向（1..8）：2/3/4 仅水平镜像/180°/垂直镜像，可在显示层用
    // 项目变换表达（像素不动）；5..8 含 90° 转置，仍回落整图路径。
    int orientation = 1;
    QString reason;            // eligible=false 时的短原因（调试/探针）

    QSize size() const { return QSize(width, height); }
};

SourceInfo probe(const QString &path, bool useIcc);

// —— M2：JPEG（libjpeg-turbo）与 BMP（QFile 原生按行）行源 ——

class JpegRowPump : public RowPump
{
public:
    explicit JpegRowPump(const QString &path);
    ~JpegRowPump() override;

    JpegRowPump(const JpegRowPump &) = delete;
    JpegRowPump &operator=(const JpegRowPump &) = delete;

    bool open(QString *err) override;
    QSize size() const override;
    QColorSpace colorSpace() const override;
    int channels() const override;
    int readRows(int want, uchar *dst, QString *err) override;

    // open() 后可用：头事实（资格由 probe()/TileBuilder 再判一次）。
    const JpegFacts &facts() const;

    // #89 冷 miss 早帧：用一把**独立**只读句柄 + 独立 jpeg_decompress_struct，按
    // 1/8（必要时 1/4、1/2）尺度整图缩解，再盒式降采样成长边 ≤ maxDim 的预览。
    // 绝不碰主句柄的扫描线状态，不写盘、不标 complete；失败/取消返回 false，
    // 调用方继续原全量遍。
    bool buildEarlyFrame(int maxDim, int maxRows, const std::atomic<bool> *cancel,
                         QImage *image, QString *err);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

class BmpRowPump : public RowPump
{
public:
    explicit BmpRowPump(const QString &path);
    ~BmpRowPump() override;

    BmpRowPump(const BmpRowPump &) = delete;
    BmpRowPump &operator=(const BmpRowPump &) = delete;

    bool open(QString *err) override;
    QSize size() const override;
    QColorSpace colorSpace() const override;
    int channels() const override;
    int readRows(int want, uchar *dst, QString *err) override;

    const BmpFacts &facts() const;

    // #89 冷 miss 早帧：未压缩 BMP 支持任意行 seek，均匀抽最多 maxRows 行直接读，
    // 盒式降采样成长边 ≤ maxDim 的预览。独立句柄、不缓存、不写盘、不标 complete；
    // 失败/取消返回 false，调用方继续原全量遍。
    bool buildEarlyFrame(int maxDim, int maxRows, const std::atomic<bool> *cancel,
                         QImage *image, QString *err);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// —— M3：无金字塔条带 TIFF（libtiff + QFile 回调，逐行流式） ——

// 通过 TiffIo 用 TIFFClientOpen 打开（Windows 中文/Unicode 路径安全）。
// 只读 8bit RGB（3ch）/ 未预乘 RGBA（4ch）条带；ICC 由 colorSpace() 暴露，
// 交由 TileBuilder 逐带转 sRGB（受 useIcc 守卫，资格已在 probe 阶段判过）。
// 特殊旁路：compression==NONE && rowsPerStrip>=height 的单条带未压缩整图
// （如 potw1849a 538 MiB）不做 libtiff 整条带缓冲，直接 QFile::seek+read 按带直读。
class TiffStripRowPump : public RowPump
{
public:
    explicit TiffStripRowPump(const QString &path);
    ~TiffStripRowPump() override;

    TiffStripRowPump(const TiffStripRowPump &) = delete;
    TiffStripRowPump &operator=(const TiffStripRowPump &) = delete;

    bool open(QString *err) override;
    QSize size() const override;
    QColorSpace colorSpace() const override;
    int channels() const override;
    int readRows(int want, uchar *dst, QString *err) override;
    bool alphaSeen() const override;

    // 随机行段读取（按需层用）：从 startRow 起读 rowCount 行到 dst（紧密 rowBytes 行距）。
    // 只解码覆盖该行段的条带，**不改** rowsRead / previewCache，因此可任意跳读。
    // 单条带未压缩旁路直接 64 位 seek + read；压缩条带按条带内从头顺序解码，
    // 条带首行在 startRow 之前的行解到内部临时行（LZW/Deflate + Predictor 的有状态
    // 解压必须按条带内顺序走，但条带之间在文件里彼此独立）。
    bool readRowRange(int startRow, int rowCount, uchar *dst, QString *err);

    // 仅供测试：覆盖多线程条带解码的像素阈值（0 = 恢复默认 16 MP）。
    // 小夹具上把阈值压低即可在几十毫秒内验证 MT 与单线程逐字节等价。
    static void setTestMtMinPixels(quint64 minPixels);

    // 冷 miss 首帧：只解最多 maxStrips 个均匀分布、可独立解码的条带，盒式降采样成
    // 一张长边 ≤ maxDim 的预览，并把解出的条带缓存给随后 readRows() 的顺序全量遍复用。
    // 硬限额：maxCacheBytes 限制缓存，单条带解码缓冲另有内部上限；绝不为一条巨大条带
    // 预申请整条带/整图。失败、取消、布局不安全时返回 false 且清空缓存，调用方继续
    // 原全量遍；成功也不写盘、不标 complete。bypass（单条带未压缩）只按有界行直读，
    // 不缓存。
    bool buildSparsePreview(int maxDim, int maxStrips, qint64 maxCacheBytes,
                            const std::atomic<bool> *cancel, QImage *image,
                            int *stripsDecoded, qint64 *cacheBytes, QString *err);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace TileRowPump
