// #48 短路径索引回归：PathNormalize 纯函数 + DirectoryLoader 真目录实测。
// 只依赖 Qt Core/Gui 与 Windows API，不建窗口，可在 CI 与本地直接跑。
#include "DirectoryLoader.h"
#include "PathNormalize.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QStringList>
#include <QUuid>

#include <cstdio>

#ifdef Q_OS_WIN
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

static int g_failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

// 8.3 短名查询：盘上没开 8.3 生成时返回空串（调用方按 SKIP 处理）。
static QString shortPathOf(const QString &longPath)
{
#ifdef Q_OS_WIN
    const QString native = QDir::toNativeSeparators(longPath);
    wchar_t buf[MAX_PATH * 2];
    const DWORD n = ::GetShortPathNameW(
        reinterpret_cast<const wchar_t *>(native.utf16()), buf, DWORD(sizeof(buf) / sizeof(buf[0])));
    if (n == 0 || n >= DWORD(sizeof(buf) / sizeof(buf[0]))) {
        return QString();
    }
    return QDir::fromNativeSeparators(QString::fromWCharArray(buf, int(n)));
#else
    Q_UNUSED(longPath);
    return QString();
#endif
}

static void touch(const QString &path)
{
    QFile f(path);
    if (f.open(QIODevice::WriteOnly)) {
        f.write("x");
        f.close();
    }
}

// 手工挂 8.3 别名：卷关闭 8dot3name 时系统不再自动生成短名，但 NTFS 仍允许
// 显式指定（等价 `fsutil file setshortname`）。先走 Win32 API，失败再退回 fsutil。
static bool setShortName(const QString &path, const QString &shortName)
{
#ifdef Q_OS_WIN
    const QString native = QDir::toNativeSeparators(path);
    HANDLE h = ::CreateFileW(reinterpret_cast<const wchar_t *>(native.utf16()),
                             FILE_WRITE_ATTRIBUTES,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        const BOOL ok = ::SetFileShortNameW(
            h, reinterpret_cast<const wchar_t *>(shortName.utf16()));
        ::CloseHandle(h);
        if (ok) {
            return true;
        }
    }
    QProcess fsutil;
    fsutil.start(QStringLiteral("fsutil"),
                 { QStringLiteral("file"), QStringLiteral("setshortname"),
                   QDir::toNativeSeparators(path), shortName });
    if (!fsutil.waitForFinished(5000)) {
        return false;
    }
    return fsutil.exitCode() == 0;
#else
    Q_UNUSED(path);
    Q_UNUSED(shortName);
    return false;
#endif
}

