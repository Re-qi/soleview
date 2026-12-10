#include "ImageCache.h"

#include <QPointer>

#include "BootPreloader.h"
#include "PathNormalize.h"
#include "PerfProbe.h"
#include "RegionProvider.h"
#include <QCoreApplication>

#include <QFutureWatcher>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageIOHandler>
#include <QImageReader>
#include <QThread>
#include <QTimer>
#include "PsdLoader.h"
#include "SvgLoader.h"      // 矢量 SVG：QSvgRenderer 栅格化（派单 2026-11-18）
#include "ExtraImageLoader.h"
#include <QtConcurrent/QtConcurrent>

#include "Config.h"
#include "DecodeLimits.h"   // BUG-20261127-02：全量解码的尺寸门限
#include "DisplayFrame.h"
#include "HeifLoader.h"     // HEIC/AVIF：Qt 无插件，缩略图/全量统一走 libheif（BUG-20261129-01）
#include "RawImageLoader.h"
#include "ArchiveStore.h"   // 压缩包内条目：从内存流解码，不落盘（派单 2026-11-18）

namespace {

// #73 修订：全览上屏后「停留多久」才排全分辨率补全。
// 取 1.5 s——低于这个时长基本可判为连翻（一张图停不住 1.5 秒），
// 而正常看图的停留远大于它，放大前通常已经解完。
constexpr int kUpgradeDwellMs = 1500;

// 解码失败分流（派单《格式兼容诊断提示》2026-11-18）：判定只发生在 loader 层。
// 读文件头做魔数白名单比对——命中白名单说明「这是个我们能认的格式，只是数据读不
// 出来」（截断/坏块/I/O），归 Corrupt；认不出来（或根本读不到头）归 Unsupported。
// 注意：这里只读前几十字节，不解码，不动解码路径。
LoadErrorCategory classifyByMagic(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return LoadErrorCategory::Corrupt;   // 打不开＝I/O 层问题，不是格式不认识
    }
    const QByteArray head = f.read(64);
    f.close();
    if (head.size() < 4) {
        return LoadErrorCategory::Corrupt;   // 短得连魔数都没有：当读取失败
    }

    auto at = [&head](int i) { return quint8(head.at(i)); };
    const QString suffix = QFileInfo(path).suffix().toLower();
    const bool png = at(0) == 0x89 && head.mid(1, 3) == "PNG";
    const bool jpg = at(0) == 0xFF && at(1) == 0xD8 && at(2) == 0xFF;
    const bool gif = head.startsWith("GIF8");
    const bool bmp = head.startsWith("BM");
    const bool webp = head.startsWith("RIFF") && head.mid(8, 4) == "WEBP";
    const bool tiff = head.startsWith("II*\0") || head.startsWith("MM\0*");
    const bool heif = head.mid(4, 4) == "ftyp"
                      && (head.mid(8, 4) == "heic" || head.mid(8, 4) == "heix"
                          || head.mid(8, 4) == "hevc" || head.mid(8, 4) == "hevx"
                          || head.mid(8, 4) == "mif1" || head.mid(8, 4) == "msf1"
                          || head.mid(8, 4) == "avif" || head.mid(8, 4) == "avis"
                          || head.mid(8, 4) == "heis" || head.mid(8, 4) == "heim");
    const bool jxl = at(0) == 0xFF && at(1) == 0x0A;          // JXL codestream
    const bool jxlBox = head.mid(4, 4) == "JXL ";             // JXL container
    const bool qoi = head.startsWith("qoif");
    const bool ico = at(0) == 0x00 && at(1) == 0x00 && (at(2) == 0x01 || at(2) == 0x02)
                     && at(3) == 0x00;
    const bool psd = head.startsWith("8BPS");
    const bool dds = head.startsWith("DDS ");
    const bool exr = head.startsWith("v/1\x01");
    const bool hdr = head.startsWith("#?RADIANCE") || head.startsWith("#?RGBE");
    const bool jxr = at(0) == 0x49 && at(1) == 0x49 && at(2) == 0xBC;
    const bool ani = head.startsWith("RIFF") && head.mid(8, 4) == "ACON";
    const bool pcx = at(0) == 0x0A && (suffix == QLatin1String("pcx"));
    const bool sgi = at(0) == 0x01 && at(1) == 0xDA;
    const bool pamPfm = head.startsWith("P7") || head.startsWith("PF") || head.startsWith("Pf");
    const bool ras = at(0) == 0x59 && at(1) == 0xA6 && at(2) == 0x6A && at(3) == 0x95;
    const bool ff = head.startsWith("farbfeld");
    const bool dpx = head.startsWith("SDPX") || head.startsWith("XPDS");
    const bool jp2 = (head.size() >= 12 && head.mid(4, 4) == "jP  ")
                     || (at(0) == 0xFF && at(1) == 0x4F && at(2) == 0xFF && at(3) == 0x51);
    const bool kraOra = head.startsWith("PK\x03\x04")
                        && (suffix == QLatin1String("kra") || suffix == QLatin1String("ora"));
    const bool xwd = (suffix == QLatin1String("xwd") && head.size() >= 8 && at(7) == 7);
    const bool wmfEmf = (suffix == QLatin1String("wmf") || suffix == QLatin1String("emf"))
                        && (head.startsWith("\xD7\xCD\xC6\x9A") || at(0) == 0x01);
    const bool tgaBySuffix = (suffix == QLatin1String("tga"));   // TGA 无固定魔数，按扩展名兜底
    const bool svg = head.contains("<svg") || head.contains("<?xml")
                     || (at(0) == 0x1F && at(1) == 0x8B && suffix == QLatin1String("svgz"));

    const bool known = png || jpg || gif || bmp || webp || tiff || heif || jxl
                       || jxlBox || qoi || ico || psd || dds || exr || hdr || jxr
                       || ani || pcx || sgi || pamPfm || ras || ff || dpx || jp2
                       || kraOra || xwd || wmfEmf || tgaBySuffix || svg;
    return known ? LoadErrorCategory::Corrupt : LoadErrorCategory::Unsupported;
}

// ---- 无压缩 classic TIFF 的 stride 快帧 ----
// Qt 的 tiff 插件谎报支持 ScaledSize，comp=1 的大 TIFF 实际会整图解码：top100 里
// 6200²、18281×10283 这类样本翻页时先卡住再清。这里只读 IFD0 的 StripOffsets，
// 按目标预览尺寸做行抽样（只读被采样的行，O(预览行数 × 行宽) 磁盘量），
// 不解整图、不引入新解码器。只处理 classic / compression=1 / planar=1 /
// 8 或 16bit / 大小端；其余（LZW、分平面、浮点、压缩）返回空交回 QImageReader。
namespace TiffFast {

quint16 rd16(const QByteArray &b, int p, bool le)
{
    if (p < 0 || p + 2 > b.size()) return 0;
    return le ? (quint16(uchar(b.at(p))) | (quint16(uchar(b.at(p + 1))) << 8))
              : (quint16(uchar(b.at(p))) << 8 | quint16(uchar(b.at(p + 1))));
}

quint32 rd32(const QByteArray &b, int p, bool le)
{
    if (p < 0 || p + 4 > b.size()) return 0;
    return le ? (quint32(uchar(b.at(p))) | (quint32(uchar(b.at(p + 1))) << 8)
                 | (quint32(uchar(b.at(p + 2))) << 16) | (quint32(uchar(b.at(p + 3))) << 24))
              : (quint32(uchar(b.at(p))) << 24 | (quint32(uchar(b.at(p + 1))) << 16)
                 | (quint32(uchar(b.at(p + 2))) << 8) | quint32(uchar(b.at(p + 3))));
}

struct Layout
{
    quint32 width = 0;
    quint32 height = 0;
    quint16 compression = 0;
    quint16 photometric = 0;
    quint16 planar = 0;
    quint16 spp = 0;
    quint16 bits = 0;
    quint32 rowsPerStrip = 0;
    QVector<quint64> stripOffsets;
    QVector<quint64> stripCounts;
};

// 取 IFD 条目的数值数组：<=4 字节内联，否则按偏移去文件里读。
bool tagValues(QFile &f, const QByteArray &entry, bool le, QVector<quint32> &vals)
{
    const quint16 type = rd16(entry, 2, le);
    const quint32 count = rd32(entry, 4, le);
    const int unit = (type == 1 || type == 2) ? 1 : (type == 3 ? 2 : (type == 4 ? 4 : 0));
    if (unit == 0 || count == 0 || count > 1000000u)
        return false;
    const qint64 bytes = qint64(unit) * qint64(count);
    QByteArray raw;
    if (bytes <= 4) {
        raw = entry.mid(8, int(bytes));
    } else {
        const quint32 off = rd32(entry, 8, le);
        if (off == 0 || !f.seek(off)) return false;
        raw = f.read(bytes);
        if (raw.size() != bytes) return false;
    }
    vals.clear();
    vals.reserve(int(count));
    for (quint32 i = 0; i < count; ++i) {
        if (type == 1 || type == 2) vals.append(uchar(raw.at(int(i))));
        else if (type == 3) vals.append(rd16(raw, int(i * 2), le));
        else vals.append(rd32(raw, int(i * 4), le));
    }
    return true;
}

bool parse(const QString &path, Layout &L)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray head = f.read(8);
    if (head.size() != 8) return false;
    const bool le = head.startsWith("II");
    if (!le && !head.startsWith("MM")) return false;
    if (rd16(head, 2, le) != 42) return false;
    const quint32 ifdOff = rd32(head, 4, le);
    if (ifdOff < 8 || !f.seek(ifdOff)) return false;

    const QByteArray cntRaw = f.read(2);
    if (cntRaw.size() != 2) return false;
    const quint16 n = rd16(cntRaw, 0, le);
    if (n == 0 || n > 4096) return false;
    const QByteArray entries = f.read(qint64(n) * 12);
    if (entries.size() != qint64(n) * 12) return false;

    QVector<quint32> bits;
    for (quint16 i = 0; i < n; ++i) {
        const QByteArray e = entries.mid(int(i) * 12, 12);
        const quint16 tag = rd16(e, 0, le);
        if (tag != 256 && tag != 257 && tag != 258 && tag != 259 && tag != 262
            && tag != 273 && tag != 277 && tag != 278 && tag != 279 && tag != 284)
            continue;
        QVector<quint32> v;
        if (!tagValues(f, e, le, v)) continue;
        if (v.isEmpty()) continue;
        switch (tag) {
        case 256: L.width = v.first(); break;
        case 257: L.height = v.first(); break;
        case 258: bits = v; break;
        case 259: L.compression = quint16(v.first()); break;
        case 262: L.photometric = quint16(v.first()); break;
        case 273: for (quint32 x : v) L.stripOffsets.append(x); break;
        case 277: L.spp = quint16(v.first()); break;
        case 278: L.rowsPerStrip = v.first(); break;
        case 279: for (quint32 x : v) L.stripCounts.append(x); break;
        case 284: L.planar = quint16(v.first()); break;
        default: break;
        }
        // tagValues 可能移动了文件游标，下一次条目值读取都按自己的偏移 seek。
    }
    if (L.compression != 1 || L.planar != 1) return false;   // 只接无压缩、分块（chunky）
    if (L.width == 0 || L.height == 0 || L.spp < 1 || L.spp > 8) return false;
    if (L.photometric != 1 && L.photometric != 2) return false;  // 灰度 / RGB
    // RGB 至少要 3 个样本/像素：畸形文件 photo=2+spp=1 会让 sample() 的
    // sampleAt(0/1/2) 越过单样本缓冲读出垃圾像素（QByteArray::at 有界不崩）。
    if (L.photometric == 2 && L.spp < 3) return false;
    if (L.rowsPerStrip == 0) return false;
    if (bits.isEmpty()) return false;
    if (bits.size() == 1) bits.fill(bits.first(), L.spp);
    if (bits.size() < L.spp) return false;
    L.bits = quint16(bits.first());
    if (L.bits != 8 && L.bits != 16) return false;
    for (quint32 b : bits) if (quint16(b) != L.bits) return false;
    const quint64 strips = (quint64(L.height) + L.rowsPerStrip - 1) / L.rowsPerStrip;
    if (L.stripOffsets.size() < int(strips) || L.stripCounts.size() < int(strips))
        return false;
    return true;
}

QImage sample(const QString &path, const Layout &L, const QSize &scaled)
{
    if (scaled.width() <= 0 || scaled.height() <= 0) return {};
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    const qint64 fileSize = f.size();
    const bool le = f.read(2) == QByteArray("II");
    const int bytesPerSample = L.bits / 8;
    const qint64 rowBytes = qint64(L.width) * L.spp * bytesPerSample;
    if (rowBytes <= 0 || rowBytes > 16 * 1024 * 1024) return {};

    QImage img(scaled, QImage::Format_RGB32);
    if (img.isNull()) return {};
    QByteArray rowBuf;
    QVector<quint32> srcX(scaled.width());
    for (int i = 0; i < scaled.width(); ++i)
        srcX[i] = quint32((quint64(i) * L.width) / quint64(scaled.width()));

    for (int j = 0; j < scaled.height(); ++j) {
        const quint64 srcY = (quint64(j) * L.height) / quint64(scaled.height());
        const quint64 strip = srcY / L.rowsPerStrip;
        const quint64 inStrip = srcY % L.rowsPerStrip;
        if (strip >= quint64(L.stripOffsets.size())) return {};
        const qint64 off = qint64(L.stripOffsets[int(strip)]) + qint64(inStrip) * rowBytes;
        const qint64 avail = qint64(L.stripCounts[int(strip)]) - qint64(inStrip) * rowBytes;
        if (off < 0 || avail < rowBytes || off + rowBytes > fileSize) return {};
        if (!f.seek(off)) return {};
        rowBuf.resize(int(rowBytes));
        if (f.read(rowBuf.data(), rowBytes) != rowBytes) return {};

        QRgb *line = reinterpret_cast<QRgb *>(img.scanLine(j));
        for (int i = 0; i < scaled.width(); ++i) {
            const qint64 p = qint64(srcX[i]) * L.spp * bytesPerSample;
            if (p < 0 || p + qint64(L.spp) * bytesPerSample > rowBytes) return {};
            auto sampleAt = [&](quint16 c) -> uchar {
                const qint64 q = p + qint64(c) * bytesPerSample;
                if (bytesPerSample == 1) return uchar(rowBuf.at(int(q)));
                const quint16 v = le ? (quint16(uchar(rowBuf.at(int(q))))
                                        | (quint16(uchar(rowBuf.at(int(q + 1)))) << 8))
                                     : (quint16(uchar(rowBuf.at(int(q)))) << 8
                                        | quint16(uchar(rowBuf.at(int(q + 1)))));
                return uchar(v >> 8);   // 16bit 取高 8 位，与 makeImage 的降采样口径一致
            };
            if (L.photometric == 1) {
                const uchar g = sampleAt(0);
                line[i] = qRgb(g, g, g);
            } else {
                line[i] = qRgb(sampleAt(0), sampleAt(1), sampleAt(2));
            }
        }
    }
    return img;
}

} // namespace TiffFast

