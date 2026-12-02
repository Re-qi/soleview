// 360° 全景查看器（SoleView 可选组件，独立进程）。
// ---------------------------------------------------------------------------
// 命令行（由主程序显式启动，分参数传递，路径带空格/中文不靠引号拼接）：
//   soleview-pano.exe --image <本地图片路径>
//                     [--heading <度>] [--pitch <度>] [--fov <垂直度>]
//                     [--ev <档>] [--bench <帧数>] [--bench-shot <输出png>]
// 退出码：0 正常 / 2 参数或图片不可读（或换图被拒）。
//
// 单实例约定（2026-12-02）：同一登录用户只保留一个全景窗口。启动时先抢占本地
// 命名管道；抢不到说明已有窗口在跑，就把本次的图片参数投递过去并退出，由那个
// 窗口换图并置前——这样主程序连点「以 360° 查看」不会累积出一排窗口。
// 关闭窗口即进程退出（16K 全景 RGB32 位图占数百 MB，不做常驻），下次再开自然是
// 「没有弹窗 → 新弹一个」。
// 本进程不读写 SoleView 配置，关闭即结束；主程序的原图与缩放状态不受影响。
#include "DecodeLimits.h"   // BUG-20261127-02：与主程序同一套解码门限
#include "PanoGlobe.h"
#include "PanoWindow.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QIcon>
#include <QImageReader>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QRegularExpression>
#include <QScreen>
#include <QSharedMemory>
#include <QThread>
#include <QTimer>
#include <cmath>
#include <cstdio>

#ifndef SOLEVIEW_PANO_VERSION
#ifdef QUIKVIEW_PANO_VERSION
#define SOLEVIEW_PANO_VERSION QUIKVIEW_PANO_VERSION
#else
#define SOLEVIEW_PANO_VERSION "0.0.0"
#endif
#endif

namespace {

// 投递超时：连接要短（没有实例时立刻回落到自建窗口），等回执可以宽一点——
// 换一张 16K HDR 要上百毫秒解码，不能让发起方误判为"没反应"。
constexpr int kConnectTimeoutMs = 400;
constexpr int kAckTimeoutMs = 15000;
// 刚启动的实例可能在"抢到锁"与"开始监听"之间有几毫秒空档，转发要允许重试。
constexpr int kForwardAttempts = 3;
constexpr int kForwardRetryMs = 200;

bool toDouble(const QString &text, double *out)
{
    bool ok = false;
    const double v = text.toDouble(&ok);
    if (ok)
        *out = v;
    return ok;
}

// 单实例通道名。Windows 命名管道本身按会话隔离，这里再带上用户名，避免同一台
// 机器上多用户互相串图。
QString instanceKey()
{
    QString user = qEnvironmentVariable("USERNAME");
    if (user.isEmpty())
        user = qEnvironmentVariable("USER");
    if (user.isEmpty())
        user = QStringLiteral("default");
    user.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_.-]")), QStringLiteral("_"));
    return QStringLiteral("soleview-pano-") + user;
}

QByteArray requestLine(const QString &path, double heading, double pitch, double fov, double ev)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("image"), path);
    obj.insert(QStringLiteral("heading"), heading);
    obj.insert(QStringLiteral("pitch"), pitch);
    obj.insert(QStringLiteral("fov"), fov);
    obj.insert(QStringLiteral("ev"), ev);
    return QJsonDocument(obj).toJson(QJsonDocument::Compact) + '\n';
}

// 把新图投递给已在运行的全景窗口。
// 返回 true = 确实有实例并已完成投递（本进程应直接退出）；false = 没有实例。
bool forwardToRunningInstance(const QByteArray &payload, QString *error)
{
    for (int attempt = 0; attempt < kForwardAttempts; ++attempt) {
        QLocalSocket socket;
        socket.connectToServer(instanceKey());
        if (!socket.waitForConnected(kConnectTimeoutMs)) {
            socket.abort();
            if (attempt + 1 < kForwardAttempts)
                QThread::msleep(kForwardRetryMs);
            continue;
        }

        socket.write(payload);
        if (!socket.waitForBytesWritten(3000)) {
            if (error)
                *error = QStringLiteral("无法把图片发送给已打开的全景窗口");
            socket.disconnectFromServer();
            return true;
        }

        // 等对端回执再退出：换图失败（文件损坏/超出解码尺寸）要如实返回非 0，
        // 而不是让用户面对一个停在旧图上的窗口却以为已经换过了。
        if (socket.waitForReadyRead(kAckTimeoutMs)) {
            const QByteArray ack = socket.readAll().trimmed();
            if (ack.startsWith("err:") && error)
                *error = QString::fromUtf8(ack.mid(4));
        }
        socket.disconnectFromServer();
        return true;
    }
    return false;
}

