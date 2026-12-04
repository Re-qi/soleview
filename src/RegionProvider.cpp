#include "RegionProvider.h"

#include <QFile>
#include <QFileInfo>

#include <cstring>

#include <vector>

#ifdef HAS_LIBPNG
#include <png.h>
#endif

namespace {

// 阈值：长边 8000 或总像素 5000 万以上才值得走全览。
// 8192×8192（6700 万）刚好进；6000×4000（2400 万）不进，照旧全量解。
constexpr int kOverviewMinDim = 8000;
constexpr quint64 kOverviewMinPixels = 50000000ULL;

// 降采样至少要让目标明显小于源，否则不如直接读原图。
constexpr double kOverviewMinRatio = 1.5;

QSize clampTarget(const QSize &src, const QSize &maxSize)
{
    QSize box = maxSize;
    if (!box.isValid() || box.width() <= 0 || box.height() <= 0) {
        // 视口未知：给一个能覆盖常见窗口的默认宽度
        box = QSize(2048, qMax(1, int(qint64(src.height()) * 2048 / qMax(1, src.width()))));
    }
    // 源图本来就不大于目标框：原样输出，不放大
    if (src.width() <= box.width() && src.height() <= box.height()) {
        return src;
    }
    // 等比缩进目标框。必须走 scale + KeepAspectRatio：直接拿 maxSize 当目标会把
    // 32000×9038 拉成 1500×900 的变形图。
    QSize target = src;
    target.scale(box, Qt::KeepAspectRatio);
    if (target.width() <= 0 || target.height() <= 0) {
        return src;
    }
    return target;
}

#ifdef HAS_LIBPNG

// QFile 读回调：绕开 fopen，中文路径在 Windows 上不会失配。
struct PngIo
{
    QFile *file = nullptr;
};

void pngReadCallback(png_structp png, png_bytep out, png_size_t bytes)
{
    auto *io = static_cast<PngIo *>(png_get_io_ptr(png));
    if (!io || !io->file) {
        png_error(png, "no io");
        return;
    }
    if (io->file->read(reinterpret_cast<char *>(out), qint64(bytes)) != qint64(bytes)) {
        png_error(png, "read short");
    }
}

void pngErrorCallback(png_structp png, png_const_charp msg)
{
    Q_UNUSED(msg);
    // 走 libpng 的 longjmp 出口，让 readOverview 统一清理
    png_longjmp(png, 1);
}

QImage readPngOverview(const QString &path, const QSize &maxSize,
                       QString *errOut, RegionProvider::TileSink *sink,
                       bool *hasAlphaOut)
{
    if (hasAlphaOut) {
        *hasAlphaOut = false;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("open failed");
        return QImage();
    }

    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr,
                                             pngErrorCallback, nullptr);
    if (!png) {
        if (errOut) *errOut = QStringLiteral("png_create_read_struct failed");
        return QImage();
    }
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_read_struct(&png, nullptr, nullptr);
        if (errOut) *errOut = QStringLiteral("png_create_info_struct failed");
        return QImage();
    }

    PngIo io;
    io.file = &file;
    // setjmp 必须在这里，且之后的任何 libpng 调用都可能跳回此处
    if (setjmp(png_jmpbuf(png))) {
        png_destroy_read_struct(&png, &info, nullptr);
        if (errOut) *errOut = QStringLiteral("libpng error");
        return QImage();
    }

    png_set_read_fn(png, &io, pngReadCallback);
    png_read_info(png, info);

    const png_uint_32 width = png_get_image_width(png, info);
    const png_uint_32 height = png_get_image_height(png, info);
    if (width == 0 || height == 0) {
        png_destroy_read_struct(&png, &info, nullptr);
        if (errOut) *errOut = QStringLiteral("empty image");
        return QImage();
    }

    // 交错图要按 pass 读完才会得到完整像素，采样很容易错位；
    // 这类图直接交回全量路径（交错的大 PNG 极少）。
    if (png_get_interlace_type(png, info) != PNG_INTERLACE_NONE) {
        png_destroy_read_struct(&png, &info, nullptr);
        if (errOut) *errOut = QStringLiteral("interlaced not supported");
        return QImage();
    }

    const int colorType = png_get_color_type(png, info);
    const int bitDepth = png_get_bit_depth(png, info);

    // 带 alpha 的图（含 tRNS）：供 #73 首屏的全览必须保留透明通道；
    // 瓦片 sink 仍只消费 RGB，探测首遍只读 alpha 不写盘。
    const bool hasAlpha = (colorType & PNG_COLOR_MASK_ALPHA) != 0
                          || png_get_valid(png, info, PNG_INFO_tRNS) != 0;
    const bool keepAlphaOutput = hasAlpha && !sink;

    if (bitDepth == 16) {
        png_set_strip_16(png);   // 全览只要 8 位
    }
    if (colorType == PNG_COLOR_TYPE_PALETTE) {
        png_set_palette_to_rgb(png);
    }
    if (colorType == PNG_COLOR_TYPE_GRAY && bitDepth < 8) {
        png_set_expand_gray_1_2_4_to_8(png);
    }
    if (colorType == PNG_COLOR_TYPE_GRAY || colorType == PNG_COLOR_TYPE_GRAY_ALPHA) {
        png_set_gray_to_rgb(png);
    }
    // 探测首遍与 #73 全览都保留 alpha；只有瓦片 sink 仍 strip（瓦片层只收 RGB）。
    if (hasAlpha && !hasAlphaOut && sink) {
        png_set_strip_alpha(png);
    }
    png_read_update_info(png, info);

    const int channels = png_get_channels(png, info);
    if (channels < 1 || channels > 4) {
        png_destroy_read_struct(&png, &info, nullptr);
        if (errOut) *errOut = QStringLiteral("unsupported channels");
        return QImage();
    }
    const png_size_t rowBytes = png_get_rowbytes(png, info);
    if (rowBytes < png_size_t(width) * png_size_t(channels)) {
        png_destroy_read_struct(&png, &info, nullptr);
        if (errOut) *errOut = QStringLiteral("rowbytes too small");
        return QImage();
    }

    const QSize target = clampTarget(QSize(int(width), int(height)), maxSize);
    QImage out(target, keepAlphaOutput ? QImage::Format_ARGB32 : QImage::Format_RGB32);
    if (out.isNull()) {
        png_destroy_read_struct(&png, &info, nullptr);
        if (errOut) *errOut = QStringLiteral("alloc failed");
        return QImage();
    }

    std::vector<uchar> row(static_cast<size_t>(rowBytes));
    // #25 K2b：流式建层用的 ARGB 行带（仅 sink 非空时分配）。
    std::vector<QRgb> band;
    int bandRows = 0;
    if (sink) {
        band.resize(size_t(width) * size_t(256));
    }
    auto flushBand = [&](int rows) -> bool {
        if (!sink || rows <= 0) {
            return true;
        }
        sink->onBandReady(0, rows, reinterpret_cast<const uchar *>(band.data()),
                          int(width));
        return !sink->isCancelled();
    };
    const qint64 srcH = qint64(height);
    const int outH = target.height();
    int outRow = 0;
    bool alphaSeen = false;
    for (png_uint_32 y = 0; y < height; ++y) {
        png_read_row(png, row.data(), nullptr);
        // RGBA 头不等于真实透明：只在首个 <255 的 alpha 前扫描，PBRMAX 全 255 仍走瓦片。
        if (!alphaSeen && channels == 4) {
            for (png_uint_32 x = 0; x < width; ++x) {
                if (row[size_t(x) * 4 + 3] != 255) {
                    alphaSeen = true;
                    break;
                }
            }
        }
        if (sink) {
            QRgb *dst = band.data() + size_t(bandRows) * size_t(width);
            for (png_uint_32 x = 0; x < width; ++x) {
                const uchar *p = row.data() + size_t(x) * size_t(channels);
                dst[x] = (channels >= 3) ? qRgb(p[0], p[1], p[2])
                                         : qRgb(p[0], p[0], p[0]);
            }
            if (++bandRows == 256) {
                if (!flushBand(bandRows)) {
                    png_destroy_read_struct(&png, &info, nullptr);
                    if (errOut) *errOut = QStringLiteral("cancelled");
                    return QImage();
                }
                bandRows = 0;
            }
        }
        // 每个目标行只认第一条命中的源行，保证 outRow 单调推进、不重复写
        if (outRow < outH && qint64(y) == qint64(outRow) * srcH / qint64(outH)) {
            QRgb *line = reinterpret_cast<QRgb *>(out.scanLine(outRow));
            const int outW = target.width();
            for (int x = 0; x < outW; ++x) {
                const qint64 sx = qint64(x) * qint64(width) / qint64(outW);
                const uchar *p = row.data() + size_t(sx) * size_t(channels);
                if (keepAlphaOutput && channels == 4) {
                    line[x] = qRgba(p[0], p[1], p[2], p[3]);
                } else {
                    line[x] = (channels >= 3) ? qRgb(p[0], p[1], p[2])
                                              : qRgb(p[0], p[0], p[0]);
                }
            }
            ++outRow;
        }
    }
    if (sink && bandRows > 0) {
        if (!flushBand(bandRows)) {
            png_destroy_read_struct(&png, &info, nullptr);
            if (errOut) *errOut = QStringLiteral("cancelled");
            return QImage();
        }
    }
    png_read_end(png, nullptr);
    png_destroy_read_struct(&png, &info, nullptr);

    if (outRow != outH) {
        // 行数对不上说明采样判据被破坏，宁可回退也不要交出半张图
        if (errOut) *errOut = QStringLiteral("row count mismatch");
        return QImage();
    }
    // 把源尺寸挂到图上：这里输出的是降采样后的位图，但文件真实的像素尺寸是
    // width×height。状态栏与 100% 口径必须按源尺寸，否则 32000×9038 会被显示成
    // 2046×578，用户会以为文件被改小了。
    out.setText(QStringLiteral("soleview/sourceWidth"), QString::number(width));
    out.setText(QStringLiteral("soleview/sourceHeight"), QString::number(height));
    if (hasAlphaOut) *hasAlphaOut = alphaSeen;
    return out;
}

