// #52 另存为元数据搬运单测：纯字节注入 + 原子写回。
// 不依赖图像解码器：JPEG/PNG 都是手工拼的最小容器。
#include "SaveMetadata.h"

#include <QFile>
#include <QTemporaryDir>

#include <cstdio>

static int g_failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

namespace {

void put16le(QByteArray &b, int p, quint16 v)
{
    b[p] = char(v & 0xff);
    b[p + 1] = char((v >> 8) & 0xff);
}

void put32le(QByteArray &b, int p, quint32 v)
{
    b[p] = char(v & 0xff);
    b[p + 1] = char((v >> 8) & 0xff);
    b[p + 2] = char((v >> 16) & 0xff);
    b[p + 3] = char((v >> 24) & 0xff);
}

quint16 rd16le(const QByteArray &b, int p)
{
    return quint16(uchar(b[p]) | (uchar(b[p + 1]) << 8));
}

quint32 rd32le(const QByteArray &b, int p)
{
    return quint32(uchar(b[p])) | (quint32(uchar(b[p + 1])) << 8)
         | (quint32(uchar(b[p + 2])) << 16) | (quint32(uchar(b[p + 3])) << 24);
}

// 小端 TIFF：IFD0（方向 6、宽 100、ExifIFD 指针）+ Exif IFD（PixelX/Y=100）。
QByteArray buildTiff()
{
    QByteArray b(80, char(0));
    b[0] = 'I';
    b[1] = 'I';
    put16le(b, 2, 42);
    put32le(b, 4, 8);              // IFD0 偏移

    put16le(b, 8, 3);              // IFD0 条目数
    // 0x0112 Orientation = 6
    put16le(b, 10, 0x0112);
    put16le(b, 12, 3);
    put32le(b, 14, 1);
    put16le(b, 18, 6);
    // 0x0100 ImageWidth = 100
    put16le(b, 22, 0x0100);
    put16le(b, 24, 4);
    put32le(b, 26, 1);
    put32le(b, 30, 100);
    // 0x8769 ExifIFD → 50
    put16le(b, 34, 0x8769);
    put16le(b, 36, 4);
    put32le(b, 38, 1);
    put32le(b, 42, 50);

    put16le(b, 50, 2);             // Exif IFD 条目数
    put16le(b, 52, 0xA002);
    put16le(b, 54, 4);
    put32le(b, 56, 1);
    put32le(b, 60, 100);
    put16le(b, 64, 0xA003);
    put16le(b, 66, 4);
    put32le(b, 68, 1);
    put32le(b, 72, 100);
    return b;
}

// 最小 JPEG：SOI + APP0(JFIF) + SOS 头 + 熵数据 + EOI。
QByteArray buildJpeg()
{
    QByteArray b;
    b.append("\xFF\xD8", 2);
    b.append("\xFF\xE0\x00\x10JFIF\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00", 18);
    b.append("\xFF\xDA\x00\x08\x01\x01\x00\x00\x3F\x00\x00\x00\xFF\xD9", 14);
    return b;
}

QByteArray buildPng()
{
    QByteArray b = QByteArray::fromHex("89504e470d0a1a0a");
    auto chunk = [](const char *type, const QByteArray &payload) {
        QByteArray c;
        const quint32 n = quint32(payload.size());
        c.append(char((n >> 24) & 0xff));
        c.append(char((n >> 16) & 0xff));
        c.append(char((n >> 8) & 0xff));
        c.append(char(n & 0xff));
        c.append(type, 4);
        c.append(payload);
        c.append(QByteArray(4, char(0)));   // 测试不校验 CRC
        return c;
    };
    b.append(chunk("IHDR", QByteArray(13, char(0))));
    b.append(chunk("IDAT", QByteArray("x", 1)));
    b.append(chunk("IEND", QByteArray()));
    return b;
}

int countExifApp1(const QByteArray &jpeg)
{
    int count = 0;
    for (int i = 0; i + 6 < jpeg.size(); ++i) {
        if (uchar(jpeg[i]) == 0xFF && uchar(jpeg[i + 1]) == 0xE1
            && jpeg.mid(i + 4, 6) == QByteArray("Exif\0\0", 6)) {
            ++count;
            if (count > 1) break;
        }
    }
    return count;
}

}   // namespace