// 处理一条投递：换图 → 置前 → 回执。socket 用 deleteLater 收尾，避免在
// 信号槽里把它 delete 掉引起重入。
void serveRequest(QLocalSocket *socket, PanoWindow *window)
{
    QObject::connect(socket, &QLocalSocket::disconnected, socket, &QLocalSocket::deleteLater);

    // 一条请求就是一行 JSON；数据一般一次到齐，没到齐再等几轮。
    for (int i = 0; i < 5 && !socket->canReadLine()
                    && socket->state() == QLocalSocket::ConnectedState; ++i) {
        socket->waitForReadyRead(500);
    }
    const QByteArray line = socket->readLine();
    const QJsonObject obj = QJsonDocument::fromJson(line).object();

    const QString path = obj.value(QStringLiteral("image")).toString();
    const double heading = obj.value(QStringLiteral("heading")).toDouble(0.0);
    const double pitch = obj.value(QStringLiteral("pitch")).toDouble(0.0);
    const double fov = obj.value(QStringLiteral("fov")).toDouble(75.0);
    const double ev = obj.value(QStringLiteral("ev")).toDouble(0.0);

    QByteArray reply;
    if (path.isEmpty() || !QFileInfo(path).isFile()) {
        reply = QStringLiteral("err:图片不存在或不可读").toUtf8();
    } else if (window->openImage(path, heading, pitch, fov, float(ev))) {
        // 用户刚在主程序里点了「以 360° 查看」，这里把已有窗口恢复正常态并置前，
        // 视觉上等价于"新弹出一个窗口"，但省掉了一次进程冷启动。
        window->showNormal();
        window->raise();
        window->activateWindow();
        reply = QByteArrayLiteral("ok");
    } else {
        QString reason = window->property("panoError").toString();
        if (reason.isEmpty())
            reason = QStringLiteral("无法解码该图片");
        reply = QByteArrayLiteral("err:") + reason.toUtf8();
    }

    reply.append('\n');
    socket->write(reply);
    socket->flush();
    socket->waitForBytesWritten(1000);
    socket->disconnectFromServer();
}

