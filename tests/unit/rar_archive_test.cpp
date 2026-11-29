// RarArchive 纯字节单测（候选 #41）：真实 RAR4/RAR5 样本 + 拒绝路径。
// 样本目录由 CMake 宏 SOLEVIEW_FORMAT_SAMPLES_DIR 注入；缺样本时逐条跳过，
// 不把「找不到文件」伪装成通过。
#include "RarArchive.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QString>

#include <cstdio>

static int g_failures = 0;
static int g_skipped = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

namespace {

QString samplePath(const char *name)
{
#ifdef SOLEVIEW_FORMAT_SAMPLES_DIR
    const QString dir = QStringLiteral(SOLEVIEW_FORMAT_SAMPLES_DIR);
    const QString path = dir + QLatin1Char('/') + QString::fromLatin1(name);
    if (QFileInfo::exists(path)) {
        return path;
    }
#endif
    return QString();
}

// 拒绝路径：open 必须明确失败，且不能对外发布任何条目/字节。
void expectReject(const char *name, IArchive::Status expected)
{
#ifndef HAS_LIBARCHIVE
    // stub 对任何包（含坏包）都是统一 Unsupported；拒绝行为两版都成立。
    expected = IArchive::Status::Unsupported;
#endif
    const QString path = samplePath(name);
    if (path.isEmpty()) {
        std::fprintf(stderr, "skip/rar %s: sample not found\n", name);
        ++g_skipped;
        return;
    }
    RarArchive arc;
    QString err;
    const bool opened = arc.open(path, &err);
    CHECK(!opened);
    if (opened) {
        // 极端情况（libarchive 升版改变了拒绝时机）：至少不许把脏字节交出去。
        for (const IArchive::Entry &e : arc.entries()) {
            IArchive::ReadStatus rs = IArchive::ReadStatus::Ok;
            const QByteArray out = arc.read(e, nullptr, &rs);
            CHECK(out.isEmpty());
            CHECK(rs != IArchive::ReadStatus::Ok);
        }
        ++g_failures;
    }
    CHECK(arc.status() == expected);
    CHECK(arc.entries().isEmpty());
    CHECK(!arc.isOpen());
    CHECK(!err.isEmpty());
    if (arc.status() != expected) {
        std::fprintf(stderr, "  %s status=%d want=%d err=%s\n", name, int(arc.status()),
                     int(expected), qPrintable(err));
    }
    arc.close();
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

#ifdef HAS_LIBARCHIVE
    // 1. RAR4 普通包：条目清单与解压字节都正确（含子目录条目与空条目）。
    {
        const QString path = samplePath("rar4-sample.rar");
        if (path.isEmpty()) {
            std::fprintf(stderr, "skip/rar rar4-sample.rar: sample not found\n");
            ++g_skipped;
        } else {
            RarArchive arc;
            QString err;
            CHECK(arc.open(path, &err));
            CHECK(arc.status() == IArchive::Status::Ok);
            CHECK(arc.entries().size() == 5);
            CHECK(arc.indexOf(QStringLiteral("test.txt")) == 0);
            CHECK(arc.indexOf(QStringLiteral("testlink")) == 1);
            CHECK(arc.indexOf(QStringLiteral("testdir/test.txt")) == 2);
            CHECK(arc.indexOf(QStringLiteral("not-in-archive.txt")) < 0);
            if (arc.entries().size() == 5) {
                const QByteArray want("test text document\r\n");
                for (int i : {0, 2}) {
                    IArchive::ReadStatus rs = IArchive::ReadStatus::Ok;
                    const QByteArray out = arc.read(arc.entries().at(i), &err, &rs);
                    CHECK(rs == IArchive::ReadStatus::Ok);
                    CHECK(out == want);
                }
                for (int i : {1, 3, 4}) {
                    IArchive::ReadStatus rs = IArchive::ReadStatus::Ok;
                    const QByteArray out = arc.read(arc.entries().at(i), &err, &rs);
                    CHECK(rs == IArchive::ReadStatus::Ok);
                    CHECK(out.isEmpty());
                }
            }
            arc.close();
        }
    }

    // 2. RAR5 普通包：单条目 1200 字节，读完长度与声明一致。
    {
        const QString path = samplePath("rar5-sample.rar");
        if (path.isEmpty()) {
            std::fprintf(stderr, "skip/rar rar5-sample.rar: sample not found\n");
            ++g_skipped;
        } else {
            RarArchive arc;
            QString err;
            CHECK(arc.open(path, &err));
            CHECK(arc.entries().size() == 1);
            if (arc.entries().size() == 1) {
                const IArchive::Entry &e = arc.entries().at(0);
                CHECK(e.name == QStringLiteral("test.bin"));
                CHECK(e.size == 1200);
                IArchive::ReadStatus rs = IArchive::ReadStatus::Ok;
                const QByteArray out = arc.read(e, &err, &rs);
                CHECK(rs == IArchive::ReadStatus::Ok);
                CHECK(out.size() == 1200);
            }
            arc.close();
        }
    }

    // 3. 内含图片的 RAR4/CBR（实机截图用样本）：图片条目全部可列、可读。
    {
        const QString path = samplePath("rar4-images.cbr");
        if (path.isEmpty()) {
            std::fprintf(stderr, "skip/rar rar4-images.cbr: sample not found\n");
            ++g_skipped;
        } else {
            RarArchive arc;
            QString err;
            CHECK(arc.open(path, &err));
            CHECK(arc.entries().size() == 3);
            for (const IArchive::Entry &e : arc.entries()) {
                CHECK(e.name.endsWith(QLatin1String(".png")));
                IArchive::ReadStatus rs = IArchive::ReadStatus::Ok;
                const QByteArray out = arc.read(e, &err, &rs);
                CHECK(rs == IArchive::ReadStatus::Ok);
                CHECK(!out.isEmpty());
                CHECK(out.size() == int(e.size));
                CHECK(out.startsWith(QByteArray("\x89PNG\r\n\x1a\n", 8)));
            }
            arc.close();
        }
    }

#endif // HAS_LIBARCHIVE

    // 4. 拒绝路径：加密内容 / 加密文件名 / 固实 / 分卷 / 损坏表。
    // 两种构建都跑：有 libarchive 时逐类判定，stub 时统一判 Unsupported。
    expectReject("rar4-encrypted.rar", IArchive::Status::Encrypted);
    expectReject("rar4-enc-filenames.rar", IArchive::Status::Encrypted);
    expectReject("rar4-solid-encrypted.rar", IArchive::Status::Unsupported);
    expectReject("rar4-multivol-part1.rar", IArchive::Status::Unsupported);
    expectReject("rar5-bad-tables.rar", IArchive::Status::Corrupt);

#ifdef HAS_LIBARCHIVE
    // 5. 空路径：NotFound，不给条目。
    {
        RarArchive arc;
        QString err;
        CHECK(!arc.open(QString(), &err));
        CHECK(arc.status() == IArchive::Status::NotFound);
        CHECK(arc.entries().isEmpty());
    }
#else
    // 无 libarchive 的构建：只验证 stub 明确拒绝，不误判好包为失败。
    // CMake 检测不到 libarchive 时不定义 HAS_LIBARCHIVE，此分支必须全绿。
    {
        RarArchive arc;
        QString err;
        const QString path = samplePath("rar4-sample.rar");
        CHECK(!arc.open(path.isEmpty() ? QStringLiteral("dummy.rar") : path, &err));
        CHECK(arc.status() == IArchive::Status::Unsupported);
        CHECK(arc.entries().isEmpty());
        CHECK(!arc.isOpen());
        CHECK(err.contains(QStringLiteral("不支持")));
        const QByteArray out = arc.read(IArchive::Entry(), &err, nullptr);
        CHECK(out.isEmpty());
        IArchive::ReadStatus rs = IArchive::ReadStatus::Ok;
        CHECK(arc.read(IArchive::Entry(), nullptr, &rs).isEmpty());
        CHECK(rs == IArchive::ReadStatus::UnsupportedMethod);
    }
#endif // HAS_LIBARCHIVE

    if (g_failures == 0) {
        std::printf("rar.pure: PASS (%d skipped)\n", g_skipped);
        return 0;
    }
    std::printf("rar.pure: FAIL (%d, %d skipped)\n", g_failures, g_skipped);
    return 1;
}
