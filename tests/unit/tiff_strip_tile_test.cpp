// #25 D3-1 M3：无金字塔条带 TIFF 流式建层 + 与 PyramidEngine 分流闭环。
//
// 覆盖：
//   1) stripTileEligible 纯函数矩阵（tiled/multiPage/16bit/float/CMYK/SEPARATE/
//      OJPEG/assoc-alpha/hasIcc&&!useIcc/Orientation!=1 全 false；四压缩 + 8bit RGB/RGBA 全 true）；
//   2) 四种压缩 200×150 8bit RGB TIFF 建层后 L0 逐字节等于源；
//   3) 单条带未压缩（rps==height，奇数高度 300×257）直读旁路：L0 等于源、L1 与常规路径一致；
//   4) 8bit RGBA（UNASSALPHA）带透明区：channels==4、透明 alpha==0、不透明逐字节正确；
//   5) 分块（tiled）TIFF：PyramidEngine tiled && isEligible，stripTileEligible false，
//      probe 拒绝、TileBuilder 不建层（不抢不撞）；
//   6) 截断/畸形 TIFF：build 返回失败且不写 complete=1 manifest；
//   7) 16bit TIFF 回落；
//   8) 带 TIFFTAG_ORIENTATION=6 的条带 TIFF：probe 拒绝、build 不建瓦片（不写 complete=1）。
//
// TIFF 夹具在 QTemporaryDir 内用 libtiff + QFile 回调现写，测完随临时目录删除。

#include "ITileSource.h"
#include "PyramidEngine.h"
#include "TileBuilder.h"
#include "TileRowPump.h"
#include "TileStore.h"
#include "TileStoreSource.h"

#include <QColorSpace>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QImageReader>
#include <QMutex>
#include <QSet>
#include <QTemporaryDir>
#include <QThread>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <thread>
#include <vector>

extern "C" {
#include <tiffio.h>
}

static int g_failures = 0;

// #95 测试接缝：把私有的借还接口搬出来空转锤（见 PyramidEngine.h 的 friend 声明）。
struct PyramidEnginePoolAccess
{
    struct Stats
    {
        int acquired = 0;
        int refused = 0;
        int duplicates = 0;
    };

    static int cap(const PyramidEngine *e) { return e->maxReadHandles(); }

    static Stats hammer(PyramidEngine *engine, int threads, int rounds)
    {
        QMutex heldMutex;
        QSet<TIFF *> held;
        std::atomic<int> acquired{0};
        std::atomic<int> refused{0};
        std::atomic<int> duplicates{0};

        std::vector<std::thread> workers;
        workers.reserve(size_t(threads));
        for (int i = 0; i < threads; ++i) {
            workers.emplace_back([&]() {
                for (int r = 0; r < rounds; ++r) {
                    PyramidEngine::ReadHandle h;
                    if (!engine->acquireReadHandle(&h)) {
                        ++refused;
                        QThread::yieldCurrentThread();
                        continue;
                    }
                    {
                        QMutexLocker lock(&heldMutex);
                        if (held.contains(h.tif)) {
                            ++duplicates;
                        }
                        held.insert(h.tif);
                    }
                    QThread::yieldCurrentThread();   // 拉长持有窗口，让重复发放必然重叠
                    {
                        QMutexLocker lock(&heldMutex);
                        held.remove(h.tif);
                    }
                    engine->releaseReadHandle(h);
                    ++acquired;
                }
            });
        }
        for (std::thread &t : workers) {
            t.join();
        }

        Stats s;
        s.acquired = acquired.load();
        s.refused = refused.load();
        s.duplicates = duplicates.load();
        return s;
    }
};

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

namespace {

// ———— 写 TIFF：TIFFClientOpen + QFile 回调（避免 ANSI fopen 对路径的限制）————
tmsize_t twRead(thandle_t, void *, tmsize_t)
{
    return 0;   // 写模式不需要读
}

tmsize_t twWrite(thandle_t handle, void *buf, tmsize_t size)
{
    auto *f = static_cast<QFile *>(handle);
    if (!f || size <= 0) {
        return 0;
    }
    const qint64 n = f->write(static_cast<const char *>(buf), qint64(size));
    return n < 0 ? 0 : tmsize_t(n);
}

toff_t twSeek(thandle_t handle, toff_t off, int whence)
{
    auto *f = static_cast<QFile *>(handle);
    if (!f) {
        return toff_t(-1);
    }
    qint64 base = 0;
    switch (whence) {
    case SEEK_SET: base = 0; break;
    case SEEK_CUR: base = f->pos(); break;
    case SEEK_END: base = f->size(); break;
    default: return toff_t(-1);
    }
    const qint64 delta = (off > toff_t(std::numeric_limits<qint64>::max()))
                             ? -qint64(~off) - 1
                             : qint64(off);
    if (!f->seek(base + delta)) {
        return toff_t(-1);
    }
    return toff_t(f->pos());
}

int twClose(thandle_t)
{
    return 0;
}

toff_t twSize(thandle_t handle)
{
    auto *f = static_cast<QFile *>(handle);
    return f ? toff_t(f->size()) : toff_t(0);
}

int twMap(thandle_t, void **, toff_t *)
{
    return 0;
}

void twUnmap(thandle_t, void *, toff_t)
{
}

// mode 缺省 "w"（经典 TIFF）；传 "w8" 写 BigTIFF（magic 43，K2③ 巨图夹具用）。
TIFF *openWriter(QFile *file, const QString &path, QByteArray *name,
                 const char *mode = "w")
{
    if (!file->open(QIODevice::ReadWrite)) {
        return nullptr;
    }
    *name = QFile::encodeName(path);
    return TIFFClientOpen(name->constData(), mode, file,
                          twRead, twWrite, twSeek, twClose, twSize, twMap, twUnmap);
}

// 条带 TIFF：8 或 16 bit；spp 3/4；可选 ICC；compression 任意；rowsPerStrip 指定；
// orientation 缺省 1（TOPLEFT），可写 2..8 验证旋转/镜像回落。
QString writeStripTiff(const QString &dir, const QString &name, const QImage &img,
                       int compression, int rowsPerStrip, int spp, int extraSamples,
                       int bitsPerSample = 8, const QByteArray &icc = QByteArray(),
                       int orientation = 1, int predictor = 1, bool bigTiff = false)
{
    const int w = img.width();
    const int h = img.height();
    const QString path = dir + QLatin1Char('/') + name;
    QFile file(path);
    QByteArray cname;
    TIFF *tif = openWriter(&file, path, &cname, bigTiff ? "w8" : "w");
    if (!tif) {
        return QString();
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, uint32_t(w));
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, uint32_t(h));
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t(bitsPerSample));
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t(spp));
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, uint16_t(PHOTOMETRIC_RGB));
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, uint16_t(PLANARCONFIG_CONTIG));
    TIFFSetField(tif, TIFFTAG_COMPRESSION, uint16_t(compression));
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, uint32_t(rowsPerStrip));
    TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, uint16_t(SAMPLEFORMAT_UINT));
    if (predictor > 1) {
        TIFFSetField(tif, TIFFTAG_PREDICTOR, uint16_t(predictor));
    }
    if (orientation != 1) {
        TIFFSetField(tif, TIFFTAG_ORIENTATION, uint16_t(orientation));
    }
    if (spp == 4) {
        uint16_t ex = uint16_t(extraSamples);
        TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, uint16_t(1), &ex);
    }
    if (!icc.isEmpty()) {
        TIFFSetField(tif, TIFFTAG_ICCPROFILE, uint32_t(icc.size()), icc.constData());
    }

    const QImage::Format want = (spp == 4) ? QImage::Format_RGBA8888 : QImage::Format_RGB888;
    const QImage src = (img.format() == want) ? img : img.convertToFormat(want);
    if (bitsPerSample == 8) {
        std::vector<uchar> row(size_t(w) * size_t(spp));
        for (int y = 0; y < h; ++y) {
            std::memcpy(row.data(), src.constScanLine(y), size_t(w) * size_t(spp));
            if (TIFFWriteScanline(tif, row.data(), uint32_t(y), 0) < 0) {
                TIFFClose(tif);
                return QString();
            }
        }
    } else {
        std::vector<uint16_t> row(size_t(w) * size_t(spp));
        for (int y = 0; y < h; ++y) {
            const uchar *line = src.constScanLine(y);
            for (int i = 0; i < w * spp; ++i) {
                row[size_t(i)] = uint16_t(line[i]) * 257u;
            }
            if (TIFFWriteScanline(tif, row.data(), uint32_t(y), 0) < 0) {
                TIFFClose(tif);
                return QString();
            }
        }
    }
    TIFFClose(tif);
    return path;
}

// 分块（tiled）TIFF：RGB8，tileW×tileH 分块，用于验证不抢不撞。
QString writeTiledTiff(const QString &dir, const QString &name, int w, int h,
                       int tileW, int tileH, int compression, bool bigTiff = false)
{
    const QString path = dir + QLatin1Char('/') + name;
    QFile file(path);
    QByteArray cname;
    TIFF *tif = openWriter(&file, path, &cname, bigTiff ? "w8" : "w");
    if (!tif) {
        return QString();
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, uint32_t(w));
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, uint32_t(h));
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t(8));
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t(3));
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, uint16_t(PHOTOMETRIC_RGB));
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, uint16_t(PLANARCONFIG_CONTIG));
    TIFFSetField(tif, TIFFTAG_COMPRESSION, uint16_t(compression));
    TIFFSetField(tif, TIFFTAG_TILEWIDTH, uint32_t(tileW));
    TIFFSetField(tif, TIFFTAG_TILELENGTH, uint32_t(tileH));
    TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, uint16_t(SAMPLEFORMAT_UINT));

    const tmsize_t tsize = TIFFTileSize(tif);
    std::vector<uchar> buf;
    buf.resize(size_t(tsize));
    const int across = (w + tileW - 1) / tileW;
    const int down = (h + tileH - 1) / tileH;
    for (int ty = 0; ty < down; ++ty) {
        for (int tx = 0; tx < across; ++tx) {
            for (int yy = 0; yy < tileH; ++yy) {
                for (int xx = 0; xx < tileW; ++xx) {
                    const size_t idx = (size_t(yy) * size_t(tileW) + size_t(xx)) * 3;
                    buf[idx + 0] = uchar((tx * 13 + xx * 7) & 0xFF);
                    buf[idx + 1] = uchar((ty * 11 + yy * 5) & 0xFF);
                    buf[idx + 2] = uchar((xx * 3 + yy * 17) & 0xFF);
                }
            }
            if (TIFFWriteEncodedTile(tif, uint32_t(ty * across + tx), buf.data(), tsize) < 0) {
                TIFFClose(tif);
                return QString();
            }
        }
    }
    TIFFClose(tif);
    return path;
}