// 应用图标：安装目录里有 .ico 就用它，否则用 RCC 内嵌的 :/soleview.ico。
// pano 曾经既没有 .rc 图标资源也没有这一步，任务栏里只剩一个空白通用图标。
void applyAppIcon()
{
    const QString base = QCoreApplication::applicationDirPath();
    const QStringList candidates{
        base + QStringLiteral("/soleview.ico"),
        base + QStringLiteral("/../resources/soleview.ico"),
        base + QStringLiteral("/../share/soleview/soleview.ico"),
        QStringLiteral(":/soleview.ico"),
    };
    for (const QString &iconPath : candidates) {
        if (QFileInfo::exists(iconPath)) {
            QApplication::setWindowIcon(QIcon(iconPath));
            return;
        }
    }
}

} // namespace

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    // 与主程序同一套解码内存口径（BUG-20261127-02），否则全景组件还卡在
    // Qt 默认的 256 MB 单次分配上限上。
    QImageReader::setAllocationLimit(DecodeLimits::kAllocationLimitMb);
    QApplication::setApplicationName(QStringLiteral("SoleView Panorama"));
    QApplication::setApplicationVersion(QStringLiteral(SOLEVIEW_PANO_VERSION));
    applyAppIcon();

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral(
        "SoleView 360° 全景查看器：拖动转视角，滚轮调整视野，Esc 退出。"));
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption imageOpt(QStringLiteral("image"), QStringLiteral("等距柱状全景图路径"),
                                QStringLiteral("path"));
    QCommandLineOption headingOpt(QStringLiteral("heading"), QStringLiteral("初始朝向（度）"),
                                  QStringLiteral("deg"));
    QCommandLineOption pitchOpt(QStringLiteral("pitch"), QStringLiteral("初始俯仰（度）"),
                                QStringLiteral("deg"));
    QCommandLineOption fovOpt(QStringLiteral("fov"), QStringLiteral("初始垂直视野（度）"),
                              QStringLiteral("deg"));
    QCommandLineOption evOpt(QStringLiteral("ev"),
                             QStringLiteral("HDR/EXR 曝光补偿（档，0 为自动预览）"),
                             QStringLiteral("ev"));
    QCommandLineOption benchOpt(QStringLiteral("bench"), QStringLiteral("渲染耗时验收：帧数"),
                                QStringLiteral("frames"));
    QCommandLineOption benchOutOpt(QStringLiteral("bench-out"),
                                   QStringLiteral("验收：把耗时与尺寸写成文本"),
                                   QStringLiteral("path"));
    QCommandLineOption benchShotOpt(QStringLiteral("bench-shot"),
                                    QStringLiteral("验收：把首帧渲染结果存为 PNG"),
                                    QStringLiteral("path"));
    parser.addOption(imageOpt);
    parser.addOption(headingOpt);
    parser.addOption(pitchOpt);
    parser.addOption(fovOpt);
    parser.addOption(evOpt);
    parser.addOption(benchOpt);
    parser.addOption(benchOutOpt);
    parser.addOption(benchShotOpt);
    parser.process(app);

    const QString path = parser.value(imageOpt);
    if (path.isEmpty()) {
        qCritical() << "缺少 --image";
        return 2;
    }
    if (!QFileInfo(path).isFile()) {
        qCritical() << "图片不存在" << path;
        return 2;
    }

    double heading = 0.0;
    double pitch = 0.0;
    double fov = 75.0;
    if (parser.isSet(headingOpt) && !toDouble(parser.value(headingOpt), &heading))
        heading = 0.0;
    if (parser.isSet(pitchOpt) && !toDouble(parser.value(pitchOpt), &pitch))
        pitch = 0.0;
    if (parser.isSet(fovOpt) && !toDouble(parser.value(fovOpt), &fov))
        fov = 75.0;

    double exposureEv = 0.0;
    if (parser.isSet(evOpt) && !toDouble(parser.value(evOpt), &exposureEv))
        exposureEv = 0.0;

    // 验收模式（--bench*）不参与单实例：探针并发跑时不该抢占用户已经开着的窗口。
    const bool benchMode = parser.isSet(benchOpt) || parser.isSet(benchShotOpt)
                           || parser.isSet(benchOutOpt);

    QLocalServer server;
    // 单实例互斥不能靠 QLocalServer::listen 失败——Windows 上命名管道是按
    // PIPE_UNLIMITED_INSTANCES 创建的，第二个进程照样 listen 成功，于是每个实例
    // 都以为自己是"唯一"的，用户连点两次就并排开出两个窗口。这里用共享内存段
    // 做真正的独占标记（段随最后一个持有进程退出而回收，不会留下死锁文件）。
    QSharedMemory instanceGuard(instanceKey() + QStringLiteral("-owner"));
    bool hosting = false;
    if (!benchMode) {
        hosting = instanceGuard.create(1);
        if (!hosting) {
            // 已有实例在跑：把这次要看的图投递过去，本进程随即退出。
            QString forwardError;
            if (forwardToRunningInstance(
                    requestLine(path, heading, pitch, fov, exposureEv), &forwardError)) {
                if (!forwardError.isEmpty()) {
                    qCritical().noquote() << "全景窗口换图失败：" << forwardError;
                    return 2;
                }
                return 0;
            }
            // 连不上 = 上一个实例异常退出、共享段尚未回收；再抢一次标记。
            hosting = instanceGuard.create(1);
            if (!hosting) {
                qWarning().noquote()
                    << "检测到已有全景实例但不响应，本次新开独立窗口（不会复用）";
            }
        }
        if (hosting && !server.listen(instanceKey())) {
            qWarning().noquote() << "单实例监听失败：" << server.errorString()
                                 << "（本次窗口仍可用，但再点「以 360° 查看」会多开一个窗口）";
        }
    }

    PanoWindow window(path, heading, pitch, fov, nullptr, float(exposureEv));
    if (!window.ok()) {
        qCritical() << "无法解码" << path << window.property("panoError").toString();
        if (hosting)
            QLocalServer::removeServer(instanceKey());
        return 2;
    }
    window.show();

    if (hosting) {
        QObject::connect(&server, &QLocalServer::newConnection, &app,
                         [&server, &window]() {
                             while (QLocalSocket *socket = server.nextPendingConnection())
                                 serveRequest(socket, &window);
                         });
        // 正常关闭时把管道名一并清掉，减少下次启动落到"僵尸管道"分支的机会。
        QObject::connect(&app, &QApplication::aboutToQuit, &app,
                         []() { QLocalServer::removeServer(instanceKey()); });
    }

    // 验收模式：渲染若干帧打印平均耗时，可同时落一张首帧 PNG（不占屏幕也能取证据）。
    if (parser.isSet(benchOpt)) {
        bool ok = false;
        const int frames = parser.value(benchOpt).toInt(&ok);
        if (ok && frames > 0) {
            const double full = window.globe()->benchFrameMs(frames, 1.0);
            const double half = window.globe()->benchFrameMs(frames, 0.5);
            const QString report =
                QStringLiteral("size=%1x%2 src=%3x%4 full=%5ms half=%6ms")
                    .arg(window.globe()->width())
                    .arg(window.globe()->height())
                    .arg(window.globe()->sourceSize().width())
                    .arg(window.globe()->sourceSize().height())
                    .arg(full, 0, 'f', 1)
                    .arg(half, 0, 'f', 1);
            qInfo().noquote() << report;
            std::fprintf(stdout, "%s\n", report.toUtf8().constData());
            std::fflush(stdout);
            if (parser.isSet(benchOutOpt)) {
                QFile f(parser.value(benchOutOpt));
                if (f.open(QIODevice::WriteOnly | QIODevice::Text))
                    f.write(report.toUtf8() + '\n');
            }
        }
        if (parser.isSet(benchShotOpt)) {
            window.globe()->resetView();
            const QString out = parser.value(benchShotOpt);
            // 抓整窗（含底部操作条与视野标签），这样截图能同时核对渲染与外壳。
            window.grab().save(out, "PNG");
            qInfo().noquote() << QStringLiteral("shot saved: %1").arg(out);
        }
        QTimer::singleShot(0, &app, &QApplication::quit);
        return app.exec();
    }

    return app.exec();
}
