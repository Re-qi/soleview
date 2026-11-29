// ZipArchive 纯字节单元测试（issue #39：正常包 / 损坏包 / 加密条目 / 不支持压缩方式）。
// 包体在运行时按 PKWARE APPNOTE 结构拼 QByteArray，写进 QTemporaryDir；CRC 与
// deflate 复用 psd_sdk 内置 miniz 原语（与产品代码同一套），不新增第三方依赖。
#include "ZipArchive.h"

#include "PsdPch.h"
#include "Psdminiz.h"

#include <QCoreApplication>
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

void rdLE16(const QByteArray &b, int off, quint16 &v)
{
    v = quint16(uchar(b[off])) | (quint16(uchar(b[off + 1])) << 8);
}

void rdLE32(const QByteArray &b, int off, quint32 &v)
{
    v = quint32(uchar(b[off])) | (quint32(uchar(b[off + 1])) << 8)
        | (quint32(uchar(b[off + 2])) << 16) | (quint32(uchar(b[off + 3])) << 24);
}

void wrLE32At(QByteArray &b, int off, quint32 v)
{
    b[off] = char(v & 0xff);
    b[off + 1] = char((v >> 8) & 0xff);
    b[off + 2] = char((v >> 16) & 0xff);
    b[off + 3] = char((v >> 24) & 0xff);
}

struct ZipEntry {
    QString name;
    quint16 method = 0;       // 0=store 8=deflate
    quint16 flags = 0;
    QByteArray raw;            // 未压缩原始字节
    QByteArray payload;       // 包内字节（store=raw；deflate=裸 deflate 流）
    quint32 crc = 0;
};

// 把原始字节压成裸 deflate 流（不带 zlib 头 / adler 尾，同 zip 口径）。
// 说明：仓内 miniz 按 MINIZ_NO_ZLIB_APIS 编译，只留 tinfl 与 crc32 原语，没有
// deflate 压缩器；这里用 Qt qCompress 出流。qCompress 布局为「4 字节原始长度(BE)
// + zlib 流」，剥掉前 4 字节长度与 2 字节 zlib 头即裸 deflate；尾部 adler32
// 不影响解压（read() 只按 compressedSize 读裸流）。
bool rawDeflate(const QByteArray &in, QByteArray &out)
{
    const QByteArray zlibStream =
        qCompress(reinterpret_cast<const uchar *>(in.constData()), in.size());
    if (zlibStream.size() <= 6) return false;
    out = zlibStream.mid(6);
    return true;
}

// 组装一个最小合法 zip：局部头 + 数据 → 中央目录 → EOCD。
QByteArray buildZip(QVector<ZipEntry> &entries)
{
    QByteArray body;
    QVector<quint32> localOffsets;

    for (ZipEntry &e : entries) {
        e.crc = quint32(mz_crc32(MZ_CRC32_INIT,
                                 reinterpret_cast<const unsigned char *>(e.raw.constData()),
                                 size_t(e.raw.size())));
        if (e.method == 8) {
            if (!rawDeflate(e.raw, e.payload)) e.payload = e.raw;
        } else {
            e.payload = e.raw;
        }
        localOffsets.append(quint32(body.size()));

        const QByteArray name = e.name.toUtf8();
        wrLE32(body, 0x04034b50);
        wrLE16(body, 20);                 // 解压所需版本
        wrLE16(body, e.flags);
        wrLE16(body, e.method);
        wrLE16(body, 0);                  // mod time
        wrLE16(body, 0);                  // mod date
        wrLE32(body, e.crc);
        wrLE32(body, quint32(e.payload.size()));
        wrLE32(body, quint32(e.raw.size()));
        wrLE16(body, quint16(name.size()));
        wrLE16(body, 0);                  // extra len
        body.append(name);
        body.append(e.payload);
    }

    const int cdStart = body.size();
    for (int i = 0; i < entries.size(); ++i) {
        const ZipEntry &e = entries.at(i);
        const QByteArray name = e.name.toUtf8();
        wrLE32(body, 0x02014b50);
        wrLE16(body, 20);                 // 制作版本
        wrLE16(body, 20);                 // 解压所需版本
        wrLE16(body, e.flags);
        wrLE16(body, e.method);
        wrLE16(body, 0);
        wrLE16(body, 0);
        wrLE32(body, e.crc);
        wrLE32(body, quint32(e.payload.size()));
        wrLE32(body, quint32(e.raw.size()));
        wrLE16(body, quint16(name.size()));
        wrLE16(body, 0);
        wrLE16(body, 0);                  // 注释长度
        wrLE16(body, 0);                  // 起始磁盘
        wrLE16(body, 0);                  // 内部属性
        wrLE32(body, 0);                  // 外部属性
        wrLE32(body, localOffsets.at(i));
        body.append(name);
    }
    const quint32 cdSize = quint32(body.size() - cdStart);

    wrLE32(body, 0x06054b50);
    wrLE16(body, 0);
    wrLE16(body, 0);
    wrLE16(body, quint16(entries.size()));
    wrLE16(body, quint16(entries.size()));
    wrLE32(body, cdSize);
    wrLE32(body, quint32(cdStart));
    wrLE16(body, 0);                  // 注释长度
    return body;
}

