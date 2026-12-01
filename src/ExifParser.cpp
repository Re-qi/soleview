#include "ExifParser.h"

#include <QCoreApplication>
#include <QFile>
#include <QtEndian>

namespace {

class Reader
{
public:
    Reader(const QByteArray &d, int tiffBase, bool little)
        : data(d), base(tiffBase), le(little) {}

    bool inBounds(quint64 off, quint64 len) const
    {
        if (data.size() < 0) return false;
        const quint64 total = quint64(data.size());
        return off <= total && len <= total - off;
    }

    bool readU16(quint64 off, quint16 &out) const
    {
        if (!inBounds(off, 2)) return false;
        const uchar *p = reinterpret_cast<const uchar *>(data.constData()) + off;
        out = le ? qFromLittleEndian<quint16>(p) : qFromBigEndian<quint16>(p);
        return true;
    }

    bool readU32(quint64 off, quint32 &out) const
    {
        if (!inBounds(off, 4)) return false;
        const uchar *p = reinterpret_cast<const uchar *>(data.constData()) + off;
        out = le ? qFromLittleEndian<quint32>(p) : qFromBigEndian<quint32>(p);
        return true;
    }

    QString asciiValue(quint64 entryOff, quint32 valueField, quint32 count) const
    {
        if (count == 0) return QString();
        quint64 off = 0;
        quint64 len = 0;
        if (count <= 4) {
            off = entryOff + 8;
            len = count;
        } else {
            off = quint64(base) + quint64(valueField);
            len = qMin<quint64>(count, 4096);
        }
        if (base < 0 || data.size() <= 0 || off >= quint64(data.size())) {
            return QString();
        }
        len = qMin<quint64>(len, quint64(data.size()) - off);
        QByteArray s = data.mid(int(off), int(len));
        // 去尾部 NUL
        const int end = s.indexOf('\0');
        if (end >= 0) s.truncate(end);
        return QString::fromLatin1(s).trimmed();
    }

    const QByteArray &data;
    int base;
    bool le;
};

// 常见 IFD0 标签 → 中文标签名 + 格式化函数
struct TagSpec {
    quint16 id;
    const char *label;
    int kind; // 0=ASCII, 1=整数(short/long), 2=有理数
};

// 文件头部里定位到 TIFF 起点后的公用句柄（#51 只用头部，不解整份 EXIF）。
struct HeadFile {
    QByteArray data;
    int tiff = -1;      // TIFF 头在 data 里的偏移；-1 = 没有可解析的 EXIF/TIFF
    bool little = true;
};

HeadFile readTiffHead(const QString &filePath, int maxBytes)
{
    HeadFile h;
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        return h;
    }
    h.data = f.read(maxBytes);
    f.close();

    const QByteArray marker("Exif\0\0", 6);
    const int exifPos = h.data.indexOf(marker);
    if (exifPos >= 0) {
        h.tiff = exifPos + int(marker.size());
    } else if (h.data.startsWith(QByteArray("II*\0", 4))
               || h.data.startsWith(QByteArray("MM\0*", 4))) {
        h.tiff = 0;     // 裸 TIFF：TIFF 头就在文件起点
    } else {
        return h;
    }

    const QByteArray order = h.data.mid(h.tiff, 2);
    if (order == QByteArray("II", 2)) {
        h.little = true;
    } else if (order == QByteArray("MM", 2)) {
        h.little = false;
    } else {
        h.tiff = -1;
        return h;
    }

    Reader rd(h.data, h.tiff, h.little);
    quint16 magic = 0;
    if (!rd.readU16(quint64(h.tiff) + 2, magic) || magic != 42) {
        h.tiff = -1;
    }
    return h;
}

