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

#include <QColorSpace>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QTemporaryDir>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

extern "C" {
#include <tiffio.h>
}

static int g_failures = 0;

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

TIFF *openWriter(QFile *file, const QString &path, QByteArray *name)
{
    if (!file->open(QIODevice::ReadWrite)) {
        return nullptr;
    }
    *name = QFile::encodeName(path);
    return TIFFClientOpen(name->constData(), "w", file,
                          twRead, twWrite, twSeek, twClose, twSize, twMap, twUnmap);
}

// 条带 TIFF：8 或 16 bit；spp 3/4；可选 ICC；compression 任意；rowsPerStrip 指定；
// orientation 缺省 1（TOPLEFT），可写 2..8 验证旋转/镜像回落。
QString writeStripTiff(const QString &dir, const QString &name, const QImage &img,
                       int compression, int rowsPerStrip, int spp, int extraSamples,
                       int bitsPerSample = 8, const QByteArray &icc = QByteArray(),
                       int orientation = 1, int predictor = 1)
{
    const int w = img.width();
    const int h = img.height();
    const QString path = dir + QLatin1Char('/') + name;
    QFile file(path);
    QByteArray cname;
    TIFF *tif = openWriter(&file, path, &cname);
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
                       int tileW, int tileH, int compression)
{
    const QString path = dir + QLatin1Char('/') + name;
    QFile file(path);
    QByteArray cname;
    TIFF *tif = openWriter(&file, path, &cname);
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
        // Orientation != 1（旋转/镜像）→ false：必须回落整图，避免与 QImageReader 自动转向不一致
        for (uint16_t orient : {2, 3, 4, 5, 6, 7, 8}) {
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

    TileStore::setRootOverride(QString());

    if (g_failures == 0) {
        std::printf("tiffstriptile.pure: PASS\n");
        return 0;
    }
    std::printf("tiffstriptile.pure: FAIL (%d)\n", g_failures);
    return 1;
}