QImage makePattern(int w, int h)
{
    QImage img(w, h, QImage::Format_RGB888);
    for (int y = 0; y < h; ++y) {
        uchar *line = img.scanLine(y);
        for (int x = 0; x < w; ++x) {
            line[x * 3 + 0] = uchar((x * 7 + y * 3) & 0xFF);
            line[x * 3 + 1] = uchar((x * 5 + y * 11) & 0xFF);
            line[x * 3 + 2] = uchar((x * 13 + y * 17) & 0xFF);
        }
    }
    return img;
}

QImage makeRgbaPattern(int w, int h)
{
    QImage img(w, h, QImage::Format_RGBA8888);
    for (int y = 0; y < h; ++y) {
        uchar *line = img.scanLine(y);
        for (int x = 0; x < w; ++x) {
            line[x * 4 + 0] = uchar((x * 3 + y) & 0xFF);
            line[x * 4 + 1] = uchar((x + y * 7) & 0xFF);
            line[x * 4 + 2] = uchar((x * 11 + y * 2) & 0xFF);
            // 左半透明（alpha=0），右半不透明（alpha=255）。
            line[x * 4 + 3] = (x < w / 2) ? 0 : 255;
        }
    }
    return img;
}

// 平滑渐变：预览的盒式降采样应与源坐标颜色基本一致，适合做「不是黑图/不是错位」校验。
QImage makeGradient(int w, int h)
{
    QImage img(w, h, QImage::Format_RGB888);
    const int xDen = qMax(1, w - 1);
    const int yDen = qMax(1, h - 1);
    for (int y = 0; y < h; ++y) {
        uchar *line = img.scanLine(y);
        for (int x = 0; x < w; ++x) {
            line[x * 3 + 0] = uchar(x * 255 / xDen);
            line[x * 3 + 1] = uchar(y * 255 / yDen);
            line[x * 3 + 2] = 96;
        }
    }
    return img;
}

QColorSpace loadAdobeRgb()
{
    QFile f(QStringLiteral(R"(C:\Windows\System32\spool\drivers\color\AdobeRGB1998.icc)"));
    if (f.open(QIODevice::ReadOnly)) {
        return QColorSpace::fromIccProfile(f.readAll());
    }
    return QColorSpace();
}

// 稀疏预览在若干网格点与源图对应坐标的最大通道差；渐变图应很小。
int maxPreviewDiff(const QImage &preview, const QImage &src)
{
    if (preview.isNull() || src.isNull() || preview.width() <= 0 || preview.height() <= 0
        || src.width() <= 0 || src.height() <= 0) {
        return 9999;
    }
    int maxDiff = 0;
    for (int yi = 0; yi < 4; ++yi) {
        const int y = qBound(0, (preview.height() - 1) * yi / 3, preview.height() - 1);
        for (int xi = 0; xi < 4; ++xi) {
            const int x = qBound(0, (preview.width() - 1) * xi / 3, preview.width() - 1);
            const int sx = int(qint64(x) * src.width() / preview.width());
            const int sy = int(qint64(y) * src.height() / preview.height());
            const QColor a = preview.pixelColor(x, y);
            const QColor b = src.pixelColor(qBound(0, sx, src.width() - 1),
                                            qBound(0, sy, src.height() - 1));
            maxDiff = qMax(maxDiff, qAbs(a.red() - b.red()));
            maxDiff = qMax(maxDiff, qAbs(a.green() - b.green()));
            maxDiff = qMax(maxDiff, qAbs(a.blue() - b.blue()));
        }
    }
    return maxDiff;
}

TileStore::Key keyFor(const QString &path)
{
    const QFileInfo fi(path);
    TileStore::Key k;
    k.canonicalPath = fi.canonicalFilePath();
    k.sizeBytes = fi.size();
    k.mtimeSec = fi.lastModified().toSecsSinceEpoch();
    return k;
}

int maxTileDiff(const TileStore::Manifest &m, const QImage &expected, int level = 0)
{
    if (m.levels.size() <= level || expected.isNull()) {
        return 9999;
    }
    const int tilesX = m.levels.at(level).cols;
    const int tilesY = m.levels.at(level).rows;
    const int kt = TileStore::kTileSize;
    int maxDiff = 0;
    QString err;
    for (int ty = 0; ty < tilesY; ++ty) {
        for (int tx = 0; tx < tilesX; ++tx) {
            const QImage tile = TileStore::readTile(m, level, tx, ty, &err);
            if (tile.isNull()) {
                return 9999;
            }
            const int x0 = tx * kt;
            const int y0 = ty * kt;
            for (int y = 0; y < tile.height(); ++y) {
                for (int x = 0; x < tile.width(); ++x) {
                    const QColor a = tile.pixelColor(x, y);
                    const QColor b = expected.pixelColor(x0 + x, y0 + y);
                    maxDiff = qMax(maxDiff, qAbs(a.red() - b.red()));
                    maxDiff = qMax(maxDiff, qAbs(a.green() - b.green()));
                    maxDiff = qMax(maxDiff, qAbs(a.blue() - b.blue()));
                    if (tile.hasAlphaChannel()) {
                        maxDiff = qMax(maxDiff, qAbs(a.alpha() - b.alpha()));
                    }
                }
            }
        }
    }
    return maxDiff;
}

// 两个 manifest 同层瓦片逐字节一致（用于「直读旁路 == 常规路径」等价性）。
bool tilesIdentical(const TileStore::Manifest &a, const TileStore::Manifest &b, int level)
{
    if (a.levels.size() <= level || b.levels.size() <= level) {
        return false;
    }
    if (a.levels.at(level).cols != b.levels.at(level).cols
        || a.levels.at(level).rows != b.levels.at(level).rows) {
        return false;
    }
    QString err;
    for (int ty = 0; ty < a.levels.at(level).rows; ++ty) {
        for (int tx = 0; tx < a.levels.at(level).cols; ++tx) {
            const QImage ta = TileStore::readTile(a, level, tx, ty, &err);
            const QImage tb = TileStore::readTile(b, level, tx, ty, &err);
            if (ta.isNull() || tb.isNull() || ta.size() != tb.size()
                || ta.format() != tb.format()) {
                return false;
            }
            for (int y = 0; y < ta.height(); ++y) {
                const int bytes = ta.width() * (ta.format() == QImage::Format_RGBA8888 ? 4 : 3);
                if (std::memcmp(ta.constScanLine(y), tb.constScanLine(y), size_t(bytes)) != 0) {
                    return false;
                }
            }
        }
    }
    return true;
}