// 遍历一个 IFD：回调拿到原始 tag/type/count/value 与条目自身偏移（内联值在 +8）。
// 返回 false 即中止遍历（畸形数据）。IFD 计数上限按 EXIF 实际规模设 512，
// 越界/离谱计数直接放弃，不给恶意文件留遍历放大空间。
template <typename Fn>
void walkIfd(const Reader &rd, quint64 base, quint32 ifdOffset, Fn &&fn)
{
    if (ifdOffset == 0) {
        return;
    }
    const quint64 off = base + quint64(ifdOffset);
    quint16 count = 0;
    if (!rd.readU16(off, count) || count > 512) {
        return;
    }
    for (int i = 0; i < count; ++i) {
        const quint64 entry = off + 2 + quint64(i) * 12;
        quint16 tag = 0, type = 0;
        quint32 cnt = 0, val = 0;
        if (!rd.readU16(entry, tag) || !rd.readU16(entry + 2, type)
            || !rd.readU32(entry + 4, cnt) || !rd.readU32(entry + 8, val)) {
            return;
        }
        if (!fn(tag, type, cnt, val, entry)) {
            return;
        }
    }
}

// SHORT/LONG 单值：两种都按「条目内联的 4 字节」取，count>1 时只认第一个。
int inlineShortOrLong(const Reader &rd, quint16 type, quint32 count, quint32 valueField,
                      quint64 entry)
{
    if (count < 1) {
        return -1;
    }
    if (type == 3) {            // SHORT
        quint16 v = 0;
        return rd.readU16(entry + 8, v) ? int(v) : -1;
    }
    if (type == 4 || type == 13) {   // LONG / IFD
        return int(valueField);
    }
    return -1;
}

} // namespace

