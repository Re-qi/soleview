#include <QApplication>
#include "PerfProbe.h"
#include <QCommandLineParser>
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QIcon>
#include <QImageReader>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLocale>
#include <QStandardPaths>

#include <QTimer>
#include <QTranslator>
#ifdef HAS_OPENEXR
#include <ImfThreading.h>
#endif
#include "Config.h"
#include "DecodeLimits.h"
#include "DecodeService.h"
#include "HdrExrDecode.h"
#include "LanguageRuntime.h"
#include "BootPreloader.h"
#include "CompareWindow.h"
#include "LivePhotoExtension.h"
#include "MainWindow.h"
#include "PanoExtension.h"
#include "PyramidEngine.h"
#include "Theme.h"
#include "UpdateChecker.h"

#ifdef Q_OS_WIN
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>
#endif

#ifndef SOLEVIEW_VERSION
#ifdef QUIKVIEW_VERSION
#define SOLEVIEW_VERSION QUIKVIEW_VERSION
#else
#define SOLEVIEW_VERSION "0.0.0"
#endif
#endif

namespace {

// beta 独立通道（SOLEVIEW_CHANNEL_BETA）：与正式版共用同一套代码，但应用名、
// 配置目录、单实例键、AppUserModelID 全部隔离，二者可以同机并存、互不顶掉。
#ifdef SOLEVIEW_CHANNEL_BETA
constexpr const char *kAppName = "SoleView Beta";
constexpr const wchar_t *kAppUserModelId = L"SoleView.Beta";
constexpr const char *kSingleInstancePrefix = "SoleView-Beta-";
constexpr bool kListenLegacyInstance = false;
#else
constexpr const char *kAppName = "SoleView";
constexpr const wchar_t *kAppUserModelId = L"SoleView.App";
constexpr const char *kSingleInstancePrefix = "SoleView-";
constexpr bool kListenLegacyInstance = true;
#endif

// 单实例键：SoleView[-Beta]-<RuntimeLocation 哈希>（正式版另兼容旧版 QuikView-<哈希> 双监听）。
// 只带固定名字会让多用户/多会话互相顶掉，所以把当前用户的运行时目录路径也算进去。
QString runtimeLocationDigest()
{
    const QString scope = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    const QByteArray digest =
        QCryptographicHash::hash(scope.toUtf8(), QCryptographicHash::Sha1).toHex().left(16);
    return QString::fromLatin1(digest);
}

QString singleInstanceKey()
{
    return QString::fromLatin1(kSingleInstancePrefix) + runtimeLocationDigest();
}

QString legacySingleInstanceKey()
{
    return QStringLiteral("QuikView-") + runtimeLocationDigest();
}

} // namespace

