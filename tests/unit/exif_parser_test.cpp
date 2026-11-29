// ExifParser 纯字节单元测试（issue #39：正常方向标签 / 截断 / 越界偏移 + DPI 口径）。
// 坏样本全部在运行时按 JPEG APP1 + TIFF IFD 结构拼 QByteArray，写进 QTemporaryDir，
// 不向仓库提交任何二进制 fixture；不引入 QtTest / gtest / Catch2。
#include "ExifParser.h"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>

#include <cmath>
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

void wrLE16(QByteArray &b, quint16 v)
{
    b.append(char(v & 0xff));
    b.append(char((v >> 8) & 0xff));
}

void wrLE32(QByteArray &b, quint32 v)
{
    b.append(char(v & 0xff));
    b.append(char((v >> 8) & 0xff));
    b.append(char((v >> 16) & 0xff));
    b.append(char((v >> 24) & 0xff));
}

// 一条 IFD0 条目：tail 非空时 value 字段由构造器填尾数据相对 TIFF 起点的偏移。
struct ExifEntry {
    quint16 tag = 0;
    quint16 type = 0;      // 2=ASCII 3=SHORT 4=LONG 5=RATIONAL
    quint32 count = 0;
    quint32 value = 0;     // 内联值
    QByteArray tail;        // 挂在 IFD 之后的尾数据（可空）
};

// 拼 TIFF 块（小端）：头 8 字节 + IFD0 + 尾数据区。
QByteArray buildTiff(const QList<ExifEntry> &entries)
{
    const int n = entries.size();
    const int ifdLen = 2 + 12 * n + 4;
    const int tailBase = 8 + ifdLen;

    QByteArray tiff;
    tiff.append("II", 2);
    wrLE16(tiff, 42);            // 魔数 42
    wrLE32(tiff, 8);             // IFD0 紧跟头后

    QByteArray tail;
    QList<quint32> tailOffset;
    for (const ExifEntry &e : entries) {
        quint32 off = 0;
        if (!e.tail.isEmpty()) {
            off = quint32(tailBase + tail.size());
            tail.append(e.tail);
        }
        tailOffset.append(off);
    }

    wrLE16(tiff, quint16(n));
    for (int i = 0; i < n; ++i) {
        const ExifEntry &e = entries.at(i);
        wrLE16(tiff, e.tag);
        wrLE16(tiff, e.type);
        wrLE32(tiff, e.count);
        const quint32 v = e.tail.isEmpty() ? e.value : tailOffset.at(i);
        wrLE32(tiff, v);
    }
    wrLE32(tiff, 0);             // 下一个 IFD 指针 = 0
    tiff.append(tail);
    return tiff;
}

// 包成 JPEG：SOI + APP1(Exif\0\0 + TIFF) + EOI。
QByteArray wrapApp1(const QByteArray &tiff)
{
    QByteArray out;
    out.append(char(0xFF)); out.append(char(0xD8));
    out.append(char(0xFF)); out.append(char(0xE1));
    const quint16 segLen = quint16(2 + 6 + tiff.size());
    wrLE16(out, segLen);
    out.append("Exif\0\0", 6);
    out.append(tiff);
    out.append(char(0xFF)); out.append(char(0xD9));
    return out;
}

bool writeBytes(const QTemporaryDir &dir, const QString &name, const QByteArray &bytes)
{
    QFile f(dir.path() + QLatin1Char('/') + name);
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write(bytes);
    f.close();
    return true;
}