ExifParser::Result ExifParser::parse(const QString &filePath)
{
    Result r;
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        return r;
    }
    const QByteArray data = f.read(1024 * 1024);
    f.close();

    // 定位 "Exif\0\0"
    const QByteArray marker("Exif\0\0", 6);
    const int exifPos = data.indexOf(marker);
    if (exifPos < 0) {
        return r; // 无 EXIF
    }
    const quint64 tiff = quint64(exifPos + marker.size());
    if (!Reader(data, int(tiff), true).inBounds(tiff, 8)) {
        return r;
    }

    // TIFF 头：字节序 + 魔数 42 + IFD0 偏移
    const QByteArray order = data.mid(int(tiff), 2);
    bool little;
    if (order == QByteArray("II", 2)) little = true;
    else if (order == QByteArray("MM", 2)) little = false;
    else return r;

    Reader rd(data, int(tiff), little);
    quint16 magic = 0;
    if (!rd.readU16(tiff + 2, magic) || magic != 42) {
        return r;
    }

    quint32 ifd0 = 0;
    if (!rd.readU32(tiff + 4, ifd0)) {
        return r;
    }
    quint32 gpsIfd = 0;

    // 解析 IFD0
    const quint64 ifdOff = tiff + quint64(ifd0);
    quint16 count = 0;
    if (rd.readU16(ifdOff, count)) {
        for (int i = 0; i < count; ++i) {
            const quint64 entry = ifdOff + 2 + quint64(i) * 12;
            quint16 tag = 0, type = 0;
            quint32 cnt = 0, valField = 0;
            if (!rd.readU16(entry, tag)
                || !rd.readU16(entry + 2, type)
                || !rd.readU32(entry + 4, cnt)
                || !rd.readU32(entry + 8, valField)) {
                break;
            }

            if (tag == 0x8825) {
                gpsIfd = valField; // GPS IFD 偏移
                continue;
            }

            QString label, value;
            switch (tag) {
            case 0x010F: label = QStringLiteral("相机制造商"); value = rd.asciiValue(entry, valField, cnt); break;
            case 0x0110: label = QStringLiteral("相机型号"); value = rd.asciiValue(entry, valField, cnt); break;
            case 0x0131: label = QStringLiteral("软件"); value = rd.asciiValue(entry, valField, cnt); break;
            case 0x0132: label = QStringLiteral("拍摄时间"); value = rd.asciiValue(entry, valField, cnt); break;
            case 0x013B: label = QStringLiteral("作者"); value = rd.asciiValue(entry, valField, cnt); break;
            case 0x8298: label = QStringLiteral("版权"); value = rd.asciiValue(entry, valField, cnt); break;
            case 0x8827: {
                label = QStringLiteral("ISO");
                int v = 0;
                if (cnt > 0) {
                    if (type == 3) {
                        quint16 iso16 = 0;
                        if (rd.readU16(entry + 8, iso16)) {
                            v = int(iso16);
                        }
                    } else {
                        v = static_cast<int>(valField);
                    }
                }
                value = QString::number(v);
                break;
            }
            case 0x829A: {
                label = QStringLiteral("曝光时间");
                if (type == 5 && cnt == 1) {
                    const quint64 off = tiff + quint64(valField);
                    quint32 num = 0, den = 0;
                    if (rd.readU32(off, num) && rd.readU32(off + 4, den)) {
                        // 标签键（label）是 MetadataPanel 分组查找的键，保持中文不译；
                        // 值模板是显示串，随界面语言翻译。
                        value = (den != 0 && num > 0 && num < den)
                                    ? QCoreApplication::translate("ExifParser", "1/%1 秒").arg(den / num)
                                    : QCoreApplication::translate("ExifParser", "%1 秒").arg(den ? double(num) / den : 0.0);
                    }
                }
                break;
            }
            case 0x829D: {
                label = QStringLiteral("光圈");
                if (type == 5 && cnt == 1) {
                    const quint64 off = tiff + quint64(valField);
                    quint32 num = 0, den = 0;
                    if (rd.readU32(off, num) && rd.readU32(off + 4, den) && den != 0) {
                        value = QStringLiteral("f/%1").arg(double(num) / den, 0, 'f', 1);
                    }
                }
                break;
            }
            case 0x920A: {
                label = QStringLiteral("焦距");
                if (type == 5 && cnt == 1) {
                    const quint64 off = tiff + quint64(valField);
                    quint32 num = 0, den = 0;
                    if (rd.readU32(off, num) && rd.readU32(off + 4, den) && den != 0) {
                        value = QStringLiteral("%1 mm").arg(double(num) / den, 0, 'f', 0);
                    }
                }
                break;
            }
            case 0xA002: label = QStringLiteral("宽度"); value = QString::number(valField); break;
            case 0xA003: label = QStringLiteral("高度"); value = QString::number(valField); break;
            default: break;
            }
            if (!label.isEmpty() && !value.isEmpty()) {
                r.tags.insert(label, value);
            }
        }
    }

    // 解析 GPS IFD
    if (gpsIfd != 0) {
        const quint64 gOff = tiff + quint64(gpsIfd);
        quint16 gCount = 0;
        if (rd.readU16(gOff, gCount)) {
            QString latRef, lngRef;
            auto readCoord = [&](quint16 wantedTag) -> QString {
                for (int i = 0; i < gCount; ++i) {
                    const quint64 entry = gOff + 2 + quint64(i) * 12;
                    quint16 tag = 0, type = 0;
                    quint32 cnt = 0, valField = 0;
                    if (!rd.readU16(entry, tag)
                        || !rd.readU16(entry + 2, type)
                        || !rd.readU32(entry + 4, cnt)
                        || !rd.readU32(entry + 8, valField)) {
                        break;
                    }
                    if (tag != wantedTag) continue;
                    if (type != 5 || cnt != 3) continue;
                    const quint64 off = tiff + quint64(valField);
                    quint32 n0 = 0, d0 = 0, n1 = 0, d1 = 0, n2 = 0, d2 = 0;
                    if (!rd.readU32(off, n0) || !rd.readU32(off + 4, d0)
                        || !rd.readU32(off + 8, n1) || !rd.readU32(off + 12, d1)
                        || !rd.readU32(off + 16, n2) || !rd.readU32(off + 20, d2)) {
                        continue;
                    }
                    if (d0 == 0 || d1 == 0 || d2 == 0) continue;
                    const double deg = double(n0) / double(d0);
                    const double min = double(n1) / double(d1);
                    const double sec = double(n2) / double(d2);
                    return QString::number(deg + min / 60.0 + sec / 3600.0, 'f', 6);
                }
                return QString();
            };
            for (int i = 0; i < gCount; ++i) {
                const quint64 entry = gOff + 2 + quint64(i) * 12;
                quint16 tag = 0, type = 0;
                quint32 cnt = 0, valField = 0;
                if (!rd.readU16(entry, tag)
                    || !rd.readU16(entry + 2, type)
                    || !rd.readU32(entry + 4, cnt)
                    || !rd.readU32(entry + 8, valField)) {
                    break;
                }
                if (type != 2) continue;
                if (tag == 0x0001) latRef = rd.asciiValue(entry, valField, cnt);
                else if (tag == 0x0003) lngRef = rd.asciiValue(entry, valField, cnt);
            }
            const QString latD = readCoord(0x0002);
            const QString lngD = readCoord(0x0004);
            if (!latD.isEmpty() && !lngD.isEmpty()) {
                r.hasGps = true;
                r.lat = latD.toDouble() * (latRef.startsWith(QLatin1Char('S')) ? -1 : 1);
                r.lng = lngD.toDouble() * (lngRef.startsWith(QLatin1Char('W')) ? -1 : 1);
                r.tags.insert(QStringLiteral("GPS 纬度"), QString::number(r.lat, 'f', 6) + QStringLiteral(" ") + latRef.trimmed());
                r.tags.insert(QStringLiteral("GPS 经度"), QString::number(r.lng, 'f', 6) + QStringLiteral(" ") + lngRef.trimmed());
            }
        }
    }

    return r;
}

