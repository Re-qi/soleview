#include "SaveMetadata.h"

#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QVector>

#include <algorithm>
#include <array>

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
    // 用 quint64 比较：ifdOffset = 0xFFFFFFFF 时 quint32 加法会回绕成 1，等于放行越界读。
    if (ifdOffset == 0 || quint64(ifdOffset) + 2ULL > quint64(t.size())) return;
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
// 位置/长度一律用 qsizetype（= QByteArray 的索引类型），避免 int() 截断。
//
// 注意 JPEG 允许标记前出现任意多个 0xFF 填充字节（如 FF FF E1）：段起点 start
// 必须含这些填充字节，而"真实载荷"从 2 字节长度字段之后开始，因此单独记录
// payloadPos / payloadLen，读取 Exif 时不再硬编码 start + 4 / len + 2。
struct JpegPart {
    qsizetype start = 0;       // 段起点（含前导 0xFF 与填充字节）
    qsizetype len = 0;         // 段总长 = segEnd - start
    qsizetype payloadPos = 0;  // 紧跟 2 字节长度字段之后的载荷起点
    qsizetype payloadLen = 0;  // 载荷长度 = len - 2
    quint8 marker = 0;
};

bool scanJpeg(const QByteArray &d, QVector<JpegPart> *parts, qsizetype *tailStart)
{
    if (d.size() < 4 || quint8(d[0]) != 0xFF || quint8(d[1]) != 0xD8) return false;
    const quint64 size = quint64(d.size());
    qsizetype p = 2;
    while (p < d.size()) {
        if (quint8(d[p]) != 0xFF) return false;
        const qsizetype start = p;
        while (p < d.size() && quint8(d[p]) == 0xFF) ++p;   // 跳过填充的多个 0xFF
        if (p >= d.size()) break;
        const quint8 m = quint8(d[p]);
        ++p;

        if (m == 0xD8) continue;                       // 重复 SOI
        if (m == 0xD9) { *tailStart = start; return true; }
        if (m == 0x01 || (m >= 0xD0 && m <= 0xD7)) continue;   // 无长度段

        if (quint64(p) + 2ULL > size) return false;
        const qsizetype len = qsizetype(quint16((quint8(d[p]) << 8) | quint8(d[p + 1])));
        // quint64 比较：len 来自 2 字节字段，但 p 接近末尾时 p + len 仍可能超出。
        if (len < 2 || quint64(len) > size - quint64(p)) return false;
        const qsizetype segEnd = p + len;
        if (m == 0xDA) { *tailStart = start; return true; } // SOS：其后是熵编码数据
        if (parts) {
            parts->append(JpegPart{start, segEnd - start, p + 2, len - 2, m});
        }
        p = segEnd;
    }
    *tailStart = d.size();
    return true;
}

bool isExifApp1(const QByteArray &d, const JpegPart &part)
{
    if (part.marker != 0xE1 || part.payloadLen < 6) return false;
    return d.mid(part.payloadPos, 6) == QByteArray("Exif\0\0", 6);
}

struct PngChunk {
    qsizetype start = 0;   // length 字段起点
    qsizetype len = 0;     // length + type + data + crc
    QByteArray type;
};

bool scanPng(const QByteArray &d, QVector<PngChunk> *chunks)
{
    if (d.size() < 12) return false;
    if (d.left(8) != QByteArray::fromHex("89504e470d0a1a0a")) return false;
    const quint64 size = quint64(d.size());
    qsizetype p = 8;
    while (quint64(p) + 12ULL <= size) {
        const quint32 len = quint32((quint32(quint8(d[p]) << 24)
                                     | (quint32(quint8(d[p + 1]) << 16))
                                     | (quint32(quint8(d[p + 2]) << 8))
                                     | quint32(quint8(d[p + 3]))));
        // PNG 规范：length 字段必须 ≤ 2^31-1（超过即畸形）。
        if (len > 0x7FFFFFFFu) return false;
        // 用 quint64 做边界检查：len = 0x7FFFFFFF 时 p + 12 + int(len) 会溢出成负数，
        // 旧写法 `p + 12 + int(len) > d.size()` 因此放行，随后 mid() 越界崩溃。
        const quint64 total = quint64(len) + 12ULL;
        if (total > size - quint64(p)) return false;
        PngChunk c;
        c.start = p;
        c.len = qsizetype(total);
        c.type = d.mid(p + 4, 4);
        chunks->append(c);
        p += c.len;
        if (c.type == QByteArray("IEND", 4)) return true;
    }
    return false;
}