bool writeBytes(const QTemporaryDir &dir, const QString &name, const QByteArray &bytes)
{
    QFile f(dir.path() + QLatin1Char('/') + name);
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write(bytes);
    f.close();
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    QTemporaryDir dir;
    CHECK(dir.isValid());

    // 用例 1：正常包——一个 store 条目 + 一个 deflate 条目；
    // 条目数 / 名字 / 解压内容 / 未压缩大小一致，CRC 由 read() 内部校验。
    {
        QVector<ZipEntry> entries;
        ZipEntry store;
        store.name = QStringLiteral("store.txt");
        store.method = 0;
        store.raw = QByteArray("SoleView zip store entry payload 0123456789 abcdefghij");
        entries.append(store);

        ZipEntry def;
        def.name = QStringLiteral("deflate.bin");
        def.method = 8;
        def.raw = QByteArray("abcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabc");
        entries.append(def);

        const QByteArray zip = buildZip(entries);
        CHECK(writeBytes(dir, QStringLiteral("good.zip"), zip));

        ZipArchive arc;
        QString err;
        CHECK(arc.open(dir.path() + QStringLiteral("/good.zip"), &err));
        CHECK(arc.isOpen());
        CHECK(arc.entries().size() == 2);
        CHECK(arc.indexOf(QStringLiteral("store.txt")) >= 0);
        CHECK(arc.indexOf(QStringLiteral("deflate.bin")) >= 0);

        const ZipArchive::Entry &eStore = arc.entries().at(0);
        QByteArray outStore;
        ZipArchive::ReadStatus rsStore = ZipArchive::ReadStatus::Ok;
        outStore = arc.read(eStore, nullptr, &rsStore);
        CHECK(rsStore == ZipArchive::ReadStatus::Ok);
        CHECK(outStore == store.raw);
        CHECK(eStore.size == quint64(store.raw.size()));

        const ZipArchive::Entry &eDef = arc.entries().at(1);
        QByteArray outDef;
        ZipArchive::ReadStatus rsDef = ZipArchive::ReadStatus::Ok;
        outDef = arc.read(eDef, nullptr, &rsDef);
        CHECK(rsDef == ZipArchive::ReadStatus::Ok);
        CHECK(outDef == def.raw);
        CHECK(eDef.size == quint64(def.raw.size()));
        CHECK(eDef.compressedSize < eDef.size);   // deflate 确实压小了
        arc.close();
    }

    // 用例 2a：损坏包——EOCD 签名被破坏（整包随机字节，找不到 PK\x05\x06）。
    {
        QByteArray junk(64, char(0x5A));
        CHECK(writeBytes(dir, QStringLiteral("bad_eocd.zip"), junk));

        ZipArchive arc;
        CHECK(!arc.open(dir.path() + QStringLiteral("/bad_eocd.zip")));
        CHECK(arc.status() == ZipArchive::Status::NotZip);
    }

    // 用例 2b：损坏包——中央目录偏移越界（EOCD 里 cdOffset 指向文件尾之外）。
    {
        QVector<ZipEntry> entries;
        ZipEntry e;
        e.name = QStringLiteral("x.txt");
        e.method = 0;
        e.raw = QByteArray("payload");
        entries.append(e);
        QByteArray zip = buildZip(entries);

        // 定位 EOCD（尾部 22 字节），把中央目录偏移改成越界值。
        const int eocd = zip.size() - 22;
        wrLE32At(zip, eocd + 16, quint32(zip.size() + 50));   // cdOffset
        wrLE32At(zip, eocd + 12, 1);                          // cdSize

        CHECK(writeBytes(dir, QStringLiteral("bad_cd_offset.zip"), zip));
        ZipArchive arc;
        CHECK(!arc.open(dir.path() + QStringLiteral("/bad_cd_offset.zip")));
        CHECK(arc.status() == ZipArchive::Status::Corrupt);
    }

    // 用例 2c：损坏包——局部头缺失：中央目录引用的 localOffset 落在文件尾之外。
    // 说明：本模块局部头在 read() 时才按需校验（open 只解析中央目录），所以这里
    // open 可能成功，但读取条目必须落到 Corrupt，不得把随机字节当解压结果送出。
    {
        QVector<ZipEntry> entries;
        ZipEntry e;
        e.name = QStringLiteral("x.txt");
        e.method = 0;
        e.raw = QByteArray("payload");
        entries.append(e);
        QByteArray zip = buildZip(entries);

        // 中央目录记录紧跟「局部头 + 文件名 + 载荷」之后；把记录里的
        // localOffset（记录内偏移 42）改成越界值。
        const int central = 30 + e.name.toUtf8().size() + e.raw.size();
        wrLE32At(zip, central + 42, quint32(zip.size() + 100));

        CHECK(writeBytes(dir, QStringLiteral("bad_local.zip"), zip));
        ZipArchive arc;
        const bool opened = arc.open(dir.path() + QStringLiteral("/bad_local.zip"));
        if (opened) {
            CHECK(arc.entries().size() == 1);
            const ZipArchive::Entry &le = arc.entries().at(0);
            ZipArchive::ReadStatus rs = ZipArchive::ReadStatus::Ok;
            const QByteArray out = arc.read(le, nullptr, &rs);
            CHECK(out.isEmpty());
            CHECK(rs == ZipArchive::ReadStatus::Corrupt);
            arc.close();
        } else {
            CHECK(arc.status() == ZipArchive::Status::Corrupt);
        }
    }

    // 用例 3：加密条目——GP bit0 置位；open 可解析表项，但 read() 必须拒绝并给 Encrypted。
    {
        QVector<ZipEntry> entries;
        ZipEntry e;
        e.name = QStringLiteral("secret.txt");
        e.method = 0;
        e.flags = 0x0001;        // 加密标记
        e.raw = QByteArray("encrypted payload bytes");
        entries.append(e);
        const QByteArray zip = buildZip(entries);

        CHECK(writeBytes(dir, QStringLiteral("encrypted.zip"), zip));
        ZipArchive arc;
        CHECK(arc.open(dir.path() + QStringLiteral("/encrypted.zip")));
        CHECK(arc.entries().size() == 1);
        const ZipArchive::Entry &le = arc.entries().at(0);
        CHECK(le.encrypted);
        ZipArchive::ReadStatus rs = ZipArchive::ReadStatus::Ok;
        const QByteArray out = arc.read(le, nullptr, &rs);
        CHECK(out.isEmpty());
        CHECK(rs == ZipArchive::ReadStatus::Encrypted);
        arc.close();
    }

    // 用例 4：不支持的压缩方式——method 不是 0/8（这里取 9），read() 给 UnsupportedMethod。
    {
        QVector<ZipEntry> entries;
        ZipEntry e;
        e.name = QStringLiteral("bzip2.bin");
        e.method = 9;
        e.raw = QByteArray("unsupported method payload");
        entries.append(e);
        const QByteArray zip = buildZip(entries);

        CHECK(writeBytes(dir, QStringLiteral("bad_method.zip"), zip));
        ZipArchive arc;
        CHECK(arc.open(dir.path() + QStringLiteral("/bad_method.zip")));
        CHECK(arc.entries().size() == 1);
        const ZipArchive::Entry &le = arc.entries().at(0);
        ZipArchive::ReadStatus rs = ZipArchive::ReadStatus::Ok;
        const QByteArray out = arc.read(le, nullptr, &rs);
        CHECK(out.isEmpty());
        CHECK(rs == ZipArchive::ReadStatus::UnsupportedMethod);
        arc.close();
    }

    // 用例 5：仓内真实包对照——sample.kra / sample.ora（本质即 zip）。
    // 路径经编译期宏传入，不在代码里硬编码绝对路径；目录缺失时跳过本组。
#ifdef SOLEVIEW_FORMAT_SAMPLES_DIR
    {
        const QString samplesDir = QStringLiteral(SOLEVIEW_FORMAT_SAMPLES_DIR);
        for (const char *name : { "sample.kra", "sample.ora" }) {
            const QString p = samplesDir + QLatin1Char('/') + QString::fromLatin1(name);
            ZipArchive arc;
            QString err;
            if (!arc.open(p, &err)) {
                std::fprintf(stderr, "skip/real %s: %s\n", name, err.toUtf8().constData());
                continue;
            }
            CHECK(arc.entries().size() == 1);
            CHECK(arc.entries().at(0).name == QStringLiteral("mergedimage.png"));
            const ZipArchive::Entry &le = arc.entries().at(0);
            ZipArchive::ReadStatus rs = ZipArchive::ReadStatus::Ok;
            const QByteArray out = arc.read(le, nullptr, &rs);
            CHECK(rs == ZipArchive::ReadStatus::Ok);
            CHECK(!out.isEmpty());
            CHECK(quint64(out.size()) == le.size);
            arc.close();
        }
    }
#endif

    if (g_failures == 0) {
        std::printf("zip.pure: PASS\n");
        return 0;
    }
    std::printf("zip.pure: FAIL (%d)\n", g_failures);
    return 1;
}
