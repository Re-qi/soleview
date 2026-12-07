#include "LivePhotoMetadata.h"
#include "LiveWindow.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QFile>
#include <QFileInfo>
#include <QIcon>
#include <QMessageBox>
#include <QTextStream>

namespace {

// 供主程序与自动化核验使用的输出：一行一个 key=value，中文说明放最后。
void printInfo(const LivePhoto::Info &info)
{
    QTextStream out(stdout);
    out << "live=" << (info.live ? "1" : "0") << '\n';
    out << "kind=" << LivePhoto::kindName(info.kind) << '\n';
    out << "source=" << LivePhoto::sourceName(info.source) << '\n';
    out << "flavor=" << info.flavor << '\n';
    out << "offset=" << info.videoOffset << '\n';
    out << "size=" << info.videoSize << '\n';
    out << "video=" << (info.videoPath.isEmpty() ? info.videoEntry : info.videoPath) << '\n';
    out << "detail=" << info.detail << '\n';
    out.flush();
}

} // namespace

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("SoleView Live"));
    QCoreApplication::setApplicationVersion(QStringLiteral("1.0"));
    app.setWindowIcon(QIcon(QStringLiteral(":/soleview.ico")));

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("SoleView 实况照片查看器：播放动态片段、逐帧选存、无损导出原始视频。"));
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption imageOpt(
        QStringLiteral("image"),
        QStringLiteral("要打开的实况照片（.jpg / .livp / HEIC 等）。"),
        QStringLiteral("path"));
    const QCommandLineOption probeOpt(
        QStringLiteral("probe-only"),
        QStringLiteral("只探测并输出来源信息，不开窗口（自动化核验用）。"));
    const QCommandLineOption shotOpt(
        QStringLiteral("frame-shot"),
        QStringLiteral("解出指定时刻的帧并保存为 PNG（配合 --at，自动化核验用）。"),
        QStringLiteral("png"));
    const QCommandLineOption atOpt(
        QStringLiteral("at"),
        QStringLiteral("配合 --frame-shot 的定位时刻（毫秒，默认 0）。"),
        QStringLiteral("ms"), QStringLiteral("0"));
    const QCommandLineOption reportOpt(
        QStringLiteral("report"),
        QStringLiteral("把解码结果写成一行 key=value 到该文件（自动化核验用）。"),
        QStringLiteral("txt"));
    parser.addOption(imageOpt);
    parser.addOption(probeOpt);
    parser.addOption(shotOpt);
    parser.addOption(atOpt);
    parser.addOption(reportOpt);
    parser.process(app);

    const QString imagePath = parser.value(imageOpt);
    if (imagePath.isEmpty()) {
        QTextStream err(stderr);
        err << "missing --image\n";
        return 2;
    }

    const LivePhoto::Info info = LivePhoto::probeFile(imagePath);
    if (parser.isSet(probeOpt)) {
        printInfo(info);
        return info.live ? 0 : 2;
    }
    if (!info.live) {
        QMessageBox::warning(nullptr, QStringLiteral("不是实况照片"),
                             QStringLiteral("这个文件里没有可播放的动态片段。\n%1")
                                 .arg(info.detail));
        return 2;
    }

    LiveWindow window(info);
    if (!window.ok()) {
        if (parser.isSet(shotOpt)) {
            QTextStream err(stderr);
            err << window.errorText() << '\n';
            return 3;
        }
        window.show();
        return app.exec();
    }

    if (parser.isSet(shotOpt)) {
        // 自动化核验路径：不开窗口，直接解帧 + 存图 + 写报告。
        qint64 ms = 0;
        bool ok = false;
        const qint64 parsed = parser.value(atOpt).toLongLong(&ok);
        if (ok)
            ms = qMax<qint64>(0, parsed);
        QString report;
        const bool shot = window.probeFrame(ms, parser.value(shotOpt), &report);
        const QString reportPath = parser.value(reportOpt);
        if (!reportPath.isEmpty()) {
            QFile f(reportPath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
                QTextStream out(&f);
                out << "ok=" << (shot ? "1" : "0") << '\n';
                out << report << '\n';
            }
        }
        QTextStream(stdout) << report << '\n';
        return shot ? 0 : 3;
    }

    window.show();
    return app.exec();
}
