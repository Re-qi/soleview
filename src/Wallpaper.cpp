#include "Wallpaper.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QUrl>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

bool setDesktopWallpaper(const QString &imagePath, QString *errorOut)
{
#ifdef Q_OS_WIN
    // SystemParametersInfoW 要求路径为绝对路径（BMP 最稳，JPG/PNG 视系统支持）
    const int ok = SystemParametersInfoW(
        SPI_SETDESKWALLPAPER, 0,
        reinterpret_cast<void *>(const_cast<wchar_t *>(reinterpret_cast<const wchar_t *>(imagePath.utf16()))),
        SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
    if (!ok && errorOut) {
        *errorOut = QCoreApplication::translate("Wallpaper", "SystemParametersInfo 失败 (GetLastError=%1)").arg(GetLastError());
    }
    return ok != 0;
#elif defined(Q_OS_LINUX)
    // Linux 移植：桌面环境各自一套接口，这里按「能用的最通用一条」实现——
    // GNOME / Cinnamon / MATE 走 gsettings，Xfce 走 xfconf-query，其余明确失败。
    // 无 gsettings 或其 schema 时命令会非零退出，按失败返回并给出可读原因。
    const QString abs = QFileInfo(imagePath).absoluteFilePath();
    if (!QFileInfo::exists(abs)) {
        if (errorOut) *errorOut = QCoreApplication::translate("Wallpaper", "图片不存在：%1").arg(abs);
        return false;
    }
    const QString uri = QUrl::fromLocalFile(abs).toString(QUrl::FullyEncoded);

    auto runTool = [](const QString &tool, const QStringList &args, int *codeOut) -> bool {
        if (QStandardPaths::findExecutable(tool).isEmpty()) {
            return false;   // 没装这个工具，交给下一个候选
        }
        QProcess proc;
        proc.start(tool, args);
        if (!proc.waitForFinished(4000)) {
            proc.kill();
            proc.waitForFinished(500);
            *codeOut = -1;
            return true;    // 工具存在但执行失败：不再尝试其它后端，如实报错
        }
        *codeOut = proc.exitCode();
        return true;
    };

    int code = -1;
    if (runTool(QStringLiteral("gsettings"),
                { QStringLiteral("set"), QStringLiteral("org.gnome.desktop.background"),
                  QStringLiteral("picture-uri"), uri }, &code)) {
        if (code == 0) {
            // 深色模式另有一份键；旧版桌面没有该键，失败不算整体失败。
            QProcess dark;
            dark.start(QStringLiteral("gsettings"),
                       { QStringLiteral("set"), QStringLiteral("org.gnome.desktop.background"),
                         QStringLiteral("picture-uri-dark"), uri });
            dark.waitForFinished(4000);
            return true;
        }
        if (errorOut) {
            *errorOut = QCoreApplication::translate("Wallpaper", "gsettings 设置失败（退出码 %1）").arg(code);
        }
        return false;
    }
    if (runTool(QStringLiteral("xfconf-query"),
                { QStringLiteral("-c"), QStringLiteral("xfce4-desktop"),
                  QStringLiteral("-p"), QStringLiteral("/backdrop/screen0/monitor0/workspace0/last-image"),
                  QStringLiteral("-s"), abs }, &code)) {
        if (code == 0) {
            return true;
        }
        if (errorOut) {
            *errorOut = QCoreApplication::translate("Wallpaper", "xfconf-query 设置失败（退出码 %1）").arg(code);
        }
        return false;
    }
    if (errorOut) {
        *errorOut = QCoreApplication::translate(
            "Wallpaper", "当前桌面环境不支持命令行设壁纸（未找到 gsettings / xfconf-query）");
    }
    return false;
#else
    Q_UNUSED(imagePath);
    if (errorOut) *errorOut = QCoreApplication::translate("Wallpaper", "设壁纸仅支持 Windows / Linux 桌面");
    return false;
#endif
}