QByteArray rational(quint32 num, quint32 den)
{
    QByteArray b;
    wrLE32(b, num);
    wrLE32(b, den);
    return b;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    QTemporaryDir dir;
    CHECK(dir.isValid());

    // 用例 1：正常 IFD0——携带方向标签（Orientation=6）、制造商标签与分辨率记录。
    // 说明：当前 ExifParser::Result 不把 Orientation 暴露进 tags（方向读取归属
    // ImageProbe / RotateLossless，本模块只输出通用键值表）；这里验证带方向标签的
    // 正常 IFD0 能被安全遍历，已识别标签不误判、不崩溃。
    {
        QList<ExifEntry> entries;
        ExifEntry orient;
        orient.tag = 0x0112; orient.type = 3; orient.count = 1; orient.value = 6;
        entries.append(orient);
        ExifEntry make;
        make.tag = 0x010F; make.type = 2; make.count = 8;
        make.tail = QByteArray("TestCam\0", 8);
        entries.append(make);
        ExifEntry rx;
        rx.tag = 0x011A; rx.type = 5; rx.count = 1; rx.tail = rational(72, 1);
        entries.append(rx);
        ExifEntry ry;
        ry.tag = 0x011B; ry.type = 5; ry.count = 1; ry.tail = rational(72, 1);
        entries.append(ry);
        ExifEntry unit;
        unit.tag = 0x0128; unit.type = 3; unit.count = 1; unit.value = 2;
        entries.append(unit);

        const QByteArray tiff = buildTiff(entries);
        CHECK(writeBytes(dir, QStringLiteral("good.jpg"), wrapApp1(tiff)));

        const ExifParser::Result r = ExifParser::parse(dir.path() + QStringLiteral("/good.jpg"));
        CHECK(r.tags.value(QStringLiteral("相机制造商")) == QStringLiteral("TestCam"));

        const ExifParser::Dpi d = ExifParser::dpi(dir.path() + QStringLiteral("/good.jpg"));
        CHECK(std::fabs(d.x - 72.0) < 0.01);
        CHECK(std::fabs(d.y - 72.0) < 0.01);
    }

    // 用例 2a：截断输入——APP1 段长度谎报，且 TIFF 主体中途被砍掉。
    // 解析器不得崩溃 / 死循环，也不得把残缺条目误判为有值。
    {
        ExifEntry make;
        make.tag = 0x010F; make.type = 2; make.count = 8;
        make.tail = QByteArray("Trunc\0\0\0", 8);
        QByteArray tiff = buildTiff({make});
        // 中途截断：只保留前一大半，尾部 ASCII 串与 IFD 收尾被切掉。
        tiff.truncate(tiff.size() / 2);
        QByteArray jpeg = wrapApp1(tiff);
        // 段长度按未截断的完整 TIFF 谎报（远超实际剩余字节）。
        // 直接重写 APP1 长度字段：FF D8 FF E1 <len16>。
        const quint16 lieLen = quint16(2 + 6 + tiff.size() + 40);
        jpeg[4] = char(lieLen & 0xff);
        jpeg[5] = char((lieLen >> 8) & 0xff);

        CHECK(writeBytes(dir, QStringLiteral("trunc_app1.jpg"), jpeg));
        const ExifParser::Result r =
            ExifParser::parse(dir.path() + QStringLiteral("/trunc_app1.jpg"));
        CHECK(r.tags.isEmpty());
    }

    // 用例 2b：IFD 条目中途截断——声明 3 条，文件里只落到第 1 条半。
    {
        QList<ExifEntry> entries;
        for (int i = 0; i < 3; ++i) {
            ExifEntry e;
            e.tag = quint16(0x010F + i);
            e.type = 2; e.count = 8;
            e.tail = QByteArray("abcd\0\0\0\0", 8);
            entries.append(e);
        }
        QByteArray tiff = buildTiff(entries);
        // 砍到 IFD 计数 + 第一条目的中途。
        const int cut = 8 + 2 + 12 + 6;
        tiff.truncate(cut);

        CHECK(writeBytes(dir, QStringLiteral("trunc_ifd.jpg"), wrapApp1(tiff)));
        const ExifParser::Result r =
            ExifParser::parse(dir.path() + QStringLiteral("/trunc_ifd.jpg"));
        CHECK(r.tags.isEmpty());
    }

    // 用例 3a：越界偏移——ASCII 条目值指针指向文件尾之外。
    {
        ExifEntry make;
        make.tag = 0x010F; make.type = 2; make.count = 8;
        make.value = 0x3FFFFFFF;      // 越界偏移，不挂尾数据
        const QByteArray tiff = buildTiff({make});

        CHECK(writeBytes(dir, QStringLiteral("oob_value.jpg"), wrapApp1(tiff)));
        const ExifParser::Result r =
            ExifParser::parse(dir.path() + QStringLiteral("/oob_value.jpg"));
        CHECK(r.tags.isEmpty());
    }

    // 用例 3b：IFD0 指针越界——TIFF 头里的 IFD0 偏移指向文件尾之外。
    {
        QByteArray tiff;
        tiff.append("II", 2);
        wrLE16(tiff, 42);
        wrLE32(tiff, 0x01000000);     // IFD0 偏移越界
        tiff.append(QByteArray(20, char(0)));

        CHECK(writeBytes(dir, QStringLiteral("oob_ifd.jpg"), wrapApp1(tiff)));
        const ExifParser::Result r =
            ExifParser::parse(dir.path() + QStringLiteral("/oob_ifd.jpg"));
        CHECK(r.tags.isEmpty());
    }

    // 用例 4：无分辨率记录——dpi() 必须返回 0（调用方按 96 dpi 假设处理）。
    {
        ExifEntry make;
        make.tag = 0x010F; make.type = 2; make.count = 8;
        make.tail = QByteArray("NoDpi\0\0", 8);
        const QByteArray tiff = buildTiff({make});

        CHECK(writeBytes(dir, QStringLiteral("no_dpi.jpg"), wrapApp1(tiff)));
        const ExifParser::Dpi d = ExifParser::dpi(dir.path() + QStringLiteral("/no_dpi.jpg"));
        CHECK(d.x == 0.0);
        CHECK(d.y == 0.0);
    }

    // 用例 5：ResolutionUnit=3（厘米口径）按 2.54 折算成像素/英寸。
    // 记录 100 / 200 每厘米 → 期望 254.0 / 508.0 每英寸。
    {
        QList<ExifEntry> entries;
        ExifEntry rx;
        rx.tag = 0x011A; rx.type = 5; rx.count = 1; rx.tail = rational(100, 1);
        entries.append(rx);
        ExifEntry ry;
        ry.tag = 0x011B; ry.type = 5; ry.count = 1; ry.tail = rational(200, 1);
        entries.append(ry);
        ExifEntry unit;
        unit.tag = 0x0128; unit.type = 3; unit.count = 1; unit.value = 3;
        entries.append(unit);

        const QByteArray tiff = buildTiff(entries);
        CHECK(writeBytes(dir, QStringLiteral("unit_cm.jpg"), wrapApp1(tiff)));
        const ExifParser::Dpi d = ExifParser::dpi(dir.path() + QStringLiteral("/unit_cm.jpg"));
        CHECK(std::fabs(d.x - 254.0) < 0.01);
        CHECK(std::fabs(d.y - 508.0) < 0.01);
    }

    if (g_failures == 0) {
        std::printf("exif.pure: PASS\n");
        return 0;
    }
    std::printf("exif.pure: FAIL (%d)\n", g_failures);
    return 1;
}