// D2-1 快帧：按视口尺寸降采样读一帧；后端不支持 / 读回尺寸不符就返回空图，
// 调用方静默退回全量。RAW/PSD/SVG 不走这里（各自 loader 没有廉价降采样路径）。
QImage scaledReaderPreview(const QString &path, const QSize &previewSize)
{
    if (!previewSize.isValid()) {
        return QImage();
    }
    QImageReader fast(path);
    fast.setAutoTransform(true);
    QSize src = fast.size();
    if (!src.isValid() || src.width() <= 0 || src.height() <= 0) {
        return QImage();
    }
    // EXIF 旋转 90/270 时 size() 是转之前的，先转置再按视口适配
    const QImageIOHandler::Transformations t = fast.transformation();
    if (t.testFlag(QImageIOHandler::TransformationRotate90)
        || t.testFlag(QImageIOHandler::TransformationRotate270)) {
        src.transpose();
    }
    const QSize scaled = src.scaled(previewSize, Qt::KeepAspectRatio);
    if (!scaled.isValid() || scaled.width() <= 0 || scaled.height() <= 0
        || scaled == src) {
        return QImage();
    }

    // 无压缩 classic TIFF 走自己的 stride 抽样：Qt 的 tiff 插件对这类文件
    // supportsOption(ScaledSize) 直接返回 false（实测 top100 的 comp=1 样本），
    // 所以这条路径必须放在插件能力检查之前。布局尺寸与 QImageReader 看到的
    // 不一致时（内嵌缩略图 / SubIFD）不接管，交回原路径。
    TiffFast::Layout layout;
    if (TiffFast::parse(path, layout)
        && QSize(int(layout.width), int(layout.height)) == src) {
        const QImage stride = TiffFast::sample(path, layout, scaled);
        if (!stride.isNull())
            return stride;
    }

    // 门限外的图不走进插件预览车道：个别插件（TIFF/BMP）会忽略 ScaledSize
    // 直接整图解码，22000² 1-bit 就能抬到 ~920 MB 峰值（BUG-20261127-02）。
    if (!fast.supportsOption(QImageIOHandler::ScaledSize) || DecodeLimits::exceeds(src)) {
        return QImage();
    }
    fast.setScaledSize(scaled);
    const QImage prev = fast.read();
    // 个别插件谎报支持 ScaledSize：读回尺寸不符就当没有快帧
    return (prev.isNull() || prev.size() != scaled) ? QImage() : prev;
}

// D2-3 L2：转成上屏最省事的格式（无 alpha 用 RGB32、有 alpha 用
// ARGB32_Premultiplied）。只是同一份像素的格式转换，不重新解码。
QImage toDisplayFormat(const QImage &src)
{
    if (src.isNull()) {
        return src;
    }
    if (src.format() == QImage::Format_RGB32
        || src.format() == QImage::Format_ARGB32_Premultiplied) {
        return src;
    }
    return src.hasAlphaChannel()
               ? src.convertToFormat(QImage::Format_ARGB32_Premultiplied)
               : src.convertToFormat(QImage::Format_RGB32);
}

int imageCostBytes(const QImage &img)
{
    return static_cast<int>(qMin<qint64>(img.sizeInBytes(), qint64(INT_MAX)));
}

// S2.5 车道名额 RAII 守卫：随 worker lambda 的捕获析构时自动 release，把「占名额」
// 的生命周期钉在解码任务本身。只在 tryAcquire 成功后构造，禁止复制，避免提前归还。
struct LaneSlot
{
    explicit LaneSlot(DecodeService::Lane lane) : lane(lane) {}
    LaneSlot(const LaneSlot &) = delete;
    ~LaneSlot() { DecodeService::instance().release(lane); }

    DecodeService::Lane lane;
};

// S2.5 在飞内存预留 RAII 守卫：随 worker lambda 析构时 releaseInFlight，保证
// 任何 return 路径（成功/取消/失败）都不漏释放。release 内部有锁，可在 worker 线程调用。
//
// 拷贝/移动一律删除：这个类型只允许「恰好释放一次」。曾经用
// `make_shared<MemoryReserve>(MemoryReserve{n})` 构造——临时对象复制完立刻析构，
// 预留的额度在解码开始前就退回去了，解码结束再退一次（clamp 到 0 会吃掉别的
// 任务的预留）。删掉拷贝构造后这种写法直接编译不过。
struct MemoryReserve
{
    explicit MemoryReserve(qint64 reserved) : bytes(reserved) {}
    MemoryReserve(const MemoryReserve &) = delete;
    MemoryReserve &operator=(const MemoryReserve &) = delete;
    MemoryReserve(MemoryReserve &&) = delete;
    MemoryReserve &operator=(MemoryReserve &&) = delete;
    ~MemoryReserve() { release(); }

    // #77：显式交接。额度从「在飞」变成「缓存字节」时由 GUI 侧调用一次，
    // 之后析构不会二次释放（bytes 归零）。任何提前 return / 结果作废的路径
    // 仍由析构兜底，保证「恰好释放一次」。
    void release()
    {
        if (bytes > 0) {
            DecodeService::instance().ledger().releaseInFlight(bytes);
            bytes = 0;
        }
    }

    qint64 bytes = 0;
};

// TIFF 容器套 RAW（Kodak DCS 等）：Qt 的 tiff 插件会按内容嗅探读出内嵌小缩略图
//（实测 DCS460D=192×128 / DCS560C=156×104）并「成功」返回，全尺寸图永远上不了屏。
// 判定收窄为两阶段：Stage 1 只认 .tif/.tiff + >1MB + 短边<=512（Nikon D800 全幅
// TIFF 短边 2456..4912，普通 TIFF/多页/平铺/巨幅 TIFF 全被挡在外面）；Stage 2
// 用 LibRaw 轻量识别做正验证，必须是相机 RAW 容器且全尺寸 > 预览 1.5× 才为真。
// 实现在 RawImageLoader（LibRaw 的家），两阶段均可被单元测试直接调用。
bool isEmbeddedPreview(const QString &path, const QSize &size)
{
    return isTiffContainerRawPreview(path, size);
}

} // namespace

ImageCache::ImageCache(QObject *parent)
    : QObject(parent)
{
    // loadFailed 的类别参数要在跨线程队列里传（解码线程 → 主线程），先注册元类型
    qRegisterMetaType<LoadErrorCategory>("LoadErrorCategory");
    setFullCacheLimit(Config::instance().cacheSizeMb());   // 原图缓存上限（MB，读配置）
    m_thumbCache.setMaxCost(64 * 1024 * 1024);   // 缩略图缓存上限 ~64MB
    m_thumbDisplay.setMaxCost(64 * 1024 * 1024); // D2-3 L2：上屏格式位图，独立预算
    m_dragCache.setMaxCost(64 * 1024 * 1024);    // 拖动预览（缩放到视口）上限 64MB：24 张目录回拖也要命中
    // S2.5：所有解码线程统一走 DecodeService 的单一共享工作池，不再自建 m_decodePool /
    // m_previewPool / m_dragPool / m_thumbPool。车道配额、前台优先、内存账本都由
    // DecodeService 统一管理（见 DecodeService.h）。
    m_cancelToken = std::make_shared<std::atomic<bool>>(false);
    m_previewSeq = std::make_shared<std::atomic<quint64>>(0);
    // 内存账本淘汰器：在飞预留越水位时由账本回调，只淘汰「非当前显示帧」的全图缓存。
    // QPointer 兜底：owner（本 ImageCache）销毁后直接返回 0，绝不碰悬空 this。
    DecodeService::instance().ledger().setEvictor([guard = QPointer<ImageCache>(this)](qint64 needBytes) -> qint64 {
        if (guard.isNull()) {
            return 0;
        }
        // reserveInFlight 可能来自解码 worker；evictForBudget 触碰 QCache，只能回 GUI 线程。
        if (QThread::currentThread() == guard->thread()) {
            return guard->evictForBudget(needBytes);
        }
        // 跨线程：异步投递淘汰并立即返回 0（本轮不淘汰）。绝不用 BlockingQueuedConnection
        // 同步等 GUI 线程——否则退出时主线程在 waitForDone 等 worker、worker 在等主线程
        // 事件循环，构成死锁。淘汰异步生效后回填账本，下一轮 reserve 再放行。
        QMetaObject::invokeMethod(guard, [guard, needBytes]() {
            if (!guard.isNull()) {
                guard->evictForBudget(needBytes);
            }
        }, Qt::QueuedConnection);
        return 0;
    });
    // 前台清空 + 空闲 250ms 后解冻 Background，重泵被冻结的预读/缩略图。
    auto refill = [this]() {
        startNextPreload();
        startThumbJobs();
    };
    auto &service = DecodeService::instance();
    connect(&service, &DecodeService::backgroundResumed, this, refill);
    connect(&service, &DecodeService::capacityAvailable, this, refill);
}

ImageCache::~ImageCache()
{
    // 先解绑内存账本淘汰器：账本（DecodeService 单例成员）比本对象活得久，evictor
    // lambda 捕获的是本对象 this。不解绑的话，退出时若还有在飞 worker 触发
    // reserveInFlight，会回调到已析构的 this（QPointer 兜底判空只是最后一道防线，
    // 及时解绑既干净也省去每次 reserve 的判空开销）。
    DecodeService::instance().ledger().setEvictor(nullptr);
    // 工作池归 DecodeService 管，这里不逐池 waitForDone；在飞任务的回调用 QPointer
    // 兜底，本对象销毁后直接丢弃，不碰悬空 this（与 ImageProbe 同款思路）。
    // 若销毁时仍处于前台态（在飞解码没走完就析构），必须把全局前台计数还回去，
    // 否则 DecodeService 的 Background 会被永久冻结（m_activeInteractive 泄漏）。
    if (m_foregroundActive) {
        m_foregroundActive = false;
        DecodeService::instance().endInteractive();
    }
}

void ImageCache::setFullCacheLimit(int mb)
{
    // 与 Config::cacheSizeMb() 同一夹取口径（64..4096）：设置页数值框、命令行
    // 与验收探针都走这里，越界值按边界生效，运行态不会出现第三套范围（批次04 #22）。
    m_limitMb = qBound(64, mb, 4096);
    m_fullCache.setMaxCost(qint64(m_limitMb) * 1024 * 1024);
    // #78：setMaxCost 会在内部静默淘汰条目（缩小上限时尤其明显），必须回填，
    // 否则账本停在旧高位、下一次 reserve 误判预算不足。
    syncLedgerCacheBytes();
    probeLog(QStringLiteral("cache_limit mb=%1 used=%2 limit_bytes=%3")
                 .arg(m_limitMb)
                 .arg(m_fullCache.totalCost())
                 .arg(qint64(m_limitMb) * 1024 * 1024));
}