PyramidInfo baseEligibleInfo()
{
    PyramidInfo info;
    info.valid = true;
    info.tiled = false;
    info.multiPage = false;
    info.width = 4000;
    info.height = 3000;
    info.bitsPerSample = 8;
    info.samplesPerPixel = 3;
    info.photometric = 2;          // RGB
    info.planarConfig = 1;         // CONTIG
    info.sampleFormat = 1;         // UINT
    info.extraSamples = -1;
    info.compression = 5;          // LZW
    PyramidLevel lv;
    lv.width = 4000;
    lv.height = 3000;
    info.levels.append(lv);
    return info;
}

} // namespace

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);

    // GUI 预览状态回归的隔离夹具：9000×8000 LZW 条带 TIFF（wantsOverview 为真，
    // 走 openTiledStore 冷 miss 路径）。只写测试工作目录，不碰真实素材。
    if (argc >= 3 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--make-preview-fixture")) {
        const QString out = QString::fromLocal8Bit(argv[2]);
        QDir().mkpath(QFileInfo(out).absolutePath());
        const QImage img = makeGradient(9000, 8000);
        const QString path = writeStripTiff(QFileInfo(out).absolutePath(),
                                            QFileInfo(out).fileName(), img, 5, 16, 3, -1);
        return path.isEmpty() ? 1 : 0;
    }

    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    if (!tmp.isValid()) {
        std::printf("tiffstriptile.pure: FAIL (no temp)\n");
        return 1;
    }
    TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v2"));

    // ---------- 1. stripTileEligible 纯函数矩阵 ----------
    {
        using PyramidMath::stripTileEligible;
        const PyramidInfo base = baseEligibleInfo();
        CHECK(stripTileEligible(base, true));
        CHECK(stripTileEligible(base, false));   // 无 ICC：useIcc 不影响

        // 四种压缩 + 8bit RGB 全 true
        for (int comp : {1, 5, 8, 32773, 32946}) {
            PyramidInfo p = base;
            p.compression = comp;
            CHECK(stripTileEligible(p, true));
        }
        // 8bit RGBA（UNASSALPHA）true
        {
            PyramidInfo p = base;
            p.samplesPerPixel = 4;
            p.extraSamples = 2;
            CHECK(stripTileEligible(p, true));
        }
        // tiled 归 PyramidEngine → false
        {
            PyramidInfo p = base;
            p.tiled = true;
            CHECK(!stripTileEligible(p, true));
        }
        // multiPage → false
        {
            PyramidInfo p = base;
            p.multiPage = true;
            CHECK(!stripTileEligible(p, true));
        }
        // levels != 1 → false
        {
            PyramidInfo p = base;
            p.levels.clear();
            CHECK(!stripTileEligible(p, true));
            PyramidInfo q = base;
            q.levels.append(PyramidLevel());
            CHECK(!stripTileEligible(q, true));
        }
        // 16bit / 浮点 → false
        {
            PyramidInfo p = base;
            p.bitsPerSample = 16;
            CHECK(!stripTileEligible(p, true));
            PyramidInfo f = base;
            f.sampleFormat = 3;   // IEEEFP
            CHECK(!stripTileEligible(f, true));
        }
        // CMYK / YCbCr / Palette 光度学 → false（这里用非 RGB 值代表）
        for (int photo : {5, 6, 3}) {
            PyramidInfo p = base;
            p.photometric = photo;
            CHECK(!stripTileEligible(p, true));
        }
        // PLANARCONFIG_SEPARATE → false
        {
            PyramidInfo p = base;
            p.planarConfig = 2;
            CHECK(!stripTileEligible(p, true));
        }
        // OJPEG / JPEG-in-TIFF → false
        {
            PyramidInfo p = base;
            p.compression = 6;
            CHECK(!stripTileEligible(p, true));
            PyramidInfo j = base;
            j.compression = 7;
            CHECK(!stripTileEligible(j, true));
        }
        // spp==4 预乘 ASSOCALPHA / 未知通道 → false
        {
            PyramidInfo p = base;
            p.samplesPerPixel = 4;
            p.extraSamples = 1;   // ASSOCALPHA
            CHECK(!stripTileEligible(p, true));
            PyramidInfo u = base;
            u.samplesPerPixel = 4;
            u.extraSamples = -1;
            CHECK(!stripTileEligible(u, true));
        }
        // 带非 sRGB ICC：useIcc=true 才进，false 回落
        {
            PyramidInfo p = base;
            p.hasIcc = true;
            CHECK(stripTileEligible(p, true));
            CHECK(!stripTileEligible(p, false));
        }
        // spp 非 3/4 → false
        {
            PyramidInfo p = base;
            p.samplesPerPixel = 1;
            CHECK(!stripTileEligible(p, true));
        }
        // Orientation 2/3/4（镜像/180°，不转置）→ 可流式建层，方向在显示层表达
        for (uint16_t orient : {2, 3, 4}) {
            PyramidInfo p = base;
            p.orientation = orient;
            CHECK(stripTileEligible(p, true));
        }
        // Orientation 5..8（含 90° 转置）→ false：必须回落整图
        for (uint16_t orient : {5, 6, 7, 8}) {
            PyramidInfo p = base;
            p.orientation = orient;
            CHECK(!stripTileEligible(p, true));
        }
        // 缺省 / 显式 TOPLEFT(1) → true
        {
            PyramidInfo p = base;
            p.orientation = 1;
            CHECK(stripTileEligible(p, true));
        }
    }

    // ---------- 2. 四种压缩 200×150 RGB：L0 逐字节等于源 ----------
    {
        const QImage img = makePattern(200, 150);
        struct Case { const char *name; int comp; } cases[] = {
            { "none.tif", 1 },
            { "lzw.tif", 5 },
            { "deflate.tif", 8 },
            { "packbits.tif", 32773 },
        };
        for (const Case &c : cases) {
            const QString path = writeStripTiff(tmp.path(), QString::fromLatin1(c.name), img,
                                                c.comp, 32, 3, -1);
            CHECK(!path.isEmpty());
            if (path.isEmpty()) {
                continue;
            }
            const TileRowPump::SourceInfo info = TileRowPump::probe(path, true);
            CHECK(info.valid);
            CHECK(info.format == TileRowPump::Format::Tiff);
            CHECK(info.eligible);
            CHECK(info.requiredChannels == 3);

            QString err;
            CHECK(TileBuilder::build(path, nullptr, &err));
            CHECK(err.isEmpty());
            TileStore::Manifest m;
            CHECK(TileStore::load(keyFor(path), &m));
            CHECK(m.complete);
            CHECK(m.l0Complete);
            CHECK(m.channels == 3);
            const int diff = maxTileDiff(m, img, 0);
            std::printf("%s L0 diff = %d\n", c.name, diff);
            CHECK(diff == 0);
            // L1 也应存在且非空
            CHECK(m.levels.size() >= 2);
        }
    }

    // ---------- 3. 单条带未压缩直读旁路（rps==height，奇数高度 300×257） ----------
    {
        const QImage img = makePattern(300, 257);
        const QString bypassPath = writeStripTiff(tmp.path(), QStringLiteral("bypass-none.tif"),
                                                  img, 1, 257, 3, -1);
        const QString normalPath = writeStripTiff(tmp.path(), QStringLiteral("normal-lzw.tif"),
                                                  img, 5, 16, 3, -1);
        CHECK(!bypassPath.isEmpty());
        CHECK(!normalPath.isEmpty());
        if (!bypassPath.isEmpty() && !normalPath.isEmpty()) {
            QString err;
            CHECK(TileBuilder::build(bypassPath, nullptr, &err));
            CHECK(err.isEmpty());
            CHECK(TileBuilder::build(normalPath, nullptr, &err));
            CHECK(err.isEmpty());

            TileStore::Manifest mb;
            TileStore::Manifest mn;
            CHECK(TileStore::load(keyFor(bypassPath), &mb));
            CHECK(TileStore::load(keyFor(normalPath), &mn));
            CHECK(mb.complete);
            CHECK(mb.channels == 3);
            const int diff = maxTileDiff(mb, img, 0);
            std::printf("bypass-none L0 diff = %d\n", diff);
            CHECK(diff == 0);
            // L1 与常规 LZW 路径逐字节一致（等价性）。
            CHECK(tilesIdentical(mb, mn, 0));
            CHECK(tilesIdentical(mb, mn, 1));
        }
    }

    // ---------- 4. 8bit RGBA（UNASSALPHA）透明区 ----------
    {
        const QImage img = makeRgbaPattern(400, 300);
        const QString path = writeStripTiff(tmp.path(), QStringLiteral("rgba.tif"), img,
                                            5, 32, 4, EXTRASAMPLE_UNASSALPHA);
        CHECK(!path.isEmpty());
        if (!path.isEmpty()) {
            const TileRowPump::SourceInfo info = TileRowPump::probe(path, true);
            CHECK(info.eligible);
            CHECK(info.requiredChannels == 4);

            QString err;
            CHECK(TileBuilder::build(path, nullptr, &err));
            CHECK(err.isEmpty());
            TileStore::Manifest m;
            CHECK(TileStore::load(keyFor(path), &m));
            CHECK(m.complete);
            CHECK(m.channels == 4);
            const int diff = maxTileDiff(m, img, 0);
            std::printf("rgba L0 diff = %d\n", diff);
            CHECK(diff == 0);
            // 透明区 alpha==0，不透明区 alpha==255
            QString terr;
            const QImage tile = TileStore::readTile(m, 0, 0, 0, &terr);
            CHECK(!tile.isNull());
            if (!tile.isNull()) {
                CHECK(tile.hasAlphaChannel());
                CHECK(tile.pixelColor(0, 0).alpha() == 0);            // 左上：透明
                CHECK(tile.pixelColor(tile.width() - 1, 0).alpha() == 255);  // 右上：不透明
            }
        }
    }

    // ---------- 4b. 冷 miss 早帧：稀疏预览先回投，随后全量遍像素不变 ----------
    struct PreviewCapture
    {
        int calls = 0;
        bool buildReturned = false;
        bool sawEarly = false;
        QImage first;
        QImage last;
        void add(const QImage &img)
        {
            if (calls == 0) {
                first = img;
            }
            last = img;
            if (!buildReturned) {
                sawEarly = true;
            }
            ++calls;
        }
    };

    {
        // 奇数高度 + 多行条带：最后一条带不足 16 行，预览/全量都要覆盖到。
        const QImage img = makeGradient(4000, 6007);
        const QString path = writeStripTiff(tmp.path(), QStringLiteral("preview-lzw-odd.tif"),
                                            img, 5, 16, 3, -1);
        CHECK(!path.isEmpty());
        if (!path.isEmpty()) {
            PreviewCapture cap;
            QString err;
            const bool ok = TileBuilder::build(
                path, nullptr, &err,
                [&cap](const QImage &preview) { cap.add(preview); },
                true, QSize(1024, 768));
            cap.buildReturned = true;
            CHECK(ok);
            CHECK(err.isEmpty());
            CHECK(cap.sawEarly);
            CHECK(cap.calls >= 1);
            CHECK(!cap.first.isNull());
            CHECK(cap.first.text(QStringLiteral("soleview/previewKind"))
                  == QLatin1String("tiff-sparse"));
            CHECK(cap.first.text(QStringLiteral("soleview/sourceWidth")) == QLatin1String("4000"));
            CHECK(cap.first.text(QStringLiteral("soleview/sourceHeight")) == QLatin1String("6007"));
            CHECK(cap.first.width() > 0 && cap.first.width() <= 1024);
            CHECK(cap.first.height() > 0 && cap.first.height() <= 320);
            const int pDiff = maxPreviewDiff(cap.first, img);
            std::printf("sparse preview size=%dx%d diff=%d calls=%d\n",
                        cap.first.width(), cap.first.height(), pDiff, cap.calls);
            CHECK(pDiff <= 10);   // 渐变图上盒式采样与源坐标颜色应基本一致

            TileStore::Manifest m;
            CHECK(TileStore::load(keyFor(path), &m));
            CHECK(m.complete);
            const int diff = maxTileDiff(m, img, 0);
            std::printf("preview-lzw-odd L0 diff = %d\n", diff);
            CHECK(diff == 0);

            // 同一路径去掉预览缓存后再建一次：L0 仍逐字节等于源，证明缓存复用
            // 没有偷换行/错位。
            CHECK(TileStore::remove(keyFor(path)));
            PreviewCapture none;
            QString err2;
            CHECK(TileBuilder::build(path, nullptr, &err2,
                                     [&none](const QImage &preview) { none.add(preview); },
                                     true, QSize(1024, 768)));
            CHECK(none.sawEarly);
            TileStore::Manifest m2;
            CHECK(TileStore::load(keyFor(path), &m2));
            CHECK(m2.complete);
            const int diff2 = maxTileDiff(m2, img, 0);
            std::printf("preview-lzw-odd rebuild L0 diff = %d\n", diff2);
            CHECK(diff2 == 0);
        }
    }

    {
        // 真实大图是 LZW + Predictor=2：预览缓存的行必须与全量遍同口径，
        // 否则缓存复用会把水平差分留在 L0 里。
        const QImage img = makeGradient(3000, 4003);
        const QString path = writeStripTiff(tmp.path(), QStringLiteral("preview-lzw-pred2.tif"),
                                            img, 5, 16, 3, -1, 8, QByteArray(), 1, 2);
        CHECK(!path.isEmpty());
        if (!path.isEmpty()) {
            PreviewCapture cap;
            QString err;
            const bool ok = TileBuilder::build(
                path, nullptr, &err,
                [&cap](const QImage &preview) { cap.add(preview); },
                true, QSize(1024, 768));
            cap.buildReturned = true;
            CHECK(ok);
            CHECK(err.isEmpty());
            CHECK(cap.sawEarly);
            CHECK(!cap.first.isNull());
            CHECK(cap.first.text(QStringLiteral("soleview/previewKind"))
                  == QLatin1String("tiff-sparse"));
            const int pDiff = maxPreviewDiff(cap.first, img);
            std::printf("predictor2 preview diff = %d\n", pDiff);
            CHECK(pDiff <= 10);

            TileStore::Manifest m;
            CHECK(TileStore::load(keyFor(path), &m));
            CHECK(m.complete);
            const int diff = maxTileDiff(m, img, 0);
            std::printf("predictor2 L0 diff = %d\n", diff);
            CHECK(diff == 0);
        }
    }

    {
        // 单条带未压缩（potw1849a 同型）：libtiff 可能把单条带 chop 成 1 行条带；
        // 预览只按有界行读取/缓存（最多 320 行、几十 MiB），绝不申请整条带/整图。
        const QImage img = makeGradient(4000, 3007);
        const QString path = writeStripTiff(tmp.path(), QStringLiteral("preview-bypass.tif"),
                                            img, 1, 3007, 3, -1);
        CHECK(!path.isEmpty());
        if (!path.isEmpty()) {
            PreviewCapture cap;
            QString err;
            const bool ok = TileBuilder::build(
                path, nullptr, &err,
                [&cap](const QImage &preview) { cap.add(preview); },
                true, QSize(1024, 768));
            cap.buildReturned = true;
            CHECK(ok);
            CHECK(err.isEmpty());
            CHECK(cap.sawEarly);
            CHECK(!cap.first.isNull());
            CHECK(cap.first.text(QStringLiteral("soleview/previewKind"))
                  == QLatin1String("tiff-sparse"));
            const double cacheMiB =
                cap.first.text(QStringLiteral("soleview/previewCacheMiB")).toDouble();
            std::printf("preview-bypass cache_mib=%.1f calls=%d\n", cacheMiB, cap.calls);
            CHECK(cacheMiB >= 0.0 && cacheMiB <= 20.0);
            CHECK(maxPreviewDiff(cap.first, img) <= 10);

            TileStore::Manifest m;
            CHECK(TileStore::load(keyFor(path), &m));
            CHECK(m.complete);
            const int diff = maxTileDiff(m, img, 0);
            std::printf("preview-bypass L0 diff = %d\n", diff);
            CHECK(diff == 0);
        }
    }

    {
        // 取消：预览循环入口即退出，不得回投早帧；全量遍仍按既有取消收口。
        const QImage img = makeGradient(4000, 3007);
        const QString path = writeStripTiff(tmp.path(), QStringLiteral("preview-cancel.tif"),
                                            img, 5, 16, 3, -1);
        CHECK(!path.isEmpty());
        if (!path.isEmpty()) {
            PreviewCapture cap;
            std::atomic<bool> cancel{true};
            QString err;
            const bool ok = TileBuilder::build(
                path, &cancel, &err,
                [&cap](const QImage &preview) { cap.add(preview); },
                true, QSize(1024, 768));
            CHECK(!ok);
            CHECK(err == QLatin1String("cancelled"));
            CHECK(cap.calls == 0);
        }
    }

    {
        // ICC 图也要早帧：预览先按源 profile 采样，再用同一 ICC 转 sRGB；最终
        // 全量遍仍按每带转换，色彩语义一致。
        const QColorSpace adobe = loadAdobeRgb();
        if (!adobe.isValid()) {
            std::fprintf(stderr, "NOTE: AdobeRGB profile 不可用，跳过 ICC 预览用例\n");
        } else {
            const QImage img = makeGradient(1000, 800);
            const QString path = writeStripTiff(tmp.path(), QStringLiteral("preview-icc.tif"),
                                                img, 5, 16, 3, -1, 8, adobe.iccProfile());
            CHECK(!path.isEmpty());
            if (!path.isEmpty()) {
                PreviewCapture cap;
                QString err;
                const bool ok = TileBuilder::build(
                    path, nullptr, &err,
                    [&cap](const QImage &preview) { cap.add(preview); },
                    true, QSize(1024, 768));
                CHECK(ok);
                CHECK(err.isEmpty());
                CHECK(cap.sawEarly);
                CHECK(!cap.first.isNull());
                CHECK(cap.first.text(QStringLiteral("soleview/previewKind"))
                      == QLatin1String("tiff-sparse"));
                // 预览中心色应接近「源中心色经同一 AdobeRGB→sRGB」的结果。
                QImage ref = img;
                ref.setColorSpace(adobe);
                ref.convertToColorSpace(QColorSpace::SRgb);
                const int px = cap.first.width() / 2;
                const int py = cap.first.height() / 2;
                const int sx = int(qint64(px) * img.width() / cap.first.width());
                const int sy = int(qint64(py) * img.height() / cap.first.height());
                const QColor a = cap.first.pixelColor(px, py);
                const QColor b = ref.pixelColor(qBound(0, sx, ref.width() - 1),
                                                qBound(0, sy, ref.height() - 1));
                const int cdiff = qMax(qMax(qAbs(a.red() - b.red()),
                                            qAbs(a.green() - b.green())),
                                       qAbs(a.blue() - b.blue()));
                std::printf("preview-icc color diff = %d calls=%d\n", cdiff, cap.calls);
                CHECK(cdiff <= 8);
            }
        }
    }

    {
        // 大条带（单条带解码 > 8 MiB）但有多条带：整条缓存放不进预算，改走「条带
        // 首行抽样」——只解每条带的第一行，libtiff 只驻留该条带的压缩数据，
        // 解码后十几 MiB 的整条带从不进内存。首帧照回；本图灰度随 y 单调，
        // 可直接核对预览两行确实来自各条带首行。
        // 4000×2048 RGB、deflate、每带 1024 行 → 单条带 11.7 MiB > 8 MiB，共 2 条。
        QImage img(4000, 2048, QImage::Format_RGB888);
        for (int y = 0; y < img.height(); ++y) {
            std::memset(img.scanLine(y), uchar(y * 255 / (img.height() - 1)),
                        size_t(img.width()) * 3);
        }
        const QString path = writeStripTiff(tmp.path(), QStringLiteral("preview-bigstrip.tif"),
                                            img, 8, 1024, 3, -1);
        CHECK(!path.isEmpty());
        if (!path.isEmpty()) {
            PreviewCapture cap;
            QString err;
            const bool ok = TileBuilder::build(
                path, nullptr, &err,
                [&cap](const QImage &preview) { cap.add(preview); },
                true, QSize(1024, 768));
            cap.buildReturned = true;
            CHECK(ok);
            CHECK(err.isEmpty());
            CHECK(cap.sawEarly);
            CHECK(!cap.first.isNull());
            CHECK(cap.first.text(QStringLiteral("soleview/previewKind"))
                  == QLatin1String("tiff-sparse"));
            CHECK(cap.first.text(QStringLiteral("soleview/previewStrips"))
                  == QLatin1String("2"));
            // 首行抽样不缓存整条带，缓存字节必须是 0。
            CHECK(cap.first.text(QStringLiteral("soleview/previewCacheMiB"))
                  == QLatin1String("0.0"));
            CHECK(cap.first.height() == 2);   // 每条带一行
            const int midX = cap.first.width() / 2;
            const int top = cap.first.pixelColor(midX, 0).red();
            const int bot = cap.first.pixelColor(midX, 1).red();
            std::printf("bigstrip preview %dx%d top=%d bot=%d\n",
                        cap.first.width(), cap.first.height(), top, bot);
            CHECK(qAbs(top - 0) <= 2);       // 源第 0 行
            CHECK(qAbs(bot - 127) <= 2);     // 源第 1024 行 = 255*1024/2047
            CHECK(maxPreviewDiff(cap.first, img) <= 10);

            TileStore::Manifest m;
            CHECK(TileStore::load(keyFor(path), &m));
            CHECK(m.complete);
            const int diff = maxTileDiff(m, img, 0);
            std::printf("preview-bigstrip L0 diff = %d\n", diff);
            CHECK(diff == 0);
        }
    }

    {
        // 单条带 + 大解码（deflate 一整条 24.6 MiB）：采样要覆盖到图底就得顺序解完
        // 整条带 = 全量遍同价，提前解只会让冷开翻倍 → 不做早帧。全量遍与末尾总览照常。
        QImage img(4000, 2048, QImage::Format_RGB888);
        for (int y = 0; y < img.height(); ++y) {
            std::memset(img.scanLine(y), uchar(y * 255 / (img.height() - 1)),
                        size_t(img.width()) * 3);
        }
        const QString path = writeStripTiff(tmp.path(),
                                            QStringLiteral("preview-bigstrip-single.tif"),
                                            img, 8, 2048, 3, -1);
        CHECK(!path.isEmpty());
        if (!path.isEmpty()) {
            PreviewCapture cap;
            QString err;
            const bool ok = TileBuilder::build(
                path, nullptr, &err,
                [&cap](const QImage &preview) { cap.add(preview); },
                true, QSize(1024, 768));
            cap.buildReturned = true;
            CHECK(ok);
            CHECK(err.isEmpty());
            // 末尾总览本身就在 build 返回前回投，不能用 sawEarly 判早帧；
            // 这里只能是「仅一次回投，且不是稀疏预览」。
            CHECK(cap.calls == 1);
            CHECK(cap.first.text(QStringLiteral("soleview/previewKind")).isEmpty());
        }
    }

    // ---------- 5. 分块 TIFF：PyramidEngine 接管、stripTileEligible 拒绝 ----------
    {
        const QString path = writeTiledTiff(tmp.path(), QStringLiteral("tiled8192.tif"),
                                            8192, 8192, 512, 512, 5);
        CHECK(!path.isEmpty());
        if (!path.isEmpty()) {
            auto engine = PyramidEngine::create(path);
            CHECK(engine != nullptr);
            if (engine) {
                CHECK(engine->info().tiled);
                CHECK(engine->isEligible());
                CHECK(!PyramidMath::stripTileEligible(engine->info(), true));
            }
            const TileRowPump::SourceInfo info = TileRowPump::probe(path, true);
            CHECK(info.format == TileRowPump::Format::Tiff);
            CHECK(!info.eligible);   // tiled 交 PyramidEngine
            QString err;
            CHECK(!TileBuilder::build(path, nullptr, &err));
            CHECK(err.startsWith(QStringLiteral("not-eligible")));
            // 不产生瓦片目录
            CHECK(!QFileInfo::exists(TileStore::storeDir(keyFor(path))));
        }
    }

    // ---------- 6. 截断 TIFF：失败且不写 complete=1 ----------
    {
        const QImage img = makePattern(600, 400);
        const QString full = writeStripTiff(tmp.path(), QStringLiteral("trunc-src.tif"), img,
                                            1, 400, 3, -1);   // 单条带未压缩
        CHECK(!full.isEmpty());
        if (!full.isEmpty()) {
            QFile f(full);
            CHECK(f.open(QIODevice::ReadOnly));
            const QByteArray bytes = f.readAll();
            f.close();
            CHECK(bytes.size() > 1024);
            const QByteArray cut = bytes.left(bytes.size() * 2 / 3);
            const QString path = tmp.path() + QStringLiteral("/truncated.tif");
            QFile out(path);
            CHECK(out.open(QIODevice::WriteOnly));
            CHECK(out.write(cut) == cut.size());
            out.close();

            QString err;
            PreviewCapture cap;
            const bool ok = TileBuilder::build(
                path, nullptr, &err,
                [&cap](const QImage &preview) { cap.add(preview); },
                true, QSize(1024, 768));
            CHECK(!ok);
            CHECK(!err.isEmpty());
            CHECK(cap.calls == 0);   // 坏图不得回投早帧
            TileStore::Manifest m;
            CHECK(!TileStore::load(keyFor(path), &m) || !m.complete);
            std::printf("truncated build err = %s\n", err.toUtf8().constData());
        }
    }

    // ---------- 7. 16bit TIFF：probe 拒绝、build 失败（回落） ----------
    {
        const QImage img = makePattern(200, 150);
        const QString path = writeStripTiff(tmp.path(), QStringLiteral("rgb16.tif"), img,
                                            1, 16, 3, -1, 16);
        CHECK(!path.isEmpty());
        if (!path.isEmpty()) {
            const TileRowPump::SourceInfo info = TileRowPump::probe(path, true);
            CHECK(info.valid);
            CHECK(!info.eligible);
            QString err;
            CHECK(!TileBuilder::build(path, nullptr, &err));
            CHECK(err.startsWith(QStringLiteral("not-eligible")));
        }
    }

    // ---------- 8. 带 TIFFTAG_ORIENTATION=6 的条带 TIFF：probe 拒绝、build 不建瓦片 ----------
    {
        const QImage img = makePattern(200, 150);
        const QString path = writeStripTiff(tmp.path(), QStringLiteral("orient6.tif"), img,
                                            5, 32, 3, -1, 8, QByteArray(), 6);
        CHECK(!path.isEmpty());
        if (!path.isEmpty()) {
            const TileRowPump::SourceInfo info = TileRowPump::probe(path, true);
            CHECK(info.valid);
            CHECK(info.format == TileRowPump::Format::Tiff);
            CHECK(!info.eligible);   // Orientation=6 必须回落整图

            QString err;
            CHECK(!TileBuilder::build(path, nullptr, &err));
            CHECK(err.startsWith(QStringLiteral("not-eligible")));
            // 不写 complete=1，也不应产生瓦片目录
            TileStore::Manifest m;
            CHECK(!TileStore::load(keyFor(path), &m) || !m.complete);
            CHECK(!QFileInfo::exists(TileStore::storeDir(keyFor(path))));
        }
    }

    // ---------- 8b. ORIENTATION 2/3/4 的条带 TIFF：像素原样建瓦片（显示层镜像） ----------
    {
        const QImage img = makePattern(400, 300);
        for (int orient : { 2, 3, 4 }) {
            const QString name = QStringLiteral("orient%1.tif").arg(orient);
            const QString path = writeStripTiff(tmp.path(), name, img, 5, 32, 3, -1, 8,
                                                QByteArray(), orient);
            CHECK(!path.isEmpty());
            if (path.isEmpty()) {
                continue;
            }
            const TileRowPump::SourceInfo info = TileRowPump::probe(path, true);
            CHECK(info.valid);
            CHECK(info.format == TileRowPump::Format::Tiff);
            CHECK(info.orientation == orient);
            CHECK(info.eligible);   // 2/3/4 由显示层项目变换表达
            QString err;
            CHECK(TileBuilder::build(path, nullptr, &err));
            CHECK(err.isEmpty());
            TileStore::Manifest m;
            CHECK(TileStore::load(keyFor(path), &m));
            CHECK(m.complete);
            const int diff = maxTileDiff(m, img, 0);
            std::printf("orient%d L0 diff = %d\n", orient, diff);
            CHECK(diff == 0);   // 存储层不做方向，逐字节等于源
        }
    }

    // ---------- 9. 层数上限提到 8 + chooseMinDiskLevel 纯函数矩阵 ----------
    {
        CHECK(TileStore::kMaxLevels == 8);
        CHECK(TileBuilder::kMaxLevels == TileStore::kMaxLevels);
        // 32000×9038（最小边 9038）仍在第 6 层停；40000×30131（12 亿像素）能到 8 层。
        CHECK(TileBuilder::levelCountFor(QSize(32000, 9038)) == 6);
        CHECK(TileBuilder::levelCountFor(QSize(40000, 30131)) == 8);
        CHECK(TileBuilder::levelCountFor(QSize(1200, 900)) == 3);

        const qint64 gib = qint64(1) << 30;
        // eso1242a 同型：8 层 3ch 1 GiB → 从 L2 起全量落盘（L0/L1 按需）。
        CHECK(TileBuilder::chooseMinDiskLevel(QSize(40000, 30131), 8, 3, gib, true) == 2);
        // 常规大图：96 MP 3ch 384 MB → 全层落盘（行为零回退）。
        CHECK(TileBuilder::chooseMinDiskLevel(QSize(12000, 8000), 6, 3,
                                              qint64(384) << 20, true) == 0);
        // 不支持按需流式（PNG/JPEG/BMP）→ 永远全层落盘。
        CHECK(TileBuilder::chooseMinDiskLevel(QSize(40000, 30131), 8, 3, gib, false) == 0);
        // 预算未知 / 单层 / 非正预算 → 0。
        CHECK(TileBuilder::chooseMinDiskLevel(QSize(40000, 30131), 8, 3, 0, true) == 0);
        CHECK(TileBuilder::chooseMinDiskLevel(QSize(40000, 30131), 1, 3, gib, true) == 0);
        CHECK(TileBuilder::chooseMinDiskLevel(QSize(40000, 30131), 8, 3, -1, true) == 0);
        // 小图 + 极小预算：切到最粗一层（levels - 1）。
        CHECK(TileBuilder::chooseMinDiskLevel(QSize(1200, 900), 3, 3, 1, true) == 2);
        // 1200×900 3ch：4,000,000 B → L1 起落盘；400,000 B → L2 起落盘。
        CHECK(TileBuilder::chooseMinDiskLevel(QSize(1200, 900), 3, 3, 4000000, true) == 1);
        CHECK(TileBuilder::chooseMinDiskLevel(QSize(1200, 900), 3, 3, 400000, true) == 2);
    }

    // ---------- 10. BigTIFF（magic 43）：条带建层与分块接管 ----------
    {
        // 10a. 条带 BigTIFF（RGB8 LZW rps=16）：probe + build + L0 逐字节等于源。
        const QImage img = makePattern(600, 400);
        const QString path = writeStripTiff(tmp.path(), QStringLiteral("bigtiff-strip.tif"), img,
                                            5, 16, 3, -1, 8, QByteArray(), 1, 1, true);
        CHECK(!path.isEmpty());
        if (!path.isEmpty()) {
            {
                QFile f(path);
                CHECK(f.open(QIODevice::ReadOnly));
                const QByteArray head = f.read(4);
                f.close();
                CHECK(head.size() == 4);
                // BigTIFF：前两字节仍是字节序，第三/四字节是 43（0x2B）。
                CHECK(uchar(head.at(2)) == 43 || uchar(head.at(3)) == 43);
            }
            const TileRowPump::SourceInfo info = TileRowPump::probe(path, true);
            CHECK(info.valid);
            CHECK(info.format == TileRowPump::Format::Tiff);
            CHECK(info.eligible);
            CHECK(info.size() == QSize(600, 400));
            QString err;
            CHECK(TileBuilder::build(path, nullptr, &err));
            CHECK(err.isEmpty());
            TileStore::Manifest m;
            CHECK(TileStore::load(keyFor(path), &m));
            CHECK(m.complete);
            CHECK(m.l0Complete);
            const int diff = maxTileDiff(m, img, 0);
            std::printf("bigtiff-strip L0 diff = %d\n", diff);
            CHECK(diff == 0);
        }

        // 10b. 分块 BigTIFF：PyramidEngine 接管，readTile 像素正确。
        const QString tiled = writeTiledTiff(tmp.path(), QStringLiteral("bigtiff-tiled.tif"),
                                             8192, 8192, 256, 256, 5, true);
        CHECK(!tiled.isEmpty());
        if (!tiled.isEmpty()) {
            {
                QFile f(tiled);
                CHECK(f.open(QIODevice::ReadOnly));
                const QByteArray head = f.read(4);
                f.close();
                CHECK(head.size() == 4);
                CHECK(uchar(head.at(2)) == 43 || uchar(head.at(3)) == 43);
            }
            auto engine = PyramidEngine::create(tiled);
            CHECK(engine != nullptr);
            if (engine) {
                CHECK(engine->info().tiled);
                CHECK(engine->isEligible());
                const QImage tile = engine->readTile(0, 0, 0);
                CHECK(!tile.isNull());
                CHECK(tile.size() == QSize(256, 256));
                // 分块写入的确定性图案：p(x, y) = (x*7, y*5, x*3 + y*17)（tile 0/0）。
                CHECK(tile.pixelColor(0, 0) == QColor(0, 0, 0));
                CHECK(tile.pixelColor(5, 7) == QColor(35, 35, 134));
                // 公式直接算：(255*7, 255*5, 255*3+255*17) & 0xFF = (249, 251, 236)。
                CHECK(tile.pixelColor(255, 255) == QColor(249, 251, 236));
            }
        }
    }

    // ---------- 11. 阈值门控多线程条带解码：与单线程建层逐字节等价 ----------
    {
        // 6 行提示：把 MT 阈值压到 1 px，小夹具也能走到 QtConcurrent 分支。
        struct MtThresholdReset
        {
            ~MtThresholdReset() { TileRowPump::TiffStripRowPump::setTestMtMinPixels(0); }
        } mtReset;

        struct Case
        {
            const char *name;   // 文件名前缀
            int comp;           // 压缩
            int spp;            // 3 / 4
            int predictor;      // 1 / 2
            int rps;            // rowsPerStrip
        } cases[] = {
            { "mt-lzw-pred2", 5, 3, 2, 3 },
            { "mt-deflate", 8, 3, 2, 3 },
            { "mt-rgba", 5, 4, 1, 3 },
        };
        // 奇数高度 517：条带（rps=3）与 256 行带全程错位，覆盖跨带续读。
        const int w = 600;
        const int h = 517;
        for (const Case &c : cases) {
            const QImage img = (c.spp == 4) ? makeRgbaPattern(w, h) : makePattern(w, h);
            const QString suffix = QString::fromLatin1(c.name);
            // MT 版（阈值 1 px）与单线程版（默认 16 MP）内容完全相同、路径不同。
            TileRowPump::TiffStripRowPump::setTestMtMinPixels(1);
            const QString mtPath = writeStripTiff(tmp.path(), suffix + QStringLiteral("-mt.tif"),
                                                 img, c.comp, c.rps, c.spp,
                                                 c.spp == 4 ? EXTRASAMPLE_UNASSALPHA : -1,
                                                 8, QByteArray(), 1, c.predictor);
            TileRowPump::TiffStripRowPump::setTestMtMinPixels(0);
            const QString stPath = writeStripTiff(tmp.path(), suffix + QStringLiteral("-st.tif"),
                                                 img, c.comp, c.rps, c.spp,
                                                 c.spp == 4 ? EXTRASAMPLE_UNASSALPHA : -1,
                                                 8, QByteArray(), 1, c.predictor);
            CHECK(!mtPath.isEmpty());
            CHECK(!stPath.isEmpty());
            if (mtPath.isEmpty() || stPath.isEmpty()) {
                continue;
            }
            QString err;
            CHECK(TileBuilder::build(mtPath, nullptr, &err));
            CHECK(err.isEmpty());
            CHECK(TileBuilder::build(stPath, nullptr, &err));
            CHECK(err.isEmpty());
            TileStore::Manifest mt;
            TileStore::Manifest st;
            CHECK(TileStore::load(keyFor(mtPath), &mt));
            CHECK(TileStore::load(keyFor(stPath), &st));
            CHECK(mt.complete);
            CHECK(st.complete);
            const int diff = maxTileDiff(mt, img, 0);
            std::printf("%s L0 diff = %d\n", c.name, diff);
            CHECK(diff == 0);
            CHECK(tilesIdentical(mt, st, 0));   // 与单线程逐字节一致
            CHECK(tilesIdentical(mt, st, 1));   // 降采样层也一致（来自同一 L0）
        }

        // 11d. readRowRange 任意行起点、跨多条带：与源图对应行逐字节一致。
        const QImage img = makePattern(w, h);
        const QString path = writeStripTiff(tmp.path(), QStringLiteral("readrange-lzw.tif"), img,
                                            5, 3, 3, -1, 8, QByteArray(), 1, 2);
        CHECK(!path.isEmpty());
        if (!path.isEmpty()) {
            TileRowPump::TiffStripRowPump pump(path);
            QString err;
            CHECK(pump.open(&err));
            CHECK(err.isEmpty());
            CHECK(pump.size() == QSize(w, h));
            std::vector<uchar> buf(size_t(300) * size_t(w) * 3);
            CHECK(pump.readRowRange(13, 300, buf.data(), &err));
            CHECK(err.isEmpty());
            bool same = true;
            for (int r = 0; r < 300 && same; ++r) {
                const uchar *src = img.constScanLine(13 + r);
                if (std::memcmp(buf.data() + size_t(r) * size_t(w) * 3, src,
                                size_t(w) * 3) != 0) {
                    same = false;
                }
            }
            CHECK(same);
            // 同一把句柄连续跳读（模拟按需层先后解不同瓦片行带）：随机访问必须稳定。
            {
                std::vector<uchar> b1(size_t(256) * size_t(w) * 3);
                std::vector<uchar> b2(size_t(256) * size_t(w) * 3);
                QString e1;
                QString e2;
                CHECK(pump.readRowRange(0, 256, b1.data(), &e1));
                CHECK(pump.readRowRange(h - 256, 256, b2.data(), &e2));
                bool same1 = true;
                bool same2 = true;
                for (int r = 0; r < 256 && (same1 || same2); ++r) {
                    if (std::memcmp(b1.data() + size_t(r) * size_t(w) * 3,
                                    img.constScanLine(r), size_t(w) * 3) != 0) {
                        same1 = false;
                    }
                    if (std::memcmp(b2.data() + size_t(r) * size_t(w) * 3,
                                    img.constScanLine(h - 256 + r), size_t(w) * 3) != 0) {
                        same2 = false;
                    }
                }
                CHECK(same1);
                CHECK(same2);
            }
            // 越界必须拒绝（不是静默截断）。
            QString oor;
            CHECK(!pump.readRowRange(h - 10, 20, buf.data(), &oor));
            CHECK(!oor.isEmpty());
            CHECK(!pump.readRowRange(-1, 20, buf.data(), &oor));
            CHECK(!pump.readRowRange(0, 0, buf.data(), &oor));

            // 开启 MT 阈值的 readRowRange：同样必须与源图逐字节一致。
            TileRowPump::TiffStripRowPump::setTestMtMinPixels(1);
            std::vector<uchar> mtBuf(size_t(300) * size_t(w) * 3);
            QString mtErr;
            CHECK(pump.readRowRange(13, 300, mtBuf.data(), &mtErr));
            TileRowPump::TiffStripRowPump::setTestMtMinPixels(0);
            CHECK(mtErr.isEmpty());
            bool mtSame = true;
            for (int r = 0; r < 300 && mtSame; ++r) {
                const uchar *src = img.constScanLine(13 + r);
                if (std::memcmp(mtBuf.data() + size_t(r) * size_t(w) * 3, src,
                                size_t(w) * 3) != 0) {
                    mtSame = false;
                }
            }
            CHECK(mtSame);
        }
    }

    // ---------- 12. 按需层（minDiskLevel > 0）端到端 ----------
    {
        const QImage img = makeGradient(1200, 900);

        // 12a. cap = 4 MB → minDiskLevel = 1：L0 不落盘，L1/L2 全量落盘。
        const QString path1 = writeStripTiff(tmp.path(), QStringLiteral("ondemand-l1.tif"), img,
                                             5, 4, 3, -1);
        CHECK(!path1.isEmpty());
        if (!path1.isEmpty()) {
            TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/ondemand1"));
            TileBuilder::setTestPerImageCapBytes(4000000);
            QString err;
            CHECK(TileBuilder::build(path1, nullptr, &err));
            TileBuilder::setTestPerImageCapBytes(0);
            CHECK(err.isEmpty());
            TileStore::Manifest m;
            CHECK(TileStore::load(keyFor(path1), &m));
            CHECK(m.complete);
            CHECK(!m.l0Complete);
            CHECK(m.minDiskLevel >= 1);
            CHECK(m.channels == 3);
            const QString store = TileStore::storeDir(keyFor(path1));
            std::printf("ondemand-l1 minDiskLevel=%d store=%s\n", m.minDiskLevel,
                        store.toUtf8().constData());
            CHECK(!QDir(store + QStringLiteral("/L0")).exists());
            CHECK(QDir(store + QStringLiteral("/L%1").arg(m.minDiskLevel)).exists());
            // 落盘层（L1）的瓦片可正常读。
            QString terr;
            CHECK(!TileStore::readTile(m, m.minDiskLevel, 0, 0, &terr).isNull());

            QImageReader ovReader(store + QStringLiteral("/overview.png"));
            CHECK(ovReader.canRead());
            const QImage overview = ovReader.read();
            CHECK(!overview.isNull());

            auto src = std::make_shared<TileStoreSource>(keyFor(path1), m, overview, 0);
            src->setUseIcc(true);
            int readyCalls = 0;
            QObject::connect(src.get(), &ITileSource::tileReady, &app,
                             [&readyCalls](int, int, int) { ++readyCalls; });

            // 首帧：L0 不在磁盘上 → 返回空图并排队，绝不记坏块。
            CHECK(src->cachedTile(0, 0, 0).isNull());
            QElapsedTimer clock;
            clock.start();
            while (readyCalls == 0 && clock.elapsed() < 5000) {
                app.processEvents();
                QThread::msleep(10);
            }
            std::printf("ondemand-l1 tileReady calls=%d after %lld ms\n", readyCalls,
                        static_cast<long long>(clock.elapsed()));
            CHECK(readyCalls > 0);
            const QImage tile = src->cachedTile(0, 0, 0);
            CHECK(!tile.isNull());
            CHECK(tile.size() == QSize(256, 256));
            CHECK(!tile.hasAlphaChannel());

            // 单块 vs 源图同区域逐像素一致（L0 必须零误差）。
            const auto regionDiff = [](const QImage &t, const QImage &ref, int x0, int y0) {
                if (t.isNull() || ref.isNull()) {
                    return 9999;
                }
                int d = 0;
                for (int y = 0; y < t.height(); ++y) {
                    for (int x = 0; x < t.width(); ++x) {
                        const QColor a = t.pixelColor(x, y);
                        const QColor b = ref.pixelColor(x0 + x, y0 + y);
                        d = qMax(d, qMax(qMax(qAbs(a.red() - b.red()),
                                            qAbs(a.green() - b.green())),
                                         qAbs(a.blue() - b.blue())));
                        if (t.hasAlphaChannel()) {
                            d = qMax(d, qAbs(a.alpha() - b.alpha()));
                        }
                    }
                }
                return d;
            };
            const int d00 = regionDiff(tile, img, 0, 0);
            std::printf("ondemand-l1 L0(0,0) diff = %d\n", d00);
            CHECK(d00 == 0);

            // 另一条带（错开 256 行/768 列）：确认队列/分块流式在多带上都一致。
            readyCalls = 0;
            CHECK(src->cachedTile(0, 3, 2).isNull());
            clock.restart();
            while (readyCalls == 0 && clock.elapsed() < 5000) {
                app.processEvents();
                QThread::msleep(10);
            }
            CHECK(readyCalls > 0);
            const QImage tile32 = src->cachedTile(0, 3, 2);
            CHECK(!tile32.isNull());
            const int d32 = regionDiff(tile32, img, 768, 512);
            std::printf("ondemand-l1 L0(3,2) diff = %d\n", d32);
            CHECK(d32 == 0);
            // 按需层绝不能把「本来就没写盘」误记成坏块。
            CHECK(src->consecutiveBadBlocks() == 0);
            CHECK(!src->invalidationRequested());

            // 12b. warmViewport 走函数局部泵：返回即关句柄，块已进内存缓存。
            {
                PyramidMath::TileSpan span;
                span.tx0 = 2;
                span.tx1 = 3;
                span.ty0 = 0;
                span.ty1 = 0;
                src->warmViewport(0, span, src);
                QElapsedTimer wclock;
                wclock.start();
                // warm 回投与按需队列共享同一事件循环：等 cachedTile 命中即可。
                QImage hit;
                while (wclock.elapsed() < 5000) {
                    app.processEvents();
                    hit = src->cachedTile(0, 3, 0);
                    if (!hit.isNull()) {
                        break;
                    }
                    QThread::msleep(10);
                }
                CHECK(!hit.isNull());
                if (!hit.isNull()) {
                    CHECK(regionDiff(hit, img, 768, 0) == 0);
                }
                CHECK(src->consecutiveBadBlocks() == 0);
            }

            // 12c. 无残留句柄：队列/warm 都结束后，Windows 上必须能重命名源文件。
            src.reset();   // 源析构（含泵析构）后再试，验证句柄确实已关
            app.processEvents();
            const QString renamed = path1 + QStringLiteral(".renamed");
            CHECK(QFile::rename(path1, renamed));
            CHECK(QFile::rename(renamed, path1));
        }

        // 12d. cap = 400 kB → minDiskLevel = 2：只有 L2 落盘，L1 也要按需降采样；
        //      与「全层落盘」对照版本的预建 L1 逐字节一致。
        const QString fullPath = writeStripTiff(tmp.path(), QStringLiteral("ondemand-full.tif"),
                                                img, 5, 4, 3, -1);
        const QString od2Path = writeStripTiff(tmp.path(), QStringLiteral("ondemand-l2.tif"),
                                               img, 5, 4, 3, -1);
        CHECK(!fullPath.isEmpty());
        CHECK(!od2Path.isEmpty());
        if (!fullPath.isEmpty() && !od2Path.isEmpty()) {
            // 对照：默认预算 → 全层落盘（普通图行为零回退）。
            TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/full"));
            TileBuilder::setTestPerImageCapBytes(0);
            QString err;
            CHECK(TileBuilder::build(fullPath, nullptr, &err));
            CHECK(err.isEmpty());
            TileStore::Manifest mFull;
            CHECK(TileStore::load(keyFor(fullPath), &mFull));
            CHECK(mFull.complete);
            CHECK(mFull.minDiskLevel == 0);
            CHECK(mFull.l0Complete);
            QImage expL1a;
            QImage expL1b;
            QImage expL1c;
            {
                QString terr;
                expL1a = TileStore::readTile(mFull, 1, 0, 0, &terr);
                expL1b = TileStore::readTile(mFull, 1, 1, 0, &terr);
                expL1c = TileStore::readTile(mFull, 1, 2, 1, &terr);
            }
            CHECK(!expL1a.isNull());
            CHECK(!expL1b.isNull());
            CHECK(!expL1c.isNull());

            TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/ondemand2"));
            TileBuilder::setTestPerImageCapBytes(400000);
            CHECK(TileBuilder::build(od2Path, nullptr, &err));
            TileBuilder::setTestPerImageCapBytes(0);
            CHECK(err.isEmpty());
            TileStore::Manifest m2;
            CHECK(TileStore::load(keyFor(od2Path), &m2));
            CHECK(m2.complete);
            CHECK(!m2.l0Complete);
            CHECK(m2.minDiskLevel == 2);
            const QString store2 = TileStore::storeDir(keyFor(od2Path));
            CHECK(!QDir(store2 + QStringLiteral("/L0")).exists());
            CHECK(!QDir(store2 + QStringLiteral("/L1")).exists());
            CHECK(QDir(store2 + QStringLiteral("/L2")).exists());

            QImageReader ovReader2(store2 + QStringLiteral("/overview.png"));
            CHECK(ovReader2.canRead());
            const QImage overview2 = ovReader2.read();
            CHECK(!overview2.isNull());
            auto src2 = std::make_shared<TileStoreSource>(keyFor(od2Path), m2, overview2, 0);
            int ready2 = 0;
            QObject::connect(src2.get(), &ITileSource::tileReady, &app,
                             [&ready2](int, int, int) { ++ready2; });
            CHECK(src2->cachedTile(1, 0, 0).isNull());
            QElapsedTimer clock2;
            clock2.start();
            while (ready2 == 0 && clock2.elapsed() < 5000) {
                app.processEvents();
                QThread::msleep(10);
            }
            CHECK(ready2 > 0);
            const QImage l1a = src2->cachedTile(1, 0, 0);
            CHECK(!l1a.isNull());
            CHECK(l1a.size() == QSize(256, 256));
            // 还要验证 tx > 0 的按需降采样块（(1,1,0) 与右下角尾块 (1,2,1)），
            // 防止列偏移漏加 srcX0 导致右侧瓦片重复左侧像素。
            const auto waitTile = [&](int lv, int tx, int ty) {
                QImage t = src2->cachedTile(lv, tx, ty);
                if (!t.isNull()) {
                    return t;
                }
                QElapsedTimer wclock;
                wclock.start();
                while (wclock.elapsed() < 5000) {
                    app.processEvents();
                    t = src2->cachedTile(lv, tx, ty);
                    if (!t.isNull()) {
                        return t;
                    }
                    QThread::msleep(10);
                }
                return QImage();
            };
            const QImage l1b = waitTile(1, 1, 0);
            const QImage l1c = waitTile(1, 2, 1);
            CHECK(!l1b.isNull());
            CHECK(!l1c.isNull());
            const auto tilesMatch = [](const QImage &a, const QImage &b) {
                if (a.isNull() || b.isNull() || a.size() != b.size()
                    || a.format() != b.format()) {
                    return false;
                }
                const int rowBytes = a.width() * 3;
                for (int y = 0; y < a.height(); ++y) {
                    if (std::memcmp(a.constScanLine(y), b.constScanLine(y),
                                    size_t(rowBytes)) != 0) {
                        return false;
                    }
                }
                return true;
            };
            // 与全层落盘的预建 L1 逐字节一致（同口径 2×2 盒式降采样）。
            CHECK(tilesMatch(l1a, expL1a));
            CHECK(tilesMatch(l1b, expL1b));
            CHECK(tilesMatch(l1c, expL1c));
            CHECK(src2->consecutiveBadBlocks() == 0);
            CHECK(!src2->invalidationRequested());
        }
    }

    // ---------- 12. #95：多核并发读块端到端（requestTile → pumpTileQueue → worker）----------
    {
        // 16×16 = 256 块、无压缩：全网格请求把池内句柄按 4 路并发借还一整轮，
        // 断言每块像素与 writeTiledTiff 的确定性图案一致。
        // 注意：这一节**抓不住** #95 的无锁竞争（借还窗口只有微秒级，夹在真实读块
        // 之间压不出来，实测无锁版照样 PASS）；竞争本身由第 13 节空转锤负责。
        // 这里的价值是端到端：并发读块不得错像素、不得丢块。
        const QString path = writeTiledTiff(tmp.path(), QStringLiteral("poolstress.tif"),
                                            4096, 4096, 256, 256, 1);
        CHECK(!path.isEmpty());
        if (!path.isEmpty()) {
            auto engine = PyramidEngine::create(path);
            CHECK(engine != nullptr);
            if (engine) {
                const PyramidLevel &lv = engine->info().levels.first();
                const int across = (lv.width + lv.tileW - 1) / lv.tileW;
                const int down = (lv.height + lv.tileH - 1) / lv.tileH;
                CHECK(across == 16 && down == 16);
                engine->setTileRequestsEnabled(true);
                int missing = 0;
                int badPixels = 0;
                for (int round = 0; round < 3; ++round) {
                    engine->clearCache();
                    for (int ty = 0; ty < down; ++ty) {
                        for (int tx = 0; tx < across; ++tx) {
                            engine->requestTile(0, tx, ty);
                        }
                    }
                    QElapsedTimer clock;
                    clock.start();
                    while (clock.elapsed() < 30000) {
                        app.processEvents();
                        bool all = true;
                        for (int ty = 0; ty < down && all; ++ty) {
                            for (int tx = 0; tx < across; ++tx) {
                                if (engine->cachedTile(0, tx, ty).isNull()) {
                                    all = false;
                                    break;
                                }
                            }
                        }
                        if (all) {
                            break;
                        }
                        QThread::msleep(1);
                    }
                    for (int ty = 0; ty < down; ++ty) {
                        for (int tx = 0; tx < across; ++tx) {
                            const QImage tile = engine->cachedTile(0, tx, ty);
                            if (tile.isNull()) {
                                ++missing;
                                continue;
                            }
                            // 与 writeTiledTiff 的确定性图案同口径（readTileWith 已抵消
                            // libtiff raster 的上下颠倒，输出行号即写入行号）。
                            const QPoint probes[] = { QPoint(0, 0), QPoint(5, 7),
                                                      QPoint(128, 200), QPoint(255, 255) };
                            for (const QPoint &p : probes) {
                                const QColor exp(int((tx * 13 + p.x() * 7) & 0xFF),
                                                 int((ty * 11 + p.y() * 5) & 0xFF),
                                                 int((p.x() * 3 + p.y() * 17) & 0xFF));
                                if (tile.pixelColor(p) != exp) {
                                    ++badPixels;
                                }
                            }
                        }
                    }
                }
                std::printf("poolstress missing=%d badPixels=%d\n", missing, badPixels);
                CHECK(missing == 0);
                CHECK(badPixels == 0);
            }
        }
    }

    // ---------- 13. #95：句柄池空转借还（放大微秒级竞争窗口）----------
    {
        // 借还本身只有微秒级窗口，夹在真实读块之间压不出来（上一节跑在无锁版本
        // 上也照样通过）。这里脱离 requestTile 队列，直接多线程空转借还，并把
        // 「同一把 TIFF* 是否被两个线程同时持有」变成可断言的不变量。
        const QString path = writeTiledTiff(tmp.path(), QStringLiteral("poolhammer.tif"),
                                            1024, 1024, 256, 256, 1);
        CHECK(!path.isEmpty());
        if (!path.isEmpty()) {
            auto engine = PyramidEngine::create(path);
            CHECK(engine != nullptr);
            if (engine) {
                const int cap = PyramidEnginePoolAccess::cap(engine.get());
                const int threads = qMax(4, cap * 2);   // 故意超额抢，让 acquire 满负荷碰撞
                const PyramidEnginePoolAccess::Stats s =
                    PyramidEnginePoolAccess::hammer(engine.get(), threads, 4000);

                std::printf("poolhammer cap=%d threads=%d acquired=%d refused=%d duplicates=%d\n",
                            cap, threads, s.acquired, s.refused, s.duplicates);
                CHECK(s.acquired > 0);
                CHECK(s.duplicates == 0);
            }
        }
    }

    // ---------- 13. 冷开 provisional 磁盘闸门（holdDiskLevels / commitDiskLevels） ----------
    {
        const QImage img = makeGradient(1200, 900);
        const QString path = writeStripTiff(tmp.path(), QStringLiteral("provisional.tif"), img,
                                            5, 4, 3, -1);
        CHECK(!path.isEmpty());
        if (!path.isEmpty()) {
            TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/provisional"));
            TileBuilder::setTestPerImageCapBytes(4000000);
            QString err;
            CHECK(TileBuilder::build(path, nullptr, &err));
            TileBuilder::setTestPerImageCapBytes(0);
            TileStore::Manifest m;
            CHECK(TileStore::load(keyFor(path), &m));
            CHECK(m.complete);
            CHECK(m.minDiskLevel >= 1);
            const int diskLevel = m.minDiskLevel;
            const QString store = TileStore::storeDir(keyFor(path));
            const QImage overview = QImageReader(store + QStringLiteral("/overview.png")).read();
            CHECK(!overview.isNull());

            auto src = std::make_shared<TileStoreSource>(keyFor(path), m, overview, 0);
            src->setUseIcc(true);
            int readyCalls = 0;
            QObject::connect(src.get(), &ITileSource::tileReady, &app,
                             [&readyCalls](int, int, int) { ++readyCalls; });
            QElapsedTimer clock;

            // 13a. provisional：闸门顶到全层按需 → 磁盘上有瓦片的层也绝不读盘。
            src->holdDiskLevels();
            CHECK(src->isOnDemandLevel(0));
            CHECK(src->isOnDemandLevel(diskLevel));
            CHECK(src->cachedTile(diskLevel, 0, 0).isNull());
            CHECK(src->pendingDiskReads() == 0);
            CHECK(src->inflightDiskReads() == 0);
            // 按需通路必须真的出图（证明是改走源条带现解，而不是卡死）。
            clock.start();
            while (src->cachedTile(diskLevel, 0, 0).isNull() && clock.elapsed() < 8000) {
                app.processEvents();
                QThread::msleep(5);
            }
            CHECK(!src->cachedTile(diskLevel, 0, 0).isNull());
            CHECK(readyCalls > 0);
            // 全程零磁盘活动，且坏块记账不被 provisional 污染（A10② 护栏）。
            CHECK(src->pendingDiskReads() == 0);
            CHECK(src->inflightDiskReads() == 0);
            CHECK(src->consecutiveBadBlocks() == 0);
            CHECK(!src->invalidationRequested());

            // 13b. commit：闸门降到 manifest.minDiskLevel → 同层未命中改走磁盘队列。
            src->commitDiskLevels();
            CHECK(!src->isOnDemandLevel(diskLevel));
            CHECK(src->isOnDemandLevel(0));   // L0 真源不变，仍按需
            clock.restart();
            while (src->inflightOnDemandBands() > 0 && clock.elapsed() < 8000) {
                app.processEvents();
                QThread::msleep(5);
            }
            CHECK(src->inflightOnDemandBands() == 0);
            // 换 ty=1（13a 只解了 ty=0 那条带），必须是磁盘队列接手。
            CHECK(src->cachedTile(diskLevel, 0, 1).isNull());
            CHECK(src->pendingDiskReads() + src->inflightDiskReads() > 0);
            clock.restart();
            while (src->cachedTile(diskLevel, 0, 1).isNull() && clock.elapsed() < 8000) {
                app.processEvents();
                QThread::msleep(5);
            }
            const QImage diskTile = src->cachedTile(diskLevel, 0, 1);
            CHECK(!diskTile.isNull());
            // 底行是边界块：按该层尺寸推算实际宽高，不写死 256。
            const TileStore::LevelDesc &ld = m.levels.at(diskLevel);
            CHECK(diskTile.size() == QSize(qMin(256, ld.width),
                                           qMin(256, ld.height - 256)));

            // 13c. 闸门只降一次：commit 之后再 hold 必须无效。
            src->holdDiskLevels();
            CHECK(!src->isOnDemandLevel(diskLevel));
        }
    }

    TileStore::setRootOverride(QString());

    if (g_failures == 0) {
        std::printf("tiffstriptile.pure: PASS\n");
        return 0;
    }
    std::printf("tiffstriptile.pure: FAIL (%d)\n", g_failures);
    return 1;
}