#endif   // HAS_LIBPNG

bool isPngPath(const QString &path)
{
    return QFileInfo(path).suffix().compare(QLatin1String("png"), Qt::CaseInsensitive) == 0;
}

}   // namespace

namespace RegionProvider {

bool supportsOverview(const QString &path)
{
#ifdef HAS_LIBPNG
    return isPngPath(path);
#else
    Q_UNUSED(path);
    return false;
#endif
}

PngFacts probeFacts(const QString &path)
{
    PngFacts facts;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return facts;
    }
    const QByteArray head = file.read(33);
    if (head.size() < 33) {
        return facts;
    }
    static const uchar kPngSig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    if (std::memcmp(head.constData(), kPngSig, 8) != 0
        || std::memcmp(head.constData() + 12, "IHDR", 4) != 0) {
        return facts;
    }
    const uchar *p = reinterpret_cast<const uchar *>(head.constData());
    auto be32 = [p](int off) -> quint32 {
        return (quint32(p[off]) << 24) | (quint32(p[off + 1]) << 16)
               | (quint32(p[off + 2]) << 8) | quint32(p[off + 3]);
    };
    const quint32 w = be32(16);
    const quint32 h = be32(20);
    if (w == 0 || h == 0 || w > 0x7FFFFFFFULL || h > 0x7FFFFFFFULL) {
        return facts;
    }
    facts.w = int(w);
    facts.h = int(h);
    facts.bitDepth = int(p[24]);
    facts.colorType = int(p[25]);
    facts.interlaced = (p[28] != 0);
    facts.valid = true;

