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

void put16be(QByteArray &b, int p, quint16 v)
{
    b[p] = char((v >> 8) & 0xff);
    b[p + 1] = char(v & 0xff);
}

void put32be(QByteArray &b, int p, quint32 v)
{
    b[p] = char((v >> 24) & 0xff);
    b[p + 1] = char((v >> 16) & 0xff);
    b[p + 2] = char((v >> 8) & 0xff);
    b[p + 3] = char(v & 0xff);
}

quint16 rd16be(const QByteArray &b, int p)
{
    return quint16((uchar(b[p]) << 8) | uchar(b[p + 1]));
}

quint32 rd32be(const QByteArray &b, int p)
{
    return (quint32(uchar(b[p])) << 24) | (quint32(uchar(b[p + 1])) << 16)
         | (quint32(uchar(b[p + 2])) << 8) | quint32(uchar(b[p + 3]));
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

// 大端 TIFF：布局与 buildTiff 相同，只把字节序换成 MM。
QByteArray buildTiffBE()
{
    QByteArray b(80, char(0));
    b[0] = 'M';
    b[1] = 'M';
    put16be(b, 2, 42);
    put32be(b, 4, 8);              // IFD0 偏移

    put16be(b, 8, 3);              // IFD0 条目数
    put16be(b, 10, 0x0112);
    put16be(b, 12, 3);
    put32be(b, 14, 1);
    put16be(b, 18, 6);             // Orientation = 6
    put16be(b, 22, 0x0100);
    put16be(b, 24, 4);
    put32be(b, 26, 1);
    put32be(b, 30, 100);           // ImageWidth = 100
    put16be(b, 34, 0x8769);
    put16be(b, 36, 4);
    put32be(b, 38, 1);
    put32be(b, 42, 50);            // ExifIFD → 50

    put16be(b, 50, 2);             // Exif IFD 条目数
    put16be(b, 52, 0xA002);
    put16be(b, 54, 4);
    put32be(b, 56, 1);
    put32be(b, 60, 100);           // PixelXDimension
    put16be(b, 64, 0xA003);
    put16be(b, 66, 4);
    put32be(b, 68, 1);
    put32be(b, 72, 100);           // PixelYDimension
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

// 追加一个带长度字段的 JPEG 段。leadingFills = 标记前 0xFF 填充字节数
//（JPEG 允许 FF FF E1 这种写法，段起点必须把那几个 FF 也算进去）。
void appendSegment(QByteArray &b, quint8 marker, const QByteArray &payload, int leadingFills = 1)
{
    for (int i = 0; i < leadingFills; ++i) b.append(char(0xFF));
    b.append(char(marker));
    const quint16 len = quint16(payload.size() + 2);
    b.append(char((len >> 8) & 0xff));
    b.append(char(len & 0xff));
    b.append(payload);
}

const QByteArray kJfifPayload = QByteArray("JFIF\0\x01\x01\x00\x00\x01\x00\x01\x00\x00", 14);

QByteArray jpegWithExif(const QByteArray &tiff, int leadingFills = 1)
{
    QByteArray b;
    b.append("\xFF\xD8", 2);
    appendSegment(b, 0xE0, kJfifPayload);
    QByteArray exif("Exif\0\0", 6);
    exif.append(tiff);
    appendSegment(b, 0xE1, exif, leadingFills);
    b.append("\xFF\xDA\x00\x08\x01\x01\x00\x00\x3F\x00\x00\x00\xFF\xD9", 14);
    return b;
}

void appendJpegTail(QByteArray &b)
{
    b.append("\xFF\xDA\x00\x08\x01\x01\x00\x00\x3F\x00\x00\x00\xFF\xD9", 14);
}

// 只有 4 字节 chunk 头 + 声明长度的畸形 PNG（长度字段通常远超实际内容）。
QByteArray brokenPng(quint32 lenField)
{
    QByteArray b = QByteArray::fromHex("89504e470d0a1a0a");
    b.append(char((lenField >> 24) & 0xff));
    b.append(char((lenField >> 16) & 0xff));
    b.append(char((lenField >> 8) & 0xff));
    b.append(char(lenField & 0xff));
    b.append("IDAT", 4);
    b.append(QByteArray(4, char(0x5A)));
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

    // 6. 畸形 PNG chunk 长度：0x7FFFFFFF / 0xFFFFFFFF 都必须安全返回，不越界崩溃。
    //    旧实现 `p + 12 + int(len)` 在 int 上溢出成负数，比较放行后被 mid() 越界读。
    {
        const QByteArray patched = SaveMetadata::patchTiff(buildTiff(), QSize(8, 6));
        const QByteArray broken7 = brokenPng(0x7FFFFFFFu);
        const QByteArray brokenF = brokenPng(0xFFFFFFFFu);
        CHECK(SaveMetadata::tiffFromPng(broken7).isEmpty());
        CHECK(SaveMetadata::tiffFromPng(brokenF).isEmpty());
        CHECK(SaveMetadata::injectPng(broken7, patched) == broken7);
        CHECK(SaveMetadata::injectPng(brokenF, patched) == brokenF);
    }

    // 7. 畸形 / 截断的 JPEG APP1：扫描失败要安全返回空，注入原样返回。
    {
        const QByteArray patched = SaveMetadata::patchTiff(buildTiff(), QSize(8, 6));
        QByteArray truncated;
        truncated.append("\xFF\xD8", 2);
        truncated.append("\xFF\xE1\x00\x08", 4);   // 声明 8 字节，但后面只有 4 字节
        truncated.append("Exif", 4);
        CHECK(SaveMetadata::tiffFromJpeg(truncated).isEmpty());
        CHECK(SaveMetadata::injectJpeg(truncated, patched) == truncated);
    }

    // 8. JPEG 多 0xFF 填充字节（FF FF FF E1 ...）：段尾不能被截断，取出的是完整 TIFF。
    {
        const QByteArray tiff = buildTiff();
        const QByteArray patched = SaveMetadata::patchTiff(tiff, QSize(8, 6));
        for (int fills : {2, 3, 5}) {
            const QByteArray jpeg = jpegWithExif(tiff, fills);
            // 旧实现按 start + 4 找 "Exif\0\0"，填充字节一多就认不出来；
            // 或者认出来但段尾算短了 2 字节，取回的 TIFF 会被截断。
            CHECK(SaveMetadata::tiffFromJpeg(jpeg) == tiff);
            const QByteArray injected = SaveMetadata::injectJpeg(jpeg, patched);
            CHECK(SaveMetadata::tiffFromJpeg(injected) == patched);
        }
    }

    // 9. 大端（MM）TIFF：方向归零、宽高回写都要按大端写值。
    {
        const QByteArray tiff = buildTiffBE();
        CHECK(rd16be(tiff, 18) == 6);
        const QByteArray patched = SaveMetadata::patchTiff(tiff, QSize(48, 32));
        CHECK(!patched.isEmpty());
        CHECK(rd16be(patched, 18) == 1);            // Orientation
        CHECK(rd32be(patched, 30) == 48);           // ImageWidth
        CHECK(rd32be(patched, 60) == 48);           // PixelXDimension
        CHECK(rd32be(patched, 72) == 32);           // PixelYDimension
        CHECK(rd32be(patched, 42) == 50);           // ExifIFD 指针不动
    }

    // 10. 多 APP1（Exif + XMP）共存：只替换 Exif，XMP 段必须原样保留。
    {
        QByteArray jpeg;
        jpeg.append("\xFF\xD8", 2);
        appendSegment(jpeg, 0xE0, kJfifPayload);
        QByteArray xmp("http://ns.adobe.com/xap/1.0/");
        xmp.append(char(0));
        xmp.append("<x:xmpmeta/>");
        appendSegment(jpeg, 0xE1, xmp);
        QByteArray oldExif("Exif\0\0", 6);
        oldExif.append(buildTiff());
        appendSegment(jpeg, 0xE1, oldExif);
        appendJpegTail(jpeg);

        const QByteArray patched = SaveMetadata::patchTiff(buildTiff(), QSize(8, 6));
        const QByteArray injected = SaveMetadata::injectJpeg(jpeg, patched);
        CHECK(countExifApp1(injected) == 1);          // 旧 Exif 被换成新的，不是叠两份
        CHECK(injected.contains(xmp));                // XMP 段整段还在
        CHECK(SaveMetadata::tiffFromJpeg(injected) == patched);
        CHECK(injected.startsWith(QByteArray("\xFF\xD8", 2)));
    }

    // 11. IFD 指针越界 / 自环：patchTiff 既不崩溃也不能死循环。
    {
        // a) IFD0 偏移 = 0xFFFFFFFF：旧实现 quint32 加法回绕会把越界读放行。
        QByteArray badIfd = buildTiff();
        put32le(badIfd, 4, 0xFFFFFFFFu);
        const QByteArray out1 = SaveMetadata::patchTiff(badIfd, QSize(8, 6));
        CHECK(!out1.isEmpty());
        CHECK(rd16le(out1, 18) == 6);                 // 没进入 IFD，原值未改

        // b) ExifIFD 指针指回 IFD0 自身：靠 depth 上限终止，不能递归成环。
        QByteArray selfLoop = buildTiff();
        put32le(selfLoop, 42, 8);                     // 0x8769 的值 = IFD0 偏移
        const QByteArray out2 = SaveMetadata::patchTiff(selfLoop, QSize(12, 9));
        CHECK(!out2.isEmpty());
        CHECK(rd16le(out2, 18) == 1);                 // 仍完成了方向归零
        CHECK(rd32le(out2, 30) == 12);

        // c) IFD0 偏移落在长度之外（80 字节文件里写 0x7FFFFFFF）
        QByteArray hugeIfd = buildTiff();
        put32le(hugeIfd, 4, 0x7FFFFFFFu);
        CHECK(!SaveMetadata::patchTiff(hugeIfd, QSize(8, 6)).isEmpty());
    }

    // 12. 同路径覆盖保存（out == 源文件）：必须「先提取、后覆写、再注入」。
    //     先 image.save 再读源的话，读到的已经是没有 EXIF 的新文件，元数据必然丢失。
    {
        QTemporaryDir dir;
        CHECK(dir.isValid());
        const QString path = dir.path() + QStringLiteral("/inplace.jpg");
        const QByteArray sourceJpeg = jpegWithExif(buildTiff(), 1);
        QFile f(path);
        CHECK(f.open(QIODevice::WriteOnly));
        f.write(sourceJpeg);
        f.close();

        CHECK(SaveMetadata::canPreserveFormats(path, path));
        QString err;
        const QByteArray tiff = SaveMetadata::extractTiffFromFile(path, &err);
        CHECK(err.isEmpty());
        CHECK(!tiff.isEmpty());

        // 模拟 image.save() 覆写同一路径（写出的图不带 EXIF）。
        QFile ow(path);
        CHECK(ow.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ow.write(buildJpeg());
        ow.close();

        CHECK(SaveMetadata::injectTiffToFile(tiff, path, QSize(64, 32), &err)
              == SaveMetadata::Result::Done);
        QFile rf(path);
        CHECK(rf.open(QIODevice::ReadOnly));
        const QByteArray saved = rf.readAll();
        rf.close();
        CHECK(SaveMetadata::tiffFromJpeg(saved) == SaveMetadata::patchTiff(buildTiff(), QSize(64, 32)));
        const QByteArray patched = SaveMetadata::tiffFromJpeg(saved);
        CHECK(rd16le(patched, 18) == 1);              // 方向归零
        CHECK(rd32le(patched, 30) == 64);             // 宽高按实际保存尺寸回写
        CHECK(rd32le(patched, 72) == 32);

        // 源文件读不到时 extract 要报错（上层据此报 Failed，而不是静默跳过）。
        QString missingErr;
        CHECK(SaveMetadata::extractTiffFromFile(dir.path() + QStringLiteral("/nope.jpg"),
                                                &missingErr).isEmpty());
        CHECK(!missingErr.isEmpty());
        CHECK(SaveMetadata::preserve(dir.path() + QStringLiteral("/nope.jpg"), path,
                                     QSize(8, 6), &missingErr)
              == SaveMetadata::Result::Failed);
    }

    // 13. 格式组合判定：src/dst 都必须是 jpg/jpeg/png，其余（bmp/webp/tiff）本轮不搬。
    {
        CHECK(SaveMetadata::canPreserveFormats(QStringLiteral("a.jpg"), QStringLiteral("b.png")));
        CHECK(SaveMetadata::canPreserveFormats(QStringLiteral("a.JPEG"), QStringLiteral("b.PNG")));
        CHECK(!SaveMetadata::canPreserveFormats(QStringLiteral("a.bmp"), QStringLiteral("b.jpg")));
        CHECK(!SaveMetadata::canPreserveFormats(QStringLiteral("a.jpg"), QStringLiteral("b.webp")));
        CHECK(!SaveMetadata::canPreserveFormats(QString(), QStringLiteral("b.jpg")));
    }

    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("savemeta.pure: all checks passed\n");
    return 0;
}
