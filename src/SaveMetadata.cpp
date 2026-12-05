#include "SaveMetadata.h"

#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QVector>

#include <algorithm>

namespace {

// —— 基础读写（大端/小端由 TIFF 头决定，越界一律返回 0 并置 ok=false）——

struct Reader {
    const QByteArray *d = nullptr;
    bool le = true;
    mutable bool ok = true;

    quint16 u16(int p) const
    {
        if (!d || p < 0 || p + 2 > d->size()) { ok = false; return 0; }
        const uchar *q = reinterpret_cast<const uchar *>(d->constData()) + p;
        return le ? quint16(q[0] | (q[1] << 8)) : quint16((q[0] << 8) | q[1]);
    }

    quint32 u32(int p) const
    {
        if (!d || p < 0 || p + 4 > d->size()) { ok = false; return 0; }
        const uchar *q = reinterpret_cast<const uchar *>(d->constData()) + p;
        if (le) {
            return quint32(q[0]) | (quint32(q[1]) << 8) | (quint32(q[2]) << 16)
                 | (quint32(q[3]) << 24);
        }
        return (quint32(q[0]) << 24) | (quint32(q[1]) << 16) | (quint32(q[2]) << 8)
             | quint32(q[3]);
    }
};

void put16(QByteArray &d, int p, quint16 v, bool le)
{
    uchar *q = reinterpret_cast<uchar *>(d.data()) + p;
    if (le) {
        q[0] = uchar(v & 0xff);
        q[1] = uchar((v >> 8) & 0xff);
    } else {
        q[0] = uchar((v >> 8) & 0xff);
        q[1] = uchar(v & 0xff);
    }
}

void put32(QByteArray &d, int p, quint32 v, bool le)
{
    uchar *q = reinterpret_cast<uchar *>(d.data()) + p;
    if (le) {
        q[0] = uchar(v & 0xff);
        q[1] = uchar((v >> 8) & 0xff);
        q[2] = uchar((v >> 16) & 0xff);
        q[3] = uchar((v >> 24) & 0xff);
    } else {
        q[0] = uchar((v >> 24) & 0xff);
        q[1] = uchar((v >> 16) & 0xff);
        q[2] = uchar((v >> 8) & 0xff);
        q[3] = uchar(v & 0xff);
    }
}

constexpr quint16 kTagOrientation = 0x0112;
constexpr quint16 kTagImageWidth = 0x0100;
constexpr quint16 kTagImageLength = 0x0101;
constexpr quint16 kTagExifIfd = 0x8769;
constexpr quint16 kTagPixelX = 0xA002;
constexpr quint16 kTagPixelY = 0xA003;

// 把一个单值标签改成 target。类型只支持 BYTE/SHORT/LONG；值放不下时保留原值。
void writeSingleValue(QByteArray &t, const Reader &r, int entry, quint16 type, quint32 target)
{
    if (type == 1) {                       // BYTE
        if (target > 0xff) return;
        reinterpret_cast<uchar *>(t.data())[entry + 8] = uchar(target);
    } else if (type == 3) {                // SHORT
        if (target > 0xffff) return;
        put16(t, entry + 8, quint16(target), r.le);
    } else if (type == 4) {                // LONG
        put32(t, entry + 8, target, r.le);
    }
}

void patchIfd(QByteArray &t, const Reader &r, quint32 ifdOffset, const QSize &size, int depth)
{
    if (depth > 2) return;
    if (ifdOffset == 0 || ifdOffset + 2 > quint32(t.size())) return;
    const quint16 n = r.u16(int(ifdOffset));
    if (!r.ok) return;
    if (quint64(ifdOffset) + 2 + quint64(n) * 12ull + 4ull > quint64(t.size())) return;

    for (quint16 i = 0; i < n; ++i) {
        const int e = int(ifdOffset) + 2 + int(i) * 12;
        const quint16 tag = r.u16(e);
        const quint16 type = r.u16(e + 2);
        const quint32 count = r.u32(e + 4);
        if (!r.ok) return;
        if (count != 1) continue;

        if (tag == kTagOrientation) {
            // 另存为写出的是已应用方向的像素，方向必须归零。
            writeSingleValue(t, r, e, type, 1);
        } else if (tag == kTagImageWidth || tag == kTagPixelX) {
            writeSingleValue(t, r, e, type, quint32(size.width()));
        } else if (tag == kTagImageLength || tag == kTagPixelY) {
            writeSingleValue(t, r, e, type, quint32(size.height()));
        } else if (tag == kTagExifIfd && type == 4) {
            const quint32 exifOff = r.u32(e + 8);
            if (r.ok) patchIfd(t, r, exifOff, size, depth + 1);
        }
    }
}

// JPEG 段表：只扫到 SOS/EOI 之前；SOS 之后的压缩数据原样搬。
struct JpegPart {
    int start = 0;
    int len = 0;
    quint8 marker = 0;
};

bool scanJpeg(const QByteArray &d, QVector<JpegPart> *parts, int *tailStart)
{
    if (d.size() < 4 || quint8(d[0]) != 0xFF || quint8(d[1]) != 0xD8) return false;
    int p = 2;
    while (p < d.size()) {
        if (quint8(d[p]) != 0xFF) return false;
        const int start = p;
        while (p < d.size() && quint8(d[p]) == 0xFF) ++p;
        if (p >= d.size()) break;
        const quint8 m = quint8(d[p]);
        ++p;

        if (m == 0xD8) continue;                       // 重复 SOI
        if (m == 0xD9) { *tailStart = start; return true; }
        if (m == 0x01 || (m >= 0xD0 && m <= 0xD7)) continue;   // 无长度段

        if (p + 2 > d.size()) return false;
        const int len = int(quint16((quint8(d[p]) << 8) | quint8(d[p + 1])));
        if (len < 2 || p + len > d.size()) return false;
        if (m == 0xDA) { *tailStart = start; return true; } // SOS：其后是熵编码数据
        if (parts) parts->append(JpegPart{start, len + 2, m});
        p += len;
    }
    *tailStart = d.size();
    return true;
}

bool isExifApp1(const QByteArray &d, const JpegPart &part)
{
    if (part.marker != 0xE1 || part.len < 8) return false;
    const int dataPos = part.start + 4;
    return d.mid(dataPos, 6) == QByteArray("Exif\0\0", 6);
}

struct PngChunk {
    int start = 0;      // length 字段起点
    int len = 0;        // length + type + data + crc
    QByteArray type;
};

bool scanPng(const QByteArray &d, QVector<PngChunk> *chunks)
{
    if (d.size() < 12) return false;
    if (d.left(8) != QByteArray::fromHex("89504e470d0a1a0a")) return false;
    int p = 8;
    while (p + 12 <= d.size()) {
        const quint32 len = quint32((quint32(quint8(d[p]) << 24)
                                     | (quint32(quint8(d[p + 1]) << 16))
                                     | (quint32(quint8(d[p + 2]) << 8))
                                     | quint32(quint8(d[p + 3]))));
        if (len > 0x7FFFFFFFu || p + 12 + int(len) > d.size()) return false;
        PngChunk c;
        c.start = p;
        c.len = 12 + int(len);
        c.type = d.mid(p + 4, 4);
        chunks->append(c);
        p += c.len;
        if (c.type == QByteArray("IEND", 4)) return true;
    }
    return false;
}

quint32 crc32Png(const QByteArray &data)
{
    static quint32 table[256] = {};
    static bool ready = false;
    if (!ready) {
        for (quint32 n = 0; n < 256; ++n) {
            quint32 c = n;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[n] = c;
        }
        ready = true;
    }
    quint32 c = 0xFFFFFFFFu;
    for (int i = 0; i < data.size(); ++i)
        c = table[(c ^ quint32(quint8(data[i]))) & 0xff] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

QByteArray makePngChunk(const QByteArray &type, const QByteArray &payload)
{
    QByteArray out;
    const quint32 len = quint32(payload.size());
    out.append(char((len >> 24) & 0xff));
    out.append(char((len >> 16) & 0xff));
    out.append(char((len >> 8) & 0xff));
    out.append(char(len & 0xff));
    out.append(type);
    out.append(payload);
    const quint32 crc = crc32Png(type + payload);
    out.append(char((crc >> 24) & 0xff));
    out.append(char((crc >> 16) & 0xff));
    out.append(char((crc >> 8) & 0xff));
    out.append(char(crc & 0xff));
    return out;
}

}   // namespace

namespace SaveMetadata {

QByteArray tiffFromJpeg(const QByteArray &jpeg)
{
    QVector<JpegPart> parts;
    int tail = 0;
    if (!scanJpeg(jpeg, &parts, &tail)) return {};
    for (const JpegPart &part : parts) {
        if (!isExifApp1(jpeg, part)) continue;
        const int dataPos = part.start + 4 + 6;   // 跳过 "Exif\0\0"
        const int end = part.start + part.len;
        if (end <= dataPos) return {};
        return jpeg.mid(dataPos, end - dataPos);
    }
    return {};
}

QByteArray tiffFromPng(const QByteArray &png)
{
    QVector<PngChunk> chunks;
    if (!scanPng(png, &chunks)) return {};
    for (const PngChunk &c : chunks) {
        if (c.type != QByteArray("eXIf", 4)) continue;
        const int len = c.len - 12;
        if (len <= 0) return {};
        return png.mid(c.start + 8, len);
    }
    return {};
}

QByteArray patchTiff(const QByteArray &tiff, const QSize &size)
{
    if (tiff.size() < 8) return {};
    QByteArray out = tiff;
    Reader r;
    r.d = &out;
    if (out[0] == char('I') && out[1] == char('I')) {
        r.le = true;
    } else if (out[0] == char('M') && out[1] == char('M')) {
        r.le = false;
    } else {
        return {};
    }
    if (r.u16(2) != 42) return {};
    const quint32 ifd = r.u32(4);
    if (!r.ok || ifd < 8) return {};
    patchIfd(out, r, ifd, size, 0);
    return out;
}

QByteArray injectJpeg(const QByteArray &jpeg, const QByteArray &tiff)
{
    QVector<JpegPart> parts;
    int tail = 0;
    if (!scanJpeg(jpeg, &parts, &tail) || tiff.isEmpty()) return jpeg;
    if (tiff.size() + 8 > 0xFFFF) return jpeg;    // APP1 段长度字段放不下

    QByteArray app1;
    app1.append(char(0xFF));
    app1.append(char(0xE1));
    app1.append(char(((tiff.size() + 8) >> 8) & 0xff));
    app1.append(char((tiff.size() + 8) & 0xff));
    app1.append(QByteArray("Exif\0\0", 6));
    app1.append(tiff);

    QByteArray out;
    out.append(jpeg.left(2));                     // SOI
    bool inserted = false;
    for (const JpegPart &part : parts) {
        if (isExifApp1(jpeg, part)) continue;     // 去掉旧的 Exif，防止重复段
        if (!inserted && part.marker != 0xE0) {   // 排在 JFIF APP0 之后
            out.append(app1);
            inserted = true;
        }
        out.append(jpeg.mid(part.start, part.len));
    }
    if (!inserted) out.append(app1);
    if (tail < jpeg.size()) out.append(jpeg.mid(tail));
    return out;
}

QByteArray injectPng(const QByteArray &png, const QByteArray &tiff)
{
    QVector<PngChunk> chunks;
    if (!scanPng(png, &chunks) || tiff.isEmpty()) return png;

    const QByteArray exif = makePngChunk(QByteArray("eXIf", 4), tiff);
    QByteArray out;
    out.append(png.left(8));
    bool inserted = false;
    for (const PngChunk &c : chunks) {
        if (c.type == QByteArray("eXIf", 4)) continue;
        if (!inserted && c.type == QByteArray("IDAT", 4)) {
            out.append(exif);
            inserted = true;
        }
        if (!inserted && c.type == QByteArray("IEND", 4)) {
            out.append(exif);
            inserted = true;
        }
        out.append(png.mid(c.start, c.len));
    }
    return out;
}

Result preserve(const QString &srcPath, const QString &dstPath, const QSize &savedSize,
                QString *errorOut)
{
    if (errorOut) errorOut->clear();
    if (srcPath.isEmpty() || dstPath.isEmpty() || !savedSize.isValid()) return Result::Skipped;

    const QString srcSuffix = QFileInfo(srcPath).suffix().toLower();
    const QString dstSuffix = QFileInfo(dstPath).suffix().toLower();
    const bool srcJpeg = (srcSuffix == QLatin1String("jpg") || srcSuffix == QLatin1String("jpeg"));
    const bool srcPng = (srcSuffix == QLatin1String("png"));
    const bool dstJpeg = (dstSuffix == QLatin1String("jpg") || dstSuffix == QLatin1String("jpeg"));
    const bool dstPng = (dstSuffix == QLatin1String("png"));
    // HEIC/RAW/TIFF 源、TIFF/BMP/WebP 目的本轮不搬运：宁可不动，也不写半份元数据。
    if ((!srcJpeg && !srcPng) || (!dstJpeg && !dstPng)) return Result::Skipped;

    QFile src(srcPath);
    if (!src.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("无法读取源文件");
        return Result::Failed;
    }
    const QByteArray srcBytes = src.readAll();
    src.close();
    const QByteArray tiff = srcJpeg ? tiffFromJpeg(srcBytes) : tiffFromPng(srcBytes);
    if (tiff.isEmpty()) return Result::Skipped;

    const QByteArray patched = patchTiff(tiff, savedSize);
    if (patched.isEmpty()) return Result::Skipped;

    QFile dstRead(dstPath);
    if (!dstRead.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("无法读取已保存文件");
        return Result::Failed;
    }
    if (dstRead.size() > 512LL * 1024 * 1024) {
        dstRead.close();
        if (errorOut) *errorOut = QStringLiteral("文件过大，跳过元数据写入");
        return Result::Failed;
    }
    const QByteArray dstBytes = dstRead.readAll();
    dstRead.close();

    const QByteArray out = dstJpeg ? injectJpeg(dstBytes, patched) : injectPng(dstBytes, patched);
    if (out.isEmpty() || out == dstBytes) return Result::Skipped;

    QSaveFile f(dstPath);
    if (!f.open(QIODevice::WriteOnly)) {
        if (errorOut) *errorOut = QStringLiteral("无法写入元数据");
        return Result::Failed;
    }
    if (f.write(out) != out.size() || !f.commit()) {
        if (errorOut) *errorOut = QStringLiteral("元数据写入未完成");
        return Result::Failed;
    }
    return Result::Done;
}

}   // namespace SaveMetadata