    // 从 IHDR 之后逐块走，直到 IDAT；只看类型，不读数据体。
    qint64 pos = 8 + 25;   // 签名 8 + (len4+type4+IHDR13+crc4)
    while (true) {
        if (!file.seek(pos)) {
            break;
        }
        const QByteArray ch = file.read(8);
        if (ch.size() < 8) {
            break;
        }
        const uchar *cp = reinterpret_cast<const uchar *>(ch.constData());
        const quint32 len = (quint32(cp[0]) << 24) | (quint32(cp[1]) << 16)
                          | (quint32(cp[2]) << 8) | quint32(cp[3]);
        const char *type = ch.constData() + 4;
        if (std::memcmp(type, "IDAT", 4) == 0) {
            break;
        }
        if (std::memcmp(type, "acTL", 4) == 0) {
            facts.isApng = true;
        } else if (std::memcmp(type, "iCCP", 4) == 0) {
            facts.hasIcc = true;
        } else if (std::memcmp(type, "tRNS", 4) == 0) {
            facts.hasTrns = true;
        } else if (std::memcmp(type, "IEND", 4) == 0) {
            break;
        }
        pos += qint64(12) + qint64(len);   // len4+type4 + data + crc4
    }
    return facts;
}

bool tileEligible(const PngFacts &facts, bool sdrOnly)
{
    if (!facts.valid || facts.isApng || facts.interlaced) {
        return false;
    }
    if (facts.bitDepth != 8) {
        return false;   // 16bit 需另做取位，第一刀不接
    }
    // RGBA 头不等于有透明像素（PBRMAX 就是全 255 的 RGBA）；实际 alpha 由
    // TileBuilder 首遍解码检测，出现 <255 时以 "alpha-present" 回落 #73 保透明。
    if (facts.colorType != 0 && facts.colorType != 2 && facts.colorType != 6) {
        return false;   // 调色板 / gray+alpha 留给后续
    }
    if (facts.hasTrns) {
        return false;   // 单色透明会让 RGB 瓦片与源图不一致
    }
    if (sdrOnly && facts.hasIcc) {
        return false;   // 瓦片层不做 ICC 转换
    }
    return true;
}