void ImageCache::probeLog(const QString &line) const
{
    if (!qEnvironmentVariableIsSet("SOLEVIEW_IMAGEPROC_PROBE")
        && !qEnvironmentVariableIsSet("QUIKVIEW_IMAGEPROC_PROBE")) {
        return;
    }
    QFile f(QStringLiteral("Temp/imageproc-live-probe.txt"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        return;
    }
    f.write(QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss.zzz"))
                .toUtf8());
    f.write(" ");
    f.write(line.toUtf8());
    f.write("\n");
}

QImage ImageCache::cachedFull(const QString &path) const
{
    return cacheFresh(path) ? *m_fullCache.object(path) : QImage();
}

void ImageCache::removeFullEntry(const QString &path)
{
    m_fullCache.remove(path);
    m_fullMeta.remove(path);
    syncLedgerCacheBytes();   // #78：单条淘汰也要降水位
}

// #78：主帧缓存字节的唯一回填点。集中到一处，避免「清空但忘了回填」再次发生
// （clear()/clearFull() 曾长期漏回填，账本停在旧高位，见 #78）。
void ImageCache::syncLedgerCacheBytes()
{
    DecodeService::instance().ledger().setMainCacheBytes(m_fullCache.totalCost());
}

bool ImageCache::cacheFresh(const QString &path) const
{
    if (!m_fullCache.contains(path)) {
        return false;
    }
    const auto it = m_fullMeta.constFind(path);
    if (it == m_fullMeta.constEnd()) {
        // 无元数据的旧条目：不作沿用，交出去重做（const 方法内不就地删，调用方按需 remove）。
        return false;
    }
    const FrameMeta &meta = it.value();
    // 选项维度：帧是按某档 ICC / tone map 准备的，开关变了旧帧不得复用。
    if (meta.imageIcc != Config::instance().imageIcc()
        || meta.hdrTonemap != Config::instance().hdrTonemap()) {
        return false;
    }
    // 图源内容维度：包内条目不是独立磁盘文件，mtime/size 不参与比对（归档整体新鲜度
    // 由 forgetPath / evictArchive 管）。普通文件比对最后修改时间与字节数，同路径被
    // 外部覆盖后旧帧立即作废。
    if (!ArchiveStore::isEntryPath(path)) {
        // #53：网络路径的 exists/lastModified/size 在 GUI 线程要跑三个 SMB 往返，
        // 掉线时每个都可能卡几十秒；而翻页/删除后前进每次都命中缓存，等于每张都卡。
        // 这里只信缓存里的元数据，文件被删/被换由 forgetPath / evictDirectory 兜底。
        if (PathNormalize::isUncPath(path)) {
            return true;
        }
        const QFileInfo fi(path);
        if (!fi.exists() || fi.lastModified().toSecsSinceEpoch() != meta.mtimeSec
            || fi.size() != meta.sizeBytes) {
            return false;
        }
    }
    return true;
}

void ImageCache::bumpGeneration()
{
    // 先取消旧令牌：在飞任务在下一个检查点直接放弃剩余重活；再换新令牌给
    // 之后提交的任务。代次只决定「结果要不要」，取消标志决定「还要不要继续解」。
    if (m_cancelToken) {
        m_cancelToken->store(true);
    }
    m_cancelToken = std::make_shared<std::atomic<bool>>(false);
    m_generation.fetch_add(1);
    m_fullEmitted.clear();
}

void ImageCache::requestFull(const QString &path, const QSize &previewSize, bool preempt,
                             bool deferFull, bool spreadFill)
{
    // #79 探针：谁在派发全量解码（打开/preempt/升级）。与 decode-task 按时间对齐。
    {
        const QByteArray d = QByteArrayLiteral("preempt=") + QByteArray::number(preempt ? 1 : 0)
                           + QByteArrayLiteral(" defer=") + QByteArray::number(deferFull ? 1 : 0)
                           + QByteArrayLiteral(" force=") + QByteArray::number(m_forceFull.contains(path) ? 1 : 0);
        PerfProbe::mark(PerfProbe::currentSeq(), "req-full", d.constData());
    }
    m_previewSize = previewSize;
    m_lastRequestedPath = path;
    m_previewSeq->fetch_add(1, std::memory_order_acq_rel);
    markForeground();
    // #40：启动预解码结果只在「图源 + 选项」全一致时才收；收下后直接进缓存，
    // 下面的命中路径照常走，不会出现第二次全量解码，也不改变上屏时序。
    if (!cacheFresh(path)) {
        QImage preloaded;
        if (BootPreloader::take(path, &preloaded) && !preloaded.isNull()) {
            insertFull(path, preloaded);
        }
    }
    const bool fresh = !m_forceFull.contains(path) && cacheFresh(path);
    // #67 性能页：只记录真实命中/未命中，供 HUD「缓存状态」行使用。
    PerfProbe::mark(PerfProbe::currentSeq(), fresh ? "cache-hit" : "cache-miss", "");
    if (fresh)
        ++m_hits;
    else {
        ++m_misses;
        if (m_fullCache.contains(path))
            removeFullEntry(path);   // 旧帧（文件覆盖/开关变更）作废重做
    }
    probeLog(QStringLiteral("request file=%1 hit=%2 misses=%3 used=%4")
                 .arg(QFileInfo(path).fileName())
                 .arg(fresh ? 1 : 0)
                 .arg(m_misses)
                 .arg(m_fullCache.totalCost()));
    if (preempt) {
        // 显式跳转：进入新代次。此刻之前提交的所有结果只入缓存、不再上屏。
        bumpGeneration();
    }
    // S2.5 高频连按 Latest-Wins（§4.3）：180ms 内连续 requestFull 或待解队列深度
    // ≥ 2 时，即使不是显式跳转也按「最新目标优先」处理——推进代次、作废旧在飞
    // 结果、清掉中间未开始帧，保证手停在哪张就秒出哪张，旧帧不串入。
    // spreadFill（双页补拼）不参与：第一页刚落地立刻补拼第二页会被误判成高频连按，
    // 误 bumpGeneration 清队把补拼帧杀掉。
    if (!preempt && !spreadFill) {
        const bool highFreq = DecodeService::instance().registerRequest();
        if (highFreq || m_queue.size() >= 2) {
            bumpGeneration();
            m_queue.clear();
            m_deferredFull.clear();
        }
    }
    // 「不打开 RAW 图片文件」= 请求这一层就拒：缓存里有（预读早就解过的）也必须
    // 拿掉，否则从邻居预读切过去会直接命中缓存、绕开下面所有解码守卫，开关看着像
    // 没生效。这里只拦 RAW，JPEG/PNG 等照旧；与解码线程里的那道守卫同一口径。
    if (isRawFilePath(path) && Config::instance().noRawLoad()) {
        removeFullEntry(path);
        if (path == m_preloadPath) {
            m_preloadPath.clear();
            m_preloadPromote = false;
        }
        QMetaObject::invokeMethod(this, [this, path]() {
            emit loadFailed(path,
                            QCoreApplication::translate("ImageCache", "无法解码"),
                            LoadErrorCategory::None);
        }, Qt::QueuedConnection);
        unmarkIfIdle();   // 同步拒绝：不产生后台前台解码，别把 Background 冻住
        return;
    }
    if (path == m_preloadPath) {
        // 预读正在解这一页：升级为「要上屏」，解完直接按序发出，不另起任务
        // （否则同一页两个解码，先到的可能是后一页，画面会回跳）
        m_preloadPromote = true;
        m_preloadGeneration = m_generation.load();   // 认领为当前代次，结果可上屏
        startPreviewDecode(path, previewSize, m_generation.load(), m_cancelToken);
        return;
    }
    if (path == m_dragInFlight) {
        // 拖动预览正在解这一页：解完按「快帧」上屏，全图仍照常排进 FIFO
        m_dragPromote = true;
    }
    // 有真实请求介入：拖动预览不再抢屏（旧落点的在飞结果只进缓存）
    m_dragMuted = true;
    m_dragPending.clear();
    // 当前代次正在解同一张才复用在飞结果；旧代次的同路径必须重新提交，
    // 否则它解完会被代次检查拦下，画面永远等不到。
    if (m_fullInFlight.contains(path) && m_fullInFlight.value(path) == m_generation.load()) {
        return;   // 正在解
    }
    if (m_queue.contains(path)) {
        // 已在队列：若这次是显式跳转，把它的优先级提上来（后到的跳转是用户最新意图）。
        if (preempt) {
            m_queue.remove(path);
            m_queue.push(path, true, ++m_queueOrder);
        }
        return;
    }
    // S1.5 视口档顺序翻页：最新目标永远优先。若前一张全量/预读还在跑，或待解队列里
    // 已有积压，立即清队并推进代次作废旧全图任务——否则 previewSafe 会变 false，
    // 后续所有图被迫退回全量队列并触发 8 张 FIFO 惯性补播，停手后仍在加载旧图。
    if (deferFull) {
        m_queue.clear();
        m_deferredFull.clear();
        if (hasCurrentGenWork()) {
            bumpGeneration();
        }
    }
    const bool busy = hasCurrentGenWork() || !m_queue.isEmpty();
    if (fresh && !busy) {
        // 空闲时缓存命中直接上屏；忙时也必须排队，否则会插队破坏
        // 「emit 顺序 == requestFull 调用顺序」
        m_fullEmitted.insert(path);
        const QImage cached = *m_fullCache.object(path);
        emit fullReady(path, cached, false);
        scheduleUpgradeIfOverview(path, cached);
        unmarkIfIdle();   // 同步命中：无后台解码，立即解除前台冻结
        return;
    }
    bool previewStarted = false;
    if (!fresh && !m_retestPaths.contains(path)) {   // #67 测速不生成预览帧
        // D2-1：全量之前先让预览快车道出一张降采样帧。预览只写自己的在飞集合，
        // 不占全量队列；全量先到也没关系，finishPreview 会按 m_fullEmitted 丢弃。
        // 顺序翻页（不换代次）时，只有队列与在飞都空才允许抢跑：否则上一页的
        // 全量/下一页的预览到达顺序可能颠倒，画面会来回跳。显式跳转已换代次，
        // 旧结果全部作废，可以立刻发预览。
        const bool previewSafe = preempt || (m_queue.isEmpty() && !hasCurrentGenWork());
        if (previewSafe) {
            previewStarted = startPreviewDecode(path, previewSize, m_generation.load(),
                                               m_cancelToken);
        }
    }
    // S1.5 视口档：顺序翻页只要预览帧，不排全量（每张 17MP 全解是 P90 的主因）。
    // 全量在 MainWindow 停手 250ms / 切 100% / 裁剪时再请求（deferFull=false）。
    m_deferredFull.remove(path);
    if (deferFull && !fresh && previewStarted
        && Config::instance().decodeViewportScaled() && previewSize.isValid()) {
        m_deferredFull.insert(path);
        return;
    }
    m_queue.push(path, preempt, ++m_queueOrder);
    // 只要没有「当前代次」的工作在跑就立刻启动。旧代次在飞不阻塞新目标：
    // 它的结果会被代次检查丢弃，新目标与它并行解码（池上限 2 保证不失控）。
    if (!hasCurrentGenWork()) {
        startNext();
    }
}

void ImageCache::insertFull(const QString &path, const QImage &img)
{
    // 缓存成本按字节计，QCache 才会真的按容量 LRU 淘汰
    // （此前 insert 不传成本=每条记 1，512MB 上限形同虚设）
    m_fullCache.insert(path, new QImage(img),
                       static_cast<int>(qMin<qint64>(img.sizeInBytes(), qint64(INT_MAX))));
    // P0-d：记录该就绪帧生成时的图源新鲜度与选项快照，供命中时校验防错帧。
    FrameMeta meta;
    meta.imageIcc = Config::instance().imageIcc();
    meta.hdrTonemap = Config::instance().hdrTonemap();
    if (!ArchiveStore::isEntryPath(path)) {
        // #53：UNC 路径的 lastModified/size 是两次 SMB 往返，掉线时会把 GUI 线程
        // 按在超时里。UNC 帧不记录图源新鲜度（cacheFresh 对 UNC 同样不比对），
        // 文件被删/被换由 forgetPath / evictDirectory 兜底。
        if (!PathNormalize::isUncPath(path)) {
            const QFileInfo fi(path);
            meta.mtimeSec = fi.lastModified().toSecsSinceEpoch();
            meta.sizeBytes = fi.size();
        }
    }
    m_fullMeta.insert(path, meta);
    // S2.5 内存账本：主帧缓存实际占用回填账本（供 overBudget / 淘汰决策）。
    syncLedgerCacheBytes();
    probeLog(QStringLiteral("cache_insert file=%1 bytes=%2 used=%3 limit_mb=%4")
                 .arg(QFileInfo(path).fileName())
                 .arg(img.sizeInBytes())
                 .arg(m_fullCache.totalCost())
                 .arg(m_limitMb));;
}

void ImageCache::preload(const QString &path)
{
    // #78：预读关闭时不要在入口饿入队。否则队列永久非空 → isIdle() 恒 false、
    // 主窗口的 300ms 空转轮询一直跑（预读被门挡住却没人取队）。
    if (DecodeService::instance().ledger().limits().lookahead <= 0) {
        return;
    }
    if (path.isEmpty() || cacheFresh(path) || m_queue.contains(path)
        || m_fullInFlight.contains(path) || path == m_preloadPath
        || m_preloadQueue.contains(path)) {
        probeLog(QStringLiteral("preload_skip file=%1 reason=hit_or_pending")
                     .arg(QFileInfo(path).fileName()));
        return;
    }
    probeLog(QStringLiteral("preload_req file=%1").arg(QFileInfo(path).fileName()));
    m_preloadQueue.append(path);
    startNextPreload();
}

void ImageCache::startNextPreload()
{
    if (!m_preloadPath.isEmpty() || m_preloadQueue.isEmpty()) {
        return;
    }
    if (!m_queue.isEmpty() || !m_fullInFlight.isEmpty()) {
        return;   // 用户请求优先，预读等空闲
    }
    // #78：lookahead 之前是死字段（只有 limitsFor 写入、无人读）。现在它是真正的
    // 开关：<=0 表示关闭后台预读，供 A7 取证（测「整图重解次数」时必须排除预读
    // 干扰）与 #77 的「预算内限量预读」使用。并发上限仍由 m_preloadPath 单飞行位
    // 决定，这里只做「是否允许预读」的门。
    if (DecodeService::instance().ledger().limits().lookahead <= 0) {
        return;
    }
    // S2.5 前台优先 + Background 车道配额：前台活跃（frozen）或名额已满时不派发，
    // 预读留在 m_preloadQueue，等 backgroundResumed / 下一轮空闲重泵。
    if (!DecodeService::instance().tryAcquire(DecodeService::Lane::Background)) {
        return;
    }
    const QString path = m_preloadQueue.takeFirst();
    m_preloadPath = path;
    m_preloadGeneration = m_generation.load();
    ++m_preloadStarts;
    probeLog(QStringLiteral("preload_start file=%1 starts=%2")
                 .arg(QFileInfo(path).fileName())
                 .arg(m_preloadStarts));
    const float hdrEv = m_hdrEv;
    const quint64 exposureGeneration = m_hdrExposureGeneration;
    auto slot = std::make_shared<LaneSlot>(DecodeService::Lane::Background);
    QtConcurrent::run(DecodeService::instance().pool(), [this, guard = QPointer<ImageCache>(this), path, exposureGeneration, slot]() {
        QImage img;
        // #77：预读必须先在账本里占额度，否则解码期间的像素缓冲对账本完全不可见
        // （inFlightBytes 不抬、overBudget 判不出、inFlightHeadroom 虚高）。
        std::shared_ptr<MemoryReserve> memGuard;
        // #77：估算不出来的分支一律不预读。归档条目要「解压到内存再解码」（压缩
        // 条目 + 解压缓冲 + 位图三份同时在内存）、PSD 是整图 composite、HDR/EXR
        // 每像素 ≥8 字节，三者都拿不到可靠估算；宁可少预读一张，也不在账外分配。
        // SVG（必须按视口栅格化，预读尺寸会出糊图）与 HEIF（libheif 只有整图
        // 解码、ICC 未应用会闪偏色）本来就不预读，这里统一记 reason 便于对账。
        if (ArchiveStore::isEntryPath(path) || PsdLoader::isPsdPath(path)
            || SvgLoader::isSvgPath(path) || isHeifPath(path)
            || ExtraImageLoader::isExtraPath(path)) {
            probeLog(QStringLiteral("preload_skip file=%1 reason=unestimable ext=%2")
                         .arg(QFileInfo(path).fileName())
                         .arg(QFileInfo(path).suffix().toLower()));
        } else {
            QImageReader reader(path);
            reader.setAutoTransform(true);
            // 门限外的图不预读：预读也只是白白申请一块几十 GB 的内存，真正打开时
            // 会按 TooLarge 明确拒绝（BUG-20261127-02）。
            // 超大图（>64MP）也不预读：120MP TIFF 整解一次约 480MB→峰值近 1GB
            // （S0「拒开图 917MB」的真正来源是它作为邻居被预读，不是拒开本身）。
            const QSize preloadSize = reader.size();
            constexpr quint64 kPreloadMaxPixels = 64000000ULL;
            if (preloadSize.isValid() && preloadSize.width() > 0 && preloadSize.height() > 0
                && !DecodeLimits::exceeds(preloadSize)
                && quint64(preloadSize.width()) * quint64(preloadSize.height())
                       <= kPreloadMaxPixels) {
                const qint64 estBytes =
                    qint64(preloadSize.width()) * preloadSize.height() * 4;
                if (DecodeService::instance().ledger().reserveInFlight(estBytes)) {
                    memGuard = std::make_shared<MemoryReserve>(estBytes);
                    img = reader.read();
                } else {
                    // 放不下就跳过这张，绝不降级成前台阻塞、也不打穿水位。
                    probeLog(QStringLiteral("preload_skip file=%1 reason=budget est_mb=%2")
                                 .arg(QFileInfo(path).fileName())
                                 .arg(estBytes / double(1024 * 1024), 0, 'f', 0));
                }
            } else {
                probeLog(QStringLiteral("preload_skip file=%1 reason=oversize")
                             .arg(QFileInfo(path).fileName()));
            }
        }
        QMetaObject::invokeMethod(guard, [this, path, img, exposureGeneration, memGuard]() {
            if (m_preloadPath != path || exposureGeneration != m_hdrExposureGeneration) {
                return;   // clearFull() 已作废这轮预读
            }
            m_preloadPath.clear();
            const bool promote = m_preloadPromote;
            m_preloadPromote = false;
            if (!img.isNull()) {
                insertFull(path, img);
                // #77：入缓存后把「在飞额度」交接掉，只释放一次。放在 insertFull
                // 之后是刻意的：宁可短时间内 cache+inflight 双计（会让并发解码
                // 偏保守），也不要先释放再入缓存造成瞬时低水位、放大并发峰值。
                if (memGuard) {
                    memGuard->release();
                }
                if (promote) {
                    m_fullEmitted.insert(path);
                    emit fullReady(path, img, false);
                }
            }
            // 用户排队的解码优先，其次下一张预读
            if (!m_queue.isEmpty()) {
                startNext();
            } else {
                startNextPreload();
            }
            unmarkIfIdle();
        }, Qt::QueuedConnection);
    });
}

bool ImageCache::isIdle() const
{
    return m_queue.isEmpty() && m_fullInFlight.isEmpty() && m_preloadQueue.isEmpty()
        && m_preloadPath.isEmpty();
}

bool ImageCache::isFullPending(const QString &path) const
{
    // 预读升级路径也要算：requestFull 命中 m_preloadPath 时直接置 promote 返回，
    // 不进队列，仅看队列/在飞会漏判「仍在等待」。
    return m_queue.contains(path) || m_fullInFlight.contains(path)
           || m_preloadPath == path;
}

// 拖动滑杆的跟手预览：把「当前落点」记成最新意图，实际解码交给 startDragDecode()
// 串行做（同一时刻至多 1 个）。落点变来变去时，旧结果只进缓存不上屏。
void ImageCache::requestDragPreview(const QString &path, const QSize &size)
{
    if (path.isEmpty()) {
        return;
    }
    markForeground();
    m_dragMuted = false;   // 又回到拖动：重新允许上屏
    m_dragSize = size;
    // 全图缓存优先（拖动方向已经走过的那张站住就用它，0ms），其次拖动预览缓存
    if (cacheFresh(path)) {
        m_dragPending.clear();
        unmarkIfIdle();   // 同步命中：无后台解码，别把 Background 车道冻住
        emit dragPreviewReady(path, *m_fullCache.object(path));
        return;
    }
    if (m_dragCache.contains(path)) {
        m_dragPending.clear();
        unmarkIfIdle();   // 同步命中：无后台解码，别把 Background 车道冻住
        emit dragPreviewReady(path, *m_dragCache.object(path));
        return;
    }
    m_dragPending = path;
    startDragDecode();
}

void ImageCache::startDragDecode()
{
    if (m_dragPending.isEmpty() || !m_dragInFlight.isEmpty()) {
        return;   // 单飞：在飞的那个解完再看最新落点
    }
    const QString path = m_dragPending;
    const QSize size = m_dragSize;
    m_dragPending.clear();
    m_dragInFlight = path;
    const float hdrEv = m_hdrEv;
    const quint64 exposureGeneration = m_hdrExposureGeneration;
    // 拖动跟手预览是前台交互（用户正拖滑杆），走 InteractiveFast 车道。
    DecodeService::instance().submit(DecodeService::Lane::InteractiveFast,
                      [this, guard = QPointer<ImageCache>(this), path, size, hdrEv, exposureGeneration]() {
        QImage img;
        if (ArchiveStore::isEntryPath(path)) {
            QString ignored;
            img = ArchiveStore::decode(path, size, &ignored);
        } else if (SvgLoader::isSvgPath(path)) {
            // 拖动跟手预览：按视口盒缩到不大于目标（矢量只缩不放）
            QString ignored;
            img = SvgLoader::render(path, size, false, &ignored);
        } else if (ExtraImageLoader::isExtraPath(path)) {
            QString ignored;
            img = ExtraImageLoader::load(path, size, &ignored, nullptr, false, hdrEv);
            if (!img.isNull() && size.isValid()
                && (img.width() > size.width() || img.height() > size.height())) {
                img = img.scaled(size, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            }
        } else if (isHeifPath(path)) {
            // 拖动跟手：libheif 没有「按比例解一帧」的廉价路径，只能整图解码再缩。
            // 12MP 约 100ms，与拖动节流同量级；放着不解会让拖动滑杆上出现空洞。
            QString ignored;
            img = loadHeifImage(path, &ignored, false);
            if (!img.isNull() && size.isValid()
                && (img.width() > size.width() || img.height() > size.height())) {
                img = img.scaled(size, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            }
        } else {
            QImageReader reader(path);
            reader.setAutoTransform(true);
            const QSize src = reader.size();
            // 门限外的图不给拖动跟手预览：多数插件（TIFF/BMP）会忽略 setScaledSize
            // 改成整图解，等于用几十 GB 换一帧模糊图（BUG-20261127-02）。
            if (DecodeLimits::exceeds(src)) {
                img = QImage();
            } else if (size.isValid() && src.isValid() && src.width() > 0 && src.height() > 0) {
                QSize scaled = src;
                scaled.scale(size, Qt::KeepAspectRatio);
                if (scaled.width() > 0 && scaled.height() > 0) {
                    reader.setScaledSize(scaled);
                }
            }
            if (reader.canRead()) {
                img = reader.read();
            }
        }
        QMetaObject::invokeMethod(guard, [this, path, img, exposureGeneration]() {
            if (m_dragInFlight != path || exposureGeneration != m_hdrExposureGeneration) {
                return;   // clearFull() 已作废这轮
            }
            m_dragInFlight.clear();
            const bool promote = m_dragPromote;
            // 拖动中解完的每一张都按序发出（解码串行，顺序天然与拖动方向一致）——
            // 若按「落点已变就丢」处理，60ms 节流 + 70ms 解码会永远丢，又只剩最后一张。
            // 只有真实请求介入（松手跳转/连按）后 m_dragMuted 才置真，那时才只入缓存。
            const bool muted = m_dragMuted;
            m_dragPromote = false;
            if (!img.isNull()) {
                m_dragCache.insert(path, new QImage(img),
                                   static_cast<int>(qMin<qint64>(img.sizeInBytes(), qint64(INT_MAX))));
                if (promote && !cacheFresh(path)) {
                    // 落点被真要：这张缩放图正好当快帧顶住，全图随后覆盖
                    emit fullReady(path, img, true);
                } else if (!promote && !muted) {
                    emit dragPreviewReady(path, img);
                }
            }
            startDragDecode();   // 落点又变了就接着解最新那张
            unmarkIfIdle();
        }, Qt::QueuedConnection);
    });
}

void ImageCache::startNext()
{
    while (!m_queue.isEmpty() && !hasCurrentGenWork()) {
        const QString path = m_queue.takeNext();
        if (!m_forceFull.contains(path) && cacheFresh(path)) {
            // 排队期间被缓存命中（如先前的解码完成入缓存）：按序直接上屏
            m_fullEmitted.insert(path);
            emit fullReady(path, *m_fullCache.object(path), false);
            continue;
        }
        PerfProbe::mark(PerfProbe::currentSeq(), "decode-start", "");
        startFullDecode(path, m_previewSize, m_generation.load());
        return;
    }
}

// 「当前代次是否还有活」：旧代次的在飞任务不算，它们的输出已注定被丢弃。
// 单飞语义只对同代次成立——连按（同代）仍然逐张排队，跳转（换代）允许并行。
bool ImageCache::hasCurrentGenWork() const
{
    for (auto it = m_fullInFlight.constBegin(); it != m_fullInFlight.constEnd(); ++it) {
        if (it.value() == m_generation.load()) {
            return true;
        }
    }
    return !m_preloadPath.isEmpty() && m_preloadGeneration == m_generation.load();
}

// S2.5：是否需要用户等待的前台解码工作。前台活跃期间 Background 车道冻结。
bool ImageCache::foregroundWork() const
{
    if (!m_queue.isEmpty() || !m_fullInFlight.isEmpty()) {
        return true;
    }
    if (!m_previewInFlight.isEmpty()) {
        return true;
    }
    if (!m_dragInFlight.isEmpty() || !m_dragPending.isEmpty()) {
        return true;
    }
    // 预读只有被升级成「要上屏」才算前台；纯预读是后台，不冻结。
    return !m_preloadPath.isEmpty() && m_preloadPromote;
}

void ImageCache::markForeground()
{
    if (!m_foregroundActive) {
        m_foregroundActive = true;
        DecodeService::instance().beginInteractive();
    }
}

void ImageCache::unmarkIfIdle()
{
    if (m_foregroundActive && !foregroundWork()) {
        m_foregroundActive = false;
        DecodeService::instance().endInteractive();
    }
}

// S2.5 内存账本淘汰器：按 QCache 的插入序（近似 LRU，QCache 内部就是按最近使用
// 排序）淘汰「非当前显示帧」的全图条目，腾出 needBytes。只允许 GUI 线程调用。
qint64 ImageCache::evictForBudget(qint64 needBytes)
{
    if (needBytes <= 0) {
        return 0;
    }
    qint64 freed = 0;
    const QList<QString> keys = m_fullCache.keys();
    for (const QString &key : keys) {
        if (freed >= needBytes) {
            break;
        }
        // 绝不淘汰当前显示帧：它是用户正在看的这张。
        if (!m_lastRequestedPath.isEmpty() && key == m_lastRequestedPath) {
            continue;
        }
        const QImage *img = m_fullCache.object(key);
        const qint64 bytes = img ? img->sizeInBytes() : 0;
        removeFullEntry(key);
        freed += bytes;
    }
    if (freed > 0) {
        syncLedgerCacheBytes();
        probeLog(QStringLiteral("budget_evict freed=%1 used=%2")
                     .arg(freed).arg(m_fullCache.totalCost()));
    }
    return freed;
}

bool ImageCache::startPreviewDecode(const QString &path, const QSize &previewSize,
                                    quint64 generation,
                                    const std::shared_ptr<std::atomic<bool>> &cancel)
{
    if (path.isEmpty() || !previewSize.isValid() || !cancel) {
        return false;
    }
    // 提交时在 GUI 线程读一次配置（跨线程读 QSettings 不安全），与全量车道同口径。
    const bool previewLive = m_previewLiveKnown.load();
    const bool previewOn = previewLive ? m_previewLiveOn.load()
                                       : Config::instance().previewMode();
    if (!previewOn) {
        return false;
    }
    // #73：能走全览降采样的大图，全量车道已经是一次低成本读取（3.3 s / 十几 MB），
    // 预览车道再解一遍只会互相抢 CPU（实测同一张 152 MB PNG 并行解，两条路各慢到
    // 6.2 s）。这里直接放弃预览，把这张图完全交给全量车道。
    if (RegionProvider::supportsOverview(path)) {
        // #53：UNC 上这次头探测是 GUI 线程的 SMB 读（QImageReader::size 会 open）。
        // 网络 PNG 直接放弃预览车道：大图预览会再读一遍网络，双读比省下的首帧更亏。
        if (PathNormalize::isUncPath(path)) {
            return false;
        }
        QImageReader probe(path);
        if (RegionProvider::wantsOverview(probe.size(), previewSize)) {
            return false;
        }
    }
    const bool noRaw = Config::instance().noRawLoad();
    const bool rawThumb = Config::instance().rawThumbnail();
    if (isRawFilePath(path) && (noRaw || !rawThumb)) {
        return false;
    }
    // 同一代次内去重；旧代次的在飞条目允许被新代次覆盖（A→B→A 快速回跳）。
    if (m_previewInFlight.value(path, 0) == generation) {
        return true;   // 同代次已有预览在飞：调用方可以安全地只等它
    }
    m_previewInFlight.insert(path, generation);
    const quint64 previewSeq = m_previewSeq->load(std::memory_order_acquire);

    // 预览快车道走 InteractiveFast 车道（轻活、专接普通图与快帧，不被大图堵死）。
    const auto previewSeqPtr = m_previewSeq;   // shared_ptr 副本，worker 跨线程读不碰 this
    DecodeService::instance().submit(DecodeService::Lane::InteractiveFast,
                      [this, guard = QPointer<ImageCache>(this), path, previewSize, generation,
                       previewSeq, cancel, rawThumb, previewSeqPtr]() {
        // 取消/换代检测：cancel 在换代时被置真，previewSeq 落后表示又有新 requestFull。
        // 不读 this 的 m_generation/m_previewSeq——那些是 owner 成员，退出时 worker
        // 若还在跑会悬空。
        const auto stale = [previewSeq, cancel, previewSeqPtr]() {
            return cancel->load()
                || previewSeq != previewSeqPtr->load(std::memory_order_acquire);
        };
        QImage img;
        if (ArchiveStore::isEntryPath(path)) {
            if (!stale()) {
                QString ignored;
                img = ArchiveStore::decode(path, previewSize, &ignored);
            }
        } else if (PsdLoader::isPsdPath(path) || SvgLoader::isSvgPath(path)) {
            // PSD/SVG 没有「按比例读一帧」的廉价路径：全量车道本身就是一次
            // 合成/栅格化，再解一遍预览只会翻倍耗时。
        } else if (ExtraImageLoader::isExtraPath(path)) {
            if (!stale()) {
                img = scaledReaderPreview(path, previewSize);
            }
        } else if (isRawFilePath(path)) {
            // RAW 内嵌缩略图通常几十毫秒：先顶住首屏，全尺寸在重车道继续解。
            if (!stale() && rawThumb) {
                img = loadRawThumbnail(path);
            }
        } else if (!stale()) {
            img = scaledReaderPreview(path, previewSize);
        }
        // 取消后也回主线程清在飞标记；img 为空时 finishPreview 只做清理。
        // 回主线程用 guard 判活（owner 销毁后不投递），functor 捕获 this（执行时存活）。
        QMetaObject::invokeMethod(guard, [this, path, img, generation]() {
            finishPreview(path, img, generation);
        }, Qt::QueuedConnection);
    });
    return true;
}

void ImageCache::finishPreview(const QString &path, const QImage &img, quint64 generation)
{
    if (m_previewInFlight.value(path, 0) == generation) {
        m_previewInFlight.remove(path);
    }
    unmarkIfIdle();
    if (generation != m_generation.load()) {
        return;
    }
    if (img.isNull()) {
        // S1.5：视口档预览失败（插件不支持 ScaledSize / 解码失败）→ 立刻退回全量，
        // 否则 deferFull 会让画面一直空着。只在仍是当前目标时退。
        if (m_deferredFull.remove(path) > 0 && path == m_lastRequestedPath) {
            requestFull(path, m_previewSize, false, false);
        }
        return;
    }
    // 顺序翻页不换代次：只允许「最新目标」的预览落屏，旧页预览晚到不能盖回去。
    if (path != m_lastRequestedPath) {
        return;
    }
    if (m_fullEmitted.contains(path) || cacheFresh(path)) {
        return;
    }
    emit previewReady(path, img);
}

void ImageCache::setPreviewModeLive(bool known, bool on)
{
    // 主线程写入、解码线程读取：只改两个原子量，不碰队列与缓存。
    m_previewLiveKnown.store(known);
    m_previewLiveOn.store(on);
}

void ImageCache::startFullDecode(const QString &path, const QSize &previewSize,
                                 quint64 generation, bool evictRetried)
{
    // 本车道只解全量；预览快帧由独立预览池先发（D2-1），这里不再重复解一遍。
    // S0：序号必须在 GUI 线程入口捕获一次带进 worker。连翻时 worker 里再读
    // currentSeq() 会拿到后一张的号，CSV 里各阶段就会串到别的图上。
    const int seq = PerfProbe::currentSeq();
    const bool noRaw = Config::instance().noRawLoad();
    const bool hdrTonemap = Config::instance().hdrTonemap();
    const auto cancel = m_cancelToken;
    // P0-a：ICC→sRGB / HDR tone map 随解码在后台线程完成，产出显示就绪帧。
    // 选项在提交任务的 GUI 线程取一次快照带入 worker，worker 不读 QSettings。
    const bool imageIcc = Config::instance().imageIcc();
    const float hdrEv = m_hdrEv;
    // #73：补全分辨率请求必须绕开全览分支，否则又解出一张降采样图，永远补不上。
    // 标志在这里消费（GUI 线程），取值捕获进 worker，worker 不再读集合。
    const bool forceFull = m_forceFull.remove(path);
    m_fullInFlight.insert(path, generation);
    // 全量解码走 Heavy 车道（RAW/EXR/大图/普通全量统一入重车道，受
    // qBound(1, cores/2, 4) 名额约束，防止多张超大图同时撑爆内存）。
    DecodeService::instance().submit(DecodeService::Lane::Heavy, [this, guard = QPointer<ImageCache>(this), path, previewSize, generation, noRaw,
                                      hdrTonemap, imageIcc, hdrEv, cancel, seq, evictRetried,
                                      forceFull]() {
        // #79 探针：给本次解码一个任务号，账本行与 perf 行都带上，用于判断
        // 「同一张图被派发两次」还是「存在第二条未预留的解码路径」。
        static std::atomic<quint64> s_taskSeq{0};
        const quint64 taskId = s_taskSeq.fetch_add(1, std::memory_order_relaxed) + 1;
        MemoryBudgetLedger::setThreadTaskTag(taskId);
        {
            const QByteArray taskDetail =
                QByteArrayLiteral("task=") + QByteArray::number(qulonglong(taskId));
            PerfProbe::mark(seq, "decode-task", taskDetail.constData());
        }
        // 后台帧准备：与基线主线程旧路径同一操作、同一顺序（先 toneMap 再 ICC→sRGB）。
        const DisplayFrame::PrepareOptions frameOpt{imageIcc, hdrTonemap};
        auto prepareFrame = [&frameOpt, &path, seq](const QImage &im) {
            return DisplayFrame::prepare(path, im, frameOpt, seq);
        };
        // D1-5 / D2-2：取消令牌检测。令牌在换代时立刻置真，worker 在进入每一道重活
        // 之前先看它：已被作废的任务不再继续解码与后处理，结果回主线程由
        // finishFullDecode 按 stale 静默丢弃（不上屏、不发 loadFailed）。
        // 只读捕获的 cancel（shared_ptr），不读 this 的 m_generation——owner 析构后
        // 在飞 worker 若还在读成员会悬空。
        const auto stillCurrent = [cancel]() {
            return !cancel->load();
        };
        // 回主线程一律用 guard 判活（owner 析构后 invokeMethod 不投递、Qt 连同事件
        // 一起丢弃），functor 仍捕获 this——它只在「this 确定存活」时执行。
        const auto abandon = [this, guard, path, generation, seq]() {
            QMetaObject::invokeMethod(guard, [this, path, generation, seq]() {
                PerfProbe::mark(seq, "decode-full", "abandoned");
                finishFullDecode(path, QImage(), generation, QString(),
                                 LoadErrorCategory::None);
            }, Qt::QueuedConnection);
        };
        if (!stillCurrent()) {
            abandon();
            return;
        }
        // 包内条目（.zip/.cbz 里的文件）：解压进内存 → QImageReader 从内存流解码。
        // 解码完的字节即弃，全程不落盘（派单 §二.3 / §四.5 的内存峰值就落在这两条）。
        // BMP 已知残留（BUG-20261127-03 选 A）：Qt BMP 插件在 20000² 及以上连
        // 文件头都不认，reader.size() 返回 -1×-1，会落到「文件损坏」文案。这里自己
        // 读 BITMAPINFOHEADER 判尺寸：超限就报「图片过大」，不去解码。
        // S0：探测只做一次。旧代码在下面内层又写了一次
        //   const QSize probeSize = QImageReader(path).size();
        // 把这里 BMP 手工读到的尺寸遮蔽掉，超大 BMP 因此绕过 estimateMemory 预检，
        // 白做一次头部探测还可能把「图片过大」误判成「文件损坏」。
        QSize probeSize;
        {
            QImageReader probeReader(path);
            probeSize = probeReader.size();
        }
        if (!probeSize.isValid()) {
            const QString suffix = QFileInfo(path).suffix().toLower();
            if (suffix == QLatin1String("bmp") || suffix == QLatin1String("dib")) {
                QFile bmp(path);
                if (bmp.open(QIODevice::ReadOnly)) {
                    const QByteArray head = bmp.read(54);
                    if (head.size() >= 30 && head.startsWith("BM")) {
                        auto i32 = [&head](int at) {
                            return qint32(quint32(quint8(head.at(at)))
                                          | (quint32(quint8(head.at(at + 1))) << 8)
                                          | (quint32(quint8(head.at(at + 2))) << 16)
                                          | (quint32(quint8(head.at(at + 3))) << 24));
                        };
                        const qint32 bw = i32(18);
                        const qint32 bh = i32(22);
                        if (bw > 0 && bh != 0) {
                            probeSize = QSize(bw, qAbs(bh));
                        }
                    }
                }
            }
        }
        // 探测段（含 BMP 手工读头）到此结束；detail 记下探测尺寸，便于基线核对。
        {
            const QByteArray probeDetail =
                probeSize.isValid()
                    ? QStringLiteral("%1x%2").arg(probeSize.width()).arg(probeSize.height()).toUtf8()
                    : QByteArrayLiteral("invalid");
            PerfProbe::mark(seq, "probe-done", probeDetail.constData());
        }
        // GB 级大图「不卡死」兜底：解码前按可用物理内存预检。Windows 允许超量提交，
        // 申请成功后会疯狂换页把界面冻住——放不下就直接失败，绝不去申请。
        // 预检必须使用上面这一次探测到的尺寸（含 BMP 手工头），不得重新探测覆盖。
        if (probeSize.isValid() && DecodeLimits::exceeds(probeSize)) {
            // BMP 探到的尺寸若已超门限，直接走 TooLarge（文案由 UI 统一给），不去解码。
            QMetaObject::invokeMethod(guard, [this, path, generation, seq]() {
                PerfProbe::mark(seq, "decode-full", "too-large");
                finishFullDecode(path, QImage(), generation, QString(),
                                 LoadErrorCategory::TooLarge);
            }, Qt::QueuedConnection);
            return;
        }
        // #78：boot-reuse 必须在「物理内存预检」与「在飞预留」**之前**。
        // 它命中时 worker 零解码（图已在 BootPreloader 里解好），若排在预留之后：
        // ① 会白占一份额度、可能白淘汰邻图缓存；② 预留失败直接报 budget-short
        // return，永远走不到复用，用户看到「内存预算不足」但图其实就在内存里。
        // 门限（exceeds）仍然在前，策略不放宽。
        {
            QImage bootImg;
            const BootPreloader::Options expected{imageIcc, hdrTonemap, hdrEv, noRaw};
            if (BootPreloader::takeBlocking(path, &bootImg, 3000, expected) && !bootImg.isNull()) {
                if (!stillCurrent()) {
                    abandon();
                    return;
                }
                PerfProbe::mark(seq, "read-decode-done", "boot-reuse");
                QMetaObject::invokeMethod(guard, [this, path, bootImg, generation, seq]() {
                    PerfProbe::mark(seq, "decode-full", "boot-reuse");
                    finishFullDecode(path, bootImg, generation, QString(),
                                     LoadErrorCategory::None);
                }, Qt::QueuedConnection);
                return;
            }
            // 等超时/选项不符/解码失败：晚到的预解码结果也不能再占内存。
            BootPreloader::forget(path);
        }
        {
            const auto est = DecodeLimits::estimateMemory(probeSize);
            if (est.short_) {
                const QString msg = QCoreApplication::translate(
                    "ImageCache", "图片约需 %1 GB 内存，当前可用 %2 GB，已跳过解码")
                    .arg(est.needBytes / double(1 << 30), 0, 'f', 1)
                    .arg(est.availBytes / double(1 << 30), 0, 'f', 1);
                QMetaObject::invokeMethod(guard, [this, path, msg, generation, seq]() {
                    PerfProbe::mark(seq, "decode-full", "short-memory");
                    finishFullDecode(path, QImage(), generation, msg,
                                     LoadErrorCategory::None);
                }, Qt::QueuedConnection);
                return;
            }
        }
        // S2.5 统一内存账本（§4.4）：重解码（估算缓冲 > 16 MB）开始前先向账本预留
        // 在飞水位。越水位时账本会先 LRU 淘汰非显示缓存；仍放不下就友好拒绝，
        // 避免触发 Windows 虚拟内存狂换页。RAII 守卫保证任何 return 路径都释放。
        std::shared_ptr<MemoryReserve> memGuard;
        constexpr qint64 kMinReserveBytes = 16LL * 1024 * 1024;
        {
            // 预留要按「这次真正会分配多少」算，不能一律按整图算。
            // 全览路径只分配一张视口大小的目标图加一条扫描线（几十 MB 以内），
            // 按整图预留（32000×9038 → 1.1 GB）会让同时打开第二张大图时被误判
            // 预算不足；真正吃内存的是下面这一次全分辨率解码。
            const bool willOverview =
                !forceFull && probeSize.isValid()
                && RegionProvider::supportsOverview(path)
                && RegionProvider::wantsOverview(probeSize, previewSize);
            const qint64 estBytes =
                willOverview
                    ? (previewSize.isValid()
                           ? qint64(previewSize.width()) * previewSize.height() * 4
                           : 0)
                    : (probeSize.isValid()
                           ? qint64(probeSize.width()) * probeSize.height() * 4
                           : 0);
            if (estBytes > kMinReserveBytes) {
                if (DecodeService::instance().ledger().reserveInFlight(estBytes)) {
                    memGuard = std::make_shared<MemoryReserve>(estBytes);
                } else if (!evictRetried
                           && DecodeService::instance().ledger().mainCacheBytes() > 0) {
                    // #61：reserveInFlight 来自解码 worker，其内部 evictor 跨线程时
                    // 异步投递淘汰并立即返回 0，导致「淘汰尚未生效就复查」误判预算不足。
                    // 首次失败且主缓存确有可淘汰条目时，不直接报错：投递回 GUI 线程
                    // 同步执行 evictForBudget（它只碰 QCache，只能在 GUI 线程跑），随后
                    // 单次重派本任务（evictRetried=true 防死循环，仍受代次/cancel 保护）。
                    // 绝不用 BlockingQueuedConnection 等 GUI 线程——会与退出时的
                    // waitForDone 构成死锁；这里异步投递后直接 return，由重派轮继续。
                    QMetaObject::invokeMethod(guard,
                        [this, guard, path, previewSize, generation, estBytes]() {
                            if (guard.isNull()) {
                                return;
                            }
                            guard->evictForBudget(estBytes);
                            // #73 修正：forceFull 在 startFullDecode 开头就被 remove 消费了，
                            // 重派这一轮拿不到它，会把「补全分辨率」降级成再解一张全览
                            // （用户看到的是补全静默失败 + 多跑一次降采样）。升级请求
                            // 靠 m_upgradePending 认得出来，重派前补回标志。
                            if (guard->m_upgradePending.contains(path)) {
                                guard->m_forceFull.insert(path);
                            }
                            guard->startFullDecode(path, previewSize, generation, true);
                        }, Qt::QueuedConnection);
                    return;
                } else {
                    const QString msg = QCoreApplication::translate(
                        "ImageCache", "内存预算不足，已跳过解码（约需 %1 MB）")
                        .arg(estBytes / double(1024 * 1024), 0, 'f', 0);
                    QMetaObject::invokeMethod(guard, [this, path, msg, generation, seq]() {
                        PerfProbe::mark(seq, "decode-full", "budget-short");
                        finishFullDecode(path, QImage(), generation, msg,
                                         LoadErrorCategory::None);
                    }, Qt::QueuedConnection);
                    return;
                }
            }
        }
        if (ArchiveStore::isEntryPath(path)) {
            if (!stillCurrent()) {
                abandon();
                return;
            }
            QString entryError;
            LoadErrorCategory entryCategory = LoadErrorCategory::None;
            const QImage decoded =
                ArchiveStore::decode(path, QSize(), &entryError, &entryCategory);
            PerfProbe::mark(seq, "read-decode-done", "archive");
            const QImage img = prepareFrame(decoded);
            QMetaObject::invokeMethod(guard, [this, path, img, entryError, entryCategory,
                                             generation, seq]() {
                PerfProbe::mark(seq, "decode-full", "archive");
                finishFullDecode(path, img, generation, entryError, entryCategory);
            }, Qt::QueuedConnection);
            return;
        }
        // PSD 走 PsdLoader（QImageReader 无 PSD 插件）：用文件自带的原始合成预览，
        // 不逐层重合成，避免用近似结果冒充原文件效果。
        if (PsdLoader::isPsdPath(path)) {
            if (!stillCurrent()) {
                abandon();
                return;
            }
            const PsdDocument psdDoc = PsdLoader::load(path, false);
            PerfProbe::mark(seq, "read-decode-done", "psd");
            const QImage img = prepareFrame(psdDoc.composite);
            const QString err = psdDoc.error;   // 例如「ZIP 压缩的 PSD 暂不支持」
            // 类别由 PsdLoader 判定（含 PSD 专属的 NoCompatPreview），UI 只取文案
            const LoadErrorCategory cat = psdDoc.errorCategory;
            QMetaObject::invokeMethod(guard, [this, path, img, err, cat, generation, seq]() {
                PerfProbe::mark(seq, "decode-full", "psd");
                finishFullDecode(path, img, generation, err, cat);
            }, Qt::QueuedConnection);
            return;
        }
        // SVG 走 SvgLoader（QSvgRenderer 栅格化，不依赖 imageformats/qsvg 插件）：
        // 矢量没有「按比例解码」的概念，一次渲染到「不小于视口、且有上限」的栅格，
        // 因此不走下面的快帧两级；失败类别由 loader 层定性（坏文件＝Corrupt、
        // 后缀是 svg 但内容不是 SVG 文本＝Unsupported）。
        if (SvgLoader::isSvgPath(path)) {
            if (!stillCurrent()) {
                abandon();
                return;
            }
            QString svgErr;
            LoadErrorCategory svgCat = LoadErrorCategory::None;
            const QImage decoded = SvgLoader::render(path, previewSize, true, &svgErr, &svgCat);
            PerfProbe::mark(seq, "read-decode-done", "svg");
            QImage img = prepareFrame(decoded);
            // intrinsic size 必须随图走到画布：100% 按 SVG 原始像素尺寸算，
            // 而不是按这次按视口栅格化出来的位图尺寸算（Issue #56）。
            SvgLoader::setIntrinsicSizeHint(&img, SvgLoader::intrinsicSizeHint(decoded));
            QMetaObject::invokeMethod(guard, [this, path, img, svgErr, svgCat, generation, seq]() {
                PerfProbe::mark(seq, "decode-full", "svg");
                finishFullDecode(path, img, generation, svgErr, svgCat);
            }, Qt::QueuedConnection);
            return;
        }
        if (ExtraImageLoader::isExtraPath(path)) {
            // 降采样快帧已由预览快车道负责（D2-1）：本车道只解全量，避免同一张图
            // 在两条线程里各读一遍。插件不支持缩放时预览池会静默无输出。
            if (!stillCurrent()) {
                abandon();
                return;
            }
            QString extraErr;
            LoadErrorCategory extraCat = LoadErrorCategory::None;
            const QImage decoded = ExtraImageLoader::load(path, previewSize, &extraErr,
                                                          &extraCat, hdrTonemap, hdrEv);
            PerfProbe::mark(seq, "read-decode-done", "extra");
            const QImage img = prepareFrame(decoded);
            QMetaObject::invokeMethod(guard, [this, path, img, extraErr, extraCat, generation, seq]() {
                PerfProbe::mark(seq, "decode-full", "extra");
                finishFullDecode(path, img, generation, extraErr, extraCat);
            }, Qt::QueuedConnection);
            return;
        }
        // HEIC/AVIF：Qt 没有 HEIF 插件，这里的 QImageReader 必败。过去失败后由
        // MainWindow::onLoadFailed 在 GUI 线程同步重解，12MP 就能把窗口冻 150ms
        // 以上（BUG-20261129-01）。现在在解码池里解，主线程只等结果。
        if (isHeifPath(path)) {
            if (!stillCurrent()) {
                abandon();
                return;
            }
            QString heifErr;
            // #76：尺寸超限 / 内存不足由 loader 直接给类别，不再一律归 Corrupt。
            LoadErrorCategory heifCat = LoadErrorCategory::None;
            const QImage decoded = loadHeifImage(path, &heifErr, hdrTonemap, &heifCat);
            PerfProbe::mark(seq, "read-decode-done", "heif");
            // >8bit 的 tone map / 抖动已在 loader 内完成（它拿得到原始 16bit 平面），
            // 这里只补 ICC→sRGB，传 false 避免二次映射。
            const DisplayFrame::PrepareOptions heifOpt{imageIcc, false};
            const QImage img = DisplayFrame::prepare(path, decoded, heifOpt, seq);
            if (decoded.isNull()) {
                // loader 已定性（TooLarge / ShortMemory / Corrupt）时保留它的结论；
                // 只有类别为 None 的「无话可说」才按构建能力猜 Corrupt / Unsupported。
                if (heifCat == LoadErrorCategory::None) {
                    heifCat = heifDecodingAvailable() ? LoadErrorCategory::Corrupt
                                                      : LoadErrorCategory::Unsupported;
                }
                if (heifErr.isEmpty()) {
                    heifErr = QCoreApplication::translate("ImageCache", "HEIC/AVIF 解码失败");
                }
            }
            QMetaObject::invokeMethod(guard, [this, path, img, heifErr, heifCat, generation, seq]() {
                PerfProbe::mark(seq, "decode-full", "heif");
                finishFullDecode(path, img, generation, heifErr, heifCat);
            }, Qt::QueuedConnection);
            return;
        }
        const bool rawFile = isRawFilePath(path);
        // 「不打开 RAW 图片文件」必须在最前面短路：NEF/CR2/DNG 本身就是 TIFF 容器，
        // Qt 的 tiff 插件按内容嗅探能读出内嵌预览（常见 160×120），先前的守卫只挡
        // libraw，结果开关打开仍然上屏，等于没关。这里不给任何解码路径留口子，
        // 直接按失败回主线程 → onLoadFailed 给「已在设置中禁用 RAW 解码」。
        if (rawFile && noRaw) {
            QMetaObject::invokeMethod(guard, [this, path, generation, seq]() {
                PerfProbe::mark(seq, "decode-full", "raw-disabled");
                finishFullDecode(path, QImage(), generation, QString(),
                                 LoadErrorCategory::None);
            }, Qt::QueuedConnection);
            return;
        }
        // RAW 内嵌缩略图由预览快车道先发（D2-1）；本车道只做全尺寸解码。
        // RAW 不走通用 QImageReader：NEF/CR2/DNG 本身就是 TIFF 容器，Qt 的 tiff
        // 插件会按内容嗅探读出内嵌预览（Nikon D1 是 160×120）并「成功」返回，
        // libraw 全尺寸解码就永远轮不到，画面一直停在小缩略图。缩略图这一级由
        // 预览池负责，这里只做全尺寸解码，职责分开。
        if (!stillCurrent()) {
            abandon();
            return;
        }
        QImage rawImg;
        QString readerError;
        LoadErrorCategory loadCategory = LoadErrorCategory::None;
        bool viaHeif = false;   // 扩展名被改坏的 HEIF：已由 libheif 解出，勿二次 tone map
        bool viaOverview = false;   // #73：大图走全览降采样，不是全量解码
        if (!rawFile) {
            // #73 / #25 阶段一：大图先出全览，不分配整图。
            // 关键：必须用 RegionProvider::probeSize 读 IHDR 拿尺寸，不能先构造
            // QImageReader —— 实测 `QImageReader(path)` + setAutoTransform 在
            // 152 MB 的 PNG 上要 3002 ms，而 size() 本身只要 0.2 ms。绕开它，
            // 32000×9038 从 6.2 s 降到 3.1 s；不绕开，省下的时间会被探测吃回去。
            if (!forceFull && RegionProvider::supportsOverview(path)) {
                const QSize ovSize = RegionProvider::probeSize(path);
                if (ovSize.isValid() && DecodeLimits::exceeds(ovSize)) {
                    readerError = QStringLiteral("too-large: %1x%2")
                                      .arg(ovSize.width())
                                      .arg(ovSize.height());
                    loadCategory = LoadErrorCategory::TooLarge;
                } else if (ovSize.isValid()
                           && RegionProvider::wantsOverview(ovSize, previewSize)) {
                    QString overviewErr;
                    rawImg = RegionProvider::readOverview(path, previewSize, &overviewErr);
                    viaOverview = !rawImg.isNull();
                }
            }
            // 全览未接管（格式不支持 / 尺寸不够 / 读失败）才走原路径，行为不变。
            if (!viaOverview && loadCategory == LoadErrorCategory::None) {
                QImageReader reader(path);
                reader.setAutoTransform(true);
                // BUG-20261127-02：门限外不落到 QImage 申请内存（1-bit 亿级 TIF 展开
                // 就是几十 GB，OOM 闪退）。这里只读头部拿尺寸，直接按 TooLarge 回主
                // 线程；门限内的图照旧全量解。
                const QSize srcSize = reader.size();
                if (DecodeLimits::exceeds(srcSize)) {
                    readerError = QStringLiteral("too-large: %1x%2").arg(srcSize.width()).arg(srcSize.height());
                    loadCategory = LoadErrorCategory::TooLarge;
                } else {
                    // #77：全览读失败会落到这里做整图解码，但上面的预留是按「打算走
                    // 全览」估的（视口 × 4，常常连 16 MB 门槛都不到 → 根本没预留）。
                    // 实测 32000×9038 在这条回路上整整解了 1103 MB 而账本一行不见。
                    // 所以回落前按整图重新估一次：已有小额预留先退掉，再按整图申请。
                    if (srcSize.isValid() && srcSize.width() > 0 && srcSize.height() > 0) {
                        const qint64 fullEst =
                            qint64(srcSize.width()) * srcSize.height() * 4;
                        if (fullEst > kMinReserveBytes
                            && (!memGuard || memGuard->bytes < fullEst)) {
                            if (memGuard) {
                                memGuard->release();   // 已释放过则无操作
                                memGuard.reset();
                            }
                            if (!DecodeService::instance().ledger().reserveInFlight(fullEst)) {
                                // 放不下：保持当前画面（全览/上一帧），不发错误页。
                                QMetaObject::invokeMethod(
                                    guard,
                                    [this, path, generation, seq, fullEst]() {
                                        PerfProbe::mark(seq, "decode-full", "budget-short");
                                        const QString msg = QCoreApplication::translate(
                                            "ImageCache",
                                            "内存预算不足，已跳过解码（约需 %1 MB）")
                                            .arg(fullEst / double(1024 * 1024), 0, 'f', 0);
                                        finishFullDecode(path, QImage(), generation, msg,
                                                         LoadErrorCategory::None);
                                    },
                                    Qt::QueuedConnection);
                                return;
                            }
                            memGuard = std::make_shared<MemoryReserve>(fullEst);
                        }
                    }
                    rawImg = reader.read();
                    if (rawImg.isNull() && sniffHeifHeader(path)) {
                        // 后缀被改坏（.bin / 无后缀）的 HEIC/AVIF：标准解码失败后按
                        // ftyp 头认一次，认得出再交给 libheif。
                        QString heifErr;
                        rawImg = loadHeifImage(path, &heifErr, hdrTonemap);
                        viaHeif = !rawImg.isNull();
                    }
                    if (rawImg.isNull()) {
                        const QByteArray formats = QImageReader::supportedImageFormats().join(',');
                        readerError = QStringLiteral("QImageReader: %1; format=%2; supported=%3")
                                          .arg(reader.errorString(),
                                               QString::fromLatin1(reader.format()),
                                               formats);
                    }
                }
                // TIFF 容器套 RAW（Kodak DCS 等）：QImageReader 读出内嵌小缩略图并
                // 「成功」返回，全尺寸图永远上不了屏。两阶段守卫（见 isEmbeddedPreview）
                // 确认是相机 RAW 容器才回落 libraw 解全尺寸；普通 TIFF / 多页 TIFF /
                // 平铺 TIFF / 巨幅 TIFF 一律不进 libraw，保留原图。
                if (!rawImg.isNull() && isEmbeddedPreview(path, rawImg.size())) {
                    QString rawErr;
                    QImage rawTry = loadRawImage(path, &rawErr, hdrTonemap,
                                                 [&stillCurrent]() { return !stillCurrent(); },
                                                 &loadCategory);
                    if (!stillCurrent()) {
                        abandon();
                        return;
                    }
                    if (!rawTry.isNull()) {
                        rawImg = rawTry;
                        readerError.clear();
                        loadCategory = LoadErrorCategory::None;
                    }
                }
            }
        }
        // RAW 全尺寸解码同样留在本后台线程，避免回主线程同步解把窗口卡住；
        // 「不打开 RAW」时 requestFull 已拦截，这里是并发/在飞任务的兜底。
        if (rawFile && !noRaw) {
            QString rawErr;
            rawImg = loadRawImage(path, &rawErr, hdrTonemap,
                                  [&stillCurrent]() { return !stillCurrent(); },
                                  &loadCategory);
            if (!stillCurrent()) {
                abandon();
                return;
            }
            if (rawImg.isNull() && !rawErr.isEmpty())
                readerError = rawErr;   // RAW 自己的失败原因比一句「无法解码」有用
        }
        // 全图解码完成：后台一次性做完 ICC→sRGB / tone map，就绪帧再回主线程。
        // libheif 已在解码层做过 tone map / 抖动，只补 ICC。
        PerfProbe::mark(seq, "read-decode-done",
                        viaOverview ? "overview"
                                    : (rawFile ? "raw" : (viaHeif ? "heif-sniff" : "qimagereader")));
        const QImage img = viaHeif ? DisplayFrame::prepare(path, rawImg, {imageIcc, false}, seq)
                                   : prepareFrame(rawImg);
        QMetaObject::invokeMethod(guard, [this, path, img, readerError, loadCategory, generation, seq]() {
            PerfProbe::mark(seq, "decode-full", "");
            finishFullDecode(path, img, generation, readerError, loadCategory);
        }, Qt::QueuedConnection);
    });
}

// #73：全览降采样只是过渡帧。屏上一旦是降采样版，就必须排一次全分辨率补全，
// 否则用户放大到 100% 看到的永远是放大后的缩略图（源图 32000 宽、位图 2046 宽）。
// 补全失败（内存预检拦下 / 解码失败）时保持现有画面，不发 loadFailed。
void ImageCache::requestFullResolution(const QString &path, const QSize &previewSize)
{
    if (path.isEmpty()) {
        return;
    }
    if (m_upgradePending.contains(path) || m_forceFull.contains(path)
        || m_fullInFlight.contains(path)) {
        return;   // 已经在补，别重复排队
    }
    m_upgradePending.insert(path);
    m_forceFull.insert(path);
    PerfProbe::mark(PerfProbe::currentSeq(), "req-resolution", "zoom>=95%");
    requestFull(path, previewSize, false, false, false);
}

void ImageCache::requestRetest(const QString &path, const QSize &previewSize)
{
    if (path.isEmpty() || m_fullInFlight.contains(path) || m_queue.contains(path)) {
        emit perfRetestFinished(path);
        return;
    }
    // 真绕过缓存：先移除主帧缓存条目与其新鲜度元数据，再走正常全量解码；
    // forceFull 防止命中全览降采样分支，retest 保证结果只回报耗时不上屏。
    removeFullEntry(path);
    m_retestPaths.insert(path);
    m_forceFull.insert(path);
    requestFull(path, previewSize, /*preempt=*/false, /*deferFull=*/false);
}

void ImageCache::setTileManaged(const QString &path, bool managed)
{
    if (path.isEmpty()) {
        return;
    }
    if (managed) {
        m_tileManagedPaths.insert(path);
    } else {
        m_tileManagedPaths.remove(path);
    }
}

bool ImageCache::isTileManaged(const QString &path) const
{
    return m_tileManagedPaths.contains(path);
}

void ImageCache::scheduleUpgradeIfOverview(const QString &path, const QImage &shown)
{
    // K3 §6.3 第一层门（T4 落地、T5 默认翻转）：瓦片接管路径不再排队旧整图解。
    // 门受 tileRetireLegacy 控制，T4 默认 false 时旧升级照常发，#73 判据完整保留。
    if (Config::instance().tileRetireLegacy() && m_tileManagedPaths.contains(path)) {
        return;
    }
    if (shown.isNull()) {
        return;
    }
    const int srcW = shown.text(QStringLiteral("soleview/sourceWidth")).toInt();
    if (srcW <= 0 || shown.width() >= srcW) {
        return;   // 本身就是全分辨率（或不是全览图）
    }
    if (m_upgradePending.contains(path) || m_forceFull.contains(path)) {
        return;   // 已经在补，别重复排队
    }
    // #73 修订（2026-12-02）：不再「一上屏就解全图」。
    // 全分辨率解码实测 6.8 s / 峰值 2.3 GB，而 QImageReader::read() 是一次阻塞调用，
    // 中途无法取消——快速连翻 10 张大图就是 10 次白跑，还会把 Heavy 车道占满。
    // 改成「停留到点才解」：翻走即作废；放大到 100% 另有 MainWindow 的
    // zoomChanged（≥95% → requestFull）兜底，所以不会退回「放大发虚」。
    m_upgradeDwellPath = path;
    if (!m_upgradeDwell) {
        m_upgradeDwell = new QTimer(this);
        m_upgradeDwell->setSingleShot(true);
        connect(m_upgradeDwell, &QTimer::timeout, this, [this]() {
            const QString p = m_upgradeDwellPath;
            m_upgradeDwellPath.clear();
            if (p.isEmpty() || p != m_lastRequestedPath) {
                return;   // 已经翻到别的图，这次升级作废
            }
            if (m_upgradePending.contains(p) || m_forceFull.contains(p)
                || m_fullInFlight.contains(p)) {
                return;   // 缩放触发的全量已经在跑，别重复排队
            }
            m_upgradePending.insert(p);
            m_forceFull.insert(p);
            PerfProbe::mark(PerfProbe::currentSeq(), "req-dwell", "1500ms");
            requestFull(p, m_previewSize, false, false, false);
        });
    }
    m_upgradeDwell->start(kUpgradeDwellMs);
}

void ImageCache::finishFullDecode(const QString &path, const QImage &img,
                                       quint64 generation, const QString &error,
                                       LoadErrorCategory category)
{
    // clearFull() 会在开关 HDR 时清空在飞集合：被清任务的结果到这里静默丢弃
    if (generation < m_hdrExposureGeneration || !m_fullInFlight.contains(path)) {
        return;
    }
    // forgetPath 立过代次门限：早于门限的结果属于被替换掉的旧文件内容，
    // 既不能进缓存，也不能上屏。
    const quint64 floorGen = m_minGen.value(path, 0);
    // 同一路径已被新代次重新提交（快速反向回到上一张）：这条旧结果不动状态，
    // 只把解码成果塞进缓存，等新代次那条回来再上屏。
    if (m_fullInFlight.value(path) != generation) {
        if (!img.isNull() && generation >= floorGen) {
            insertFull(path, img);
        }
        return;
    }
    m_fullInFlight.remove(path);
    // decode-full 由调用方在回调 lambda 里用捕获的 seq 记录：本函数拿不到序号，
    // 用 currentSeq() 在连翻时会把「上一张解完」记到刚打开的下一张头上。
    // 唯一的上屏判据：结果仍属于当前代次。显式跳转在 cancelPending 里自增代次，
    // 「跳走后旧图才解完」自然被拦下；不再依赖会被多次跳转互相覆盖的布尔标志。
    // #73：这条结果是不是「补全分辨率」的升级请求。升级失败必须保持屏上的全览，
    // 绝不能发 loadFailed 把已经能看的画面变成错误页。
    const bool upgrade = m_upgradePending.remove(path);
    const bool retest = m_retestPaths.remove(path);   // #67：本次只采集耗时，不上屏
    if (!img.isNull() && m_upgradeDwellPath == path) {
        // 全分辨率已经上屏（不论这条是补全请求，还是缩放触发的 requestFull），
        // 停留计时器就不该再排一次——否则会白跑一次「命中内存缓存」的重发。
        m_upgradeDwellPath.clear();
    }
    const bool stale = (generation != m_generation.load());
    if (img.isNull()) {
        // #67 测速失败：只回报失败，绝不把当前屏上画面改成错误页。
        if (retest) {
            if (!stale) {
                emit perfRetestFinished(path);
            }
        }
        // 升级请求失败（内存预检拦下 / 解码失败）：屏上的全览照常留着，静默收场。
        else if (!stale && !upgrade) {
            // loader 没给类别（QImageReader / RAW 路径）时，在这里按魔数白名单补判：
            // 认得出格式头 = 损坏，认不出 = 不支持。UI 层不再做任何字符串匹配。
            if (category == LoadErrorCategory::None) {
                // #53：本地才补魔数分类；UNC 保持通用解码错误——路径是网络盘不能
                // 证明共享此刻不可达，而补文案要再 open 一次，正好卡在 GUI 线程。
                // 判定规则收在 LoadError::classifyUnknown，单测直接覆盖。
                category = LoadError::classifyUnknown(
                    path, category, [&path]() { return classifyByMagic(path); });
            }
            emit loadFailed(path, error.isEmpty()
                                       ? QCoreApplication::translate("ImageCache", "无法解码")
                                       : error, category);
        }
    } else {
        if (generation >= floorGen) {
            insertFull(path, img);
        }
        if (!stale && generation >= floorGen) {
            if (retest) {
                // #67：只刷新 HUD 耗时，不重发 fullReady（避免视角/旋转被重置）。
                emit perfRetestFinished(path);
            } else {
                // FIFO：按入队顺序无条件上屏（显式跳转的在飞旧结果除外）。
                // 记下「本代次已发全量」，迟到的预览帧据此丢弃（D2-1）。
                m_fullEmitted.insert(path);
                emit fullReady(path, img, false);
                // #73：屏上这张若是降采样全览，立刻排队补全分辨率。
                // 全览只是过渡帧——不补的话，用户放大到 100% 永远是糊的（这是 #73
                // 引入的真问题，不能当「已知限制」扔给用户）。
                scheduleUpgradeIfOverview(path, img);
            }
        }
    }
    if (!m_queue.isEmpty()) {
        startNext();
    } else {
        startNextPreload();   // 用户队列空了，接着填空闲预读
    }
    unmarkIfIdle();
}

void ImageCache::cancelPending()
{
    // 进入新代次：在飞任务收到取消令牌后会在下一个检查点放弃剩余重活；即使
    // loader 内部停不下来，结果到达时也会因代次不符只入缓存不上屏（A→B→A 往返
    // 靠代次区分「哪一代的 A」）。
    m_previewSeq->fetch_add(1, std::memory_order_acq_rel);
    bumpGeneration();
    m_queue.clear();
    // 旧页面的邻居预读在新位置已经没意义：待预读清掉
    m_preloadQueue.clear();
    m_preloadPromote = false;
    // 拖动预览的旧落点同理：在飞结果只入缓存，别把松手后的新页面盖回去
    m_dragPending.clear();
    m_dragMuted = true;
    // 预览在飞标记按代次清理：新目标同路径时可以立刻重新发预览。
    m_previewInFlight.clear();
    // 视口档延后全量的记账随代次作废：旧目标的全量不再自动补。
    m_deferredFull.clear();
}

// 同名文件在外部被删掉后又保存回来：磁盘上已经是新内容，缓存里的旧图必须作废。
// 清缓存不够——在飞的解码/预读/缩略图还会把旧内容塞回来，所以：
//   ① m_minGen 给该路径立代次门限，早于门限的解码结果不得进缓存；
//   ② 在飞全图任务直接从 m_fullInFlight 摘除，完成回调找不到条目即整体丢弃；
//   ③ 预读/拖动预览命中同一路径时一并清空，回调按「路径不符」丢弃；
//   ④ 缩略图缓存按 key 前缀清掉，在飞缩略图用 epoch 作废。
void ImageCache::setHdrExposureEv(float ev)
{
    ev = qBound(-8.0f, ev, 8.0f);
    if (qFuzzyCompare(ev + 1.0f, m_hdrEv + 1.0f)) {
        return;
    }
    m_hdrEv = ev;
    // 作废旧曝光的所有帧，含仍可在普通翻页换代后写回缓存的结果。
    clearFull();
    m_hdrExposureGeneration = m_generation.load();
    clear();
}

void ImageCache::forgetPath(const QString &path)
{
    if (path.isEmpty()) {
        return;
    }
    bumpGeneration();
    m_minGen.insert(path, m_generation.load());

    removeFullEntry(path);
    m_dragCache.remove(path);
    m_queue.remove(path);
    m_preloadQueue.removeAll(path);
    m_previewInFlight.remove(path);
    if (m_preloadPath == path) {
        m_preloadPath.clear();
        m_preloadPromote = false;
    }
    if (m_dragInFlight == path) {
        m_dragInFlight.clear();
    }
    if (m_dragPending == path) {
        m_dragPending.clear();
    }
    m_fullInFlight.remove(path);

    const QString prefix = path + QLatin1Char('@');
    const QList<QString> thumbKeys = m_thumbCache.keys();
    for (const QString &key : thumbKeys) {
        if (key.startsWith(prefix)) {
            m_thumbCache.remove(key);
        }
    }
    // #61：缩略图 L1 缓存按路径淘汰后回填账本（只计 L1，口径同插入处）。
    DecodeService::instance().ledger().setThumbCacheBytes(m_thumbCache.totalCost());
    const QList<QString> displayKeys = m_thumbDisplay.keys();
    for (const QString &key : displayKeys) {
        if (key.startsWith(prefix)) {
            m_thumbDisplay.remove(key);
        }
    }
    for (int i = m_thumbQueue.size() - 1; i >= 0; --i) {
        if (m_thumbQueue.at(i).path == path) {
            m_thumbQueue.removeAt(i);
        }
    }
    const QList<QString> inFlight = m_thumbInFlight.values();
    for (const QString &key : inFlight) {
        if (key.startsWith(prefix)) {
            m_thumbInFlight.remove(key);
        }
    }
    m_thumbEpoch.insert(path, m_thumbEpoch.value(path) + 1);
}

void ImageCache::requestThumbnail(const QString &path, const QSize &size,
                                  ThumbPriority priority)
{
    if (path.isEmpty() || size.isEmpty()) {
        return;
    }
    const QString key = path + QLatin1Char('@') + QString::number(size.width())
                        + QLatin1Char('x') + QString::number(size.height());
    // D2-3 L2：已是上屏格式，直接发。
    if (m_thumbDisplay.contains(key)) {
        emit thumbnailReady(path, *m_thumbDisplay.object(key));
        return;
    }
    // D2-3 L1：有缩放原图，只做一次格式转换，不重新解码。
    if (m_thumbCache.contains(key)) {
        const QImage display = toDisplayFormat(*m_thumbCache.object(key));
        m_thumbDisplay.insert(key, new QImage(display), qMax(1, imageCostBytes(display)));
        emit thumbnailReady(path, display);
        return;
    }
    if (m_thumbInFlight.contains(key)) {
        return;
    }
    // 已在队列：本次是 Visible 就把优先级提上来，不重复入队。
    for (int i = 0; i < m_thumbQueue.size(); ++i) {
        if (m_thumbQueue.at(i).key == key) {
            if (priority == ThumbPriority::Visible) {
                m_thumbQueue[i].priority = ThumbPriority::Visible;
            }
            return;
        }
    }
    m_thumbQueue.append({path, key, size, priority, ++m_thumbOrder});
    startThumbJobs();
}

// D2-3：缩略图调度。池仍是 2 线程，但不再「请求即提交」——先按优先级排，
// 当前可见格（Visible）压在预取（Prefetch）前面；在飞上限 = 池线程数。
void ImageCache::startThumbJobs()
{
    constexpr int kMaxActive = 2;
    while (m_thumbActive < kMaxActive && !m_thumbQueue.isEmpty()) {
        int best = 0;
        for (int i = 1; i < m_thumbQueue.size(); ++i) {
            const ThumbTask &a = m_thumbQueue.at(i);
            const ThumbTask &b = m_thumbQueue.at(best);
            if (a.priority != b.priority) {
                if (a.priority == ThumbPriority::Visible) {
                    best = i;
                }
            } else if (a.order < b.order) {
                best = i;
            }
        }
        const ThumbTask task = m_thumbQueue.takeAt(best);
        if (m_thumbDisplay.contains(task.key)) {
            emit thumbnailReady(task.path, *m_thumbDisplay.object(task.key));
            continue;
        }
        if (m_thumbCache.contains(task.key)) {
            const QImage display = toDisplayFormat(*m_thumbCache.object(task.key));
            m_thumbDisplay.insert(task.key, new QImage(display),
                                  qMax(1, imageCostBytes(display)));
            emit thumbnailReady(task.path, display);
            continue;
        }
        if (m_thumbInFlight.contains(task.key)) {
            continue;
        }
        // S2.5：可见格走 InteractiveFast（前台，永不被冻）；预取/非可见格走 Background
        // （前台活跃时冻结、名额满时暂停，解冻后 backgroundResumed 重泵）。
        const bool visible = task.priority == ThumbPriority::Visible;
        const DecodeService::Lane lane = visible ? DecodeService::Lane::InteractiveFast
                                                 : DecodeService::Lane::Background;
        if (!DecodeService::instance().tryAcquire(lane)) {
            m_thumbQueue.prepend(task);   // 塞回队首（本就是最高优先级），下轮再试
            break;
        }
        m_thumbInFlight.insert(task.key);
        ++m_thumbActive;
        const quint64 epoch = m_thumbEpoch.value(task.path);
        const QString path = task.path;
        const QString key = task.key;
        const QSize size = task.size;

        // 缩略图统一投递到 DecodeService 共享工作池，按车道受配额约束。
        const float hdrEv = m_hdrEv;
        const quint64 exposureGeneration = m_hdrExposureGeneration;
        auto slot = std::make_shared<LaneSlot>(lane);
        auto future = QtConcurrent::run(DecodeService::instance().pool(),
                                        [path, size, hdrEv, slot]() {
            if (ArchiveStore::isEntryPath(path)) {
                // 包内缩略图：解压入口字节 → 按缩略图尺寸解码（ArchiveStore 负责最终缩比）
                QString ignored;
                return ArchiveStore::decode(path, size, &ignored);
            }
            if (PsdLoader::isPsdPath(path)) {
                QImage thumb = PsdLoader::load(path, false).composite;
                if (!thumb.isNull() && (thumb.width() > size.width() || thumb.height() > size.height()))
                    thumb = thumb.scaled(size, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                return thumb;
            }
            if (SvgLoader::isSvgPath(path)) {
                // 缩略图/胶片栏/总览网格：直接按请求盒栅格化（矢量按目标尺寸渲染，
                // 比「先渲原尺寸再缩」既快又不糊）
                QString ignored;
                return SvgLoader::render(path, size, false, &ignored);
            }
            if (ExtraImageLoader::isExtraPath(path)) {
                QString ignored;
                // 缩略图并发任务多：HDR/EXR 按文件设 1 线程，避免抢 OpenEXR 进程级全局池
                // 与 DecodeService 自己的线程池（前台大图仍走 decodeThreadCount()）。
                QImage thumb = ExtraImageLoader::load(path, size, &ignored, nullptr, false, hdrEv, 1);
                if (!thumb.isNull() && (thumb.width() > size.width() || thumb.height() > size.height())) {
                    thumb = thumb.scaled(size, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                }
                return thumb;
            }
            if (isHeifPath(path)) {
                // HEIC/AVIF：Qt 没有 HEIF 插件，QImageReader 必定返回空——缩略图
                // 过去就是这样留白（BUG-20261129-01）。libheif 只有整图解码，
                // 解完再按盒缩放；13MP 约 100ms，在缩略图小池里可接受。
                QString ignored;
                QImage thumb = loadHeifImage(path, &ignored, false);
                if (!thumb.isNull() && (thumb.width() > size.width() || thumb.height() > size.height())) {
                    thumb = thumb.scaled(size, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                }
                return thumb;
            }
            QImageReader reader(path);
            reader.setAutoTransform(true);
            // 先按 KeepAspectRatio 算出真正要解码的尺寸，再 setScaledSize。
            // 直接 setScaledSize(方形) 会把图片硬拉到正方形——缩略图被拉伸就是这么来的。
            // EXIF 旋转 90/270 时宽高互换，判断错了同样会算歪。
            QSize src = reader.size();
            // 门限外的图不出缩略图：插件忽略 setScaledSize 时这里会整图解，
            // 亿级图直接换一块几十 GB 的内存（BUG-20261127-02）。
            // 尺寸不可知也不整解：头部解析失败时 read() 会按原图申请。
            if (!src.isValid() || src.width() <= 0 || src.height() <= 0) {
                return QImage();
            }
            if (DecodeLimits::exceeds(src)) {
                return QImage();
            }
            // 超大图（>64MP）的胶片栏缩略图不再整图解码：TIFF/BMP 插件可能忽略
            // ScaledSize，120MP 一张就要 ~480 MB。只影响这些格的占位显示，
            // 不影响打开/查看与 8K 档（S0 917 MB 的主因是邻居预读，见 preload）。
            constexpr quint64 kThumbMaxPixels = 64000000ULL;
            if (quint64(src.width()) * quint64(src.height()) > kThumbMaxPixels) {
                return QImage();
            }
            if (src.isValid() && src.width() > 0 && src.height() > 0) {
                const QImageIOHandler::Transformations t = reader.transformation();
                if (t.testFlag(QImageIOHandler::TransformationRotate90)
                    || t.testFlag(QImageIOHandler::TransformationRotate270)) {
                    src.transpose();
                }
                const QSize fit = src.scaled(size, Qt::KeepAspectRatio);
                if (fit.isValid() && fit.width() > 0 && fit.height() > 0) {
                    reader.setScaledSize(fit);
                }
            }
            QImage img = reader.read();
            if (img.isNull() && sniffHeifHeader(path)) {
                // 后缀被改坏的 HEIC/AVIF：标准解码失败后再按 ftyp 头认一次。
                QString ignored;
                img = loadHeifImage(path, &ignored, false);
            }
            // 兜底：个别解码器不认 setScaledSize，读回来再缩一次（同样保持比例）
            if (!img.isNull() && (img.width() > size.width() || img.height() > size.height())) {
                img = img.scaled(size, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            }
            return img;
        });

        auto *watcher = new QFutureWatcher<QImage>(this);
        connect(watcher, &QFutureWatcher<QImage>::finished, this,
                [this, path, key, epoch, exposureGeneration, watcher]() {
            --m_thumbActive;
            if (exposureGeneration != m_hdrExposureGeneration) {
                watcher->deleteLater();
                startThumbJobs();
                return;
            }
            m_thumbInFlight.remove(key);
            const QImage img = watcher->result();
            watcher->deleteLater();
            // 解码期间文件被同名新内容替换（forgetPath）：这张旧缩略图不许进缓存，
            // 也不许发出去覆盖已经重建的胶片栏；重新可见时自然会重新请求。
            if (m_thumbEpoch.value(path) == epoch) {
                if (!img.isNull()) {
                    m_thumbCache.insert(key, new QImage(img), qMax(1, imageCostBytes(img)));
                    // #61：缩略图 L1 缓存占用回填账本（供 overBudget / 淘汰决策）。
                    // 只计 m_thumbCache（L1 解码缩放原图）；m_thumbDisplay 是 L2 上屏
                    // 格式位图、与 L1 是同一张图的派生副本，若同计会 double-count，
                    // 且 §4.4 缩略图上限对应 L1 的 64MB 预算口径。
                    DecodeService::instance().ledger().setThumbCacheBytes(m_thumbCache.totalCost());
                    const QImage display = toDisplayFormat(img);
                    m_thumbDisplay.insert(key, new QImage(display),
                                          qMax(1, imageCostBytes(display)));
                    emit thumbnailReady(path, display);
                } else {
                    emit thumbnailReady(path, QImage());
                }
            }
            startThumbJobs();
        });
        watcher->setFuture(future);
    }
}

void ImageCache::clear()
{
    m_fullCache.clear();
    m_fullMeta.clear();
    m_thumbCache.clear();
    m_thumbDisplay.clear();
    m_thumbQueue.clear();
    m_thumbInFlight.clear();
    // #61：清空后把缩略图 L1 占用归零回填账本。
    DecodeService::instance().ledger().setThumbCacheBytes(0);
    // #78：主帧缓存同样要归零。此前只清了 QCache 不回填，账本停在旧高位，
    // 后续大图 reserveInFlight 会按「看着已满」误判预算不足。
    syncLedgerCacheBytes();
}

void ImageCache::clearFull()
{
    m_previewSeq->fetch_add(1, std::memory_order_acq_rel);
    m_fullInFlight.clear();
    bumpGeneration();   // 已清掉的任务即使回来也不再被认作当前结果
    m_fullCache.clear();
    m_fullMeta.clear();
    m_queue.clear();
    m_preloadQueue.clear();
    m_preloadPath.clear();
    m_preloadGeneration = 0;
    m_preloadPromote = false;
    m_dragCache.clear();
    m_dragInFlight.clear();
    m_dragPending.clear();
    m_dragPromote = false;
    m_dragMuted = false;
    m_previewInFlight.clear();
    m_deferredFull.clear();
    m_lastRequestedPath.clear();
    // #78：clearFull() 是 HDR 曝光/ICC 切换的高频路径，必须把主帧缓存水位一起归零，
    // 否则切一次 EV 账本就停在旧高位（症状：大图报「内存预算不足」）。
    syncLedgerCacheBytes();
}

// D1-4 切目录回收：按目录前缀淘汰上一目录的全图条目，拖动预览缓存整路清空（旧落点
// 的跟手预览不该占着新目录的字节预算）。缩略图缓存保留——按路径隔离、体积小，跨
// 目录回翻仍可命中。沿用 QCache 字节成本 LRU，这里只做定向移除，不改淘汰策略。
void ImageCache::evictDirectory(const QString &dirPath)
{
    if (dirPath.isEmpty()) {
        return;
    }
    evictPrefix(QFileInfo(dirPath).absoluteFilePath() + QLatin1Char('/'));
}

// #53：只作废缓存，不动排队/在飞/代次。目录监视事件必须用这个而不是 evictDirectory：
// evictDirectory 会把当前图在飞的解码一并取消，若随后的重扫发现清单没变就早退，
// 就没有任何请求把当前图补回来——画面永远停在空/旧帧。
void ImageCache::invalidateDirectory(const QString &dirPath)
{
    if (dirPath.isEmpty()) {
        return;
    }
    const QString prefix = QFileInfo(dirPath).absoluteFilePath() + QLatin1Char('/');
    const QList<QString> keys = m_fullCache.keys();
    for (const QString &key : keys) {
        if (key.startsWith(prefix, Qt::CaseInsensitive)) {
            removeFullEntry(key);   // 一并清 m_fullMeta
        }
    }
}

// D1-4 补：包内条目路径 = 包文件绝对路径 + '/' + 条目名，不属于任何磁盘目录，
// evictDirectory 的目录前缀覆盖不到。离开一个包时按包路径前缀整包淘汰。
void ImageCache::evictArchive(const QString &archivePath)
{
    if (archivePath.isEmpty()) {
        return;
    }
    evictPrefix(QFileInfo(archivePath).absoluteFilePath() + QLatin1Char('/'));
}

// 前缀淘汰的唯一实现。除了缓存，还要处理「还在路上」的三类任务：
//   ① 待解队列/预读队列：直接移除；
//   ② 在飞全图：从 m_fullInFlight 摘除（回来找不到条目即丢弃），并给该路径立
//      「下一代次」门限——防止用户快速切回同一路径时，旧任务按「同路径被重新
//      提交」的分支把淘汰掉的内容插回缓存；
//   ③ 拖动预览在飞/待解：清空路径，回来按路径不符丢弃。
void ImageCache::evictPrefix(const QString &prefix)
{
    if (prefix.isEmpty()) {
        return;
    }
    m_dragCache.clear();
    // 旧目标的预览不再有落屏资格：淘汰后到下一次 requestFull 之间到达的结果全部丢弃。
    m_lastRequestedPath.clear();

    int removed = 0;
    const QList<QString> keys = m_fullCache.keys();
    for (const QString &key : keys) {
        if (key.startsWith(prefix, Qt::CaseInsensitive)) {
            removeFullEntry(key);
            ++removed;
        }
    }

    const QStringList queued = m_queue.paths();
    for (const QString &path : queued) {
        if (path.startsWith(prefix, Qt::CaseInsensitive)) {
            m_queue.remove(path);
        }
    }
    for (int i = m_preloadQueue.size() - 1; i >= 0; --i) {
        if (m_preloadQueue.at(i).startsWith(prefix, Qt::CaseInsensitive)) {
            m_preloadQueue.removeAt(i);
        }
    }
    if (m_preloadPath.startsWith(prefix, Qt::CaseInsensitive)) {
        m_preloadPath.clear();
        m_preloadPromote = false;
    }
    if (m_dragInFlight.startsWith(prefix, Qt::CaseInsensitive)) {
        m_dragInFlight.clear();
    }
    if (m_dragPending.startsWith(prefix, Qt::CaseInsensitive)) {
        m_dragPending.clear();
    }

    QList<QString> inFlight;
    for (auto it = m_fullInFlight.constBegin(); it != m_fullInFlight.constEnd(); ++it) {
        if (it.key().startsWith(prefix, Qt::CaseInsensitive)) {
            inFlight.append(it.key());
        }
    }
    const quint64 floor = m_generation.load() + 1;
    for (const QString &path : inFlight) {
        m_fullInFlight.remove(path);
        m_previewInFlight.remove(path);
        m_minGen.insert(path, floor);
    }
    probeLog(QStringLiteral("evict prefix=%1 cached=%2 inflight=%3")
                 .arg(prefix)
                 .arg(removed)
                 .arg(inFlight.size()));
}