// 物理分辨率：只扫描文件头部。JPEG 的 APP1（Exif）段小 <64KB，TIFF 的 IFD0 也在
// 头部附近，256KB 足够覆盖；不为一张图把几 MB 原文件读进内存。
ExifParser::Dpi ExifParser::dpi(const QString &filePath)
{
    Dpi out;
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        return out;
    }
    const QByteArray data = f.read(256 * 1024);
    f.close();

    const QByteArray marker("Exif\0\0", 6);
    int tiffPos = data.indexOf(marker);
    if (tiffPos >= 0) {
        tiffPos += marker.size();
    } else if (data.startsWith(QByteArray("II*\0", 4)) || data.startsWith(QByteArray("MM\0*", 4))) {
        tiffPos = 0;   // 裸 TIFF：TIFF 头就在文件起点，IFD0 偏移相对文件头
    } else {
        return out;
    }
    const quint64 tiff = quint64(tiffPos);
    if (!Reader(data, tiffPos, true).inBounds(tiff, 8)) {
        return out;
    }
    const QByteArray order = data.mid(tiffPos, 2);
    bool little;
    if (order == QByteArray("II", 2)) little = true;
    else if (order == QByteArray("MM", 2)) little = false;
    else return out;

    Reader rd(data, tiffPos, little);
    quint16 magic = 0;
    if (!rd.readU16(tiff + 2, magic) || magic != 42) {
        return out;
    }

    quint32 ifd0 = 0;
    if (!rd.readU32(tiff + 4, ifd0)) {
        return out;
    }
    const quint64 ifdOff = tiff + quint64(ifd0);
    quint16 count = 0;
    if (!rd.readU16(ifdOff, count)) {
        return out;
    }

    // RATIONAL（type=5）：值域存的是偏移，两个 u32 = 分子/分母
    auto rational = [&](quint32 valField) -> double {
        const quint64 off = tiff + quint64(valField);
        quint32 num = 0, den = 0;
        if (!rd.readU32(off, num) || !rd.readU32(off + 4, den)) {
            return 0.0;
        }
        return den ? double(num) / double(den) : 0.0;
    };

    double rx = 0.0, ry = 0.0;
    int unit = 2;   // EXIF 默认 ResolutionUnit = 2（英寸）
    for (int i = 0; i < count; ++i) {
        const quint64 entry = ifdOff + 2 + quint64(i) * 12;
        quint16 tag = 0, type = 0;
        quint32 cnt = 0, valField = 0;
        if (!rd.readU16(entry, tag)
            || !rd.readU16(entry + 2, type)
            || !rd.readU32(entry + 4, cnt)
            || !rd.readU32(entry + 8, valField)) {
            break;
        }
        if (tag == 0x011A) {        // XResolution
            rx = (type == 5 && cnt >= 1) ? rational(valField) : 0.0;
        } else if (tag == 0x011B) { // YResolution
            ry = (type == 5 && cnt >= 1) ? rational(valField) : 0.0;
        } else if (tag == 0x0128) { // ResolutionUnit（1=无单位 2=英寸 3=厘米）
            if (type == 3 && cnt >= 1) {
                quint16 u16 = 2;
                if (rd.readU16(entry + 8, u16)) {
                    unit = int(u16);
                }
            } else if (type == 4) {
                unit = static_cast<int>(valField);
            }
        }
    }

    if (unit == 3) {   // 厘米口径折算成像素/英寸
        rx *= 2.54;
        ry *= 2.54;
    }
    // 只给了一个轴：另一轴按同值处理（单值 DPI 的图很常见）
    if (rx > 0.0 && ry <= 0.0) {
        ry = rx;
    } else if (ry > 0.0 && rx <= 0.0) {
        rx = ry;
    }
    out.x = rx > 0.0 ? rx : 0.0;
    out.y = ry > 0.0 ? ry : 0.0;
    return out;
}

