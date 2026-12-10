// #25 D3-1 M2：JPEG / BMP 流式行源与逐带 ICC→sRGB。
//
// 覆盖三层：
//   1) 资格纯函数矩阵（progressive/CMYK/Orientation/ICC/RLE/BITFIELDS/alpha 掩码）；
//   2) 真实 baseline JPEG 建层后与 Qt QImageReader 解码逐像素 |Δ| ≤ 3；
//   3) 手写 24/32/8bpp、bottom-up/top-down BMP 建层后逐字节等于源；
//   4) 内嵌 AdobeRGB ICC 的 JPEG：瓦片像素与 DisplayFrame(ICC=on) 输出 |Δ| ≤ 1。

#include "DisplayFrame.h"
#include "TileBuilder.h"
#include "TileRowPump.h"
#include "TileStore.h"

#include <QCoreApplication>
#include <QColorSpace>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QImageReader>
#include <QImageWriter>
#include <QTemporaryDir>

#include <cstdio>
#include <cstring>
#include <vector>

static int g_failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

namespace {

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

QString makeJpeg(const QString &dir, const QString &name, const QImage &img, bool progressive)
{
    const QString path = dir + QLatin1Char('/') + name;
    QImageWriter writer(path, "jpeg");
    writer.setQuality(92);
    writer.setProgressiveScanWrite(progressive);
    if (!writer.write(img)) {
        return QString();
    }
    return path;
}

void put16(QByteArray &out, quint16 v)
{
    out.append(char(v & 0xFF));
    out.append(char((v >> 8) & 0xFF));
}

void put16be(QByteArray &out, quint16 v)
{
    out.append(char((v >> 8) & 0xFF));
    out.append(char(v & 0xFF));
}

void put32(QByteArray &out, quint32 v)
{
    out.append(char(v & 0xFF));
    out.append(char((v >> 8) & 0xFF));
    out.append(char((v >> 16) & 0xFF));
    out.append(char((v >> 24) & 0xFF));
}

// 手写 BMP：支持 24/32/8bpp、bottom-up/top-down。8bpp 用固定 256 色调色板。
QString makeBmp(const QString &dir, const QString &name, const QImage &img, int bpp,
                bool topDown, const QVector<QRgb> *palette = nullptr)
{
    const int w = img.width();
    const int h = img.height();
    const int stride = int(((qint64(bpp) * w + 31) / 32) * 4);
    const int paletteEntries = bpp <= 8 ? 256 : 0;
    const quint32 pixelOffset = 14 + 40 + quint32(paletteEntries) * 4;
    const quint32 imageBytes = quint32(stride) * quint32(h);

    QByteArray out;
    out.append('B');
    out.append('M');
    put32(out, pixelOffset + imageBytes);
    put16(out, 0);
    put16(out, 0);
    put32(out, pixelOffset);
    // BITMAPINFOHEADER
    put32(out, 40);
    put32(out, quint32(w));
    put32(out, quint32(topDown ? -h : h));
    put16(out, 1);
    put16(out, quint16(bpp));
    put32(out, 0);            // BI_RGB
    put32(out, imageBytes);
    put32(out, 2835);
    put32(out, 2835);
    put32(out, quint32(paletteEntries));
    put32(out, 0);
    for (int i = 0; i < paletteEntries; ++i) {
        const QRgb c = palette ? palette->at(i) : qRgb(i, (i * 3) & 0xFF, (i * 7) & 0xFF);
        out.append(char(qBlue(c)));
        out.append(char(qGreen(c)));
        out.append(char(qRed(c)));
        out.append(char(0));
    }
    for (int row = 0; row < h; ++row) {
        const int y = topDown ? row : (h - 1 - row);
        QByteArray line(stride, '\0');
        uchar *p = reinterpret_cast<uchar *>(line.data());
        for (int x = 0; x < w; ++x) {
            const QColor c = img.pixelColor(x, y);
            if (bpp == 24) {
                p[x * 3 + 0] = uchar(c.blue());
                p[x * 3 + 1] = uchar(c.green());
                p[x * 3 + 2] = uchar(c.red());
            } else if (bpp == 32) {
                // 第 4 字节按 Windows 惯例不参与颜色；故意写 0 验证被忽略。
                p[x * 4 + 0] = uchar(c.blue());
                p[x * 4 + 1] = uchar(c.green());
                p[x * 4 + 2] = uchar(c.red());
                p[x * 4 + 3] = 0;
            } else if (bpp == 8) {
                p[x] = uchar(c.red());
            }
        }
        out.append(line);
    }
    const QString path = dir + QLatin1Char('/') + name;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(out) != out.size()) {
        return QString();
    }
    return path;
}

