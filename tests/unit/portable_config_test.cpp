// BUG-20261129-03：便携 ZIP 的配置定位（#49）。
//
// 只测纯判定函数（不起 QApplication、不碰真实 %LOCALAPPDATA%）：
//   1) 便携标记（soleview.portable / .portable）只在程序目录里算数；
//   2) 配置路径等于「程序目录 + config.ini」；
//   3) isPortableConfigPath 认同目录、否掉别处，且不受末尾斜杠、大小写写法影响；
//   4) 目录不存在时判定不抛、不误判。
#include "Config.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <cstdio>

namespace {

int g_failures = 0;

void check(bool ok, const char *what)
{
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "FAIL: %s\n", what);
    } else {
        std::printf("OK: %s\n", what);
    }
}

bool touchFile(const QString &path, const QByteArray &content = QByteArray())
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        return false;
    }
    f.write(content);
    return true;
}

} // namespace

int main()
{
    QTemporaryDir tmp;
    check(tmp.isValid(), "临时目录可用");
    if (!tmp.isValid()) {
        return 1;
    }
    const QString appDir = QDir(tmp.path()).filePath(QStringLiteral("app"));
    const QString otherDir = QDir(tmp.path()).filePath(QStringLiteral("elsewhere"));
    QDir().mkpath(appDir);
    QDir().mkpath(otherDir);

    // ---- 1. 标记判定 ----
    check(!Config::hasPortableMarker(appDir), "空目录无便携标记");
    check(touchFile(QDir(appDir).filePath(QStringLiteral("soleview.portable"))),
          "写 soleview.portable 标记");
    check(Config::hasPortableMarker(appDir), "soleview.portable 被认出");
    check(!Config::hasPortableMarker(otherDir), "标记不是全局生效");

    QFile::remove(QDir(appDir).filePath(QStringLiteral("soleview.portable")));
    check(touchFile(QDir(appDir).filePath(QStringLiteral(".portable"))), "写 .portable 标记");
    check(Config::hasPortableMarker(appDir), ".portable 兼容旧口径");
    QFile::remove(QDir(appDir).filePath(QStringLiteral(".portable")));

    // ---- 2. 路径拼装 ----
    const QString cfg = Config::portableConfigPath(appDir);
    check(QFileInfo(cfg).fileName().endsWith(QStringLiteral(".ini")), "便携配置是 ini");
    check(QDir::cleanPath(QFileInfo(cfg).absolutePath()).compare(
              QDir::cleanPath(QDir(appDir).absolutePath()), Qt::CaseInsensitive) == 0,
          "便携配置落在程序目录");

    // ---- 3. 目录归属判定 ----
    check(Config::isPortableConfigPath(cfg, appDir), "同目录判为便携");
    check(Config::isPortableConfigPath(cfg, appDir + QLatin1Char('/')),
          "程序目录带尾斜杠仍判为便携");
    check(Config::isPortableConfigPath(cfg, appDir.toUpper()),
          "程序目录写法大小写不同仍判为便携（Windows 口径）");
    check(!Config::isPortableConfigPath(
              QDir(otherDir).filePath(QStringLiteral("config.ini")), appDir),
          "别处配置不判为便携");
    check(!Config::isPortableConfigPath(QString(), appDir), "空配置路径不判为便携");
    check(!Config::isPortableConfigPath(cfg, QString()), "空程序目录不判为便携");
    check(!Config::isPortableConfigPath(QStringLiteral("config.ini"), appDir),
          "相对路径不判为便携");

    // ---- 4. 目录不存在 ----
    const QString ghost = QDir(tmp.path()).filePath(QStringLiteral("no-such-dir"));
    check(!Config::hasPortableMarker(ghost), "不存在的目录没有标记");
    check(!Config::isPortableConfigPath(QDir(ghost).filePath(QStringLiteral("config.ini")),
                                       QDir(ghost).filePath(QStringLiteral("app"))),
          "不存在的别的目录不误判便携");
    check(!Config::isPortableConfigPath(QDir(ghost).filePath(QStringLiteral("config.ini")), tmp.path()),
          "目录缺失时按所在目录判，不靠存在性");

    std::printf("%s: failures=%d\n", g_failures ? "FAIL" : "PASS", g_failures);
    return g_failures == 0 ? 0 : 1;
}