QSize probeSize(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return QSize();
    }
    const QByteArray head = file.read(33);
    if (head.size() < 33) {
        return QSize();
    }
    static const uchar kPngSig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    if (std::memcmp(head.constData(), kPngSig, 8) != 0) {
        return QSize();
    }
    if (std::memcmp(head.constData() + 12, "IHDR", 4) != 0) {
        return QSize();
    }
    const uchar *p = reinterpret_cast<const uchar *>(head.constData());
    auto be32 = [p](int off) -> quint32 {
        return (quint32(p[off]) << 24) | (quint32(p[off + 1]) << 16)
               | (quint32(p[off + 2]) << 8) | quint32(p[off + 3]);
    };
    const quint32 w = be32(16);
    const quint32 h = be32(20);
    // PNG 规范单边上限 2^31-1；超过 int 能表达的范围直接判无效
    if (w == 0 || h == 0 || w > 0x7FFFFFFFULL || h > 0x7FFFFFFFULL) {
        return QSize();
    }
    return QSize(int(w), int(h));
}

bool wantsOverview(const QSize &src, const QSize &viewport)
{
    if (!src.isValid() || src.width() <= 0 || src.height() <= 0) {
        return false;
    }
    const bool bigByDim = src.width() >= kOverviewMinDim || src.height() >= kOverviewMinDim;
    const bool bigByPixels = quint64(src.width()) * quint64(src.height()) >= kOverviewMinPixels;
    if (!bigByDim && !bigByPixels) {
        return false;
    }
    if (viewport.isValid() && viewport.width() > 0) {
        // 视口已经和源图差不多大，降采样没有收益
        return double(src.width()) / double(viewport.width()) >= kOverviewMinRatio;
    }
    return true;   // 视口未知按大图处理
}

QImage readOverview(const QString &path, const QSize &maxSize,
                    QString *errOut, TileSink *sink, bool *hasAlphaOut)
{
    if (errOut) {
        errOut->clear();
    }
    if (hasAlphaOut) {
        *hasAlphaOut = false;
    }
#ifdef HAS_LIBPNG
    if (!isPngPath(path)) {
        if (errOut) *errOut = QStringLiteral("not png");
        return QImage();
    }
    return readPngOverview(path, maxSize, errOut, sink, hasAlphaOut);
#else
    Q_UNUSED(path);
    Q_UNUSED(maxSize);
    Q_UNUSED(sink);
    if (errOut) *errOut = QStringLiteral("libpng not compiled in");
    return QImage();
#endif
}

}   // namespace RegionProvider