int main()
{
    // 1. TIFF 补丁：方向归零、宽高改成实际尺寸，ExifIFD 指针不动。
    {
        const QByteArray tiff = buildTiff();
        const QByteArray patched = SaveMetadata::patchTiff(tiff, QSize(8, 6));
        CHECK(!patched.isEmpty());
        CHECK(rd16le(patched, 18) == 1);           // Orientation
        CHECK(rd32le(patched, 30) == 8);           // ImageWidth
        CHECK(rd32le(patched, 42) == 50);          // ExifIFD 指针
        CHECK(rd32le(patched, 60) == 8);           // PixelXDimension
        CHECK(rd32le(patched, 72) == 6);           // PixelYDimension
    }

    // 2. JPEG 注入：APP1 排在 APP0 之后、只出现一次；可被 tiffFromJpeg 取回。
    {
        const QByteArray jpeg = buildJpeg();
        const QByteArray patched = SaveMetadata::patchTiff(buildTiff(), QSize(8, 6));
        const QByteArray injected = SaveMetadata::injectJpeg(jpeg, patched);
        CHECK(injected.size() == jpeg.size() + patched.size() + 10);
        CHECK(countExifApp1(injected) == 1);
        CHECK(SaveMetadata::tiffFromJpeg(injected) == patched);
        // 再注入一次必须去重，不能叠出第二个 APP1。
        const QByteArray again = SaveMetadata::injectJpeg(injected, patched);
        CHECK(countExifApp1(again) == 1);
        CHECK(SaveMetadata::tiffFromJpeg(again) == patched);
    }

    // 3. PNG 注入：eXIf 出现在 IDAT 之前，旧 eXIf 被替换。
    {
        const QByteArray png = buildPng();
        const QByteArray patched = SaveMetadata::patchTiff(buildTiff(), QSize(8, 6));
        const QByteArray injected = SaveMetadata::injectPng(png, patched);
        CHECK(SaveMetadata::tiffFromPng(injected) == patched);
        CHECK(injected.indexOf(QByteArray("IDAT", 4)) > injected.indexOf(QByteArray("eXIf", 4)));
        const QByteArray again = SaveMetadata::injectPng(injected, patched);
        CHECK(SaveMetadata::tiffFromPng(again) == patched);
        CHECK(again.count(QByteArray("eXIf", 4)) == 1);
    }

    // 4. 端到端：JPEG→JPEG 写回；PNG 源→JPEG 目的也能搬。
    {
        QTemporaryDir dir;
        CHECK(dir.isValid());
        const QByteArray sourceJpeg = SaveMetadata::injectJpeg(
            buildJpeg(), SaveMetadata::patchTiff(buildTiff(), QSize(100, 100)));
        const QByteArray outJpeg = buildJpeg();

        const QString src = dir.path() + QStringLiteral("/src.jpg");
        const QString dst = dir.path() + QStringLiteral("/out.jpg");
        QFile sf(src);
        CHECK(sf.open(QIODevice::WriteOnly));
        sf.write(sourceJpeg);
        sf.close();
        QFile df(dst);
        CHECK(df.open(QIODevice::WriteOnly));
        df.write(outJpeg);
        df.close();

        QString err;
        CHECK(SaveMetadata::preserve(src, dst, QSize(8, 6), &err) == SaveMetadata::Result::Done);
        QFile rf(dst);
        CHECK(rf.open(QIODevice::ReadOnly));
        const QByteArray saved = rf.readAll();
        rf.close();
        const QByteArray tiff = SaveMetadata::tiffFromJpeg(saved);
        CHECK(!tiff.isEmpty());
        CHECK(rd16le(tiff, 18) == 1);
        CHECK(rd32le(tiff, 30) == 8);
        CHECK(rd32le(tiff, 60) == 8);
        CHECK(rd32le(tiff, 72) == 6);

        // PNG 源 → JPEG 目的
        const QString srcPng = dir.path() + QStringLiteral("/src.png");
        const QString dst2 = dir.path() + QStringLiteral("/out2.jpg");
        QFile pf(srcPng);
        CHECK(pf.open(QIODevice::WriteOnly));
        pf.write(SaveMetadata::injectPng(buildPng(), SaveMetadata::tiffFromJpeg(sourceJpeg)));
        pf.close();
        QFile d2(dst2);
        CHECK(d2.open(QIODevice::WriteOnly));
        d2.write(buildJpeg());
        d2.close();
        CHECK(SaveMetadata::preserve(srcPng, dst2, QSize(8, 6), &err)
              == SaveMetadata::Result::Done);
        QFile r2(dst2);
        CHECK(r2.open(QIODevice::ReadOnly));
        CHECK(rd16le(SaveMetadata::tiffFromJpeg(r2.readAll()), 18) == 1);
    }

    // 5. 不支持/无元数据：跳过而不是失败。
    {
        QTemporaryDir dir;
        const QString bmpSrc = dir.path() + QStringLiteral("/src.bmp");
        const QString dst = dir.path() + QStringLiteral("/out.jpg");
        QFile bf(bmpSrc);
        CHECK(bf.open(QIODevice::WriteOnly));
        bf.write("BM", 2);
        bf.close();
        QFile df(dst);
        CHECK(df.open(QIODevice::WriteOnly));
        df.write(buildJpeg());
        df.close();
        // 空源路径（包内条目/剪贴板）
        CHECK(SaveMetadata::preserve(QString(), dst, QSize(8, 6), nullptr)
              == SaveMetadata::Result::Skipped);
        // 不支持的源格式
        CHECK(SaveMetadata::preserve(bmpSrc, dst, QSize(8, 6), nullptr)
              == SaveMetadata::Result::Skipped);
        // 支持格式但没有 EXIF
        const QString plainJpg = dir.path() + QStringLiteral("/plain.jpg");
        QFile pj(plainJpg);
        CHECK(pj.open(QIODevice::WriteOnly));
        pj.write(buildJpeg());
        pj.close();
        CHECK(SaveMetadata::preserve(plainJpg, dst, QSize(8, 6), nullptr)
              == SaveMetadata::Result::Skipped);
    }

    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("savemeta.pure: all checks passed\n");
    return 0;
}