// EXIF 声明色彩空间（#51）：IFD0 → Exif IFD（0x8769）→ Interop IFD（0xA005）。
// 判定口径：
//   0xA001 = 1      → sRGB
//   0xA001 = 0xFFFF → Uncalibrated，再看 InteropIndex 0x0001：R03=AdobeRGB、R98=sRGB
//   没有 0xA001      → 直接按 InteropIndex 认（部分相机省略 ColorSpace）
// 其余一律 Unknown：拿不到确定答案就不标注，避免拿错空间去做转换。
ExifParser::TaggedColorSpace ExifParser::taggedColorSpace(const QString &filePath)
{
    const HeadFile head = readTiffHead(filePath, 256 * 1024);
    if (head.tiff < 0) {
        return TaggedColorSpace::Unknown;
    }
    const Reader rd(head.data, head.tiff, head.little);
    const quint64 base = quint64(head.tiff);

    quint32 ifd0 = 0;
    if (!rd.readU32(base + 4, ifd0)) {
        return TaggedColorSpace::Unknown;
    }

    quint32 exifIfd = 0;
    int colorSpace = -1;
    walkIfd(rd, base, ifd0, [&](quint16 tag, quint16 type, quint32 cnt, quint32 val,
                                quint64 entry) {
        if (tag == 0x8769) {
            if (type == 4 || type == 13) {
                exifIfd = val;
            }
        } else if (tag == 0xA001) {
            colorSpace = inlineShortOrLong(rd, type, cnt, val, entry);
        }
        return true;
    });

    quint32 interopIfd = 0;
    if (exifIfd != 0) {
        walkIfd(rd, base, exifIfd, [&](quint16 tag, quint16 type, quint32 cnt, quint32 val,
                                       quint64 entry) {
            if (tag == 0xA001) {
                colorSpace = inlineShortOrLong(rd, type, cnt, val, entry);
            } else if (tag == 0xA005) {
                if (type == 4 || type == 13) {
                    interopIfd = val;
                }
            }
            return true;
        });
    }

    QString interop;
    if (interopIfd != 0) {
        walkIfd(rd, base, interopIfd, [&](quint16 tag, quint16 type, quint32 cnt, quint32 val,
                                          quint64 entry) {
            if (tag == 0x0001 && type == 2) {
                interop = rd.asciiValue(entry, val, cnt);
            }
            return true;
        });
    }

    const bool adobe = interop.startsWith(QLatin1String("R03"));
    const bool srgb = interop.startsWith(QLatin1String("R98"));
    if (colorSpace == 0xFFFF) {
        if (adobe) {
            return TaggedColorSpace::AdobeRgb;
        }
        if (srgb) {
            return TaggedColorSpace::SRgb;
        }
        return TaggedColorSpace::Uncalibrated;
    }
    if (colorSpace == 1) {
        return TaggedColorSpace::SRgb;
    }
    // 无 ColorSpace 标签：只信 InteropIndex。
    if (adobe) {
        return TaggedColorSpace::AdobeRgb;
    }
    if (srgb) {
        return TaggedColorSpace::SRgb;
    }
    return TaggedColorSpace::Unknown;
}