int main(int argc, char *argv[])
{
    PerfProbe::mark(PerfProbe::StartupSequence, "startup-main", "");
    // 高 DPI：Qt6 默认开启，这里显式声明保证跨平台一致
    QApplication app(argc, argv);
    PerfProbe::mark(PerfProbe::StartupSequence, "startup-qt-ready", "");
#ifdef HAS_OPENEXR
    // OpenEXR 的全局工作线程数默认 0（单线程），16K EXR 全解码因此慢一个数量级。
    // 上限钉在 decodeThreadCount()（min(核数,8)）：DecodeService 另有自己的线程池，
    // 两个池叠加会过度订阅；缩略图路径在 decodeExr 内按文件显式传 1 线程。
    Imf::setGlobalThreadCount(HdrExrDecode::decodeThreadCount());
#endif
    // 解码内存门限（BUG-20261127-02）：Qt 6 默认只允许单次解码分配 256 MB，
    // 超过就让 QImageReader 直接失败，6400 万～1 亿像素的大图因此根本打不开，
    // 还被误报成「文件可能已损坏」。抬到与 DecodeLimits 门限相称的额度；
    // 门限之外由各处 exceeds() 在解码前拒绝，不会真去申请几十 GB。
    QImageReader::setAllocationLimit(DecodeLimits::kAllocationLimitMb);
    QApplication::setApplicationName(QString::fromLatin1(kAppName));
    QApplication::setApplicationVersion(QStringLiteral(SOLEVIEW_VERSION));
    QApplication::setOrganizationName(QStringLiteral("SoleView"));
    // 任务栏/固定快捷方式的显示名：exe 名是小写 soleview.exe，不显式给 displayName
    // 时分组与固定名称会回落到 exe 文件名。
    QGuiApplication::setApplicationDisplayName(QString::fromLatin1(kAppName));
#ifdef Q_OS_WIN
    // 进程级 AppUserModelID：Windows 按它把窗口归组、决定固定后名称与跳转列表，
    // 与 exe 名解耦。shell32 已在 CMakeLists 链接。
    SetCurrentProcessExplicitAppUserModelID(kAppUserModelId);
#endif

    // Honeyview 铬件：默认 UI 字体（微软雅黑 9pt）
    QApplication::setFont(QFont(QStringLiteral("Microsoft YaHei UI"), 9));

    // 数字一律用 ASCII 0-9（BUG-20261128-01）。
    // 用户在繁体中文环境里看到设置页「缓存大小」的 300 被画成苏州码子「〣〇〇」：
    // QSpinBox/QDoubleSpinBox 走 QLocale 格式化数字，一旦系统 locale 的数字表不是 0-9，
    // 界面上就全是本地数字。这里把「数字/日期等格式」的默认 locale 钉成 C（ASCII 数字、
    // 小数点「.」、无千分位）；界面语言仍由 LangRuntime 的 .qm 决定，QLocale::system()
    // 保持不变（「跟随系统」判语言还要用它）。必须在建任何控件之前调用——控件的
    // locale 是构造时从默认 locale 继承的。
    QLocale::setDefault(QLocale::c());

    // 应用图标：先找磁盘上的 ico（方便换肤/调试），落空则用 RCC 内嵌的 :/soleview.ico（兼容 :/quikview.ico）。
    // 安装目录里只有 exe + DLL、没有外部 .ico 时，全靠内嵌这一层；
    // 窗口图标不再依赖 resources/ 是否被打包进去。
    {
        const QString base = QCoreApplication::applicationDirPath();
        const QStringList candidates = {
            base + QStringLiteral("/../resources/soleview.ico"),
            base + QStringLiteral("/resources/soleview.ico"),
            base + QStringLiteral("/soleview.ico"),
            QStringLiteral(":/soleview.ico"),
            QStringLiteral(":/quikview.ico"),
        };
        for (const QString &iconPath : candidates) {
            if (QFileInfo::exists(iconPath)) {
                app.setWindowIcon(QIcon(iconPath));
                break;
            }
        }
    }

    // 冒烟/截图隔离（M-07）：测试参数下把配置指向临时文件，真实 config.ini
    // 一个字节都不动。必须在任何 Config::instance() 调用之前完成——本文件
    // L76 取 language() 就已经建立单例，那时 parser 还没解析。
    // 覆盖 --smoke / --screenshot / --screenshot-ui 三类会跑真实流程的模式；
    // 用 pid 区分，避免并发冒烟互相踩临时配置。
    {
        const QStringList rawArgs = QCoreApplication::arguments();
        bool isolated = false;
        for (const QString &arg : rawArgs) {
            if (arg == QLatin1String("--smoke") || arg.startsWith(QLatin1String("--smoke="))
                || arg == QLatin1String("--screenshot") || arg.startsWith(QLatin1String("--screenshot="))
                || arg == QLatin1String("--screenshot-ui") || arg.startsWith(QLatin1String("--screenshot-ui="))) {
                isolated = true;
                break;
            }
        }
        // 外部显式指定路径时不覆盖：浅色/深色主题截图需要预置配置内容。
        if (isolated && qEnvironmentVariableIsEmpty("SOLEVIEW_CONFIG_PATH")
            && qEnvironmentVariableIsEmpty("QUIKVIEW_CONFIG_PATH")) {
            const QString tmpPath = QDir::tempPath()
                + QStringLiteral("/soleview-smoke-%1.ini")
                      .arg(QCoreApplication::applicationPid());
            qputenv("SOLEVIEW_CONFIG_PATH", tmpPath.toLocal8Bit());
        }
    }

    // 翻译（qt_add_translations 生成并嵌入到 :/i18n）
    // 批次23 #87：翻译器改成应用级单例（LanguageRuntime.h），启动装载与运行期
    // 切换走同一入口；程序目录 translations/ 下的 .qm 也能被装上（与「打开语言
    // 文件夹」按钮同一落点）。缺 .qm 时保持中文并留一条日志，不静默假装生效。
    {
        QString langError;
        LangRuntime::Manager::instance().installAtStartup(Config::instance().language(),
                                                          &langError);
        if (!langError.isEmpty())
            qWarning() << "[i18n]" << langError;
    }

    // 主题：三档 dark/light/system；system 按 Windows 深浅色解析。
    // 首次解析前先装好系统深浅色监听，避免启动瞬间错过切换事件。
    Theme::installSystemWatcher(app);
    UiStyle::setBlurMaterial(Config::instance().blurMaterial());   // 磨砂开关先于 QSS 安装
    Theme::applySetting(app, Config::instance().theme());

    // 一次性迁移：老版本「单击屏幕两侧翻页」是灰显项，但保存设置时 addCheckUnavailable
    // 也会把 mouse/click_side_pageturn 写盘（默认 false），存量配置里很可能是 false。
    // 本次接线默认 true，规则：etc/migrated_side_click 标记不存在时忽略旧值、强制按
    // true 处理并写入标记（顺带把键归一为 true），标记存在后才以配置为准。
    {
        QSettings &s = Config::instance().settings();
        if (!s.contains(QStringLiteral("etc/migrated_side_click"))) {
            s.setValue(QStringLiteral("etc/migrated_side_click"), true);
            s.setValue(QStringLiteral("config/mouse/click_side_pageturn"), true);
        }
        // 一次性迁移（2026-11-21 打开入口单）：右键「打开文件夹…」已并入「打开」，
        // 菜单目录里不再有 open_folder 节点，存量配置里的这个可见性开关已无消费点。
        // 清掉，避免留一个「改了没反应」的过时配置项；标记键同样只写一次。
        if (!s.contains(QStringLiteral("etc/migrated_open_folder_item"))) {
            s.setValue(QStringLiteral("etc/migrated_open_folder_item"), true);
            s.remove(QStringLiteral("config/appmenu/open_folder"));
        }
    }

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("SoleView - a fast, clean image viewer"));
    parser.addHelpOption();
    parser.addVersionOption();
    // 调试：--settings 启动后直接打开设置对话框（用于自动化截图验证）
    QCommandLineOption settingsOpt(QStringLiteral("settings"),
                                   QStringLiteral("Open the settings dialog on start"));
    parser.addOption(settingsOpt);
    // 调试：--view-mode <actual|fit|width> 打开文件后切浏览方式（冒烟自动化用）
    QCommandLineOption viewModeOpt(QStringLiteral("view-mode"),
                                   QStringLiteral("View mode after opening: actual|fit|width"),
                                   QStringLiteral("mode"));
    parser.addOption(viewModeOpt);
    const QCommandLineOption gpuCanvasOpt(QStringLiteral("gpu-canvas"),
                                          QStringLiteral("Try the D3D11 canvas for this session"));
    parser.addOption(gpuCanvasOpt);
    // 调试：--smoke <cmd> 首图就绪后执行单条命令（next/prev/next10/prev10/...）
    QCommandLineOption smokeOpt(QStringLiteral("smoke"),
                                QStringLiteral("Run a smoke-test command after the first image loads"),
                                QStringLiteral("cmd"));
    parser.addOption(smokeOpt);
    // 调试：--screenshot <out.png> 全部命令执行完后 QWidget::grab() 自渲染保存并退出。
    // Qt 内部渲染与 DPR 无关，绕开外部 PrintWindow/ImageGrab 在高 DPI 虚拟化下的裁剪/错位。
    QCommandLineOption shotOpt(QStringLiteral("screenshot"),
                               QStringLiteral("Grab the window to <out.png> after all commands, then quit"),
                               QStringLiteral("out"));
    parser.addOption(shotOpt);
    // 调试：--shot-delay <ms> 覆盖截图前等待（默认 全部命令后 +2.2s）。
    // 用于抓只活 2 秒的 toast / 过渡动画这类「截图总是差一点」的状态。
    QCommandLineOption shotDelayOpt(QStringLiteral("shot-delay"),
                                    QStringLiteral("Override screenshot delay in ms"),
                                    QStringLiteral("ms"));
    parser.addOption(shotDelayOpt);
    // 调试：--screenshot-ui <out.png> 抓「当前最上层的那个窗口」（菜单 > 模态框 > 活动窗口 > 主窗口）。
    // 二级界面（设置/图片转换/图片信息/右键菜单）都是独立顶层窗口，window.grab() 截不到。
    QCommandLineOption shotUiOpt(QStringLiteral("screenshot-ui"),
                                 QStringLiteral("Grab the active top-level window (menu/dialog) to <out.png>"),
                                 QStringLiteral("out"));
    parser.addOption(shotUiOpt);
    // 调试：--check-update 启动 1.2s 后做一次手动检查（验证 toast / 代理链路）
    QCommandLineOption checkUpdateOpt(QStringLiteral("check-update"),
                                      QStringLiteral("Run a manual update check on start"));
    parser.addOption(checkUpdateOpt);
    // 调试：--update-selftest <out.txt> 版本比较自测，结果写文件后退出
    // （WIN32 子系统没有 stdout，所以落到文件里）
    QCommandLineOption updateSelftestOpt(QStringLiteral("update-selftest"),
                                         QStringLiteral("Write version-comparison self-test to <out.txt>"),
                                         QStringLiteral("out"));
    parser.addOption(updateSelftestOpt);
    // #16 首版：双图并排对比（--compare A B），不建主窗口。
    QCommandLineOption compareOpt(QStringLiteral("compare"),
                                  QStringLiteral("Open side-by-side compare window with two files"));
    parser.addOption(compareOpt);
    parser.addPositionalArgument(QStringLiteral("file"), QStringLiteral("Image file to open"));
    parser.process(app);

    // 版本比较自测：只依赖纯逻辑，不创建窗口。
    if (parser.isSet(updateSelftestOpt)) {
        struct Case {
            const char *a;
            const char *b;
            int want;
        };
        const Case cases[] = {
            { "0.4.0", "0.4.1", -1 },
            { "0.4.0", "0.5.0", -1 },
            { "0.4.0-dev", "0.4.0", -1 },
            { "0.10.0", "0.9.9", 1 },
            { "v0.4.1", "0.4.0", 1 },
            { "0.4.0", "0.4.0", 0 },
        };
        QStringList lines;
        int failed = 0;
        for (const Case &c : cases) {
            const int got = UpdateChecker::compareVersions(QString::fromLatin1(c.a),
                                                           QString::fromLatin1(c.b));
            const bool ok = (got == c.want);
            if (!ok)
                ++failed;
            lines << QStringLiteral("%1 %2 vs %3 -> %4 (want %5)")
                         .arg(ok ? QStringLiteral("PASS") : QStringLiteral("FAIL"))
                         .arg(QString::fromLatin1(c.a))
                         .arg(QString::fromLatin1(c.b))
                         .arg(got)
                         .arg(c.want);
        }
        lines << QStringLiteral("current = %1").arg(QStringLiteral(SOLEVIEW_VERSION));
        lines << QStringLiteral("RESULT: %1").arg(failed == 0 ? QStringLiteral("PASS")
                                                              : QStringLiteral("FAIL"));
        QFile out(parser.value(updateSelftestOpt));
        if (out.open(QIODevice::WriteOnly | QIODevice::Text))
            out.write(lines.join(QLatin1Char('\n')).toUtf8() + '\n');
        return failed == 0 ? 0 : 1;
    }

    // 扩展安装源探针：打印两个组件当前解析到的源后退出（不建主窗口）。
    if (const QString extProbe = qEnvironmentVariable("SOLEVIEW_EXT_PROBE"); !extProbe.isEmpty()) {
        QFile out(extProbe);
        if (out.open(QIODevice::WriteOnly | QIODevice::Text)) {
            out.write(QStringLiteral("pano=%1\nlive=%2\n")
                          .arg(PanoExt::Manager::instance().sourceUrl(),
                               LivePhotoExt::Manager::instance().sourceUrl())
                          .toUtf8());
        }
        return 0;
    }

    // #16 首版：双图并排对比。独立窗口、不建主窗口，也不参与单实例转发。
    if (parser.isSet(compareOpt)) {
        const QStringList files = parser.positionalArguments();
        if (files.size() < 2) {
            qCritical("--compare requires two image paths");
            return 2;
        }
        CompareWindow window;
window.resize(1280, 820);
        window.show();
        window.loadImages(files.at(0), files.at(1));

        // 离屏验收：PROBE 写尺寸/倍率/中心，SHOT 存窗口截图，然后退出。
        const QString probe = qEnvironmentVariable("SOLEVIEW_COMPARE_PROBE");
        const QString shot = qEnvironmentVariable("SOLEVIEW_COMPARE_SHOT");
        if (!probe.isEmpty() || !shot.isEmpty()) {
            QTimer::singleShot(1500, &window, [&window, probe, shot]() {
                if (!shot.isEmpty())
                    window.grab().save(shot);
                if (!probe.isEmpty()) {
                    QFile out(probe);
                    if (out.open(QIODevice::WriteOnly | QIODevice::Text)) {
                        out.write(window.smokeReport().toUtf8());
                        out.write(window.syncSelfCheck().toUtf8());
                    }
                }
                QCoreApplication::quit();
            });
        }
        return app.exec();
    }

    // —— 单实例 ——
    // 文件关联后，用户双击第二张图如果新开一个进程，任务栏就会堆窗口，也不像原版习惯。
    // 这里用 QLocalServer 命名管道：第二个实例把文件路径发给首实例后自己退出。
    // 带调试参数的调用（--smoke / --screenshot / --settings …）不参与转发，
    // 否则自动化会「跑到已有窗口里」，截图和冒烟全部失真。
    const bool debugRun = parser.isSet(settingsOpt) || parser.isSet(viewModeOpt)
                          || parser.isSet(smokeOpt) || parser.isSet(shotOpt)
                          || parser.isSet(shotUiOpt) || parser.isSet(shotDelayOpt)
                          || parser.isSet(checkUpdateOpt) || parser.isSet(gpuCanvasOpt)
                          || !qEnvironmentVariableIsEmpty("SOLEVIEW_MENU_PROBE");
    // 单实例开关（设置页「不允许多个实例」，inverted：config/allow_multiple_instances）。
    // 默认键为 true = 允许多开（2026-11-12 定稿）；用户勾上该开关才写 false 启用单实例。
    // 关闭时 serverKey 留空，下方 `if (!serverKey.isEmpty())` 分支天然不监听、不转发。
    // 调试参数继续绕过单实例。
    const bool singleInstance = !Config::instance().allowMultipleInstances();
    QString serverKey;
    QString legacyServerKey;
    if (!debugRun && singleInstance) {
        serverKey = singleInstanceKey();
        if (kListenLegacyInstance)
            legacyServerKey = legacySingleInstanceKey();
        auto tryForward = [&parser](const QString &targetKey) -> bool {
            QLocalSocket probe;
            probe.connectToServer(targetKey);
            if (!probe.waitForConnected(300))
                return false;
            const QStringList args = parser.positionalArguments();
            if (!args.isEmpty()) {
                probe.write(args.first().toUtf8());
            }
            probe.write("\n");
            probe.flush();
            probe.waitForBytesWritten(1000);
            probe.disconnectFromServer();
            return true;
        };
        if (tryForward(serverKey) || tryForward(legacyServerKey)) {
            return 0;
        }
    }

    PerfProbe::mark(PerfProbe::StartupSequence, "startup-window-begin", "");
    // #40 启动预解码：命令行单图在窗口建造前就开始解码，与建窗/首绘并行。
    // 前台请求时选项与图源一致才复用（否则 BootPreloader::take 直接作废走原路径）。
    {
        const QStringList bootFiles = parser.positionalArguments();
        if (!bootFiles.isEmpty()) {
            // S3a：TIFF 一律交给 MainWindow 的后台探测决定瓦片/普通路径；
            // 启动预解码不在这里同步开 TIFF（网络盘会卡住建窗前的主线程）。
            if (!PyramidEngine::isTiffPath(bootFiles.first())) {
                // start() 内部按 MainWindow::openFile 同口径归一化反斜杠 / 相对
                // 路径 / 8.3 短名，这里保持只传原始命令行参数。
                BootPreloader::start(bootFiles.first());
            }
        }
    }

    MainWindow window(nullptr, parser.isSet(gpuCanvasOpt) || Config::instance().gpuCanvas());
    // 窗口几何持久化单：show() 之前恢复，避免先按默认尺寸闪一下再跳到记录位置。
    // 空 ini 不记录 → 内部直接返回，保持构造默认，等价旧行为。
    window.restoreWindowGeometry();
    // 先提交首图解码，与 Windows 显示主窗口并行。后台结果仍由 GUI 事件循环消费。
    const QStringList files = parser.positionalArguments();
    if (!files.isEmpty()) {
        window.openFileFitting(files.first());
    } else if (Config::instance().restoreLastFileOnStart()) {
        window.restoreSession();
    }

    PerfProbe::mark(PerfProbe::StartupSequence, "startup-before-show", "");
    // 冷开去阻塞：仅对「有快速视口预览」的格式（JPEG/PNG/WebP）暂停 show 的首轮
    // 铬件重绘，等预览帧到达再一次性放出来。HDR/EXR/TIFF/压缩包没有快预览，
    // 保持原节奏，避免多等一次铬件首绘造成回退；无图/失败 500ms 兜底。
    const bool deferPaint = window.startupPaintDeferralWanted();
    PerfProbe::mark(PerfProbe::StartupSequence, "startup-defer-paint", deferPaint ? "1" : "0");
    if (deferPaint) {
        window.setUpdatesEnabled(false);
    }
    // 菜单宽度探针：建窗后立即导出并退出，不进事件循环、不触发首绘。
    if (const QString menuProbe = qEnvironmentVariable("SOLEVIEW_MENU_PROBE"); !menuProbe.isEmpty()) {
        QFile out(menuProbe);
        if (out.open(QIODevice::WriteOnly | QIODevice::Text))
            out.write(window.menuProbeReport().toUtf8());
        return 0;
    }
    window.show();
    // P1 关闭竞态验收钩子（仅显式环境变量）：在首建任务仍在飞时走真实 close()。
    if (const int closeMs = qEnvironmentVariableIntValue("SOLEVIEW_CLOSE_AFTER_MS");
        closeMs > 0) {
        QTimer::singleShot(closeMs, &window, [&window]() { window.close(); });
    }
    if (deferPaint) {
        QTimer::singleShot(500, &window, [&window]() {
            if (!window.updatesEnabled()) {
                window.setUpdatesEnabled(true);
            }
        });
    }
    PerfProbe::mark(PerfProbe::StartupSequence, "startup-window-shown", "");

    // 首实例挂监听（SoleView-* 主管道 + QuikView-* 旧管道双监听，过渡期兼容旧快捷方式）：
    // 收到路径就切图并把自己拉到前台（栈对象随 main 结束在 ~QApplication 之前销毁）
    QLocalServer ipcServer;
    QLocalServer legacyIpcServer;
    if (!serverKey.isEmpty()) {
        auto bindIpc = [&window](QLocalServer &srv, const QString &key) {
            QLocalServer::removeServer(key);   // 上个会话崩溃留下的孤儿套接字
            if (!srv.listen(key)) {
                qWarning() << "[single-instance] listen failed:" << key << srv.errorString();
                return;
            }
            QObject::connect(&srv, &QLocalServer::newConnection, &window, [&srv, &window]() {
                while (QLocalSocket *sock = srv.nextPendingConnection()) {
                    QObject::connect(sock, &QLocalSocket::readyRead, &window, [sock, &window]() {
                        const QString path = QString::fromUtf8(sock->readAll()).trimmed();
                        if (!path.isEmpty()) {
                            // 第二实例转发文件 = 显式打开图片，同样按图调窗
                            window.openFileFitting(path);
                        }
                        if (window.isMinimized()) {
                            window.showNormal();
                        }
                        window.show();
                        window.raise();
                        window.activateWindow();
#ifdef Q_OS_WIN
                        // Qt 的 activateWindow 在后台进程里常被前台锁挡掉，补一次 Win32 调用
                        SetForegroundWindow(reinterpret_cast<HWND>(window.winId()));
#endif
                        sock->disconnectFromServer();
                    });
                    QObject::connect(sock, &QLocalSocket::disconnected,
                                     sock, &QLocalSocket::deleteLater);
                }
            });
        };
        bindIpc(ipcServer, serverKey);
        if (!legacyServerKey.isEmpty())
            bindIpc(legacyIpcServer, legacyServerKey);
    }

    // 检查更新：结果提示条由 UpdateNotifier 统一负责（手动/自动共用）。
    new UpdateNotifier(&window, &window);

    // 自动检查默认开（2026-11-12 定稿）；启动 5s 后再发，绝不阻塞启动路径，24h 限频。
    if (Config::instance().checkUpdatesOnStartup()) {
        QTimer::singleShot(5000, &window, []() {
            qDebug() << "[update] startup auto check (delayed 5s)";
            UpdateChecker::instance().check(UpdateChecker::Mode::Automatic);
        });
    }

    if (parser.isSet(checkUpdateOpt)) {
        QTimer::singleShot(1200, &window, []() {
            qDebug() << "[update] manual check from --check-update";
            UpdateChecker::instance().check(UpdateChecker::Mode::Manual);
        });
    }

    int settleDelay = 2500;   // 无 smoke 命令时的默认截图等待（首图异步加载）
    if (parser.isSet(smokeOpt)) {
        // 首图异步加载，1.5s 起步逐条执行（间隔 1.3s）；不自动退出（外部 taskkill 收尾）
        const QStringList cmds = parser.value(smokeOpt).split(u',');
        int delay = 1500;
        for (const QString &c : cmds) {
            QTimer::singleShot(delay, &window, [&window, c]() {
                window.runSmokeCommand(c.trimmed());
            });
            delay += 1300;
        }
        settleDelay = delay + 900;   // 全部命令执行完再留渲染余量
    }

    if (parser.isSet(shotDelayOpt)) {
        settleDelay = parser.value(shotDelayOpt).toInt();
    }

    if (parser.isSet(shotOpt)) {
        const QString out = parser.value(shotOpt);
        QTimer::singleShot(settleDelay, &window, [&window, out]() {
            window.grab().save(out);
            QApplication::quit();
        });
    }

    if (parser.isSet(shotUiOpt)) {
        const QString out = parser.value(shotUiOpt);
        QTimer::singleShot(settleDelay + 250, &window, [&window, out]() {
            QWidget *target = QApplication::activePopupWidget();
            if (!target) target = QApplication::activeModalWidget();
            if (!target) {
                // 非模态对话框：取最后一个可见的顶层窗口。
                // QDialog 的 windowType 是 Qt::Dialog 而不是 Qt::Window，
                // 只认 Window 会漏掉非模态 QDialog（会被截成主窗口）。
                const auto tops = QApplication::topLevelWidgets();
                for (QWidget *w : tops) {
                    const Qt::WindowType type = w->windowType();
                    if (w != &window && w->isVisible()
                        && (type == Qt::Window || type == Qt::Dialog)) {
                        target = w;
                    }
                }
            }
            if (!target) target = QApplication::activeWindow();
            if (!target) target = &window;
            target->grab().save(out);
            QApplication::quit();
        });
    }

    if (parser.isSet(viewModeOpt)) {
        const QString vm = parser.value(viewModeOpt);
        // openFile 异步加载，showImage 会按当前浏览方式重放，这里先设好状态即可
        if (vm == QLatin1String("actual")) {
            window.setZoomMode(0);
        } else if (vm == QLatin1String("width")) {
            window.setZoomMode(2);
        } else if (vm == QLatin1String("fit")) {
            window.setZoomMode(1);
        }
    }

    if (parser.isSet(settingsOpt)) {
        window.openSettings();
    }

    const int exitCode = app.exec();
    // P1：先取消首建并等当前带写完，再让 QApplication 析构；否则 pool 线程可能在
    // Qt 全局析构后继续调用 Qt 对象（离屏退出期崩溃的根因）。
    window.cancelBackgroundBuild();
    DecodeService::instance().shutdown();
    // #40：进程退出前作废未消费的预解码帧，避免大图在这之后仍占内存。
    BootPreloader::reset();
    return exitCode;
}
