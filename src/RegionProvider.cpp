#include "RegionProvider.h"

#include "TileRowPump.h"

#include <QFile>
#include <QFileInfo>

#include <cstring>

#include <vector>

namespace {

// 仅供测试：让整图直出的那一次分配确定性失败。
bool g_testWholeImageAllocFail = false;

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

QImage readPngOverview(const QString &path, const QSize &maxSize,
                       QString *errOut, RegionProvider::TileSink *sink,
                       bool *hasAlphaOut, QImage *wholeOut,
                       std::function<void(int)> onProgress = {}, bool useIcc = false)
{
    if (hasAlphaOut) {
        *hasAlphaOut = false;
    }
    // sink 路径按 wantsAlpha 决定是否保留 alpha（透明 PNG 建 4ch RGBA 瓦片）；
    // 无 sink 的全览永远保留 alpha（首屏 / 垫底帧）。
    TileRowPump::PngRowPump pump(path, sink ? sink->wantsAlpha() : true);
    QString openErr;
    if (!pump.open(&openErr)) {
        if (errOut) *errOut = openErr;
        return QImage();
    }
    const QSize src = pump.size();
    const int width = src.width();
    const int height = src.height();
    const int channels = pump.channels();
    const QSize target = clampTarget(src, maxSize);
    // 带 sink 的这一遍现在就是唯一一遍（#90 单遍化）：它产出的全览同时是首帧与
    // overview.png，所以只要行源带 alpha 就必须保留，否则透明 PNG 首帧会丢 alpha。
    const bool keepAlphaOutput = (channels == 4);
    QImage out(target, keepAlphaOutput ? QImage::Format_ARGB32 : QImage::Format_RGB32);
    if (out.isNull()) {
        if (errOut) *errOut = QStringLiteral("alloc failed");
        return QImage();
    }
    // #96 轨道一：同一遍 inflate 里额外把整图按原始分辨率写出来，供首帧 1:1 直出。
    // 调用方必须先按 PerfBudget 判定有资格要它（超限就传 nullptr，走单遍流式）。
    // 整图只是可选增强：分配失败只让 wholeOut 保持空图，绝不能因此把单遍流式
    // （瓦片 + 2048 全览）一起拖死——那等于「整图直出失败 → 整张图打不开」。
    QImage whole;
    if (wholeOut) {
        whole = g_testWholeImageAllocFail
                    ? QImage()
                    : QImage(width, height, keepAlphaOutput ? QImage::Format_ARGB32
                                                            : QImage::Format_RGB32);
        if (whole.isNull()) {
            *wholeOut = QImage();
        }
    }

    std::vector<uchar> row(size_t(width) * size_t(channels));
    // #93-b：iCCP 透传。useIcc 时每行先转 sRGB 再交给带/全览/整图，保证瓦片、
    // overview.png 与首帧三条出口像素口径一致；否则像素原样，只标注源色彩空间，
    // 由显示层（DisplayFrame）按 ICC 开关转换。
    const QColorSpace srcCs = pump.colorSpace();
    const QImage::Format rowFormat = channels == 4 ? QImage::Format_RGBA8888
                                                   : QImage::Format_RGB888;
    const bool convertRows = useIcc && srcCs.isValid() && srcCs != QColorSpace::SRgb;
    QImage rowScratch;
    if (convertRows) {
        rowScratch = QImage(width, 1, rowFormat);
        if (rowScratch.isNull()) {
            if (errOut) *errOut = QStringLiteral("icc scratch alloc failed");
            return QImage();
        }
        rowScratch.setColorSpace(srcCs);
    }
    auto convertRow = [&](uchar *pix) -> bool {
        if (!convertRows) {
            return true;
        }
        std::memcpy(rowScratch.bits(), pix, size_t(width) * size_t(channels));
        QImage conv = rowScratch;   // 隐式共享；转换时就地分离，不动 scratch
        conv.convertToColorSpace(QColorSpace::SRgb);
        if (conv.isNull()) {
            return false;
        }
        if (conv.format() != rowFormat) {
            conv = conv.convertToFormat(rowFormat);
        }
        if (conv.isNull()) {
            return false;
        }
        std::memcpy(pix, conv.constScanLine(0), size_t(width) * size_t(channels));
        return true;
    };
    // #25 K2b：流式建层用的行带（仅 sink 非空时分配），每像素 channels 字节。
    std::vector<uchar> band;
    int bandRows = 0;
    if (sink) {
        band.resize(size_t(width) * size_t(TileRowPump::kBandRows) * size_t(channels));
    }
    // 返回 false = 主循环必须停手。停手原因写进 errOut：写盘失败与用户取消必须
    // 分开回报，否则上层会把「建层写不进去」当成「用户取消」而静默不回落。
    auto flushBand = [&](int rows) -> bool {
        if (!sink || rows <= 0) {
            return true;
        }
        sink->onBandReady(0, rows, band.data(), width);
        if (sink->failed()) {
            if (errOut) *errOut = QStringLiteral("sink-failed");
            return false;
        }
        if (sink->isCancelled()) {
            if (errOut) *errOut = QStringLiteral("cancelled");
            return false;
        }
        return true;
    };
    const qint64 srcH = qint64(height);
    const int outH = target.height();
    int outRow = 0;
    for (int y = 0; y < height; ++y) {
        QString rowErr;
        if (pump.readRows(1, row.data(), &rowErr) != 1) {
            if (errOut) {
                *errOut = rowErr.isEmpty() ? QStringLiteral("read short") : rowErr;
            }
            return QImage();
        }
        if (!convertRow(row.data())) {
            if (errOut) *errOut = QStringLiteral("icc-convert-failed");
            return QImage();
        }
        // #96 冷开进度：每 64 源行回报一次 0..100（按已解行数，单调不减）。
        // 真正的 50 ms 节流在 TileBuilder 的 ProgressThrottle 里，这里只管事实。
        if (onProgress && (y % 64) == 0) {
            onProgress(int(qint64(y) * 100 / qMax(1, height)));
        }
        if (!whole.isNull()) {
            QRgb *wline = reinterpret_cast<QRgb *>(whole.scanLine(y));
            if (keepAlphaOutput && channels == 4) {
                for (int x = 0; x < width; ++x) {
                    const uchar *p = row.data() + size_t(x) * size_t(channels);
                    wline[x] = qRgba(p[0], p[1], p[2], p[3]);
                }
            } else {
                for (int x = 0; x < width; ++x) {
                    const uchar *p = row.data() + size_t(x) * size_t(channels);
                    wline[x] = qRgb(p[0], p[1], p[2]);
                }
            }
        }
        if (sink) {
            // 展开态直接进带缓冲：3ch 不透明图零额外拷贝，4ch RGBA 原样保留 alpha。
            std::memcpy(band.data() + size_t(bandRows) * size_t(width) * size_t(channels),
                        row.data(), size_t(width) * size_t(channels));
            if (++bandRows == TileRowPump::kBandRows) {
                if (!flushBand(bandRows)) {
                    return QImage();   // 原因已由 flushBand 写进 errOut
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
                    line[x] = qRgb(p[0], p[1], p[2]);
                }
            }
            ++outRow;
        }
    }
    if (sink && bandRows > 0) {
        if (!flushBand(bandRows)) {
            return QImage();   // 原因已由 flushBand 写进 errOut
        }
    }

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
    if (convertRows) {
        out.setColorSpace(QColorSpace::SRgb);
    } else if (srcCs.isValid() && srcCs != QColorSpace::SRgb) {
        out.setColorSpace(srcCs);
    }
    if (hasAlphaOut) *hasAlphaOut = pump.alphaSeen();
    if (wholeOut && !whole.isNull()) {
        // 只有整遍解完才交整图：中途失败/取消时 wholeOut 保持空图，调用方不得拿到半张。
        // 整图分配失败时 wholeOut 同样是空图（前面已清），单遍流式照旧交全览。
        whole.setText(QStringLiteral("soleview/sourceWidth"), QString::number(width));
        whole.setText(QStringLiteral("soleview/sourceHeight"), QString::number(height));
        if (convertRows) {
            whole.setColorSpace(QColorSpace::SRgb);
        } else if (srcCs.isValid() && srcCs != QColorSpace::SRgb) {
            whole.setColorSpace(srcCs);
        }
        *wholeOut = whole;
    }
    return out;
}

#endif   // HAS_LIBPNG

bool isPngPath(const QString &path)
{
    return QFileInfo(path).suffix().compare(QLatin1String("png"), Qt::CaseInsensitive) == 0;
}

}   // namespace