QVector<QRgb> grayPalette()
{
    QVector<QRgb> pal(256);
    for (int i = 0; i < 256; ++i) {
        pal[i] = qRgb(i, 255 - i, (i * 5) & 0xFF);
    }
    return pal;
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

// 遍历 L0 全部块，与期望图逐像素比最大通道差；返回 9999 表示缺块。
int maxTileDiff(const TileStore::Manifest &m, const QImage &expected)
{
    if (m.levels.isEmpty() || expected.isNull()) {
        return 9999;
    }
    int maxDiff = 0;
    QString err;
    for (int ty = 0; ty < m.levels.at(0).rows; ++ty) {
        for (int tx = 0; tx < m.levels.at(0).cols; ++tx) {
            const QImage tile = TileStore::readTile(m, 0, tx, ty, &err);
            if (tile.isNull()) {
                return 9999;
            }
            const int x0 = tx * TileStore::kTileSize;
            const int y0 = ty * TileStore::kTileSize;
            for (int y = 0; y < tile.height(); ++y) {
                for (int x = 0; x < tile.width(); ++x) {
                    const QColor a = tile.pixelColor(x, y);
                    const QColor b = expected.pixelColor(x0 + x, y0 + y);
                    maxDiff = qMax(maxDiff, qAbs(a.red() - b.red()));
                    maxDiff = qMax(maxDiff, qAbs(a.green() - b.green()));
                    maxDiff = qMax(maxDiff, qAbs(a.blue() - b.blue()));
                }
            }
        }
    }
    return maxDiff;
}

QByteArray readAll(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return QByteArray();
    }
    return f.readAll();
}

bool writeAll(const QString &path, const QByteArray &data)
{
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(data) == data.size();
}

// 在 SOI 之后插入一个 APP1/EXIF 段（Orientation=6，顺时针 90°）。
QString makeOrientedJpeg(const QString &dir, const QString &name, const QByteArray &baseline,
                         int orientation = 6)
{
    QByteArray tiff;
    tiff.append('I');
    tiff.append('I');
    put16(tiff, 42);
    put32(tiff, 8);
    put16(tiff, 1);              // IFD0 entry count
    put16(tiff, 0x0112);         // Orientation
    put16(tiff, 3);              // SHORT
    put32(tiff, 1);
    put16(tiff, quint16(orientation));
    put16(tiff, 0);
    put32(tiff, 0);              // next IFD

    QByteArray payload("Exif\0\0", 6);
    payload.append(tiff);
    QByteArray segment;
    segment.append(char(0xFF));
    segment.append(char(0xE1));
    put16be(segment, quint16(2 + payload.size()));
    segment.append(payload);

    const QString path = dir + QLatin1Char('/') + name;
    if (!writeAll(path, baseline.left(2) + segment + baseline.mid(2))) {
        return QString();
    }
    return path;
}

// 在 SOI 之后插入 APP2/ICC_PROFILE（单分片）。
QString makeIccJpeg(const QString &dir, const QString &name, const QByteArray &baseline,
                    const QByteArray &icc)
{
    QByteArray segment;
    segment.append(char(0xFF));
    segment.append(char(0xE2));
    put16be(segment, quint16(2 + 12 + 2 + icc.size()));
    segment.append(QByteArray("ICC_PROFILE\0", 12));
    segment.append(char(1));   // sequence
    segment.append(char(1));   // count
    segment.append(icc);

    const QString path = dir + QLatin1Char('/') + name;
    if (!writeAll(path, baseline.left(2) + segment + baseline.mid(2))) {
        return QString();
    }
    return path;
}