std::array<quint32, 256> makeCrc32Table()
{
    std::array<quint32, 256> table{};
    for (quint32 n = 0; n < 256; ++n) {
        quint32 c = n;
        for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        table[n] = c;
    }
    return table;
}

quint32 crc32Png(const QByteArray &data)
{
    // C++11 起函数内 static 的初始化是线程安全的（magic static），不再用裸
    // `static bool ready` 惰性初始化——两个线程同时第一次调用会各写一张表。
    static const std::array<quint32, 256> table = makeCrc32Table();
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

// 「另存为」会整文件读进内存：源与目的都按同一上限保护，避免 GB 级文件被搬运元数据时卡死。
constexpr qint64 kMaxMetadataFileBytes = 512LL * 1024 * 1024;

bool isJpegSuffix(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("jpg") || suffix == QLatin1String("jpeg");
}

bool isPngSuffix(const QString &path)
{
    return QFileInfo(path).suffix().toLower() == QLatin1String("png");
}

}   // namespace

namespace SaveMetadata {

QByteArray tiffFromJpeg(const QByteArray &jpeg)
{
    QVector<JpegPart> parts;
    qsizetype tail = 0;
    if (!scanJpeg(jpeg, &parts, &tail)) return {};
    for (const JpegPart &part : parts) {
        if (!isExifApp1(jpeg, part)) continue;
        const qsizetype dataPos = part.payloadPos + 6;   // 跳过 "Exif\0\0"
        const qsizetype end = part.start + part.len;     // 段真实结尾（含填充字节）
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
        const qsizetype len = c.len - 12;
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
    qsizetype tail = 0;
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

bool canPreserveFormats(const QString &srcPath, const QString &dstPath)
{
    if (srcPath.isEmpty() || dstPath.isEmpty()) return false;
    // HEIC/RAW/TIFF 源、TIFF/BMP/WebP 目的本轮不搬运：宁可不动，也不写半份元数据。
    return (isJpegSuffix(srcPath) || isPngSuffix(srcPath))
        && (isJpegSuffix(dstPath) || isPngSuffix(dstPath));
}

QByteArray extractTiffFromFile(const QString &srcPath, QString *errorOut)
{
    if (errorOut) errorOut->clear();
    // 包内条目 / 剪贴板没有磁盘源：没有可搬运的元数据。
    if (srcPath.isEmpty()) return {};
    // 显式按源后缀判断（不猜内容）：格式组合不支持时也按「没有元数据」处理。
    const bool srcJpeg = isJpegSuffix(srcPath);
    const bool srcPng = isPngSuffix(srcPath);
    if (!srcJpeg && !srcPng) return {};

    QFile src(srcPath);
    if (!src.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("无法读取源文件");
        return {};
    }
    // 源文件同样要有体积保护：另存为的源可能是几百 MB 的扫描件。
    if (src.size() > kMaxMetadataFileBytes) {
        src.close();
        if (errorOut) *errorOut = QStringLiteral("文件过大，跳过元数据写入");
        return {};
    }
    const QByteArray srcBytes = src.readAll();
    src.close();
    const QByteArray tiff = srcJpeg ? tiffFromJpeg(srcBytes) : tiffFromPng(srcBytes);
    return tiff;
}

Result injectTiffToFile(const QByteArray &rawTiff, const QString &dstPath,
                        const QSize &savedSize, QString *errorOut)
{
    if (errorOut) errorOut->clear();
    if (rawTiff.isEmpty() || dstPath.isEmpty() || !savedSize.isValid()) return Result::Skipped;

    const bool dstJpeg = isJpegSuffix(dstPath);
    const bool dstPng = isPngSuffix(dstPath);
    if (!dstJpeg && !dstPng) return Result::Skipped;

    const QByteArray patched = patchTiff(rawTiff, savedSize);
    if (patched.isEmpty()) return Result::Skipped;

    QFile dstRead(dstPath);
    if (!dstRead.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("无法读取已保存文件");
        return Result::Failed;
    }
    if (dstRead.size() > kMaxMetadataFileBytes) {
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

Result preserve(const QString &srcPath, const QString &dstPath, const QSize &savedSize,
                QString *errorOut)
{
    if (errorOut) errorOut->clear();
    if (!savedSize.isValid() || !canPreserveFormats(srcPath, dstPath)) return Result::Skipped;

    QString extractError;
    const QByteArray tiff = extractTiffFromFile(srcPath, &extractError);
    if (!extractError.isEmpty() && tiff.isEmpty()) {
        if (errorOut) *errorOut = extractError;
        return Result::Failed;
    }
    if (tiff.isEmpty()) return Result::Skipped;

    return injectTiffToFile(tiff, dstPath, savedSize, errorOut);
}

}   // namespace SaveMetadata