namespace RegionProvider {

void setTestWholeImageAllocFail(bool fail)
{
    g_testWholeImageAllocFail = fail;
}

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
    // TileBuilder 首遍解码检测：出现 <255 时建 4ch RGBA 瓦片，全 255 仍 3ch。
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
                    QString *errOut, TileSink *sink, bool *hasAlphaOut, QImage *wholeOut,
                    std::function<void(int)> onProgress, bool useIcc)
{
    if (errOut) {
        errOut->clear();
    }
    if (hasAlphaOut) {
        *hasAlphaOut = false;
    }
    if (wholeOut) {
        *wholeOut = QImage();   // 解不完时调用方看到的必须是空图，不能是半张
    }
#ifdef HAS_LIBPNG
    if (!isPngPath(path)) {
        if (errOut) *errOut = QStringLiteral("not png");
        return QImage();
    }
    return readPngOverview(path, maxSize, errOut, sink, hasAlphaOut, wholeOut,
                           std::move(onProgress), useIcc);
#else
    Q_UNUSED(path);
    Q_UNUSED(maxSize);
    Q_UNUSED(sink);
    Q_UNUSED(wholeOut);
    Q_UNUSED(useIcc);
    if (errOut) *errOut = QStringLiteral("libpng not compiled in");
    return QImage();
#endif
}

}   // namespace RegionProvider