// 在 SOI 之后插入 APP1/EXIF，IFD0 偏移故意写成 0xFFFFFFFE：32 位 +2 会回绕成 0，
// 校验 64 位边界比较后不崩且按「解析不了」回落 orientation=1。
QString makeWrappedIfdJpeg(const QString &dir, const QString &name, const QByteArray &baseline)
{
    QByteArray tiff;
    tiff.append('I');
    tiff.append('I');
    put16(tiff, 42);
    put32(tiff, 0xFFFFFFFEu);

    QByteArray payload("Exif\0\0", 6);
    payload.append(tiff);
    QByteArray segment;
    segment.append(char(0xFF));
    segment.append(char(0xE1));
    put16be(segment, quint16(2 + payload.size()));
    segment.append(payload);

    const QString path = dir + QLatin1Char('/') + name;
    if (!writeAll(path, baseline.left(2) + segment + baseline.mid(2))) {
        return QString();
    }
    return path;
}

// 手写 8bpp BMP：biClrUsed=2（文件只带 2 项调色板），像素索引故意写 200。
// 正确实现应按 2^8 定长预置调色板，越界索引读黑而不是越界访问。
QString makeIndexOverflowBmp(const QString &dir, const QString &name, int w, int h, int index)
{
    const int stride = int(((qint64(8) * w + 31) / 32) * 4);
    const quint32 paletteEntries = 2;
    const quint32 pixelOffset = 14 + 40 + paletteEntries * 4;
    const quint32 imageBytes = quint32(stride) * quint32(h);

    QByteArray out;
    out.append('B');
    out.append('M');
    put32(out, pixelOffset + imageBytes);
    put16(out, 0);
    put16(out, 0);
    put32(out, pixelOffset);
    put32(out, 40);
    put32(out, quint32(w));
    put32(out, quint32(h));
    put16(out, 1);
    put16(out, 8);
    put32(out, 0);   // BI_RGB
    put32(out, imageBytes);
    put32(out, 2835);
    put32(out, 2835);
    put32(out, paletteEntries);
    put32(out, 0);
    out.append(char(0xFF)); out.append(char(0xFF)); out.append(char(0xFF)); out.append(char(0));  // 0=白
    out.append(char(0x00)); out.append(char(0x00)); out.append(char(0xFF)); out.append(char(0));  // 1=红
    for (int y = 0; y < h; ++y) {
        QByteArray line(stride, '\0');
        uchar *p = reinterpret_cast<uchar *>(line.data());
        for (int x = 0; x < w; ++x) {
            p[x] = uchar(index);
        }
        out.append(line);
    }

    const QString path = dir + QLatin1Char('/') + name;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(out) != out.size()) {
        return QString();
    }
    return path;
}

} // namespace

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);

    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v2"));

    // ---------- 1. 资格纯函数矩阵 ----------
    {
        TileRowPump::JpegFacts base;
        base.valid = true;
        base.width = 100;
        base.height = 100;
        base.components = 3;
        base.colorSpace = 2;   // JCS_YCbCr
        CHECK(TileRowPump::jpegTileEligible(base, true));
        CHECK(TileRowPump::jpegTileEligible(base, false));

        TileRowPump::JpegFacts progressive = base;
        progressive.progressive = true;
        CHECK(!TileRowPump::jpegTileEligible(progressive, true));

        TileRowPump::JpegFacts arithmetic = base;
        arithmetic.arithmetic = true;
        CHECK(!TileRowPump::jpegTileEligible(arithmetic, true));

        TileRowPump::JpegFacts cmyk = base;
        cmyk.components = 4;
        cmyk.colorSpace = 5;   // JCS_CMYK
        CHECK(!TileRowPump::jpegTileEligible(cmyk, true));

        TileRowPump::JpegFacts rotated = base;
        rotated.orientation = 6;
        CHECK(!TileRowPump::jpegTileEligible(rotated, true));

        TileRowPump::JpegFacts icc = base;
        icc.hasIcc = true;
        icc.icc = QColorSpace(QColorSpace::AdobeRgb);
        CHECK(TileRowPump::jpegTileEligible(icc, true));    // 开 ICC：逐带转换后进瓦片
        CHECK(!TileRowPump::jpegTileEligible(icc, false));  // 关 ICC：必须回落整图

        TileRowPump::JpegFacts invalid;
        CHECK(!TileRowPump::jpegTileEligible(invalid, true));

        TileRowPump::BmpFacts bmp;
        bmp.valid = true;
        bmp.width = 100;
        bmp.height = 100;
        bmp.bitsPerPixel = 24;
        CHECK(TileRowPump::bmpTileEligible(bmp));
        bmp.bitsPerPixel = 32;
        CHECK(TileRowPump::bmpTileEligible(bmp));
        bmp.bitsPerPixel = 8;
        CHECK(TileRowPump::bmpTileEligible(bmp));
        bmp.bitsPerPixel = 4;
        CHECK(TileRowPump::bmpTileEligible(bmp));
        bmp.bitsPerPixel = 1;
        CHECK(TileRowPump::bmpTileEligible(bmp));

        TileRowPump::BmpFacts rle8 = bmp;
        rle8.bitsPerPixel = 8;
        rle8.compression = 1;
        CHECK(!TileRowPump::bmpTileEligible(rle8));
        TileRowPump::BmpFacts rle4 = bmp;
        rle4.bitsPerPixel = 4;
        rle4.compression = 2;
        CHECK(!TileRowPump::bmpTileEligible(rle4));
        TileRowPump::BmpFacts bitfields = bmp;
        bitfields.bitsPerPixel = 32;
        bitfields.compression = 3;
        CHECK(!TileRowPump::bmpTileEligible(bitfields));
        TileRowPump::BmpFacts alphaMask = bmp;
        alphaMask.bitsPerPixel = 32;
        alphaMask.hasAlphaMask = true;
        CHECK(!TileRowPump::bmpTileEligible(alphaMask));
        TileRowPump::BmpFacts nonSrgb = bmp;
        nonSrgb.nonSrgbColorSpace = true;
        CHECK(!TileRowPump::bmpTileEligible(nonSrgb));
        TileRowPump::BmpFacts embedded = bmp;
        embedded.embeddedJpegPng = true;
        CHECK(!TileRowPump::bmpTileEligible(embedded));
    }

    // ---------- 2. 1600×1200 baseline JPEG：建层 + 与 Qt 解码 |Δ| ≤ 3 ----------
    {
        const QImage img = makePattern(1600, 1200);
        const QString path = makeJpeg(tmp.path(), QStringLiteral("baseline.jpg"), img, false);
        CHECK(!path.isEmpty());
        if (!path.isEmpty()) {
            const TileRowPump::JpegFacts facts = TileRowPump::probeJpeg(path);
            CHECK(facts.valid);
            CHECK(facts.width == 1600 && facts.height == 1200);
            CHECK(facts.components == 3);
            CHECK(!facts.progressive);
            CHECK(facts.orientation == 1);
            CHECK(!facts.hasIcc);

            const TileRowPump::SourceInfo info =
                TileRowPump::probe(path, /*useIcc=*/true);
            CHECK(info.eligible);
            CHECK(info.format == TileRowPump::Format::Jpeg);
            CHECK(info.requiredChannels == 3);

            QString err;
            CHECK(TileBuilder::build(path, nullptr, &err));
            CHECK(err.isEmpty());
            const TileStore::Key key = keyFor(path);
            TileStore::Manifest m;
            CHECK(TileStore::load(key, &m));
            CHECK(m.complete);
            CHECK(m.l0Complete);
            CHECK(m.alphaChecked);
            CHECK(m.channels == 3);

            QImage decoded(path);
            CHECK(!decoded.isNull());
            const int diff = maxTileDiff(m, decoded);
            std::printf("baseline.jpg max tile diff = %d\n", diff);
            CHECK(diff <= 3);

            // 二次命中：不再重新解码。
            const qint64 bytesBefore = TileStore::dirBytes(key);
            CHECK(TileBuilder::build(path, nullptr, &err));
            CHECK(TileStore::dirBytes(key) == bytesBefore);
        }
    }

    // ---------- 3. progressive JPEG：probe 拒绝（不建层） ----------
    {
        const QImage img = makePattern(640, 480);
        const QString path = makeJpeg(tmp.path(), QStringLiteral("progressive.jpg"), img, true);
        CHECK(!path.isEmpty());
        if (!path.isEmpty()) {
            const TileRowPump::JpegFacts facts = TileRowPump::probeJpeg(path);
            CHECK(facts.valid);
            CHECK(facts.progressive);
            const TileRowPump::SourceInfo info = TileRowPump::probe(path, true);
            CHECK(!info.eligible);
            QString err;
            CHECK(!TileBuilder::build(path, nullptr, &err));
            CHECK(err.startsWith(QStringLiteral("not-eligible")));
        }
    }

    // ---------- 4. EXIF Orientation：2/3/4 走瓦片（显示层镜像），5..8 回落 ----------
    {
        const QImage img = makePattern(640, 480);
        const QString base = makeJpeg(tmp.path(), QStringLiteral("plain.jpg"), img, false);
        CHECK(!base.isEmpty());
        if (!base.isEmpty()) {
            const QByteArray bytes = readAll(base);
            QImageReader reader(base);
            const QImage decoded = reader.read();
            CHECK(!decoded.isNull());
            const int forTiles[] = {2, 3, 4};
            for (int orient : forTiles) {
                const QString name = QStringLiteral("orient%1.jpg").arg(orient);
                const QString path = makeOrientedJpeg(tmp.path(), name, bytes, orient);
                CHECK(!path.isEmpty());
                if (path.isEmpty()) {
                    continue;
                }
                const TileRowPump::JpegFacts facts = TileRowPump::probeJpeg(path);
                CHECK(facts.valid);
                CHECK(facts.orientation == orient);
                CHECK(TileRowPump::jpegTileEligible(facts, true));
                const TileRowPump::SourceInfo info = TileRowPump::probe(path, true);
                CHECK(info.eligible);
                CHECK(info.orientation == orient);
                // 像素原样流式建层（方向只在显示层）：L0 必须与未旋转源逐像素一致。
                QString err;
                CHECK(TileBuilder::build(path, nullptr, &err));
                CHECK(err.isEmpty());
                TileStore::Manifest m;
                CHECK(TileStore::load(keyFor(path), &m));
                CHECK(m.complete);
                CHECK(maxTileDiff(m, decoded) <= 3);
            }
            // 5..8（含 90° 转置）无法流式：probe 拒绝。
            const QString rot = makeOrientedJpeg(tmp.path(), QStringLiteral("orient6.jpg"),
                                                 bytes, 6);
            CHECK(!rot.isEmpty());
            if (!rot.isEmpty()) {
                const TileRowPump::JpegFacts facts = TileRowPump::probeJpeg(rot);
                CHECK(facts.valid);
                CHECK(facts.orientation == 6);
                CHECK(!TileRowPump::jpegTileEligible(facts, true));
                const TileRowPump::SourceInfo info = TileRowPump::probe(rot, true);
                CHECK(!info.eligible);
                CHECK(info.reason == QLatin1String("jpeg-orientation"));
            }
        }
    }

    // ---------- 5. 24bpp BMP：bottom-up / top-down 逐字节等于源 ----------
    {
        const QImage img = makePattern(1600, 1200);
        struct Case
        {
            const char *name;
            bool topDown;
        } cases[] = {
            { "bmp24-bottomup.bmp", false },
            { "bmp24-topdown.bmp", true },
        };
        for (const Case &c : cases) {
            const QString path = makeBmp(tmp.path(), QString::fromLatin1(c.name), img, 24, c.topDown);
            CHECK(!path.isEmpty());
            if (path.isEmpty()) {
                continue;
            }
            const TileRowPump::BmpFacts facts = TileRowPump::probeBmp(path);
            CHECK(facts.valid);
            CHECK(facts.bitsPerPixel == 24);
            CHECK(facts.topDown == c.topDown);
            const TileRowPump::SourceInfo info = TileRowPump::probe(path, true);
            CHECK(info.eligible);
            CHECK(info.requiredChannels == 3);

            QString err;
            CHECK(TileBuilder::build(path, nullptr, &err));
            CHECK(err.isEmpty());
            const TileStore::Key key = keyFor(path);
            TileStore::Manifest m;
            CHECK(TileStore::load(key, &m));
            CHECK(m.complete);
            CHECK(m.alphaChecked);
            CHECK(m.channels == 3);
            const int diff = maxTileDiff(m, img);
            std::printf("%s max tile diff = %d\n", c.name, diff);
            CHECK(diff == 0);
        }
    }

    // ---------- 6. 32bpp BI_RGB：第 4 字节非 255 也必须忽略，channels==3 ----------
    {
        const QImage img = makePattern(600, 400);
        const QString path = makeBmp(tmp.path(), QStringLiteral("bmp32.bmp"), img, 32, false);
        CHECK(!path.isEmpty());
        if (!path.isEmpty()) {
            const TileRowPump::BmpFacts facts = TileRowPump::probeBmp(path);
            CHECK(facts.valid);
            CHECK(facts.bitsPerPixel == 32);
            CHECK(!facts.hasAlphaMask);
            QString err;
            CHECK(TileBuilder::build(path, nullptr, &err));
            CHECK(err.isEmpty());
            const TileStore::Key key = keyFor(path);
            TileStore::Manifest m;
            CHECK(TileStore::load(key, &m));
            CHECK(m.channels == 3);      // 32bpp 的 alpha 字节被忽略
            CHECK(maxTileDiff(m, img) == 0);
        }
    }

    // ---------- 7. 8bpp 调色板 BMP：逐字节正确 ----------
    {
        QImage img(500, 300, QImage::Format_RGB888);
        const QVector<QRgb> pal = grayPalette();
        for (int y = 0; y < img.height(); ++y) {
            uchar *line = img.scanLine(y);
            for (int x = 0; x < img.width(); ++x) {
                const QRgb c = pal[(x * 3 + y * 5) & 0xFF];
                line[x * 3 + 0] = uchar(qRed(c));
                line[x * 3 + 1] = uchar(qGreen(c));
                line[x * 3 + 2] = uchar(qBlue(c));
            }
        }
        const QString path = makeBmp(tmp.path(), QStringLiteral("bmp8.bmp"), img, 8, false, &pal);
        CHECK(!path.isEmpty());
        if (!path.isEmpty()) {
            const TileRowPump::BmpFacts facts = TileRowPump::probeBmp(path);
            CHECK(facts.valid);
            CHECK(facts.bitsPerPixel == 8);
            QString err;
            CHECK(TileBuilder::build(path, nullptr, &err));
            CHECK(err.isEmpty());
            const TileStore::Key key = keyFor(path);
            TileStore::Manifest m;
            CHECK(TileStore::load(key, &m));
            CHECK(m.channels == 3);
            CHECK(maxTileDiff(m, img) == 0);
        }
    }

    // ---------- 8. AdobeRGB ICC JPEG：useIcc 门控 + 与 DisplayFrame |Δ| ≤ 1 ----------
    {
        const QImage img = makePattern(1200, 900);
        const QString base = makeJpeg(tmp.path(), QStringLiteral("icc-plain.jpg"), img, false);
        const QColorSpace adobe(QColorSpace::AdobeRgb);
        const QByteArray profile = adobe.iccProfile();
        std::printf("AdobeRgb icc bytes = %d\n", int(profile.size()));
        CHECK(!base.isEmpty());
        CHECK(!profile.isEmpty());
        if (!base.isEmpty() && !profile.isEmpty()) {
            const QString path = makeIccJpeg(tmp.path(), QStringLiteral("icc-adobe.jpg"),
                                             readAll(base), profile);
            CHECK(!path.isEmpty());

            const TileRowPump::JpegFacts facts = TileRowPump::probeJpeg(path);
            CHECK(facts.valid);
            CHECK(facts.hasIcc);
            CHECK(facts.icc.isValid());
            CHECK(facts.icc != QColorSpace::SRgb);
            CHECK(TileRowPump::jpegTileEligible(facts, true));
            CHECK(!TileRowPump::jpegTileEligible(facts, false));

            const TileRowPump::SourceInfo off = TileRowPump::probe(path, false);
            CHECK(!off.eligible);
            QString offErr;
            CHECK(!TileBuilder::build(path, nullptr, &offErr, {}, false));
            CHECK(offErr.startsWith(QStringLiteral("not-eligible")));

            QString err;
            CHECK(TileBuilder::build(path, nullptr, &err, {}, true));
            CHECK(err.isEmpty());
            const TileStore::Key key = keyFor(path);
            TileStore::Manifest m;
            CHECK(TileStore::load(key, &m));
            CHECK(m.complete);
            CHECK(m.channels == 3);

            // 普通显示路径：Qt 解出的像素标上同一份 AdobeRGB，再走 DisplayFrame 的 ICC→sRGB。
            QImage raw = QImageReader(path).read();
            CHECK(!raw.isNull());
            raw.setColorSpace(adobe);
            const QImage ref = DisplayFrame::prepare(raw, DisplayFrame::PrepareOptions{true, false});
            CHECK(!ref.isNull());
            const int diff = maxTileDiff(m, ref);
            std::printf("adobe-icc.jpg tile vs DisplayFrame max diff = %d\n", diff);
            CHECK(diff <= 1);
        }
    }

    // ---------- 9. EXIF IFD 偏移 0xFFFFFFFE：不回绕、不越界读，回落 orientation=1 ----------
    {
        const QImage img = makePattern(320, 240);
        const QString base = makeJpeg(tmp.path(), QStringLiteral("wrap-plain.jpg"), img, false);
        CHECK(!base.isEmpty());
        if (!base.isEmpty()) {
            const QString path = makeWrappedIfdJpeg(tmp.path(), QStringLiteral("wrap-ifd.jpg"),
                                                    readAll(base));
            CHECK(!path.isEmpty());
            if (!path.isEmpty()) {
                const TileRowPump::JpegFacts facts = TileRowPump::probeJpeg(path);
                CHECK(facts.valid);
                CHECK(facts.orientation == 1);
                CHECK(TileRowPump::jpegTileEligible(facts, true));
            }
        }
    }

    // ---------- 10. 8bpp BMP biClrUsed=2 + 像素索引 200：不崩，越界索引取默认黑 ----------
    {
        const int w = 8;
        const int h = 8;
        const QString path = makeIndexOverflowBmp(tmp.path(), QStringLiteral("bmp8-idx200.bmp"),
                                                  w, h, 200);
        CHECK(!path.isEmpty());
        if (!path.isEmpty()) {
            const TileRowPump::BmpFacts facts = TileRowPump::probeBmp(path);
            CHECK(facts.valid);
            CHECK(facts.bitsPerPixel == 8);
            CHECK(facts.colorsUsed == 2);
            QString err;
            CHECK(TileBuilder::build(path, nullptr, &err));
            CHECK(err.isEmpty());
            const TileStore::Key key = keyFor(path);
            TileStore::Manifest m;
            CHECK(TileStore::load(key, &m));
            CHECK(m.complete);
            QImage black(w, h, QImage::Format_RGB32);
            black.fill(QColor(0, 0, 0));
            CHECK(maxTileDiff(m, black) == 0);
        }
    }

    // ---------- 11. 截断 JPEG：伪 EOI 不得伪造底部行写出 complete=1 瓦片 ----------
    {
        const QImage img = makePattern(1200, 900);
        const QString base = makeJpeg(tmp.path(), QStringLiteral("trunc-base.jpg"), img, false);
        CHECK(!base.isEmpty());
        if (!base.isEmpty()) {
            const QByteArray full = readAll(base);
            CHECK(full.size() > 200);
            const QByteArray cut = full.left(full.size() * 3 / 5);
            const QString path = tmp.path() + QStringLiteral("/truncated.jpg");
            CHECK(writeAll(path, cut));
            QString err;
            CHECK(!TileBuilder::build(path, nullptr, &err));
            CHECK(!err.isEmpty());
            CHECK(err == QStringLiteral("jpeg truncated"));
            const TileStore::Key key = keyFor(path);
            TileStore::Manifest m;
            CHECK(!TileStore::load(key, &m) || !m.complete);
        }
    }

    // ---------- 12. #89 早帧：JPEG 缩解 / BMP 抽样，只显示、不扰动主句柄 ----------
    {
        const int W = 1600;
        const int H = 1200;
        const QImage img = makePattern(W, H);

        const QString jpg = makeJpeg(tmp.path(), QStringLiteral("early.jpg"), img, false);
        CHECK(!jpg.isEmpty());
        if (!jpg.isEmpty()) {
            TileRowPump::JpegRowPump pump(jpg);
            QString err;
            CHECK(pump.open(&err));
            QImage preview;
            CHECK(pump.buildEarlyFrame(512, 512, nullptr, &preview, &err));
            CHECK(!preview.isNull());
            CHECK(preview.width() <= 512 && preview.height() <= 512);
            CHECK(preview.text(QStringLiteral("soleview/previewKind"))
                  == QLatin1String("jpeg-scaled"));
            CHECK(preview.text(QStringLiteral("soleview/sourceWidth")).toInt() == W);
            CHECK(preview.text(QStringLiteral("soleview/sourceHeight")).toInt() == H);
            // 早帧不能是纯色：缩解出来的必须是真画面。
            CHECK(preview.pixelColor(0, 0) != preview.pixelColor(preview.width() - 1,
                                                                 preview.height() - 1));
            // 主句柄状态未被扰动：早帧之后仍能从头读满全图。
            std::vector<uchar> band(size_t(W) * 3 * 256);
            int rows = 0;
            while (rows < H) {
                const int n = pump.readRows(256, band.data(), &err);
                if (n <= 0) {
                    break;
                }
                rows += n;
            }
            CHECK(rows == H);
        }

        const QString bmp = makeBmp(tmp.path(), QStringLiteral("early.bmp"), img, 24, false);
        CHECK(!bmp.isEmpty());
        if (!bmp.isEmpty()) {
            TileRowPump::BmpRowPump pump(bmp);
            QString err;
            CHECK(pump.open(&err));
            QImage preview;
            CHECK(pump.buildEarlyFrame(512, 320, nullptr, &preview, &err));
            CHECK(!preview.isNull());
            CHECK(preview.text(QStringLiteral("soleview/previewKind"))
                  == QLatin1String("bmp-sparse"));
            CHECK(preview.text(QStringLiteral("soleview/sourceWidth")).toInt() == W);
            // 抽样口径：第 j 行取源行 j*(H-1)/(outH-1)，列方向按块盒式平均。
            const int outW = preview.width();
            const int outH = preview.height();
            int worst = 0;
            for (int j = 0; j < outH; j += 37) {
                const int srcY = int(qint64(j) * (H - 1) / (outH - 1));
                for (int x = 0; x < outW; x += 41) {
                    const int sx0 = int(qint64(x) * W / outW);
                    int sx1 = int(qint64(x + 1) * W / outW);
                    if (sx1 <= sx0) {
                        sx1 = sx0 + 1;
                    }
                    sx1 = qMin(sx1, W);
                    quint64 r = 0, g = 0, b = 0, n = 0;
                    for (int sx = sx0; sx < sx1; ++sx) {
                        const QColor c = img.pixelColor(sx, srcY);
                        r += c.red();
                        g += c.green();
                        b += c.blue();
                        ++n;
                    }
                    const QColor got = preview.pixelColor(x, j);
                    worst = qMax(worst, qAbs(got.red() - int((r + n / 2) / n)));
                    worst = qMax(worst, qAbs(got.green() - int((g + n / 2) / n)));
                    worst = qMax(worst, qAbs(got.blue() - int((b + n / 2) / n)));
                }
            }
            std::printf("early.bmp preview vs source max diff = %d\n", worst);
            CHECK(worst <= 1);
            std::vector<uchar> band(size_t(W) * 3 * 256);
            int rows = 0;
            while (rows < H) {
                const int n = pump.readRows(256, band.data(), &err);
                if (n <= 0) {
                    break;
                }
                rows += n;
            }
            CHECK(rows == H);
        }

        // 端到端：建层回投的第一张必须是早帧，最后一张是没有 previewKind 的真全览。
        for (const QString &path : {jpg, bmp}) {
            if (path.isEmpty()) {
                continue;
            }
            QVector<QString> kinds;
            QString err;
            CHECK(TileBuilder::build(path, nullptr, &err,
                                      [&kinds](const QImage &ov) {
                                          kinds.append(ov.text(QStringLiteral(
                                              "soleview/previewKind")));
                                      },
                                      true, QSize(512, 512)));
            CHECK(kinds.size() >= 2);
            if (kinds.size() >= 2) {
                CHECK(!kinds.first().isEmpty());
                CHECK(kinds.last().isEmpty());
            }
        }
    }

    TileStore::setRootOverride(QString());


    if (g_failures == 0) {
        std::printf("tilerowpump.pure: PASS\n");
        return 0;
    }
    std::printf("tilerowpump.pure: FAIL (%d)\n", g_failures);
    return 1;
}