// 找一个真正可写的工作根目录（8.3 生成在 C: 默认开启，优先放 Public）。
static QString makeWorkRoot()
{
    const QString suffix = QUuid::createUuid().toString(QUuid::Id128);
    const QStringList candidates = {
        QStringLiteral("C:/Users/Public/soleview-shortpath-") + suffix,
        QDir::currentPath() + QStringLiteral("/shortpath-test-") + suffix,
        QDir::homePath() + QStringLiteral("/soleview-shortpath-") + suffix,
    };
    for (const QString &c : candidates) {
        if (QDir().mkpath(c)) {
            return c;
        }
    }
    return QString();
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    // 1. 空串与不存在的路径：原样返回，绝不返回空/异常串。
    {
        CHECK(PathNormalize::toLongPath(QString()).isEmpty());
        const QString missing = QStringLiteral("Z:/no/such/path/here.png");
        CHECK(PathNormalize::toLongPath(missing) == missing);
    }

    // 2. 大小写与分隔符归一：同一路径的两种写法必须同键。
    {
        CHECK(PathNormalize::pathKey(QStringLiteral("E:/A1/XiaoMiFeng/x.png"))
              == PathNormalize::pathKey(QStringLiteral("e:\\A1\\XiaoMiFeng\\X.PNG")));
        CHECK(PathNormalize::samePath(QStringLiteral("C:/Windows/System32"),
                                      QStringLiteral("c:/windows/system32")));
        CHECK(!PathNormalize::samePath(QStringLiteral("C:/a.png"),
                                       QStringLiteral("C:/b.png")));
    }

    // 3. #53：UNC 判定必须是纯字符串，且不能把设备前缀/畸形串当网络路径。
    {
        CHECK(PathNormalize::isUncPath(QStringLiteral("//server/share/x.png")));
        CHECK(PathNormalize::isUncPath(QStringLiteral("\\\\server\\share\\x.png")));
        CHECK(PathNormalize::isUncPath(QStringLiteral("//127.0.0.1/E$/a.png")));
        CHECK(!PathNormalize::isUncPath(QStringLiteral("C:/a.png")));
        CHECK(!PathNormalize::isUncPath(QStringLiteral("C:\\a.png")));
        CHECK(!PathNormalize::isUncPath(QStringLiteral("/a.png")));
        CHECK(!PathNormalize::isUncPath(QString()));
        CHECK(!PathNormalize::isUncPath(QStringLiteral("//")));
        CHECK(!PathNormalize::isUncPath(QStringLiteral("///x")));
        CHECK(!PathNormalize::isUncPath(QStringLiteral("//?/C:/a.png")));
    }

    // 4. 真目录：长名目录 + 长名图片，用 8.3 短路径建索引必须落在同一页位。
    // 8.3 短名按卷开关（E: 常见为关闭、C: 默认开启），所以工作目录优先用
    // C:\Users\Public；%TEMP% 在受限进程里可能不可写，仅作后备。结束整目录删除。
    const QString workRoot = makeWorkRoot();
    CHECK(!workRoot.isEmpty());
    if (!workRoot.isEmpty()) {
        const QString longDirName = QStringLiteral("VeryLongFolderNameForShortPathTest");
        const QString dirPath = workRoot + QLatin1Char('/') + longDirName;
        CHECK(QDir().mkpath(dirPath));
        const QStringList names = {
            QStringLiteral("AnotherLongImageNameNumberOne.png"),
            QStringLiteral("VeryLongImageNameNumberTwo.png"),
            QStringLiteral("YetAnotherLongImageNameThree.png"),
        };
        for (const QString &n : names) {
            touch(dirPath + QLatin1Char('/') + n);
        }

        const QString longAnchor = dirPath + QLatin1Char('/') + names.at(1);
        const DirectoryLoader::Index byLong =
            DirectoryLoader::buildIndex(longAnchor, 0, false, false);
        CHECK(byLong.files.size() == names.size());
        CHECK(byLong.anchor == 1);
        // #53：目录可达要如实带回来，GUI 才能不自己再 QDir::exists（网络盘上会卡）。
        CHECK(byLong.dirExists);
        // 不存在的目录：dirExists=false 且清单为空——「空目录」与「不可达」靠这个字段区分。
        const DirectoryLoader::Index missingDir = DirectoryLoader::buildIndexDir(
            workRoot + QStringLiteral("/no-such-dir-53"), longAnchor, 0, false, false);
        CHECK(!missingDir.dirExists);
        CHECK(missingDir.files.isEmpty());

        QString shortDir = shortPathOf(dirPath);
        QString shortAnchor = shortPathOf(longAnchor);
        // 卷关闭 8dot3name 时拿不到自动短名：显式挂一个别名，保证这一条回归在
        // 任何 NTFS 卷上都能真跑（而不是被 SKIP 掉）。
        if (shortDir.isEmpty() || shortDir == dirPath) {
            if (setShortName(dirPath, QStringLiteral("SLP48~1"))) {
                shortDir = shortPathOf(dirPath);
            }
        }
        if (shortAnchor.isEmpty() || shortAnchor == longAnchor) {
            if (setShortName(longAnchor, QStringLiteral("SLP48~2.PNG"))) {
                shortAnchor = shortPathOf(longAnchor);
            }
        }
        if (shortDir.isEmpty() || shortAnchor.isEmpty() || shortAnchor == longAnchor
            || shortDir == dirPath) {
            // 连显式别名都挂不上（非 NTFS / 无权限）：报 SKIP 但不判失败。
            std::printf("SKIP: 8.3 短名不可用（卷不支持显式短名）\n");
            std::printf("  root=%s\n  shortDir=%s\n  shortAnchor=%s\n", qPrintable(workRoot),
                        qPrintable(shortDir), qPrintable(shortAnchor));
        } else {
            // 短路径必须真的比长路径短（否则这卷上根本没生成短名）。
            CHECK(shortAnchor.compare(longAnchor, Qt::CaseInsensitive) != 0);

            const DirectoryLoader::Index byShort =
                DirectoryLoader::buildIndex(shortAnchor, 0, false, false);
            // ① 索引清单与长路径逐条一致（目录扫描永远给长名）。
            CHECK(byShort.files == byLong.files);
            // ② 锚点找得到，且与长路径落同一页位——这正是 #48 的验收点。
            CHECK(byShort.anchor >= 0);
            CHECK(byShort.anchor == byLong.anchor);

            // ③ applyIndex 后游标不被打回首张，下一张是第二张之后的那张。
            DirectoryLoader loader;
            CHECK(loader.applyIndex(byShort));
            CHECK(loader.index() == 1);
            CHECK(loader.current().compare(byLong.files.at(1), Qt::CaseInsensitive) == 0);
            CHECK(loader.next().compare(byLong.files.at(2), Qt::CaseInsensitive) == 0);
        }

        // 4. 大小写不同的长路径同样命中（资源管理器/脚本常见）。
        const QString foldedAnchor = longAnchor.toLower();
        const DirectoryLoader::Index byFolded =
            DirectoryLoader::buildIndex(foldedAnchor, 0, false, false);
        CHECK(byFolded.anchor == 1);

        QDir(workRoot).removeRecursively();   // 素材用完即删（AGENTS.md §四）
    }

    if (g_failures == 0) {
        std::printf("shortpath.pure: PASS\n");
        return 0;
    }
    std::printf("shortpath.pure: FAIL (%d)\n", g_failures);
    return 1;
}
