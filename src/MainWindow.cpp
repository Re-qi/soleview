#include "MainWindow.h"

#include "EdgeResizer.h"

#include "ArchiveKinds.h"
#include "CommandCatalog.h"
#include "CompareWindow.h"
#include "DecodeLimits.h"
#include "DecodeService.h"
#include "DirWatchPolicy.h"
#include "DockLayout.h"
#include "DialogShell.h"
#include "FlipProbe.h"
#include "ChromeLayoutMath.h"
#include "ImagePerf.h"
#include "LanguageRuntime.h"
#include "NetworkIo.h"
#include "PerfProbe.h"
#include "PhotoFolderPanel.h"
#include "RenameDialog.h"
#include "ThemeProbe.h"
#include "UiFont.h"
#include "UncDirectoryWatcher.h"

#include <QFutureWatcher>
#include <QtConcurrent/QtConcurrentRun>

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QColor>
#include <QColorSpace>
#include <QContextMenuEvent>
#include <QCursor>
#include <QDateTime>
#include <QDesktopServices>
#include <QThread>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QEventLoop>
#include <QEasingCurve>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QCoreApplication>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QImage>
#include <QImageReader>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QSettings>
#include <QPixmap>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QPrintDialog>
#include <QPrinter>
#include "PrintLayout.h"
#include "PrintRender.h"
#include "PrintPreviewDialog.h"
#include "ExifParser.h"
#include <QProcess>
#include <QStandardPaths>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QRandomGenerator>
#include <QScrollArea>
#include <QScrollBar>
#include <QSlider>
#include <QStackedWidget>
#include <QSet>
#include <QScreen>
#include <QScopedValueRollback>
#include <QWindow>
#include <QStyleHints>
#include <cmath>
#include <QResizeEvent>
#include <QShowEvent>
#include <QTextStream>
#include <QFontInfo>
#include <QGlyphRun>
#include <QTextLayout>
#include <QTimer>
#include <QToolTip>
#include <QTransform>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>

#include "BatchConvertDialog.h"
#include "Chrome.h"
#include "HdrPanel.h"
#include "HudShell.h"
#include "CtxMenu.h"
#include "StyledMenu.h"
#include "MenuIcons.h"
#include "AppIcon.h"

#include <functional>
#include "Config.h"
#include "MemoryBudgetLedger.h"
#include "PerfBudget.h"
#include "DirectoryLoader.h"
#include "PathNormalize.h"
#include "FrameNavigator.h"
#include "GammaDialog.h"
#include "HeifLoader.h"
#include "ImageCache.h"
#include "ImageCanvas.h"
#include "AsyncTrash.h"
#include "PyramidEngine.h"
#include "RegionProvider.h"
#include "TileBuilder.h"
#include "TileRowPump.h"
#include "TileStore.h"
#include "TileStoreSource.h"
#include "WholeImageGuard.h"
#include "MenuCatalog.h"
#include "PsdLoader.h"
#include "SvgLoader.h"
#include "ExtraImageLoader.h"
#include "LayerPanel.h"
#include "ImageEffects.h"
#include "MetadataPanel.h"
#include "DisplayFrame.h"
#include "RawImageLoader.h"
#include "RotateLossless.h"
#include "SaveMetadata.h"
#include "SettingsDialog.h"
#include "Theme.h"
#include "ThumbnailBrowser.h"
#include "OverviewPanel.h"
#include "OpenPicker.h"
#include "ArchiveStore.h"   // 压缩包（ZIP/CBZ）虚拟目录：打开/标题/包内解码
#include "ZipArchive.h"
#include "Wallpaper.h"
// 360° 全景（派单 2026-11-20）：识别在主程序、渲染在独立组件进程。
#include "PanoChip.h"
#include "PanoExtension.h"
#include "PanoMetadata.h"
#include "LivePhotoChip.h"
#include "LivePhotoExtension.h"
#include "LivePhotoMetadata.h"
#include "HdrExrDecode.h"

// 版本号由 CMakeLists 的 project(VERSION ...) 注入（见 SOLEVIEW_VERSION），
// 这里只做兜底，避免脱离 CMake 直接编译时报未定义。
#ifndef SOLEVIEW_VERSION
#ifdef QUIKVIEW_VERSION
#define SOLEVIEW_VERSION QUIKVIEW_VERSION
#else
#define SOLEVIEW_VERSION "0.0.0"
#endif
#endif

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX   // Qt 的 os_defines.h 已经定义过，避免重定义告警
#endif
#include <windows.h>
#include <imm.h>
#include <shlobj.h>
#include <psapi.h>   // GetProcessMemoryInfo：archreport 的内存峰值取证
namespace {
inline short xFromLparam(long v) { return static_cast<short>(LOWORD(v)); }
inline short yFromLparam(long v) { return static_cast<short>(HIWORD(v)); }
// #67 性能页资源占用：进程工作集与 CPU 时间（100ns）。读失败返回 -1，界面显示「—」。
inline qint64 processRssBytes()
{
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return static_cast<qint64>(pmc.WorkingSetSize);
    }
    return -1;
}
inline qint64 processCpuTime100ns()
{
    FILETIME created{}, exited{}, kernel{}, user{};
    if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
        const auto ft = [](const FILETIME &f) {
            return (static_cast<qint64>(f.dwHighDateTime) << 32)
                   | static_cast<qint64>(f.dwLowDateTime);
        };
        return ft(kernel) + ft(user);
    }
    return -1;
}
}
#else
namespace {
inline qint64 processRssBytes() { return -1; }
inline qint64 processCpuTime100ns() { return -1; }
}
#endif

namespace {
constexpr int kTopChromeH = 76;      // 标题栏 28 + 命令栏 34 + 视觉留白（仅作面板/浮层定位）

// 首建 PNG 的跨线程回投目标：生命周期独立于 MainWindow。窗口关闭/析构后，
// Heavy 任务仍可能把 onOverview 投回来；这个永久 QObject 保证 invokeMethod
// 的目标始终有效，GUI lambda 内再用 QPointer<MainWindow> + 代次判断是否继续。
class PngBuildBridge : public QObject
{
public:
    using QObject::QObject;
};

PngBuildBridge *pngBuildBridge()
{
    static PngBuildBridge *bridge = new PngBuildBridge;   // 进程级单例，故意不析构
    return bridge;
}

// 验收探针落盘（只在 SOLEVIEW_ETC_PROBE / QUIKVIEW_ETC_PROBE 置位时写）：
// 路径取 SOLEVIEW_B21_PROBE_DIR（回退 QUIKVIEW_B21_PROBE_DIR），未给时落 Temp/。
// 批次21 三项的「动作真发生了」都靠这行机读日志，不靠截图推断。
bool etcProbeEnabled()
{
    return qEnvironmentVariableIsSet("SOLEVIEW_ETC_PROBE")
        || qEnvironmentVariableIsSet("QUIKVIEW_ETC_PROBE");
}

void probeAppend(const QString &line)
{
    QString dir = qEnvironmentVariable("SOLEVIEW_B21_PROBE_DIR");
    if (dir.isEmpty())
        dir = qEnvironmentVariable("QUIKVIEW_B21_PROBE_DIR");
    if (dir.isEmpty())
        dir = QStringLiteral("Temp");
    QFile f(dir + QStringLiteral("/batch21-probe.txt"));
    if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        QTextStream ts(&f);
        ts << line << "\n";
    }
}

void markTopBarMenu(QMenu *menu)
{
    if (menu)
        menu->setProperty("topBarOwnedPopup", true);
}

bool isTopBarPopup(QWidget *popup)
{
    for (QObject *o = popup; o; o = o->parent()) {
        if (o->property("topBarOwnedPopup").toBool())
            return true;
    }
    return false;
}

// 顶栏下拉与「更多」菜单的图标入口（Fluent 二级界面第 3 批 2026-11-22）。
// ---------------------------------------------------------------------------
// 这六个入口（浏览/幻灯片/书签/编辑/复制到/更多）此前是裸 QMenu：只有 QSS
// 行高和字号，没有图标栏，快捷键靠 '\t' 自带列，与右键菜单、三横菜单三套观感。
// 统一做法是给同一批 QAction 挂 16px Fluent 图标（图标色按图标规格深 #C8C9CB /
// 浅 #4C4E53），几何仍交给 QSS 与原生 QMenu 排版——这几项标签较长，交给
// CtxMenu 自绘反而会因列宽估算把「智能双页阅览 (左→右)」右端裁掉。
QIcon menuActionIcon(const char *id, bool active = false)
{
    const QColor ink(QString::fromLatin1(UiStyle::pick("#c8c9cb", "#4c4e53")));
    // 带图标的勾选项：QSS 的钩/点槽被图标列压住（实测深浅两色都看不到勾），
    // 按图标办结单「可切换/选中态保持 Filled」用实心图标表达状态。
    return AppIcon::icon(QString::fromLatin1(id), ink, 16,
                         active ? AppIcon::Style::Filled : AppIcon::Style::Regular);
}

StyledMenu *makeHamburgerMenu(QWidget *parent, int minWidth, bool nested = false){
    auto *menu = new StyledMenu(parent, StyledMenu::Presentation::OriginalActions);
    menu->setMinWidth(minWidth);
    // 嵌套子菜单（父 popup 显示中弹出）的圆角处理（2026-11-21 子菜单四角单）：
    // 走 polishSubmenu 的 rounded 分支——保留 per-pixel alpha、四角真透明。
    // 旧做法是「不透明 + autoFillBackground 补面板色」，深色下看不出来，
    // 但浅色主题下补出的方角是纯白（#ffffff）、页面是 #f3f4f6，
    // 二级菜单四角会露出可见的白色方角（用户反馈图 3）。
    // 该路径与查看器右键二级菜单同一套（2026-11-17 起已在 Win11 实测无黑块）；
    // 若某版本 Windows 上嵌套 popup 再丢 per-pixel alpha、出现整窗黑块，
    // 把这里的 true 改回 false 即回到不透明回退（四角会重新补成方角）。
    if (nested) {
        UiStyle::polishSubmenu(menu, /*rounded=*/true);
    } else {
        UiStyle::polishMenu(menu);
    }
    return menu;
}

StyledMenu *addHamburgerSubmenu(StyledMenu *parent, const QString &title, const char *icon)
{
    auto *menu = makeHamburgerMenu(parent, 220, /*nested=*/true);
    menu->setTitle(title);
    parent->setActionIcon(parent->addMenu(menu), icon);
    return menu;
}

void addHamburgerAction(StyledMenu *menu, QAction *action, const char *icon,
                        const char *menuId = nullptr)
{
    menu->addAction(action);
    menu->setActionIcon(action, icon);
    // menuId 非空 = 与右键菜单共有的目录条目；id 仅作结构标记（探针报告展示用），
    // 汉堡菜单显隐独立于右键自定义；menuId 为空 = 汉堡独有条目。
    if (menuId) {
        action->setProperty("appmenu.id", QLatin1String(menuId));
    }
}

// 双页拼图：两页等高并排，高度取较高的一页，另一页按比例放大，
// 避免跨页出现深色竖缝。左←右（漫画式）由调用方调换左右顺序。
QImage composeSpread(const QImage &left, const QImage &right)
{
    if (left.isNull()) {
        return right;
    }
    if (right.isNull()) {
        return left;
    }
    const int h = qMax(left.height(), right.height());
    const QImage l = left.scaledToHeight(h, Qt::SmoothTransformation);
    const QImage r = right.scaledToHeight(h, Qt::SmoothTransformation);
    QImage out(l.width() + r.width(), h, QImage::Format_ARGB32);
    out.fill(Qt::black);
    QPainter p(&out);
    p.drawImage(0, 0, l);
    p.drawImage(l.width(), 0, r);
    return out;
}

// 屏幕保护禁用（设置页「运行 SoleView 时禁用屏幕保护程序」）：开 = 持续申请
// ES_DISPLAY_REQUIRED（显示器常亮），关/程序退出 = 还原 ES_CONTINUOUS。
// ES_* 请求绑定在调用线程（GUI 线程），进程退出时系统自动清除，这里仍显式还原。
void applyScreensaverPrevention(bool on)
{
#ifdef Q_OS_WIN
    SetThreadExecutionState(on ? (ES_CONTINUOUS | ES_DISPLAY_REQUIRED) : ES_CONTINUOUS);
#else
    Q_UNUSED(on);
#endif
}

// 翻页音效（设置「翻页时播放音效」，键 "config/etc/pageturn_wav"）：
// 首次使用时在内存里合成一段 40ms 衰减正弦 WAV（8kHz / 16bit / 单声道，
// 含 RIFF 头），之后每次经 winmm PlaySoundW 以 SND_MEMORY 异步播放。
// 不落仓库、不产生任何音频素材文件；非 Windows 平台为空操作。
// force=true 只给「在设置页打开翻页音效」那一下用：那时配置还没写盘（设置页
// 先下发运行态、后写盘），按 getter 判断会把预览吞掉，用户点了听不到任何反馈。
void playPageturnTone(bool force = false)
{
    const bool enabled = Config::instance().pageturnWav();
    if (!enabled && !force) {
        if (etcProbeEnabled()) {
            // 验收探针：关态必须留「提前返回、没调用」的证据，不能靠听感推断。
            probeAppend(QStringLiteral("PAGETURN cfg=0 force=0 called=0"));
        }
        return;
    }
#ifdef Q_OS_WIN
    // 静态持有字节流：SND_MEMORY 异步播放期间内存必须保持有效
    static const QByteArray kPageturnWav = []() {
        constexpr int kSampleRate = 8000;
        const int n = kSampleRate * 40 / 1000;
        QByteArray wav;
        auto put16 = [&wav](quint16 v) {
            wav.append(char(v & 0xFF));
            wav.append(char((v >> 8) & 0xFF));
        };
        auto put32 = [&wav, &put16](quint32 v) {
            put16(quint16(v & 0xFFFF));
            put16(quint16((v >> 16) & 0xFFFF));
        };
        const quint32 dataBytes = quint32(n) * 2;
        wav.append("RIFF", 4);
        put32(36 + dataBytes);
        wav.append("WAVE", 4);
        wav.append("fmt ", 4);
        put32(16);
        put16(1);                              // PCM
        put16(1);                              // 单声道
        put32(quint32(kSampleRate));
        put32(quint32(kSampleRate) * 2);       // 字节率 = 采样率 × 块对齐
        put16(2);                              // 块对齐
        put16(16);                             // 位深
        wav.append("data", 4);
        put32(dataBytes);
        for (int i = 0; i < n; ++i) {
            const double t = double(i) / kSampleRate;
            const double env = std::exp(-34.0 * t);
            const qint16 s = qint16(0.55 * env
                                    * std::sin(2.0 * 3.14159265358979323846 * 2200.0 * t)
                                    * 32767.0);
            wav.append(char(s & 0xFF));
            wav.append(char((s >> 8) & 0xFF));
        }
        return wav;
    }();
    // SND_MEMORY：首参是 WAV 字节流内存指针；SND_NODEFAULT：失败不回落系统提示音
    const BOOL played = PlaySoundW(reinterpret_cast<LPCWSTR>(kPageturnWav.constData()),
                                   nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
    if (etcProbeEnabled()) {
        // 「有音」的机读证据：PlaySoundW 返回 TRUE = 这一段 WAV 已被系统接受并开始
        // 异步播放（40ms / 2200Hz 衰减正弦，见上面合成参数）。
        probeAppend(QStringLiteral("PAGETURN cfg=%1 force=%2 called=1 playret=%3")
                        .arg(enabled ? 1 : 0)
                        .arg(force ? 1 : 0)
                        .arg(played ? 1 : 0));
    }
#else
    // 非 Windows 无 winmm，空操作
#endif
}

} // namespace

MainWindow::MainWindow(QWidget *parent, bool gpuCanvas)
    : QMainWindow(parent)
{
    // Honeyview 无边框铬件窗口
    setWindowFlags(windowFlags() | Qt::FramelessWindowHint);
    setWindowTitle(QGuiApplication::applicationDisplayName());
    resize(1080, 815);
    // v2 单行铬件在极窄窗下会把中组、图层、锁、置顶、浏览依次收进三横菜单，
    // 因此最小尺寸不再需要旧双行布局的 720×500；下限保留到「只留打开、三横菜单、
    // Windows 三按钮」这一档（顶栏约 332px 自然宽），再小就没有可用画布了。
    setMinimumSize(360, 260);
    setAcceptDrops(true);
    qApp->installEventFilter(this);
    setMouseTracking(true);
#ifndef Q_OS_WIN
    // 无边框窗口在 Windows 上由系统给边框（WM_NCHITTEST）；其它平台得自己判命中。
    m_edgeResizer = new EdgeResizer(this);
#endif

#ifdef Q_OS_WIN
    if (gpuCanvas) {
        // Qt chooses the top-level backing store when winId() creates the HWND.
        m_canvas = new ImageCanvas(this);
        m_canvas->enableGpuCanvas();
        connect(m_canvas, &ImageCanvas::gpuCanvasFailed, this, [this](const QString &reason) {
            m_toast->showMessage(tr("已切回光栅画布：%1").arg(reason), Chrome::Toast::Tone::Warning);
        });
    }
    // Windows 11 原生窗口圆角（DWMWA_WINDOW_CORNER_PREFERENCE=33, ROUND=2）。
    // Win10 上该属性调用失败静默忽略，窗口保持直角（原版行为）。
    {
        HMODULE dwm = GetModuleHandleW(L"dwmapi.dll");
        if (dwm) {
            using DwmSetWindowAttributeFn = HRESULT(WINAPI *)(HWND, DWORD, LPCVOID, DWORD);
            auto fn = reinterpret_cast<DwmSetWindowAttributeFn>(
                GetProcAddress(dwm, "DwmSetWindowAttribute"));
            if (fn) {
                const int pref = 2;   // DWMWCP_ROUND
                fn(reinterpret_cast<HWND>(winId()), 33, &pref, sizeof(pref));
            }
        }
    }
    // 光有 DWMWCP_ROUND 只是把轮廓削圆——纯 WS_POPUP 无边框窗口没有 DWM 的
    // 1px 系统描边和投影，摆到原生窗口旁边就是"光秃秃切了一刀"。把
    // WS_THICKFRAME|WS_CAPTION 补回原生样式（Qt 层仍保持 FramelessWindowHint，
    // 两边各按各的理解互不打架），配合 WM_NCCALCSIZE 返回 0 把非客户区清零，
    // DWM 就会照常画描边/投影/圆角——观感与原生窗口完全一致。
    applyNativeFrameStyles();
#endif
    PerfProbe::mark(PerfProbe::StartupSequence, "startup-native-ready", "");

    // —— 引擎 ——
    if (!m_canvas) {
        m_canvas = new ImageCanvas(this);
    }
    m_cache = new ImageCache(this);
    m_cache->setHdrExposureEv(Config::instance().hdrExposureEv());
    m_dir = new DirectoryLoader(this);
    connect(m_dir, &DirectoryLoader::directoryChangedDebounced, this,
            &MainWindow::onWatchedDirectoryChanged);
    // #53：网络目录的监视走独立线程——QFileSystemWatcher::addPath 在掉线的 SMB
    // 路径上会阻塞几十秒，绝不能在 GUI 线程调用。信号回来只做轻量判断。
    m_uncWatch = UncDirectoryWatcher::shared();
    connect(m_uncWatch, &UncDirectoryWatcher::watchFinished, this,
            &MainWindow::onUncWatchFinished);
    connect(m_uncWatch, &UncDirectoryWatcher::directoryChanged, this,
            &MainWindow::onUncDirectoryEvent);
    // 网络事件与本地同口径防抖（800ms）；DirectoryLoader 的防抖只管本地那一路。
    m_uncWatchDebounce = new QTimer(this);
    m_uncWatchDebounce->setSingleShot(true);
    m_uncWatchDebounce->setInterval(DirectoryLoader::kWatchDebounceMs);
    connect(m_uncWatchDebounce, &QTimer::timeout, this,
            &MainWindow::onWatchedDirectoryChanged);
    // 启动就套用「循环」设置：此前只在菜单里切换时才生效，保存过的值重启后等于没读
    m_dir->setEdgeAction(Config::instance().edgeAction());
    m_frames = new FrameNavigator;

    // 动图自动播放（P0：GIF）。singleShot 单发推进，每次 tick 按
    // 「下一帧绝对时间点」重设间隔，实现累计误差校正。
    m_animTimer = new QTimer(this);
    m_animTimer->setSingleShot(true);
    connect(m_animTimer, &QTimer::timeout, this, &MainWindow::animationTick);

    m_metadata = new MetadataPanel(this);
    m_metadata->hide();                     // 浮动面板，菜单开关
    // HUD 背板磨砂采样源 = 画布视口（磨砂关时背板走 #242424 实底，不采样）
    m_metadata->setBackdropSource(m_canvas->viewport());

    // Issue #67 性能页：采样默认开；RSS 只在一次加载窗口内 60ms 采样，结束即停。
    ImagePerf::setLiveEnabled(m_perfSampling);
    connect(m_metadata, &MetadataPanel::perfSamplingChanged,
            this, &MainWindow::onPerfSamplingToggled);
    connect(m_metadata, &MetadataPanel::clearCacheRequested,
            this, &MainWindow::onPerfClearCache);
    connect(m_metadata, &MetadataPanel::retestRequested, this, &MainWindow::onPerfRetest);
    m_perfRssTimer = new QTimer(this);
    m_perfRssTimer->setInterval(60);
    connect(m_perfRssTimer, &QTimer::timeout, this, [this]() {
        if (!m_perfLoadActive) {
            return;
        }
        const qint64 rss = processRssBytes();
        if (rss > m_perfPeakRss) {
            m_perfPeakRss = rss;
        }
    });

    m_browser = new ThumbnailBrowser(m_cache, this);
    m_browser->hide();
    connect(m_browser, &ThumbnailBrowser::activateImage, this, &MainWindow::onActivateImage);

    m_overview = new OverviewPanel(m_cache, this);
    m_overview->hide();
    connect(m_overview, &OverviewPanel::activated, this, [this](int index) {
        closeOverview();
        onActivateImage(index);
    });
    connect(m_overview, &OverviewPanel::escapePressed, this, &MainWindow::closeOverview);
    // 总览内单击选中时，底栏页码跟随选中项（定稿截图 24/24 的语义）。
    // 分组后页码是「显示顺序里的位置」，不是目录下标（2026-11-22 派单）。
    connect(m_overview, &OverviewPanel::selected, this, [this](int index) {
        if (m_control && m_dir && m_dir->isValid()) {
            m_control->setPage(pageForIndex(index), m_dir->count());
        }
    });
    // 切换分组 / 反转方向后，同一条显示顺序换了，页码按当前选中文件重算。
    connect(m_overview, &OverviewPanel::orderChanged, this, [this]() {
        if (!m_control || !m_dir || !m_dir->isValid()) {
            return;
        }
        m_control->setGroupingActive(m_overview->groupMode() != OverviewPanel::GroupMode::None);
        syncOverviewPage(m_overview->currentIndex());
    });
    // Ctrl+滚轮改档：与底栏 ＋/－、Ctrl＋/－ 落同一个 n/5 胶囊（2026-11-28）。
    connect(m_overview, &OverviewPanel::zoomStepChanged,
            this, &MainWindow::syncOverviewZoomCapsule);

    // PSD 图层：工具栏一级入口（仅 PSD 可见）+ 右侧浮层面板。
    m_layerPanel = new LayerPanel(this);
    m_layerPanel->hide();
    // 面板背板磨砂采样源 = 画布视口（外壳与信息 HUD 同源，磨砂关时走实底）
    m_layerPanel->setBackdropSource(m_canvas->viewport());
    connect(m_layerPanel, &LayerPanel::contentChanged, this, &MainWindow::applyChromeLayout);
    connect(m_layerPanel, &LayerPanel::closeRequested, this, &MainWindow::togglePsdLayers);
    connect(m_layerPanel, &LayerPanel::compositeSelected, this, [this]() {
        m_psdPreviewIndex = -1;
        refreshPsdView();
    });
    connect(m_layerPanel, &LayerPanel::eyeToggled, this, [this](int i) {
        if (i < 0 || i >= m_psdVisible.size()) return;
        m_psdVisible[i] = !m_psdVisible.at(i);   // 只改当前文件整图模式的临时可见性
        refreshPsdView();                        // 保持选中项不动
    });
    connect(m_layerPanel, &LayerPanel::layerSelected, this, [this](int i) {
        m_psdPreviewIndex = i;
        refreshPsdView();
    });

    m_slideshowTimer = new QTimer(this);
    m_slideshowTimer->setInterval(Config::instance().slideshowIntervalMs());
    connect(m_slideshowTimer, &QTimer::timeout, this, &MainWindow::onSlideshowTick);
    m_slideshowRandom = Config::instance().slideshowRandom();

    connect(m_cache, &ImageCache::fullReady, this, &MainWindow::onFullReady);
    // D2-1：预览快车道独立事件，走同一个上屏入口（preview=true）。
    connect(m_cache, &ImageCache::previewReady, this,
            [this](const QString &path, const QImage &image) {
                onFullReady(path, image, true);
            });
    connect(m_cache, &ImageCache::loadFailed, this, &MainWindow::onLoadFailed);
    // #67：重新测速解完（不上屏）→ 重新取本次真实阶段耗时刷新性能页。
    connect(m_cache, &ImageCache::perfRetestFinished, this, [this](const QString &path) {
        if (path != m_currentPath || !m_perfLoadActive) {
            return;
        }
        if (m_perfSeq >= 0) {
            PerfProbe::mark(m_perfSeq, "show-done", "retest");
        }
        perfFinishLoad();
    });

    // —— 铬件：38px 单行顶栏 + 44px 底部控制岛 ——
    m_topBar = new Chrome::TopBar(this);
    m_topBar->setTitle(tr("未打开图片"));
    connect(m_topBar, &Chrome::TopBar::openClicked, this,
            [this] { onOpen(OpenSource::TopBar); });
    connect(m_topBar, &Chrome::TopBar::browseMenuRequested, this, [this](const QPoint &g) {
        QMenu *menu = buildBrowseMenu();
        markTopBarMenu(menu);
        menu->exec(g);
        menu->deleteLater();
    });
    connect(m_topBar, &Chrome::TopBar::layersClicked, this, &MainWindow::togglePsdLayers);
    connect(m_topBar, &Chrome::TopBar::topLockToggled, this, &MainWindow::toggleTopLock);
    // 顶栏 HDR 文字入口（H1-8）：点击开合浮层；三档与 EV 都写进配置。
    m_hdrPanel = new HdrPanel(this);
    connect(m_topBar, &Chrome::TopBar::hdrClicked, this, &MainWindow::toggleHdrPanel);
    connect(m_hdrPanel, &HdrPanel::modePicked, this, &MainWindow::applyHdrMode);
    connect(m_hdrPanel, &HdrPanel::evPicked, this, &MainWindow::applyHdrExposure);
    // 收起后把焦点交回画布：Popup 关掉时键盘焦点会留在已隐藏的浮层上。
    connect(m_hdrPanel, &HdrPanel::closed, this, [this]() {
        if (m_canvas) {
            m_canvas->setFocus(Qt::OtherFocusReason);
        }
    });
    connect(m_topBar, &Chrome::TopBar::pinToggled, this, &MainWindow::toggleAlwaysOnTop);
    connect(m_topBar, &Chrome::TopBar::menuRequested, this, [this](const QPoint &g) {
        QMenu *menu = buildHamburgerMenu();
        markTopBarMenu(menu);
        menu->exec(g);
        menu->deleteLater();
    });
    connect(m_topBar, &Chrome::TopBar::minimizeClicked, this, &QWidget::showMinimized);
    connect(m_topBar, &Chrome::TopBar::maximizeClicked, this, [this]() {
        onToggleMaximize();
    });
    connect(m_topBar, &Chrome::TopBar::closeClicked, this, &QWidget::close);
    connect(m_topBar, &Chrome::TopBar::systemMenuRequested, this, [this](const QPoint &g) {
        // 「图层」项由 buildSystemMenu() 统一补（PSD 有效时才出现），此处不再插入。
        QMenu *menu = buildSystemMenu();
        markTopBarMenu(menu);
        menu->exec(g);
        menu->deleteLater();
    });
    // 旧布尔恒 false（Config::hdrTonemap 不再读旧键）：HDR／EXR 的画面由解码侧的
    // HdrExrDecode + HdrPreview 自动白点曲线出 SDR 预览，曝光 EV 与三档选择由顶栏
    // HDR 浮层接管。loader 口保留，等原生 HDR 输出接回来时再按新语义使用。
    m_hdrTonemap = Config::instance().hdrTonemap();

    m_control = new Chrome::ControlBar(this);
    // 底栏样式（DOCK-2）：默认悬浮；配置 floating|capsule|edge，未知值回落悬浮。
    m_control->setStyle(Chrome::ControlBar::styleFromString(Config::instance().dockStyle()));
    // #9 底栏自定义：空配置 = 出厂布局（渲染走现行分支，逐像素不变）。
    m_control->setButtonLayout(Config::instance().dockButtons());
    // 锁定常显跨重启保留：锁图标是唯一入口，配置缺失时按未锁（自动隐藏）处理。
    m_dockLocked = Config::instance().dockLocked();
    m_control->setLocked(m_dockLocked);

    connect(m_control, &Chrome::ControlBar::openClicked, this,
            [this] { onOpen(OpenSource::ControlBar); });
    connect(m_control, &Chrome::ControlBar::listClicked, this, &MainWindow::toggleBrowserPanel);
    connect(m_control, &Chrome::ControlBar::overviewClicked, this, &MainWindow::toggleOverview);
    // 总览内同一格位是「分组方式」：弹出单选菜单，不改按钮尺寸。
    connect(m_control, &Chrome::ControlBar::groupByClicked, this, &MainWindow::showOverviewGroupMenu);
    connect(m_control, &Chrome::ControlBar::zoomInClicked, this, &MainWindow::onZoomIn);
    connect(m_control, &Chrome::ControlBar::zoomOutClicked, this, &MainWindow::onZoomOut);
    connect(m_control, &Chrome::ControlBar::zoomToggleClicked, this, &MainWindow::onZoomCapsuleToggle);
    connect(m_control, &Chrome::ControlBar::rotateLeftClicked, this, &MainWindow::onRotateLeft);
    connect(m_control, &Chrome::ControlBar::rotateRightClicked, this, &MainWindow::onRotateRight);
    // #6 独立「无损保存」按钮：不进工具栏自定义排序体系，直连写回入口。
    connect(m_control, &Chrome::ControlBar::saveLosslessClicked, this, &MainWindow::trySaveLossless);
    connect(m_control, &Chrome::ControlBar::fullscreenClicked, this, &MainWindow::toggleFullscreen);
    connect(m_control, &Chrome::ControlBar::lockToggled, this, &MainWindow::toggleDockLock);
    connect(m_control, &Chrome::ControlBar::prevClicked, this, &MainWindow::onPrev);
    connect(m_control, &Chrome::ControlBar::nextClicked, this, &MainWindow::onNext);
    connect(m_control, &Chrome::ControlBar::prev10Clicked, this, &MainWindow::onPrev10);
    connect(m_control, &Chrome::ControlBar::next10Clicked, this, &MainWindow::onNext10);
    connect(m_control, &Chrome::ControlBar::prevFolderClicked, this, &MainWindow::onPrevFolder);
    connect(m_control, &Chrome::ControlBar::nextFolderClicked, this, &MainWindow::onNextFolder);
    // 底栏「更多」：被当前档位收起的命令统一从这里进菜单，与岛上按钮同一批动作。
    connect(m_control, &Chrome::ControlBar::moreClicked, this, &MainWindow::showDockMoreMenu);
    connect(m_control, &Chrome::ControlBar::commandRequested, this, &MainWindow::onDockCommand);
    // 换档时动图播放栏要让位给「更多」（窄档播放/暂停与逐帧在菜单里）。
    connect(m_control, &Chrome::ControlBar::tierChanged, this, [this](int) {
        layoutPlayBar();
        applyChromeLayout();
    });
    // 翻页滑杆：拖动中不发信号，松手才跳一次图（1-based）
    connect(m_control, &Chrome::ControlBar::pageRequested, this, [this](int index) {
        if (!m_dir || !m_dir->isValid() || index < 1 || index > m_dir->count()) {
            return;
        }
        // 总览内页码 = 显示顺序里的位置；落点先换回真实文件下标（2026-11-22 派单）。
        const int fileIndex = (m_overview && m_overview->isVisible())
                                  ? m_overview->fileAtPosition(index - 1)
                                  : index - 1;
        if (fileIndex < 0 || fileIndex >= m_dir->count() || fileIndex == m_dir->index()) {
            return;
        }
        m_dir->setIndex(fileIndex);
        jumpTo(m_dir->current());
    });
    // 拖动中跟手预览：经过的每一张都出一帧（Chrome 侧已按 ≥60ms 节流）。
    // 不碰 m_dir 索引、不写元数据，松手仍由上面的 pageRequested 走一次全图跳转。
    connect(m_control, &Chrome::ControlBar::pagePreviewRequested, this, [this](int index) {
        if (!m_dir || !m_dir->isValid() || index < 1 || index > m_dir->count()) {
            return;
        }
        // 总览打开时画布被盖住：这一帧不用解全图，改为让网格选中与滚动跟随目标索引
        // （2026-11-21 派单 §3）。松手后的 pageRequested 仍照原路走一次正规跳转。
        if (m_overview && m_overview->isVisible()) {
            if (m_preloadTimer) {
                m_preloadTimer->stop();
            }
            // 页码是显示顺序里的位置，要换回真实文件下标再定位（2026-11-22 派单）。
            const int fileIndex = m_overview->fileAtPosition(index - 1);
            if (fileIndex >= 0) {
                m_overview->probeFollow(fileIndex);
            }
            return;
        }
        if (m_preloadTimer) {
            m_preloadTimer->stop();   // 拖动中不预读，让出解码给跟手预览
        }
        m_cache->requestDragPreview(m_dir->files().at(index - 1),
                                    m_canvas ? m_canvas->viewport()->size() : QSize());
    });
    connect(m_cache, &ImageCache::dragPreviewReady, this, &MainWindow::onDragPreviewReady);

    // GIF / MNG 播放控制栏：只对可播动图出现，几何由 applyChromeLayout 统一排布。
    m_playBar = new Chrome::PlayBar(this);
    connect(m_playBar, &Chrome::PlayBar::firstClicked, this, &MainWindow::onFirstFrame);
    connect(m_playBar, &Chrome::PlayBar::prevClicked, this, &MainWindow::onPrevFrame);
    connect(m_playBar, &Chrome::PlayBar::playToggleClicked, this, &MainWindow::onPlayPause);
    connect(m_playBar, &Chrome::PlayBar::nextClicked, this, &MainWindow::onNextFrame);
    connect(m_playBar, &Chrome::PlayBar::lastClicked, this, &MainWindow::onLastFrame);
    // 复制当前帧（J-4）：播放栏只在可播多帧时出现，入口天然限定在动图上下文。
    connect(m_playBar, &Chrome::PlayBar::copyFrameClicked, this, &MainWindow::onCopyCurrentFrame);
    // 拖滑条松手：定位到目标帧并保持暂停；点播放从该帧继续。
    connect(m_playBar, &Chrome::PlayBar::frameRequested, this, &MainWindow::onSeekFrame);
    // 拖动跟手预览：节流后即时上屏，松手仍由 frameRequested 落一次最终帧。
    connect(m_playBar, &Chrome::PlayBar::framePreviewRequested, this, &MainWindow::onSeekFrame);
    m_playBar->hide();

    // 画布两侧箭头带点击翻页（对齐原版 40px 侧边带）：首尾行为由
    // onPrev/onNext 复用 config/edge_action，不另写一套
    connect(m_canvas, &ImageCanvas::edgeTurnRequested, this, [this](int delta) {
        if (delta < 0) {
            onPrev();
        } else {
            onNext();
        }
    });

    // 中键单击（位移 <3px 且 <300ms）：派发 btn_middle_click 映射的动作
    // （默认全屏切换），与左键/右键/X/Y 共用 mouseActionRequested 派发器；
    // 按住拖动由 btn_middle_drag 独立控制（翻页批次 2）。

    // 左键双击（设置「双击最大化 / 还原」开启时）= 窗口最大化/还原。
    // 侧边翻页区域优先处理点击，画布其余区域仍支持双击最大化。
    connect(m_canvas, &ImageCanvas::doubleClickRequested, this, [this]() {
        onToggleMaximize();
    });

    // 鼠标按键映射（C9~C12）：画布只负责判定，动作统一在这里派发。
    connect(m_canvas, &ImageCanvas::mouseActionRequested,
            this, &MainWindow::onMouseAction);

    // 画布拖动时底部控制岛弱化（不隐藏）；松手恢复。
    connect(m_canvas, &ImageCanvas::panStateChanged, this, [this](bool panning) {
        if (m_control) {
            m_control->setWeakened(panning);
        }
    });

    // 画布缩放联动：左下角浮标 + 浏览方式图标降级（胶囊滑杆已是翻页进度，不再跟随缩放）
    connect(m_canvas, &ImageCanvas::zoomChanged, this, [this](qreal z) {
        // SET-03 即时预览：设置页会话内以运行态覆盖值为准（不写配置）。
        const bool showZoom = m_liveZoomControlOverrideSet
                                  ? m_liveZoomControlOverride
                                  : Config::instance().showZoomControl();
        if (m_zoomBadge && !m_currentImage.isNull() && showZoom) {
            refreshZoomBadge(z);
        }
        // S1.5：放大到 ≥95% 时若屏上还是视口档，立刻补全分辨率（100% 标尺必须逐像素）。
        // #73：全览帧不算「预览帧」——它走 fullReady(preview=false)，下面那句
        // `if (path == m_previewOnlyPath) clear()` 早就把标记清了，所以只判
        // m_previewOnlyPath 的话，全览在屏时放大到 100% 不会触发任何补全，
        // 只能干等停留计时器。这里把「屏上是降采样全览」也纳进来。
        const bool previewOnScreen = !m_previewOnlyPath.isEmpty()
                                     && m_previewOnlyPath == m_currentPath;
        const int overviewSrcW =
            m_currentImage.text(QStringLiteral("soleview/sourceWidth")).toInt();
        const bool overviewOnScreen = overviewSrcW > 0 && m_currentImage.width() < overviewSrcW;
        if (z >= 0.95 && !m_zoomSaveGuard && m_cache
            && (previewOnScreen || overviewOnScreen)
            && !(m_pngCancel || m_pngBuilding)
            && m_tilePreviewPath != m_currentPath) {
            // K3 §12/§6.3：首建在飞时整条 zoom 整图解门抑制；瓦片冷开期间同样
            // 不得抢跑整图，100% 由装源后的 L0 瓦片兑现。
            // K2③：按需层模式（minDiskLevel > 0）或超出整图门限的巨图，L0 永远不在
            // 磁盘上也不会补，这里既不打点也不能把 legacyZoomGate 重新打开（否则
            // 放大到 ≥95% 就会去请求一张 12 亿像素的整图）。
            const bool l0Unavailable =
                m_tileOnDemandL0 || DecodeLimits::exceeds(currentImageLogicalSize());
            bool legacyZoomGate = true;
            if (Config::instance().tileRetireLegacy()
                && m_cache->isTileManaged(m_currentPath)) {
                legacyZoomGate = false;   // 瓦片已接管 L0，旧升级不发火
                if (!m_pngL0Complete && !m_tileL0FallbackDone && !l0Unavailable) {
                    // L0 缺失：每会话仅 1 次回退，打点说明（A7 不计红）。
                    m_tileL0FallbackDone = true;
                    PerfProbe::mark(PerfProbe::currentSeq(), "tile-l0-fallback",
                                    "zoom>=95% once-per-session");
                    legacyZoomGate = true;
                }
            }
            if (legacyZoomGate && !DecodeLimits::exceeds(currentImageLogicalSize())) {
                // 必须走 requestFullResolution：全览帧在主帧缓存里，普通 requestFull
                // 会判定命中、把降采样图重发一遍（实测就是这样：decode-start 没发生，
                // show-full 却多了一次）。
                m_cache->requestFullResolution(m_currentPath, m_lastPreviewSize);
            }
        }
        // 底岛缩放胶囊独立显示（与目录进度无关）：文案与下一步语义跟画布真实状态走。
        if (m_control) {
            syncZoomCapsule();
        }
        // 保存缩放状态（键 "config/view/save_zoom_state"）：把当前缩放按路径记下来，
        // 下次打开同一张图时恢复。装图/适配/拖动预览期间的 zoomChanged 是「程序自己
        // 算出来的」，必须屏蔽，否则一打开就把用户上次的 300% 覆盖成 fit。
        if (!m_zoomSaveGuard && !m_pictureBorderless && Config::instance().saveZoomState()
            && !m_currentPath.isEmpty()) {
            const QString st = m_canvas->isFitToWindow()  ? QStringLiteral("fit")
                             : m_canvas->isFitToWidth()   ? QStringLiteral("width")
                                                         : QString::number(z, 'f', 4);
            Config::instance().setSavedViewState(m_currentPath, st);
        }
        // 这里绝不能把「非 fit」推断成 m_zoomMode=0：滚轮手动放大同样走
        // zoomChanged，误改后翻页 setZoomMode(0) 就变成 100% 显示。
        // 缩放方式只在显式 setZoomMode()（菜单/快捷键/冒烟命令）里变，滚轮只是
        // 临时缩放——翻页后恢复当前浏览方式（Honeyview 基准：放大看细节，
        // 翻下一张回到适应窗口）。
        updateCanvasInsets();
    });

    m_toast = new Chrome::Toast(this);
    m_zoomBadge = new Chrome::ZoomBadge(this);
    m_statusOverlay = new Chrome::StatusOverlay(this);
    m_emptyState = new Chrome::EmptyState(this);
    connect(m_emptyState, &Chrome::EmptyState::openClicked, this,
            [this] { onOpen(OpenSource::EmptyState); });

    // 「360° 查看」入口（派单 2026-11-20）：浮在底岛上方、只对完整球形图出现。
    // NoFocus 由 PanoChip 自己设置——画布的键盘焦点与快捷键不受影响。
    m_panoChip = new PanoChip(this);
    connect(m_panoChip, &PanoChip::clicked, this, &MainWindow::onOpenPano);

    // 「实况播放」入口（B1 / Issue #12）：与全景胶囊同一套视觉与 NoFocus 口径，
    // 位置靠全景胶囊左侧，二者同时出现时互不遮挡（见 applyChromeLayout）。
    m_liveChip = new LivePhotoChip(this);
    connect(m_liveChip, &LivePhotoChip::clicked, this, &MainWindow::onOpenLive);

    // 悬浮铬件透明度：顶部两条同步淡入淡出，底部胶囊独立。
    auto setupFade = [this](QWidget *widget, QGraphicsOpacityEffect *&effect,
                            QPropertyAnimation *&animation) {
        effect = new QGraphicsOpacityEffect(widget);
        effect->setOpacity(1.0);
        widget->setGraphicsEffect(effect);
        animation = new QPropertyAnimation(effect, "opacity", this);
        animation->setDuration(180);
        animation->setEasingCurve(QEasingCurve::OutCubic);
    };
    setupFade(m_topBar, m_captionOpacity, m_captionFade);
    m_dockOpacity = static_cast<HudEffect *>(m_control->graphicsEffect());
    m_dockFade = new QPropertyAnimation(m_dockOpacity, "opacity", this);
    m_dockFade->setDuration(180);
    m_dockFade->setEasingCurve(QEasingCurve::OutCubic);

    // 淡出结束才算 Hidden：动画途中不销毁、不重建、不切控件，避免出现闪烁。
    connect(m_dockFade, &QPropertyAnimation::finished, this, [this]() {
        if (m_dockOpacity && qFuzzyCompare(m_dockOpacity->progress() + 1.0, 0.0 + 1.0)) {
            m_control->setAttribute(Qt::WA_TransparentForMouseEvents, true);
            m_control->hide();
            m_dockPhase = ChromePhase::Hidden;
        } else {
            m_dockPhase = ChromePhase::Visible;
        }
        // #97：鸟瞰图避让读的是 m_control->isVisible()，隐藏动画结束时控件刚 hide，
        // 必须在这里再算一次，否则带动画收起后鸟瞰图会停在高位不回落。
        updateStatusBottomInset();
    });
    connect(m_captionFade, &QPropertyAnimation::finished, this, [this]() {
        const bool hidden = m_captionOpacity
                            && qFuzzyCompare(m_captionOpacity->opacity() + 1.0, 0.0 + 1.0);
        if (hidden) {
            if (m_topBar) {
                m_topBar->hide();
            }
            m_topPhase = ChromePhase::Hidden;
        } else {
            m_topPhase = ChromePhase::Visible;
        }
    });

    // 离开热区后延迟淡出：进出边缘时不会因为一两帧抖动就闪一下。
    m_topHideTimer = new QTimer(this);
    m_topHideTimer->setSingleShot(true);
    m_topHideTimer->setInterval(150);
    connect(m_topHideTimer, &QTimer::timeout, this, [this]() {
        if (m_topPhase == ChromePhase::Visible || m_topPhase == ChromePhase::Showing) {
            setTopChromeVisible(false);
            m_topPhase = ChromePhase::Hiding;
        }
    });

    m_dockHideTimer = new QTimer(this);
    m_dockHideTimer->setSingleShot(true);
    m_dockHideTimer->setInterval(150);
    connect(m_dockHideTimer, &QTimer::timeout, this, [this]() {
        if (m_dockPhase == ChromePhase::Visible || m_dockPhase == ChromePhase::Showing) {
            setDockVisible(false);
            m_dockPhase = ChromePhase::Hiding;
        }
    });

    m_chromeTimer = new QTimer(this);
    m_chromeTimer->setInterval(60);
    connect(m_chromeTimer, &QTimer::timeout, this, &MainWindow::updateChromeProximity);

    // 空闲预读：单次 300ms，每次翻页（loadAsync）重启；到点时队列还没清空就再等一轮
    m_preloadTimer = new QTimer(this);
    m_preloadTimer->setSingleShot(true);
    m_preloadTimer->setInterval(300);
    connect(m_preloadTimer, &QTimer::timeout, this, &MainWindow::preloadNeighbors);

    // 连续翻页加载反馈：目标图 200ms 未出画面 → 页码旁等待提示（派单 §二，
    // 约 200ms 作试测起点）。只提示、不抢焦点、不挡输入（见 m_loadStatus）。
    m_loadWaitTimer = new QTimer(this);
    m_loadWaitTimer->setSingleShot(true);
    m_loadWaitTimer->setInterval(200);
    connect(m_loadWaitTimer, &QTimer::timeout, this, &MainWindow::updateLoadWait);
    m_loadStatus = new QLabel(this);
    m_loadStatus->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_loadStatus->setFocusPolicy(Qt::NoFocus);
    m_loadStatus->hide();

    // #96 冷开进度：真实百分比 + 250 ms 延迟出现（小图建层一闪而过时不显示）。
    m_coldProgress = new Chrome::ProgressPill(this);
    m_coldProgressDelay = new QTimer(this);
    m_coldProgressDelay->setSingleShot(true);
    m_coldProgressDelay->setInterval(250);
    connect(m_coldProgressDelay, &QTimer::timeout, this, [this]() {
        if (!m_coldProgress || m_coldProgressPath.isEmpty() || !m_pngBuilding) {
            return;
        }
        // 还没出第一帧就该出现了：此时至少有一个「正在解析」的事实，不是空壳。
        positionColdOpenProgress();
        m_coldProgress->begin(tr("正在解析大图…"));
        m_coldProgress->setProgress(m_coldProgressPercent);
    });

    PerfProbe::mark(PerfProbe::StartupSequence, "startup-widgets-ready", "");
    createActions();
    PerfProbe::mark(PerfProbe::StartupSequence, "startup-actions-ready", "");
    applyRuntimeSettings();
    applyChromeLayout();
    updateCanvasLogo();
    PerfProbe::mark(PerfProbe::StartupSequence, "startup-settings-ready", "");
    cleanupTempClipDirs();
    m_chromeTimer->start();

    // 显示器 ICC 跨屏重估（SDR 验证版，翻页批次 2）：窗口移到另一块屏幕时
    // 按新屏的 profile / ACM 状态重转当前画面。windowHandle 在 show 后才存在，
    // 用 singleShot(0) 挂到事件循环首轮（此时主窗口已 show）。
    QTimer::singleShot(0, this, [this]() {
        if (windowHandle()) {
            connect(windowHandle(), &QWindow::screenChanged, this, [this](QScreen *) {
                if (m_canvas && Config::instance().monitorIcc()) {
                    m_canvas->reapplyMonitorIcc();
                }
                // HDR 浮层跟着换屏重判：另一块屏的 HDR 状态不一定相同，位置也要重新夹紧。
                if (m_hdrPanel && m_hdrPanel->isVisible()) {
                    placeHdrPanel();
                    syncHdrPanelState();
                }
            });
        }
        // K5/A6′④：旧版本目录（tiles/v0|v2）在首帧之后延迟 1.5s 清一次，
        // 后台车道执行；绝不放进 openImage 同步路径。
        QTimer::singleShot(1500, this, []() {
            DecodeService::instance().submit(DecodeService::Lane::Background, []() {
                TileStore::sweepOldVersions();
                TileStore::sweepLegacyOverview();   // #74 遗留 cache/overview，隔离根下操作
            });
        });
    });
}

MainWindow::~MainWindow()
{
    cancelBackgroundBuild();   // 兜底：析构路径同样让建层在带边界停下
    DecodeService::instance().ledger().setTileEvictor(nullptr);
    // 硬规则：关窗必须停定时器 + 释放 reader（FrameNavigator 析构内 clear），
    // 否则退出后解码循环还在跑，CPU 不归零。
    stopAnimation();
    delete m_frames;
    // 若曾禁用屏幕保护，退出时还原（进程退出本会自动清除，这里显式做一遍）
    applyScreensaverPrevention(false);
}

// ---------------------------------------------------------------------------
// 布局：1px 外框；顶部铬件（28+34）悬浮覆盖画布；胶囊 440x72 浮于下缘 19px。
// 画布始终占满客户区，只通过 viewport margin 给图片留出视觉呼吸区，避免
// 顶部栏显隐时图片被重新排版（原型中的“卡一下”）。
// ---------------------------------------------------------------------------

void MainWindow::applyChromeLayout()
{
    if (!m_canvas || !m_topBar) {
        return;
    }
    // 冷开拆解：只记第一次布局（后续 resize 走同一路径，但不在启动关键路径）。
    static std::atomic<bool> firstLayoutLogged{false};
    const bool firstLayout = !firstLayoutLogged.exchange(true, std::memory_order_acq_rel);
    if (firstLayout) {
        PerfProbe::mark(PerfProbe::StartupSequence, "applychrome-begin", "");
    }
    const bool full = isFullScreen();
    const int fw = full || m_pictureBorderless ? 0 : 1;
    const int x = fw;
    const int y = fw;
    const int w = width() - 2 * fw;
    const int h = height() - 2 * fw;

    m_topBar->setGeometry(x, y, w, 38);
    m_canvas->setGeometry(x, y, w, h);
    updateCanvasInsets();

    if (m_emptyState) {
        m_emptyState->setGeometry(x, y, w, h);
        if (m_emptyState->isVisible()) {
            m_emptyState->raise();
        }
    }
    if (m_statusOverlay) {
        m_statusOverlay->setGeometry(x, y, w, h);
        m_statusOverlay->raise();
    }
    if (m_overview) {
        // 总览铺满客户区；顶栏与底栏随后再抬到它上面（保持可操作）。
        m_overview->setGeometry(x, y, w, h);
        if (m_overview->isVisible())
            m_overview->raise();
    }
    if (m_control) {
        // 悬浮：控件高 54 = 44 外壳 + 10 内绘阴影；外壳底边距画布底 17px，水平居中。
        // 贴边：整条贴住内容区下沿、横跨全宽（宽度由 ControlBar 按可用宽自己固定）。
        m_control->setAvailableWidth(w);
        if (m_control->style() == Chrome::ControlBar::Style::Edge) {
            // 贴边：外壳任何档位都横跨全宽，按钮组在控件内部整组居中。
            m_control->move(x, y + h - m_control->height());
        } else {
            m_control->move(x + (w - m_control->width()) / 2, y + h - 61);
        }
        m_control->raise();
    }
    const int chipBottom = m_control ? m_control->y() : y + h;
    int panoChipLeft = -1;
    if (m_panoChip && m_panoChip->isVisible()) {
        // 与底岛同一条中轴，贴在岛上方 10px；岛隐藏时按画布底边回落。
        panoChipLeft = x + (w - m_panoChip->width()) / 2;
        m_panoChip->move(panoChipLeft, chipBottom - 10 - m_panoChip->height());
        m_panoChip->raise();
    }
    if (m_liveChip && m_liveChip->isVisible()) {
        // 实况胶囊在左、全景胶囊在右，间隔 8px：两张胶囊都不会被对方盖住。
        // 全景胶囊不在时，实况胶囊独占中轴（与全景胶囊同一条基线）。
        const int left = panoChipLeft >= 0
                             ? panoChipLeft - 8 - m_liveChip->width()
                             : x + (w - m_liveChip->width()) / 2;
        m_liveChip->move(left, chipBottom - 10 - m_liveChip->height());
        m_liveChip->raise();
    }
    if (m_toast) {
        // 通知位置由 config/notify_corner 决定：开=右下角（抬高避开胶囊），关=顶部居中
        m_toast->setCorner(Config::instance().notifyCorner());
        m_toast->reposition();
        m_toast->raise();
    }
    if (m_zoomBadge) {
        m_zoomBadge->move(x + 12, y + h - m_zoomBadge->height() - 34);
        m_zoomBadge->raise();
    }
    const bool topShown = topChromeShown();
    // #86：底栏显隐一律读目标态 m_dockVisible，与 relocateBrowser() 同源。
    // 读相位 dockChromeShown() 会在 setDockVisible() 刚调用、相位还没更新时算反方向。
    const bool dockShown = m_dockVisible;

    // GIF 播放控制栏：贴底栏上方居中；底栏收起时与浏览器同为 16px 底边距。
    // 几何并入本套重排，不另起一套定位。
    layoutPlayBar();

    if (m_browser) {
        // 底栏收起：胶片栏本体下缘距内容区下缘 16；底栏常显时仍避让胶囊 8px。
        // 播放栏出现时胶片栏再抬到播放栏上缘之上（8px 间隙）。
        const bool playBarVisible = m_playBar && m_playBar->isVisible();
        const int browserBottom = ChromeLayoutMath::filmstripBottom(
            m_control && dockShown, m_control ? m_control->y() : -1,
            playBarVisible, playBarVisible ? m_playBar->y() : 0, y, h);
        if (m_browserMoveAnim)
            m_browserMoveAnim->stop();
        m_browser->place(width(), browserBottom);
    }

    // 图片信息 HUD：设计定稿锚点左上——窗口态左 16；顶栏常显时在顶栏(38)下缘 14，
    // 顶栏收起时本体上缘距内容区上缘 16。全屏保持既有 14 不动。折叠/切图只改高度，锚点不动。
    if (m_metadata && m_metadata->isVisible()) {
        const int left = 16;
        const int top = full ? 14 : (topShown ? 52 : 16);
        // HUD 宽度受窗口可用宽约束（极窄窗不画出界），约束变了要重排再取 hint
        if (m_metaMoveAnim)
            m_metaMoveAnim->stop();
        m_metadata->setAvailableWidth(w - left - 8);
        const QSize hint = m_metadata->sizeHint();
        m_metadata->setGeometry(x + left, y + top, hint.width(), hint.height());
        m_metadata->raise();
    }
    if (m_layerPanel && m_layerPanel->isVisible()) {
        const int pw = m_layerPanel->width();
        const int top = full ? 10 : (topShown ? 52 : 16);
        // 控制栏淡入时会升到最上层。始终给它留空间，避免图层列表随显隐跳动。
        const int bottom = m_control ? m_control->y() - 8 : y + h - 14;
        const int ph = qMin(m_layerPanel->preferredHeight(), bottom - (y + top));
        if (m_layerMoveAnim)
            m_layerMoveAnim->stop();
        m_layerPanel->setGeometry(x + w - pw - 14, y + top, pw, ph);
        m_layerPanel->raise();
    }

    if (m_browser && m_browser->isVisible())
        m_browser->raise();
    m_topBar->raise();
    // 更新提示条固定落在顶栏下沿之下，但本函数末尾的 raise 顺序会把它压到顶栏下面；
    // 这里按对象名把仍然可见的提示条抬回来，保证 Z-order 永远高于顶栏与其它浮层。
    for (QWidget *toast : findChildren<QWidget *>(QStringLiteral("updateToast"))) {
        if (toast->isVisible()) {
            toast->raise();
        }
    }
    if (m_loadStatus && m_loadStatus->isVisible())
        positionLoadStatus();   // 页码旁状态标签跟胶囊/窗口几何走
    updateStatusBottomInset();
    if (firstLayout) {
        PerfProbe::mark(PerfProbe::StartupSequence, "applychrome-end", "");
    }
}

// 画布可视区：21:15 交办——图片客户区上下恒为 0，画布直接通顶通底，
// 顶部栏 / 胶囊 / 左下信息 / 右下序号全部作为浮层覆盖，不占布局。
// 缩略图栏同样浮在画布上，不改变图片位置或缩放。
// 注意：这里刻意不看铬件显隐状态，显隐只影响透明度/位移，绝不能反过来改画布几何。
void MainWindow::updateCanvasInsets()
{
    if (!m_canvas) {
        return;
    }
    const QMargins margins;
    if (margins == m_canvasInsets) {
        return;
    }
    m_canvasInsets = margins;
    m_canvas->setContentMargins(margins);
}

bool MainWindow::topChromeShown() const
{
    return m_topPhase == ChromePhase::Visible || m_topPhase == ChromePhase::Showing;
}

bool MainWindow::dockChromeShown() const
{
    return m_dockPhase == ChromePhase::Visible || m_dockPhase == ChromePhase::Showing;
}

// 浮层位移动画：时长与缓动取对应工具栏显隐那一套；中断重入时以当前位置为起点
// 反向续动（setStartValue(当前 pos)），不排队、不用一次性定时跳变。
void MainWindow::startPanelPosAnim(QPropertyAnimation *&anim, QWidget *w,
                                   const QPoint &target, int duration, bool animate)
{
    if (!w) {
        return;
    }
    if (!anim) {
        anim = new QPropertyAnimation(w, "pos", this);
        anim->setEasingCurve(QEasingCurve::OutCubic);
    }
    anim->stop();
    if (!animate) {
        w->move(target);
        return;
    }
    const QPoint current = w->pos();
    if (current == target) {
        return;
    }
    anim->setStartValue(current);
    anim->setEndValue(target);
    anim->setDuration(duration);
    anim->setEasingCurve(QEasingCurve::OutCubic);
    anim->start();
}

// 顶栏显隐联动：信息浮层 / 图层浮层上缘跟随顶栏实际可见状态。窗口态锚点：常显 52
// （顶栏 38 + 14 间隙），收起 16；全屏保持既有 14/10，不参与本联动。
void MainWindow::relocateTopPanels(bool shown, bool animate)
{
    const bool full = isFullScreen();
    const int fw = full || m_pictureBorderless ? 0 : 1;
    const int x = fw;
    const int y = fw;
    const int w = width() - 2 * fw;
    if (m_metadata && m_metadata->isVisible()) {
        const int top = full ? 14 : (shown ? 52 : 16);
        startPanelPosAnim(m_metaMoveAnim, m_metadata, QPoint(x + 16, y + top), 180, animate);
    }
    if (m_layerPanel && m_layerPanel->isVisible()) {
        const int pw = m_layerPanel->width();
        const int top = full ? 10 : (shown ? 52 : 16);
        startPanelPosAnim(m_layerMoveAnim, m_layerPanel,
                          QPoint(x + w - pw - 14, y + top), 180, animate);
    }
}

// 底栏显隐联动：胶片栏下缘跟随胶囊实际可见状态。常显避让胶囊 8px；收起时本体下缘
// 距内容区下缘 16。时长/缓动取 m_dockFade 同一套（显示 130 / 隐藏 95，减少动效 80ms，
// OutCubic）。面板自身开合与本联动独立：未打开时跳过，之后再开由 applyChromeLayout 落位。
void MainWindow::relocateBrowser(bool shown, bool animate)
{
    if (!m_browser || !m_browser->isVisible()) {
        return;
    }
    // 与 applyChromeLayout() 同口径：无框看图也按 0 边框计，否则两者算出不同锚点。
    const int fw = (isFullScreen() || m_pictureBorderless) ? 0 : 1;
    const int y = fw;
    const int h = height() - 2 * fw;
    const bool playBarVisible = m_playBar && m_playBar->isVisible();
    const int bottom = ChromeLayoutMath::filmstripBottom(
        m_control && shown, m_control ? m_control->y() : -1,
        playBarVisible, playBarVisible ? m_playBar->y() : 0, y, h);
    const int targetY = bottom - m_browser->height();
    const int duration = Chrome::reducedMotion() ? 80 : (shown ? 130 : 95);
    startPanelPosAnim(m_browserMoveAnim, m_browser,
                      QPoint(m_browser->x(), targetY), duration, animate);
    if (m_browserMoveAnim) {
        disconnect(m_browserMoveAnim, &QPropertyAnimation::valueChanged, this, nullptr);
        // #86：位移动画只改 pos，ThumbnailBrowser 内部 m_bottom 还停在旧锚点；
        // 期间任何异步重排（缩略图尺寸补齐/翻页）都会用旧 m_bottom 把胶片栏拽回去。
        // 每帧把实际几何下缘同步给控件（只更新锚点，不打断动画、不瞬移），
        // 动画中途的重排就用当前帧锚点，落定后天然等于目标 bottom。
        connect(m_browserMoveAnim, &QPropertyAnimation::valueChanged, this, [this] {
            if (m_browser) {
                m_browser->setBottomAnchor(m_browser->y() + m_browser->height());
            }
            updateStatusBottomInset();
        });
    }
    if (!m_browserMoveAnim || m_browserMoveAnim->state() != QAbstractAnimation::Running) {
        // 不做动画（或已到位）：一次性同步到目标锚点。
        m_browser->setBottomAnchor(bottom);
    }
    updateStatusBottomInset();
}

// 底栏收起且胶片栏展开时，胶片栏下探会侵入底部文字带（inset=0 文字 y=H-25..H-9）；
// 此时把两角文字整体抬到胶片栏上缘之上，间隙 8px（沿用避让胶囊的 8px hud 间距惯例）。
// 底栏常显 / 胶片栏未展开时 inset 回 0，文字保持真实底角 25px 位置。
// 动画期间按胶片栏当前 y() 逐帧跟随：文字下缘永远在胶片栏上缘之上留 8px，任何一帧都不
// 落在胶片栏矩形内；不依赖把 StatusOverlay 抬到胶片栏之上压字。
void MainWindow::updateStatusBottomInset()
{
    if (!m_statusOverlay) {
        return;
    }
    int inset = 0;
    const bool browserUp = m_browser && m_browser->isExpanded();
    // #86：与 relocateBrowser() 同源，用目标态 m_dockVisible；读相位在 setDockVisible
    // 刚触发的一拍还是旧值，会导致底部文字避让滞后。
    if (browserUp && !m_dockVisible) {
        const int filmTop = m_browser->y();
        const int filmBottom = filmTop + m_browser->height();
        const int textTop0 = height() - 25;          // inset=0 时文字带上缘
        if (filmBottom > textTop0) {
            const int gap = 8;
            inset = (height() - 9) - (filmTop - gap);
        }
    }
    // 播放栏出现时同样避让底部文字带：文字下缘抬到播放栏上缘之上留 8px。
    if (m_playBar && m_playBar->isVisible()) {
        const int pbTop = m_playBar->y();
        const int pbBottom = pbTop + m_playBar->height();
        const int textTop0 = height() - 25;
        if (pbBottom > textTop0) {
            const int gap = 8;
            inset = qMax(inset, (height() - 9) - (pbTop - gap));
        }
    }
    // 贴边底栏横跨全宽、直接压在两角文字带上（悬浮胶囊在中间，不挡两角）。
    // 底栏可见时把文字整体抬到条上缘之上 8px，方案验收「不遮挡角落状态」。
    // 用 m_control->isVisible() 而不是 dockChromeShown()：setDockVisible 内部
    // 先 show() 再回调本函数，相位（m_dockPhase）此刻还是旧值，读相位会漏掉
    // 「刚锁定常显」这一拍，中档短条会继续压住左下信息。
    if (m_control && m_control->isVisible()
        && m_control->style() == Chrome::ControlBar::Style::Edge) {
        const int dockTop = m_control->y();
        const int textTop0 = height() - 25;
        if (dockTop + m_control->height() > textTop0) {
            const int gap = 8;
            inset = qMax(inset, (height() - 9) - (dockTop - gap));
        }
    }
    m_statusOverlay->setBottomInset(qMax(0, inset));
    if (m_canvas) {
        const bool dockVisible = m_control && m_control->isVisible();
        const bool playBarVisible = m_playBar && m_playBar->isVisible();
        const bool browserVisible = m_browser && m_browser->isVisible();
        // #97：底栏避让必须读实际可见态（setDockVisible 先 show() 再回调本函数，
        // 相位此刻还是旧值，读 dockChromeShown() 会漏掉「刚显示」这一拍，鸟瞰图被压住）。
        // 隐藏动画结束由 m_dockFade::finished 补调本函数，保证收起后准确回落 32px。
        const int minimapInset = ChromeLayoutMath::minimapBottomInset(
            dockVisible,
            dockVisible && m_control->style() == Chrome::ControlBar::Style::Edge,
            width(), m_control ? m_control->y() : 0, height(),
            playBarVisible, playBarVisible ? m_playBar->y() : 0,
            browserVisible, browserVisible ? m_browser->y() : 0);
        m_canvas->setMinimapBottomInset(minimapInset);
    }
}

void MainWindow::toggleBrowserPanel()
{
    if (!m_browser) {
        return;
    }
    m_browser->setExpanded(!m_browser->isExpanded());
    // 展开落位按当前底栏可见状态取锚点：收起期间切过底栏，重开不能停在旧锚点。
    if (m_browser->isExpanded()) {
        applyChromeLayout();
    } else {
        updateStatusBottomInset();
    }
}

// 图片总览（2026-11-19 定稿）：网格选中、双击 / Enter 打开、Esc 返回。
void MainWindow::toggleOverview()
{
    if (!m_overview) {
        return;
    }
    if (m_overview->isVisible()) {
        closeOverview();
        return;
    }
    leavePictureBorderless();
    const bool hasDir = m_dir && m_dir->isValid();
    const QStringList files = hasDir ? m_dir->files() : QStringList();
    if (files.isEmpty()) {
        if (m_toast) {
            m_toast->showMessage(tr("当前没有可浏览的图片"), Chrome::Toast::Tone::Info);
        }
        return;
    }
    if (m_browser && m_browser->isExpanded()) {
        m_browser->setExpanded(false);
    }
    m_overviewStatusWasVisible = m_statusOverlay && m_statusOverlay->isVisible();
    // 每次打开的总览都从「不分组」开始，用目录原有浏览顺序（派单 §入口和初始值）。
    m_overview->resetGrouping();
    // 卡片档位每次回到中间档；总览缩放独立于单图倍率，进出总览不改画布状态。
    m_overview->resetZoomStep();
    m_overview->setFiles(files, hasDir ? m_dir->index() : -1);
    m_overview->show();
    m_overview->raise();
    m_overview->revealCurrent();
    m_overview->setFocus(Qt::OtherFocusReason);
    if (m_control) {
        m_control->setOverviewActive(true);
        m_control->setGroupingActive(false);
        syncOverviewPage(hasDir ? m_dir->index() : -1);
        syncOverviewZoomCapsule();
    }
    if (m_statusOverlay) {
        m_statusOverlay->hide();
    }
    // 总览接管键盘：临时停用主窗口带快捷键的动作，避免 ←/→/Enter 改图或弹窗。
    muteShortcutsForOverview(true);
    setDockVisible(true, false);
    m_dockPhase = ChromePhase::Visible;
    m_dockHideTimer->stop();
    applyChromeLayout();
}

void MainWindow::closeOverview()
{
    if (!m_overview || !m_overview->isVisible()) {
        return;
    }
    m_overview->hide();
    if (m_control) {
        // 退出总览：同一格位恢复「缩略图栏」，页码也回到目录下标口径。
        m_control->setOverviewActive(false);
        m_control->setGroupingActive(false);
        if (m_dir && m_dir->isValid()) {
            m_control->setPage(m_dir->index() + 1, m_dir->count());
        }
    }
    muteShortcutsForOverview(false);
    // 退出总览：胶囊回到画布真实倍率/适配状态，不再显示缩略图档位。
    syncZoomCapsule();
    if (m_statusOverlay) {
        m_statusOverlay->setVisible(m_overviewStatusWasVisible);
        m_statusOverlay->raise();
    }
    if (m_canvas) {
        m_canvas->setFocus(Qt::OtherFocusReason);
    }
    applyChromeLayout();
}

// 总览内页码：分组后是「显示顺序里的位置 + 1」，不分组时与目录下标一致；
// 总览关闭时不走这里（页面对应目录下标，由各调用点按 pageForIndex 统一给值）。
int MainWindow::pageForIndex(int fileIndex) const
{
    if (m_overview && m_overview->isVisible()) {
        const int pos = m_overview->positionOf(fileIndex);
        if (pos >= 0) {
            return pos + 1;
        }
    }
    return fileIndex + 1;
}

void MainWindow::syncOverviewPage(int fileIndex)
{
    if (!m_control || !m_dir || !m_dir->isValid() || fileIndex < 0) {
        return;
    }
    m_control->setPage(pageForIndex(fileIndex), m_dir->count());
}

// 总览内的「分组方式」单选菜单（2026-11-22 派单 §入口和初始值）：
// 三项单选、当前项打勾；当前分组项右侧标排序方向，再点它即反转。
// 菜单只从底栏同一格位弹出，不改按钮尺寸与位置。
void MainWindow::showOverviewGroupMenu()
{
    if (!m_overview || !m_overview->isVisible() || !m_control) {
        return;
    }
    auto *menu = new StyledMenu(this);
    UiStyle::polishMenu(menu);
    menu->setMinWidth(224);
    menu->setAttribute(Qt::WA_DeleteOnClose);

    auto *group = new QActionGroup(menu);
    group->setExclusive(true);

    const OverviewPanel::GroupMode current = m_overview->groupMode();
    const QString direction = m_overview->groupDirectionText();
    static const char *const kIcons[] = { "minus", "clock", "size" };
    const OverviewPanel::GroupMode modes[] = {
        OverviewPanel::GroupMode::None,
        OverviewPanel::GroupMode::Date,
        OverviewPanel::GroupMode::Size,
    };
    for (int i = 0; i < 3; ++i) {
        const OverviewPanel::GroupMode mode = modes[i];
        QAction *action = menu->addAction(OverviewPanel::groupTitle(mode));
        action->setCheckable(true);
        action->setChecked(mode == current);
        action->setProperty(CtxMenu::kIconProp, QLatin1String(kIcons[i]));
        // 排序方向只跟在当前分组项后面（不分组没有方向）。
        if (mode == current && !direction.isEmpty()) {
            action->setProperty(CtxMenu::kShortcutProp, direction);
        }
        group->addAction(action);
        // 点当前项 = 反转方向；点另一项 = 切过去并用该项初始方向（由 Panel 判定）。
        connect(action, &QAction::triggered, this, [this, mode]() {
            m_overview->selectGroupMode(mode);
        });
    }

    // 弹在按钮上方：菜单底边留 8px 呼吸，与底岛其它悬浮层一致。
    const QRect anchor = m_control->groupButtonRect();
    const QPoint global = m_control->mapToGlobal(anchor.topLeft());
    menu->popup(QPoint(global.x(), global.y() - menu->sizeHint().height() - 8));
}

void MainWindow::muteShortcutsForOverview(bool mute)
{
    if (mute) {
        m_overviewMutedActions.clear();
        const auto actions = findChildren<QAction *>();
        for (QAction *a : actions) {
            if (a && !a->shortcut().isEmpty() && a->isEnabled()) {
                // 缩放加减在总览态保留启用：底栏 ＋/－ 与 Ctrl＋/－ 分流到总览卡片缩放。
                // 其余带键动作（含 1% 步进）临时停用，避免总览内改图或弹窗。
                if (a == actZoomIn || a == actZoomOut) {
                    continue;
                }
                a->setEnabled(false);
                m_overviewMutedActions.append(a);
            }
        }
        // 总览档位是离散的：按住不连跳，抑制快捷键自动重复；单击仍然正常触发一次。
        if (actZoomIn) actZoomIn->setAutoRepeat(false);
        if (actZoomOut) actZoomOut->setAutoRepeat(false);
    } else {
        for (QAction *a : m_overviewMutedActions) {
            if (a) {
                a->setEnabled(true);
            }
        }
        m_overviewMutedActions.clear();
        if (actZoomIn) actZoomIn->setAutoRepeat(true);
        if (actZoomOut) actZoomOut->setAutoRepeat(true);
    }
}

void MainWindow::setTopChromeVisible(bool visible, bool animate)
{
    if (!m_topBar) {
        return;
    }
    m_topVisible = visible;
    auto apply = [&](QWidget *widget, QGraphicsOpacityEffect *effect,
                     QPropertyAnimation *animation) {
        if (!widget || !effect || !animation) {
            return;
        }
        // 21:15：鼠标命中只在这一帧「要显示」时才打开；隐藏要等淡出动画结束
        // （finished 回调里关命中并 hide），动画中途仍可点，避免边淡边吃事件。
        if (visible) {
            widget->setAttribute(Qt::WA_TransparentForMouseEvents, false);
        }
        // 状态（或正在进行的同一目标动画）已经到位就不要再 show/raise/重启动画：
        // 60ms 一次的热区轮询会把它变成持续重绘，点按钮时表现为整条栏闪一下。
        const bool fading = animation->state() == QAbstractAnimation::Running
                            && qFuzzyCompare(animation->endValue().toDouble() + 1.0,
                                             (visible ? 1.0 : 0.0) + 1.0);
        if (widget->isVisible() == visible
            && (fading || qFuzzyCompare(effect->opacity() + 1.0, (visible ? 1.0 : 0.0) + 1.0))) {
            return;
        }
        if (visible) {
            widget->show();
            widget->raise();
        }
        animation->stop();
        animation->setStartValue(effect->opacity());
        animation->setEndValue(visible ? 1.0 : 0.0);
        if (animate && !qFuzzyCompare(effect->opacity(), visible ? 1.0 : 0.0)) {
            animation->start();
        } else {
            effect->setOpacity(visible ? 1.0 : 0.0);
            if (!visible) {
                widget->setAttribute(Qt::WA_TransparentForMouseEvents, true);
                widget->hide();
            }
        }
    };
    apply(m_topBar, m_captionOpacity, m_captionFade);
    // 顶栏目标状态变了，已打开的信息/图层浮层跟着搬到对应锚点（未打开的等下次开屏落位）。
    relocateTopPanels(visible, animate);
}

void MainWindow::setDockVisible(bool visible, bool animate)
{
    if (!m_control) {
        return;
    }
    if (m_emptyState && m_emptyState->isVisible()) {
        visible = false;
    }
    m_dockVisible = visible;
    applyCounterVisibility();
    if (visible) {
        m_control->setAttribute(Qt::WA_TransparentForMouseEvents, false);
    }
    if (!m_dockOpacity || !m_dockFade) {
        return;
    }
    const bool fading = m_dockFade->state() == QAbstractAnimation::Running
                        && qFuzzyCompare(m_dockFade->endValue().toDouble() + 1.0,
                                         (visible ? 1.0 : 0.0) + 1.0);
    if (m_control->isVisible() == visible
        && (fading || qFuzzyCompare(m_dockOpacity->progress() + 1.0, (visible ? 1.0 : 0.0) + 1.0))) {
        return; // 同上：目标状态已达成，不做无谓重绘
    }
    if (visible) {
        m_control->show();
        m_control->raise();
    }
    m_dockFade->stop();
    m_dockFade->setStartValue(m_dockOpacity->progress());
    m_dockFade->setEndValue(visible ? 1.0 : 0.0);
    // 显隐分速：显示 130ms、隐藏 95ms（退出比进入快约 25%），位置永远不动、只改透明度；
    // 中断重入时以当前透明度为起点反向（setStartValue 已保证）。减少动效只留 80ms 淡入淡出。
    m_dockFade->setDuration(Chrome::reducedMotion() ? 80 : (visible ? 130 : 95));
    if (animate && !qFuzzyCompare(m_dockOpacity->progress(), visible ? 1.0 : 0.0)) {
        m_dockFade->start();
    } else {
        m_dockOpacity->setProgress(visible ? 1.0 : 0.0);
        // 不做动画时不会有 finished 回调，必须在这里把隐藏彻底收尾，
        // 否则透明但仍在的胶囊会继续吃鼠标。
        if (!visible) {
            m_control->setAttribute(Qt::WA_TransparentForMouseEvents, true);
            m_control->hide();
        }
    }
    // 播放栏并入同一套重排：底栏展开抬到胶囊上方，收起落回 16px 底边距。
    // 先排播放栏，胶片栏再按播放栏新上缘避让。
    layoutPlayBar();
    // 胶囊目标状态变了，已打开的胶片栏跟着搬到对应锚点。
    relocateBrowser(visible, animate);
    updateStatusBottomInset();
}

void MainWindow::toggleTopLock()
{
    m_topLocked = !m_topLocked;
    if (m_topBar) {
        m_topBar->setTopLocked(m_topLocked);
    }
    setTopChromeVisible(true);
    m_topPhase = ChromePhase::Visible;
    m_topHideTimer->stop();
    if (m_toast) {
        m_toast->showMessage(m_topLocked ? tr("顶部栏已锁定") : tr("顶部栏已解锁"));
    }
}

void MainWindow::toggleDockLock()
{
    m_dockLocked = !m_dockLocked;
    if (m_control) {
        m_control->setLocked(m_dockLocked);
    }
    setDockVisible(true);
    m_dockPhase = ChromePhase::Visible;
    m_dockHideTimer->stop();
    // 锁定态落盘（2026-11-28）：重启后按上次的锁/未锁继续，不再每次重新锁一遍。
    Config::instance().setDockLocked(m_dockLocked);
    if (m_toast) {
        m_toast->showMessage(m_dockLocked ? tr("底部控制胶囊已锁定")
                                          : tr("底部控制胶囊已解锁"));
    }
}

void MainWindow::showDockMoreMenu(const QPoint &globalPos)
{
    if (!m_control) {
        return;
    }
    if (m_dockMoreMenu) {
        m_dockMoreMenu->close();
        m_dockMoreMenu->deleteLater();
        m_dockMoreMenu = nullptr;
    }
    const QVector<int> hidden = m_control->hiddenActionIds();
    auto *menu = makeHamburgerMenu(this, 232);   // #105：底岛更多菜单同步收窄
    // 底岛自己的弹层：keepVisible 只认这个标记，不被画布右键/设置页下拉误唤醒。
    menu->setProperty("dockOwnedPopup", true);
    m_dockMoreMenu = menu;

    // 命令动作一律取命令注册表里的同一份 QAction：快捷键列、勾选态、禁用态
    // 与快捷键/菜单/右键完全同源，不复制行为实现。
    auto addCmd = [&](const char *id, const char *icon) -> QAction * {
        QAction *a = m_cmdActions.value(QString::fromLatin1(id));
        if (!a) {
            return nullptr;
        }
        menu->addAction(a);
        menu->setActionIcon(a, icon);
        return a;
    };
    auto addLocal = [&](const QString &label, const char *icon,
                        const std::function<void()> &fn, bool checkable = false,
                        bool checked = false, const QString &shortcutText = QString())
        -> QAction * {
        QAction *a = menu->addAction(label);
        menu->setActionIcon(a, icon);
        a->setCheckable(checkable);
        a->setChecked(checked);
        // 只写显示列，不挂全局键位：这些动作的真实快捷键由命令注册表持有。
        if (!shortcutText.isEmpty()) {
            a->setProperty(CtxMenu::kShortcutProp, shortcutText);
        }
        connect(a, &QAction::triggered, this, [fn]() {
            if (fn) {
                fn();
            }
        });
        return a;
    };
    const QString overviewLabel = QCoreApplication::translate("SettingsDialog", "图片总览");
    const QString thumbnailStripLabel = QCoreApplication::translate("SettingsDialog", "缩略图栏");
    bool anyBlock = false;
    auto beginBlock = [&]() {
        if (anyBlock) {
            menu->addSeparator();
        }
        anyBlock = true;
    };

    // —— 自定义布局：菜单内容只列当前档位真正收起的项，顺序跟工具栏一致 ——
    if (m_control->hasCustomLayout()) {
        const QStringList hiddenKeys = m_control->hiddenKeys();
        for (const QString &key : hiddenKeys) {
            if (key == QLatin1String(DockLayout::Key::Separator)) {
                menu->addSeparator();
                continue;
            }
            if (key == QLatin1String(DockLayout::Key::Lock)) {
                QAction *a = menu->addAction(tr("保持底部控制栏显示"));
                menu->setActionIcon(a, m_dockLocked ? "lock-closed" : "lock-open");
                a->setCheckable(true);
                a->setChecked(m_dockLocked);
                connect(a, &QAction::triggered, this, &MainWindow::toggleDockLock);
                continue;
            }
            const QString cmdId = DockLayout::commandId(key);
            QAction *action = cmdId.isEmpty() ? nullptr : m_cmdActions.value(cmdId);
            const bool fullscreen = key == QLatin1String(DockLayout::Key::Fullscreen);
            if (fullscreen || key == QLatin1String(DockLayout::Key::Info)) {
                QString label;
                QString shortcut;
                if (fullscreen) {
                    const auto *command = CommandCatalog::find(QString::fromLatin1(Cmd::Fullscreen));
                    label = command ? CommandCatalog::label(*command) : tr("全屏");
                    if (command)
                        shortcut = CommandCatalog::factoryKeys(*command).value(0);
                } else {
                    label = QCoreApplication::translate("SettingsDialog", "图片信息");
                    if (action)
                        shortcut = action->shortcut().toString(QKeySequence::NativeText);
                }
                if (!shortcut.isEmpty())
                    label += QLatin1Char('\t') + shortcut;
                auto *local = menu->addAction(label);
                const QByteArray icon = DockLayout::iconId(key).toUtf8();
                menu->setActionIcon(local, icon.constData());
                connect(local, &QAction::triggered, this, [this, fullscreen]() {
                    triggerCommand(QString::fromLatin1(fullscreen ? Cmd::Fullscreen : Cmd::InfoPanel));
                });
                continue;
            }
            if (action) {
                menu->addAction(action);
                const QByteArray icon = DockLayout::iconId(key).toLatin1();
                if (!icon.isEmpty())
                    menu->setActionIcon(action, icon.constData());
                continue;
            }
            // 本地动作（总览 / 缩略图 / 倍率 / 无损保存 / 无边框）没有注册表 QAction。
            QString label = key;
            if (key == QLatin1String(DockLayout::Key::Overview))
                label = overviewLabel;
            else if (key == QLatin1String(DockLayout::Key::List))
                label = thumbnailStripLabel;
            else if (key == QLatin1String(DockLayout::Key::ZoomValue))
                label = tr("当前倍率 %1").arg(m_control->zoomText());
            else if (key == QLatin1String(DockLayout::Key::SaveLossless))
                label = tr("无损保存");
            else if (key == QLatin1String(DockLayout::Key::Borderless))
                label = tr("无边框查看");
            QAction *local = menu->addAction(label);
            QString icon = DockLayout::iconId(key);
            // 倍率胶囊没有图标 id，菜单里仍用倍率语义，避免出现无图标行。
            if (icon.isEmpty() && key == QLatin1String(DockLayout::Key::ZoomValue))
                icon = QStringLiteral("zoom");
            if (!icon.isEmpty())
                menu->setActionIcon(local, icon.toLatin1().constData());
            connect(local, &QAction::triggered, this,
                    [this, key]() { onDockCommand(key); });
        }
        connect(menu, &QMenu::aboutToHide, this, [this, menu]() {
            menu->deleteLater();
            if (m_dockMoreMenu == menu)
                m_dockMoreMenu = nullptr;
            QTimer::singleShot(0, this, [this]() {
                if (m_control)
                    m_control->focusMore();
            });
        });
        QSize hint = menu->sizeHint();
        QRect avail = (screen() ? screen()->availableGeometry() : QRect(0, 0, 1920, 1080));
        int x = globalPos.x() - hint.width() / 2;
        x = qBound(avail.left() + 8, x,
                   qMax(avail.left() + 8, avail.right() - hint.width() - 8));
        int y = globalPos.y() - hint.height() - 12;
        if (y < avail.top() + 8)
            y = qMin(avail.bottom() - hint.height() - 8, globalPos.y() + 16);
        y = qMax(avail.top() + 8, y);
        menu->popup(QPoint(x, y));
        return;
    }

    // —— 打开 / 总览 / 缩略图栏（中、窄档收起）——
    if (hidden.contains(0)) {
        beginBlock();
        addCmd(Cmd::FileOpen, "folder-open");
        addLocal(overviewLabel, "apps", [this]() { toggleOverview(); }, true,
                 m_overview && m_overview->isVisible());
        const bool overviewOpen = m_overview && m_overview->isVisible();
        if (overviewOpen) {
            addLocal(tr("分组方式…"), "sort", [this]() { showOverviewGroupMenu(); });
        } else {
            addLocal(thumbnailStripLabel, "list", [this]() { toggleBrowserPanel(); }, true,
                     m_browser && m_browser->isExpanded());
        }
    }

    // —— 缩放（窄档连加减与倍率一起收起；中档只收加减）——
    if (hidden.contains(3) || hidden.contains(5)) {
        beginBlock();
        if (hidden.contains(4)) {
            QAction *info = menu->addAction(tr("当前倍率 %1").arg(m_control->zoomText()));
            info->setEnabled(false);
            menu->setActionIcon(info, "zoom");
        }
        addCmd(Cmd::ZoomOut, "subtract");
        addCmd(Cmd::ZoomFit, "fit-window");
        addCmd(Cmd::ZoomActual, "frame");
        addCmd(Cmd::ZoomIn, "add");
    }

    // —— 旋转 / 全屏 / 无边框（中、窄档收起）——
    if (hidden.contains(6)) {
        beginBlock();
        addCmd(Cmd::RotateLeft, "rotate");
        addCmd(Cmd::RotateRight, "rotate-cw");
        // 全屏不在命令注册表（走 triggerCommand 直槽），这里用本菜单自己的动作，
        // 键位列按 F11 显示，真实快捷键仍由窗口的 F11 处理持有。
        addLocal(tr("全屏 / 还原"), "full-screen-maximize",
                 [this]() { toggleFullscreen(); }, false, false, QStringLiteral("F11"));
        addLocal(m_pictureBorderless ? tr("退出无边框查看") : tr("无边框查看"),
                 "square", [this]() { togglePictureBorderless(); }, true,
                 m_pictureBorderless.has_value());
    }
    // #6 无损保存：三档待保存态都直接上岛（宽档旋转钮右侧；中/窄档与「更多」并列），
    // 不进工具栏排序体系。id 13 现已不再由 hiddenActionIds 上报，本分支仅作防御性兜底。
    if (hidden.contains(13)) {
        beginBlock();
        addLocal(tr("无损保存"), "save", [this]() { trySaveLossless(); });
    }

    // —— 翻页与跳转（10 张跳跃/文件夹跳跃/首末原本就不在岛上，菜单始终提供）——
    beginBlock();
    if (hidden.contains(10)) {
        const int total = (m_dir && m_dir->isValid()) ? m_dir->count() : 0;
        QAction *info = menu->addAction(total > 0
                                            ? tr("第 %1 / %2 张").arg(m_control->page()).arg(total)
                                            : tr("当前未打开图片"));
        info->setEnabled(false);
        menu->setActionIcon(info, "images");
    }
    addCmd(Cmd::PagePrev, "chevron-left");
    addCmd(Cmd::PageNext, "chevron-right");
    StyledMenu *jump = addHamburgerSubmenu(menu, tr("跳转…"), "shuffle");
    if (QAction *a = m_cmdActions.value(QString::fromLatin1(Cmd::PagePrev10))) {
        addHamburgerAction(jump, a, "chevron-left");
    }
    if (QAction *a = m_cmdActions.value(QString::fromLatin1(Cmd::PageNext10))) {
        addHamburgerAction(jump, a, "chevron-right");
    }
    if (QAction *a = m_cmdActions.value(QString::fromLatin1(Cmd::PageFirst))) {
        addHamburgerAction(jump, a, "first");
    }
    if (QAction *a = m_cmdActions.value(QString::fromLatin1(Cmd::PageLast))) {
        addHamburgerAction(jump, a, "last");
    }
    if (QAction *a = m_cmdActions.value(QString::fromLatin1(Cmd::FolderPrev))) {
        addHamburgerAction(jump, a, "folder-prev");
    }
    if (QAction *a = m_cmdActions.value(QString::fromLatin1(Cmd::FolderNext))) {
        addHamburgerAction(jump, a, "folder-next");
    }

    // —— 动图（窄档播放栏让位，播放/暂停与逐帧进菜单）——
    if (m_playBar && playBarEligible() && !m_playBar->isVisible()) {
        beginBlock();
        addLocal(m_animPlaying ? tr("暂停") : tr("播放"), m_animPlaying ? "stop" : "play",
                 [this]() { onPlayPause(); });
        addCmd(Cmd::FramePrev, "chevron-left");
        addCmd(Cmd::FrameNext, "chevron-right");
    }

    // —— 底栏锁定（窄档收起）——
    if (hidden.contains(12)) {
        beginBlock();
        addLocal(tr("保持底部控制栏显示"), m_dockLocked ? "lock" : "lock-open",
                 [this]() { toggleDockLock(); }, true, m_dockLocked);
    }

    // 关闭后把键盘焦点交回「更多」：Esc 与点击外部同一条路径。
    connect(menu, &QMenu::aboutToHide, this, [this, menu]() {
        menu->deleteLater();
        if (m_dockMoreMenu == menu) {
            m_dockMoreMenu = nullptr;
        }
        // QMenu 隐藏后会把焦点还给弹前的控件；延到下一轮事件循环再接管，
        // 否则 Esc 关菜单时「更多」的焦点会被画布抢回去。
        QTimer::singleShot(0, this, [this]() {
            if (m_control) {
                m_control->focusMore();
            }
        });
    });

    // 菜单完整落在屏幕可用区域内：优先贴在「更多」按钮上缘，上方放不下就翻到下方。
    QSize hint = menu->sizeHint();
    QRect avail = (screen() ? screen()->availableGeometry() : QRect(0, 0, 1920, 1080));
    int x = globalPos.x() - hint.width() / 2;
    x = qBound(avail.left() + 8,
               x,
               qMax(avail.left() + 8, avail.right() - hint.width() - 8));
    int y = globalPos.y() - hint.height() - 12;
    if (y < avail.top() + 8) {
        y = qMin(avail.bottom() - hint.height() - 8, globalPos.y() + 16);
    }
    y = qMax(avail.top() + 8, y);
    menu->popup(QPoint(x, y));
}

void MainWindow::onDockCommand(const QString &key)
{
    using namespace DockLayout;
    // 本地动作：沿用底栏既有入口的实现，不复制行为。
    if (key == QLatin1String(Key::Overview)) { toggleOverview(); return; }
    if (key == QLatin1String(Key::List)) { toggleBrowserPanel(); return; }
    if (key == QLatin1String(Key::ZoomValue)) { onZoomCapsuleToggle(); return; }
    if (key == QLatin1String(Key::Borderless)) { togglePictureBorderless(); return; }
    if (key == QLatin1String(Key::SaveLossless)) { trySaveLossless(); return; }
    const QString cmdId = commandId(key);
    if (!cmdId.isEmpty())
        triggerCommand(cmdId);
}

// 热区判定统一从这里取「鼠标在窗口内的位置」。默认就是真实光标；
// --smoke hover:x:y 会灌入一个合成坐标，让滞回/防闪烁能被复现地验证
// （外部挪鼠标的时序跟窗口位置都不稳，测出来不可信）。
QPoint MainWindow::probeLocalPoint() const
{
    return m_probeCursorActive ? m_probeCursor : mapFromGlobal(QCursor::pos());
}

void MainWindow::updateChromeProximity()
{
    // 21:15：只要窗口可见就响应热区，不再要求 isActiveWindow()——非前台可见窗口
    // 同样要能靠悬停唤出铬件，而且这里从不 activateWindow()，不会抢焦点。
    if (!isVisible() || isMinimized()) {
        return;
    }
    updateTopProximity();
    updateDockProximity();
}

// 顶部两条：进入窗口上方 44px 显示，退到 56px 以下才隐藏（12px 滞回）。
// 44px 仅比顶栏自身高 38px 多 6px：信息 HUD 贴顶时「性能」页签约在 y≈72，
// 收窄后不再落入热区，避免鼠标上移点页签时误唤出顶栏、把面板联动下移而点空。
void MainWindow::updateTopProximity()
{
    if (!m_topBar) {
        return;
    }
    const QPoint local = probeLocalPoint();
    const bool inside = rect().contains(local);

    if (m_topLocked) {
        m_topHideTimer->stop();
        if (m_topPhase != ChromePhase::Visible && m_topPhase != ChromePhase::Showing) {
            setTopChromeVisible(true, false);
            m_topPhase = ChromePhase::Visible;
        }
        return;
    }

    const bool shown = (m_topPhase == ChromePhase::Visible || m_topPhase == ChromePhase::Showing);
    // 顶栏菜单弹出后鼠标会离开顶栏热区，此时顶栏必须留在原地，否则菜单会「悬空」。
    // 键盘焦点在顶栏时同理：方向键导航期间不能淡出。
    const bool want = isTopBarPopup(QApplication::activePopupWidget())
                      || m_topBar->hasFocus()
                      || (inside && local.y() <= (m_pictureBorderless
                              ? qMin(height() / 3, shown ? 56 : 32) : (shown ? 56 : 44)));

    if (want) {
        m_topHideTimer->stop();
        if (m_topPhase == ChromePhase::Hidden || m_topPhase == ChromePhase::Hiding) {
            setTopChromeVisible(true);
            m_topPhase = ChromePhase::Showing;
        }
    } else if (shown && !m_topHideTimer->isActive()) {
        m_topHideTimer->start();
    }
}

// 底部胶囊：进入窗口下方 124px 显示，退到 140px 以上才隐藏（16px 滞回）；
// 胶囊自身矩形外扩 12px 恒为热区，鼠标一旦进来就立刻取消隐藏计时。
void MainWindow::updateDockProximity()
{
    if (!m_control) {
        return;
    }
    if (m_emptyState && m_emptyState->isVisible()) {
        m_dockHideTimer->stop();
        if (m_dockPhase != ChromePhase::Hidden) {
            setDockVisible(false, false);
            m_dockPhase = ChromePhase::Hidden;
        }
        return;
    }
    if (m_dockLocked) {
        m_dockHideTimer->stop();
        if (m_dockPhase != ChromePhase::Visible && m_dockPhase != ChromePhase::Showing) {
            setDockVisible(true, false);
            m_dockPhase = ChromePhase::Visible;
        }
        return;
    }
    // 图片总览打开时底栏常显：总览入口需要可再次点击/Esc 之外的可视出口。
    if (m_overview && m_overview->isVisible()) {
        m_dockHideTimer->stop();
        if (m_dockPhase != ChromePhase::Visible && m_dockPhase != ChromePhase::Showing) {
            setDockVisible(true, false);
            m_dockPhase = ChromePhase::Visible;
        }
        return;
    }

    const QPoint local = probeLocalPoint();
    const bool inside = rect().contains(local);
    const bool overDock = m_control->geometry().adjusted(-12, -12, 12, 12).contains(local);
    const bool shown = (m_dockPhase == ChromePhase::Visible || m_dockPhase == ChromePhase::Showing);

    const bool overFilmstrip = m_browser && m_browser->isExpanded()
                               && m_browser->geometry().contains(local);

    bool want;
    if ((overDock && !overFilmstrip) || m_control->keepVisible()) {
        want = true;
    } else if (!inside || overFilmstrip) {
        want = false;
    } else {
        const int edge = m_pictureBorderless ? qMin(height() / 3, shown ? 80 : 48)
                                             : (shown ? 140 : 124);
        want = local.y() >= height() - edge;
    }

    if (want) {
        m_dockHideTimer->stop();
        if (m_dockPhase == ChromePhase::Hidden || m_dockPhase == ChromePhase::Hiding) {
            setDockVisible(true);
            m_dockPhase = ChromePhase::Showing;
        }
    } else if (shown && !m_dockHideTimer->isActive()) {
        m_dockHideTimer->start();
    }
}

void MainWindow::resizeEvent(QResizeEvent *event)
{
    QMainWindow::resizeEvent(event);
    applyChromeLayout();
    placeNameOverlay();   // 浮层按视口顶部居中，窗口尺寸一变就重新摆
    if (m_coldProgress && m_coldProgress->isVisible()) {
        positionColdOpenProgress();
    }
}

void MainWindow::showEvent(QShowEvent *event)
{
    // 冷开拆解：showEvent 在 QWidget::show() 内部触发；用它区分 show 的耗时
    // 是在 showEvent 里，还是在之后的首轮 polish/layout/child-show。
    PerfProbe::mark(PerfProbe::StartupSequence, "mainwindow-showevent-begin", "");
    QMainWindow::showEvent(event);
#ifdef Q_OS_WIN
    // #55：建窗后断开本窗的 IME（幂等）。之后的重新挂载由 nativeEvent 的
    // WM_IME_SETCONTEXT / WM_ACTIVATE 收口，这里只负责第一刀。
    if (!m_imeContext) {
        m_imeContext = ImmAssociateContext(reinterpret_cast<HWND>(winId()), nullptr);
    }
#endif
    PerfProbe::mark(PerfProbe::StartupSequence, "mainwindow-showevent-end", "");
}

void MainWindow::paintEvent(QPaintEvent *event)
{
    // 冷开拆解：主窗口第一次 paint 相对 startup-before-show 的位置，用来区分
    // 「窗口 show/layout 本身慢」还是「首次绘制慢」。
    static std::atomic<bool> firstPaintLogged{false};
    if (!firstPaintLogged.exchange(true, std::memory_order_acq_rel)) {
        PerfProbe::mark(PerfProbe::StartupSequence, "startup-window-paint", "");
    }
    QMainWindow::paintEvent(event);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.fillRect(rect(), UiStyle::chromeBg());
    if (!isFullScreen() && !m_pictureBorderless) {
        p.setPen(QPen(UiStyle::color(UiStyle::ChromeBorder), 1));
        p.setBrush(Qt::NoBrush);
        p.drawRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5));
    }
}

#ifdef Q_OS_WIN
// 无边框窗口边缘拖拽改尺寸（6px 逻辑命中带）
// 注意：msg->lParam 的坐标是物理像素，width()/height() 是 Qt 逻辑像素。
// 高 DPI（125%）下必须先按 devicePixelRatio 换算，否则窗口底部
// （物理 y > 逻辑 h-6 的整片区域，含胶囊栏）会被误判成缩放边框，
// Qt 收不到任何鼠标事件——胶囊按钮全部失灵。
bool MainWindow::nativeEvent(const QByteArray &eventType, void *message, qint64 *result)
{
    MSG *msg = static_cast<MSG *>(message);
    // BUG-20261129-09（#55）：看图窗口不接 IME。
    // 主窗口没有任何文本输入控件，中文输入法一旦挂上本窗，字母键在到达 Qt 之前
    // 就被组词逻辑吃掉了 —— T/S/Z 这些快捷键必须先切英文才能用。
    // 这里三处收口：激活/IME 挂载时立刻断开上下文；合成窗显示位一律清掉；
    // 万一还有 IME 消息漏进来，直接吃掉不进组词。
    // 设置页 / 重命名 / 照片文件夹这些对话框是独立顶层窗口、各自的 HWND，
    // 不在这里的管辖范围，中文输入照旧。
    if (msg->message == WM_IME_SETCONTEXT || msg->message == WM_ACTIVATE) {
        if (msg->message == WM_ACTIVATE && LOWORD(msg->wParam) == WA_INACTIVE) {
            // 失活不动：交给默认处理，别打断别的窗口的 IME 交接
        } else {
            m_imeContext = ImmAssociateContext(msg->hwnd, nullptr);
            if (msg->message == WM_IME_SETCONTEXT) {
                msg->lParam &= ~ISC_SHOWUICOMPOSITIONWINDOW;
            }
        }
        return false;   // 继续走默认处理（上下文已断，不会再弹合成窗）
    }
    if (msg->message == WM_IME_STARTCOMPOSITION || msg->message == WM_IME_COMPOSITION) {
        *result = 0;
        return true;
    }
    if (msg->message == WM_NCCALCSIZE && msg->wParam) {
        // 客户区 = 整个窗口（原生标题栏/边框区域清零），DWM 的描边、投影、
        // 圆角不经过这里、照常生效。最大化时窗口矩形比屏幕大一圈 frame，
        // 要把客户区缩回来，否则四边内容被裁掉一条。
        if (IsZoomed(msg->hwnd)) {
            const UINT dpi = GetDpiForWindow(msg->hwnd);
            const int fx = GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi)
                         + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
            const int fy = GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi)
                         + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
            auto *params = reinterpret_cast<NCCALCSIZE_PARAMS *>(msg->lParam);
            params->rgrc[0].left   += fx;
            params->rgrc[0].top    += fy;
            params->rgrc[0].right  -= fx;
            params->rgrc[0].bottom -= fy;
        }
        *result = 0;
        return true;
    }
    if (msg->message == WM_NCHITTEST && !isMaximized() && !isFullScreen()) {
        POINT pt{ xFromLparam(msg->lParam), yFromLparam(msg->lParam) };
        ScreenToClient(msg->hwnd, &pt);
        const qreal dpr = devicePixelRatioF();
        const QPointF logical(pt.x / dpr, pt.y / dpr);
        const int b = 6;
        const double w = width(), h = height();
        const bool l = logical.x() < b, r = logical.x() > w - b;
        const bool t = logical.y() < b, bm = logical.y() > h - b;
        // 锁定窗口大小期间四边一律报 HTBORDER（无缩放边框）：既不出 resize 光标，
        // 也不会进 SC_SIZE 拖拽循环。setFixedSize 的 min/max 只是第二道兜底。
        if (m_windowSizeLocked && (l || r || t || bm)) {
            *result = HTBORDER;
            return true;
        }
        if (l && t)      { *result = HTTOPLEFT;     return true; }
        if (r && t)      { *result = HTTOPRIGHT;    return true; }
        if (l && bm)     { *result = HTBOTTOMLEFT;  return true; }
        if (r && bm)     { *result = HTBOTTOMRIGHT; return true; }
        if (l)           { *result = HTLEFT;        return true; }
        if (r)           { *result = HTRIGHT;       return true; }
        if (t)           { *result = HTTOP;         return true; }
        if (bm)          { *result = HTBOTTOM;      return true; }
    }
    return QMainWindow::nativeEvent(eventType, message, result);
}

// 给无边框窗口补回 DWM 帧样式。幂等：样式位都在就不动（避免 FRAMECHANGED
// 引起闪烁）。Qt 全屏（showFullScreen）会按窗口 flags 重写样式、把这里的
// 补丁剥掉，退出全屏时由 changeEvent 再补回来。
void MainWindow::applyNativeFrameStyles()
{
    if (isFullScreen())
        return;
    HWND hwnd = reinterpret_cast<HWND>(winId());
    if (const HMODULE dwm = GetModuleHandleW(L"dwmapi.dll")) {
        using SetAttribute = HRESULT(WINAPI *)(HWND, DWORD, LPCVOID, DWORD);
        const auto setAttribute = reinterpret_cast<SetAttribute>(
            GetProcAddress(dwm, "DwmSetWindowAttribute"));
        if (setAttribute) {
            // Windows 11：关闭系统边框颜色；继续保留原生拖边和阴影。
            constexpr DWORD borderColorAttribute = 34;
            const DWORD color = m_pictureBorderless ? 0xfffffffe : 0xffffffff;
            setAttribute(hwnd, borderColorAttribute, &color, sizeof(color));
        }
    }
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    const LONG_PTR want = WS_THICKFRAME | WS_CAPTION | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
    if ((style & want) == want)
        return;
    SetWindowLongPtrW(hwnd, GWL_STYLE, style | want);
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
                 SWP_FRAMECHANGED);
}
#else
// 非 Windows：没有 DWM 帧可补，也没有 WM_NCHITTEST 可拦；
// 无边框窗口的拖动改大小交给窗口管理器（QWindow::startSystemResize 路径）。
bool MainWindow::nativeEvent(const QByteArray &eventType, void *message, qint64 *result)
{
    return QMainWindow::nativeEvent(eventType, message,
                                    reinterpret_cast<qintptr *>(result));
}

void MainWindow::applyNativeFrameStyles() {}
#endif


// 置顶真值只认原生 WS_EX_TOPMOST。运行期的置顶切换走 applyTopmost 的原生切带，
// Qt 的 windowFlags() 缓存不随之回写；若再读 flags 就会出现「UI 勾着、窗口没置顶」。
// 非 Windows（或 winId 尚未创建）时退回 Qt flags。
bool MainWindow::actualTopmost() const
{
#ifdef Q_OS_WIN
    const HWND hwnd = reinterpret_cast<HWND>(const_cast<MainWindow *>(this)->winId());
    if (hwnd)
        return (GetWindowLongW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
#endif
    return windowFlags().testFlag(Qt::WindowStaysOnTopHint);
}

// 置顶切换唯一入口。可见窗口若走 setWindowFlag()，Qt 的 setWindowFlags 会把
// 窗口隐藏再 show() 回来（QWindowsWindow::setWindowFlags 的 hide+show 路径），
// 就是用户报的「窗口置顶的时候会闪一下」，且切换后前台焦点丢失。
// Windows 上 WS_EX_TOPMOST 只能经 SetWindowPos 改带，这里直接原生切带：
// 不隐藏、不重建、不动激活态（SWP_NOACTIVATE），画面零变化。
// 只有启动期窗口尚不可见时才允许 setWindowFlag 缓存路径（那时无闪可谈，
// 且 flags 缓存决定 Qt 之后创建窗口时的初始样式）。
void MainWindow::applyTopmost(bool top)
{
#ifdef Q_OS_WIN
    if (isVisible()) {
        HWND hwnd = reinterpret_cast<HWND>(winId());
        SetWindowPos(hwnd, top ? HWND_TOPMOST : HWND_NOTOPMOST,
                     0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return;
    }
#endif
    setWindowFlag(Qt::WindowStaysOnTopHint, top);
}

// 全屏/还原的唯一入口：标题栏按钮、F11、中键单击、--smoke fullscreen 共用。
// 不要在画布里直接调 showFullScreen：Qt 会按窗口 flags 重写原生样式，
// 退出时要靠 changeEvent 再把 DWM 帧补回来（见 applyNativeFrameStyles）。
void MainWindow::toggleFullscreen()
{
    leavePictureBorderless();
    if (isFullScreen()) {
        showNormal();
        // 退出全屏：按 m_lockSizeHint 把锁定约束补回来（changeEvent 里同一条，幂等）
        applyWindowSizeLock();
        return;
    }
    // 全屏优先：进全屏前必须先松绑 —— setFixedSize 的 max 尺寸会把 Qt 算出的
    // 全屏几何夹回原尺寸，表现成「点了全屏没反应」。
    if (m_windowSizeLocked) {
        m_windowSizeLocked = false;
        setMinimumSize(360, 260);
        setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
    }
    showFullScreen();
}

// Qt 的 showFullScreen/showNormal 会整体重写原生样式（FramelessWindowHint
// 语义 → 纯 WS_POPUP），DWM 描边/投影/圆角随之丢失。窗口状态变化且不是
// 全屏时，把帧样式补回来。
void MainWindow::changeEvent(QEvent *event)
{
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::ActivationChange) {
        // 激活状态变化转发（信息 HUD 为主窗口内子浮层，失活保持可见）
        onActivationChanged(isActiveWindow());
    }
    if (event->type() == QEvent::WindowStateChange) {
        // 全屏进出：视口几何即将变化，按真实光标重算箭头显隐
        if (m_canvas) {
            m_canvas->refreshEdgeHover();
        }
#ifdef Q_OS_WIN
        // 全屏进出会按 QWindow flags 重写原生样式，而置顶真值只在原生带上
        // （applyTopmost 不回写 Qt 缓存）。这里按配置真值重断言一次原生带：
        // SetWindowPos 对已在正确带上的窗口是视觉无操作，重复断言安全。
        const bool wantTop = Config::instance().alwaysOnTop();
        if (isVisible() && actualTopmost() != wantTop)
            applyTopmost(wantTop);
        if (!isFullScreen())
            applyNativeFrameStyles();
#endif
        // 锁定窗口大小：进出全屏、最大化/还原都是 WindowStateChange。全屏中
        // applyWindowSizeLock 会保持松绑，退出全屏按 m_lockSizeHint 锁回。
        applyWindowSizeLock();
    }
}

// ---------------------------------------------------------------------------
// 动作系统
// ---------------------------------------------------------------------------

bool MainWindow::canEnterPictureBorderless() const
{
    return !m_currentImage.isNull() && !m_cropMode && !Config::instance().lockWindowSize()
        && (!m_overview || !m_overview->isVisible());
}

void MainWindow::fitPictureBorderless(const QRect &target, const QPointF &imageCenter)
{
    if (target.isEmpty())
        return;

    QRect next = target;
    QScreen *host = QGuiApplication::screenAt(target.center());
    if (!host)
        host = screen();
    if (host) {
        const QRect available = host->availableGeometry();
        next.setSize(target.size().boundedTo(available.size()).expandedTo(minimumSize()));
        next.moveCenter(target.center());
        next.moveLeft(qBound(available.left(), next.left(),
                             available.left() + qMax(0, available.width() - next.width())));
        next.moveTop(qBound(available.top(), next.top(),
                            available.top() + qMax(0, available.height() - next.height())));
    }
    setGeometry(next);
    applyChromeLayout();
    m_canvas->centerImageAt(imageCenter);
}

void MainWindow::togglePictureBorderless()
{
    if (m_pictureBorderless) {
        leavePictureBorderless();
        return;
    }
    if (!canEnterPictureBorderless())
        return;

    const QScopedValueRollback<bool> zoomGuard(m_zoomSaveGuard, true);
    if (isFullScreen())
        showNormal();

    const QRect image = m_canvas->imageViewportRect();
    const QRect visible = image.intersected(m_canvas->viewport()->rect());
    if (visible.isEmpty())
        return;

    const QPointF center = QRectF(visible).center() - QPointF(image.topLeft());
    const QPointF imageCenter(center.x() / image.width(), center.y() / image.height());
    const QRect target(m_canvas->viewport()->mapToGlobal(visible.topLeft()), visible.size());
    PictureBorderlessState previous{geometry(), m_canvas->viewCenterNormalized(),
        m_canvas->zoom(), m_zoomMode, m_canvas->isFitToWindow(), m_canvas->isFitToWidth(),
        isMaximized(), m_browser->isExpanded()};
    if (previous.maximized) {
        showNormal();
        previous.normalGeometry = geometry();
    }
    m_pictureBorderless = previous;
    setMinimumSize(240, 160);
    if (m_browser->isExpanded())
        m_browser->setExpanded(false);
    m_canvas->setFocus(Qt::OtherFocusReason);
    m_canvas->setZoom(previous.zoom);
    m_topBar->setOverlayBackground(true);
    m_panoChip->setActive(false);
    if (m_liveChip)
        m_liveChip->setActive(false);
#ifdef Q_OS_WIN
    applyNativeFrameStyles();
#endif
    m_topHideTimer->stop();
    m_dockHideTimer->stop();
    setTopChromeVisible(m_topLocked, false);
    m_topPhase = m_topLocked ? ChromePhase::Visible : ChromePhase::Hidden;
    setDockVisible(m_dockLocked, false);
    m_dockPhase = m_dockLocked ? ChromePhase::Visible : ChromePhase::Hidden;
    fitPictureBorderless(target, imageCenter);
    updateCanvasLogo();
    update();
}

void MainWindow::leavePictureBorderless()
{
    if (!m_pictureBorderless)
        return;

    const QScopedValueRollback<bool> zoomGuard(m_zoomSaveGuard, true);
    const PictureBorderlessState previous = *m_pictureBorderless;
    m_pictureBorderless.reset();
    setMinimumSize(360, 260);
    setGeometry(previous.normalGeometry);
    if (previous.maximized)
        showMaximized();
    m_topBar->setOverlayBackground(false);
    m_panoChip->setActive(m_pano.autoEntry && m_panoPath == m_currentPath);
    if (m_liveChip)
        m_liveChip->setActive(m_live.valid() && m_livePath == m_currentPath);
#ifdef Q_OS_WIN
    applyNativeFrameStyles();
#endif
    applyChromeLayout();
    m_zoomMode = previous.zoomMode;
    if (previous.fitWindow)
        m_canvas->fitToWindow();
    else if (previous.fitWidth)
        m_canvas->fitToWidth();
    else
        m_canvas->setZoom(previous.zoom);
    m_canvas->centerImageAt(previous.imageCenter);
    m_browser->setExpanded(previous.filmstripExpanded);
    syncViewModeActions();
    updateShowModeIcon();
    syncPlayBarState();
    applyChromeLayout();
    updateCanvasLogo();
    update();
}

void MainWindow::createActions()
{
    // id 非空时登记进 m_actions：键盘自定义（config/keyboard/*）按 id 下发键位
    auto mk = [this](const QString &text, const QKeySequence &seq,
                     void (MainWindow::*slot)(), const QString &id = QString()) {
        auto *a = new QAction(text, this);
        if (!seq.isEmpty()) {
            a->setShortcut(seq);
        }
        connect(a, &QAction::triggered, this, slot);
        // QAction 的快捷键只有在「挂到窗口」后才参与 QShortcutMap 分发。
        // 此前所有动作都只 new 没 addAction，Ctrl+O 之类一直靠菜单/冒烟直调才生效。
        addAction(a);
        if (!id.isEmpty()) {
            m_actions.insert(id, a);
        }
        return a;
    };
    // 同 mk，但槽是 lambda（按键对齐 Honeyview 时大量一次性动作没有独立槽）
    auto mkFn = [this](const QString &text, const QKeySequence &seq,
                       const std::function<void()> &fn) {
        auto *a = new QAction(text, this);
        if (!seq.isEmpty()) {
            a->setShortcut(seq);
        }
        connect(a, &QAction::triggered, this, [fn]() { fn(); });
        addAction(a);
        return a;
    };

    // 文件（快捷键对照 Honeyview 语言表 MENUSTR_*，下同）
    // —— 传 id 的 13 个动作 = 键盘页可配置动作（批次 D1），键位由 config/keyboard/* 下发
    // 菜单 / 快捷键入口无可见按钮：走 None 源，不点亮任何「打开」按钮。
    {
        auto *openAct = new QAction(tr("打开(&O)..."), this);
        openAct->setShortcut(QKeySequence::Open);
        connect(openAct, &QAction::triggered, this, [this] { onOpen(OpenSource::None); });
        addAction(openAct);
        m_actions.insert(QStringLiteral("open"), openAct);
        actOpen = openAct;
    }
    actOpen->setShortcuts({ QKeySequence::Open, QKeySequence(QStringLiteral("F2")) });
    // 「打开文件夹」不再是独立命令：选文件与选目录并入上面的统一「打开」。
    // 但命令表（H1-7 命令 ID 化）仍保留 CMD_FILE_OPEN_FOLDER 一项，旧键位槽位
    // openfolder（出厂 F）、旧鼠标动作 openfolder、存量快捷键配置都还会指到这里。
    // 必须走与其余可配置动作同一条 mk() 登记路径：addAction 挂窗口进 QShortcutMap
    // 分发，id=openfolder 进 m_actions（键盘页改绑、冲突基线、keys= 报表、cmdcheck
    // 对账都按这个槽位取动作）。动作不挂任何菜单/工具栏，界面上仍只有统一「打开」
    // 一个入口；保持默认可见——此前 setVisible(false) 的不可见壳不参与窗口快捷键
    // 分发，F 与自定义备用键物理按不动（本单 2026-11-25 修复）。
    // 与打开按钮填充态方案合流：触发走 None 源（无可见按钮入口），不点亮任何「打开」。
    // onOpen 现带 OpenSource 参数，成员指针不再匹配 mk 的 void() 槽，改走 mkFn（lambda
    // 适配）并手动把 id 登记进 m_actions，保持与 mk 路径同等的键盘改绑 / 对账能力。
    actOpenFolder = mkFn(tr("打开文件夹"), QKeySequence(QStringLiteral("F")),
                         [this]() { onOpen(OpenSource::None); });
    m_actions.insert(QStringLiteral("openfolder"), actOpenFolder);
    actSaveAs = mk(tr("另存为…(&S)"), QKeySequence::SaveAs, &MainWindow::onSaveAs);
    actPrint = mk(tr("打印"), QKeySequence::Print, &MainWindow::onPrint);          // Ctrl+P
    // X-1 / #13：打印预览是独立入口，Ctrl+P 原生 QPrintDialog 语义不变。
    actPrintPreview = mk(tr("打印预览…"), QKeySequence(QStringLiteral("Ctrl+Shift+P")),
                         &MainWindow::onPrintPreview);
    actBatchConvert = mk(tr("批量转换(&B)"), QKeySequence(QStringLiteral("Ctrl+T")), &MainWindow::onBatchConvert);
    // Honeyview：F5 = 设置。F9 保留为副键（旧标签与文档一直写 F9）
    actSettings = mk(tr("设置(&C)"), QKeySequence(QStringLiteral("F5")), &MainWindow::onSettings);
    actSettings->setShortcuts({ QKeySequence(QStringLiteral("F5")), QKeySequence(QStringLiteral("F9")) });
    // 书签菜单：添加书签 B（原型），勾选/取消勾选由 onToggleFavorite 承担
    actFavorite = mk(tr("添加书签"), QKeySequence(QStringLiteral("B")), &MainWindow::onToggleFavorite, QStringLiteral("favorite"));
    actDelete = mk(tr("删除"), QKeySequence::Delete, &MainWindow::onDeleteFile, QStringLiteral("del"));   // Del
    actRename = mk(tr("重命名…"), QKeySequence(QStringLiteral("F6")), &MainWindow::onRename);
    actCopyToFolder = mk(tr("复制到 图片文件夹"), QKeySequence(QStringLiteral("Ins")), &MainWindow::onCopyToFolder);
    actMoveToFolder = mk(tr("移动到 图片文件夹 1"), QKeySequence(QStringLiteral("Ctrl+Ins")), &MainWindow::onMoveToFolder);
    actPhotoFolderPanel = mk(tr("照片文件夹面板…"), QKeySequence(QStringLiteral("Alt+P")), &MainWindow::onTogglePhotoFolderPanel);
    actOpenWithEditor = mk(tr("用图像编辑器打开"), QKeySequence(QStringLiteral("Ctrl+E")), &MainWindow::onOpenWithEditor);
    actCopyToClipboard = mk(tr("复制到剪贴板"), QKeySequence::Copy, &MainWindow::onCopyToClipboard);
    // 复制四变体（复制与剪贴板三件）：键位对齐 BandiView；固定键位不进键盘自定义表
    actCopyExif = mk(tr("复制 EXIF 数据"), QKeySequence(QStringLiteral("Ctrl+Shift+C")), &MainWindow::onCopyExif);
    actCopyImagePath = mk(tr("复制图片路径"), QKeySequence(QStringLiteral("Ctrl+Alt+Shift+C")), &MainWindow::onCopyImagePath);
    actCopyVisibleImage = mk(tr("复制当前可见图像"), QKeySequence(QStringLiteral("Ctrl+Alt+C")), &MainWindow::onCopyVisibleImage);
    actCopyImageFile = mk(tr("复制图像文件"), QKeySequence(QStringLiteral("Alt+C")), &MainWindow::onCopyImageFile);
    // Ctrl+V 从剪贴板取图（无配置开关）
    actPasteImage = mk(tr("从剪贴板粘贴图片"), QKeySequence::Paste, &MainWindow::onPasteFromClipboard);
    actWallpaper = mk(tr("设为桌面壁纸…"), {}, &MainWindow::onSetWallpaper);
    actAbout = mk(tr("关于 SoleView"), QKeySequence(QStringLiteral("F1")), &MainWindow::onAbout);
    // Honeyview：X = 退出。Ctrl+Q 保留为副键
    actQuit = new QAction(tr("退出(&Q)"), this);
    actQuit->setShortcuts({ QKeySequence(QStringLiteral("X")), QKeySequence::Quit });
    // 退出统一走 close()，由 closeEvent 询问设置窗口的未保存草稿；
    // 直连 QApplication::quit() 会绕过三选一，草稿未保存就丢会话。
    connect(actQuit, &QAction::triggered, this, [this]() { close(); });
    addAction(actQuit);   // 不挂到窗口快捷键不参与分发（此前 Ctrl+Q 是死的）
    // Honeyview：F4 = 关闭
    // 命令化（派单 2026-11-18 H1-7）：mkFn 的返回值原来直接丢弃，命令表要用它
    // 承载 CMD_FILE_CLOSE 的键位与触发，所以这里起个名字。
    actClose = mkFn(tr("关闭"), QKeySequence(QStringLiteral("F4")), [this]() { close(); });

    // 视图：缩放三兄弟一个互斥组；双页两项是**另一个**独立勾选组（可勾选、可同时勾选）。
    // 两维正交：缩放决定「怎么适配」，双页决定「显示几页」，菜单/画面/内部状态三者同步。
    auto *zoomModeGroup = new QActionGroup(this);
    zoomModeGroup->setExclusive(true);
    actActualSize = mk(tr("原始大小 (100%)"), QKeySequence(QStringLiteral("0")), &MainWindow::onActualSize, QStringLiteral("actual_size"));
    actFit = mk(tr("适合窗口"), QKeySequence(QStringLiteral("9")), &MainWindow::onFit, QStringLiteral("fit"));
    actFitWidth = mk(tr("适合宽度"), QKeySequence(QStringLiteral("8")), &MainWindow::onFitWidth);
    for (auto *a : { actActualSize, actFit, actFitWidth }) {
        a->setCheckable(true);
        zoomModeGroup->addAction(a);
        addAction(a);   // 不挂窗口快捷键不参与分发
    }
    actFit->setChecked(true);
    // 双页：不进 zoomModeGroup。点未勾项=换方向，点已勾项=取消双页（缩放不变）；
    // 快捷键 7/6 走同一条 QAction::triggered，同语义。
    actTwoL2R = new QAction(tr("智能双页阅览 (左→右)"), this);
    actTwoL2R->setShortcut(QKeySequence(QStringLiteral("7")));
    connect(actTwoL2R, &QAction::triggered, this, [this]() {
        setSpreadMode(m_spreadMode == 3 ? 0 : 3);
    });
    actTwoR2L = new QAction(tr("智能双页阅览 (左←右)"), this);
    actTwoR2L->setShortcut(QKeySequence(QStringLiteral("6")));
    connect(actTwoR2L, &QAction::triggered, this, [this]() {
        setSpreadMode(m_spreadMode == 4 ? 0 : 4);
    });
    for (auto *a : { actTwoL2R, actTwoR2L }) {
        a->setCheckable(true);
        addAction(a);   // 不挂窗口快捷键不参与分发（此前 7/6 是死的）
    }
    actZoomIn = mk(tr("放大(&+)"), QKeySequence::ZoomIn, &MainWindow::onZoomIn, QStringLiteral("zoom_in"));
    actZoomOut = mk(tr("缩小(&-)"), QKeySequence::ZoomOut, &MainWindow::onZoomOut, QStringLiteral("zoom_out"));
    // 无修饰的 + / - 作为第二快捷键（对照原版 MENUSTR_ZOOM_IN/OUT），菜单显示仍取第一个
    actZoomIn->setShortcuts({ QKeySequence::ZoomIn, QKeySequence(QStringLiteral("+")) });
    actZoomOut->setShortcuts({ QKeySequence::ZoomOut, QKeySequence(QStringLiteral("-")) });
    // ←/→ 由 QAction 承担：主菜单右侧会自动显示箭头，避免和 keyPressEvent 两处处理。
    // PageUp/PageDown 作为副快捷键保留（原先就是翻页），显示仍取第一个 ←/→。
    // Backspace = 上一张（原版空格/退格翻页语义，空格在 keyPressEvent 已有）。
    actPrev = mk(tr("上一张图片"), QKeySequence(Qt::Key_Left), &MainWindow::onPrev, QStringLiteral("prev"));
    actNext = mk(tr("下一张图片"), QKeySequence(Qt::Key_Right), &MainWindow::onNext, QStringLiteral("next"));
    actPrev->setShortcuts({ QKeySequence(Qt::Key_Left), QKeySequence(Qt::Key_PageUp),
                            QKeySequence(Qt::Key_Backspace) });
    actNext->setShortcuts({ QKeySequence(Qt::Key_Right), QKeySequence(Qt::Key_PageDown) });
    // 菜单右侧要显示箭头而不是 Qt 的英文键名（Right/Left）。QMenu 把 '\t' 之后当快捷键列，
    // 这里显式写箭头：快捷键仍由 QAction 承担，显示文案单独指定。
    actPrev->setText(tr("上一张图片") + QLatin1Char('\t') + QStringLiteral("←"));
    actNext->setText(tr("下一张图片") + QLatin1Char('\t') + QStringLiteral("→"));
    // 浏览导航（对照原版 MENUSTR_PAGEMOVE_*）：10 张跳转/首尾，边界 toast
    actPrev10 = mk(tr("向上10张图片"), QKeySequence(QStringLiteral("Ctrl+PageUp")), &MainWindow::onPrev10);
    actNext10 = mk(tr("向下10张图片"), QKeySequence(QStringLiteral("Ctrl+PageDown")), &MainWindow::onNext10);
    actFirst = mk(tr("首张图片"), QKeySequence(QStringLiteral("Home")), &MainWindow::onFirst);
    actLast = mk(tr("末尾图片"), QKeySequence(QStringLiteral("End")), &MainWindow::onLast);
    // 同级文件夹跳转（对照原版 MENUSTR_PAGEMOVE_NEXT_PATH/PREV_PATH：] [）
    actPrevFolder = mk(tr("上一个文件夹"), QKeySequence(QStringLiteral("[")), &MainWindow::onPrevFolder);
    actNextFolder = mk(tr("下一个文件夹"), QKeySequence(QStringLiteral("]")), &MainWindow::onNextFolder);
    actNextFrame = mk(tr("下一帧"), QKeySequence(QStringLiteral("Ctrl+Right")), &MainWindow::onNextFrame, QStringLiteral("next_frame"));
    actPrevFrame = mk(tr("上一帧"), QKeySequence(QStringLiteral("Ctrl+Left")), &MainWindow::onPrevFrame, QStringLiteral("prev_frame"));

    actSlideshow = new QAction(tr("幻灯片放映(&S)"), this);
    actSlideshow->setCheckable(true);
    // 放映本体无直接键（原版同）：Ctrl+0 停止 / Ctrl+1..9 以 N 秒开始放映，
    // 见下面的 slideshow interval 动作组。
    addAction(actSlideshow);
    m_actions.insert(QStringLiteral("slideshow"), actSlideshow);   // 键盘页可配置（出厂无键）
    connect(actSlideshow, &QAction::toggled, this, &MainWindow::setSlideshow);
    // Ctrl+0 = 停止放映；Ctrl+1..9 = 以 N 秒间隔开始（对照原版 MENUSTR_SLIDESHOW_*）
    actSlideshowStop = mk(tr("停止放映"), QKeySequence(QStringLiteral("Ctrl+0")), &MainWindow::onSlideshowStop);
    for (int s = 1; s <= 9; ++s) {
        mkFn(tr("%1 秒放映").arg(s), QKeySequence(QStringLiteral("Ctrl+%1").arg(s)),
           [this, s]() { onSlideshowInterval(s); });
    }

    actToggleMeta = new QAction(tr("显示/隐藏信息面板(&I)"), this);
    actToggleMeta->setCheckable(true);
    // Tab = 信息面板开关（对照原版）。Chrome 工具栏的 Tab 焦点导航分支已删，
    // 避免工具栏吃掉 Tab 导致快捷键失效。
    // 命令化（H1-7）：Tab 动作原来是无名 QAction，命令表要按 CMD_WINDOW_INFO_PANEL
    // 引用它，所以保留成员指针。
    actInfoToggle = new QAction(this);
    actInfoToggle->setShortcut(QKeySequence(Qt::Key_Tab));
    addAction(actInfoToggle);
    connect(actInfoToggle, &QAction::triggered, this, [this]() { onTabPressed(); });
    // 浮层几何依赖可见性（隐藏时 applyChromeLayout 跳过它），显示后要立刻排一次。
    // 显示走 showHud（110ms 开启动效），关闭走 dismiss（85ms 淡出）。
    connect(actToggleMeta, &QAction::toggled, this, [this](bool on) {
        if (on) {
            m_metadata->showHud();
            applyChromeLayout();
        } else {
            m_metadata->dismiss();
        }
    });
    // 面板自带 × 关掉时，把菜单勾选态同步回未勾选，避免「关了还打勾」
    connect(m_metadata, &MetadataPanel::closed, this, [this]() {
        actToggleMeta->setChecked(false);
    });
    connect(m_metadata, &MetadataPanel::copied, this, [this]() {
        m_toast->showMessage(tr("已复制图片信息参数"), Chrome::Toast::Tone::Success);
    });
    // 直方图折叠/展开改了内容高度：浮层高度=内容自然高，须重排几何（2026-11-04）。
    // 布局激活是异步的（T0 时 hint 仍旧值 525，T100 才降到 427），延迟一拍以上
    // 再排：60ms 对齐浮层其它重排节奏，用户肉眼无感。
    connect(m_metadata, &MetadataPanel::heightChanged, this, [this]() {
        QTimer::singleShot(60, this, [this]() { applyChromeLayout(); });
    });

    // 窗口置顶（Ctrl+A）：可勾选，勾选态读真实 windowFlags，不读配置——
    // 配置与窗口标志在重建失败时会短暂不一致，以窗口实际状态为准才不会「勾着却没置顶」。
    // 此前 toggleAlwaysOnTop() 只有定义没有调用方，是死代码；设置页又写着「Ctrl+A」
    // 却没绑定键位。这里统一成一个 QAction，菜单、快捷键、设置页三处同源。
    actAlwaysOnTop = mkFn(tr("窗口置顶"), QKeySequence(QStringLiteral("Ctrl+A")),
                          [this]() { toggleAlwaysOnTop(); });
    actAlwaysOnTop->setCheckable(true);

    actDark = new QAction(tr("深色模式(&D)"), this);
    actDark->setCheckable(true);
    connect(actDark, &QAction::toggled, this, [this](bool on) {
        // 菜单点击=显式选择深/浅，退出「跟随系统」。
        const QString mode = on ? QStringLiteral("dark") : QStringLiteral("light");
        ThemeProbe::begin("menu-select", mode.toUtf8().constData());
        Config::instance().settings().setValue(QStringLiteral("config/theme"), mode);
        Theme::applySetting(*qApp, mode, themeScopeForLiveChange());
        // 局部 QSS 表面（画布底色 / 信息浮层）不跟着 appQss 走，菜单直接切换时
        // 也要补一次，否则会停在旧主题。
        refreshThemeSurfaces();
    });
    syncThemeActions();
    // 跟随系统时，Windows 深浅色切换也要把菜单勾选态带到实际模式上。
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged,
            this, &MainWindow::syncThemeActions);

    // 编辑（旋转快捷键对照原版 MENUSTR_ROTATION_*：Alt+Left/Right）
    actRotateLeft = mk(tr("逆时针旋转 90°"), QKeySequence(QStringLiteral("Alt+Left")), &MainWindow::onRotateLeft);
    actRotateRight = mk(tr("顺时针旋转 90°"), QKeySequence(QStringLiteral("Alt+Right")), &MainWindow::onRotateRight);
    // 不旋转 Alt+Up / 旋转 180° Alt+Down（MENUSTR_ROTATION_NONE/180）
    mk(tr("不旋转"), QKeySequence(QStringLiteral("Alt+Up")), &MainWindow::resetGeometry);
    actRotate180 = mkFn(tr("旋转 180°"), QKeySequence(QStringLiteral("Alt+Down")), [this]() { rotateImage(180); });
    // 翻转：Ctrl+M 水平 / Ctrl+F 垂直（MENUSTR_IMAGE_PRICESSING_MIRROR/FLIP）
    actFlipH = mk(tr("水平翻转"), QKeySequence(QStringLiteral("Ctrl+M")), &MainWindow::onFlipH);
    actFlipV = mk(tr("垂直翻转"), QKeySequence(QStringLiteral("Ctrl+F")), &MainWindow::onFlipV);
    // 原版 X = 退出程序（已绑 actQuit）；独立「裁剪」命令已移除（2026-11-22），
    // 裁剪（含尺寸处理）只在「转换图片」对话框内提供。
    actResize = mk(tr("调整大小(&R)"), {}, &MainWindow::onResize);
    // 反色 Ctrl+I / Gamma 补偿 Ctrl+G（MENUSTR_IMAGE_PROCESSING_NEGATIVE/GAMMA）
    actNegative = mk(tr("反色"), QKeySequence(QStringLiteral("Ctrl+I")), &MainWindow::onNegative);
    actNegative->setCheckable(true);
    actGamma = mk(tr("Gamma 补偿…"), QKeySequence(QStringLiteral("Ctrl+G")), &MainWindow::onGamma);
    // 拉伸小图 Z（MENUSTR_FILTER_STRETCHWHENSMALL）：菜单勾选态用这一份
    actStretchSmall = mk(tr("拉伸小图"), QKeySequence(QStringLiteral("Z")), &MainWindow::onToggleStretchSmall);
    actStretchSmall->setCheckable(true);
    actStretchSmall->setChecked(Config::instance().stretchSmall());
    // 缩放锁定 Ctrl+K（MENUSTR_ZOOM_FIX）
    actZoomLock = mk(tr("锁定缩放"), QKeySequence(QStringLiteral("Ctrl+K")), &MainWindow::toggleZoomLock);
    actZoomLock->setCheckable(true);
    // 100% 也响应 *（MENUSTR_ZOOM_100）；0 仍是主键
    actActualSize->setShortcuts({ QKeySequence(QStringLiteral("0")), QKeySequence(QStringLiteral("*")) });
    // 1% 步进（MENUSTR_ZOOM_IN_1/OUT_1）
    // 1% 步进只在普通看图态生效；总览态 Ctrl＋/－ 归属总览卡片缩放（见 onZoomIn/Out），
    // 这里再挡一道，防止与主放大动作的歧义键位分发落到本动作误改画布倍率。
    actZoomStepIn = mkFn(tr("放大 (1%)"), QKeySequence(QStringLiteral("Ctrl++")), [this]() {
        if (m_overview && m_overview->isVisible()) return;
        if (!m_currentImage.isNull()) {
            m_canvas->setZoom(m_canvas->zoom() + 0.01);
        }
    });
    actZoomStepOut = mkFn(tr("缩小 (1%)"), QKeySequence(QStringLiteral("Ctrl+-")), [this]() {
        if (m_overview && m_overview->isVisible()) return;
        if (!m_currentImage.isNull()) {
            m_canvas->setZoom(m_canvas->zoom() - 0.01);
        }
    });
    // 选择图片 Enter（MENUSTR_PAGESELECT）：裁剪模式下 Enter 先落地选区
    actSelectImage = mkFn(tr("选择图片"), QKeySequence(Qt::Key_Return), [this]() {
        if (m_cropMode) {
            applyCrop();
            return;
        }
        onPageSelect();
    });
    mkFn(tr("选择图片 (小键盘)"), QKeySequence(Qt::Key_Enter), [this]() {
        if (m_cropMode) {
            applyCrop();
            return;
        }
        onPageSelect();
    });
    // 定位文件 Ctrl+Enter（MENUSTR_OPEN_FILEPOSITION）
    actLocateFile = mkFn(tr("定位文件"), QKeySequence(QStringLiteral("Ctrl+Return")), [this]() {
        onLocateFile();
    });
    // 随机跳转 Ctrl+Alt+PageDown/Up（MENUSTR_PAGEMOVE_RAND_*）
    actRandomNext = mkFn(tr("向后随机转到某张图片"), QKeySequence(QStringLiteral("Ctrl+Alt+PageDown")),
                         [this]() { onJumpRandom(true); });
    actRandomPrev = mkFn(tr("向前随机转到某张图片"), QKeySequence(QStringLiteral("Ctrl+Alt+PageUp")),
                         [this]() { onJumpRandom(false); });
    // 编辑书签 F3（MENUSTR_BOOKMARK_EDIT）
    mk(tr("编辑书签"), QKeySequence(QStringLiteral("F3")), &MainWindow::onEditBookmarks);

    // 图像效果（三选一，对照原型 contextItems：无 U / 减淡 I / 减淡 + 锐化 S）
    auto *effectGroup = new QActionGroup(this);
    effectGroup->setExclusive(true);
    actEffectNone = new QAction(tr("无"), this);
    actEffectSoften = new QAction(tr("减淡"), this);
    actEffectSharpen = new QAction(tr("减淡 + 锐化"), this);
    actEffectNone->setShortcut(QKeySequence(QStringLiteral("U")));
    actEffectSoften->setShortcut(QKeySequence(QStringLiteral("I")));
    actEffectSharpen->setShortcut(QKeySequence(QStringLiteral("S")));
    for (auto *a : { actEffectNone, actEffectSoften, actEffectSharpen }) {
        a->setCheckable(true);
        effectGroup->addAction(a);
        addAction(a);   // 不挂窗口快捷键不参与分发（此前 U/I/S 是死的）
    }
    actEffectNone->setChecked(true);
    connect(actEffectNone, &QAction::triggered, this, [this]() { onEffect(0); });
    connect(actEffectSoften, &QAction::triggered, this, [this]() { onEffect(1); });
    connect(actEffectSharpen, &QAction::triggered, this, [this]() { onEffect(2); });

    // 插值算法（三选一，对照原版 MENUSTR_INTERPOLATEMODE_*）
    auto *interpGroup = new QActionGroup(this);
    interpGroup->setExclusive(true);
    actInterpFast = new QAction(tr("Bilinear 插值 (快)"), this);
    actInterpSmooth = new QAction(tr("Bicubic 插值 (慢，高品质)"), this);
    actInterpLanczos = new QAction(tr("Lanczos 插值 (慢，高品质)"), this);
    for (auto *a : { actInterpFast, actInterpSmooth, actInterpLanczos }) {
        a->setCheckable(true);
        interpGroup->addAction(a);
    }
    connect(actInterpFast, &QAction::triggered, this, [this]() { setInterpolationMode(QStringLiteral("bilinear")); });
    connect(actInterpSmooth, &QAction::triggered, this, [this]() { setInterpolationMode(QStringLiteral("bicubic")); });
    connect(actInterpLanczos, &QAction::triggered, this, [this]() { setInterpolationMode(QStringLiteral("lanczos")); });

    // 排序方式（四选一 + 降序开关，对照原版 MENUSTR_SORT_*）
    auto *sortGroup = new QActionGroup(this);
    sortGroup->setExclusive(true);
    actSortName = new QAction(tr("文件名"), this);
    actSortTime = new QAction(tr("修改日期"), this);
    actSortSize = new QAction(tr("大小"), this);
    actSortType = new QAction(tr("类型"), this);
    for (auto *a : { actSortName, actSortTime, actSortSize, actSortType }) {
        a->setCheckable(true);
        sortGroup->addAction(a);
    }
    actSortName->setChecked(true);
    connect(actSortName, &QAction::triggered, this, [this]() { onSort(0); });
    connect(actSortTime, &QAction::triggered, this, [this]() { onSort(1); });
    connect(actSortSize, &QAction::triggered, this, [this]() { onSort(2); });
    connect(actSortType, &QAction::triggered, this, [this]() { onSort(3); });
    actSortDesc = new QAction(tr("降序"), this);
    actSortDesc->setCheckable(true);
    connect(actSortDesc, &QAction::toggled, this, &MainWindow::onSortDescending);

    // 命令注册表：先把 CMD_* 落到真实动作，再按命令键位下发。
    // 顺序不能反——applyShortcutConfig 依赖 m_cmdActions 已建好。
    registerCommands();
    // 键盘快捷键自定义：启动即按 config/keyboard/* 下发（无配置 = 出厂键位，行为不变）
    applyShortcutConfig();
}

// ---------------------------------------------------------------------------
// 命令注册表落地（派单 2026-11-18 H1-7：命令行参数与快捷键命令 ID 化）
// ---------------------------------------------------------------------------
// 表在 src/CommandCatalog.h，是「用户可执行动作」的唯一清单。这里只负责把每条
// 命令接到真实执行路径：能落到 QAction 的走 m_cmdActions，四个没有独立 QAction
// 的（全屏 / 上下文菜单 / 总览 / 缩略图栏）和带参数的幻灯片在 triggerCommand
// 里直接调槽。新增动作时先加表项，再加这里的映射，冒烟 cmdcheck 会抓漏项。
void MainWindow::registerCommands()
{
    const struct {
        const char *cmd;
        QAction *act;
    } map[] = {
        { Cmd::FileOpen, actOpen },
        { Cmd::FileOpenFolder, actOpenFolder },
        { Cmd::FileSaveAs, actSaveAs },
        { Cmd::FilePrint, actPrint },
        { Cmd::FilePrintPreview, actPrintPreview },
        { Cmd::FileBatchConvert, actBatchConvert },
        { Cmd::FileClose, actClose },
        { Cmd::FileQuit, actQuit },
        { Cmd::FileDelete, actDelete },
        { Cmd::FileRename, actRename },
        { Cmd::FileCopyToFolder, actCopyToFolder },
        { Cmd::FileMoveToFolder, actMoveToFolder },
        { Cmd::PhotoFolderPanel, actPhotoFolderPanel },
        { Cmd::FileOpenWithEditor, actOpenWithEditor },
        { Cmd::FileWallpaper, actWallpaper },
        { Cmd::FileSelect, actSelectImage },
        { Cmd::FileLocate, actLocateFile },
        { Cmd::CopyClipboard, actCopyToClipboard },
        { Cmd::CopyExif, actCopyExif },
        { Cmd::CopyPath, actCopyImagePath },
        { Cmd::CopyVisible, actCopyVisibleImage },
        { Cmd::CopyImageFile, actCopyImageFile },
        { Cmd::PasteClipboard, actPasteImage },
        { Cmd::PageNext, actNext },
        { Cmd::PagePrev, actPrev },
        { Cmd::PageNext10, actNext10 },
        { Cmd::PagePrev10, actPrev10 },
        { Cmd::PageFirst, actFirst },
        { Cmd::PageLast, actLast },
        { Cmd::FolderNext, actNextFolder },
        { Cmd::FolderPrev, actPrevFolder },
        { Cmd::FrameNext, actNextFrame },
        { Cmd::FramePrev, actPrevFrame },
        { Cmd::PageRandomNext, actRandomNext },
        { Cmd::PageRandomPrev, actRandomPrev },
        { Cmd::ZoomIn, actZoomIn },
        { Cmd::ZoomOut, actZoomOut },
        { Cmd::ZoomActual, actActualSize },
        { Cmd::ZoomFit, actFit },
        { Cmd::ZoomFitWidth, actFitWidth },
        { Cmd::ZoomStepIn, actZoomStepIn },
        { Cmd::ZoomStepOut, actZoomStepOut },
        { Cmd::ZoomLock, actZoomLock },
        { Cmd::TwoPageL2R, actTwoL2R },
        { Cmd::TwoPageR2L, actTwoR2L },
        { Cmd::RotateLeft, actRotateLeft },
        { Cmd::RotateRight, actRotateRight },
        { Cmd::Rotate180, actRotate180 },
        { Cmd::RotateNone, nullptr },   // 不旋转：mk() 未留指针，走 triggerCommand 直调
        { Cmd::FlipH, actFlipH },
        { Cmd::FlipV, actFlipV },
        { Cmd::Resize, actResize },
        { Cmd::Negative, actNegative },
        { Cmd::Gamma, actGamma },
        { Cmd::StretchSmall, actStretchSmall },
        { Cmd::EffectNone, actEffectNone },
        { Cmd::EffectSoften, actEffectSoften },
        { Cmd::EffectSharpen, actEffectSharpen },
        { Cmd::InterpBilinear, actInterpFast },
        { Cmd::InterpBicubic, actInterpSmooth },
        { Cmd::InterpLanczos, actInterpLanczos },
        { Cmd::SlideshowToggle, actSlideshow },
        { Cmd::SlideshowStop, actSlideshowStop },
        { Cmd::BookmarkToggle, actFavorite },
        { Cmd::BookmarkEdit, nullptr },   // 编辑书签：mk() 未留指针，走直调
        { Cmd::SortName, actSortName },
        { Cmd::SortTime, actSortTime },
        { Cmd::SortSize, actSortSize },
        { Cmd::SortType, actSortType },
        { Cmd::SortDesc, actSortDesc },
        { Cmd::OnTop, actAlwaysOnTop },
        { Cmd::InfoPanel, actInfoToggle },
        { Cmd::DarkMode, actDark },
        { Cmd::Settings, actSettings },
        { Cmd::About, actAbout },
    };
    for (const auto &m : map) {
        const QString id = QString::fromLatin1(m.cmd);
        if (!m.act) {
            continue;   // 该命令走 triggerCommand 的直调分支
        }
        m_cmdActions.insert(id, m.act);
    }
}

// 命令执行的唯一入口。快捷键（QAction）、设置页鼠标映射、冒烟探针、后续公开
// CLI 都从这里走，保证「同一条命令在任何入口行为一致」。
bool MainWindow::triggerCommand(const QString &cmdId, const QString &arg)
{
    // 1) 没有独立 QAction 的命令：直接走既有槽，不新增第二条执行路径。
    if (cmdId == QLatin1String(Cmd::Fullscreen)) {
        toggleFullscreen();
        return true;
    }
    if (cmdId == QLatin1String(Cmd::ContextMenu)) {
        QMenu *menu = buildContextMenu();
        menu->popup(QCursor::pos());
        connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
        return true;
    }
    if (cmdId == QLatin1String(Cmd::RotateNone)) {
        resetGeometry();
        return true;
    }
    if (cmdId == QLatin1String(Cmd::BookmarkEdit)) {
        onEditBookmarks();
        return true;
    }
    // 幻灯片按秒数开始：一个命令 + 参数（CLI `-ss:N` 与出厂 Ctrl+1..9 共用）。
    if (cmdId == QLatin1String(Cmd::SlideshowStart)) {
        bool ok = false;
        const int sec = arg.toInt(&ok);
        if (!ok || sec < 1 || sec > 9) {
            return false;
        }
        onSlideshowInterval(sec);
        return true;
    }

    // 2) 常规命令：落到 QAction。
    QAction *act = m_cmdActions.value(cmdId);
    if (!act) {
        qWarning() << "[command] 未知或未接线的命令:" << cmdId;
        return false;
    }
    act->trigger();
    return true;
}

// 命令 ID 全表 + 当前键位（冒烟 `cmdreport`）。一行一条，便于回执对账与后续 CLI 文档。
QString MainWindow::commandReport() const
{
    QStringList lines;
    for (const CommandCatalog::Entry &e : CommandCatalog::kEntries) {
        const QString id = QString::fromLatin1(e.id);
        const QAction *act = m_cmdActions.value(id);
        QStringList keys;
        if (act) {
            for (const QKeySequence &s : act->shortcuts()) {
                keys << s.toString(QKeySequence::PortableText);
            }
        }
        lines << QStringLiteral("%1|group=%2|legacy=%3|wired=%4|configurable=%5|keys=%6|label=%7")
                     .arg(id, CommandCatalog::groupTitle(e.group),
                          e.legacy ? QString::fromLatin1(e.legacy) : QString(),
                          act ? QStringLiteral("action") : QStringLiteral("direct"),
                          e.configurable ? QStringLiteral("1") : QStringLiteral("0"),
                          keys.isEmpty() ? QStringLiteral("-") : keys.join(QLatin1Char(';')),
                          CommandCatalog::label(e));
    }
    return lines.join(QLatin1Char('\n'));
}

// 命令表 ↔ 动作注册表对账（冒烟 `cmdcheck`）：验收第 1 条的证据来源。
// 检查三件事：
//   1) 表里每条 configurable 命令都必须有真实动作（键位下发才有落点）；
//   2) 历史 m_actions 的 13 个槽位必须都能映射到一条命令（改名不漏旧配置）；
//   3) 表里 legacy 值不得重复（否则旧 ini 迁移会二义）。
QString MainWindow::commandCheckReport() const
{
    QStringList problems;
    int configurable = 0;
    int wired = 0;
    for (const CommandCatalog::Entry &e : CommandCatalog::kEntries) {
        const QString id = QString::fromLatin1(e.id);
        const bool hasAction = m_cmdActions.contains(id);
        const bool direct = id == QLatin1String(Cmd::Fullscreen)
                            || id == QLatin1String(Cmd::ContextMenu)
                            || id == QLatin1String(Cmd::RotateNone)
                            || id == QLatin1String(Cmd::BookmarkEdit)
                            || id == QLatin1String(Cmd::SlideshowStart);
        if (hasAction || direct) {
            ++wired;
        } else {
            problems << QStringLiteral("未接线:%1").arg(id);
        }
        if (e.configurable) {
            ++configurable;
            if (!m_actions.contains(QString::fromLatin1(e.legacy ? e.legacy : ""))) {
                problems << QStringLiteral("可改绑命令缺旧槽:%1").arg(id);
            }
        }
    }
    for (auto it = m_actions.constBegin(); it != m_actions.constEnd(); ++it) {
        if (!CommandCatalog::findLegacy(it.key())) {
            problems << QStringLiteral("旧槽无命令映射:%1").arg(it.key());
        }
    }
    QStringList seen;
    for (const CommandCatalog::Entry &e : CommandCatalog::kEntries) {
        if (!e.legacy || !e.legacy[0]) {
            continue;
        }
        const QString slot = QString::fromLatin1(e.legacy);
        if (seen.contains(slot)) {
            problems << QStringLiteral("旧槽重复:%1").arg(slot);
        }
        seen << slot;
    }
    return QStringLiteral("commands=%1 wired=%2 configurable=%3 legacy_slots=%4 problems=%5")
        .arg(CommandCatalog::count())
        .arg(wired)
        .arg(configurable)
        .arg(seen.size())
        .arg(problems.isEmpty() ? QStringLiteral("-") : problems.join(QLatin1Char(',')));
}

// ---------------------------------------------------------------------------
// 键盘快捷键自定义（批次 D1）：13 个可配置动作的键位下发。
// 槽位语义（与设置页键盘页一一对应）：每一行是一个「键位槽」，
// config/keyboard/<槽位>_enabled / _key / _action，槽位默认名 = 动作 id。
//   槽位禁用 → 该槽位不贡献键位；
//   未自定义（无 _key 或配回出厂主键，且绑定自身）→ 贡献出厂完整键位表
//   （PageUp/Backspace/* 等副键保留，与改动前行为逐键一致）；
//   自定义 → 向目标动作贡献该键位（顶掉目标动作的原键位，含副键）。
// 多个槽位可以指向同一目标动作，键位按目标动作聚合后一次安装（第 15 期修复：
// 逐槽 setShortcuts 会被后遍历的槽位覆盖，导致改绑后两个键都失效）。
// 调用点：createActions 末尾（启动）、onSettings 返回（保存/取消都重装，
// 取消时配置已被快照回滚，重装回旧值）。冲突在设置页保存时拦截。

namespace {
struct SlotDef {
    const char *slot;
    QList<QKeySequence> defaults;   // 出厂键位（主键在前，含副键）
};

// 出厂槽位表。改动任何一个动作的出厂键位须同步设置页键盘页的 defs 表。
// 注意：变量名不能用 slots——它是 Qt 的空宏。
// 出厂槽位表（历史 13 个可改绑槽位）由命令注册表派生：键 = 旧槽位名（设置页冲突
// 检测与冒烟 keys= 仍按槽位名取值），值 = CommandCatalog 里的出厂键位。
// 命令 ID 化（H1-7）之后这里不再单独维护第二份键位清单，改键位只改注册表。
// 注意：变量名不能用 slots——它是 Qt 的空宏。
const QList<SlotDef> &shortcutSlotDefs()
{
    static const QList<SlotDef> defs = [] {
        QList<SlotDef> list;
        for (const CommandCatalog::Entry &e : CommandCatalog::kEntries) {
            if (!e.configurable) {
                continue;
            }
            const QString slot = CommandCatalog::legacySlotOf(e);
            if (slot.isEmpty()) {
                continue;
            }
            QList<QKeySequence> keys;
            for (const QString &k : CommandCatalog::factoryKeys(e)) {
                keys.append(QKeySequence::fromString(k, QKeySequence::PortableText));
            }
            list.append({ e.legacy, keys });
        }
        return list;
    }();
    return defs;
}

// 「仅方向键滚动」（键 config/arrow_keys_scroll）：出厂 ←/→ 不再承担翻页，改由
// MainWindow::keyPressEvent 做水平滚动。键盘自定义优先：用户显式把「上一张/下一张」
// 存过方向键时以命令键位为准（不剥键）。判定口径 = 命令键位是否已显式保存。
bool commandKeepsArrowKey(const Config &cfg, const QString &cmdId, const QString &arrow)
{
    if (!cfg.commandKeysSaved(cmdId)) {
        return false;   // 从未保存 → 出厂键位，方向键让位给滚动
    }
    return cfg.commandKeys(cmdId).contains(arrow);
}
} // namespace

// 验收探针用的显式重装入口：与关窗链路调用的是同一个函数，不改生产语义。
void MainWindow::reapplyShortcuts()
{
    applyShortcutConfig();
}

void MainWindow::applyShortcutConfig()
{
    const Config &cfg = Config::instance();

    // 命令 ID 化（H1-7）：只重装注册表里 configurable 的 14 条命令。
    // 其余命令的键位仍由 createActions 出厂设置，键盘页不暴露（回执给建议）。
    // 一条命令多个键：config/keyboard/<CMD>_keys 是 QStringList，按命令一次安装，
    // 天然支持「翻页 = Right + PageDown + 自定义 N」这种多键绑定。
    for (const CommandCatalog::Entry &e : CommandCatalog::kEntries) {
        if (!e.configurable) {
            continue;
        }
        const QString id = QString::fromLatin1(e.id);
        QAction *act = m_cmdActions.value(id);
        if (!act) {
            continue;
        }
        act->setShortcuts({});   // 先清空：禁用/改绑时不留旧键
        if (!cfg.commandEnabled(id, true)) {
            continue;
        }
        QList<QKeySequence> keys;
        if (!cfg.commandKeysSaved(id)) {
            // 从未保存过键位 → 出厂完整表（含 PageUp/Backspace/* 等副键）
            for (const QString &k : CommandCatalog::factoryKeys(e)) {
                keys.append(QKeySequence::fromString(k, QKeySequence::PortableText));
            }
        } else {
            for (const QString &k : cfg.commandKeys(id)) {
                const QKeySequence seq =
                    QKeySequence::fromString(k, QKeySequence::PortableText);
                if (!seq.isEmpty() && !keys.contains(seq)) {
                    keys.append(seq);
                }
            }
        }
        if (cfg.arrowKeysScroll()) {
            if (id == QLatin1String(Cmd::PagePrev)) {
                if (!commandKeepsArrowKey(cfg, id, QStringLiteral("Left"))) {
                    keys.removeAll(QKeySequence(Qt::Key_Left));
                }
            } else if (id == QLatin1String(Cmd::PageNext)) {
                if (!commandKeepsArrowKey(cfg, id, QStringLiteral("Right"))) {
                    keys.removeAll(QKeySequence(Qt::Key_Right));
                }
            }
        }
        act->setShortcuts(keys);
    }
}

// 13 个可配置动作的出厂键位全表（设置页冲突检测用）。
QHash<QString, QList<QKeySequence>> MainWindow::factoryShortcutLists() const
{
    QHash<QString, QList<QKeySequence>> out;
    for (const SlotDef &d : shortcutSlotDefs())
        out.insert(QString::fromLatin1(d.slot), d.defaults);
    return out;
}

// 键盘页冲突检测数据源：除 13 个可配置动作外，其余动作（打印 Ctrl+P、设置 F5、
// 退出 X…）的键位是固定的，新键位撞上即冲突。每个快捷键一条（副键也算）。
QList<QPair<QString, QKeySequence>> MainWindow::fixedShortcutActions() const
{
    const QSet<QAction *> configurable = {
        m_actions.value(QStringLiteral("open")),
        m_actions.value(QStringLiteral("openfolder")),
        m_actions.value(QStringLiteral("next")),
        m_actions.value(QStringLiteral("prev")),
        m_actions.value(QStringLiteral("next_frame")),
        m_actions.value(QStringLiteral("prev_frame")),
        m_actions.value(QStringLiteral("zoom_in")),
        m_actions.value(QStringLiteral("zoom_out")),
        m_actions.value(QStringLiteral("actual_size")),
        m_actions.value(QStringLiteral("fit")),
        m_actions.value(QStringLiteral("slideshow")),
        m_actions.value(QStringLiteral("favorite")),
        m_actions.value(QStringLiteral("del")),
    };
    QList<QPair<QString, QKeySequence>> out;
    const auto all = findChildren<QAction *>();
    for (QAction *a : all) {
        if (configurable.contains(a)) {
            continue;
        }
        QString label = a->text();
        const int tab = label.indexOf(QLatin1Char('\t'));
        if (tab >= 0) {
            label.truncate(tab);
        }
        label.remove(QLatin1Char('&'));
        const auto seqs = a->shortcuts();
        for (const QKeySequence &s : seqs) {
            out.append({ label, s });
        }
    }
    return out;
}

// 冒烟取证（--smoke report 的 keys= 字段）：13 个可配置动作的当前键位。
// openfolder 作为 F 备用键槽位仍在（旧配置键位继续生效），保留在报表里；
// 独立 crop 命令已在 4b643ff 退役，不列入。
QString MainWindow::shortcutsReport() const
{
    static const char *const ids[] = {
        "open", "openfolder", "next", "prev", "next_frame", "prev_frame", "zoom_in",
        "zoom_out", "actual_size", "fit", "slideshow", "favorite", "del",
    };
    QStringList parts;
    for (const char *id : ids) {
        QStringList seqs;
        if (QAction *a = m_actions.value(QString::fromLatin1(id))) {
            const auto list = a->shortcuts();
            for (const QKeySequence &s : list) {
                seqs << s.toString(QKeySequence::PortableText);
            }
        }
        parts << QStringLiteral("%1=%2").arg(QString::fromLatin1(id),
                                             seqs.isEmpty() ? QStringLiteral("-")
                                                            : seqs.join(QLatin1Char('|')));
    }
    return parts.join(QLatin1Char(';'));
}

// ---------------------------------------------------------------------------
// 工具栏下拉菜单 / 右键菜单
// 唯一真源：Temp/soleview-secondary-prototype.html 的 toolbarMenus / contextSubmenus /
// contextItems。菜单每次弹出重建，条目/顺序/快捷键/勾选态直接照抄原型；
// 快捷键写在 '\t' 之后只作右对齐展示，真实按键绑定仍由已有 QAction::setShortcut 承担。
// ---------------------------------------------------------------------------

namespace {

// 菜单项：label + 右对齐快捷键（仅展示）。fn 为动作实现。
template <typename Fn>
QAction *addMenuItem(QMenu *menu, const QString &label, const QString &shortcut, Fn fn)
{
    QString text = label;
    if (!shortcut.isEmpty()) {
        text += QLatin1Char('\t') + shortcut;
    }
    QAction *action = menu->addAction(text);
    QObject::connect(action, &QAction::triggered, action, fn);
    return action;
}

// 带勾选态的菜单项：checked 由调用方按真实运行状态给出。
template <typename Fn>
QAction *addCheckableItem(QMenu *menu, const QString &label, const QString &shortcut,
                          bool checked, Fn fn)
{
    QAction *action = addMenuItem(menu, label, shortcut, fn);
    action->setCheckable(true);
    action->setChecked(checked);
    return action;
}

// 深度查找子菜单（右键菜单 2026-11-14 起为三层收纳结构，探针按动作指针或
// 文案定位子菜单必须递归）；匹配函数命中即返回该 QMenu，找不到返回 nullptr。
static QMenu *findSubmenuDeep(const QList<QAction *> &acts,
                              const std::function<bool(QMenu *)> &match)
{
    for (QAction *a : acts) {
        if (!a->menu()) {
            continue;
        }
        QMenu *sub = a->menu();
        if (match(sub)) {
            return sub;
        }
        if (QMenu *deep = findSubmenuDeep(sub->actions(), match)) {
            return deep;
        }
    }
    return nullptr;
}

} // namespace

// 浏览：原始大小 / 适合窗口 / 适合宽度 / 智能双页×2 / 拉伸小图（7 项）
QMenu *MainWindow::buildBrowseMenu()
{
    // 第 3 批统一：顶栏「浏览」下拉此前零图标，与三横「浏览方式」同一动作不同观感。
    // 这里给同一批 QAction 挂 16px Fluent 图标，几何与列宽交给 QSS/原生排版。
    auto *menu = new QMenu(this);
    auto add = [menu](QAction *a, const char *icon) {
        a->setIcon(menuActionIcon(icon, a->isCheckable() && a->isChecked()));
        menu->addAction(a);
    };
    add(actActualSize, "frame");      // 0
    add(actFit, "fit-window");        // 9
    add(actFitWidth, "fit-width");    // 8
    add(actTwoL2R, "book");
    add(actTwoR2L, "book");
    menu->addSeparator();
    actStretchSmall->setChecked(Config::instance().stretchSmall());
    add(actStretchSmall, "size");     // Z
    UiStyle::polishMenu(menu);
    return menu;
}

// 幻灯片放映：停止放映 + 1~9 秒（Ctrl+1~9）+ 10/15/20/25/30/60/90 秒 + 循环 + 随机（19 项）
QMenu *MainWindow::buildSlideshowMenu(StyledMenu *parentMenu)
{
    StyledMenu *styled = parentMenu ? makeHamburgerMenu(parentMenu, 220, /*nested=*/true) : nullptr;
    QMenu *menu = styled ? static_cast<QMenu *>(styled) : new QMenu(this);
    auto style = [menu, styled](QAction *a, const char *icon) {
        if (styled)
            styled->setActionIcon(a, icon);
        else
            a->setIcon(menuActionIcon(icon, a->isCheckable() && a->isChecked()));
    };
    QAction *stop = addCheckableItem(menu, tr("停止放映"), QStringLiteral("Ctrl+0"), !m_slideshow, [this]() {
        if (m_slideshow) {
            actSlideshow->setChecked(false);
        }
    });
    style(stop, "stop");

    // 间隔秒数：同一时间只有一个勾选（真实值来自 config/slideshow_interval_ms）
    auto *intervalGroup = new QActionGroup(menu);
    intervalGroup->setExclusive(true);
    const int currentSec = qMax(1, Config::instance().slideshowIntervalMs() / 1000);
    const QList<int> seconds = { 1, 2, 3, 4, 5, 6, 7, 8, 9,
                                 10, 15, 20, 25, 30, 60, 90 };
    for (int s : seconds) {
        const QString shortcut = s <= 9 ? QStringLiteral("Ctrl+%1").arg(s) : QString();
        // 与 Ctrl+1..9 共用同一份实现：未放映时选秒数 = 立即开始放映；
        // 放映中选秒数 = 只换节奏，不打断。（以前这里只写配置，
        // 未放映时点菜单什么都不发生，工具栏就成了唯一入口且永远开不了。）
        QAction *a = addCheckableItem(menu, tr("%1 秒").arg(s), shortcut, currentSec == s,
                                      [this, s]() { onSlideshowInterval(s); });
        intervalGroup->addAction(a);
    }

    menu->addSeparator();
    // 循环：对应"到达首尾时转到首个文件"（config/edge_action = first）
    QAction *loop = addCheckableItem(menu, tr("循环"), QString(),
                                     Config::instance().edgeAction() == QLatin1String("first"), [this]() {
        const QString next = Config::instance().edgeAction() == QLatin1String("first")
                                 ? QStringLiteral("stop") : QStringLiteral("first");
        Config::instance().settings().setValue(QStringLiteral("config/edge_action"), next);
        m_dir->setEdgeAction(next);
    });
    QAction *random = addCheckableItem(menu, tr("随机"), QString(), m_slideshowRandom, [this]() {
        m_slideshowRandom = !m_slideshowRandom;
        Config::instance().settings().setValue(QStringLiteral("config/slideshow_random"),
                                               m_slideshowRandom);
    });
    style(loop, "transition");
    style(random, "shuffle");
    if (!styled)
        UiStyle::polishMenu(menu);
    return menu;
}

// 书签：添加书签 / 编辑书签 / 删除所有书签 / 书签设置（6 项含 2 条分隔）
QMenu *MainWindow::buildBookmarkMenu()
{
    // 第 3 批统一：与三横「书签 ›」同一图标（此前裸 QMenu 无图标栏）。
    auto *menu = new QMenu(this);
    auto icon = [](QAction *a, const char *id) { a->setIcon(menuActionIcon(id)); return a; };
    menu->addAction(icon(actFavorite, "bookmark"));
    icon(addMenuItem(menu, tr("编辑书签"), QStringLiteral("F3"),
                     [this]() { onEditBookmarks(); }), "pencil");
    menu->addSeparator();
    QAction *clearAll = addMenuItem(menu, tr("删除所有书签"), QString(), [this]() {
        Config::instance().settings().setValue(QStringLiteral("favorites"), QStringList());
        refreshLibraryMenus();
        m_toast->showMessage(tr("已删除所有书签"));
    });
    icon(clearAll, "trash");
    menu->addSeparator();
    icon(addMenuItem(menu, tr("书签设置"), QString(), [this]() { onSettings(); }), "sliders");
    UiStyle::polishMenu(menu);
    return menu;
}

// 编辑：反色 / Gamma / 垂直翻转 / 水平翻转 / 转换图片 / 壁纸 / 打印 / 编辑器（8 项）
QMenu *MainWindow::buildEditMenu()
{
    // 第 3 批统一：图标与三横「编辑与转换 ›」同一映射（此前裸 QMenu 零图标）。
    auto *menu = new QMenu(this);
    auto add = [menu](QAction *a, const char *icon) {
        a->setIcon(menuActionIcon(icon, a->isCheckable() && a->isChecked()));
        menu->addAction(a);
    };
    actNegative->setChecked(m_negative);
    add(actNegative, "invert");      // Ctrl+I
    add(actGamma, "eq");             // Ctrl+G
    add(actFlipV, "flip-v");
    add(actFlipH, "flip-h");
    menu->addSeparator();
    // 原版"转换图片"即图片转换对话框；本项目对应 BatchConvertDialog（标题「图片转换」）
    addMenuItem(menu, tr("转换图片 (旋转/裁剪)"), QStringLiteral("Ctrl+T"),
                [this]() { onBatchConvert(); })
        ->setIcon(menuActionIcon("imageproc"));
    add(actWallpaper, "monitor");
    add(actPrint, "printer");
    add(actPrintPreview, "printer");
    add(actOpenWithEditor, "image-edit");
    UiStyle::polishMenu(menu);
    return menu;
}

// 复制到：图片文件夹 1 / 2、移动到 1、路径定义、打开文件夹 1（5 项）
// 复制 / 移动到「图片文件夹 N」的真实动作（菜单项与批次18 验收探针共用）：
// 目标目录每次动作现读配置，设置页即时写盘后本会话内立刻落到新目录。
bool MainWindow::transferCurrentToFolder(const QString &cfgKey, bool moveFile, QString *dest,
                                         QString *error)
{
    const QString dir = Config::instance().settings().value(cfgKey).toString().trimmed();
    if (dir.isEmpty()) {
        if (error)
            *error = tr("请先在「设置 → 浏览」中配置图片文件夹");
        return false;
    }
    if (m_currentPath.isEmpty()) {
        if (error)
            *error = tr("当前没有打开的图片");
        return false;
    }
    if (!QFileInfo(dir).isDir()) {
        if (error)
            *error = tr("图片文件夹不存在或不完整：%1").arg(QDir::toNativeSeparators(dir));
        return false;
    }
    const QString d = QDir(dir).filePath(QFileInfo(m_currentPath).fileName());
    if (dest)
        *dest = d;
    if (QFileInfo::exists(d)) {
        if (error)
            *error = tr("目标已存在：%1").arg(QDir::toNativeSeparators(d));
        return false;
    }
    const bool ok = moveFile ? QFile::rename(m_currentPath, d) : QFile::copy(m_currentPath, d);
    if (!ok) {
        if (error)
            *error = tr("操作失败：%1").arg(QDir::toNativeSeparators(d));
        return false;
    }
    return true;
}

QMenu *MainWindow::buildCopytoMenu(StyledMenu *parentMenu)
{
    StyledMenu *styled = parentMenu ? makeHamburgerMenu(parentMenu, 220, /*nested=*/true) : nullptr;
    QMenu *menu = styled ? static_cast<QMenu *>(styled) : new QMenu(this);
    auto style = [styled](QAction *a, const char *icon) {
        if (styled)
            styled->setActionIcon(a, icon);
        else
            a->setIcon(menuActionIcon(icon, a->isCheckable() && a->isChecked()));
    };
    auto transferTo = [this, menu, style](const QString &label, const QString &shortcut,
                                   const QString &key, bool moveFile) {
        QAction *action = addMenuItem(menu, label, shortcut, [this, key, moveFile]() {
            executePhotoFolderTransfer(key, moveFile);
        });
        style(action, moveFile ? "folder-next" : "copy");
    };
    transferTo(tr("复制到 图片文件夹 1"), QStringLiteral("Insert"),
               QStringLiteral("config/etc/photo_folder_1"), false);
    transferTo(tr("复制到 图片文件夹 2"), QString(),
               QStringLiteral("config/etc/photo_folder_2"), false);
    transferTo(tr("移动到 图片文件夹 1"), QStringLiteral("Ctrl+Insert"),
               QStringLiteral("config/etc/photo_folder_1"), true);
    const QStringList extraFolders = Config::instance().photoFolders();
    for (int i = 2; i < extraFolders.size(); ++i) {
        const QString dirPath = extraFolders.at(i);
        if (dirPath.isEmpty()) {
            continue;
        }
        const int idx1 = i + 1;
        const QString key = QStringLiteral("config/etc/photo_folder_%1").arg(idx1);
        const QString folderName = QFileInfo(dirPath).fileName();
        const QString tag = folderName.isEmpty() ? dirPath : folderName;
        transferTo(tr("复制到 %1 (%2)").arg(idx1).arg(tag), QString(), key, false);
        transferTo(tr("移动到 %1 (%2)").arg(idx1).arg(tag), QString(), key, true);
    }
    menu->addSeparator();
    QAction *panelAct = addMenuItem(menu, tr("照片文件夹面板…"), QStringLiteral("Alt+P"),
                                    [this]() { onTogglePhotoFolderPanel(); });
    style(panelAct, "folder");
    QAction *paths = addMenuItem(menu, tr("图片文件夹 路径定义"), QString(), [this]() { onSettings(); });
    QAction *openFolder = addMenuItem(menu, tr("打开 图片文件夹 1"), QString(), [this]() {
        openPhotoFolderIndex(1);
    });
    style(paths, "sliders");
    style(openFolder, "folder-open");
    if (Config::instance().contextCopy()) {
        menu->addSeparator();
        if (styled) {
            addHamburgerAction(styled, actCopyToClipboard, "copy", "copy_clipboard");
        } else {
            menu->addAction(actCopyToClipboard);
            style(actCopyToClipboard, "copy");
        }
    }
    if (!styled)
        UiStyle::polishMenu(menu);
    return menu;
}

// 系统菜单（原型未定义，保留"更多"菜单：收纳 5 个下拉不再出现的既有功能，
// 避免已实现的动作丢失入口）
QMenu *MainWindow::buildSystemMenu()
{
    // 第 3 批统一：标题栏右键/「更多」入口此前是裸 QMenu（零图标、无勾选视觉），
    // 与右键菜单和下拉菜单三套观感。这里补 16px Fluent 图标，并把 PSD「图层」
    // 项收进本函数——此前该项只在 systemMenuRequested 回调里临时插入。
    auto *menu = new QMenu(this);
    auto add = [menu](QAction *a, const char *icon) {
        a->setIcon(menuActionIcon(icon, a->isCheckable() && a->isChecked()));
        menu->addAction(a);
    };
    if (m_psdDoc.valid()) {
        auto *layers = new QAction(tr("图层"), menu);
        layers->setCheckable(true);
        layers->setChecked(m_layerPanel && m_layerPanel->isVisible());
        layers->setIcon(menuActionIcon("layers", layers->isChecked()));
        connect(layers, &QAction::triggered, this, &MainWindow::togglePsdLayers);
        menu->addAction(layers);
        menu->addSeparator();
    }
    // 统一「打开」入口：原「打开文件夹」已并入 actOpen，actOpenFolder 只作
    // 旧配置里 F 备用键的动作别名，不进本菜单，不作为独立菜单项出现。
    add(actOpen, "image");
    add(actSaveAs, "save-edit");
    menu->addSeparator();
    add(actSlideshow, "play");
    add(actPrevFrame, "chevron-left");
    add(actNextFrame, "chevron-right");
    // 注：独立裁剪命令 actCrop 已在 4b643ff 退役，此处不再加入。
    add(actResize, "resize");
    menu->addSeparator();
    add(actDark, "moon");
    add(actSettings, "settings");
    add(actAbout, "info");
    menu->addSeparator();
    add(actQuit, "logout");
    UiStyle::polishMenu(menu);
    return menu;
}

// #16 首版：当前图作为 A，另选一张作为 B，开独立对比窗口。
void MainWindow::openCompareWindow()
{
    QString left = m_currentPath;
    if (left.isEmpty()) {
        left = QFileDialog::getOpenFileName(this, tr("选择左图"));
        if (left.isEmpty())
            return;
    }
    const QString right = QFileDialog::getOpenFileName(
        this, tr("选择右图"), QFileInfo(left).absolutePath(),
        tr("图片 (*.jpg *.jpeg *.png *.bmp *.gif *.webp *.tif *.tiff);;所有文件 (*)"));
    if (right.isEmpty())
        return;

    auto *win = new CompareWindow(nullptr);
    win->setAttribute(Qt::WA_DeleteOnClose);
    win->resize(1280, 820);
    win->show();
    win->loadImages(left, right);
}

QString MainWindow::menuProbeReport()
{
    QMenu *menu = buildHamburgerMenu();
    QStringList lines;
    std::function<void(QMenu *, int)> dump = [&](QMenu *m, int depth) {
        const QString name = m->title().isEmpty() ? QStringLiteral("root") : m->title();
        lines << QStringLiteral("%1%2: hint=%3 qt=%4")
                     .arg(QString(depth * 2, QLatin1Char(' ')), name)
                     .arg(m->sizeHint().width())
                     .arg(m->QMenu::sizeHint().width());
        for (QAction *a : m->actions()) {
            if (QMenu *sub = a->menu())
                dump(sub, depth + 1);
        }
    };
    dump(menu, 0);
    menu->deleteLater();
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

// 三横菜单：完整一级信息架构。每次弹出重建，勾选态全部取真实运行态；
// 顶栏下拉与三横菜单共用同一批 QAction / 槽，不复制业务逻辑。
QMenu *MainWindow::buildHamburgerMenu()
{
    auto *menu = makeHamburgerMenu(this, 232);   // #105：汉堡主菜单 256 → 232

    // —— 文件 ——
    // 打印固定在汉堡菜单**根级**的文件段：三横菜单的显隐不读 config/appmenu/*
    // （与右键菜单独立），所以这里天然不受 group_file 等开关影响；此前它挂在
    // 二级「编辑与转换」里，用户逐行扫顶层菜单完全看不到，视为入口缺失。
    // 与 Ctrl+P 共用同一个 QAction，菜单点击与快捷键行为一致。
    addHamburgerAction(menu, actOpen, "image", "open_image");
    addHamburgerAction(menu, actSaveAs, "save-edit");
    addHamburgerAction(menu, actRename, "pencil");
    addHamburgerAction(menu, actPrint, "printer", "print");
    addHamburgerAction(menu, actPrintPreview, "printer", "print_preview");
    menu->addSeparator();

    // —— 幻灯片播放 › ——
    QMenu *slideshow = buildSlideshowMenu(menu);
    slideshow->setTitle(tr("幻灯片播放"));
    menu->setActionIcon(menu->addMenu(slideshow), "play");

    // —— 书签 › ——
    auto *bookmark = addHamburgerSubmenu(menu, tr("书签"), "bookmark");
    const bool fav = !m_currentPath.isEmpty()
                     && Config::instance().favorites().contains(m_currentPath);
    bookmark->setActionIcon(addCheckableItem(bookmark, fav ? tr("取消当前书签") : tr("添加当前书签"),
                     QStringLiteral("B"), fav, [this]() { onToggleFavorite(); }), "bookmark");
    bookmark->setActionIcon(addMenuItem(bookmark, tr("编辑书签"), QStringLiteral("F3"),
                                       [this]() { onEditBookmarks(); }), "pencil");
    bookmark->addSeparator();
    bookmark->setActionIcon(addMenuItem(bookmark, tr("删除所有书签"), QString(), [this]() {
        Config::instance().settings().setValue(QStringLiteral("favorites"), QStringList());
        refreshLibraryMenus();
        m_toast->showMessage(tr("已删除所有书签"));
    }), "trash");
    bookmark->setActionIcon(addMenuItem(bookmark, tr("书签设置"), QString(),
                                       [this]() { onSettings(); }), "sliders");

    // —— 编辑与转换 › ——
    auto *edit = addHamburgerSubmenu(menu, tr("编辑与转换"), "pencil");
    addHamburgerAction(edit, actResize, "resize");
    edit->addSeparator();
    actNegative->setChecked(m_negative);
    addHamburgerAction(edit, actNegative, "invert", "fx_negative");
    addHamburgerAction(edit, actGamma, "eq", "fx_gamma");
    addHamburgerAction(edit, actFlipV, "flip-v", "fx_flipv");
    addHamburgerAction(edit, actFlipH, "flip-h", "fx_fliph");
    edit->addSeparator();
    edit->setActionIcon(addMenuItem(edit, tr("转换图片 (旋转/裁剪)"), QStringLiteral("Ctrl+T"),
                                   [this]() { onBatchConvert(); }), "imageproc");
    addHamburgerAction(edit, actWallpaper, "monitor", "wallpaper");
    // 打印已提升到汉堡菜单根级文件段（见 buildHamburgerMenu），此处不再重复挂。
    addHamburgerAction(edit, actOpenWithEditor, "image-edit", "open_editor");

    // —— 复制到 › ——
    QMenu *copyto = buildCopytoMenu(menu);
    copyto->setTitle(tr("复制到"));
    menu->setActionIcon(menu->addMenu(copyto), "copy-more");
    menu->addSeparator();

    // —— 浏览与显示 › ——
    auto *view = addHamburgerSubmenu(menu, tr("浏览与显示"), "browse");
    addCheckableItem(view, tr("缩略图"), QString(),
                     m_browser && m_browser->isExpanded(), [this]() { toggleBrowserPanel(); });
    addCheckableItem(view, tr("显示鸟瞰图"), QString(),
                     Config::instance().showMinimap(), [this](bool on) {
        Config::instance().settings().setValue(QStringLiteral("config/view/show_minimap"), on);
        if (m_canvas) {
            m_canvas->setMinimapEnabled(on);
        }
    });
    view->addSeparator();
    addHamburgerAction(view, actPrev, "chev-left", "nav_prev");
    addHamburgerAction(view, actNext, "chev-right", "nav_next");
    {
        auto *aFirst = addMenuItem(view, tr("首张图片"), QStringLiteral("Home"), [this]() { onFirst(); });
        aFirst->setProperty("appmenu.id", QLatin1String("nav_first"));
        auto *aLast = addMenuItem(view, tr("末尾图片"), QStringLiteral("End"), [this]() { onLast(); });
        aLast->setProperty("appmenu.id", QLatin1String("nav_last"));
        auto *aNext10 = addMenuItem(view, tr("向下 10 张"), QStringLiteral("Ctrl+PgDn"),
                                    [this]() { onNext10(); });
        aNext10->setProperty("appmenu.id", QLatin1String("nav_next10"));
        auto *aPrev10 = addMenuItem(view, tr("向上 10 张"), QStringLiteral("Ctrl+PgUp"),
                                   [this]() { onPrev10(); });
        aPrev10->setProperty("appmenu.id", QLatin1String("nav_prev10"));
        auto *aRandBack = addMenuItem(view, tr("随机上一张"), QStringLiteral("Ctrl+Alt+PgDn"),
                                     [this]() { onJumpRandom(true); });
        aRandBack->setProperty("appmenu.id", QLatin1String("nav_rand_back"));
        auto *aRandFwd = addMenuItem(view, tr("随机下一张"), QStringLiteral("Ctrl+Alt+PgUp"),
                                     [this]() { onJumpRandom(false); });
        aRandFwd->setProperty("appmenu.id", QLatin1String("nav_rand_fwd"));
        auto *aNextFolder = addMenuItem(view, tr("下一个文件夹"), QStringLiteral("]"),
                                       [this]() { onNextFolder(); });
        aNextFolder->setProperty("appmenu.id", QLatin1String("nav_folder_next"));
        auto *aPrevFolder = addMenuItem(view, tr("上一个文件夹"), QStringLiteral("["),
                                       [this]() { onPrevFolder(); });
        aPrevFolder->setProperty("appmenu.id", QLatin1String("nav_folder_prev"));
    }
    view->addSeparator();
    addHamburgerAction(view, actPrevFrame, "chev-left");
    addHamburgerAction(view, actNextFrame, "chev-right");
    auto *metaAct = addCheckableItem(view, tr("EXIF 信息"), QStringLiteral("Tab"),
                     m_metadata && m_metadata->isVisible(), [this]() {
        actToggleMeta->setChecked(!(m_metadata && m_metadata->isVisible()));
    });
    metaAct->setProperty("appmenu.id", QLatin1String("image_info"));
    view->setActionIcon(metaAct, "info");
    QAction *layers = addCheckableItem(view, tr("图层"), QString(),
                                       m_layerPanel && m_layerPanel->isVisible(),
                                       [this]() { togglePsdLayers(); });
    layers->setEnabled(m_psdDoc.valid());
    view->setActionIcon(layers, "layers");
    // #16 首版：当前图 + 另选一张，开并排对比窗口（同步缩放/平移）。
    QAction *compare = addMenuItem(view, tr("双图对比…"), QStringLiteral("Ctrl+Shift+D"),
                                   [this]() { openCompareWindow(); });
    view->setActionIcon(compare, "browse");
    // #69：与底栏/右键/底栏「更多」共用同一图标家族（全屏四角、无边框单方框）。
    QAction *viewFullscreen = addMenuItem(view, tr("全屏"), QStringLiteral("F11"),
                                          [this]() { toggleFullscreen(); });
    view->setActionIcon(viewFullscreen, "full-screen-maximize");
    if (m_pictureBorderless || canEnterPictureBorderless()) {
        QAction *viewBorderless = addMenuItem(
            view, m_pictureBorderless ? tr("退出无边框") : tr("无边框模式"),
            QString(), [this]() { togglePictureBorderless(); });
        view->setActionIcon(viewBorderless, "square");
    }
    // 锁定窗口大小：勾选态现读配置。开启后窗口拖边/最大化不再改尺寸，
    // 画布缩放与平移不受影响；与「按图调窗」互斥、全屏优先（见 applyWindowSizeLock）。
    view->setActionIcon(addCheckableItem(view, tr("锁定窗口大小"), QString(),
                                         Config::instance().lockWindowSize(),
                                         [this](bool on) { onToggleWindowSizeLock(on); }),
                        "lock");

    // —— 浏览与显示的参数 › ——
    auto *params = addHamburgerSubmenu(menu, tr("浏览与显示的参数"), "sliders");

    auto *show = addHamburgerSubmenu(params, tr("浏览方式"), "view");
    syncViewModeActions();
    addHamburgerAction(show, actActualSize, "frame", "view_actual");
    addHamburgerAction(show, actFit, "fit-window", "view_fit");
    addHamburgerAction(show, actFitWidth, "fit-width", "view_fitwidth");
    addHamburgerAction(show, actTwoL2R, "book", "view_two_l2r");
    addHamburgerAction(show, actTwoR2L, "book", "view_two_r2l");
    actStretchSmall->setChecked(Config::instance().stretchSmall());
    addHamburgerAction(show, actStretchSmall, "size");

    auto *zoom = addHamburgerSubmenu(params, tr("缩放"), "zoom");
    {
        auto *zIn = addMenuItem(zoom, tr("放大"), QStringLiteral("+"), [this]() { onZoomIn(); });
        zIn->setProperty("appmenu.id", QLatin1String("zoom_in"));
        auto *zOut = addMenuItem(zoom, tr("缩小"), QStringLiteral("−"), [this]() { onZoomOut(); });
        zOut->setProperty("appmenu.id", QLatin1String("zoom_out"));
        auto *z100 = addMenuItem(zoom, tr("100%"), QString(), [this]() { setZoomMode(0); });
        z100->setProperty("appmenu.id", QLatin1String("zoom_100"));
        auto *zIn1 = addMenuItem(zoom, tr("放大 (1%)"), QStringLiteral("Ctrl++"), [this]() {
            if (m_overview && m_overview->isVisible()) return;
            if (!m_currentImage.isNull()) {
                m_canvas->setZoom(m_canvas->zoom() + 0.01);
            }
        });
        zIn1->setProperty("appmenu.id", QLatin1String("zoom_in1"));
        auto *zOut1 = addMenuItem(zoom, tr("缩小 (1%)"), QStringLiteral("Ctrl+−"), [this]() {
            if (m_overview && m_overview->isVisible()) return;
            if (!m_currentImage.isNull()) {
                m_canvas->setZoom(m_canvas->zoom() - 0.01);
            }
        });
        zOut1->setProperty("appmenu.id", QLatin1String("zoom_out1"));
    }
    actZoomLock->setChecked(m_zoomLocked);
    addHamburgerAction(zoom, actZoomLock, "lock", "zoom_lock");

    auto *rot = addHamburgerSubmenu(params, tr("旋转"), "rotate");
    {
        auto *rNone = addCheckableItem(rot, tr("不旋转"), QStringLiteral("Alt+Up"),
                         m_netRotation == 0 && !m_flipH && !m_flipV, [this]() { resetGeometry(); });
        rNone->setProperty("appmenu.id", QLatin1String("rot_none"));
    }
    addHamburgerAction(rot, actRotateLeft, "rotate", "rot_left");
    addHamburgerAction(rot, actRotateRight, "rotate-cw", "rot_right");
    {
        auto *r180 = addMenuItem(rot, tr("旋转 180°"), QStringLiteral("Alt+Down"),
                                [this]() { rotateImage(180); });
        r180->setProperty("appmenu.id", QLatin1String("rot_180"));
    }

    auto *sort = addHamburgerSubmenu(params, tr("排序方式"), "sort");
    const int sortMode = Config::instance().sortMode();
    actSortName->setChecked(sortMode == 0);
    actSortTime->setChecked(sortMode == 1);
    actSortSize->setChecked(sortMode == 2);
    actSortType->setChecked(sortMode == 3);
    actSortDesc->setChecked(Config::instance().sortDescending());
    addHamburgerAction(sort, actSortName, "text", "sort_name");
    addHamburgerAction(sort, actSortTime, "clock", "sort_time");
    addHamburgerAction(sort, actSortSize, "size", "sort_size");
    addHamburgerAction(sort, actSortType, "tag", "sort_type");
    sort->addSeparator();
    addHamburgerAction(sort, actSortDesc, "sort-desc", "sort_desc");

    auto *fx = addHamburgerSubmenu(params, tr("显示效果"), "transition");
    addHamburgerAction(fx, actEffectNone, "minus", "fx_none");
    addHamburgerAction(fx, actEffectSoften, "transition", "fx_soften");
    addHamburgerAction(fx, actEffectSharpen, "sparkle", "fx_sharpen");

    auto *interp = addHamburgerSubmenu(params, tr("插值算法"), "interp");
    actInterpFast->setChecked(m_interpMode == 0);
    actInterpSmooth->setChecked(m_interpMode == 1);
    actInterpLanczos->setChecked(m_interpMode == 2);
    addHamburgerAction(interp, actInterpFast, "interp", "interp_bilinear");
    addHamburgerAction(interp, actInterpSmooth, "interp", "interp_bicubic");
    addHamburgerAction(interp, actInterpLanczos, "interp", "interp_lanczos");

    // HDR 色调映射入口已移除（批次 1）：开关只对部分高位深图生效却提示
    // 「HDR 已开启」，与实际不符；Config::hdrTonemap() 恒 false，旧配置不激活。
    menu->addSeparator();

    // —— 窗口与应用 ——
    syncThemeActions();
    addHamburgerAction(menu, actDark, "moon");
    // 锁定态与解锁态用两个语义 id（lock / lock-open）：菜单每开一次重建，读到的
    // 就是当下的状态，避免两行都画成闭合锁、分不出哪个已经锁着。
    menu->setActionIcon(addCheckableItem(menu, tr("保持顶部工具栏显示"), QString(), m_topLocked,
                                       [this]() { toggleTopLock(); }),
                        m_topLocked ? "lock" : "lock-open");
    menu->setActionIcon(addCheckableItem(menu, tr("保持底部控制栏显示"), QString(), m_dockLocked,
                                       [this]() { toggleDockLock(); }),
                        m_dockLocked ? "lock" : "lock-open");
    actAlwaysOnTop->setChecked(actualTopmost());
    addHamburgerAction(menu, actAlwaysOnTop, "pin", "always_on_top");
    menu->addSeparator();
    addHamburgerAction(menu, actSettings, "sliders", "settings");
    addHamburgerAction(menu, actAbout, "info", "about");
    menu->addSeparator();

    // 退出(Q)：汉堡菜单底部唯一的应用级收尾项；删除文件不在汉堡菜单暴露，
    // 仍走查看器右键菜单 / 快捷图标 / Del 键三处既有入口。
    addHamburgerAction(menu, actQuit, "logout", "quit");

    return menu;
}

QMenu *MainWindow::buildContextMenu()
{
    // 右键菜单「全量配置修订」（派单 2026-11-14）：打开与定位 / 常用动作 /
    // 浏览与显示·图像处理·文件操作（收纳分组）/ 危险操作 / 应用。
    // 可见性唯一来源 config/appmenu/*（目录与默认表见 MenuCatalog.h）：
    // 父关→整组省略、空组→不出现父入口、分隔线只落在相邻非空段之间。
    // 既有 QAction 的勾选态/快捷键/禁用条件/真实行为全部保留；显示标签与图标
    // 通过 CtxMenu 动态属性挂上去，不改动作本体文字，同一动作挂在顶栏其他
    // 菜单不受本次视觉重构影响。每次弹菜单现读配置（下一次打开即生效）。
    const Config &cfg = Config::instance();
    const bool hasImage = !m_currentImage.isNull() || previewPixelsPending();

    auto *menu = new CtxMenu(this);
    menu->setMinWidth(256);

    bool pendingSep = false;
    auto beforeItem = [menu, &pendingSep]() {
        if (pendingSep && !menu->actions().isEmpty()) {
            menu->addSeparator();
        }
        pendingSep = false;
    };

    // —— 组装助手 ——
    // 显示属性只写动态属性；label/shortcut 传空串 = 沿用动作自身文字/键位。
    auto decorate = [](QAction *a, const char *iconId, const QString &label,
                       const QString &shortcut, bool radio, bool danger) {
        a->setProperty(CtxMenu::kIconProp, QLatin1String(iconId));
        if (!label.isEmpty()) {
            a->setProperty(CtxMenu::kLabelProp, label);
        }
        if (!shortcut.isEmpty()) {
            a->setProperty(CtxMenu::kShortcutProp, shortcut);
        }
        if (radio) {
            a->setProperty(CtxMenu::kRadioProp, true);
        }
        if (danger) {
            a->setProperty(CtxMenu::kDangerProp, true);
        }
    };
    // 展示型命令行（行为仍挂既有槽；真实键位留在原 QAction 上，这里只展示）
    auto cmd = [decorate](QMenu *m, const char *iconId, const QString &label,
                          const QString &shortcut, const std::function<void()> &fn,
                          bool danger) -> QAction * {
        QAction *a = m->addAction(QString());
        QObject::connect(a, &QAction::triggered, a, [fn]() { fn(); });
        decorate(a, iconId, label, shortcut, false, danger);
        return a;
    };
    auto cmdId = [&cmd](QMenu *m, const char *id, const QString &shortcut,
                        const std::function<void()> &fn) {
        const AppMenu::Node *n = AppMenu::find(QLatin1String(id));
        QAction *a = cmd(m, n->icon, AppMenu::label(QLatin1String(id)), shortcut, fn, false);
        a->setProperty(CtxMenu::kIdProp, QLatin1String(id));
        return a;
    };
    // 子菜单：先填充，非空才挂进父级（空组整个入口省略，规格 §可见性）
    auto newSub = [this, menu]() -> StyledMenu * {
        auto *m = new StyledMenu(menu);
        m->setMinWidth(220);   // #105：右键子菜单 238 → 220
        return m;
    };
    // 复用既有动作（勾选/禁用/键位真实）；radio = 单选点标记；id = 探针按 id 寻址
    auto reuse = [decorate](QMenu *m, QAction *a, const char *iconId, const QString &label,
                            const QString &shortcut, bool radio,
                            const char *id) -> QAction * {
        m->addAction(a);
        decorate(a, iconId, label, shortcut, radio, false);
        if (id) {
            a->setProperty(CtxMenu::kIdProp, QLatin1String(id));
        }
        return a;
    };

    auto vis = [&cfg](const char *id) { return cfg.appMenuVisible(QLatin1String(id)); };

    // —— 顶部快捷区（#70 2026-12-04；#88 2026-12-07 支持自定义，最多 5 项）——
    // 顺序与内容来自 config/appmenu/quick_actions（缺键 = 出厂五项：打开 / 复制 /
    // 重命名 / 删除 / 设置，见 AppMenu::defaultQuickActions）。每格是独立 QAction
    // （不与正文共用实例），逐项保留既有行为：hasImage 禁用、cfg.contextCopy()
    // 双门槛、actualTopmost() 勾选态、delete_file 的危险色。
    // 不再按固定顺序写死：quickIds 记录**本次实际渲染**的 id，正文一律用
    // AppMenu::bodyHiddenByQuick 去重 —— 进了快捷区就从正文隐藏，从快捷区移出后
    // 自动回退正文原位（settings 与 always_on_top 同样按这条规则走）。
    QStringList quickIds;
    QList<QAction *> quick;
    auto addQuick = [&](const QString &id) -> QAction * {
        const AppMenu::Node *node = AppMenu::find(id);
        if (!node) {
            return nullptr;   // 目录外的 id 不进快捷格（normalize 已挡过一次）
        }
        const QString label = AppMenu::label(id);
        QAction *a = new QAction(menu);
        a->setText(label);
        decorate(a, node->icon, label, AppMenu::shortcut(id), false,
                 id == QLatin1String("delete_file"));
        a->setProperty(CtxMenu::kQuickLabelProp, AppMenu::quickLabel(id));
        a->setProperty(CtxMenu::kIdProp, id);
        // 真实行为逐项接既有槽；不再另写一套执行逻辑。
        if (id == QLatin1String("open_image")) {
            QObject::connect(a, &QAction::triggered, a, [this]() { onOpen(); });
        } else if (id == QLatin1String("copy_clipboard")) {
            QObject::connect(a, &QAction::triggered, a,
                             [this]() { onCopyToClipboard(); });
            a->setEnabled(hasImage);
        } else if (id == QLatin1String("rename_file")) {
            QObject::connect(a, &QAction::triggered, a, [this]() { onRename(); });
            a->setEnabled(hasImage);
        } else if (id == QLatin1String("delete_file")) {
            QObject::connect(a, &QAction::triggered, a, [this]() { onDeleteFile(); });
            a->setEnabled(hasImage);
        } else if (id == QLatin1String("settings")) {
            QObject::connect(a, &QAction::triggered, a, [this]() { onSettings(); });
        } else if (id == QLatin1String("always_on_top")) {
            // 复用 toggleAlwaysOnTop 的真实槽与禁区语义；勾选态每次弹菜单都从
            // 原生置顶带重取（与正文同一个真值来源）。
            QObject::connect(a, &QAction::triggered, a,
                             [this]() { toggleAlwaysOnTop(); });
            a->setCheckable(true);
            a->setChecked(actualTopmost());
        } else if (id == QLatin1String("image_info")) {
            // 勾选态 = 信息面板真实可见性；触发走既有 actToggleMeta 反向开关。
            a->setCheckable(true);
            a->setChecked(m_metadata->isVisible());
            a->setEnabled(hasImage);
            QObject::connect(a, &QAction::triggered, this, [this]() {
                actToggleMeta->setChecked(!m_metadata->isVisible());
            });
        } else if (id == QLatin1String("locate_file")) {
            QObject::connect(a, &QAction::triggered, a, [this]() { onLocateFile(); });
        } else if (id == QLatin1String("copy_path")) {
            QObject::connect(a, &QAction::triggered, a,
                             [this]() { onCopyImagePath(); });
            a->setEnabled(hasImage);
        } else if (id == QLatin1String("copy_file")) {
            QObject::connect(a, &QAction::triggered, a,
                             [this]() { onCopyImageFile(); });
            a->setEnabled(hasImage);
        } else if (id == QLatin1String("rot_left")) {
            QObject::connect(a, &QAction::triggered, a, [this]() { onRotateLeft(); });
        } else if (id == QLatin1String("rot_right")) {
            QObject::connect(a, &QAction::triggered, a, [this]() { onRotateRight(); });
        } else if (id == QLatin1String("view_actual")) {
            syncViewModeActions();
            a->setCheckable(true);
            a->setChecked(actActualSize->isChecked());
            QObject::connect(a, &QAction::triggered, a,
                             [this]() { actActualSize->trigger(); });
        } else if (id == QLatin1String("view_fit")) {
            syncViewModeActions();
            a->setCheckable(true);
            a->setChecked(actFit->isChecked());
            QObject::connect(a, &QAction::triggered, a,
                             [this]() { actFit->trigger(); });
        } else if (id == QLatin1String("print")) {
            QObject::connect(a, &QAction::triggered, a,
                             [this]() { actPrint->trigger(); });
        } else if (id == QLatin1String("wallpaper")) {
            QObject::connect(a, &QAction::triggered, a,
                             [this]() { actWallpaper->trigger(); });
        } else {
            delete a;   // 目录外的意外 id：不制造无行为的空格子
            return nullptr;
        }
        quickIds << id;
        quick.append(a);
        return a;
    };

    for (const QString &id : cfg.appMenuQuickActions()) {
        if (quick.size() >= AppMenu::kMaxQuickActions) {
            break;
        }
        // 大纲里被关掉的命令不进快捷格（与正文同一套生效可见性；子菜单入口
        // 的 Parent 开关不拦快捷格，见 Config::appMenuQuickVisible）；
        // 剪贴板入口还受既有的 cfg.contextCopy() 开关双重约束。
        if (!cfg.appMenuQuickVisible(id)) {
            continue;
        }
        if (id == QLatin1String("copy_clipboard") && !cfg.contextCopy()) {
            continue;
        }
        addQuick(id);
    }

    // —— 打开与定位 ——
    // 根组 group_open 关掉时整段不出现；只有确实要加行时才落分隔线，
    // 否则空段会留下两条相邻分隔（开关层级修订后根组可整体关闭，必须防）。
    const bool bodyOpen = vis("open_image")
                          && !AppMenu::bodyHiddenByQuick(quickIds, QLatin1String("open_image"));
    const bool bodyLocate = vis("locate_file")
                            && !AppMenu::bodyHiddenByQuick(quickIds, QLatin1String("locate_file"));
    if (bodyOpen || vis("select_image") || bodyLocate) {
        beforeItem();
    }
    if (bodyOpen) {
        cmdId(menu, "open_image", QStringLiteral("F2"), [this]() { onOpen(); });
    }
    if (vis("select_image")) {
        cmdId(menu, "select_image", QStringLiteral("Enter"), [this]() { onPageSelect(); });
    }
    if (bodyLocate) {
        cmdId(menu, "locate_file", QStringLiteral("Ctrl+Enter"), [this]() {
            onLocateFile();
        });
    }
    pendingSep = true;

    // —— 常用动作 ——
    // 每一项都在这里按 quickIds 去重（#88）：进了快捷区就从正文隐藏，移出后
    // 自动回退本段原位；分隔线只由「本段是否还有可见行」决定，不留空段。
    const bool bodyInfo = vis("image_info")
                          && !AppMenu::bodyHiddenByQuick(quickIds, QLatin1String("image_info"));
    const bool bodyCopy = vis("copy_clipboard") && cfg.contextCopy()
                          && !AppMenu::bodyHiddenByQuick(quickIds,
                                                         QLatin1String("copy_clipboard"));
    const bool bodyRename = vis("rename_file")
                            && !AppMenu::bodyHiddenByQuick(quickIds,
                                                           QLatin1String("rename_file"));
    const bool bodyCopyPath = vis("copy_path")
                              && !AppMenu::bodyHiddenByQuick(quickIds,
                                                             QLatin1String("copy_path"));
    const bool bodyCopyFile = vis("copy_file")
                              && !AppMenu::bodyHiddenByQuick(quickIds,
                                                             QLatin1String("copy_file"));
    // 「置顶」已进快捷区时正文不再重复；用户在大纲里关掉它时，快捷区与正文
    // 也都不出现（bodyAlwaysOnTop 同时吸掉它所在的分隔线）。
    const bool bodyAlwaysOnTop = vis("always_on_top")
                                 && !AppMenu::bodyHiddenByQuick(quickIds,
                                                                QLatin1String("always_on_top"));
    if (bodyInfo || bodyCopy || bodyRename || bodyAlwaysOnTop
        || vis("copy_exif") || bodyCopyPath || vis("copy_visible") || bodyCopyFile) {
        beforeItem();
    }
    if (bodyInfo) {
        // 无图禁用（设计 06-无图禁用）；勾选态 = 信息面板真实可见性
        QAction *a = menu->addAction(QString());
        a->setCheckable(true);
        a->setChecked(m_metadata->isVisible());
        a->setEnabled(hasImage);
        QObject::connect(a, &QAction::triggered, this, [this]() {
            actToggleMeta->setChecked(!m_metadata->isVisible());
        });
        decorate(a, "info", AppMenu::label(QLatin1String("image_info")),
                 QStringLiteral("Tab"), false, false);
        a->setProperty(CtxMenu::kIdProp, QLatin1String("image_info"));
    }
    if (bodyCopy) {
        // 双重门槛：本页开关 + 已有剪贴板入口设置（规格：同时作用于快捷区与文字项）
        menu->addAction(actCopyToClipboard);
        decorate(actCopyToClipboard, "copy", QString(), QStringLiteral("Ctrl+C"), false, false);
        actCopyToClipboard->setEnabled(hasImage);
        actCopyToClipboard->setProperty(CtxMenu::kIdProp, QLatin1String("copy_clipboard"));
    }
    // 复制四变体：四个独立开关，各自复用动作本体的槽（真实键位仍在 QAction 上）
    if (vis("copy_exif")) {
        QAction *a = cmdId(menu, "copy_exif", QStringLiteral("Ctrl+Shift+C"),
                           [this]() { onCopyExif(); });
        a->setEnabled(hasImage);
    }
    if (bodyCopyPath) {
        QAction *a = cmdId(menu, "copy_path", QStringLiteral("Ctrl+Alt+Shift+C"),
                           [this]() { onCopyImagePath(); });
        a->setEnabled(hasImage);
    }
    if (vis("copy_visible")) {
        QAction *a = cmdId(menu, "copy_visible", QStringLiteral("Ctrl+Alt+C"),
                           [this]() { onCopyVisibleImage(); });
        a->setEnabled(hasImage);
    }
    if (bodyCopyFile) {
        QAction *a = cmdId(menu, "copy_file", QStringLiteral("Alt+C"),
                           [this]() { onCopyImageFile(); });
        a->setEnabled(hasImage);
    }
    if (bodyRename) {
        // 从快捷区移出后回退到「常用动作」原位（#88 起重命名在目录内有正文位置）；
        // 无图禁用，真实行为仍走 onRename 的既有规则（含扩展名/只改名）。
        QAction *a = cmdId(menu, "rename_file", AppMenu::shortcut(QLatin1String("rename_file")),
                           [this]() { onRename(); });
        a->setEnabled(hasImage);
    }
    if (m_pictureBorderless || canEnterPictureBorderless()) {
        beforeItem();
        cmd(menu, "square", m_pictureBorderless ? tr("退出无边框") : tr("无边框模式"),
            QString(), [this]() { togglePictureBorderless(); }, false);
    }
    if (bodyAlwaysOnTop) {
        beforeItem();
        // 勾选态每次弹菜单都从原生置顶带重取，不在别处缓存
        actAlwaysOnTop->setChecked(actualTopmost());
        menu->addAction(actAlwaysOnTop);
        decorate(actAlwaysOnTop, "pin", QString(), QStringLiteral("Ctrl+A"), false, false);
        actAlwaysOnTop->setProperty(CtxMenu::kIdProp, QLatin1String("always_on_top"));
    }
    pendingSep = true;

    // —— 浏览与显示 · 图像处理 · 文件操作（菜单层级扁平化 2026-11-16）——
    // 规格《菜单层级扁平化规格》：正式菜单最多两级。以下父入口直接提升到
    // 一级（排序方式/浏览方式/浏览导航/缩放工具/插值算法/图片效果/图像旋转/
    // 过渡效果），具体命令作二级；不再出现「浏览与显示 → 排序方式 → 按名称」
    // 三级链。「复制更多」「打开方式」收纳层取消，「复制到图片文件夹」「用图像
    // 编辑器打开」直接在文件操作二级直达。文件操作四命令（壁纸/复制/编辑/打印）
    // 在一个一级入口的二级直接执行。
    // 三个外层收纳分组（group_browse/group_image/group_file）只在设置大纲里
    // 作层级收纳，不再在实际菜单产生容器；其总开关仍统管所属各一级入口的整段。
    auto attachDirect = [menu](StyledMenu *sub, const char *id) {
        if (sub->actions().isEmpty()) {
            sub->deleteLater();
            return;
        }
        QAction *ma = menu->addMenu(sub);
        const AppMenu::Node *n = AppMenu::find(QLatin1String(id));
        ma->setText(AppMenu::label(QLatin1String(id)));
        if (n) {
            ma->setProperty(CtxMenu::kIconProp, QLatin1String(n->icon));
        }
        ma->setProperty("appmenu.id", QLatin1String(id));
        // 查看器右键菜单的二级菜单要真圆角（去外描边后不能靠描边勾边），
        // 故传 rounded=true；左侧汉堡菜单的同名函数调用保持默认不透明。
        UiStyle::polishSubmenu(sub, /*rounded=*/true);
    };

    // —— 浏览相关段（一级：浏览导航 / 排序方式 / 浏览方式 / 缩放工具，二级直达）——
    if (vis("parent_nav") || vis("parent_sort") || vis("parent_view") || vis("parent_zoom")) {
        beforeItem();
    }
    if (vis("parent_nav")) {
        auto *nav = newSub();
        reuse(nav, actNext, "chev-right", AppMenu::label(QLatin1String("nav_next")),
              QStringLiteral("→"), false, "nav_next");
        reuse(nav, actPrev, "chev-left", AppMenu::label(QLatin1String("nav_prev")),
              QStringLiteral("←"), false, "nav_prev");
        reuse(nav, actFirst, "chev-left", AppMenu::label(QLatin1String("nav_first")),
              QStringLiteral("Home"), false, "nav_first");
        reuse(nav, actLast, "chev-right", AppMenu::label(QLatin1String("nav_last")),
              QStringLiteral("End"), false, "nav_last");
        reuse(nav, actNext10, "chev-right", AppMenu::label(QLatin1String("nav_next10")),
              QStringLiteral("Ctrl+PageDown"), false, "nav_next10");
        reuse(nav, actPrev10, "chev-left", AppMenu::label(QLatin1String("nav_prev10")),
              QStringLiteral("Ctrl+PageUp"), false, "nav_prev10");
        cmdId(nav, "nav_rand_back", QStringLiteral("Ctrl+Alt+PageDown"),
              [this]() { onJumpRandom(true); });
        cmdId(nav, "nav_rand_fwd", QStringLiteral("Ctrl+Alt+PageUp"),
              [this]() { onJumpRandom(false); });
        reuse(nav, actNextFolder, "folder-next", AppMenu::label(QLatin1String("nav_folder_next")),
              QStringLiteral("]"), false, "nav_folder_next");
        reuse(nav, actPrevFolder, "folder-prev", AppMenu::label(QLatin1String("nav_folder_prev")),
              QStringLiteral("["), false, "nav_folder_prev");
        attachDirect(nav, "parent_nav");
    }
    if (vis("parent_sort")) {
        auto *sort = newSub();
        const int sortMode = cfg.sortMode();
        actSortName->setChecked(sortMode == 0);
        actSortTime->setChecked(sortMode == 1);
        actSortSize->setChecked(sortMode == 2);
        actSortType->setChecked(sortMode == 3);
        reuse(sort, actSortName, "text", AppMenu::label(QLatin1String("sort_name")),
              QString(), true, "sort_name");
        reuse(sort, actSortTime, "clock", AppMenu::label(QLatin1String("sort_time")),
              QString(), true, "sort_time");
        reuse(sort, actSortSize, "size", AppMenu::label(QLatin1String("sort_size")),
              QString(), true, "sort_size");
        reuse(sort, actSortType, "tag", AppMenu::label(QLatin1String("sort_type")),
              QString(), true, "sort_type");
        actSortDesc->setChecked(cfg.sortDescending());
        reuse(sort, actSortDesc, "sort-desc", AppMenu::label(QLatin1String("sort_desc")),
              QString(), false, "sort_desc");
        attachDirect(sort, "parent_sort");
    }
    if (vis("parent_view")) {
        auto *show = newSub();
        syncViewModeActions();
        // 「实际大小 / 适合窗口」若已进顶部快捷区，二级菜单里不再重复同一 id
        // （#88：候选池里的每一项都要在正文有去重回退位）。
        if (!AppMenu::bodyHiddenByQuick(quickIds, QLatin1String("view_actual"))) {
            reuse(show, actActualSize, "frame", AppMenu::label(QLatin1String("view_actual")),
                  QString(), true, "view_actual");
        }
        if (!AppMenu::bodyHiddenByQuick(quickIds, QLatin1String("view_fit"))) {
            reuse(show, actFit, "fit-window", AppMenu::label(QLatin1String("view_fit")),
                  QString(), true, "view_fit");
        }
        reuse(show, actFitWidth, "fit-width", AppMenu::label(QLatin1String("view_fitwidth")),
              QString(), true, "view_fitwidth");
        reuse(show, actTwoL2R, "book", AppMenu::label(QLatin1String("view_two_l2r")),
              QString(), false, "view_two_l2r");
        reuse(show, actTwoR2L, "book", AppMenu::label(QLatin1String("view_two_r2l")),
              QString(), false, "view_two_r2l");
        // 360° 全景入口（2026-11-28 起常驻）：不再按识别结果决定显隐，普通图也给
        // 入口；开关收进 MenuCatalog（view_pano），可在「设置 → 查看器右键菜单」
        // 关闭。已识别球形图仍走真实初始视角，未识别图按默认视角强制打开。
        if (vis("view_pano")) {
            cmdId(show, "view_pano", QString(), [this]() { onOpenPano(); });
        }
        // 实况照片（B1 / Issue #12）：条件项——当前图确实是实况图才出现。
        // 「播放/逐帧选存」拉起可选组件（未装则引导到设置页），「导出动态视频」
        // 是主程序内的纯字节拷贝，不装组件也能用。
        const bool liveNow = m_live.valid()
                             && (m_livePath == m_displayedPath
                                 || m_livePath == m_currentPath);
        if (liveNow && vis("view_live_play")) {
            cmdId(show, "view_live_play", QString(), [this]() { onOpenLive(); });
        }
        if (liveNow && vis("view_live_export")) {
            cmdId(show, "view_live_export", QString(), [this]() { onExportLiveVideo(); });
        }
        attachDirect(show, "parent_view");
    }
    if (vis("parent_zoom")) {
        auto *zoom = newSub();
        cmdId(zoom, "zoom_in", QStringLiteral("+"), [this]() { onZoomIn(); });
        cmdId(zoom, "zoom_out", QStringLiteral("−"), [this]() { onZoomOut(); });
        actZoomLock->setChecked(m_zoomLocked);
        reuse(zoom, actZoomLock, "lock", AppMenu::label(QLatin1String("zoom_lock")),
              QStringLiteral("Ctrl+K"), false, "zoom_lock");
        cmdId(zoom, "zoom_100", QString(), [this]() { setZoomMode(0); });
        cmdId(zoom, "zoom_in1", QStringLiteral("Ctrl++"), [this]() {
            if (m_overview && m_overview->isVisible()) return;
            if (!m_currentImage.isNull()) {
                m_canvas->setZoom(m_canvas->zoom() + 0.01);
            }
        });
        cmdId(zoom, "zoom_out1", QStringLiteral("Ctrl+−"), [this]() {
            if (m_overview && m_overview->isVisible()) return;
            if (!m_currentImage.isNull()) {
                m_canvas->setZoom(m_canvas->zoom() - 0.01);
            }
        });
        attachDirect(zoom, "parent_zoom");
    }
    // —— 分组显示（RAW+JPG，派单 2026-11-18）——
    // 一级入口「分组显示」下两个勾选项：总开关 + 「显示原始数据」子选项。
    // 勾选态每次弹菜单现读配置；总开关关掉时子选项灰显（避免无意义的切换）。
    if (vis("parent_group")) {
        auto *group = newSub();
        QAction *aGroup = group->addAction(QString());
        aGroup->setCheckable(true);
        aGroup->setChecked(cfg.groupRawJpg());
        QObject::connect(aGroup, &QAction::toggled, this,
                         [this](bool on) { onToggleGroupRawJpg(on); });
        decorate(aGroup, "images", AppMenu::label(QLatin1String("group_raw_jpg")),
                 QString(), false, false);
        aGroup->setProperty(CtxMenu::kIdProp, QLatin1String("group_raw_jpg"));

        QAction *aRaw = group->addAction(QString());
        aRaw->setCheckable(true);
        aRaw->setChecked(cfg.groupShowRaw());
        aRaw->setEnabled(cfg.groupRawJpg());
        QObject::connect(aRaw, &QAction::triggered, this,
                         [this](bool on) { onToggleGroupShowRaw(on); });
        decorate(aRaw, "image", AppMenu::label(QLatin1String("group_show_raw")),
                 QString(), false, false);
        aRaw->setProperty(CtxMenu::kIdProp, QLatin1String("group_show_raw"));
        attachDirect(group, "parent_group");
    }

    // —— 图像处理相关段（一级：插值算法 / 图片效果 / 图像旋转 / 过渡效果）——
    if (vis("parent_interp") || vis("parent_fx") || vis("parent_rotate")
        || vis("parent_transition")) {
        beforeItem();
    }
    if (vis("parent_interp")) {
        auto *interp = newSub();
        actInterpFast->setChecked(m_interpMode == 0);
        actInterpSmooth->setChecked(m_interpMode == 1);
        actInterpLanczos->setChecked(m_interpMode == 2);
        reuse(interp, actInterpFast, "interp", QString(), QString(), true, "interp_bilinear");
        reuse(interp, actInterpSmooth, "interp", QString(), QString(), true, "interp_bicubic");
        reuse(interp, actInterpLanczos, "interp", QString(), QString(), true, "interp_lanczos");
        attachDirect(interp, "parent_interp");
    }
    if (vis("parent_fx")) {
        auto *fx = newSub();
        actNegative->setChecked(m_negative);
        reuse(fx, actNegative, "invert", QString(), QStringLiteral("Ctrl+I"), false, "fx_negative");
        cmdId(fx, "fx_gamma", QStringLiteral("Ctrl+G"), [this]() { onGamma(); });
        reuse(fx, actFlipV, "flip-v", QString(), QStringLiteral("Ctrl+F"), false, "fx_flipv");
        reuse(fx, actFlipH, "flip-h", QString(), QStringLiteral("Ctrl+M"), false, "fx_fliph");
        attachDirect(fx, "parent_fx");
    }
    if (vis("parent_rotate")) {
        auto *rot = newSub();
        QAction *aNone = rot->addAction(QString());
        aNone->setCheckable(true);
        aNone->setChecked(m_netRotation == 0 && !m_flipH && !m_flipV);
        QObject::connect(aNone, &QAction::triggered, this, [this]() { resetGeometry(); });
        decorate(aNone, "image", AppMenu::label(QLatin1String("rot_none")),
                 QStringLiteral("Alt+Up"), false, false);
        aNone->setProperty(CtxMenu::kIdProp, QLatin1String("rot_none"));
        // 已进顶部快捷区的旋转命令，正文子菜单不再重复同一 id（#88：快捷区与正文
        // 只留一个入口；移出快捷区后这里自动恢复）。
        if (!AppMenu::bodyHiddenByQuick(quickIds, QLatin1String("rot_left"))) {
            cmdId(rot, "rot_left", QStringLiteral("Alt+Left"), [this]() { onRotateLeft(); });
        }
        if (!AppMenu::bodyHiddenByQuick(quickIds, QLatin1String("rot_right"))) {
            cmdId(rot, "rot_right", QStringLiteral("Alt+Right"), [this]() { onRotateRight(); });
        }
        cmdId(rot, "rot_180", QStringLiteral("Alt+Down"), [this]() { rotateImage(180); });
        attachDirect(rot, "parent_rotate");
    }
    if (vis("parent_transition")) {
        auto *trans = newSub();
        // U/I/S 沿用现有处理动作（无/减淡/减淡＋锐化）；映射与翻页动画是
        // 两条独立路径，见派单规则 6 的映射回报。
        reuse(trans, actEffectNone, "minus", QString(), QStringLiteral("U"), true, "fx_none");
        reuse(trans, actEffectSoften, "transition", QString(), QStringLiteral("I"), true, "fx_soften");
        reuse(trans, actEffectSharpen, "sparkle", QString(), QStringLiteral("S"), true, "fx_sharpen");
        attachDirect(trans, "parent_transition");
    }

    // —— 文件操作段（扁平化 · 方案 B：一个「文件操作」入口，四命令二级直达）——
    // 壁纸 / 打印若已进顶部快捷区，二级菜单不再重复同一 id（#88）。
    const bool bodyWallpaper = vis("wallpaper")
                               && !AppMenu::bodyHiddenByQuick(quickIds,
                                                              QLatin1String("wallpaper"));
    const bool bodyPrint = vis("print")
                           && !AppMenu::bodyHiddenByQuick(quickIds, QLatin1String("print"));
    const bool hasFileCmds = vis("parent_copymore") || vis("parent_openwith")
        || bodyWallpaper || bodyPrint;
    if (hasFileCmds && vis("group_file")) {
        beforeItem();
        auto *file = newSub();
        // 固定行（无开关，随分组显隐）——设为桌面壁纸、打印
        if (bodyWallpaper) {
            file->addAction(actWallpaper);
            decorate(actWallpaper, "monitor", QString(), QString(), false, false);
            actWallpaper->setProperty(CtxMenu::kIdProp, QLatin1String("wallpaper"));
        }
        if (vis("parent_copymore")) {
            reuse(file, actCopyToFolder, "folder-copy",
                  AppMenu::label(QLatin1String("copy_folder")), QString(), false, "copy_folder");
        }
        if (vis("parent_openwith")) {
            reuse(file, actOpenWithEditor, "image-edit", QString(), QStringLiteral("Ctrl+E"), false,
                  "open_editor");
        }
        if (bodyPrint) {
            file->addAction(actPrint);
            decorate(actPrint, "printer", AppMenu::label(QLatin1String("print")),
                     QString(), false, false);
            actPrint->setProperty(CtxMenu::kIdProp, QLatin1String("print"));
        }
        file->addAction(actPrintPreview);
        decorate(actPrintPreview, "printer", AppMenu::label(QLatin1String("print_preview")),
                 QString(), false, false);
        actPrintPreview->setProperty(CtxMenu::kIdProp, QLatin1String("print_preview"));
        attachDirect(file, "group_file");
    }
    pendingSep = true;

    // —— 危险操作（根组总开关控制「删除」行与顶部快捷区删除按钮）——
    // 删除已在快捷区渲染时，正文不再重复；group_danger 的开关仍决定两者是否可用。
    const bool bodyDelete = vis("delete_file")
                            && !AppMenu::bodyHiddenByQuick(quickIds,
                                                           QLatin1String("delete_file"));
    if (bodyDelete) {
        beforeItem();
        // 无图禁用（设计 06）；危险行样式（图标危险色、悬停低饱和危险底），
        // 删除确认仍走 onDeleteFile 的既有规则。
        menu->addAction(actDelete);
        decorate(actDelete, "trash", QString(), QStringLiteral("Del"), false, true);
        actDelete->setEnabled(hasImage);
        actDelete->setProperty(CtxMenu::kIdProp, QLatin1String("delete_file"));
    }
    pendingSep = true;

    // —— 应用（根组总开关控制整段；设置… 组内固定显示，锁标记说明固定入口）——
    // 「设置…」进快捷区时正文不重复；settings 是 critical 入口，appMenuVisible
    // 恒为 true，因此「快捷区里有 / 正文原位有」必居其一，恢复路径永不丢失。
    const bool bodySettings = vis("settings")
                              && !AppMenu::bodyHiddenByQuick(quickIds,
                                                             QLatin1String("settings"));
    const bool bodyApp = bodySettings || vis("about") || vis("close_window") || vis("quit");
    if (bodyApp) {
        beforeItem();
        if (bodySettings) {
            QAction *settingsItem = cmdId(menu, "settings", QStringLiteral("F5"),
                                          [this]() { onSettings(); });
            settingsItem->setProperty(CtxMenu::kLockProp, true);
        }
        if (vis("about")) {
            menu->addAction(actAbout);
            decorate(actAbout, "info", QString(), QStringLiteral("F1"), false, false);
            actAbout->setProperty(CtxMenu::kIdProp, QLatin1String("about"));
        }
        if (vis("close_window")) {
            cmdId(menu, "close_window", QStringLiteral("F4"), [this]() {
                // #85：不能在 menu->exec() 的嵌套事件循环里同步 close()——菜单尚未
                // 退出时关主窗口，QMenu 的收尾（deleteLater / 焦点归还）会和窗口
                // 销毁抢顺序。推迟到事件循环下一拍，等 exec() 自然返回再关。
                QTimer::singleShot(0, this, &QWidget::close);
            });
        }
        if (vis("quit")) {
            cmdId(menu, "quit", QStringLiteral("X"), [this]() {
                // 同上：退出与「关闭窗口」同走 close()（由 closeEvent 询问未保存草稿）。
                QTimer::singleShot(0, this, &QWidget::close);
            });
        }
    }

    // 快捷区在上文按 config/appmenu/quick_actions 的顺序组装完毕（独立 QAction，
    // 最多 5 项，全被大纲关掉/清空时 setQuickActions 收到空列表：整行与下方
    // 分隔一并省略，菜单回到纯正文）。
    menu->setQuickActions(quick);

    UiStyle::polishMenu(menu);
    return menu;
}

namespace {
// 应用内右键菜单「是否有可显示项」（派单 2026-11-20 Q6）：递归跳过分隔线，
// 子菜单以其内部非空为准；五个根组全关时会得到「空壳 + 空快捷行」，此时不弹。
// #92：顶部快捷区占位动作（CtxMenu::kQuickSpacerProp）不是可见项，必须跳过，
// 否则根组全关时会被它判成「有内容」而弹出空面板。
bool appMenuHasVisibleItem(QMenu *m)
{
    for (QAction *a : m->actions()) {
        if (!a || a->isSeparator() || !a->isVisible() || CtxMenu::isQuickSpacer(a)) {
            continue;
        }
        if (QMenu *sub = a->menu()) {
            if (appMenuHasVisibleItem(sub)) {
                return true;
            }
            continue;
        }
        return true;
    }
    return false;
}

// 探针/遍历用：去掉顶部快捷区占位后的动作视图，下标语义与旧版一致
//（旧的 padding-top 方案里 actions() 本来就没有这一项）。
QList<QAction *> appMenuBodyActions(QMenu *m)
{
    QList<QAction *> out;
    for (QAction *a : m->actions()) {
        if (!CtxMenu::isQuickSpacer(a)) {
            out.append(a);
        }
    }
    return out;
}
} // namespace

void MainWindow::contextMenuEvent(QContextMenuEvent *event)
{
    // 右键已被映射成别的动作时，画布按下已经派发过，这里不再弹菜单；
    // 映射成 context_menu 或 none 时照旧弹菜单。
    const QString rightAct = Config::instance().mouseRightAction();
    if (rightAct != QLatin1String("none") && rightAct != QLatin1String("context_menu")) {
        return;
    }
    QMenu *menu = buildContextMenu();
    // 空菜单守卫（派单 2026-11-20 Q6）：设置页允许把五个根组全部关闭，
    // 此时菜单只剩空壳/分隔线。为空则静默返回，不出现空面板；其余行为
    // （快捷键、Esc、级联）不受影响。
    if (!appMenuHasVisibleItem(menu)) {
        menu->deleteLater();
        return;
    }
    menu->exec(event->globalPos());
    menu->deleteLater();
}

// ---------------------------------------------------------------------------
// 运行设置
// ---------------------------------------------------------------------------

void MainWindow::applyRuntimeSettings()
{
    const Config &cfg = Config::instance();

    // J-2 启动自愈取证：关键入口被配置隐藏并已回落时，落一条记录到
    // Temp/appmenu-selfheal.txt（沿用既有探针落盘惯例），便于验收对账。
    const QStringList repaired = cfg.repairedCriticalEntries();
    if (!repaired.isEmpty()) {
        QFile healLog(QStringLiteral("Temp/appmenu-selfheal.txt"));
        if (healLog.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&healLog);
            ts.setEncoding(QStringConverter::Utf8);
            ts << "critical menu entries hidden by config, restored to visible: "
               << repaired.join(QLatin1String(", ")) << '\n';
        }
    }

    // 置顶只在**原生带**真的变化时才下发。运行期一律走 applyTopmost 的
    // SetWindowPos 原生切带（不隐藏、不重建、不夺焦点）；setWindowFlag 的
    // hide+show 重建路径就是用户报的「切置顶闪一下」，已废弃。
    // 启动期窗口尚不可见时 applyTopmost 内部会退回 flags 缓存路径。
    const bool wantTop = cfg.alwaysOnTop();
    if (actualTopmost() != wantTop)
        applyTopmost(wantTop);
    // 图钉只读真实原生置顶带，与菜单勾选共用同一真值。
    if (m_topBar) {
        m_topBar->setPinned(actualTopmost());
    }

    setInterpolationMode(cfg.interpolation());
    // 强锐化滤镜（键 "config/imageproc/strong_sharpen"）：画布运行态从配置起步，
    // 之后由设置页切换点即时下发（批次04 #20）。
    m_canvas->setStrongSharpen(Config::instance().strongSharpen());
    m_canvas->setStretchSmall(cfg.stretchSmall());
    m_zoomLocked = Config::instance().settings()
                       .value(QStringLiteral("config/zoom_fix"), false).toBool();
    // 滚轮上下 / 中键单击与拖动：画布在事件里现读 Config 四个映射键
    // （翻页批次 2），设置改动下次触发即生效，无需运行态下发。
    // 图片大于窗口时显示图片顶部（键 "config/imageproc/align_top_when_large"）
    m_canvas->setAlignTopWhenLarge(cfg.alignTopWhenLarge());
    // 缩放百分比浮标（键 "config/view/show_zoom_control"）：关掉时把已经在淡出
    // 队列里的浮标立即收掉，之后 zoomChanged 不再触发显示。
    if (m_zoomBadge && !cfg.showZoomControl()) {
        m_zoomBadge->hide();
    }
    if (m_canvas) {
        m_canvas->setMinimapEnabled(cfg.showMinimap());
    }
    // EXIF / 文件信息小字体（键 "config/view/exif_small_font"）：信息面板键值行
    // 12px ↔ 10px，底部状态行 11px ↔ 10px；切换后立即按最近一张图重建。
    if (m_metadata) {
        m_metadata->setSmallFont(cfg.exifSmallFont());
    }
    if (m_statusOverlay) {
        m_statusOverlay->setSmallFont(cfg.exifSmallFont());
    }
    // 双击最大化/还原开关（键 "config/mouse/dblclick_maximize"）：开启时画布
    // 会把边缘单击翻页延迟 220ms 等第二击，避免「双击」先翻页又最大化。
    m_canvas->setDoubleClickMaximizeEnabled(cfg.dblclickMaximize());
    // 原图缓存上限随设置即时生效：保存设置不用重启（键 "config/imageproc/cache_size_mb"）
    m_cache->setFullCacheLimit(cfg.cacheSizeMb());
    // 运行期间禁用屏幕保护（键 "config/etc/disable_screensaver"）：开关保存后立即生效，
    // 程序退出时在析构里还原。
    applyScreensaverPrevention(cfg.disableScreensaver());

    // 全画布背景（UI-001 §3.8）：棋盘/纯色二选一，颜色随主题令牌；透明图像
    // 阴影开关默认关。背景铺满整个画布视口（绘制层），不再有全局纯色 CanvasBg。
    m_canvas->setCanvasBackdrop(Config::instance().canvasBackdrop()
                                    == QLatin1String("solid")
                                ? int(UiStyle::canvas::Backdrop::Solid)
                                : int(UiStyle::canvas::Backdrop::Checker));
    m_canvas->setShowTransparency(cfg.showTransparency());
    m_canvas->setImageShadowEnabled(cfg.canvasShadow());
    m_canvas->setBorderColor(QColor(Qt::transparent));
    m_canvas->setBackgroundImage(QImage());
    // 设置页的「不显示侧边箭头」是反选（inverted），存的就是 show_side_arrow 本身：
    // true=显示（默认）。关掉只影响视觉，两侧点击仍翻页。
    m_canvas->setSideArrowsEnabled(Config::instance().settings()
                                       .value(QStringLiteral("config/view/show_side_arrow"), true)
                                       .toBool());


    m_dir->setEdgeAction(cfg.edgeAction());

    // 排序设置恢复（键 + 方向），菜单勾选态同步
    m_dir->setSort(cfg.sortMode());
    m_dir->setSortDescending(cfg.sortDescending());
    // RAW+JPG 分组显示：运行期显示模式跟随配置（分组关时该值不影响列表）
    m_dir->setShowRaw(cfg.groupShowRaw());
    if (actSortName) {
        actSortName->setChecked(cfg.sortMode() == 0);
    }
    if (actSortTime) {
        actSortTime->setChecked(cfg.sortMode() == 1);
    }
    if (actSortSize) {
        actSortSize->setChecked(cfg.sortMode() == 2);
    }
    if (actSortType) {
        actSortType->setChecked(cfg.sortMode() == 3);
    }
    if (actSortDesc) {
        actSortDesc->setChecked(cfg.sortDescending());
    }
    applyChromeLayout();   // 通知位置等铬件几何按当前配置立即重排（改设置不用重启）

    // 锁定窗口大小（键 config/lock_window_size）：启动与「设置页保存返回」都走这里。
    // 互斥：锁定开着时「根据图片大小调节窗口大小」必须为关 —— 最后操作者若在设置页
    // 勾了按图调窗，这里按「锁定优先」把互斥项写回配置（关掉设置页时 toast 说明）。
    if (cfg.lockWindowSize() && cfg.fitWindowToImage()) {
        Config::instance().settings().setValue(
            QStringLiteral("config/etc/fit_window_to_image"), false);
        if (isVisible() && m_toast) {
            m_toast->showMessage(
                tr("已关闭「根据图片大小调节窗口大小」（与锁定窗口大小互斥）"));
        }
    }
    applyWindowSizeLock();

#ifdef Q_OS_WIN
    // setWindowFlag() 会让 Qt 按 flags 重建原生样式，把 WS_THICKFRAME|WS_CAPTION
    // 一起抹掉。没有 WS_THICKFRAME，Windows 对 WM_NCLBUTTONDOWN 的命中结果直接
    // 忽略——点边框既不进入 SC_SIZE 循环也不改尺寸（表现为窗口"拖不动边"）。
    // 这里统一补回，幂等。
    applyNativeFrameStyles();
#endif
}

void MainWindow::refreshZoomBadge(qreal z)
{
    if (!m_zoomBadge || m_currentImage.isNull())
        return;
    QString txt;
    if (m_canvas->isFitToWindow()) {
        txt = tr("适合窗口");
    } else if (m_canvas->isFitToWidth()) {
        txt = tr("适合宽度");
    } else {
        txt = QStringLiteral("%1%").arg(qRound(z * 100));
    }
    m_zoomBadge->showText(txt);
}

void MainWindow::toggleAlwaysOnTop()
{
    const bool on = !Config::instance().alwaysOnTop();
    Config::instance().settings().setValue(QStringLiteral("config/always_on_top"), on);
    applyRuntimeSettings();
    // 勾选态跟真实窗口置顶走：applyRuntimeSettings 里有「带没变就不动」的守卫，
    // 若切换被跳过，原生 WS_EX_TOPMOST 才是唯一可信来源。
    if (actAlwaysOnTop) {
        const bool real = actualTopmost();
        if (actAlwaysOnTop->isChecked() != real) {
            const QSignalBlocker block(actAlwaysOnTop);
            actAlwaysOnTop->setChecked(real);
        }
    }
    if (m_topBar) {
        m_topBar->setPinned(actualTopmost());
    }
    m_toast->showMessage(actualTopmost()
                             ? tr("总在最前端：开") : tr("总在最前端：关"));
}

// ---------------------------------------------------------------------------
// 文件打开与加载
// ---------------------------------------------------------------------------

bool MainWindow::isSupportedImagePath(const QString &path)
{
    if (path.isEmpty()) {
        return false;
    }
    // #53：UNC 的 exists() 会卡 SMB 超时，这里不做；文件到底在不在交给打开入口的
    // 异步探测（拖放/粘贴进来的网络路径仍会被接住，失败时给网络专属文案）。
    if (!PathNormalize::isUncPath(path) && !QFileInfo::exists(path)) {
        return false;
    }
    // 压缩包（ZIP/CBZ）：只要存在就接受，合法性交给 ZipArchive 打开时判定。
    // 剪贴板取图 / 拖放 / 命令行都走这一条，别处不再另写后缀白名单。
    if (ArchiveStore::isArchiveFile(path)) {
        return true;
    }
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix.isEmpty()) {
        return false;
    }
    // 白名单只有一份（DirectoryLoader 的分组表）：这里不再读
    // QImageReader::supportedImageFormats() —— SVG 走 SvgLoader 而不是插件，
    // 插件在不在、认不认 svg 都不该决定「能不能打开」。顺带把 jp2 这类
    // 「Qt 能读、白名单刻意不收」的格式挡掉，与目录扫描口径一致。
    return DirectoryLoader::imageExtensions().contains(QStringLiteral("*.") + suffix,
                                                       Qt::CaseInsensitive);
}

void MainWindow::invalidatePendingOpen()
{
    m_netOpenSeq->fetch_add(1, std::memory_order_acq_rel);
    m_netOpenPath.clear();
}

void MainWindow::openFile(const QString &path, bool transient)
{
    PerfProbe::begin("file", path.toUtf8().constData());

    // #53：打开意图先统一失效。压缩包分支也必须走到——否则「慢 UNC A 在飞 → 打开
    // 本地 ZIP B」时 A 的探测回来仍算当前意图，会把 B 盖掉并写最近记录。
    invalidatePendingOpen();

    // #53：要打开的目录换了，先撤销旧的网络监视。否则旧目录的迟到事件会在新图
    // 打开期间驱动一次无关重扫，把新目录的列表冲掉。同一目录内打开保留监视。
    // 比较用纯字符串键（同 DirWatchPolicy）：不能在这里走 GetLongPathNameW，
    // 掉线的网络盘上那一次调用同样会阻塞 GUI 线程。
    const QString targetDir = QFileInfo(path).absolutePath();
    if (m_uncWatchDir.isEmpty() || !DirWatchPolicy::sameWatchDir(targetDir, m_uncWatchDir)) {
        stopUncDirectoryWatch();
    }

    // 压缩包走虚拟目录分支：包内条目不是磁盘文件，不能进目录扫描/监视那条链路
    if (ArchiveStore::isArchiveFile(path)) {
        openArchive(path, transient);
        return;
    }

    // #53：UNC 路径的 exists()/GetLongPathNameW 在掉线、NAS 休眠或 SMB 不可达时
    // 会把 GUI 线程按住几十秒（冷开时窗口都出不来）。这里整体挪到后台探测，
    // 本地路径保持原来的同步判断，行为与耗时不变。
    if (PathNormalize::isUncPath(path)) {
        startNetworkOpen(path, transient);
        return;
    }

    // 文件必须先存在：错误文件走原有提示路径，不启动解码/索引。
    const QFileInfo fi(path);
    if (!fi.exists()) {
        m_toast->showMessage(tr("无法读取文件：") + path, Chrome::Toast::Tone::Error);
        return;
    }
    // #48：入口统一还原 8.3 短路径。目录索引、页码/缩略图选中比对、书签与最近
    // 记录全部按长名走，短路径打开才不会「图对了，列表和翻页全错」。失败回退原串。
    continueOpenFile(PathNormalize::toLongPath(fi.absoluteFilePath()), transient);
}

// #53：网络路径的打开前半段。只做后台探测，GUI 线程立刻返回（冷开时窗口先出来）。
void MainWindow::startNetworkOpen(const QString &path, bool transient)
{
    const quint64 token = m_netOpenSeq->fetch_add(1, std::memory_order_acq_rel) + 1;
    m_netOpenPath = path;
    m_loadFailed = false;
    if (m_currentImage.isNull() && m_emptyState) {
        m_emptyState->show();
        m_emptyState->raise();
        m_emptyState->setStatus(tr("正在打开 %1 …").arg(QFileInfo(path).fileName()), false);
        m_emptyState->update();
    }

    struct NetworkProbe
    {
        bool exists = false;         // 文件本身可达
        bool dirReachable = false;   // 仅 exists=false 时有效：父目录能不能访问
        QString canonical;           // 长名归一后的路径（exists=true 时有效）
    };
    auto *watcher = new QFutureWatcher<NetworkProbe>(this);
    connect(watcher, &QFutureWatcher<NetworkProbe>::finished, this,
            [this, watcher, token, path, transient]() {
        const NetworkProbe probe = watcher->result();
        watcher->deleteLater();
        // 旧结果：用户已经打开了别的图/目录/压缩包，静默丢弃——不弹错、不动画面、
        // 不写最近记录。与目录索引同款「路径 + 代次」双判据。
        if (token != m_netOpenSeq->load(std::memory_order_acquire) || path != m_netOpenPath) {
            return;
        }
        m_netOpenPath.clear();
        if (!probe.exists) {
            const QString text = probe.dirReachable
                ? tr("无法读取文件：") + path
                : tr("网络路径不可达：%1（共享已断开或 NAS 休眠）").arg(path);
            m_toast->showMessage(text, Chrome::Toast::Tone::Error);
            m_loadFailed = true;
            m_lastFailureText = text;
            if (m_currentImage.isNull() && m_emptyState) {
                m_emptyState->show();
                m_emptyState->raise();
                m_emptyState->setStatus(text, true);
                m_emptyState->update();
            }
            return;
        }
        continueOpenFile(probe.canonical, transient);
    });
    // 网络探测走独立的两线程池（NetworkIo）：两个慢 UNC 也占不到 DecodeService 的
    // 前台解码名额，本地开图/翻页照常；排队任务在 worker 开头先比代次，过期即返回。
    watcher->setFuture(QtConcurrent::run(NetworkIo::pool(),
        [seq = m_netOpenSeq, token, path]() -> NetworkProbe {
        if (seq->load(std::memory_order_acquire) != token) {
            return NetworkProbe{};   // 打开意图已换：不碰网络
        }
        // 受控延迟注入（验收用）：只在探测线程里睡，GUI 线程照常响应；不设这个
        // env 时零开销，产品路径永不进入这里以外的分支。
        const int delay = qBound(0, qEnvironmentVariableIntValue("SOLEVIEW_IO_TEST_DELAY_MS"),
                                 60000);
        if (delay > 0) {
            QThread::msleep(static_cast<unsigned long>(delay));
        }
        NetworkProbe probe;
        probe.exists = QFileInfo::exists(path);
        if (probe.exists) {
            probe.canonical = PathNormalize::toLongPath(QDir::cleanPath(path));
        } else {
            // 区分「共享可达但文件不在」与「共享整个不可达」：多这一次目录 stat
            // 也在后台线程里，代价不进 GUI。
            probe.dirReachable = QDir(QFileInfo(path).absolutePath()).exists();
        }
        return probe;
    }));
}

// #53：打开主体的后半段（本地路径直接调；网络路径由探测回调调）。
// 到这里 path 已经是可用的绝对长名，不再做任何存在性检查。
void MainWindow::continueOpenFile(const QString &canonical, bool transient)
{
    // 冷开去阻塞：首图加载期间不画空状态。EmptyState 的首帧 paint 实测 164 ms，
    // 且发生在 QWidget::show() 内部，会把 decode 回调与首帧一起推后。
    if (m_currentImage.isNull() && m_emptyState) {
        m_firstLoadPending = true;
        m_emptyState->hide();
    }

    // D1-4：切目录时回收上一目录缓存——整路清拖动预览、定向淘汰旧目录全图条目，
    // 旧图不再长期占全图字节预算，新图反复解码的概率下降。
    // 上一张在压缩包内时按「整包」淘汰：包内条目（包路径/条目名）不属于任何磁盘
    // 目录，按目录前缀覆盖不到。仍在本包内翻页则不动缓存。
    const QString previousPath = m_currentPath;
    // 当前图所在目录（长名）：短路径打开时 fi.absolutePath() 是短名目录，与索引/
    // 缓存里的长名目录不同形，切目录淘汰与监视比对都会失效（#48）。
    const QString openDir = QFileInfo(canonical).absolutePath();
    if (!previousPath.isEmpty()) {
        if (ArchiveStore::isEntryPath(previousPath)) {
            const QString oldArchive = ArchiveStore::archivePathOf(previousPath);
            const QString newPath = canonical;
            const bool staying = newPath.compare(oldArchive, Qt::CaseInsensitive) == 0
                                 || newPath.startsWith(oldArchive + QLatin1Char('/'),
                                                       Qt::CaseInsensitive);
            if (!staying) {
                m_spreadSinglePages.clear();
                m_cache->evictArchive(oldArchive);
            }
        } else {
            const QString oldDir = QFileInfo(previousPath).absolutePath();
            if (!oldDir.isEmpty() && oldDir != openDir) {
                m_spreadSinglePages.clear();
                m_cache->evictDirectory(oldDir);
            }
        }
    }

    // 目录监视（外部增删/重命名自动刷新）：当前图所在目录是唯一监视目标。
    // 目录不可达/网络盘断开时 watchDirectory 内部静默降级，不影响打开流程。
    // #53：网络目录不在这里挂——addPath 本身也是 GUI 线程的 SMB 调用，掉线时同样
    // 会卡；改到后台索引回来、确认目录可达之后再挂（见下方索引回调）。
    // #53 复审 P1：切到网络目录时必须显式撤销旧的本地监视。watchDirectory 内部的
    // stopWatching 只有走本地分支才会执行；网络分支跳过它，旧本地目录就会一直
    // 遮蔽 UNC 监视（activeWatchedDirectory 本地优先），事件重扫取错目录。
    if (DirWatchPolicy::localWatchForOpen(canonical)
        == DirWatchPolicy::LocalWatchAction::Revoke) {
        m_dir->stopWatching();
    } else {
        m_dir->watchDirectory(openDir);
    }
    m_displayedFileMissing = false;
    // 会话恢复单：成功打开的绝对路径无条件记入会话键——不挂 rememberBrowsedFolders
    // 开关（会话默认开启、无设置项），与「最近打开」同一处时机、不额外增加写盘点。
    Config::instance().setSessionLastFile(canonical);

    // 代次 +1：本次打开之后到达的任何旧索引/旧画面都属于上一任务。
    const quint64 gen = ++m_openGeneration;
    m_currentPath = canonical;

    // ① 首图优先：先发解码请求（内部会 cancelPending 丢弃上一任务的在飞结果），
    //    不等目录扫描。大目录里这一步原本排在 10ms+ 的枚举排序之后。
    PerfProbe::mark(PerfProbe::currentSeq(), "request-sent", "");
    jumpTo(canonical);

    // 自动保存当前图片路径为书签/最近记录——与原路径同一时机（打开即记），
    // 只依赖明确选中的这一张，不依赖目录索引是否完成。
    const bool autoFav = !transient && Config::instance().autoBookmark()
                         && !canonical.isEmpty()
                         && !Config::instance().favorites().contains(canonical);
    if (autoFav) {
        Config::instance().toggleFavorite(canonical);
    }
    if (!transient && Config::instance().rememberBrowsedFolders()) {
        Config::instance().addRecentFile(canonical);
        refreshLibraryMenus();
    } else if (autoFav) {
        refreshLibraryMenus();
    }

    // ② 目录索引后台化：扫描/排序/过滤放到线程池，结果带 gen 回到主线程。
    //    主线程此刻空闲，首图得以在扫描完成前就解码上屏。
    const int sortMode = m_dir->sort();
    const bool sortDesc = m_dir->sortDescending();
    const bool skipRaw = Config::instance().skipRawWhenJpg();
    // RAW+JPG 分组显示（config/group_raw_jpg / config/group_show_raw）：开关值
    // 在这里取一次带进后台线程，扫描层本身不读配置。
    const bool groupRaw = Config::instance().groupRawJpg();
    const bool showRaw = Config::instance().groupShowRaw();
    auto *watcher = new QFutureWatcher<DirectoryLoader::Index>(this);
    connect(watcher, &QFutureWatcher<DirectoryLoader::Index>::finished, this,
            [this, watcher, gen, canonical, openDir]() {
        const DirectoryLoader::Index idx = watcher->result();
        watcher->deleteLater();
        // 旧任务：索引已完成但用户又打开了别的图/目录，直接丢弃。
        if (gen != m_openGeneration) {
            return;
        }
        // #53：目录监视的首次挂载推迟到这里——后台扫描刚确认过目录可达，本地盘
        // 直接挂（行为不变）；网络盘投到独立监视线程，GUI 线程不执行 addPath
        // （掉线时会卡 SMB 超时，这正是本单的根因）。不可达则不挂，静默降级。
        switch (DirWatchPolicy::initialWatch(openDir, idx.dirExists)) {
        case DirWatchPolicy::InitialWatch::LocalDirect:
            m_dir->watchDirectory(openDir);
            break;
        case DirWatchPolicy::InitialWatch::UncAsync:
            startUncDirectoryWatch(openDir);
            break;
        case DirWatchPolicy::InitialWatch::Skip:
            break;
        }
        // 冷开拆解：本回调被 GUI 事件队列排到什么时候，决定 open→decode-start
        // 的等待归谁（window.show / 前一个回调）。
        PerfProbe::mark(PerfProbe::currentSeq(), "index-callback-begin", "file");
        const bool ok = m_dir->applyIndex(idx);
        PerfProbe::mark(PerfProbe::currentSeq(), "index-ready", "");
        m_browser->setFiles(m_dir->files(), m_dir->index());
        PerfProbe::mark(PerfProbe::currentSeq(), "browser-set-done", "");
        if (m_overview) {
            m_overview->setFiles(m_dir->files(), m_dir->index());
            PerfProbe::mark(PerfProbe::currentSeq(), "overview-set-done", "");
        }
        PerfProbe::mark(PerfProbe::currentSeq(), "filmstrip-set", "");
        if (ok) {
            // 分组条目：用户直接打开的是组内 RAW/PSD、而当前模式要显示 JPG 时，
            // 这里按组切到显示侧（同一条目同一页位）；否则页码与缩略图选中会
            // 落在组外（files 里只有显示侧的路径）。
            const QString groupPath = m_dir->displayPathAt(m_dir->index());
            if (!groupPath.isEmpty() && groupPath != m_displayedPath
                && groupPath != m_currentPath) {
                jumpTo(groupPath);
            }
            // 首图可能先于索引上屏：此时按路径校正它的页码与缩略图选中项。
            const int shown = m_dir->files().indexOf(m_displayedPath);
            if (shown >= 0) {
                m_displayedIndex = shown;
                m_control->setPage(pageForIndex(shown), m_dir->count());
                m_browser->setCurrent(shown);
                if (m_overview) {
                    m_overview->setCurrent(shown);
                }
            }
            preloadNeighbors();
        } else if (PathNormalize::isUncPath(canonical) && !idx.dirExists) {
            // #53：网络目录整个不可达时给专属文案，而不是笼统的「无法读取文件」。
            m_toast->showMessage(tr("网络路径不可达：%1（共享已断开或 NAS 休眠）").arg(canonical),
                                 Chrome::Toast::Tone::Error);
        } else {
            m_toast->showMessage(tr("无法读取文件：") + canonical, Chrome::Toast::Tone::Error);
        }
    });
    // S2.5：目录索引收口到 DecodeService 共享工作池。用户显式打开的目录索引必须
    // 走 InteractiveFast（前台轻车道）：openFile 先 jumpTo 触发 beginInteractive 冻结
    // Background，若索引还走 Background 会在首图解码全程 + 250ms 空闲期内无法启动，
    // 导致页码不更新、左右键翻不动（#62）。
    watcher->setFuture(DecodeService::instance().submit(DecodeService::Lane::InteractiveFast,
        [canonical, sortMode, sortDesc, skipRaw, groupRaw, showRaw]() {
            return DirectoryLoader::buildIndex(canonical, sortMode, sortDesc, skipRaw,
                                               groupRaw, showRaw);
        }));
}

// —— 会话恢复（config/session_last_file）——
// 启动后调用一次（main 里仅在「设置 → 通用 → 启动 → 启动时恢复上次查看的图片」
// 打开时调用，默认关）：路径存在且扩展名在白名单内才打开，否则静默回空态（不弹错、不 toast）。
// 用 openFile 而非 openFileFitting：会话恢复只回到该文件与目录页位，不改窗口大小。
// 写入时机在 openFile（每次成功打开即写 session_last_file），与本偏好无关——
// 用户先看图后开关，开关打开后仍能恢复到最近那张。
void MainWindow::restoreSession()
{
    const QString last = Config::instance().sessionLastFile();
    if (last.isEmpty()) {
        return;
    }
    // #53：网络路径不做启动期同步 stat（掉线时会拖住启动），交给 openFile 的
    // 异步探测；不可达就在窗口出来后给网络文案。
    if (PathNormalize::isUncPath(last)) {
        openFile(last);
        return;
    }
    const QFileInfo fi(last);
    if (!fi.isFile() || !fi.exists()) {
        return;   // 文件被删/改名/路径失效 → 保持空态
    }
    const QString suffix = fi.suffix().toLower();
    if (suffix.isEmpty()
        || !DirectoryLoader::imageExtensions().contains(QStringLiteral("*.") + suffix,
                                                        Qt::CaseInsensitive)) {
        return;   // 不支持的扩展名 → 保持空态，不启动解码
    }
    openFile(fi.absoluteFilePath());
}

// —— 窗口几何恢复（纯整数键 + 离屏 clamp）——
// 在 main() 的 show() 之前调用。空 ini（无记录）直接返回，保持构造默认 1080×815，
// 即「无记录=现行为不变」。x/y 允许负值（副屏在主屏左侧时坐标天然为负）。
void MainWindow::restoreWindowGeometry()
{
    Config &cfg = Config::instance();
    if (!cfg.hasWindowGeometry()) {
        return;
    }
    const int w = cfg.winW();
    const int h = cfg.winH();
    if (w <= 0 || h <= 0) {
        return;
    }
    QRect target(cfg.winX(), cfg.winY(), w, h);

    // 离屏判定：遍历所有屏的 availableGeometry，找记录矩形落在哪一屏。
    // 完全离屏（与所有屏零交集）→ 回主屏居中；部分越界 → clamp 进那个屏。
    const QList<QScreen *> screens = QGuiApplication::screens();
    QScreen *fallback = QGuiApplication::primaryScreen();
    if (!fallback && !screens.isEmpty()) {
        fallback = screens.first();
    }
    QScreen *host = nullptr;
    int bestArea = 0;
    for (QScreen *s : screens) {
        const QRect av = s->availableGeometry();
        const QRect inter = av.intersected(target);
        const int area = inter.width() * inter.height();
        if (area > bestArea) {
            bestArea = area;
            host = s;
        }
    }

    if (host) {
        // 部分越界或完全在屏内：clamp 进该屏可见区（保留尺寸，只挪位置）。
        const QRect av = host->availableGeometry();
        int x = target.x();
        int y = target.y();
        int cw = qMin(w, av.width());
        int ch = qMin(h, av.height());
        x = qMax(av.left(), qMin(x, av.right() - cw));
        y = qMax(av.top(), qMin(y, av.bottom() - ch));
        target = QRect(x, y, cw, ch);
    } else if (fallback) {
        // 完全离屏（副屏被拔 / 分辨率变更）：回主屏居中。
        const QRect av = fallback->availableGeometry();
        int cw = qMin(w, av.width());
        int ch = qMin(h, av.height());
        target = QRect(av.left() + (av.width() - cw) / 2,
                       av.top() + (av.height() - ch) / 2, cw, ch);
    }
    setGeometry(target);   // 先摆普通态

    // 最大化态：普通几何已摆好，再最大化；Qt 的 showMaximized 会记住 normalGeometry，
    // 取消最大化后正好回到上面 clamp 过的普通态。
    if (cfg.winMaximized()) {
        showMaximized();
    }
}

// 压缩包（.zip/.cbz）：把包内图片当「虚拟目录」序列打开（派单 2026-11-18）。
// 与目录浏览共用 m_dir / 胶片栏 / 翻页 / 双页 / 幻灯片，只是索引来源换成
// ZipArchive 的中央目录；条目解码走内存流，全程不落盘。
// 与目录打开的唯一节奏差别：首张必须等中央目录解析完（不知道第一张是谁），
// 所以这里先建索引再 jumpTo，不再有「首图先上屏」那一段。
void MainWindow::openArchive(const QString &archivePath, bool transient)
{
    PerfProbe::begin("archive", archivePath.toUtf8().constData());

    // #53：直接调 openArchive 也是一次新的打开意图（openFile 已调过一次，重复自增
    // 无害）：慢 UNC 探测不得在压缩包打开之后回来覆盖画面或写最近记录。
    invalidatePendingOpen();
    // #53：压缩包是虚拟目录，不监视磁盘目录；旧的网络监视一并撤销。
    stopUncDirectoryWatch();

    const QFileInfo fi(archivePath);
    // #53：UNC 包不做同步 exists——掉线时会卡 SMB 超时；包能不能打开由后台索引
    // 结果（archiveError）回答，GUI 线程不等网络。
    if (!PathNormalize::isUncPath(archivePath) && !fi.exists()) {
        m_toast->showMessage(tr("无法读取文件：") + archivePath);
        return;
    }
    const QString canonical = fi.absoluteFilePath();
    if (ArchiveStore::archivePathOf(m_currentPath) != canonical) {
        m_spreadSinglePages.clear();
    }
    // 冷开去阻塞：首图/首包加载期间不画空状态（同 openFile）。
    if (m_currentImage.isNull() && m_emptyState) {
        m_firstLoadPending = true;
        m_emptyState->hide();
    }
    // D1-4 补：从上一个包/目录切过来时先回收，避免旧包条目长期占全图预算。
    // 打开另一个包时按包路径整包淘汰；上一张是普通文件时按目录淘汰。
    if (!m_currentPath.isEmpty()) {
        if (ArchiveStore::isEntryPath(m_currentPath)) {
            const QString oldArchive = ArchiveStore::archivePathOf(m_currentPath);
            if (oldArchive.compare(canonical, Qt::CaseInsensitive) != 0) {
                m_cache->evictArchive(oldArchive);
            }
        } else {
            const QString oldDir = QFileInfo(m_currentPath).absolutePath();
            if (!oldDir.isEmpty() && oldDir != fi.absolutePath()) {
                m_cache->evictDirectory(oldDir);
            }
        }
    }
    PerfProbe::mark(PerfProbe::currentSeq(), "request-sent", "");
    // 代次 +1：此前在飞的索引/解码结果全部作废
    const quint64 gen = ++m_openGeneration;
    m_currentPath = canonical;
    if (m_emptyState) {
        m_emptyState->setStatus(tr("正在打开 %1 …").arg(fi.fileName()), false);
        m_emptyState->update();
    }

    const int sortMode = m_dir->sort();
    const bool sortDesc = m_dir->sortDescending();
    auto *watcher = new QFutureWatcher<DirectoryLoader::Index>(this);
    connect(watcher, &QFutureWatcher<DirectoryLoader::Index>::finished, this,
            [this, watcher, gen, canonical, transient]() {
        const DirectoryLoader::Index idx = watcher->result();
        watcher->deleteLater();
        if (gen != m_openGeneration) {
            return;   // 用户又打开了别的图/包：这一份属于上一任务
        }
        if (idx.files.isEmpty()) {
            // 打不开 / 空包 / 全加密：原因由 DirectoryLoader 给（按分类取文案）
            const QString why = idx.archiveError.isEmpty()
                                    ? tr("无法读取压缩包：%1").arg(QFileInfo(canonical).fileName())
                                    : idx.archiveError;
            m_loadFailed = true;
            if (m_currentImage.isNull() && m_emptyState) {
                // 打开空包/全加密包/坏包时，入口处已把空状态隐藏并置 pending；
                // 这里必须把 pending 清掉并重新露出空状态，否则只剩空白画布。
                m_firstLoadPending = false;
                m_emptyState->setVisible(true);
                m_emptyState->raise();
                m_emptyState->setStatus(why, true);
                m_emptyState->update();
            } else {
                showLoadStatus(why, true);
            }
            m_toast->showMessage(why);
            return;
        }
        // 包已解析成功：登记为当前包，后续解码按它取条目
        ArchiveStore::setActive(canonical);
        PerfProbe::mark(PerfProbe::currentSeq(), "index-callback-begin", "archive");
        const bool ok = m_dir->applyIndex(idx);
        PerfProbe::mark(PerfProbe::currentSeq(), "index-ready", "");
        m_browser->setFiles(m_dir->files(), m_dir->index());
        PerfProbe::mark(PerfProbe::currentSeq(), "browser-set-done", "");
        if (m_overview) {
            m_overview->setFiles(m_dir->files(), m_dir->index());
            PerfProbe::mark(PerfProbe::currentSeq(), "overview-set-done", "");
        }
        PerfProbe::mark(PerfProbe::currentSeq(), "filmstrip-set", "");
        if (!ok) {
            m_toast->showMessage(tr("无法读取压缩包：%1").arg(QFileInfo(canonical).fileName()));
            return;
        }
        const QString first = m_dir->current();
        jumpTo(first);

        // 书签/最近记录记「包」而不是包内条目：条目路径在下次启动时无法解析
        const bool autoFav = !transient && Config::instance().autoBookmark()
                             && !Config::instance().favorites().contains(canonical);
        if (autoFav) {
            Config::instance().toggleFavorite(canonical);
        }
        if (!transient && Config::instance().rememberBrowsedFolders()) {
            Config::instance().addRecentFile(canonical);
            refreshLibraryMenus();
        } else if (autoFav) {
            refreshLibraryMenus();
        }
    });
    // S2.5：归档索引收口到 DecodeService 共享工作池。归档是用户显式打开的前台导航，
    // 走 InteractiveFast 不受 Background 冻结阻塞（#62）。
    watcher->setFuture(DecodeService::instance().submit(DecodeService::Lane::InteractiveFast,
        [canonical, sortMode, sortDesc]() {
            return DirectoryLoader::buildIndexArchive(canonical, QString(), sortMode,
                                                      sortDesc);
        }));
}

// 打开文件并按图调窗：仅「启动带文件 / 文件→打开」两条路径使用。
// 内部复用 openFile（目录/记忆/跳转逻辑不重写），只额外置位调窗标记。
void MainWindow::openFileFitting(const QString &path)
{
    m_fitWindowPending = true;
    openFile(path);
}

// 显式跳转（打开/换目录/滑块/缩略图/书签/首尾/随机/排序）：清空播放队列，
// 避免跳转后先把旧队列播完才理新位置。顺序翻页（onNext/onPrev/±10/幻灯片）不走这里。
void MainWindow::jumpTo(const QString &path)
{
    m_cache->cancelPending();
    loadAsync(path, /*preempt=*/true);
}

void MainWindow::loadAsync(const QString &path, bool preempt)
{
    // #50：所有真正换图入口（jumpTo / onNext/onPrev / ±10 / 幻灯片 / 换目录 /
    // --smoke next/prev）最终都汇到这里，统一自增导航代次。
    ++m_navGeneration;
    m_canvas->setTileRequestsEnabled(false);
    if (!m_pendingSpreadSecond.isEmpty()) {
        m_cache->cancelPending();
        m_pendingSpreadFirst.clear();
        m_pendingSpreadSecond.clear();
    }
    // 每次加载都作废上一次的 TIFF 后台探测：探测完成时只认最新路径。
    const quint64 probeToken = ++m_pyramidProbeToken;
    m_pyramidProbePath.clear();
    m_hdrRefreshPath.clear();
    m_currentPath = path;
    // 新加载开始：旧的瓦片早帧/快速预览状态一律作废，防止迟到遮挡或动作卡死。
    clearTilePreviewState();
    m_previewOnlyPath.clear();
    m_zoomActualPending = false;
    // #67：每次显式跳转/翻页开一条新的性能时间线（open 时刻 = 请求时刻）。
    perfBeginLoad(path);
    m_frames->clear();
    // 冷开首绘策略：只信 JPEG/PNG/WebP 这类 ScaledSize 稳定可用的格式；
    // TIFF 等虽可能报支持，实际常退回整图解码（预览空帧），若也暂停重绘
    // 就会多等一次铬件首绘。HDR/EXR/RAW/PSD/SVG/HEIC/压缩包一律保持原节奏。
    m_startupFastPreview = false;
    const QString startupSuffix = QFileInfo(path).suffix().toLower();
    const bool fastSuffix = startupSuffix == QLatin1String("jpg")
                            || startupSuffix == QLatin1String("jpeg")
                            || startupSuffix == QLatin1String("png")
                            || startupSuffix == QLatin1String("webp");
    // 这次探测只服务 main.cpp 冷开 show() 前的首绘延迟决策；窗口已可见后的每次
    // 翻页不应再同步打开文件（UNC/OneDrive 上会卡 GUI），故只在首显前跑。
    // #53：UNC 连这一次也不做——冷开时它会把窗口出现也拖住；网络图不享受首绘
    // 暂停（m_startupFastPreview 保持 false，只是多等一帧，不影响正确性）。
    if (!isVisible() && fastSuffix && !PathNormalize::isUncPath(path) && !ArchiveStore::isEntryPath(path)
        && !ArchiveStore::isArchiveFile(path)
        && !isRawFilePath(path) && !ExtraImageLoader::isExtraPath(path)
        && !PsdLoader::isPsdPath(path) && !SvgLoader::isSvgPath(path)
        && !isHeifPath(path)) {
        QImageReader probe(path);
        const QSize probeSize = probe.size();
        m_startupFastPreview = probeSize.isValid() && probeSize.width() > 0
                               && probeSize.height() > 0
                               && probe.supportsOption(QImageIOHandler::ScaledSize);
    }
    // 切换目标即收起旧播放栏、清零旧帧状态；新图 showImage 时再按新图重置。
    syncPlayBarState();
    // 探针：记录「输入时刻」与目标文件名（mode 由 burst 命令设置，默认 load）。
    FlipProbe::input(QFileInfo(path).fileName(), m_flipMode.toUtf8().constData());
    // 快帧目标 = 视口像素：连按时先上缩放解码的快帧顶住体感。
    // preempt=true 时即使旧任务还在解，也立刻在专用池里启动这一张。
    QSize previewSize;
    if (m_canvas) {
        if (!isVisible()) {
            // 启动时恢复的窗口几何可能尚未派发 resizeEvent，先按恢复尺寸排好画布。
            applyChromeLayout();
            previewSize = m_canvas->maximumViewportSize();
        } else {
            previewSize = m_canvas->viewport()->size();
        }
    }
    m_lastPreviewSize = previewSize;
    // S3a（Refs #60）：原生分块 TIFF 且达到阈值的图，改走瓦片引擎：
    //   * 超门限图不再直接 TooLarge，而是先出总览、放大按需读块；
    //   * 144MP 以内的分块金字塔也不再整图展开（记忆体交给瓦片缓存）。
    // 条带 TIFF、非 TIFF、压缩包条目一律不碰，继续走原有安全路径。
    m_pyramid.reset();
    m_pyramidPath.clear();
    m_iccFallbackPath.clear();
    m_pngL0Complete = false;
    m_tileOnDemandL0 = false;
    // #104：换图即作废上一张的提前装源标记（源本身随画布项一起退场）。
    m_provisionalTilePath.clear();
    m_provisionalTile.reset();
    // K3 T4：PNG 首建在飞若被切图打断，置取消令牌让 build() 在 256 行带边界停下。
    if (m_pngCancel) {
        m_pngCancel->store(true);
        m_pngCancel.reset();
    }
    m_pngBuilding = false;
    // #96：换图即清冷开进度（旧图的建层已被取消，进度条不能残留到新图）。
    endColdOpenProgress();
    // S1.5：顺序翻页（preempt=false）先只出视口档预览，不排全量；停手 260ms
    // 或切 100%/放大后由 showImage/zoomChanged 再请求全分辨率。显式跳转仍全量。
    const bool deferFull = !preempt && Config::instance().decodeViewportScaled();
    // K3 T4 分派点（§6.1）：PNG/JPEG/BMP 白名单 + 尺寸阈值。
    // 任一条件不满足 → 落到 requestFull，与 dae7c95 逐字节一致。
    // #53：probe 会 open 文件读头——网络路径上这就是一次 GUI 线程的 SMB 读，
    // 掉线时正好卡在这里。UNC 直接跳过瓦片分派，落普通解码车道（解码在后台线程）。
    const bool useIcc = Config::instance().imageIcc();
    // #94 前置过滤：这两项都是纯内存查询（不碰磁盘），必须排在 probe 之前。
    // probe 会 open 文件读头；压缩包条目与关闭瓦片开关的图压根走不到 openTiledStore，
    // 读了也是白读——机械盘/磁盘忙时这就是一次白卡。
    const bool tileStoreOn = Config::instance().tileStore();
    const bool notArchiveEntry = !ArchiveStore::isEntryPath(path);
    TileRowPump::SourceInfo tileInfo;
    // TIFF 不进这条 PNG/JPEG/BMP 早退探测：分块/条带判定统一在后台 PyramidEngine
    // 完成（避免在 GUI 线程重复开一次 libtiff）。
    if (tileStoreOn && notArchiveEntry && !PathNormalize::isUncPath(path)
        && !PyramidEngine::isTiffPath(path)) {
        tileInfo = TileRowPump::probe(path, useIcc);
    }
    const QSize factsSize = tileInfo.size();
    // TIFF 一律交后台 PyramidEngine 探测：分块 TIFF 走瓦片引擎、条带 TIFF 再在探测
    // 回调里按 stripTileEligible 决定是否流式建层。此处不得把 TIFF 直接送进 openTiledStore，
    // 否则会绕过「PyramidEngine 优先」的唯一分流点，分块 TIFF 也会被误抢。
    if (notArchiveEntry
        && tileStoreOn
        && tileInfo.format != TileRowPump::Format::Tiff
        && tileInfo.eligible
        && RegionProvider::wantsOverview(factsSize, previewSize)
        // #38：低色深 BMP（1/4/8-bit）同样走行泵流式建层，按瓦片门限放行；
        // 24/32-bit BMP 与 PNG/JPEG 维持整图门限（见 TileBuilder::build 的说明）。
        && (tileInfo.format == TileRowPump::Format::Bmp && tileInfo.bmpBitsPerPixel > 0
                && tileInfo.bmpBitsPerPixel <= 8
            ? !DecodeLimits::exceedsTilePipeline(factsSize)
            : !DecodeLimits::exceeds(factsSize))) {
        openTiledStore(path, previewSize, preempt, deferFull, tileInfo, useIcc, probeToken);
        return;
    }
    // S3a：TIFF 的打开/目录扫描/首块试解不能压在 GUI 线程（UNC/OneDrive 会卡）。
    // 先提交后台探测，回调里再决定装瓦片引擎还是回普通解码。
    // 注意：这条分支不看 tileStoreOn（与改造前一致），TIFF 的探测/装源时序零变化。
    if (PyramidEngine::isTiffPath(path) && notArchiveEntry) {
        startPyramidProbe(path, previewSize, preempt, deferFull, probeToken);
        return;
    }
    m_cache->requestFull(path, previewSize, preempt, deferFull);
    if (m_preloadTimer) {
        m_preloadTimer->start();   // 又有输入：空闲预读重新计时
    }
    // 加载反馈（派单 §二）：换图即清失败态；目标还没画面时 200ms 后出等待提示。
    // 首次打开（画布还是空状态）直接在空状态里给提示，不等阈值。
    m_loadFailed = false;
    hideLoadStatus();
    if (m_currentImage.isNull() && m_emptyState) {
        m_emptyState->setStatus(tr("正在打开 %1 …").arg(QFileInfo(path).fileName()), false);
        m_emptyState->update();
    } else if (path != m_displayedPath) {
        startLoadWaitTimer();
    }
}

// 空闲预读：向当前页前后各预读 1 张（双页阅览按跨页 = 2 张），只填缓存不上屏。
// 队列没消化完就再等 300ms —— 预读永远给用户请求让路。
// S3a：瓦片模式判定 + 逻辑尺寸。瓦片项的场景坐标就是原图像素，因此窗口调尺、
// 信息浮层、状态转储都要用原图尺寸，而不是垫底总览的尺寸。
bool MainWindow::pyramidActive() const
{
    return m_pyramid && !m_pyramidPath.isEmpty() && m_pyramidPath == m_currentPath;
}

QSize MainWindow::currentImageLogicalSize() const
{
    if (pyramidActive()) {
        return m_pyramid->info().size();
    }
    // 瓦片冷开早帧：源图尺寸从预览 QImage 的 sourceWidth/sourceHeight 取，
    // 但位图本身仍是稀疏预览；状态栏/100% 标尺不能退回上一张。
    if (!m_tilePreviewPath.isEmpty() && m_tilePreviewPath == m_currentPath
        && m_previewSourceSize.isValid()) {
        return m_previewSourceSize;
    }
    // #73：大图走全览降采样时，画布里的位图比源图小，但文件的真实像素尺寸是
    // 挂在图上的 sourceWidth/sourceHeight。状态栏与 100% 必须按源尺寸报，
    // 否则 32000×9038 会被显示成 2046×578。
    {
        const QString sw = m_currentImage.text(QStringLiteral("soleview/sourceWidth"));
        const QString sh = m_currentImage.text(QStringLiteral("soleview/sourceHeight"));
        if (!sw.isEmpty() && !sh.isEmpty()) {
            const int w = sw.toInt();
            const int h = sh.toInt();
            if (w > 0 && h > 0) {
                return QSize(w, h);
            }
        }
    }
    // SVG 的「原始尺寸」是 intrinsic size，不是按视口栅格化后的位图尺寸——
    // 状态栏/元数据与画布 100% 必须同一口径（Issue #56）。
    if (SvgLoader::isSvgPath(m_currentPath)) {
        const QSize intrinsic = SvgLoader::intrinsicSizeHint(m_currentImage);
        if (!intrinsic.isEmpty()) {
            return intrinsic;
        }
    }
    return m_currentImage.size();
}

void MainWindow::startPyramidProbe(const QString &path, const QSize &previewSize,
                                   bool preempt, bool deferFull, quint64 token)
{
    m_pyramidProbePath = path;
    // 探测期间保持上一张画面；只更新等待提示，不阻塞 GUI。
    m_loadFailed = false;
    hideLoadStatus();
    if (m_currentImage.isNull() && m_emptyState) {
        m_emptyState->setStatus(tr("正在打开 %1 …").arg(QFileInfo(path).fileName()), false);
        m_emptyState->update();
    } else if (path != m_displayedPath) {
        startLoadWaitTimer();
    }

    auto *watcher = new QFutureWatcher<std::shared_ptr<PyramidEngine>>(this);
    connect(watcher, &QFutureWatcher<std::shared_ptr<PyramidEngine>>::finished, this,
            [this, watcher, token, path, previewSize, preempt, deferFull]() {
        const std::shared_ptr<PyramidEngine> engine = watcher->result();
        watcher->deleteLater();
        if (token != m_pyramidProbeToken || path != m_currentPath) {
            return;   // 已切到别的图
        }
        m_pyramidProbePath.clear();
        if (engine && engine->info().hasIcc && engine->isEligibleIgnoringIcc()) {
            // S3a ICC 口径 A：瓦片缓存不烘焙色彩管理，带 ICC 的 TIFF 不接管，
            // 明确提示后回退原有安全路径（超大图会按原 TooLarge 拒绝）。
            m_iccFallbackPath = path;
            m_toast->showMessage(
                tr("该 TIFF 带 ICC 色彩配置，瓦片模式暂不接管，已按原安全路径解码（保留 ICC 处理）"),
                Chrome::Toast::Tone::Warning);
        }
        if (engine && engine->isEligible()) {
            startPyramidLoad(path, engine);
            return;
        }
        // M3 唯一分流点：PyramidEngine 明确不接管（非 tiled / 未达阈值）时，
        // 无金字塔条带 TIFF 走流式瓦片建层；其余一切（含多页/16bit/CMYK/SEPARATE/
        // OJPEG/预乘 alpha/关闭 ICC 的带 ICC 图）原样回落整图。
        // 该 else if 与上面的 PyramidEngine 分支互斥，绝不存在第二个入口。
        if (engine && Config::instance().tileStore()
            && !PathNormalize::isUncPath(path)
            && !ArchiveStore::isEntryPath(path)) {
            const PyramidInfo &pInfo = engine->info();
            const QSize pSize = pInfo.size();
            const bool useIcc = Config::instance().imageIcc();
            // 条带 TIFF 走瓦片管线：巨图按 exceedsTilePipeline 放行（从不整图驻留）。
            if (!DecodeLimits::exceedsTilePipeline(pSize)
                && RegionProvider::wantsOverview(pSize, previewSize)
                && PyramidMath::stripTileEligible(pInfo, useIcc)) {
                TileRowPump::SourceInfo sinfo;
                sinfo.valid = true;
                sinfo.eligible = true;
                sinfo.format = TileRowPump::Format::Tiff;
                sinfo.width = pInfo.width;
                sinfo.height = pInfo.height;
                sinfo.requiredChannels = pInfo.samplesPerPixel == 4 ? 4 : 3;
                sinfo.orientation = int(pInfo.orientation);
                openTiledStore(path, previewSize, preempt, deferFull, sinfo, useIcc,
                               token);
                return;
            }
        }
        // 非分块 / 未达阈值 / 探测失败：回原有普通解码路径。
        m_cache->requestFull(path, previewSize, preempt, deferFull);
        if (m_preloadTimer) {
            m_preloadTimer->start();
        }
    });
    // S2.5：金字塔建层（tiled TIFF 探测 + 层级构建）走 DecodeService 共享工作池的
    // Heavy 车道（与 RAW/EXR/大图全量解码同档，受 qBound(1, cores/2, 4) 约束）。
    watcher->setFuture(DecodeService::instance().submit(DecodeService::Lane::Heavy,
        [path]() -> std::shared_ptr<PyramidEngine> {
        auto engine = PyramidEngine::create(path);
        if (engine) {
            // 引擎在 worker 里创建；移到 GUI 线程，tileReady 才能排队到主线程。
            engine->moveToThread(QCoreApplication::instance()->thread());
        }
        return engine;
    }));
}

void MainWindow::startPyramidLoad(const QString &path,
                                  const std::shared_ptr<PyramidEngine> &engine)
{
    const quint64 token = ++m_pyramidToken;
    // 瓦片页绕过 ImageCache::requestFull：必须在这里作废旧图的在飞预览/全量，
    // 否则普通图 A 的解码晚到会盖回瓦片页 B（目录位与画面错位）。
    m_cache->cancelPending();
    m_pendingSpreadFirst.clear();
    m_pendingSpreadSecond.clear();
    m_previewOnlyPath.clear();
    m_pyramid = engine;
    m_pyramidPath = path;
    const QSize sourceSize = engine->info().size();
    // 分块 TIFF 金字塔只接管 ORIENTATION_TOPLEFT（isEligibleInfo 已拒绝其余），
    // 这里显式归位，防止上一张图的瓦片方向残留到这张。
    m_tileOrientation = 1;
    const int seq = PerfProbe::currentSeq();
    PerfProbe::mark(seq, "pyramid-open",
                    QStringLiteral("%1x%2 levels=%3").arg(sourceSize.width())
                        .arg(sourceSize.height()).arg(engine->info().levels.size())
                        .toUtf8().constData());

    m_loadFailed = false;
    hideLoadStatus();
    if (m_currentImage.isNull() && m_emptyState) {
        m_emptyState->setStatus(tr("正在打开 %1 …").arg(QFileInfo(path).fileName()), false);
        m_emptyState->update();
    } else if (path != m_displayedPath) {
        startLoadWaitTimer();
    }

    auto *watcher = new QFutureWatcher<QImage>(this);
    connect(watcher, &QFutureWatcher<QImage>::finished, this,
            [this, watcher, token, path, engine, sourceSize, seq]() {
        watcher->deleteLater();
        const QImage overview = watcher->result();
        if (token != m_pyramidToken || path != m_currentPath || !m_pyramid
            || m_pyramidPath != path) {
            return;   // 已切到别的图
        }
        if (overview.isNull()) {
            // 不假装能开：总览都拼不出来就退回原有安全路径（TooLarge / 正常解码）。
            // 超整图门限的巨图只保留提示，绝不整图解码（见 fallbackFromTile）。
            PerfProbe::mark(seq, "pyramid-fallback", "overview-null");
            fallbackFromTile(path, sourceSize, seq, QStringLiteral("overview-null"));
            return;
        }
        m_canvas->setPendingTiled(engine, sourceSize);
        showImage(overview, path, false);
        if (!engine->info().hasReduced) {
            m_toast->showMessage(
                tr("该 TIFF 无缩略层，总览为抽样示意；放大可查看原图细节"),
                Chrome::Toast::Tone::Warning);
        }
        updateInfoOverlay();
    });
    // S2.5：金字塔总览层构建走 DecodeService 共享工作池的 Heavy 车道。
    watcher->setFuture(DecodeService::instance().submit(DecodeService::Lane::Heavy, [engine, seq]() {
        return engine->buildOverview(2048, seq);
    }));
}

bool MainWindow::tileManagedActive() const
{
    return m_pyramid && !m_pyramidPath.isEmpty() && m_pyramidPath == m_currentPath
           && dynamic_cast<TileStoreSource *>(m_pyramid.get()) != nullptr;
}

// 瓦片路径的统一回退点：限内图照旧回落整图解码（行为与改造前逐字节一致）；
// 超整图门限的巨图绝不整图解码——12 亿像素的 RGB 反应堆式分配会直接拖死进程，
// 这里只保留屏上的降采样视图，并在状态栏说清楚为什么没有细节。
void MainWindow::fallbackFromTile(const QString &path, const QSize &sourceSize, int seq,
                                  const QString &reason)
{
    // #104：这张图若已提前装源（provisional），建层失败时源停在「全层按需」——
    // 用户仍能缩放浏览，绝不能把它拆掉换成空白/报错页。
    const bool provisional = !m_provisionalTilePath.isEmpty() && m_provisionalTilePath == path;
    m_provisionalTilePath.clear();
    m_provisionalTile.reset();
    m_pngL0Complete = false;
    m_tileOnDemandL0 = false;
    // 建层没成：进度条立刻清零隐藏（失败/取消都不留半格）。
    endColdOpenProgress();
    // 建层没成：屏上若还挂着 1:1 整图，必须先显式丢弃并还额度，再决定怎么回落。
    // 两条分支都要还——限内图马上会重新整图解码，巨图只留降采样视图。
    discardResidualWholeImage(path);
    if (!DecodeLimits::exceeds(sourceSize)) {
        PerfProbe::mark(seq, "tile-fallback", reason.toUtf8().constData());
        m_pyramid.reset();
        m_pyramidPath.clear();
        m_cache->setTileManaged(path, false);
        m_cache->requestFull(path, m_lastPreviewSize, true, false);
        return;
    }
    if (provisional) {
        // 超整图门限 + 已提前装源：保留按需源与画布项，只在状态栏说明建层没成。
        PerfProbe::mark(seq, "tile-fallback-provisional", reason.toUtf8().constData());
        if (m_loadWaitTimer) {
            m_loadWaitTimer->stop();
        }
        showLoadStatus(tr("超大图瓦片未就绪（%1），当前按需解码浏览").arg(reason), true);
        return;
    }
    PerfProbe::mark(seq, "tile-fallback-no-full", reason.toUtf8().constData());
    if (m_loadWaitTimer) {
        m_loadWaitTimer->stop();   // 不再等整图：等待提示没有意义
    }
    m_pyramid.reset();
    m_pyramidPath.clear();
    m_pyramidProbePath.clear();
    m_cache->setTileManaged(path, false);
    if (m_tilePreviewPath == path || (!m_currentImage.isNull() && m_displayedPath == path)) {
        showLoadStatus(tr("超大图瓦片未就绪（%1），当前保留降采样视图").arg(reason), true);
    } else {
        onLoadFailed(path, tr("超大图瓦片打开失败（%1）").arg(reason),
                     LoadErrorCategory::None);
    }
}

// #96 轨道一：整图直出的额度交接口。
// 整图从「解码预留」到「被瓦片源替换 / 失败丢弃 / 窗口关闭」全程必须在账：
// 提前还额度会留下一段「整图仍在内存里、账本却以为没有」的窗口，
// 而那段窗口正好是整套建层里内存最重的时刻。
void MainWindow::releaseWholeImageReserve()
{
    m_wholeImageReserve.reset();   // 删除器幂等释放；未持有时什么都不做
    m_wholeImageReservePath.clear();
    m_wholeImageSize = QSize();
}

// 只动像素、不碰账本：把屏上那张 1:1 整图换成长边 2048 的降采样视图，
// m_sourceImage / m_currentImage / m_originalImage 与画布 QPixmap 的旧整图引用
// 在这一步一起释放。额度由调用方在它之后归还（见 WholeImageGuard::discardThenRelease）。
void MainWindow::dropResidualWholeImagePixels(const QString &path, const QSize &wholeSize)
{
    Q_UNUSED(path);
    int sw = wholeSize.isValid() ? wholeSize.width() : 0;
    if (sw <= 0) {
        sw = m_sourceImage.text(QStringLiteral("soleview/sourceWidth")).toInt();
    }
    if (!m_sourceImage.isNull() && sw > 0 && m_sourceImage.width() >= sw) {
        // 屏上就是那张 1:1 整图：换成长边 2048 的降采样视图再放回去。
        QImage small = m_sourceImage.scaled(QSize(2048, 2048), Qt::KeepAspectRatio,
                                            Qt::SmoothTransformation);
        if (!small.isNull()) {
            small.setText(QStringLiteral("soleview/sourceWidth"), QString::number(sw));
            small.setText(QStringLiteral("soleview/sourceHeight"),
                          m_sourceImage.text(QStringLiteral("soleview/sourceHeight")));
            m_sourceImage = small;
            m_currentImage = small;
            m_originalImage = small;
            m_canvas->setPixmap(QPixmap::fromImage(small), /*fitAfter=*/false);
        }
    }
}

// 建层失败/取消时屏上可能还挂着 1:1 整图。fallbackFromTile 的「保留降采样视图」
// 分支必须真的只留降采样视图：显式把整图降采样换下并还额度，否则那句话是假的，
// 而且额度释放之后整图就成了永久无账驻留。
void MainWindow::discardResidualWholeImage(const QString &path)
{
    if (m_wholeImageReservePath.isEmpty() || m_wholeImageReservePath != path) {
        releaseWholeImageReserve();
        return;
    }
    // 顺序：先换下整图（释放像素），再还额度——R1 的无账窗口在这里被彻底堵死。
    const QSize wholeSize = m_wholeImageSize;
    auto reserve = m_wholeImageReserve;
    m_wholeImageReserve.reset();
    m_wholeImageReservePath.clear();
    m_wholeImageSize = QSize();
    WholeImageGuard::discardThenRelease(
        [this, path, wholeSize]() { dropResidualWholeImagePixels(path, wholeSize); },
        reserve);
}

// 瓦片冷开期间那些「还没装成瓦片项、按普通位图上屏」的帧（JPEG/BMP 早帧、
// 建层末尾 2048 总览）：按 EXIF/TIFF 方向 2/3/4 翻好再上屏。瓦片项本身用
// 项目变换表达方向、像素不动；普通 QPixmap 没有这层变换，只能翻位图副本。
static QImage orientationAdjustedFrame(const QImage &image, int orientation)
{
    if (image.isNull() || orientation < 2 || orientation > 4) {
        return image;
    }
    QTransform t;
    const qreal w = qreal(image.width());
    const qreal h = qreal(image.height());
    if (orientation == 2) {
        t.translate(w, 0.0);
        t.scale(-1.0, 1.0);
    } else if (orientation == 3) {
        t.translate(w, h);
        t.scale(-1.0, -1.0);
    } else {
        t.translate(0.0, h);
        t.scale(1.0, -1.0);
    }
    return image.transformed(t);
}

// #96：把「性能预算档位 + 当前可用物理内存」折成整图直出的字节预算。
// 返回 0 = 本次不直出，一律走单遍流式（不会报错拒开）。
static qint64 wholeImageBudgetFor(const QSize &src){
    const int stored = Config::instance().perfBudgetTier();
    const PerfBudget::Tier tier = stored < 0
        ? PerfBudget::autoTierFor(DecodeService::instance().ledger().totalPhysBytes())
        : PerfBudget::Tier(stored);
    const PerfBudget::Profile profile = PerfBudget::profileFor(tier);
    if (!PerfBudget::wholeImageAllowed(profile, src, MemoryBudgetLedger::availPhysBytes())) {
        return 0;
    }
    return PerfBudget::wholeImageBytes(src);
}

// K3 T4：大图瓦片分派统一入口（§6.2 双状态机）；M1 起同时服务透明 PNG 的
// 4 B/px RGBA 瓦片，M2 起 JPEG/BMP 只换行源，装源/命中/回退路径完全共用。
// token 与 path 双重校验：切图后所有迟到的 onOverview / finished 一律丢弃。
void MainWindow::openTiledStore(const QString &path, const QSize &previewSize,
                                bool preempt, bool deferFull,
                                const TileRowPump::SourceInfo &info, bool useIcc,
                                quint64 token)
{
    Q_UNUSED(preempt);
    Q_UNUSED(deferFull);
    // R1（终审）：上一张的整图直出额度必须等上一张的 1:1 整图真正被换下之后再还。
    // 以前这里一进来就 release，旧图 ~2.3 GB 会在账本上「消失」到新图首帧为止
    //（300 MP 冷开最长十几秒），期间新图自己的 1103 MB 预留照样能被批准，
    // 实际峰值会比账本高出一整张整图。现在顺序由 discardThenRelease 固定：
    // 先把屏上整图降采样换下（释放 m_sourceImage / 画布 QPixmap 引用），再还额度。
    {
        const QString residualPath = m_wholeImageReservePath;
        const QSize wholeSize = m_wholeImageSize;
        auto reserve = m_wholeImageReserve;
        m_wholeImageReserve.reset();
        m_wholeImageReservePath.clear();
        m_wholeImageSize = QSize();
        WholeImageGuard::discardThenRelease(
            [this, residualPath, wholeSize]() {
                dropResidualWholeImagePixels(residualPath, wholeSize);
            },
            reserve);
    }
    // 瓦片页绕过 requestFull：必须先作废旧图在飞预览/全量，否则旧图解码晚到会盖回。
    m_cache->cancelPending();
    m_pendingSpreadFirst.clear();
    m_pendingSpreadSecond.clear();
    m_previewOnlyPath.clear();
    m_pyramidPath = path;   // pyramidActive() 依赖它，否则逻辑尺寸退回 overview 尺寸
    // 瓦片冷开：从建层开始到 installPngTile 装源之间，画布上的早帧/2048 总览
    // 都不是全分辨率；登记为像素动作待完成态。
    m_tilePreviewPath = path;
    m_previewSourceSize = info.size();
    // EXIF/TIFF 方向 2/3/4：像素照旧原样建瓦片，显示层用项目变换镜像/180°。
    m_tileOrientation = (info.orientation >= 2 && info.orientation <= 4)
                            ? info.orientation : 1;
    m_provisionalTilePath.clear();
    m_provisionalTile.reset();
    m_loadFailed = false;
    hideLoadStatus();
    if (m_currentImage.isNull() && m_emptyState) {
        m_emptyState->setStatus(tr("正在打开 %1 …").arg(QFileInfo(path).fileName()), false);
        m_emptyState->update();
    } else if (path != m_displayedPath) {
        startLoadWaitTimer();
    }

    const QFileInfo fi(path);
    TileStore::Key key;
    key.canonicalPath = fi.canonicalFilePath();
    key.sizeBytes = fi.size();
    key.mtimeSec = fi.lastModified().toSecsSinceEpoch();
    TileStore::Manifest manifest;
    QElapsedTimer tileLoadClock;
    tileLoadClock.start();
    bool hit = false;
    bool loaded = TileStore::load(key, &manifest);
    // 命中判据统一走 TileStore::manifestReadyForHit：PNG 通道数未知（0），要求
    // alphaChecked 且 channels∈{3,4}；JPEG/BMP 静态 3。旧版本 RGB 缓存没有
    // alphaChecked 必须重验。
    const int requiredChannels = info.requiredChannels;
    hit = loaded && TileStore::manifestReadyForHit(manifest, requiredChannels);
    const bool staleAlphaHit = loaded && !hit && manifest.complete
                               && info.format == TileRowPump::Format::Png
                               && info.pngColorType == 6 && !manifest.alphaChecked;
    const qint64 hitLoadMs = tileLoadClock.elapsed();
    const int seq = PerfProbe::currentSeq();
    if (staleAlphaHit) {
        PerfProbe::mark(seq, "tile-store-stale-alpha", "rebuild");
    }
    PerfProbe::mark(seq, "tile-open",
                    QStringLiteral("%1x%2 hit=%3").arg(info.width).arg(info.height)
                        .arg(hit ? 1 : 0).toUtf8().constData());

    if (hit) {
        // ② 二次打开：Heavy 读 overview.png（target ≤30ms），GUI 回投装源。
        QElapsedTimer ovClock;
        ovClock.start();
        auto *watcher = new QFutureWatcher<QImage>(this);
        connect(watcher, &QFutureWatcher<QImage>::finished, this,
                [this, watcher, token, path, key, manifest, seq,
                 hitLoadMs, ovClock]() {
            watcher->deleteLater();
            if (token != m_pyramidProbeToken || path != m_currentPath) {
                return;   // 已切到别的图
            }
            const QImage overview = watcher->result();
            if (overview.isNull()) {
                // 命中分支的源图尺寸在 manifest 里（info.size() 就是 manifest.source）。
                fallbackFromTile(path, manifest.source, seq,
                                 QStringLiteral("overview-unreadable"));
                return;
            }
            // A9：tile-store-hit 移到 installPngTile 的 warm 回投之后打，
            // 这样 detail 里的 warm_ms 是实测值（命中分支只传 load/ov）。
            installPngTile(path, key, manifest, seq, /*warm=*/true,
                           hitLoadMs, ovClock.elapsed());
        });
        watcher->setFuture(DecodeService::instance().submit(DecodeService::Lane::Heavy,
            [key]() -> QImage {
                TileStore::touch(key);   // 命中刷新 LRU lastUsed，后台车道不挡 A9
                QImageReader reader(TileStore::storeDir(key)
                                    + QStringLiteral("/overview.png"));
                return reader.canRead() ? reader.read() : QImage();
            }));
        return;
    }

    // ① 首开：异步建层，overview 一解出就上屏（不等落盘），建完再装源。
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    m_pngCancel = cancel;
    m_pngBuilding = true;
    // #96：冷开进度条从这个事实起点开始计时（250 ms 后仍没完成才出现）。
    beginColdOpenProgress(path);
    auto errPtr = std::make_shared<QString>();
    // 在 GUI 线程创建回投桥，保证 invokeMethod 投到 GUI 事件循环而不是 Heavy 线程。
    PngBuildBridge *bridge = pngBuildBridge();
    auto *watcher = new QFutureWatcher<bool>(this);
    connect(watcher, &QFutureWatcher<bool>::finished, this,
            [this, watcher, token, path, key, seq, errPtr, cancel, requiredChannels,
             info]() {
        watcher->deleteLater();
        if (m_closing || token != m_pyramidProbeToken || path != m_currentPath) {
            return;
        }
        m_pngBuilding = false;
        m_pngCancel.reset();
        // 建层结束（成功/失败/取消/忙）：进度条立刻清零隐藏，绝不残留到下一次打开。
        endColdOpenProgress();
        if (!watcher->result()) {
            if (*errPtr == QLatin1String("cancelled")) {
                return;   // 切图作废：不发错误页
            }
            if (*errPtr == QLatin1String("busy")) {
                PerfProbe::mark(seq, "tile-build", "busy-poll");
                // 300ms 轮询 manifest，上限 20s（覆盖 10.4s 建层 + 余量）。
                auto *timer = new QTimer(this);
                auto elapsed = std::make_shared<int>(0);
                connect(timer, &QTimer::timeout, this,
                        [this, timer, elapsed, token, path, key, seq, requiredChannels,
                         info]() {
                    *elapsed += 300;
                    if (m_closing || token != m_pyramidProbeToken || path != m_currentPath) {
                        timer->stop();
                        timer->deleteLater();
                        return;
                    }
                    TileStore::Manifest polled;
                    // 与命中分支同一口径：旧 RGBA 缓存未验 alpha 不算就绪，
                    // 继续轮询，等对端重建写出 alphaChecked=true 或超时回落。
                    const bool ready = TileStore::load(key, &polled)
                                       && TileStore::manifestReadyForHit(
                                              polled, requiredChannels);
                    if (ready || *elapsed >= 20000) {
                        timer->stop();
                        timer->deleteLater();
                        if (ready) {
                            installPngTile(path, key, polled, seq, /*warm=*/true);
                        } else {
                            PerfProbe::mark(seq, "tile-build", "busy-timeout");
                            fallbackFromTile(path, info.size(), seq,
                                             QStringLiteral("busy-timeout"));
                        }
                    }
                });
                timer->start(300);
                return;
            }
            fallbackFromTile(path, info.size(), seq, *errPtr);
            return;
        }
        TileStore::Manifest built;
        if (!TileStore::load(key, &built) || !built.complete) {
            fallbackFromTile(path, info.size(), seq, QStringLiteral("manifest-missing"));
            return;
        }
        // 首建完成的可观测证据：levels + L0 是否全量（超单图上限/按需层时 l0=0）
        // + 从哪一层开始全量落盘（min_disk>0 表示更细的层走源条带按需解码）。
        PerfProbe::mark(seq, "tile-build",
                        QStringLiteral("levels=%1 l0=%2 channels=%3 min_disk=%4")
                            .arg(built.levels.size())
                            .arg(built.l0Complete ? 1 : 0)
                            .arg(built.channels)
                            .arg(built.minDiskLevel)
                            .toUtf8().constData());
        installPngTile(path, key, built, seq, /*warm=*/true);
    });
    // #96 轨道一：预算内直接 1:1 整图上屏；超预算时 build 不回调它，行为与原来
    // 完全一致（仍是 2048 全览首帧）。预算只读配置与内存读数，在 GUI 线程算即可。
    const qint64 wholeBudget = wholeImageBudgetFor(info.size());
    watcher->setFuture(DecodeService::instance().submit(DecodeService::Lane::Heavy,
        [bridge, path, token, cancel, errPtr, useIcc, previewSize, seq, wholeBudget,
         info, key, guard = QPointer<MainWindow>(this)]() -> bool {
            // onOverview / onWholeImage 运行在 Heavy 车道：只做 queued 回投，禁止触碰 QWidget。
            return TileBuilder::build(path, cancel.get(), errPtr.get(),
                [bridge, guard, path, token, seq, info, key, useIcc, wholeBudget](
                    const QImage &overview) {
            QMetaObject::invokeMethod(bridge, [guard, path, token, seq, overview, info, key,
                                               useIcc, wholeBudget]() {
                if (guard.isNull() || guard->m_closing) {
                    return;   // 窗口已关闭/析构：晚到首屏直接丢弃
                }
                if (token != guard->m_pyramidProbeToken || path != guard->m_currentPath) {
                    return;   // 首屏在飞期间已切图
                }
                const QString previewKind = overview.text(QStringLiteral("soleview/previewKind"));
                const bool earlyFrame = !previewKind.isEmpty();
                // 冷 miss 早帧（条带 TIFF 稀疏 / JPEG 缩解 / BMP 抽样）：单独记一条，
                // 和最终全量 show-full 分开看。
                if (earlyFrame) {
                    PerfProbe::mark(seq, "tile-preview",
                                    QStringLiteral("%1x%2 kind=%3 rows=%4")
                                        .arg(overview.width()).arg(overview.height())
                                        .arg(previewKind)
                                        .arg(overview.text(QStringLiteral("soleview/previewRows")))
                                        .toUtf8().constData());
                    // #104 阶段二：只有条带 TIFF 提前装源——按需层解码依赖条带 TIFF
                    // 行泵，JPEG / BMP 的早帧只显示，建层完成再由 installPngTile 装源。
                    if (previewKind == QLatin1String("tiff-sparse")
                        && wholeBudget == 0 && guard->m_provisionalTilePath.isEmpty()
                        && guard->installProvisionalTile(path, key, info, overview, useIcc,
                                                          seq)) {
                        return;
                    }
                }
                // 已提前装源的图：建层末尾那张 2048 总览由 installPngTile 的 adopt 分支
                // 统一上屏。这里再 showImage 一次会把刚装好的瓦片项拆掉、闸门白顶一场。
                if (!guard->m_provisionalTilePath.isEmpty()
                    && guard->m_provisionalTilePath == path) {
                    return;
                }
                guard->m_canvas->setTileRequestsEnabled(false);
                guard->m_cache->setTileManaged(path, false);   // overview 帧不是瓦片源
                if (earlyFrame) {
                    // 早帧：只显示，不写 m_sourceImage/m_currentImage。
                    guard->showTilePreview(overview, path);
                } else {
                    // 既有末尾 2048 总览：仍走完整装图（此时 m_tilePreviewPath 还在，
                    // 像素动作继续被拦住，直到 installPngTile 装好瓦片源）。
                    guard->showImage(overview, path, /*preview=*/false);
                }
            }, Qt::QueuedConnection);
        }, useIcc, previewSize,
                [bridge, guard, path, token, seq](
                    const QImage &whole,
                    const std::shared_ptr<TileBuilder::WholeImageReserve> &reserve) {
            // 令牌随整图一起进 queued lambda：build() 返回后额度仍挂在账本上，直到
            // 这里完成接管（showImage 把整图交给显示/主帧口径）才显式释放。
            // 提前 return（窗口已关 / 已切图）与 lambda 根本没被投递的出口，都由令牌
            // 删除器兜底释放，原子交换保证恰好一次。
            QMetaObject::invokeMethod(bridge, [guard, path, token, seq, whole, reserve]() {
                if (guard.isNull() || guard->m_closing) {
                    return;
                }
                if (token != guard->m_pyramidProbeToken || path != guard->m_currentPath) {
                    return;   // 首屏在飞期间已切图
                }
                PerfProbe::mark(seq, "tile-whole-image",
                                QStringLiteral("%1x%2 mib=%3")
                                    .arg(whole.width()).arg(whole.height())
                                    .arg(qint64(whole.sizeInBytes()) / (1024 * 1024))
                                    .toUtf8().constData());
                // 1:1 整图首帧：像素动作仍被 m_tilePreviewPath 拦住，直到 installPngTile
                // 装好瓦片源后释放整图。
                guard->m_canvas->setTileRequestsEnabled(false);
                guard->m_cache->setTileManaged(path, false);
                // 接管：令牌交给窗口持有，整图在屏期间额度一直在账。installPngTile
                // 换上瓦片源、fallbackFromTile 丢弃整图、切图、关窗这四个出口各自
                // 还一次（删除器幂等，绝不二次释放）。
                guard->releaseWholeImageReserve();
                guard->m_wholeImageReserve = reserve;
                guard->m_wholeImageReservePath = path;
                guard->m_wholeImageSize = whole.size();
                guard->showImage(whole, path, /*preview=*/false);
            }, Qt::QueuedConnection);
        }, wholeBudget,
                // #96 冷开进度：worker 线程里只把整数 queued 回投，GUI 线程再更新胶囊。
                [bridge, guard, path, token](int percent) {
            QMetaObject::invokeMethod(bridge, [guard, path, token, percent]() {
                if (guard.isNull() || guard->m_closing) {
                    return;
                }
                if (token != guard->m_pyramidProbeToken || path != guard->m_currentPath) {
                    return;   // 已切图：迟到进度一律丢弃
                }
                guard->updateColdOpenProgress(percent);
            }, Qt::QueuedConnection);
        });
    }));
}

// A9：只预测倍率，不改画布。与 showImage(..., fitAfter=true) 的适配分支同口径：
// 锁缩放/保存的视口状态/首次 100% 优先，再按 m_zoomMode（原始/适合宽度/适合窗口）。
// HDR 原地换帧、全分辨率升级、无边框查看不出现在 PNG 瓦片首次装源路径，回退当前
// 倍率兜底（不会比用旧图场景坐标更差）。
qreal MainWindow::projectedTileZoom(const QString &path, const QSize &sourceSize) const
{
    if (!m_canvas || sourceSize.isEmpty() || m_canvas->effectiveZoom() <= 0.0) {
        return -1.0;
    }
    const QSize vp = m_canvas->viewportSize();
    if (vp.isEmpty()) {
        return -1.0;
    }
    const qreal fitWindow = qMin(qreal(vp.width()) / qreal(sourceSize.width()),
                                 qreal(vp.height()) / qreal(sourceSize.height()));
    // fitToWindowGeom 的「拉伸小图像」上限：默认关时小于窗口的图保持 100%。
    const qreal fitCapped = m_canvas->stretchSmall() ? fitWindow
                                                     : qMin<qreal>(1.0, fitWindow);
    const qreal fitWidth = qMax(1.0, qreal(vp.width())) / qreal(sourceSize.width());

    if ((m_hdrRefreshPath == path && m_displayedPath == path)
        || m_pendingPixelUpgrade || m_pictureBorderless.has_value()) {
        return m_canvas->effectiveZoom();
    }
    if (m_zoomLocked && !m_firstImage) {
        return m_canvas->effectiveZoom();   // showImage 沿用上一张倍率
    }
    QString savedState;
    if (Config::instance().saveZoomState() && !m_zoomLocked) {
        savedState = Config::instance().savedViewState(path);
    }
    if (savedState == QLatin1String("width")) {
        return fitWidth;
    }
    if (savedState == QLatin1String("fit")) {
        return fitCapped;
    }
    if (!savedState.isEmpty() && savedState.toDouble() > 0.0) {
        return savedState.toDouble();
    }
    if (m_firstImage && Config::instance().defaultZoom() == QLatin1String("actual")) {
        return 1.0;
    }
    switch (m_zoomMode) {
    case 0:  return 1.0;        // 100%
    case 2:  return fitWidth;   // 适合宽度
    case 1:
    default: return fitCapped;  // 适合窗口
    }
}

// 装源公共接线：命中/首建（installPngTile）与冷开提前装源（installProvisionalTile）
// 共用同一份，杜绝「两条路径两套失效口径」。
void MainWindow::wireTileSource(const std::shared_ptr<TileStoreSource> &src, int seq)
{
    // K5：瓦片优先淘汰器，复用 ImageCache 的同款线程口径（跨线程投递，不 Blocking）。
    DecodeService::instance().ledger().setTileEvictor(
        [guard = QPointer<MainWindow>(this)](qint64 needBytes) -> qint64 {
        if (guard.isNull()) {
            return 0;
        }
        if (QThread::currentThread() == guard->thread()) {
            return guard->evictTiles(needBytes);
        }
        QMetaObject::invokeMethod(guard, [guard, needBytes]() {
            if (!guard.isNull()) {
                guard->evictTiles(needBytes);
            }
        }, Qt::QueuedConnection);
        return 0;
    });
    // A8：瓦片读失败只在状态栏提示，绝不发 loadFailed / 清画面
    // （TiledImageItem::paint 的总览垫底仍在，失败块处不是空白）。
    connect(src.get(), &ITileSource::tileFailed, this, [this](int, int, int) {
        showLoadStatus(tr("部分瓦片读取失败"), /*error=*/true);
    });
    // A10②：连续坏块达到阈值后，后台按「键 + 建层时间」精确失效这一代缓存。
    // 失效提交点是持久墓碑，删目录失败/锁占用也不再命中带毒 manifest；
    // 墓碑写入失败才做有界重试（最多 3 次），确认成功后本源才停止读盘。
    connect(src.get(), &TileStoreSource::generationCorrupted, this,
            [this, seq, weak = std::weak_ptr<TileStoreSource>(src)](
                const QString &canonicalPath, qint64 sizeBytes,
                qint64 mtimeSec, qint64 builtAt) {
        TileStore::Key badKey;
        badKey.canonicalPath = canonicalPath;
        badKey.sizeBytes = sizeBytes;
        badKey.mtimeSec = mtimeSec;
        const QByteArray detail = QStringLiteral("builtAt=%1").arg(builtAt).toUtf8();
        PerfProbe::mark(seq, "tile-invalidate", detail.constData());
        QPointer<MainWindow> guard(this);
        auto attempts = std::make_shared<int>(0);
        auto runAttempt = std::make_shared<std::function<void()>>();
        *runAttempt = [guard, seq, weak, badKey, builtAt, detail, attempts, runAttempt]() {
            ++*attempts;
            DecodeService::instance().submit(DecodeService::Lane::Background,
                [guard, seq, weak, badKey, builtAt, detail, attempts, runAttempt]() {
                const bool ok = TileStore::invalidateGeneration(badKey, builtAt);
                QMetaObject::invokeMethod(guard.data(),
                    [guard, seq, weak, ok, detail, attempts, runAttempt]() {
                    if (guard.isNull()) {
                        return;
                    }
                    if (ok) {
                        if (auto s = weak.lock()) {
                            s->confirmGenerationInvalidated();
                        }
                        PerfProbe::mark(seq, "tile-invalidate-done", detail.constData());
                        return;
                    }
                    if (*attempts < 3) {
                        PerfProbe::mark(seq, "tile-invalidate-retry",
                                        QByteArray::number(*attempts).constData());
                        QTimer::singleShot(*attempts == 1 ? 500 : 1500, guard,
                                           [runAttempt]() { (*runAttempt)(); });
                    } else {
                        PerfProbe::mark(seq, "tile-invalidate-failed", detail.constData());
                    }
                }, Qt::QueuedConnection);
            });
        };
        (*runAttempt)();
    });
}

// #104 阶段二：条带 TIFF 冷开提前装源。
// 建层还在跑，先拿稀疏预览当垫底帧把 TileStoreSource 装上——磁盘闸门顶到「全层按需」，
// 一行磁盘都不碰：既不会读到半写瓦片，也不会把「还没写」误记成坏块（A10②）。
// 建层完成时由 installPngTile 的 adopt 分支换上真清单并放行磁盘读，源不重建、
// 画布项不重建，用户在 provisional 期手动缩放/平移的视口原样保住。
bool MainWindow::installProvisionalTile(const QString &path, const TileStore::Key &key,
                                        const TileRowPump::SourceInfo &info,
                                        const QImage &preview, bool useIcc, int seq)
{
    if (preview.isNull() || !info.size().isValid()
        || (info.requiredChannels != 3 && info.requiredChannels != 4)) {
        return false;
    }
    // 临时清单的几何必须与 TileBuilder::commitBuild 写出的那份逐层一致（同一套纯函数），
    // 否则 adoptBuiltManifest 会拒绝换清单；这里只是把同一口径提前算一遍。
    TileStore::Manifest provisional;
    provisional.key = key;
    provisional.source = info.size();
    const int levels = TileBuilder::levelCountFor(info.size());
    for (int l = 0; l < levels; ++l) {
        const QSize ls = TileBuilder::levelSize(info.size(), l);
        TileStore::LevelDesc d;
        d.width = ls.width();
        d.height = ls.height();
        d.cols = (d.width + TileStore::kTileSize - 1) / TileStore::kTileSize;
        d.rows = (d.height + TileStore::kTileSize - 1) / TileStore::kTileSize;
        provisional.levels.append(d);
    }
    provisional.channels = info.requiredChannels;
    provisional.minDiskLevel = 0;   // 真值在建层完成时才定；此刻由 holdDiskLevels 顶着
    provisional.complete = false;
    provisional.l0Complete = false;

    auto src = std::make_shared<TileStoreSource>(key, provisional, preview, seq);
    src->setUseIcc(useIcc);
    src->holdDiskLevels();   // 必须在启用瓦片请求之前：TiledImageItem 构造即启用
    wireTileSource(src, seq);
    m_pyramid = src;
    m_pyramidPath = path;
    m_pngL0Complete = false;
    // provisional 期 L0 永远按需：zoom 门绝不能去请求一张整图。
    m_tileOnDemandL0 = true;
    m_cache->setTileManaged(path, true);
    m_provisionalTilePath = path;
    m_provisionalTile = src;

    // 稀疏早帧仍按「仅显示」上屏（不写 m_sourceImage/m_currentImage，保存/复制/旋转
    // 继续被 m_tilePreviewPath 拦住），但画布装的是瓦片项：setPendingTiled 之后
    // showImage 的预览分支会让 setPixmap 走 installTiled，而不是普通位图。
    m_loadFailed = false;
    // 画面已上屏：等待提示必须撤掉（updateLoadWait 会因为 pyramidActive() 为真
    // 判定「还在打开」，不主动停表就会在 200ms 后弹一条「正在打开第 N 张」）。
    if (m_loadWaitTimer) {
        m_loadWaitTimer->stop();
    }
    hideLoadStatus();
    m_canvas->setPendingTiled(src, info.size(), m_tileOrientation);
    showImage(preview, path, /*preview=*/true);
    // 预览分支不写视口基线；commit 时要靠它判断「用户在 provisional 期手动调过视口」。
    m_canvas->noteFitBaseline();
    updateInfoOverlay();
    PerfProbe::mark(seq, "tile-provisional",
                    QStringLiteral("%1x%2 levels=%3 channels=%4")
                        .arg(info.width).arg(info.height).arg(levels)
                        .arg(provisional.channels).toUtf8().constData());
    return true;
}

// 命中/首建成功统一装源：overview 垫底 → 切源保视口 → 视口块预热。
void MainWindow::installPngTile(const QString &path, const TileStore::Key &key,
                                const TileStore::Manifest &manifest, int seq, bool warm,
                                qint64 storeLoadMs, qint64 overviewMs)
{
    // #104 阶段二：这张图冷开时已经提前装源（provisional）。不重建源、不重建画布项，
    // 只把临时清单换成真正落盘的清单并放行磁盘读；垫底帧同时换成真 2048 总览。
    if (!m_provisionalTilePath.isEmpty() && m_provisionalTilePath == path) {
        std::shared_ptr<TileStoreSource> prov = m_provisionalTile.lock();
        m_provisionalTilePath.clear();
        m_provisionalTile.reset();
        if (prov && m_pyramid.get() == prov.get() && prov->adoptBuiltManifest(manifest)) {
            QImage builtOverview;
            QImageReader builtReader(TileStore::storeDir(key)
                                     + QStringLiteral("/overview.png"));
            if (builtReader.canRead()) {
                builtOverview = builtReader.read();
            }
            if (!builtOverview.isNull()) {
                scheduleTileStoreMaintenance();
                m_pngL0Complete = manifest.l0Complete;
                m_tileOnDemandL0 = manifest.minDiskLevel > 0;
                // provisional 期用户手动缩放/平移过：装源时按快照还原，绝不先 fit 再跳。
                const bool adjusted = m_canvas->armViewportRestoreIfAdjusted();
                m_canvas->setPendingTiled(prov, manifest.source, m_tileOrientation);
                // 非预览分支：m_displayedPyramid 为真 → clearTilePreviewState()，
                // 像素动作正是在这个 commit 点放开（早帧「仅显示」语义到此结束）。
                showImage(builtOverview, path, /*preview=*/false, /*fitAfter=*/!adjusted);
                if (m_zoomActualPending && path == m_currentPath && m_displayedPyramid) {
                    m_zoomActualPending = false;
                    setZoomMode(0);
                }
                updateInfoOverlay();
                PerfProbe::mark(seq, "tile-provisional-commit",
                                QStringLiteral("levels=%1 l0=%2 min_disk=%3")
                                    .arg(manifest.levels.size())
                                    .arg(manifest.l0Complete ? 1 : 0)
                                    .arg(manifest.minDiskLevel).toUtf8().constData());
                return;
            }
        }
        // 换清单失败（几何不一致/源已被换掉）或真总览读不出来：退回下面的整源重建路径。
    }
    // #96 补充条款 2（编辑态守卫）：后台建盘期间，屏上的 1:1 整图已经可以被编辑
    //（整图一上屏就清了预览态，旋转/翻转/反相/Gamma 都不再被拦）。这时后台虽然
    // 把原图瓦片落好了盘，也绝不能强切回原图瓦片——那会把用户正在看的编辑结果
    // 冲掉。缓存静默留给下次热开，整图与它的额度原样保留（不泄漏、不下溢）。
    if (m_wholeImageReservePath == path && m_wholeImageReserve) {
        WholeImageGuard::EditState state;
        state.netRotation = m_netRotation;
        state.flipH = m_flipH;
        state.flipV = m_flipV;
        state.negative = m_negative;
        state.gamma = m_gamma;
        state.effect = m_effect;
        state.sourceSize = m_sourceImage.size();
        state.wholeSize = m_wholeImageSize;
        if (WholeImageGuard::hasPixelEdits(state)) {
            PerfProbe::mark(seq, "tile-install-skip-edited",
                            QStringLiteral("whole=%1x%2 edited=1")
                                .arg(m_wholeImageSize.width())
                                .arg(m_wholeImageSize.height())
                                .toUtf8().constData());
            if (m_loadWaitTimer) {
                m_loadWaitTimer->stop();
            }
            hideLoadStatus();
            endColdOpenProgress();
            if (m_toast) {
                m_toast->showMessage(tr("已保留当前编辑，瓦片缓存将在下次打开时生效"),
                                     Chrome::Toast::Tone::Info);
            }
            return;
        }
    }
    QImage overview;
    QImageReader reader(TileStore::storeDir(key) + QStringLiteral("/overview.png"));
    if (reader.canRead()) {
        overview = reader.read();
    }
    if (overview.isNull()) {
        // overview 缺失/损坏：源图尺寸只能取 manifest.source；限内图现场补一帧整图，
        // 超整图门限的巨图不整图解码（见 fallbackFromTile）。
        fallbackFromTile(path, manifest.source, seq, QStringLiteral("overview-unreadable"));
        return;
    }
    scheduleTileStoreMaintenance();   // A11：二次打开命中 / 首建完成后 2s 延迟 prune
    const QSize sourceSize = manifest.source;
    auto src = std::make_shared<TileStoreSource>(key, manifest, overview, seq);
    // 按需层（level < minDiskLevel）在运行时现解，颜色口径必须与建层一致：
    // 建层逐带做过 ICC→sRGB，这里每块小瓦片也要按同开关转换（关 ICC 的视图必须照办）。
    src->setUseIcc(Config::instance().imageIcc());
    m_pyramid = src;
    m_pyramidPath = path;
    wireTileSource(src, seq);
    m_pngL0Complete = manifest.l0Complete;
    // 按需层模式：L0 与更细的层压根不在磁盘上，zoomChanged 绝不能再去请求整图。
    m_tileOnDemandL0 = manifest.minDiskLevel > 0;
    m_cache->setTileManaged(path, true);

    // K3 §12.2：装源前检测首建窗口内用户是否已手动缩放/平移。
    // A9：arm 必须在 showImage 之前；warm 期间画布内容不变，所以提前到派 warm
    // 之前调一次，两条路径共用同一个 adjusted，不再各自调用。
    const bool adjusted = m_canvas->armViewportRestoreIfAdjusted();
    const quint64 token = m_pyramidProbeToken;

    // A9 one-shot 门：warm 未回投（且未超时）前绝不 setPendingTiled/showImage，
    // 保证首帧 paint 就带视口块；切图/换图作废时什么都不做，也不覆盖新 m_pyramid。
    struct WarmGate {
        bool shown = false;
        QTimer *timer = nullptr;
    };
    auto gate = std::make_shared<WarmGate>();
    const auto stillValid = [this, token, path, src]() {
        return token == m_pyramidProbeToken && path == m_currentPath
               && m_pyramid.get() == src.get();
    };
    const auto commit = [this, src, overview, path, sourceSize, adjusted,
                         gate, stillValid]() {
        if (gate->shown || !stillValid()) {
            return;
        }
        gate->shown = true;
        if (gate->timer) {
            gate->timer->stop();
            gate->timer->deleteLater();
            gate->timer = nullptr;
        }
        m_canvas->setPendingTiled(src, sourceSize, m_tileOrientation);
        showImage(overview, path, /*preview=*/false, /*fitAfter=*/!adjusted);
        // 瓦片源已装好，画布上换成 overview + 瓦片：整图直出那份 1:1 位图此刻被
        // 替换掉，额度才能还。早还（build 返回时）会留下无账窗口，晚还会多占一份。
        releaseWholeImageReserve();
        // 早帧期间用户按过 100%：瓦片源已装好，现在把 100% 意图兑现到源图，
        // 而不是让 installTiled 的 fit/restore 把意图吃掉。
        if (m_zoomActualPending && path == m_currentPath && m_displayedPyramid) {
            m_zoomActualPending = false;
            setZoomMode(0);
        }
        updateInfoOverlay();
    };
    // 命中分支传 load/ov；detail 固定五字段，warm_ms 由回投时的实测值补齐。
    const auto markStoreHit = [this, seq, manifest, storeLoadMs, overviewMs](qint64 warmMs) {
        if (overviewMs < 0) {
            return;   // 首建成功/轮询命中：今天就不打 tile-store-hit
        }
        PerfProbe::mark(seq, "tile-store-hit",
                        QStringLiteral("levels=%1 l0=%2 load_ms=%3 ov_ms=%4 warm_ms=%5")
                            .arg(manifest.levels.size())
                            .arg(manifest.l0Complete ? 1 : 0)
                            .arg(storeLoadMs).arg(overviewMs).arg(warmMs)
                            .toUtf8().constData());
    };

    if (!warm || !src || src->info().levels.isEmpty()) {
        // 今天没有 warm=false 的调用方；保留同步上屏口径，避免将来误用成空白。
        markStoreHit(/*warmMs=*/-1);
        commit();
        return;
    }

    // A9：showImage 落定后才会真正上屏（installTiled 重置 transform 再 fit/restore，
    // showImage 再按 savedState/适配模式设倍率）。warm 先于 showImage，不能用当前
    // 画布（上一张图、另一套场景坐标）的 visibleSceneRect/effectiveZoom 算层与块。
    // 按目标倍率 + 目标中心在新图场景坐标（= 原图像素坐标）投影可视矩形。
    qreal targetZoom = -1.0;
    QPointF centerNorm(0.5, 0.5);
    if (adjusted) {
        // installTiled 走 restoreViewport：用同一换算公式还原倍率与视口中心。
        const ImageCanvas::ViewportSnapshot snap = m_canvas->pendingRestoreViewport();
        targetZoom = ImageCanvas::visualScaleAfterRestore(
            snap.scale, snap.oldGeomWidth, sourceSize.width(), m_canvas->effectiveZoom());
        if (snap.centerNorm.x() >= 0.0 && snap.centerNorm.y() >= 0.0) {
            centerNorm = snap.centerNorm;
        }
    } else {
        targetZoom = projectedTileZoom(path, sourceSize);
    }
    if (targetZoom <= 0.0) {
        // 视口还没尺寸/倍率异常：退到当前倍率，至少不除零、不空 warm。
        targetZoom = m_canvas->effectiveZoom() > 0.0 ? m_canvas->effectiveZoom() : 1.0;
    }
    const QSize vp = m_canvas->viewportSize();
    const qreal vw = qreal(vp.width()) / targetZoom;
    const qreal vh = qreal(vp.height()) / targetZoom;
    const QPointF c(centerNorm.x() * sourceSize.width(),
                    centerNorm.y() * sourceSize.height());
    const QRectF exposed(c.x() - vw / 2.0, c.y() - vh / 2.0, vw, vh);
    const int level = PyramidMath::chooseLevel(src->info().levels,
                                               sourceSize.width(), targetZoom);
    const PyramidLevel &lv = src->info().levels.at(level);
    const PyramidMath::TileSpan span =
        PyramidMath::visibleTileSpan(lv, exposed, sourceSize);

    auto warmClock = std::make_shared<QElapsedTimer>();
    warmClock->start();

    // 250ms 兜底：按实测 warm_ms 打 tile-warm-timeout，立即按今天的方式上屏
    // （overview 垫底 + 后台补块）。warm 继续在 Heavy 跑，不取消、不重试。
    gate->timer = new QTimer(this);
    gate->timer->setSingleShot(true);
    connect(gate->timer, &QTimer::timeout, this,
            [this, gate, warmClock, seq, stillValid, commit, markStoreHit]() {
        // 兜底先到：仍按实测 warm_ms 补齐 tile-store-hit 的 detail 五字段。
        // gate->shown 防御已 onScreen 的极快回投（timeout 事件可能已排队）。
        if (gate->shown || !stillValid()) {
            return;   // 已上屏/已切图：不打点、不上屏
        }
        const qint64 warmMs = warmClock->elapsed();
        PerfProbe::mark(seq, "tile-warm-timeout",
                        QStringLiteral("warm_ms=%1").arg(warmMs)
                            .toUtf8().constData());
        markStoreHit(warmMs);
        commit();
    });

    auto *watcher = new QFutureWatcher<void>(this);
    connect(watcher, &QFutureWatcher<void>::finished, this,
            [this, watcher, gate, warmClock, seq, stillValid, commit, markStoreHit]() {
        watcher->deleteLater();
        // 超时已上屏 / 已切图：不再打点、不再上屏，更不许覆盖新 m_pyramid。
        if (gate->shown || !stillValid()) {
            return;
        }
        const qint64 warmMs = warmClock->elapsed();
        if (watcher->isCanceled() || warmMs > 250) {
            PerfProbe::mark(seq, "tile-warm-timeout",
                            QStringLiteral("warm_ms=%1").arg(warmMs)
                                .toUtf8().constData());
            markStoreHit(warmMs);   // 回投也超时：同样补齐 hit 打点
            commit();
            return;
        }
        markStoreHit(warmMs);
        commit();
    });
    gate->timer->start(250);   // 先武装兜底再派活，避免极快回投漏判
    watcher->setFuture(DecodeService::instance().submit(DecodeService::Lane::Heavy,
        [src, level, span]() { src->warmViewport(level, span, src); }));
}

qint64 MainWindow::evictTiles(qint64 needBytes)
{
    return m_pyramid ? m_pyramid->trimTileCache(needBytes) : 0;
}

void MainWindow::scheduleTileStoreMaintenance()
{
    // A11：遍历 rootDir 的 pruneTo 只在后台车道做，绝不阻塞打开/读块路径。
    // Boxed lambda 让「打开完成 2s」与「建层完成 2s」共用同一个防抖定时器，
    // 2s 内的多次触发只合并成一次 prune；周期定时器保证空闲期也会回收。
    const auto pruneInBackground = []() {
        DecodeService::instance().submit(DecodeService::Lane::Background, []() {
            TileStore::pruneTo(TileStore::kTileStoreCapBytes);
        });
    };
    if (!m_tilePruneTimer) {
        m_tilePruneTimer = new QTimer(this);
        m_tilePruneTimer->setSingleShot(true);
        connect(m_tilePruneTimer, &QTimer::timeout, this, pruneInBackground);
    }
    m_tilePruneTimer->start(2000);   // 重复 start 即重置计时，天然合并

    if (!m_tilePeriodicPruneTimer) {
        m_tilePeriodicPruneTimer = new QTimer(this);
        connect(m_tilePeriodicPruneTimer, &QTimer::timeout, this, pruneInBackground);
        m_tilePeriodicPruneTimer->start(10 * 60 * 1000);
    }
}

void MainWindow::preloadNeighbors()
{
    // 空闲预读受「缓存下一张图片」开关控制（键 "config/imageproc/cache_image"）：
    // 关闭时整段预读直接短路，翻页只解码当前图。
    if (!Config::instance().cacheNextImage()) {
        return;
    }
    preloadNeighborsNow();
}

void MainWindow::preloadNeighborsNow()
{
    if (!m_dir->isValid() || !m_cache->isIdle()) {
        if (m_dir->isValid() && m_preloadTimer) {
            m_preloadTimer->start();
        }
        return;
    }
    const int step = isSpreadMode() ? 2 : 1;
    const QStringList files = m_dir->files();
    const int i = m_dir->index();
    if (i - step >= 0) {
        m_cache->preload(files.at(i - step));
    }
    if (i + step < files.size()) {
        m_cache->preload(files.at(i + step));
    }
}

// 目录监视 · 事件入口：只做轻量判断，扫描一律进后台线程。
// 防抖已在 DirectoryLoader 内完成（800ms 合并），这里不再重复计时。
void MainWindow::onWatchedDirectoryChanged()
{
    // 事件已经落地：清掉还在等待的防抖计时器（本地与网络两路共用本入口）。
    if (m_uncWatchDebounce) {
        m_uncWatchDebounce->stop();
    }
    const QString watched = activeWatchedDirectory();
    if (watched.isEmpty()) {
        return;
    }
    // #53：UNC 的 cacheFresh 不再逐张 stat（那是 GUI 线程上的 SMB 往返），缓存
    // 新鲜度改由监视事件兜底——目录里任何变化都作废该目录的**已缓存**全图，下次
    // 请求重新解码。只作废、不取消在飞任务（invalidateDirectory）：事件常常来自
    // 无关文件，若把当前图在飞的解码取消掉，而重扫又因清单未变早退，当前图就永远
    // 补不回来。信息浮层同源的元数据缓存也一起作废。
    if (PathNormalize::isUncPath(watched)) {
        m_cache->invalidateDirectory(watched);
        if (m_metadata) {
            m_metadata->invalidateFileMeta();
        }
    }
    // 目录整体消失（拔 U 盘/网络盘断开/目录被删）：静默停止监视，列表与画面不动。
    // #53：网络目录的这个 exists() 在掉线时会卡 SMB 超时，交给后台重扫结果判断
    // （Index::dirExists，在 applyDirectoryRefresh 里处理）。
    if (!PathNormalize::isUncPath(watched) && !QDir(watched).exists()) {
        stopDirectoryWatching();
        return;
    }
    if (m_dirRefreshInFlight) {
        m_dirRefreshDirty = true;   // 合并到本次扫描收尾后的补扫
        return;
    }
    startDirectoryRefresh();
}

// #53：当前生效的监视目录。本地走 DirectoryLoader 的 GUI 线程 watcher，
// 网络走 UncDirectoryWatcher 的独立线程；同一时刻只有一个非空。
QString MainWindow::activeWatchedDirectory() const
{
    // #53：本地优先、网络兜底。两侧不会同时非空——打开入口负责配对撤销
    // （网络目标撤本地见 continueOpenFile，本地目标撤网络见 openFile 的目录比对）。
    const QString local = m_dir ? m_dir->watchedDirectory() : QString();
    return DirWatchPolicy::effectiveWatchDir(local, m_uncWatchDir);
}

void MainWindow::startUncDirectoryWatch(const QString &dirPath)
{
    if (!m_uncWatch || dirPath.isEmpty()) {
        return;
    }
    // 先清当前目录：结果回来之前不声称挂着任何目录，旧目录的迟到事件会被准入丢弃。
    m_uncWatchDir.clear();
    m_uncWatchToken = m_uncWatch->watch(dirPath);
}

void MainWindow::stopUncDirectoryWatch()
{
    if (m_uncWatchDebounce) {
        m_uncWatchDebounce->stop();
    }
    m_uncWatchDir.clear();
    if (!m_uncWatch) {
        return;
    }
    // 代次自增：监视线程里排队的旧挂载与随后迟到的结果全部作废。
    m_uncWatchToken = m_uncWatch->stop();
}

void MainWindow::stopDirectoryWatching()
{
    if (m_dir) {
        m_dir->stopWatching();
    }
    stopUncDirectoryWatch();
}

void MainWindow::onUncWatchFinished(const QString &dirPath, quint64 token, bool ok)
{
    // 关窗 / 切目录 / 撤销之后到达的挂载结果：静默丢弃，不动当前状态。
    if (m_closing || !DirWatchPolicy::acceptResult(token, m_uncWatchToken)) {
        return;
    }
    // addPath 失败（目录不可达）：静默降级为不监视，与本地 watchDirectory 同语义。
    m_uncWatchDir = ok ? dirPath : QString();
}

void MainWindow::onUncDirectoryEvent(const QString &dirPath)
{
    // 事件目录必须就是当前挂着的网络目录；切走后的旧事件、关窗后的事件一律丢弃。
    if (!DirWatchPolicy::acceptChangeEvent(dirPath, m_uncWatchDir, m_closing)) {
        return;
    }
    if (!m_uncWatchDebounce) {
        return;
    }
    // 与本地同口径 800ms 防抖：批量复制/导出只触发一次重扫。
    m_uncWatchDebounce->start();
}

// 重扫只做「枚举 + 排序 + 过滤」，与打开目录同一条纯函数，绝不在这里解码图片。
void MainWindow::startDirectoryRefresh(bool skipRawKnown, bool skipRawValue)
{
    // #53：本地/网络两路监视统一取当前生效目录（网络走异步监视线程）。
    const QString dirPath = activeWatchedDirectory();
    const QString anchor = !m_displayedPath.isEmpty() ? m_displayedPath : m_currentPath;
    if (dirPath.isEmpty() || anchor.isEmpty() || m_dirRefreshInFlight) {
        return;
    }
    const int sortMode = m_dir->sort();
    const bool sortDesc = m_dir->sortDescending();
    const bool skipRaw = skipRawKnown ? skipRawValue : Config::instance().skipRawWhenJpg();
    const bool groupRaw = Config::instance().groupRawJpg();
    const bool showRaw = Config::instance().groupShowRaw();
    const quint64 gen = m_openGeneration;
    const qint64 startMs = QDateTime::currentMSecsSinceEpoch();
    m_dirRefreshInFlight = true;
    auto *watcher = new QFutureWatcher<DirectoryLoader::Index>(this);
    connect(watcher, &QFutureWatcher<DirectoryLoader::Index>::finished, this,
            [this, watcher, anchor, gen, startMs]() {
        const DirectoryLoader::Index idx = watcher->result();
        watcher->deleteLater();
        m_dirRefreshInFlight = false;
        // 扫描期间用户又打开别的文件/目录：这份结果属于上一任务，丢弃。
        if (gen == m_openGeneration) {
            applyDirectoryRefresh(idx, anchor, startMs);
        }
        if (m_dirRefreshDirty) {
            m_dirRefreshDirty = false;
            startDirectoryRefresh();
        }
    });
    // S2.5：目录重扫索引收口到 DecodeService 共享工作池。重扫结果驱动页码/胶片栏
    // 更新，是前台导航索引，走 InteractiveFast 不受 Background 冻结阻塞（#62）。
    watcher->setFuture(DecodeService::instance().submit(DecodeService::Lane::InteractiveFast,
        [dirPath, anchor, sortMode, sortDesc, skipRaw, groupRaw, showRaw]() {
            return DirectoryLoader::buildIndexDir(dirPath, anchor, sortMode, sortDesc,
                                                  skipRaw, groupRaw, showRaw);
        }));
}

// 把重扫结果落到列表/胶片栏/总览。画布只在「被删的同名文件又回来」时重解码，
// 其余情况一律不动画面——外部事件不能造成闪黑或重新装图。
void MainWindow::applyDirectoryRefresh(const DirectoryLoader::Index &idx,
                                       const QString &anchor, qint64 startedMs)
{
    // 目录在这期间又不可达：放弃本次结果，静默降级。
    // #53：用后台扫描带回的 dirExists 判断，避免在 GUI 线程再 QDir::exists 一次
    // （网络盘掉线时这次 stat 会卡几十秒）。
    if (!idx.dirExists) {
        stopDirectoryWatching();
        return;
    }
    ++m_dirRefreshCount;
    m_dirRefreshLastMs = QDateTime::currentMSecsSinceEpoch() - startedMs;
    m_dirRefreshScanMs = idx.scanMs;

    const QStringList files = idx.files;
    // 设置页主动要求的那次重扫（批次21 #83）：无论列表有没有变化都要给用户一句
    // 「按新口径重扫完了、现在是几张」，否则切换后沉默 = 像是点了没反应。
    if (!m_dirRefreshNote.isEmpty()) {
        const QString note = m_dirRefreshNote;
        m_dirRefreshNote.clear();
        if (m_toast) {
            m_toast->showMessage(tr("%1（当前文件夹 %2 张）").arg(note).arg(files.size()),
                                 Chrome::Toast::Tone::Success);
        }
    }
    if (files == m_dir->files()) {
        m_dirRefreshChanged = false;
        return;   // 内容无变化：连 UI 重建都省掉
    }
    m_dirRefreshChanged = true;

    const int oldIndex = m_dir->index();
    // 锚点按「条目包含该文件」定位：分组态下正在显示的可能是组内 RAW/PSD，
    // 而 files 里放的是显示侧路径，单靠 files.indexOf 会误判成「文件已不在」。
    const int newIndex = RawJpgGroup::indexOfPath(idx.entries, anchor);

    if (newIndex >= 0) {
        // 当前显示的文件仍在（新增/删除的都是别的文件）：当前页跟新页位走。
        const bool wasMissing = m_displayedFileMissing;
        m_displayedFileMissing = false;
        m_dir->applyEntries(idx.entries, newIndex);
        m_browser->setFiles(files, newIndex);
        if (m_overview) {
            m_overview->setFiles(files, newIndex);
        }
        m_displayedIndex = newIndex;
        if (m_control) {
            m_control->setPage(pageForIndex(newIndex), int(files.size()));
        }
        updatePageCounter();
        if (wasMissing && anchor == m_displayedPath) {
            // 删掉后又保存了同名文件：磁盘上是新内容，先作废缓存里的旧图
            // （含在飞解码/缩略图），再重新解码接上最新内容。
            m_cache->forgetPath(anchor);
            jumpTo(anchor);
        } else {
            preloadNeighbors();
        }
        return;
    }

    if (idx.found) {
        // 文件还在但没进清单（被过滤规则排除等）：只按老页位 clamp，不提示删除。
        // #53：用后台扫描带回的 found 判断，不在 GUI 线程对 UNC 再 QFileInfo::exists。
        if (files.isEmpty()) {
            m_dir->applyEntries(idx.entries, -1);
            m_browser->setFiles(files, -1);
            if (m_overview) m_overview->setFiles(files, -1);
            m_displayedIndex = -1;
            if (m_control) m_control->setPage(0, 0);
            updatePageCounter();
            return;
        }
        const int fallback = qBound(0, oldIndex, int(files.size()) - 1);
        m_dir->applyEntries(idx.entries, fallback);
        m_browser->setFiles(files, fallback);
        if (m_overview) m_overview->setFiles(files, fallback);
        m_displayedIndex = fallback;
        if (m_control) m_control->setPage(pageForIndex(fallback), int(files.size()));
        updatePageCounter();
        return;
    }

    // 正在显示的文件被外部删除/移走：画面保留（不闪黑），游标退到原页位左邻，
    // 下一次 next/prev 自然落到相邻存活项；胶片栏跟随新列表。
    const bool firstNotice = !m_displayedFileMissing;
    m_displayedFileMissing = true;
    const int fallback = files.isEmpty() ? -1 : qBound(0, oldIndex - 1, int(files.size()) - 1);
    // 用 applyEntries 而不是 setFilesAndIndex：组表必须跟列表一起换。否则删除当前图
    // 之后 m_entries 仍留着已删文件，切「显示原始数据」会把死路径翻回列表。
    m_dir->applyEntries(idx.entries, fallback);
    m_browser->setFiles(files, fallback);
    if (m_overview) {
        m_overview->setFiles(files, fallback);
    }
    m_displayedIndex = fallback;
    if (m_control) {
        m_control->setPage(files.isEmpty() ? 0 : pageForIndex(fallback), int(files.size()));
    }
    updatePageCounter();
    if (firstNotice && m_toast) {
        m_toast->showMessage(tr("当前图片已在外部被删除"), Chrome::Toast::Tone::Warning);
    }
}

// ---------------------------------------------------------------------------
// RAW+JPG 分组显示（派单 派单-RAW与JPG分组显示-20261118）
// ---------------------------------------------------------------------------
// 总开关：落盘 config/group_raw_jpg 后立即重建当前目录列表。必须重扫——关闭
// 分组要把折叠的组表拆回逐文件，开启要把同主名的两份折叠；两者只能由
// DirectoryLoader 的同一条纯函数（buildIndex）重新给出列表。
void MainWindow::onToggleGroupRawJpg(bool on)
{
    Config::instance().settings().setValue(QStringLiteral("config/group_raw_jpg"), on);
    rebuildDirectoryForGrouping();
}

// 「显示原始数据」：不重扫、不重排，只按组表把每条的打开路径换到另一侧。
// 页位（条目下标）不变，因此胶片栏选中与页码天然一致。
void MainWindow::onToggleGroupShowRaw(bool on)
{
    Config::instance().settings().setValue(QStringLiteral("config/group_show_raw"), on);
    if (!Config::instance().groupRawJpg()) {
        return;   // 分组未开：单条列表没有「另一侧」可切
    }
    m_dir->setShowRaw(on);
    const int i = m_dir->index();
    const QString target = m_dir->displayPathAt(i);
    m_browser->setFiles(m_dir->files(), i);
    if (m_overview) {
        m_overview->setFiles(m_dir->files(), i);
    }
    if (m_control && i >= 0) {
        m_control->setPage(pageForIndex(i), m_dir->count());
    }
    if (!target.isEmpty() && target != m_displayedPath) {
        jumpTo(target);
    }
}

// 分组开关落地后的重建：与打开文件/监视刷新共用 buildIndex，锚点取当前显示
// 文件；结果回来后恢复到组内对应页位，显示侧按当前模式换图。
void MainWindow::rebuildDirectoryForGrouping()
{
    const QString anchor = !m_displayedPath.isEmpty() ? m_displayedPath : m_currentPath;
    // #53：UNC 锚点不做 GUI stat；后台 buildIndex 自己会给出 found/清单。
    if (anchor.isEmpty()
        || (!PathNormalize::isUncPath(anchor) && !QFileInfo::exists(anchor))) {
        return;
    }
    const int sortMode = m_dir->sort();
    const bool sortDesc = m_dir->sortDescending();
    const bool skipRaw = Config::instance().skipRawWhenJpg();
    const bool groupRaw = Config::instance().groupRawJpg();
    const bool showRaw = Config::instance().groupShowRaw();
    m_dir->setShowRaw(showRaw);
    // 作废旧目录任务：旧索引回来时不能覆盖刚重建的新列表。
    const quint64 gen = ++m_openGeneration;
    auto *watcher = new QFutureWatcher<DirectoryLoader::Index>(this);
    connect(watcher, &QFutureWatcher<DirectoryLoader::Index>::finished, this,
            [this, watcher, gen]() {
        const DirectoryLoader::Index idx = watcher->result();
        watcher->deleteLater();
        if (gen != m_openGeneration) {
            return;
        }
        const bool ok = m_dir->applyIndex(idx);
        const int i = m_dir->index();
        m_browser->setFiles(m_dir->files(), i);
        if (m_overview) {
            m_overview->setFiles(m_dir->files(), i);
        }
        if (!ok) {
            return;
        }
        m_displayedIndex = i;
        if (m_control) {
            m_control->setPage(pageForIndex(i), m_dir->count());
        }
        m_browser->setCurrent(i);
        if (m_overview) {
            m_overview->setCurrent(i);
        }
        const QString target = m_dir->displayPathAt(i);
        if (!target.isEmpty() && target != m_displayedPath) {
            jumpTo(target);
        } else {
            preloadNeighbors();
        }
    });
    // S2.5：目录索引收口到 DecodeService 共享工作池。分组开关落地是用户显式触发的
    // 前台重建，走 InteractiveFast 不受 Background 冻结阻塞（#62）。
    watcher->setFuture(DecodeService::instance().submit(DecodeService::Lane::InteractiveFast,
        [anchor, sortMode, sortDesc, skipRaw, groupRaw, showRaw]() {
            return DirectoryLoader::buildIndex(anchor, sortMode, sortDesc, skipRaw,
                                               groupRaw, showRaw);
        }));
}

// 冒烟探针：目录监视状态/计数落盘（防抖、页位、耗时取证）。path 为相对路径。
void MainWindow::writeWatchReport(const QString &path) const
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        return;
    }
    QTextStream ts(&f);
    // #53：本地与网络两路监视合报一个「生效目录」；uncwatch 标出它走的是独立线程。
    const QString watchedDir = activeWatchedDirectory();
    ts << "ts=" << QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss.zzz")) << "\n"
       << "dir=" << watchedDir << "\n"
       << "watching=" << (!watchedDir.isEmpty() ? 1 : 0) << "\n"
       << "uncwatch=" << (PathNormalize::isUncPath(watchedDir) ? 1 : 0) << "\n"
       << "count=" << m_dir->count() << "\n"
       << "index=" << m_dir->index() << "\n"
       << "displayed=" << m_displayedPath << "\n"
       << "displayedIndex=" << m_displayedIndex << "\n"
       << "displayedMissing=" << (m_displayedFileMissing ? 1 : 0) << "\n"
       << "rebuilds=" << m_dirRefreshCount << "\n"
       << "lastRefreshMs=" << m_dirRefreshLastMs << "\n"
       << "lastScanMs=" << m_dirRefreshScanMs << "\n"
       << "lastChanged=" << (m_dirRefreshChanged ? 1 : 0) << "\n";
}

void MainWindow::setupPsdDocument(const QString &path)
{
    m_psdDoc = PsdLoader::load(path, true);
    m_psdPath = path;
    m_psdVisible.clear();
    for (const PsdLayer &L : m_psdDoc.layers)
        m_psdVisible.append(L.visible);   // 从文件保存的可见性重新初始化
    m_psdPreviewIndex = -1;
    m_topBar->setLayerState(m_psdDoc.valid(), false);
    if (m_layerPanel) {
        m_layerPanel->hideNow();   // 换文档直接隐藏（无动画），停掉在途开合动效
        m_layerPanel->setDocument(m_psdDoc, m_psdVisible, -1, false);
    }
}

void MainWindow::clearPsdDocument()
{
    m_psdDoc = PsdDocument();
    m_psdPath.clear();
    m_psdVisible.clear();
    m_psdPreviewIndex = -1;
    m_topBar->setLayerState(false, false);
    if (m_layerPanel) m_layerPanel->hideNow();
}

bool MainWindow::psdSimplified() const
{
    if (!m_psdDoc.valid() || m_psdPreviewIndex >= 0) return false;
    for (int i = 0; i < m_psdDoc.layers.size(); ++i) {
        const bool want = i < m_psdVisible.size() ? m_psdVisible.at(i)
                                                  : m_psdDoc.layers.at(i).visible;
        if (want != m_psdDoc.layers.at(i).visible) return true;
    }
    return false;
}

void MainWindow::togglePsdLayers()
{
    if (!m_psdDoc.valid())
        return;
    // 关闭动画进行中不算「还开着」，否则连点会被 85ms 窗口吞掉一次切换。
    const bool open = !(m_layerPanel->isVisible() && !m_layerPanel->isClosing());
    if (open) {
        m_layerPanel->showHud();   // 显示 + 110ms 开启动效（HudShell，与信息 HUD 同款）
        m_topBar->setLayerState(true, true);
    } else {
        m_topBar->setLayerState(true, false);
        if (m_psdPreviewIndex >= 0) {
            m_psdPreviewIndex = -1;
            refreshPsdView();
        }
        m_layerPanel->dismiss();   // 85ms 淡出（HudShell，与信息 HUD 同款）
    }
    applyChromeLayout();
}

void MainWindow::refreshPsdView()
{
    if (!m_psdDoc.valid() || !m_canvas) return;
    const bool simplified = psdSimplified();
    QImage img;
    if (m_psdPreviewIndex >= 0) {
        img = PsdLoader::layerOnCanvas(m_psdDoc, m_psdPreviewIndex);
    } else if (simplified) {
        // 明确标注的临时可见性预览，绝不冒充原始合成图
        img = PsdLoader::compositeFromVisible(m_psdDoc, m_psdVisible);
    } else {
        img = m_psdDoc.composite;
    }
    if (!img.isNull())
        m_canvas->replacePixmapInPlace(QPixmap::fromImage(img));
    if (m_layerPanel)
        m_layerPanel->setDocument(m_psdDoc, m_psdVisible, m_psdPreviewIndex, simplified);
}

void MainWindow::onFullReady(const QString &path, const QImage &image, bool preview)
{
    // P0-c：第二页后台就绪，且仍对应等待中的第一页、仍在双页模式 → 补拼跨页上屏，
    // 不走单图 showImage；代次/路径/模式任一不符就丢弃这帧，避免串页。
    if (!m_pendingSpreadSecond.isEmpty() && path == m_pendingSpreadSecond
        && path != m_currentPath) {
        if (preview) {
            return;
        }
        const bool currentSpread = m_currentPath == m_pendingSpreadFirst
                                   && m_displayedPath == m_pendingSpreadFirst;
        m_pendingSpreadFirst.clear();
        m_pendingSpreadSecond.clear();
        if (currentSpread && isSpreadMode() && !image.isNull()) {
            composePendingSpread(image);
        }
        return;
    }
    // 探针：只记录「当前目标」的画面。连按时中间过渡帧 path != m_currentPath，
    // 不计入目标响应，否则测到的是别人的帧而非最终要看的这张。
    if (path == m_currentPath) {
        if (preview)
            FlipProbe::firstFrame(QFileInfo(path).fileName());
        else
            FlipProbe::fullFrame(QFileInfo(path).fileName());
    }
    // PSD：路径变化才装载图层树（快帧不重复解析）；切到普通图片立即收起入口与面板。
    if (!preview) {
        if (PsdLoader::isPsdPath(path)) {
            if (path != m_psdPath) setupPsdDocument(path);
        } else if (!m_psdPath.isEmpty()) {
            clearPsdDocument();
        }
    }
    // FIFO 单飞保证 emit 顺序 == 请求顺序，这里不再做过期丢弃：
    // 连按/长按时每张都按序上屏（快帧先到先显示，全图到了替换）。
    // #73：同一张图的降采样版被全分辨率替换 → 标记给 showImage，按「屏上显示
    // 尺寸不变」换算缩放（像素尺寸变了 15 倍，比例照抄会让画面炸开）。
    m_pendingPixelUpgrade = (path == m_displayedPath) && m_lastShownPixelSize.isValid()
                            && m_lastShownPixelSize != image.size();
    showImage(image, path, preview);
    m_pendingPixelUpgrade = false;
    if (!preview) {
        scheduleTileStoreMaintenance();   // A11：打开完成后 2s 延迟 prune
    }
}

// 拖动滑杆的跟手预览：只换画布、标题、缩放基准，让「经过的每一张」都有一帧；
// 索引 / 元数据 / 帧序列 / 页面滑块状态都不动 —— 松手后 pageRequested 会走
// 一次正规 jumpTo + 全尺寸解码，落点最终一定是清晰的。
void MainWindow::onDragPreviewReady(const QString &path, const QImage &image)
{
    if (image.isNull()) {
        return;
    }
    if (m_frames->animatable()) {
        stopAnimation();   // 旧 GIF 的 tick 会把画布刷回上一帧，拖动期间先停
    }
    m_dragPreviewPath = path;   // 滑块跟手预览：不让它的全图落地再触发翻页过渡
    showImage(image, path, true);
}

namespace {

// 解码失败类别 → 用户看得懂、可行动的说明（派单《格式兼容诊断提示》§二）。
// 只按 loader 层给出的类别取文案：这里没有任何对 error 字符串的匹配，
// 新增/改文案都在本函数内完成，不会和 PsdLoader/ImageCache 的具体错误串耦合。
QString loadErrorAdvice(LoadErrorCategory category)
{
    switch (category) {
    case LoadErrorCategory::NoCompatPreview:
        return QCoreApplication::translate(
            "MainWindow",
            "该 PSD 未保存兼容性预览；请在 Photoshop「首选项 → 文件处理」勾选"
            "「提高 PSD 和 PSB 文件兼容性」后重新保存");
    case LoadErrorCategory::Corrupt:
        return QCoreApplication::translate(
            "MainWindow", "文件可能已损坏（格式头有效，图像数据读取失败）");
    case LoadErrorCategory::Unsupported:
        return QCoreApplication::translate("MainWindow", "暂不支持该格式");
    case LoadErrorCategory::TooLarge:
        // BUG-20261127-02：亿级单色 TIF/BMP 以前直接闪退、后来被误报成「文件损坏」。
        // 这里明确说是尺寸问题并给出上限，用户知道该去缩图而不是以为文件坏了。
        // 上限从 DecodeLimits 取，避免文案与常量漂移（BUG-20261202-05 就是 30000 漂移）。
        return QCoreApplication::translate(
                   "MainWindow",
                   "图片过大，超出可解码尺寸（单边上限 %1 像素、总量上限 %2 像素），"
                   "请先用其他工具缩小后再打开")
            .arg(DecodeLimits::kMaxDim)
            .arg(DecodeLimits::kMaxPixels);
    case LoadErrorCategory::ShortMemory:
        // #76：尺寸没超限，只是这台机器此刻放不下整图。不是文件损坏，别让用户白折腾。
        return QCoreApplication::translate(
            "MainWindow",
            "当前可用内存不足，已跳过整图解码；请关闭其他占用内存的程序后重试");
    case LoadErrorCategory::CompressedRaw:
        // #101：文件没坏，是压缩版哈苏 3FR/FFF 的全尺寸主图（JPEG 条带）开源解不了。
        return QCoreApplication::translate(
            "MainWindow",
            "该哈苏 RAW 使用压缩格式（3FR/FFF），开源解码器无法解出全尺寸；"
            "请用哈苏 Phocus 导出 TIFF/DNG 后再打开");
    case LoadErrorCategory::None:
    default:
        return QString();
    }
}

} // namespace

void MainWindow::onLoadFailed(const QString &path, const QString &error,
                              LoadErrorCategory category)
{
    if (!m_pendingSpreadSecond.isEmpty() && path == m_pendingSpreadSecond
        && path != m_currentPath) {
        m_spreadSinglePages.insert(path);
        m_pendingSpreadFirst.clear();
        m_pendingSpreadSecond.clear();
        return;
    }
    if (path != m_currentPath) {
        return;
    }
    // 旧任务的失败不得覆盖当前状态（派单 §二）：同一路径已被重新请求（新任务
    // 在队列/在飞/预读升级中）时，这次失败属于旧任务，静默丢弃等新结果。
    // 队列上限丢最旧项的场景里路径也不再 pending，失败照常落 state。
    if (m_cache->isFullPending(path)) {
        return;
    }
    // #67：真失败也结束本次性能窗口（停止 RSS 采样，耗时留空，不伪造数值）。
    if (m_perfLoadActive && path == m_perfPath) {
        perfFinishLoad();
    }
    m_canvas->setTileRequestsEnabled(true);
    // 例如 ZIP 压缩 PSD 解码失败：收起上一次 PSD 残留的入口与面板
    if (!m_psdPath.isEmpty()) {
        clearPsdDocument();
    }

    // 失败文案统一落到既有持久提示（空状态 / 页码旁浮标签），不加新控件。
    auto showFailure = [this](const QString &text) {
        // 失败一律解除瓦片早帧/快速预览待完成态，防止按钮或迟到帧被卡在预览语义。
        clearTilePreviewState();
        m_previewOnlyPath.clear();
        m_zoomActualPending = false;
        // 与 showImage 对称：同步失败同样会早于 main.cpp 的 deferPaint 判定，
        // 不清标志会白锁窗口 500 ms。
        m_startupFastPreview = false;
        if (!updatesEnabled()) {
            setUpdatesEnabled(true);   // 冷开失败：把暂停的首绘放出来
        }
        m_loadFailed = true;
        m_lastFailureText = text;   // 验收探针读真实上屏文案，不去猜
        hideLoadStatus();
        // 失败图上不残留旧动图的播放栏与帧状态。
        stopAnimation();
        syncPlayBarState();
        applyChromeLayout();
        if (m_currentImage.isNull()) {
            m_firstLoadPending = false;   // 失败要重新露出空状态与原因
            if (m_emptyState) {
                m_emptyState->setVisible(true);
                m_emptyState->raise();
                m_emptyState->setStatus(text, true);
                m_emptyState->update();
            }
        } else {
            showLoadStatus(text, true);
        }
    };

    QString advice = loadErrorAdvice(category);
    if (m_iccFallbackPath == path && category == LoadErrorCategory::TooLarge) {
        // ICC 回退后仍超限：把「为什么没走瓦片」和「为什么没整图解码」一起说清。
        advice = tr("该 TIFF 带 ICC 色彩配置，瓦片模式暂不接管；") + advice;
    }

    // 包内条目：失败原因由 ArchiveStore 给出（加密 / 超限 / CRC / 解码失败），
    // 不再走 libraw / libheif 兜底——它们只接受磁盘文件路径，对虚拟路径必然失败，
    // 还会把原因改写成「RAW 打开失败」这种误导文案（派单 §二.4）。
    if (ArchiveStore::isEntryPath(path)) {
        // 条目级原因比类别建议更具体（「超过 256 MB」「CRC 不符」「加密」），
        // 因此优先用 ArchiveStore 的文案；只有它为空的纯解码失败才退回类别建议。
        const QString detail = error.isEmpty() ? advice : error;
        const QString text = tr("无法打开 %1：%2").arg(ArchiveStore::displayName(path), detail);
        showFailure(text);
        m_toast->showMessage(text);
        return;
    }

    // PSD 的错误来自 PsdLoader，直接呈现；不要再走 libraw/libheif 兜底，
    // 否则会被改写成「libraw 打开失败」这类与文件无关的误导信息。
    if (PsdLoader::isPsdPath(path)) {
        // 派单 §二：文案按类别取，toast 与持久提示同源，不做任何 error 字符串匹配。
        // #76：内存不足时 loader 会给出「约需 X MB / 当前可用内存不足」的精确估算，
        // 比通用建议更有用，优先呈现；error 为空才退回类别建议。
        const QString detail =
            (category == LoadErrorCategory::ShortMemory && !error.isEmpty()) ? error : advice;
        if (!detail.isEmpty()) {
            const QString text =
                tr("无法打开 %1：%2").arg(QFileInfo(path).fileName(), detail);
            showFailure(text);
            m_toast->showMessage(text, Chrome::Toast::Tone::Error);
        } else {
            showFailure(tr("无法打开 %1：%2").arg(QFileInfo(path).fileName(), error));
            m_toast->showMessage(tr("无法打开：%1").arg(error), Chrome::Toast::Tone::Error);
        }
        return;
    }
    // SVG 走 SvgLoader（QSvgRenderer 栅格化）：失败类别由 loader 层定性，
    // 与 PSD 一样不再回落 RAW/HEIF（它们只认各自格式，只会把原因改写成
    // 「libraw 打开失败」这类与文件无关的误导文案）。诊断细节仍要落盘，
    // 否则 loadreport 只能看到「无法解码」，分不清是损坏还是缺 viewBox。
    if (SvgLoader::isSvgPath(path)) {
        m_lastLoadError = QStringLiteral("path=%1 | svg=%2")
                              .arg(path, error.isEmpty() ? QStringLiteral("(empty)") : error);
        const QString detail = advice.isEmpty() ? tr("暂不支持该格式") : advice;
        const QString text = tr("无法打开 %1：%2").arg(QFileInfo(path).fileName(), detail);
        showFailure(text);
        m_toast->showMessage(text, Chrome::Toast::Tone::Error);
        return;
    }
    if (ExtraImageLoader::isExtraPath(path)) {
        m_lastLoadError = QStringLiteral("path=%1 | extra=%2")
                              .arg(path, error.isEmpty() ? QStringLiteral("(empty)") : error);
        const QString detail = advice.isEmpty() ? tr("暂不支持该格式") : advice;
        const QString text = tr("无法打开 %1：%2").arg(QFileInfo(path).fileName(), detail);
        showFailure(text);
        m_toast->showMessage(text, Chrome::Toast::Tone::Error);
        return;
    }
    QString rawErr;
    const bool rawFile = isRawFilePath(path);
    const bool rawDisabled = rawFile && Config::instance().noRawLoad();
    // 「不打开 RAW 图片文件」（键 "config/etc/no_raw_load"）：跳过 libraw 兜底，
    // 明确告知是设置拦下的，而不是伪装成「解码失败」。
    // 其余 RAW 的全尺寸解码已由 ImageCache 的后台线程做过（B12），这里不再重复解。
    if (rawFile) {
        rawErr = rawDisabled ? tr("已在设置中禁用 RAW 解码")
                             : tr("RAW 解码失败");
    } else if (isHeifPath(path)) {
        // #76：HEIC/AVIF 只认 libheif，后台 ImageCache 已经解过一轮；送进 libraw
        // 必然再失败一次，纯空转（12MP 也要读整包）。这里只留诊断，不做兜底。
        rawErr = tr("HEIC/AVIF 解码失败（未重试 RAW 兜底）");
    } else {
        QImage rawImg = loadRawImage(path, &rawErr, m_hdrTonemap);
        if (!rawImg.isNull()) {
            // 兜底直显罕见走主线程：调用点补齐帧准备，颜色语义与后台链路一致。
            const DisplayFrame::PrepareOptions opt{Config::instance().imageIcc(), m_hdrTonemap};
            showImage(DisplayFrame::prepare(path, rawImg, opt), path);
            return;
        }
    }
    // HEIC/AVIF 不在这里兜底（BUG-20261129-01）：后台 ImageCache 已经走过
    // libheif 解码，走到这里说明确实解不开。GUI 线程再同步重解一遍，12MP 就能
    // 把窗口冻 150ms 以上，而结果还是同一张空图——只留下诊断，不重解。
    const QString lastErr = rawErr;
    // 加载失败必须留下可读证据：空白画布本身不带任何诊断信息。
    // --smoke loadreport 会把这段连同 supportedImageFormats() 一起落盘。
    m_lastLoadError = QStringLiteral("path=%1 | qimage=%2 | fallback=%3")
                          .arg(path,
                               error.isEmpty() ? QStringLiteral("(empty)") : error,
                               lastErr.isEmpty() ? QStringLiteral("(empty)") : lastErr);
    // 最终失败（派单 §二）：就地持久显示文件名与原因，可继续翻页；信息保留到
    // 换图 / 重试 / 打开新文件。有上一张时页码旁浮标签；首次打开画布还是空
    // 状态，提示写进空状态里。toast 不再承担这次报错（它会两秒消失）。
    // 类别建议优先（人话 + 行动），设置项拦下的 RAW 用明确原因，不套「文件损坏」。
    QString detail;
    if (rawDisabled) {
        detail = tr("已在设置中禁用 RAW 解码");
    } else if (category == LoadErrorCategory::ShortMemory && !error.isEmpty()) {
        // #76：loader 已算出「约需 X MB / 当前可用 Y」——直接用它，别退化成泛泛建议。
        detail = error;
    } else if (!advice.isEmpty()) {
        detail = advice;
    } else {
        detail = lastErr.isEmpty() ? error : lastErr;
    }
    showFailure(tr("无法打开 %1：%2").arg(QFileInfo(path).fileName(), detail));
}

// —— 连续翻页加载反馈（派单 2026-11-14 §二）——

void MainWindow::startLoadWaitTimer()
{
    if (m_loadWaitTimer) {
        m_loadWaitTimer->start();   // 200ms 单发；到点 updateLoadWait 复核再显示
    }
}

void MainWindow::updateLoadWait()
{
    // 复核：等待期间可能已出画面（快帧/预览）、可能换图、任务也可能已结束。
    // 目标路径不再 pending（队列丢最旧、任务已败）就不显示，避免空等死提示。
    if (m_loadFailed || m_currentPath.isEmpty() || m_currentPath == m_displayedPath) {
        return;
    }
    if (!m_cache->isFullPending(m_currentPath) && m_pyramidProbePath != m_currentPath
        && !pyramidActive()) {
        return;
    }
    const int n = m_dir->files().indexOf(m_currentPath);
    const int page = (n >= 0 ? n : m_dir->index()) + 1;
    const QString text = tr("正在打开第 %1 张 · %2")
                             .arg(page)
                             .arg(QFileInfo(m_currentPath).fileName());
    showLoadStatus(text, false);
}

void MainWindow::showLoadStatus(const QString &text, bool error)
{
    if (!m_loadStatus) {
        return;
    }
    // 颜色全部走 UiStyle 令牌（§3.6 门禁：.cpp 不新增裸色值）；等待 = tooltip
    // 族，失败 = danger 族。错误样式在每次显示时重算，主题切换后仍正确。
    const char *bg = error ? UiStyle::fluent::dangerBg() : UiStyle::tipBg();
    const char *border = error ? UiStyle::fluent::dangerLine() : UiStyle::menuLine();
    m_loadStatus->setStyleSheet(QStringLiteral(
        "QLabel{background:%1;color:%2;border:1px solid %3;border-radius:6px;"
        "padding:4px 10px;font-size:12px;}")
        .arg(QString::fromLatin1(bg),
             QString::fromLatin1(UiStyle::tipText()),
             QString::fromLatin1(border)));
    m_loadStatus->setText(text);
    positionLoadStatus();
    m_loadStatus->show();
    m_loadStatus->raise();
}

void MainWindow::hideLoadStatus()
{
    if (m_loadStatus && m_loadStatus->isVisible()) {
        m_loadStatus->hide();
    }
}

void MainWindow::positionLoadStatus()
{
    if (!m_loadStatus || !m_control) {
        return;
    }
    m_loadStatus->adjustSize();
    // 页码旁：锚定底部胶囊的进度块（滑杆 + 页码）上缘居中；胶囊隐藏时退到
    // 画布底部居中。标签只读不抢焦点（WA_TransparentForMouseEvents + NoFocus），
    // 不覆盖滑杆与翻页热区。
    const bool dockVisible = m_dockPhase == ChromePhase::Visible
                             || m_dockPhase == ChromePhase::Showing;
    const QRect pr = m_control->progressRect();
    if (dockVisible && pr.isValid()) {
        const QPoint tl = m_control->mapTo(this, pr.topLeft());
        m_loadStatus->move(tl.x() + (pr.width() - m_loadStatus->width()) / 2,
                           tl.y() - m_loadStatus->height() - 8);
    } else {
        m_loadStatus->move((width() - m_loadStatus->width()) / 2,
                           height() - m_loadStatus->height() - 64);
    }
}

// —— #96 冷开进度条 ——
// 数据源是 TileBuilder 的真实解码行数（不是假动画），只在冷开建层时出现。
// 出现的 250 ms 延迟是为了让普通图（建层 <0.2 s）不闪一下进度条。
void MainWindow::beginColdOpenProgress(const QString &path)
{
    if (!m_coldProgress) {
        return;
    }
    m_coldProgressPath = path;
    m_coldProgressPercent = 0;
    m_coldProgress->end();
    if (m_coldProgressDelay) {
        m_coldProgressDelay->start();
    }
}

void MainWindow::updateColdOpenProgress(int percent)
{
    if (!m_coldProgress || m_coldProgressPath.isEmpty()) {
        return;
    }
    m_coldProgressPercent = qBound(0, percent, 100);
    if (!m_coldProgress->isVisible()) {
        return;   // 延迟闸门未开：只记数值，由定时器统一决定是否出现
    }
    m_coldProgress->setProgress(m_coldProgressPercent);
}

void MainWindow::endColdOpenProgress()
{
    if (m_coldProgressDelay) {
        m_coldProgressDelay->stop();
    }
    m_coldProgressPath.clear();
    m_coldProgressPercent = 0;
    if (m_coldProgress) {
        m_coldProgress->end();
    }
}

void MainWindow::positionColdOpenProgress()
{
    if (!m_coldProgress) {
        return;
    }
    // 与等待提示同一锚点：画布底部居中。画布可能还没布局（冷启动），此时退到窗口底部。
    const QRect area = m_canvas ? m_canvas->geometry() : rect();
    m_coldProgress->move(area.center().x() - m_coldProgress->width() / 2,
                         area.bottom() - m_coldProgress->height() - 40);
}

// 瓦片冷开早帧：明确「仅显示」语义。不能走 showImage 的完整装图分支，否则
// 633×307 的稀疏帧会写进 m_sourceImage/m_currentImage，保存/复制/旋转会误用。
// 这里复用 PNG 快帧的 preview 显示通路，并额外留下 m_tilePreviewPath，直到
// installPngTile 把瓦片源真正装好；这段时间像素动作由 guardPreviewPixels 拦住。
void MainWindow::showTilePreview(const QImage &image, const QString &path)
{
    if (image.isNull() || path.isEmpty() || !m_canvas) {
        return;
    }
    m_tilePreviewPath = path;
    const int sw = image.text(QStringLiteral("soleview/sourceWidth")).toInt();
    const int sh = image.text(QStringLiteral("soleview/sourceHeight")).toInt();
    m_previewSourceSize = (sw > 0 && sh > 0) ? QSize(sw, sh) : QSize();
    m_loadFailed = false;
    hideLoadStatus();
    showImage(image, path, /*preview=*/true);
    updateInfoOverlay();
}

void MainWindow::clearTilePreviewState()
{
    m_tilePreviewPath.clear();
    m_previewSourceSize = QSize(0, 0);
}

bool MainWindow::previewPixelsPending() const
{
    if (!m_currentPath.isEmpty() && m_tilePreviewPath == m_currentPath
        && !m_tilePreviewPath.isEmpty()) {
        return true;
    }
    return !m_currentPath.isEmpty() && m_previewOnlyPath == m_currentPath
           && !m_previewOnlyPath.isEmpty();
}

bool MainWindow::guardPreviewPixels(const QString &action)
{
    if (!previewPixelsPending()) {
        return false;
    }
    if (m_toast) {
        m_toast->showMessage(tr("高清画面尚未完成，暂不能%1").arg(action),
                             Chrome::Toast::Tone::Info);
    }
    return true;
}

void MainWindow::showImage(const QImage &image, const QString &path, bool preview,
                           bool fitAfter)
{
    // 瓦片冷开的方向帧：装成瓦片项之前的早帧/2048 总览走普通位图上屏，这里按
    // EXIF/TIFF 方向 2/3/4 翻副本；已挂 pending 瓦片源的帧由项目变换处理，绝不双翻。
    QImage frame = image;
    if (!path.isEmpty() && path == m_tilePreviewPath && m_tileOrientation != 1
        && m_canvas && !m_canvas->pendingTiledActive()) {
        frame = orientationAdjustedFrame(image, m_tileOrientation);
    }
    // Issue #56：SVG 的「100%」= intrinsic size，不是按视口栅格化后的位图尺寸。
    // intrinsic size 由 SvgLoader 随 QImage 元数据带出来（缓存命中也不丢）。
    // 必须在任何 setPixmap/fit 之前下发，非 SVG 传空恢复位图原有语义。
    if (m_canvas) {
        const QSize intrinsic = SvgLoader::isSvgPath(path)
                                ? SvgLoader::intrinsicSizeHint(image) : QSize();
        m_canvas->setVectorSource(intrinsic.isEmpty() ? QString() : path, intrinsic);
    }
    // 冷开去阻塞：show() 期间暂停了重绘（见 main.cpp），首帧到达先把整窗放出来。
    // 同步 cache-hit 会在 main.cpp 读到 deferPaint 之前就走到这里；不清标志的话
    // 后面会反过来把已画好的窗口锁住 500 ms 等兜底定时器（必须无条件清零）。
    m_startupFastPreview = false;
    if (!updatesEnabled()) {
        setUpdatesEnabled(true);
    }
    m_topBar->setLayerButtonVisible(PsdLoader::isPsdPath(path));
    m_topBar->setLayerState(path == m_psdPath && m_psdDoc.valid(),
                            path == m_psdPath && m_layerPanel->isVisible() && !m_layerPanel->isClosing());
    // 装图期间所有 zoomChanged 都是程序算的（fit / 恢复缩放 / 预览换图），
    // 统一屏蔽「保存缩放状态」写盘，避免把用户上次的缩放覆盖掉。
    m_zoomSaveGuard = true;
    // 连按中途的快帧：只换画布与标题顶住体感。源图/效果/元数据/动图等簿记
    // 等全图到了走完整流程，避免快帧（缩放解码的小图）污染旋转/Gamma 基准。
    if (preview) {
        // 快帧一上屏就撤掉上一张的全景入口：这张预览很可能就是普通的下一张图，
        // 旧图的「360° 查看」不允许留在新画面上（派单识别矩阵最后一条）。
        ++m_panoGen;
        m_panoPath.clear();
        m_pano = Pano::Info();
        if (m_panoChip) {
            m_panoChip->setActive(false);
        }
        PerfProbe::markImageShown();
        PerfProbe::mark(PerfProbe::currentSeq(), "show-preview", "");
        perfNotePreview();
        // fitAllowUpscale=true：快帧只是全图的临时替身，按视口铺满上屏。否则
        // RAW 内嵌缩略图等比视口小时会被「拉伸小图像」的 100% 上限钳住，先显示
        // 小一圈、全图到达再弹大（全屏/大窗口下必现）。
        m_canvas->setPixmap(QPixmap::fromImage(frame), /*fitAfter=*/true,
                            /*fitAllowUpscale=*/true);
        setWindowTitle(ArchiveStore::displayName(path) + QStringLiteral(" - ") + QGuiApplication::applicationDisplayName());
        m_topBar->setTitle(ArchiveStore::displayName(path));
        m_previewOnlyPath = path;
        if (m_emptyState) {
            m_emptyState->hide();
        }
        // S1.5 升清：停手 260ms 仍是这张，就把全分辨率补上；连续翻页时
        // m_currentPath 已经变了，直接作废（不产生多余的全量解码）。
        const QString upgradePath = path;
        QTimer::singleShot(260, this, [this, upgradePath]() {
            if (!m_cache || upgradePath != m_currentPath
                || m_previewOnlyPath != upgradePath) {
                return;
            }
            // 瓦片冷开自己会沿原全量建层装源；绝不能在后台再抢跑一次整图解码。
            if (!m_tilePreviewPath.isEmpty() && m_tilePreviewPath == upgradePath) {
                return;
            }
            m_cache->requestFull(upgradePath, m_lastPreviewSize, false, false);
        });
        m_zoomSaveGuard = false;
        m_lastShownPixelSize = frame.size();   // #73：快帧也记尺寸
        return;
    }
    // HDR 色调映射通用口：loader 内部的高位深在解码层就映射完（到这里已是
    // 8bit，toneMapToSdr 原样放行）；QImageReader 产出的 RGBA64（16bit PNG/
    // TIFF 等）在这里映射。8bit 图硬规则：一个像素都不动。
    // 「使用图片文件的 ICC 设置」（键 "config/imageproc/image_icc"）：带内嵌
    // 非 sRGB ICC 的图（Display P3 / AdobeRGB）先转到 sRGB；无 ICC 或已是 sRGB
    // 的图原样直通，普通截图的像素不受影响。
    // 成功上屏即清空上一次的失败记录，loadreport 才不会被旧错误污染。
    m_lastLoadError.clear();
    // 全量帧到达：视口档标记清掉，空状态抑制也结束（后续换图恢复常规逻辑）。
    if (path == m_previewOnlyPath) {
        m_previewOnlyPath.clear();
    }
    m_firstLoadPending = false;
    const bool hdrRefresh = path == m_hdrRefreshPath && path == m_displayedPath;
    if (path == m_hdrRefreshPath) {
        m_hdrRefreshPath.clear();
    }
    // P0-a：image 已是后台解码链路产出的显示就绪帧（ICC→sRGB / HDR tone map 已在
    // worker 线程完成，顺序与旧路径一致）；主线程这里只剩双页合成与上屏，不再整图转换。
    QImage base = frame;
    // S3a：瓦片页首版按单页显示，不把第二页拼进总览坐标（否则瓦片会按错位覆盖）。
    if (!pyramidActive() && isSpreadMode() && path == m_currentPath) {
        const QString secondPath = spreadSecondPath();
        if (!secondPath.isEmpty()) {
            // 分块 TIFF 即使已有普通解码的缓存，也须先判定是否应单独成页。
            const QImage second = PyramidEngine::isTiffPath(secondPath)
                                          && !ArchiveStore::isEntryPath(secondPath)
                                      ? QImage() : m_cache->cachedFull(secondPath);
            if (second.isNull()) {
                requestSpreadSecond(path, secondPath);
            } else {
                m_pendingSpreadFirst.clear();
                m_pendingSpreadSecond.clear();
                base = (m_spreadMode == 3) ? composeSpread(base, second)
                                           : composeSpread(second, base);
            }
        } else {
            m_pendingSpreadFirst.clear();
            m_pendingSpreadSecond.clear();
        }
    } else {
        m_pendingSpreadFirst.clear();
        m_pendingSpreadSecond.clear();
    }
    // m_sourceImage 保存「文件里的原始像素」，旋转/翻转/反相/Gamma 全都从它派生。
    // 这样「不旋转」才能真回到原样，而不是靠撤销栈一层层退。
    m_sourceImage = base;
    m_netRotation = 0;
    m_flipH = false;
    m_flipV = false;
    // #6：主动换图清待保存状态；读文件原始方向标签作为合成基线（0 = 无标签/未知）。
    m_rotateSavePending = false;
    m_fileOrientation = RotateLossless::readOrientation(path);
    m_composedOrientation = m_fileOrientation ? m_fileOrientation : 1;
    m_autoSaveSkipSeen.clear();
    m_negative = false;
    m_gamma = 1.0;
    // GIF 透明底色（键 "config/imageproc/gif_transparent"）只影响上屏的那一份，
    // m_sourceImage 保留带 alpha 的原始像素，旋转/翻转仍从原始派生。
    // UI-001 §3.8：非 GIF 的 32 位透明图不再烘焙任何衬底——画布背景/阴影
    // 全部由 ImageCanvas 绘制层负责（棋盘/纯色铺满视口 + 可选阴影），显示
    // 的 m_currentImage 保留原始 Alpha，复制/打印/批量转换/另存为因此天然
    // 不带画布背景（§3.8.5 导出链路隔离）。
    const bool gifPath = QFileInfo(path).suffix().compare(QLatin1String("gif"),
                                                         Qt::CaseInsensitive) == 0;
    QImage display = base;
    if (gifPath) {
        display = applyGifBackdrop(base);
    }
    m_currentImage = display;
    m_displayedPyramid = pyramidActive() && path == m_pyramidPath;
    if (!m_tilePreviewPath.isEmpty() && m_tilePreviewPath == path) {
        if (m_displayedPyramid) {
            // 瓦片源已装好：从现在起走既有瓦片模式，像素动作恢复由 m_displayedPyramid 决定。
            clearTilePreviewState();
        } else {
            // 非瓦片全量回退：全分辨率帧一到就解除预览态；2048 总览（宽 < 源宽）
            // 继续被预览态保护，直到 installPngTile。
            const int sw = display.text(QStringLiteral("soleview/sourceWidth")).toInt();
            if (sw <= 0 || display.width() >= sw) {
                clearTilePreviewState();
                m_zoomActualPending = false;   // 全量回退帧已到，100% 由普通装图兑现
            }
        }
    }
    if (m_displayedPyramid) {
        m_spreadSinglePages.insert(path);
    }
    m_originalImage = display;
    // 透明图像阴影资格（§3.8.3）：GIF 恒不参与；非 GIF 的 32 位 alpha 图由
    // 画布按 pixmap 实际 alpha 再判一次。旋转/翻转/效果重绘沿用同一资格。
    m_canvas->setImageShadowEligible(!gifPath);
    // 加载反馈（派单 §二）：这张图真的上屏了——页码 / 缩略图选中 / 信息浮层
    // 全部对应「已显示」的图；等待提示与失败态就地撤除。
    m_displayedPath = path;
    m_displayedFileMissing = false;   // 画布已接上新图：删除提示态结束
    // HDR 浮层开着时换图要即时重判：滑块可用性与「当前图是否 HDR／EXR」跟着走。
    syncHdrPanelState();
    // 全景识别跟着「已显示的图」走：异步读 JPEG 头部，不阻塞上屏。
    updatePanoProbe(path);
    // 实况探测同样跟着「已显示的图」走：纯字节扫（XMP / 尾部标记 / 侧车 / livp
    // 中央目录），不解码视频，线程池里跑，首帧上屏不等它。
    updateLiveProbe(path);
    m_displayedIndex = m_dir->files().indexOf(path);
    if (m_displayedIndex < 0) {
        m_displayedIndex = m_dir->index();   // 路径不在目录清单（拖入单图等）回落当前索引
    }
    m_loadFailed = false;
    hideLoadStatus();
    if (m_emptyState) {
        m_emptyState->setStatus(QString(), false);
    }
    m_effect = 0;
    if (actEffectNone) {
        actEffectNone->setChecked(true);
    }
    const qreal prevZoom = m_canvas->zoom();
    // fitAfter=false：这里只装图，适配交给下面的 applyCurrentZoom
    // 做一次——否则 setPixmap 内部先 fit 一次、再适配一次，
    // Lanczos 模式下等于每次翻页多做一次全图重采样。
    // 翻页效果（键 "config/imageproc/pageturn_fx"）：只在上屏一张「不同路径」的
    // 整图时触发；首图、原地重绘（旋转/效果）、滑块跟手预览都不算换页。
    // 批次05：设置页会话内的覆盖优先（它先下发运行态、后写盘，直接读配置会读到
    // 旧档位），无覆盖时才读配置。
    const int pageFx = (m_livePageTurnFx >= 0) ? m_livePageTurnFx
                                               : Config::instance().pageTurnFx();
    // 滑块跟手预览（onDragPreviewReady）不推动画；它落地成全图时也不再算一次翻页，
    // 否则拖动结束时还会补一次过渡。其余整图换页（含快帧预览后的全图）照常触发。
    const bool fromDragPreview = (path == m_dragPreviewPath);
    m_dragPreviewPath.clear();
    const bool pageTurn = !fromDragPreview && !m_lastShownPath.isEmpty()
                          && m_lastShownPath != path;
    m_lastShownPath = path;
    PerfProbe::markImageShown();
    PerfProbe::mark(PerfProbe::currentSeq(), "show-full", "");
    // 减少动效：切图直接完成，只保留选中描边等颜色/文字状态反馈。
    if (hdrRefresh) {
        m_canvas->replacePixmapInPlace(QPixmap::fromImage(display));
    } else if (pageTurn && pageFx > 0 && !m_zoomLocked && !Chrome::reducedMotion()) {
        m_canvas->setPixmapAnimated(QPixmap::fromImage(display), pageFx, /*fitAfter=*/false);
        m_lastPageTurnFxUsed = pageFx;   // 验收：这一次换页真的用了哪一档
    } else {
        m_canvas->setPixmap(QPixmap::fromImage(display), /*fitAfter=*/false);
        if (pageTurn)
            m_lastPageTurnFxUsed = 0;    // 换页但按「无过渡」上屏
    }
    // 保存缩放状态（键 "config/view/save_zoom_state"）：开关开着且该路径有记录时，
    // 按记录恢复（fit / width / 具体比例）；没有记录才回落到 default_zoom。
    // 锁定缩放优先级更高——它的语义就是「翻页一律沿用上一张比例」。
    // K3 §12.2：fitAfter=false 表示 installTiled 已恢复用户手动视口，
    // 这段适配必须整段跳过，否则会被重新 fit 覆盖。
    QString savedState;
    if (fitAfter) {
    if (!hdrRefresh && Config::instance().saveZoomState() && !m_zoomLocked) {
        savedState = Config::instance().savedViewState(path);
    }
    if (hdrRefresh) {
        // 原地换帧已保留倍率和视口中心。
    } else if (m_pendingPixelUpgrade && prevZoom > 0.0 && !m_lastShownPixelSize.isEmpty()) {
        // #73：全览 → 全分辨率替换。位图从 2046 宽变成 32000 宽，若照抄 savedState
        // 里的比例（那是相对旧位图记的），画面会突然放大十几倍。按宽度比换算，
        // 保持屏上显示尺寸与中心不变——用户看到的是「同一画面变清晰了」。
        const qreal ratio = double(m_lastShownPixelSize.width())
                            / double(qMax(1, display.width()));
        m_canvas->setPixmapPreservingView(QPixmap::fromImage(display), QPointF(0.5, 0.5),
                                          prevZoom * ratio, false, false);
    } else if (m_pictureBorderless) {
        m_canvas->setZoom(prevZoom);
        QRect target(QPoint(), m_canvas->imageViewportRect().size());
        target.moveCenter(geometry().center());
        fitPictureBorderless(target, QPointF(0.5, 0.5));
    } else if (m_zoomLocked && !m_firstImage && prevZoom > 0.0) {
        m_canvas->setPixmapPreservingView(QPixmap::fromImage(display), QPointF(0.5, 0.5),
                                          prevZoom, false, false);
        // 这里不能写 m_zoomMode：锁定只是「沿用比例」，不是把浏览方式改成原始尺寸。
        // 写了会把用户锁定前的模式永久污染成 0，解锁后翻页全部变 100%。
    } else if (savedState == QLatin1String("width")) {
        m_canvas->fitToWidth();
    } else if (savedState == QLatin1String("fit")) {
        m_canvas->fitToWindow();
    } else if (!savedState.isEmpty() && savedState.toDouble() > 0.0) {
        // 恢复用户上次的具体比例（如 300%）；走 setZoom 而不是 setZoomMode，
        // 不污染 m_zoomMode——「缩放状态」只记这一张图，浏览方式仍是全局的。
        m_canvas->setZoom(savedState.toDouble());
    } else if (m_firstImage && Config::instance().defaultZoom() == QLatin1String("actual")) {
        setZoomMode(0);
    } else {
        // 单图与双页拼图走同一条适配：只看 m_zoomMode（0 原始 / 1 窗口 / 2 宽度）
        applyCurrentZoom();
    }
    }   // if (fitAfter)
    // 每次装图后把勾选态/图标对齐（首图、默认 actual、双页拼图都覆盖到）
    syncViewModeActions();
    // #73：记下这次上屏的位图像素尺寸，供「全览→全分辨率」替换时换算缩放。
    m_lastShownPixelSize = display.size();
    // #67：装图 + 适配缩放完成即「渲染上屏」终点；后面的元数据/铬件重排不计入。
    PerfProbe::mark(PerfProbe::currentSeq(), "show-done", "");
    updateShowModeIcon();
    m_firstImage = false;
    updateCanvasLogo();
    // 胶囊第一行 = 翻页进度（对齐原型 #pageSlider）；单张目录时控件自动禁用。
    // 页码与滑杆对应「已显示」的图：慢图等待期间页码停在上一张，目标页码由
    // 等待提示表达（派单 §二：页码与已显示图片对应）。
    m_control->setPage(pageForIndex(m_displayedIndex), m_dir->count());
    // 包内条目：大小/时间从 zip 中央目录注入（虚拟路径没有磁盘 stat）
    m_metadata->showImage(path, image, ArchiveStore::entryBytes(path),
                          ArchiveStore::entryModified(path), currentImageLogicalSize());
    // 信息浮层宽度随元数据自适应，换图后重排一次几何
    applyChromeLayout();
    m_browser->setCurrent(m_displayedIndex);
    if (m_overview) {
        m_overview->setCurrent(m_displayedIndex);
    }
    setWindowTitle(ArchiveStore::displayName(path) + QStringLiteral(" - ") + QGuiApplication::applicationDisplayName());
    m_topBar->setTitle(ArchiveStore::displayName(path));
    // D1-2(b)：帧导航（多帧探测/整套帧解码）移出 GUI 线程，后台备好再换入。
    // S3a 巨图不做帧扫描：避免 QImageReader 在超大 TIFF 上另开一条整图/多帧路径。
    // K3 T4：首建在飞时也不开帧探测——否则会和 TileBuilder 的 readOverview
    // 并发读同一个 PNG（实测崩溃），瓦片页本身也没有帧导航语义。
    if (!pyramidActive() && !m_pngBuilding) {
        openFramesAsync(path);
    }
    // 动图打开即自动播放（P0：仅 GIF）；换到静态图 / 多页 TIFF / 双页模式则停。
    // 这里不弹 toast（自动行为不打扰），空格切换时才提示。
    if (m_frames->hasFrames() && m_frames->animatable() && !isSpreadMode()) {
        startAnimation();
    } else {
        stopAnimation();
    }
    // 播放栏按新图重置显隐与帧状态，再并入既有铬件几何重排一次。
    syncPlayBarState();
    applyChromeLayout();
    // 按图调窗：仅「启动带文件 / 文件→打开」路径触发一次（fitWindowToImage 内部
    // 自清理 m_fitWindowPending 并受设置「根据图片大小调节窗口大小」控制）
    fitWindowToImage();
    // 装图全链路（含按图调窗引发的 resize→fit）结束，恢复写盘
    m_zoomSaveGuard = false;
    // #67：本图阶段耗时 + 资源占用落到性能页（HUD 关着也只存快照，不额外画）。
    perfFinishLoad();
    // K3 §12.2：首屏装完写视口基线（仅用于 PNG 首建切源的用户手动调整检测）。
    if (m_canvas) {
        m_canvas->noteFitBaseline();
    }
}

// 360° 全景识别（派单 2026-11-20「识别结果与入口」）：只扫 JPEG 头部 XMP，
// 走线程池，绝不阻塞上屏。m_panoGen 是代次令牌：换图即自增，旧结果回来直接丢弃，
// 所以「连续切到普通图时旧图的入口不会留在新图上」不靠时序、靠代次保证。
void MainWindow::updatePanoProbe(const QString &path)
{
    const quint64 gen = ++m_panoGen;
    m_panoPath = path;
    m_pano = Pano::Info();
    if (m_panoChip) {
        m_panoChip->setActive(false);
    }
    // 双页拼图是一张合成图，压缩包条目没有独立路径，都不参与全景判定。
    if (path.isEmpty() || isSpreadMode() || ArchiveStore::isEntryPath(path)) {
        return;
    }
    const QString suffix = QFileInfo(path).suffix().toLower();
    const bool jpegLike = suffix == QLatin1String("jpg")
                          || suffix == QLatin1String("jpeg")
                          || suffix == QLatin1String("jfif");
    const bool hdrLike = HdrExrDecode::isHdrSuffix(suffix)
                         || HdrExrDecode::isExrSuffix(suffix);
    if (!jpegLike && !hdrLike) {
        return;   // 只认 JPEG 与 HDR/EXR：其它格式连头部扫描都不做
    }

    auto *watcher = new QFutureWatcher<Pano::Info>(this);
    connect(watcher, &QFutureWatcher<Pano::Info>::finished, this, [this, watcher, gen, path]() {
        const Pano::Info info = watcher->result();
        watcher->deleteLater();
        if (gen != m_panoGen || path != m_panoPath || path != m_displayedPath) {
            return;   // 已翻到别的图，旧结果作废
        }
        m_pano = info;
        if (m_panoChip) {
            m_panoChip->setActive(info.autoEntry && !m_pictureBorderless);
            if (m_panoChip->isVisible()) {
                applyChromeLayout();
            }
        }
    });
    // S2.5：全景探测（读头部判等距柱状/球面）收口到共享工作池的 Background 车道。
    watcher->setFuture(DecodeService::instance().submit(DecodeService::Lane::Background,
        [path]() { return Pano::probeFile(path); }));
}

// D1-2(b)：动图帧表/整套帧解码移出 GUI 线程。首帧已随全图上屏，FrameNavigator 在
// 后台线程构造并 open(path)，完成后按「开图代次 + 当前显示路径」双令牌校验：旧图的
// 后台结果回来直接删除，不换入、不启动播放。
void MainWindow::openFramesAsync(const QString &path)
{
    const quint64 gen = m_openGeneration;
    auto *watcher = new QFutureWatcher<FrameNavigator *>(this);
    connect(watcher, &QFutureWatcher<FrameNavigator *>::finished, this,
            [this, watcher, gen, path]() {
        FrameNavigator *nav = watcher->result();
        watcher->deleteLater();
        if (!nav) {
            return;
        }
        if (gen != m_openGeneration || path != m_displayedPath) {
            delete nav;
            return;
        }
        stopAnimation();
        delete m_frames;
        m_frames = nav;
        if (m_frames->hasFrames() && m_frames->animatable() && !isSpreadMode()) {
            startAnimation();
        }
        syncPlayBarState();
        updateInfoOverlay();
    });
    // S2.5：动图整套帧解码（当前显示图的播放帧表）收口到共享工作池的
    // InteractiveFast 车道（用户正在看这张图的后续帧，属前台）。
    watcher->setFuture(DecodeService::instance().submit(DecodeService::Lane::InteractiveFast,
        [path]() -> FrameNavigator * {
        auto *nav = new FrameNavigator;
        nav->open(path);
        return nav;
    }));
}

// 全景入口唯一落点：组件已装 → 独立进程；未装 → 定位「设置 → 扩展」的组件行；
// 启动失败 → 保留原图与原缩放，只给可操作提示（派单「组件缺失/启动失败」条）。
// 2026-11-28 起右键入口常驻：未识别图也允许按等距柱状图强制打开；已识别球形图
// 沿用 GPano 真实初始视角。识别口径与主窗胶囊（PanoChip）条件均不在此改动。
void MainWindow::onOpenPano()
{
    // 路径口径：以「真正上屏的图」为准（m_displayedPath），不是识别探测的
    // m_panoPath。快帧预览会清空 m_panoPath，换图/关闭弹窗后若沿用旧探测路径，
    // 会把组件的 --image 指向已翻走的图，表现为「点右键完全没反应」。
    // m_currentPath 是「正在加载的目标」，仅在还没上屏时兜底；探测路径最后兜底。
    const QString path = !m_displayedPath.isEmpty() ? m_displayedPath
                        : (!m_currentPath.isEmpty() ? m_currentPath : m_panoPath);
    if (path.isEmpty() || !QFileInfo::exists(path)) {
        if (m_toast) {
            m_toast->showMessage(tr("当前图片不可用"), Chrome::Toast::Tone::Warning);
        }
        return;
    }
    Pano::Info view = m_pano;
    const bool eligible = m_pano.eligible() && m_panoPath == path;
    if (!eligible) {
        // 未识别 / 标记不可用：回落默认视角（heading 0 / pitch 0 / fov 75），
        // 先给一条轻提示再拉起组件。
        view = Pano::Info();
        view.fov = 75.0;
        if (m_toast) {
            m_toast->showMessage(tr("未检测到全景标记，按等距柱状图打开"),
                                 Chrome::Toast::Tone::Info);
        }
    }
    QString error;
    if (PanoExt::Manager::instance().launch(path, view, &error)) {
        return;
    }
    const PanoExt::Status st = PanoExt::Manager::instance().status();
    if (st.state != PanoExt::State::Installed) {
        onSettings();
        if (auto *dlg = qobject_cast<SettingsDialog *>(m_settingsDlg.data())) {
            dlg->focusExtensionsPage();
        }
        if (m_toast) {
            m_toast->showMessage(tr("360° 全景查看器未安装，已定位到「设置 → 扩展」"),
                                 Chrome::Toast::Tone::Info);
        }
        return;
    }
    if (m_toast) {
        m_toast->showMessage(error, Chrome::Toast::Tone::Error);
    }
}

// 实况探测（B1 / Issue #12）：与全景同一套范式 —— 切图即异步跑一次纯字节扫描，
// m_liveGen 是代次令牌，快速翻图时旧结果回来直接丢弃。探测本身不解码视频、不读
// 整张图，命中才显示「实况播放」入口；不命中（含伪 XMP、损坏 livp）安静退出。
void MainWindow::updateLiveProbe(const QString &path)
{
    const quint64 gen = ++m_liveGen;
    m_livePath = path;
    m_live = LivePhoto::Info();
    if (m_liveChip) {
        m_liveChip->setActive(false);
    }
    // 双页拼图是合成图、压缩包条目没有独立路径：都不参与实况判定。
    if (path.isEmpty() || isSpreadMode() || ArchiveStore::isEntryPath(path)) {
        return;
    }
    // 只有可能承载实况的格式才探：JPEG（XMP / Samsung 标记 / 侧车主图）、
    // HEIC/HEIF/PNG（侧车主图）、.livp（Apple 容器）。其余格式连文件都不开。
    const QString suffix = QFileInfo(path).suffix().toLower();
    static const QSet<QString> kLiveSuffixes = {
        QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("jfif"),
        QStringLiteral("heic"), QStringLiteral("heif"), QStringLiteral("hif"),
        QStringLiteral("png"), QStringLiteral("livp"),
    };
    if (!kLiveSuffixes.contains(suffix)) {
        return;
    }

    auto *watcher = new QFutureWatcher<LivePhoto::Info>(this);
    connect(watcher, &QFutureWatcher<LivePhoto::Info>::finished, this,
            [this, watcher, gen, path]() {
        const LivePhoto::Info info = watcher->result();
        watcher->deleteLater();
        if (gen != m_liveGen || path != m_livePath || path != m_displayedPath) {
            return;   // 已翻到别的图，旧结果作废
        }
        m_live = info;
        if (m_liveChip) {
            m_liveChip->setActive(info.live && !m_pictureBorderless);
            if (m_liveChip->isVisible()) {
                applyChromeLayout();
            }
        }
    });
    watcher->setFuture(DecodeService::instance().submit(DecodeService::Lane::Background,
        [path]() { return LivePhoto::probeFile(path); }));
}

// 实况入口统一落点（与 onOpenPano 同口径）：已装 → 拉起 soleview-live（组件自己
// 复核来源）；未装 → 定位「设置 → 扩展」第二张卡片；启动失败给可操作的 toast。
void MainWindow::onOpenLive()
{
    const QString path = !m_displayedPath.isEmpty() ? m_displayedPath
                        : (!m_currentPath.isEmpty() ? m_currentPath : m_livePath);
    if (path.isEmpty() || !QFileInfo::exists(path)) {
        if (m_toast) {
            m_toast->showMessage(tr("当前图片不可用"), Chrome::Toast::Tone::Warning);
        }
        return;
    }
    QString error;
    if (LivePhotoExt::Manager::instance().launch(path, &error)) {
        return;
    }
    const LivePhotoExt::Status st = LivePhotoExt::Manager::instance().status();
    if (st.state != LivePhotoExt::State::Installed) {
        onSettings();
        if (auto *dlg = qobject_cast<SettingsDialog *>(m_settingsDlg.data())) {
            dlg->focusExtensionsPage();
        }
        if (m_toast) {
            m_toast->showMessage(tr("实况照片查看器未安装，已定位到「设置 → 扩展」"),
                                 Chrome::Toast::Tone::Info);
        }
        return;
    }
    if (m_toast) {
        m_toast->showMessage(error, Chrome::Toast::Tone::Error);
    }
}

// 「导出动态视频…」：主程序内的纯字节拷贝（零重编码），不装组件也能用。
// 大于几十 MB 的视频在后台线程搬运，避免 UI 假死；导出结果只给名字与 toast。
void MainWindow::onExportLiveVideo()
{
    if (m_liveExportBusy) {
        return;
    }
    const QString path = !m_displayedPath.isEmpty() ? m_displayedPath
                        : (!m_currentPath.isEmpty() ? m_currentPath : m_livePath);
    if (path.isEmpty() || !QFileInfo::exists(path)) {
        if (m_toast) {
            m_toast->showMessage(tr("当前图片不可用"), Chrome::Toast::Tone::Warning);
        }
        return;
    }
    LivePhoto::Info info = (m_live.valid() && m_livePath == path) ? m_live
                                                                 : LivePhoto::probeFile(path);
    if (!info.live) {
        if (m_toast) {
            m_toast->showMessage(tr("当前图片没有可导出的动态视频"), Chrome::Toast::Tone::Warning);
        }
        return;
    }

    const bool apple = info.flavor == QLatin1String("livp")
                       || info.flavor == QLatin1String("apple-sidecar");
    const QString ext = apple ? QStringLiteral("mov") : QStringLiteral("mp4");
    const QFileInfo fi(path);
    QString dest = QFileDialog::getSaveFileName(
        this, tr("导出动态视频"),
        QDir(fi.absolutePath()).filePath(fi.completeBaseName() + QLatin1Char('.') + ext),
        tr("视频 (*.mp4);;QuickTime (*.mov)"));
    if (dest.isEmpty()) {
        return;
    }
    if (QFileInfo(dest).suffix().isEmpty()) {
        dest += QLatin1Char('.') + ext;
    }

    m_liveExportBusy = true;
    auto *watcher = new QFutureWatcher<QString>(this);   // 返回值：空=成功，否则为错误文本
    connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher, dest]() {
        const QString error = watcher->result();
        watcher->deleteLater();
        m_liveExportBusy = false;
        if (!m_toast) {
            return;
        }
        if (error.isEmpty()) {
            m_toast->showMessage(tr("已导出动态视频：%1").arg(QFileInfo(dest).fileName()),
                                 Chrome::Toast::Tone::Success);
        } else {
            m_toast->showMessage(error, Chrome::Toast::Tone::Error);
        }
    });
    watcher->setFuture(QtConcurrent::run([info, dest]() {
        QString error;
        if (LivePhoto::extractVideoToFile(info, dest, &error)) {
            return QString();
        }
        return error;
    }));
}

// 按当前图片像素尺寸调窗（键 "config/etc/fit_window_to_image"）：
// 目标尺寸 = 图片 + 顶部铬件/底部胶囊等固定开销，clamp 到可用屏幕 80% 后居中。
// 只在 m_fitWindowPending 置位（openFileFitting / 文件→打开）时执行一次；
// 翻页/拖放/换目录等其它打开路径不置位，窗口不跟着每张图跳。
void MainWindow::fitWindowToImage()
{
    if (!m_fitWindowPending || m_currentImage.isNull()) {
        return;
    }
    m_fitWindowPending = false;
    if (m_pictureBorderless || !Config::instance().fitWindowToImage()) {
        return;
    }
    // 互斥兜底：锁定窗口大小时不做按图调窗（开锁时已把该设置落盘为关，
    // 这里防外部直接改 ini 后两条行为打架；锁定优先）。
    if (Config::instance().lockWindowSize()) {
        return;
    }
    QScreen *screen = QGuiApplication::screenAt(QCursor::pos());
    if (!screen) {
        screen = QGuiApplication::primaryScreen();
    }
    if (!screen) {
        return;
    }
    const QRect avail = screen->availableGeometry();
    const QSize img = currentImageLogicalSize();
    // 固定开销估算：顶部铬件（kTopChromeH）+ 底部胶囊 72 + 视口留白 16；
    // 窗口自带最小尺寸兜底，不会缩到不可用。
    const int kOverheadH = kTopChromeH + 72 + 16;
    const int maxW = qRound(avail.width() * 0.8);
    const int maxH = qRound(avail.height() * 0.8);
    const int w = qBound(200, img.width(), maxW);
    const int h = qBound(160, img.height() + kOverheadH, maxH);
    resize(w, h);
    move(avail.x() + (avail.width() - w) / 2, avail.y() + (avail.height() - h) / 2);
}

// 锁定窗口大小（视图菜单勾选项，键 config/lock_window_size）。
// 互斥：开启时把「根据图片大小调节窗口大小」落盘为关 —— 按图调窗每次「打开」
// 都会 resize，与「尺寸钉死」直接冲突；规则是锁定优先，关锁不解锁被取消的项。
void MainWindow::onToggleWindowSizeLock(bool on)
{
    leavePictureBorderless();
    Config::instance().settings().setValue(QStringLiteral("config/lock_window_size"), on);
    const bool fitTurnedOff = on && Config::instance().fitWindowToImage();
    if (fitTurnedOff) {
        Config::instance().settings().setValue(
            QStringLiteral("config/etc/fit_window_to_image"), false);
    }
    applyWindowSizeLock();
    if (m_toast) {
        m_toast->showMessage(fitTurnedOff
            ? tr("已关闭「根据图片大小调节窗口大小」（与锁定窗口大小互斥）")
            : (on ? tr("窗口大小：锁定") : tr("窗口大小：解锁")));
    }
}

// 最大化/还原的唯一入口（标题栏按钮、画布双击、验收探针都走这里）。
// 锁定窗口大小时直接拦下：setFixedSize 会把最大化几何夹回原尺寸，但窗口状态位
// 仍会变成 maximized —— 解锁瞬间窗口会突然铺满全屏，前后不一致。所以入口拦，
// 并 toast 说明「先解锁」。
void MainWindow::onToggleMaximize()
{
    if (m_pictureBorderless) {
        leavePictureBorderless();
        return;
    }
    if (Config::instance().lockWindowSize() && !isMaximized()) {
        if (m_toast) {
            m_toast->showMessage(tr("窗口大小已锁定，先解锁才能最大化"));
        }
        return;
    }
    isMaximized() ? showNormal() : showMaximized();
}

// 锁定约束的唯一落点：只按配置落/解，不改配置、不弹 toast。
// 调用来源 —— 菜单勾选、启动（applyRuntimeSettings）、全屏进出（changeEvent /
// toggleFullscreen）。「全屏优先」：全屏期间必须松绑（不松绑 Qt 会把全屏几何夹回
// 锁定尺寸），但 m_lockSizeHint 保留，退出全屏按它锁回。
void MainWindow::applyWindowSizeLock()
{
    if (m_pictureBorderless)
        return;
    const bool wantLock = Config::instance().lockWindowSize();
    if (!wantLock) {
        m_lockSizeHint = QSize();
        if (m_windowSizeLocked) {
            m_windowSizeLocked = false;
            setMinimumSize(360, 260);   // 构造里的最小尺寸下限
            setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
        }
        return;
    }
    if (isFullScreen()) {
        if (m_windowSizeLocked) {
            m_windowSizeLocked = false;
            setMinimumSize(360, 260);
            setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
        }
        return;
    }
    if (!m_lockSizeHint.isValid()) {
        // 首次落锁：最大化状态下先还原，按还原后的普通尺寸锁（不把屏幕尺寸当锁定尺寸）
        if (isMaximized()) {
            showNormal();
        }
        m_lockSizeHint = size();
    }
    m_windowSizeLocked = true;
    setFixedSize(m_lockSizeHint);
}

void MainWindow::updateCanvasLogo()
{
    const bool empty = m_currentImage.isNull() && !m_firstLoadPending;
    if (empty && m_pictureBorderless) {
        leavePictureBorderless();
        return;
    }
    m_canvas->setLogoVisible(false);
    if (m_emptyState) {
        m_emptyState->setVisible(empty);
        if (empty) {
            m_emptyState->raise();
        }
    }
    if (m_statusOverlay) {
        m_statusOverlay->setVisible(!empty && !m_pictureBorderless);
    }
    if (empty) {
        if (m_statusOverlay) {
            m_statusOverlay->clear();
        }
        m_dockHideTimer->stop();
        setDockVisible(false, false);
        m_dockPhase = ChromePhase::Hidden;
    } else if (m_dockLocked) {
        setDockVisible(true, false);
        m_dockPhase = ChromePhase::Visible;
    } else {
        // 翻页会经过这里。之前无条件隐藏胶囊、再被热区轮询唤出，点一下就是
        // 一次「闪」。改为按鼠标实际位置重新判定，鼠标还在胶囊上就保持原样。
        updateChromeProximity();
    }
    updateInfoOverlay();
}

void MainWindow::updateInfoOverlay()
{
    if (!m_statusOverlay) {
        return;
    }
    const bool previewHasSource = m_tilePreviewPath == m_currentPath
                                  && m_previewSourceSize.isValid();
    if (m_currentPath.isEmpty()
        || (m_currentImage.isNull() && !previewHasSource)) {
        m_statusOverlay->clear();
        return;
    }
    const QFileInfo fi(m_currentPath);
    const QSize logicalSize = currentImageLogicalSize();
    QStringList parts;
    parts << QStringLiteral("%1 × %2").arg(logicalSize.width()).arg(logicalSize.height());
    // 字节数：磁盘文件读 QFileInfo；包内条目取中央目录里的未压缩大小
    // （虚拟路径在磁盘上不存在，fi.size() 恒为 0，直接显示会误导）
    // #53：UNC 不做磁盘 stat（GUI 线程 SMB 往返，掉线时卡几十秒）——网络文件
    // 这里不显示大小段；包内条目仍走中央目录。
    const qint64 bytes = PathNormalize::isUncPath(m_currentPath)
                             ? ArchiveStore::entryBytes(m_currentPath)
                             : (fi.exists() ? fi.size()
                                            : ArchiveStore::entryBytes(m_currentPath));
    if (bytes >= 0) {
        if (bytes >= 1024 * 1024) {
            parts << QStringLiteral("%1 MB").arg(bytes / 1024.0 / 1024.0, 0, 'f', 1);
        } else {
            parts << QStringLiteral("%1 KB").arg(qMax<qint64>(1, bytes / 1024));
        }
    }
    QString suffix = fi.suffix().toUpper();
    if (suffix == QLatin1String("JPG")) {
        suffix = QStringLiteral("JPEG");
    } else if (suffix == QLatin1String("TIF")) {
        suffix = QStringLiteral("TIFF");
    }
    if (!suffix.isEmpty()) {
        parts << suffix;
    }
    if (m_pyramid && m_pyramidPath == m_currentPath && !m_pyramid->info().hasReduced) {
        parts << tr("无缩略层·总览为抽样");
    }
    // #73：位图是按视口降采样的全览，不是逐像素原图。明确标出来，避免用户
    // 以为放大后看到的就是原始细节（补细节属 #25 阶段二）。
    if (!m_currentImage.text(QStringLiteral("soleview/sourceWidth")).isEmpty()) {
        parts << tr("概览");
    }
    if (!m_iccFallbackPath.isEmpty() && m_iccFallbackPath == m_currentPath) {
        parts << tr("ICC·已回退安全解码");
    }
    // 多帧文件：信息行追加当前帧 / 总帧。图片序号（1/6）在 setCounter，
    // 帧号（12/48）只进这里，两个计数不能混。
    // 「不显示动画信息控制」只作用于自动播放格式（GIF/MNG）：多页 TIFF 是
    // 逐帧翻阅，帧号不属于动画控制，开关关闭时仍然保留。
    // SET-04 即时预览：设置页会话内以运行态覆盖值为准（不写配置）。
    const bool showAnim = m_liveAnimControlOverrideSet
                              ? m_liveAnimControlOverride
                              : Config::instance().showAnimControl();
    if (m_frames && m_frames->hasFrames()
        && (!m_frames->animatable() || showAnim)) {
        // MNG 顺序模式不预扫描总帧数，frameCount()=0 表示未知，只显示当前帧号
        const int total = m_frames->frameCount();
        parts << (total > 1
                      ? tr("第 %1/%2 帧").arg(m_frames->frameIndex() + 1).arg(total)
                      : tr("第 %1 帧").arg(m_frames->frameIndex() + 1));
    }
    m_statusOverlay->setImageInfo(parts.join(QStringLiteral("  •  ")));

    updatePageCounter();
}

// 右下页码单独可刷新：目录被外部增删后列表长度/页位会变，但画面不重解码、
// 不经过 showImage，所以这里从目录状态直接重算一次计数。
void MainWindow::updatePageCounter()
{
    if (m_dir) {
        const QStringList files = m_dir->files();
        const int index = m_dir->index();
        if (!files.isEmpty() && index >= 0) {
            m_pendingCounter =
                QStringLiteral("%1 / %2").arg(index + 1).arg(files.size());
        } else {
            m_pendingCounter.clear();
        }
    }
    applyCounterVisibility();
}

// 左下图片信息与右下页码属于固定状态层：悬浮岛出现、淡入或锁定时都不改
// 基线，也不把页码切走。岛本身维持既定位置和内容。
void MainWindow::applyCounterVisibility()
{
    if (!m_statusOverlay) return;
    m_statusOverlay->setCounter(m_pendingCounter);
}

void MainWindow::updateStatus(const QString &path)
{
    // 状态并入标题栏（原版无状态栏）。包内条目显示「包名 › 内部路径」，
    // 与目录浏览的「文件名」同一位置、同一形态（派单 §五.5）。
    setWindowTitle(ArchiveStore::displayName(path) + QStringLiteral(" - ") + QGuiApplication::applicationDisplayName());
    m_topBar->setTitle(ArchiveStore::displayName(path));
}

void MainWindow::onActivateImage(int index)
{
    m_dir->setIndex(index);
    const QString p = m_dir->current();
    if (!p.isEmpty()) {
        jumpTo(p);
    }
}

// ---------------------------------------------------------------------------
// 浏览 / 视图
// ---------------------------------------------------------------------------

void MainWindow::onFit()        { setZoomMode(1); }
void MainWindow::onFitWidth()  { setZoomMode(2); }
void MainWindow::onActualSize() { setZoomMode(0); }
void MainWindow::onZoomIn()
{
    // 总览打开时，底栏 ＋ 与 Ctrl＋ 同一套入口：放大缩略图卡片一档；否则照常缩放当前图片。
    if (m_overview && m_overview->isVisible()) {
        if (m_overview->zoomStepIn()) {
            syncOverviewZoomCapsule();
        }
        return;
    }
    m_canvas->zoomIn();
}

void MainWindow::onZoomOut()
{
    if (m_overview && m_overview->isVisible()) {
        if (m_overview->zoomStepOut()) {
            syncOverviewZoomCapsule();
        }
        return;
    }
    m_canvas->zoomOut();
}

// 底岛缩放胶囊点击：任何非 100% 的状态第一步都回原始尺寸，之后在
// 100% ↔ 适合窗口 之间循环（42% → 100% → 适合 → 100% → …）。
// 状态真源是画布标志（与左下缩放浮标同源）：滚轮手动缩放后胶囊跟实际画面走。
void MainWindow::onZoomCapsuleToggle()
{
    // 总览态胶囊只显示缩略图档位，不参与画布 100% ↔ 适合窗口 的循环切换。
    if (m_overview && m_overview->isVisible()) {
        return;
    }
    if (!m_canvas || m_currentImage.isNull()) {
        return;
    }
    if (!m_canvas->isFitToWindow() && !m_canvas->isFitToWidth()
        && qFuzzyCompare(m_canvas->zoom(), 1.0)) {
        setZoomMode(1);   // 100% → 适合窗口
    } else {
        setZoomMode(0);   // 自定义比例 / 适合宽度 → 100%
    }
}

// 底岛缩放胶囊与画布真实状态对表：text=显示文案，kind=下一步语义
// （0=自定义比例 1=原始 100% 2=适合窗口）。不读 m_zoomMode——滚轮只是临时
// 偏离，胶囊只负责准确反映当前画面。
void MainWindow::syncZoomCapsule()
{
    if (!m_control || !m_canvas) {
        return;
    }
    const qreal z = m_canvas->zoom();
    if (m_canvas->isFitToWindow()) {
        m_control->setZoomState(tr("适合"), 2);
    } else if (!m_canvas->isFitToWidth() && qFuzzyCompare(z, 1.0)) {
        m_control->setZoomState(QStringLiteral("100%"), 1);
    } else {
        m_control->setZoomState(QStringLiteral("%1%").arg(qRound(z * 100.0)), 0);
    }
}

// 总览态胶囊：显示缩略图档位（n/5），kind=3 为总览档位语义——不再报画布倍率，
// 点击也不触发 100% ↔ 适合窗口 循环。退出总览后由 syncZoomCapsule() 恢复画布状态。
void MainWindow::syncOverviewZoomCapsule()
{
    if (!m_control || !m_overview) {
        return;
    }
    m_control->setZoomState(
        tr("%1 / %2").arg(m_overview->zoomStep() + 1)
                     .arg(OverviewPanel::zoomStepCount),
        3);
}

// 缩放维度统一入口：0=原始 1=适合窗口 2=适合宽度。只改缩放，不动双页。
void MainWindow::setZoomMode(int mode)
{
    const bool tilePreviewing = !m_tilePreviewPath.isEmpty()
                                && m_tilePreviewPath == m_currentPath;
    // 瓦片预览期间只记 100% 意图，装源后由 installPngTile 兑现；切到其它模式、
    // 换图或失败都要让旧意图失效。
    m_zoomActualPending = tilePreviewing && mode == 0;
    // S1.5：切 100%（mode=0）时，若屏上还是普通快帧，立刻补全分辨率。
    // 瓦片冷开期间必须只更新缩放意图，由既有 TileBuilder/installPngTile 兑现；
    // 否则会在首建进行中再发起一遍 ImageCache 整图解码（复审 HOLD）。
    if (mode == 0 && m_cache && m_tilePreviewPath != m_currentPath
        && !m_previewOnlyPath.isEmpty()
        && m_previewOnlyPath == m_currentPath) {
        m_cache->requestFull(m_previewOnlyPath, m_lastPreviewSize, false, false);
    }
    m_zoomMode = mode;
    applyCurrentZoom();
    syncViewModeActions();
    updateShowModeIcon();
}

// 只用 m_zoomMode 适配画布。单图与双页拼图共用这一条 ——
// 以前双页分支硬编码 fitToWindow()，就是「双页 + 原始大小」被吃掉的根因。
void MainWindow::applyCurrentZoom()
{
    if (!m_canvas) {
        return;
    }
    switch (m_zoomMode) {
    case 0:
        m_canvas->zoomActual();
        break;
    case 2:
        m_canvas->fitToWidth();
        break;
    case 1:
    default:
        m_canvas->fitToWindow();
        break;
    }
    // 缩放方式落定后对表底岛胶囊：若新比例与之前相同（如本就 100%），画布不发
    // zoomChanged，这里必须主动同步，否则胶囊的文案与下一步语义会停在旧状态。
    syncZoomCapsule();
}

// 硬规则：菜单勾选、画面、内部状态三者同步。任何改状态的地方都调它。
void MainWindow::syncViewModeActions()
{
    if (actActualSize) {
        actActualSize->setChecked(m_zoomMode == 0);
    }
    if (actFit) {
        actFit->setChecked(m_zoomMode == 1);
    }
    if (actFitWidth) {
        actFitWidth->setChecked(m_zoomMode == 2);
    }
    if (actTwoL2R) {
        actTwoL2R->setChecked(m_spreadMode == 3);
    }
    if (actTwoR2L) {
        actTwoR2L->setChecked(m_spreadMode == 4);
    }
}

void MainWindow::updateShowModeIcon()
{
    // v2 单行顶栏不再展示浏览方式小图；保留调用点，避免既有装图流程分叉。
}

// 冒烟自动化：单命令驱动（--smoke next10 等）。命令在首图就绪后由 main() 调度。
// 命令集随 P0 任务扩展：翻页/浏览方式/排序/文件夹跳转/幻灯片。
void MainWindow::runSmokeCommand(const QString &cmd)
{
    const QString c = cmd.trimmed();
    if (c == QLatin1String("next"))            onNext();
    else if (c == QLatin1String("prev"))       onPrev();
    else if (c == QLatin1String("next10"))     onNext10();
    else if (c == QLatin1String("prev10"))     onPrev10();
    else if (c == QLatin1String("first"))      onFirst();
    else if (c == QLatin1String("last"))       onLast();
    else if (c == QLatin1String("nextfolder")) onNextFolder();
    else if (c == QLatin1String("prevfolder")) onPrevFolder();
    // dockpos[:out] —— 报「更多」按钮的全局中心与 DPR，桌面点击取证用。
    else if (c.startsWith(QLatin1String("dockpos"))) {
        const QString prefix = QStringLiteral("dockpos:");
        const QString out = c.startsWith(prefix) ? c.mid(prefix.size()).trimmed()
                                                 : QStringLiteral("Temp/dock-pos.txt");
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            const QRect r = m_control ? m_control->moreButtonRect() : QRect();
            const QPoint g = (m_control && !r.isNull())
                                 ? m_control->mapToGlobal(r.center()) : QPoint(-1, -1);
            QTextStream ts(&f);
            ts << "win=" << frameGeometry().x() << "," << frameGeometry().y() << ","
               << width() << "x" << height()
               << " moreGlobal=" << g.x() << "," << g.y()
               << " dpr=" << devicePixelRatioF()
               << " screen=" << QGuiApplication::primaryScreen()->geometry().width() << "x"
               << QGuiApplication::primaryScreen()->geometry().height() << "\n";
        }
    }
    // qactivate —— 把窗口提到前台（焦点/Esc 回收只有活动窗口才成立）。
    else if (c == QLatin1String("qactivate")) {
        raise();
        activateWindow();
    }
    // winsize:WxH —— 底栏收纳验收：改窗口客户区尺寸，触发真实 resizeEvent 重排。
    else if (c.startsWith(QLatin1String("winsize:"))) {
        const QStringList a = c.mid(8).split(QLatin1Char('x'));
        if (a.size() == 2 && a.at(0).toInt() > 0 && a.at(1).toInt() > 0) {
            resize(a.at(0).toInt(), a.at(1).toInt());
            applyChromeLayout();
        }
    }
    // dockdump[:out] —— 档位/可用宽/实际宽/隐藏动作/更多按钮/播放栏一次落盘（追加行）。
    else if (c.startsWith(QLatin1String("dockdump"))) {
        const QString out = c.startsWith(QLatin1String("dockdump:"))
                                ? c.mid(9).trimmed() : QStringLiteral("Temp/dock-tiers.txt");
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << "label=" << qEnvironmentVariable("QUIKVIEW_PROBE_LABEL")
               << " win=" << width() << "x" << height()
               << " borderless=" << (m_pictureBorderless.has_value() ? 1 : 0)
               << " " << (m_control ? m_control->layoutDump() : QStringLiteral("control=0"))
               << " playbar=" << (m_playBar && m_playBar->isVisible() ? 1 : 0)
               << " moremenu=" << (m_dockMoreMenu && m_dockMoreMenu->isVisible() ? 1 : 0)
               << "\n";
        }
    }
    // dockmore —— 从「更多」按钮真实弹菜单（菜单可达性与截图取证）。
    else if (c == QLatin1String("dockmore")) {
        const QRect r = m_control ? m_control->moreButtonRect() : QRect();
        if (m_control && !r.isNull()) {
            showDockMoreMenu(m_control->mapToGlobal(r.center()));
        }
    }
    // dockenter —— 在「更多」上按回车，验证键盘入口能重新弹出菜单。
    else if (c == QLatin1String("dockenter")) {
        if (m_control) {
            QKeyEvent down(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QApplication::sendEvent(m_control, &down);
            QKeyEvent up(QEvent::KeyRelease, Qt::Key_Return, Qt::NoModifier);
            QApplication::sendEvent(m_control, &up);
        }
    }
    // dockmoreesc —— 弹菜单后 80ms 对活动弹层发 Esc，随后由 dockfocus 取证焦点回收。
    else if (c == QLatin1String("dockmoreesc")) {
        const QRect r = m_control ? m_control->moreButtonRect() : QRect();
        if (m_control && !r.isNull()) {
            showDockMoreMenu(m_control->mapToGlobal(r.center()));
            QTimer::singleShot(80, this, []() {
                if (QWidget *popup = QApplication::activePopupWidget()) {
                    QKeyEvent ev(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                    QApplication::sendEvent(popup, &ev);
                }
            });
        }
    }
    // dockfocus[:out] —— 键盘焦点是否回到「更多」（Esc 关菜单后的唯一正确落点）。
    else if (c.startsWith(QLatin1String("dockfocus"))) {
        const bool direct = c.startsWith(QLatin1String("dockfocusnow"));
        if (direct && m_control) {
            m_control->focusMore();
        }
        const QString prefix = direct ? QStringLiteral("dockfocusnow:")
                                      : QStringLiteral("dockfocus:");
        const QString out = c.startsWith(prefix) ? c.mid(prefix.size()).trimmed()
                                                 : QStringLiteral("Temp/dock-focus.txt");
        QFile f(out.isEmpty() ? QStringLiteral("Temp/dock-focus.txt") : out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << "moreFocus=" << (m_control && m_control->moreFocusHeld() ? 1 : 0)
               << " direct=" << (direct ? 1 : 0)
               << " menuOpen=" << (m_dockMoreMenu && m_dockMoreMenu->isVisible() ? 1 : 0)
               << " tier=" << (m_control ? m_control->tierLevel() : -1)
               << " fw=" << (window()->focusWidget()
                                    ? window()->focusWidget()->metaObject()->className()
                                    : "none")
               << " " << (m_control ? m_control->layoutDump() : QString()) << "\n";
        }
    }
    // burst:<next|prev>:<次数>:<间隔ms> —— 进程内快速连发，模拟按住方向键翻页。
    // 用冒号分隔：--smoke 本身用逗号拆命令，逗号会把一条 burst 拆成多条。
    // 走真实 onNext/onPrev 路径（含 loadAsync 的 input 打点），不绕过任何调度逻辑；
    // 现有 --smoke 每条命令固定 1.3s 间隔，测不出「连按/快速反向」的真实节奏。
    else if (c.startsWith(QLatin1String("burst:"))) {
        const QStringList a = c.mid(6).split(QLatin1Char(':'));
        const QString dir = a.value(0);
        const int n = a.value(1).toInt();
        const int gap = a.value(2).toInt();
        if ((dir == QLatin1String("next") || dir == QLatin1String("prev"))
            && n > 0 && gap > 0) {
            m_flipMode = dir;
            auto *timer = new QTimer(this);
            auto *count = new int(0);
            connect(timer, &QTimer::timeout, this, [this, timer, count, dir, n]() {
                if (*count >= n) {
                    timer->stop();
                    timer->deleteLater();
                    delete count;
                    m_flipMode = QStringLiteral("load");
                    return;
                }
                ++(*count);
                if (dir == QLatin1String("prev")) onPrev();
                else onNext();
            });
            timer->start(gap);
        }
    }
    // jseq:<页码1>:<页码2>:…:<间隔ms> —— 进程内连续显式跳转，模拟滑杆落点/首尾/
    // 快速反向。最后一段是间隔；每步走 jumpTo（cancelPending + loadAsync），
    // 与真实跳转同一条路径，用来验证「新目标不必等旧任务解完」。
    else if (c.startsWith(QLatin1String("jseq:"))) {
        const QStringList a = c.mid(5).split(QLatin1Char(':'));
        if (a.size() >= 2 && m_dir && m_dir->isValid()) {
            const int gap = a.last().toInt();
            const QStringList pages = a.mid(0, a.size() - 1);
            if (gap > 0 && !pages.isEmpty()) {
                m_flipMode = QStringLiteral("jump");
                auto *idx = new int(0);
                auto *timer = new QTimer(this);
                connect(timer, &QTimer::timeout, this, [this, timer, idx, pages, gap]() {
                    if (*idx >= pages.size()) {
                        timer->stop();
                        timer->deleteLater();
                        delete idx;
                        m_flipMode = QStringLiteral("load");
                        return;
                    }
                    const int p = pages.at((*idx)++).toInt();
                    if (p >= 1 && p <= m_dir->count()) {
                        m_dir->setIndex(p - 1);
                        jumpTo(m_dir->current());
                    }
                });
                timer->start(gap);
            }
        }
    }
    else if (c == QLatin1String("fit"))        setZoomMode(1);
    else if (c == QLatin1String("fitwidth"))   setZoomMode(2);
    else if (c == QLatin1String("actual"))     setZoomMode(0);
    // Issue #56 取证探针（不参与产品行为）：
    // zoomset:<z>       —— 精确落到指定倍率（如 4.0 = 400%）
    // svgprobe[:out]   —— 落盘 intrinsic / 逻辑尺寸 / 栅格尺寸 / 重栅格次数
    // svgwheelburst:n  —— 同一事件循环里连续 n 档缩放，验证防抖只重解码一次
    else if (c.startsWith(QLatin1String("zoomset:"))) {
        if (m_canvas) {
            m_canvas->setZoom(c.mid(8).trimmed().toDouble());
        }
    }
    // K3 §12.2 视口取证（只读钩子 + 模拟手动平移，仅 --smoke 路径，不进产品行为）。
    else if (c.startsWith(QLatin1String("viewstate:"))) {
        const QString out = c.mid(10).trimmed();
        if (!out.isEmpty() && m_canvas) {
            QFile f(out);
            if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream ts(&f);
                ts << m_canvas->viewStateDump();
            }
        }
    }
    else if (c.startsWith(QLatin1String("panby:"))) {
        // 用冒号分隔：--smoke 本身按逗号拆命令，逗号会把一条 panby 拆成两条。
        const QStringList a = c.mid(6).split(QLatin1Char(':'));
        if (a.size() == 2 && m_canvas) {
            m_canvas->smokePanBy(a.at(0).toInt(), a.at(1).toInt());
        }
    }
    else if (c.startsWith(QLatin1String("svgwheelburst:"))
             || c.startsWith(QLatin1String("svgprobe"))) {
        if (c.startsWith(QLatin1String("svgwheelburst:")) && m_canvas) {
            const int n = qBound(1, c.mid(14).trimmed().toInt(), 32);
            for (int i = 0; i < n; ++i) {
                // 8.0 起跳：越过视口栅格的等效倍率，确保能触发重栅格化。
                m_canvas->setZoom(8.0 + 0.5 * i);
            }
            QTimer::singleShot(600, this, [this]() { runSmokeCommand(QStringLiteral("svgprobe")); });
        } else {
            const QString out = c.startsWith(QLatin1String("svgprobe:"))
                                ? c.mid(9).trimmed() : QStringLiteral("Temp/svg-probe.txt");
            QFile f(out);
            if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream ts(&f);
                const QSize intrinsic = SvgLoader::isSvgPath(m_currentPath)
                                        ? SvgLoader::intrinsicSizeHint(m_currentImage) : QSize();
                ts << "path=" << m_currentPath << "\n";
                ts << "intrinsic=" << intrinsic.width() << "x" << intrinsic.height() << "\n";
                ts << "logical=" << (m_canvas ? m_canvas->logicalSourceSize().width() : 0)
                   << "x" << (m_canvas ? m_canvas->logicalSourceSize().height() : 0) << "\n";
                ts << "raster=" << (m_canvas ? m_canvas->sourceRasterSize().width() : 0)
                   << "x" << (m_canvas ? m_canvas->sourceRasterSize().height() : 0) << "\n";
                ts << "zoom=" << QString::number(m_canvas ? m_canvas->zoom() : 0.0, 'f', 3) << "\n";
                ts << "reraster=" << (m_canvas ? m_canvas->vectorRasterCount() : 0) << "\n";
                ts << "pending=" << (m_canvas && m_canvas->vectorRasterPending() ? 1 : 0) << "\n";
            }
        }
    }
    // zoomtoggle —— 触发底岛缩放胶囊的点击循环（验收 42%→100%→适合 状态机）
    else if (c == QLatin1String("zoomtoggle")) onZoomCapsuleToggle();
    // focusdock —— 测试: 给底岛键盘焦点（Tab 已是信息面板快捷键, 真实用户到不了
    // 这里；Enter/Space 激活路径本身仍要可测）。岛隐藏时 setFocus 不生效，先显岛。
    else if (c == QLatin1String("focusdock")) {
        if (m_control) {
            setDockVisible(true, false);
            m_control->setFocus(Qt::TabFocusReason);
        }
    }
    else if (c == QLatin1String("zoomin"))     onZoomIn();
    else if (c == QLatin1String("zoomout"))    onZoomOut();
    else if (c == QLatin1String("rotateleft")) onRotateLeft();
    else if (c == QLatin1String("rotateright")) onRotateRight();
    // savelossless —— 走底栏「无损保存」按钮同一条写回链路（手动模式取证）。
    else if (c == QLatin1String("savelossless")) trySaveLossless();
    // savemode:<0|1|2> —— 运行态切换旋转保存方式（设置页下拉同键）。
    else if (c.startsWith(QLatin1String("savemode:"))) {
        const int mode = c.mid(9).toInt();
        Config::instance().setRotateSaveMode(mode);
        updateSavePendingUi();
    }
    // savedump[:out] —— #6 取证：模式 / 待保存 / 方向基线 / 合成方向 / 探针原因 /
    // 最近提示 / 底栏布局一次落盘。
    else if (c.startsWith(QLatin1String("savedump"))) {
        const QString out = c.startsWith(QLatin1String("savedump:"))
                                ? c.mid(9).trimmed() : QStringLiteral("Temp/save-dump.txt");
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
            const RotateLossless::Probe probe = RotateLossless::probe(m_currentPath);
            QTextStream ts(&f);
            ts << "label=" << qEnvironmentVariable("QUIKVIEW_PROBE_LABEL")
               << " mode=" << Config::instance().rotateSaveMode()
               << " pending=" << (m_rotateSavePending ? 1 : 0)
               << " fileOrient=" << m_fileOrientation
               << " composed=" << m_composedOrientation
               << " netRot=" << m_netRotation
               << " flipH=" << (m_flipH ? 1 : 0)
               << " flipV=" << (m_flipV ? 1 : 0)
               << " probe=" << probe.reason
               << " toast=" << (m_toast ? m_toast->lastMessage() : QString())
               << " " << (m_control ? m_control->layoutDump() : QStringLiteral("control=0"))
               << "\n";
        }
    }
    else if (c == QLatin1String("slideshow"))  actSlideshow->trigger();
    // lockon / lockoff —— 锁定窗口大小开关（与视图菜单勾选项走同一条槽：
    // 落盘 + 落/解约束 + toast，不绕过配置）
    else if (c == QLatin1String("lockon"))     onToggleWindowSizeLock(true);
    else if (c == QLatin1String("lockoff"))    onToggleWindowSizeLock(false);
    // lockreport[:out] —— 锁定取证：配置真值 / 是否挂着固定尺寸 / 实际窗口尺寸一次写盘。
    // 拖拽/最大化试验后读 locked=1 fixed=1 且 w/h 未变即证约束生效。
    else if (c.startsWith(QLatin1String("lockreport"))) {
        QString out = QStringLiteral("Temp/lock-report.txt");
        if (c.startsWith(QLatin1String("lockreport:"))) {
            out = c.mid(11).trimmed();
        }
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << "lock=" << (Config::instance().lockWindowSize() ? 1 : 0)
               << " locked=" << (m_windowSizeLocked ? 1 : 0)
               << " fixed=" << ((minimumSize() == maximumSize()) ? 1 : 0)
               << " w=" << width() << " h=" << height()
               << " min=" << minimumWidth() << 'x' << minimumHeight()
               << " max=" << maximumWidth() << 'x' << maximumHeight()
               << " hint=" << m_lockSizeHint.width() << 'x' << m_lockSizeHint.height()
               << " fullscreen=" << (isFullScreen() ? 1 : 0)
               << " maximized=" << (isMaximized() ? 1 : 0)
               << " fit=" << (Config::instance().fitWindowToImage() ? 1 : 0)
               << "\n";
        }
    }
    // —— 360° 全景（派单 2026-11-20）验收命令 ——
    // panoinfo:<path> —— 同步跑一次识别，把结论落盘，识别矩阵逐行取证用。
    else if (c.startsWith(QLatin1String("panoinfo:"))) {
        const QString p = c.mid(9).trimmed();
        const Pano::Info info = Pano::probeFile(p);
        QString out = QStringLiteral("Temp/pano-probe.txt");
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << "path=" << p << "\n"
               << "kind=" << Pano::kindName(info.kind) << "\n"
               << "auto=" << (info.autoEntry ? 1 : 0) << " manual="
               << (info.manualEntry ? 1 : 0) << "\n"
               << "heading=" << info.heading << " pitch=" << info.pitch
               << " fov=" << info.fov << "\n"
               << "detail=" << info.detail << "\n---\n";
        }
    }
    // panoopen —— 走入口真实链路（未装会定位「设置 → 扩展」，已装拉起组件进程）
    else if (c == QLatin1String("panoopen")) {
        onOpenPano();
    }
    // panochip[:out] —— 当前图入口的真实可见性与几何，落盘供布局核对
    else if (c.startsWith(QLatin1String("panochip"))) {
        QString out = QStringLiteral("Temp/pano-chip.txt");
        if (c.startsWith(QLatin1String("panochip:")))
            out = c.mid(9).trimmed();
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << "path=" << m_panoPath << " displayed=" << m_displayedPath << "\n"
               << "kind=" << Pano::kindName(m_pano.kind)
               << " auto=" << (m_pano.autoEntry ? 1 : 0)
               << " manual=" << (m_pano.manualEntry ? 1 : 0) << "\n"
               << "chip_visible=" << (m_panoChip && m_panoChip->isVisible() ? 1 : 0)
               << " geo=" << (m_panoChip ? QStringLiteral("%1,%2 %3x%4")
                                                 .arg(m_panoChip->x()).arg(m_panoChip->y())
                                                 .arg(m_panoChip->width()).arg(m_panoChip->height())
                                               : QStringLiteral("-"))
               << " focusp=" << (m_panoChip ? static_cast<int>(m_panoChip->focusPolicy()) : -1)
               << " canvasfocus=" << (m_canvas && m_canvas->hasFocus() ? 1 : 0) << "\n";
        }
    }
    // extstatus[:out] —— 组件状态快照（安装前后对照、回执证据）
    else if (c.startsWith(QLatin1String("extstatus"))) {
        QString out = QStringLiteral("Temp/ext-status.txt");
        if (c.startsWith(QLatin1String("extstatus:")))
            out = c.mid(10).trimmed();
        const PanoExt::Status st = PanoExt::Manager::instance().status();
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << "state="
               << (st.state == PanoExt::State::Installed    ? "installed"
                   : st.state == PanoExt::State::Installing ? "installing"
                   : st.state == PanoExt::State::Failed     ? "failed"
                                                            : "not-installed")
               << " version=" << st.version << " compatible=" << (st.compatible ? 1 : 0)
               << " percent=" << st.percent << "\n"
               << "path=" << st.path << "\n"
               << "source=" << PanoExt::Manager::instance().sourceUrl() << "\n"
               << "error=" << st.error << "\n";
        }
    }
    else if (c == QLatin1String("extinstall")) {
        PanoExt::Manager::instance().startInstall();
    }
    else if (c == QLatin1String("extcancel")) {
        PanoExt::Manager::instance().cancelInstall();
    }
    else if (c == QLatin1String("extuninstall")) {
        QString error;
        const bool ok = PanoExt::Manager::instance().uninstall(&error);
        m_lastLoadError = ok ? QStringLiteral("uninstalled") : error;
    }
    // —— 实况照片（B1 / Issue #12）验收命令 ——
    // liveinfo:<path> —— 同步跑一次探测，结论追加落盘，识别矩阵逐行取证用。
    else if (c.startsWith(QLatin1String("liveinfo:"))) {
        const QString p = c.mid(9).trimmed();
        const LivePhoto::Info info = LivePhoto::probeFile(p);
        QFile f(QStringLiteral("Temp/live-probe.txt"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << "path=" << p << "\n"
               << "live=" << (info.live ? 1 : 0) << " kind=" << LivePhoto::kindName(info.kind)
               << " source=" << LivePhoto::sourceName(info.source) << "\n"
               << "flavor=" << info.flavor << " offset=" << info.videoOffset
               << " size=" << info.videoSize << "\n"
               << "detail=" << info.detail << "\n---\n";
        }
    }
    // livechip[:out] —— 实况入口的真实可见性、几何与焦点策略，布局核对用。
    else if (c.startsWith(QLatin1String("livechip"))) {
        QString out = QStringLiteral("Temp/live-chip.txt");
        if (c.startsWith(QLatin1String("livechip:")))
            out = c.mid(9).trimmed();
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << "path=" << m_livePath << " displayed=" << m_displayedPath << "\n"
               << "live=" << (m_live.valid() ? 1 : 0) << " flavor=" << m_live.flavor << "\n"
               << "chip_visible=" << (m_liveChip && m_liveChip->isVisible() ? 1 : 0)
               << " geo=" << (m_liveChip ? QStringLiteral("%1,%2 %3x%4")
                                               .arg(m_liveChip->x()).arg(m_liveChip->y())
                                               .arg(m_liveChip->width()).arg(m_liveChip->height())
                                             : QStringLiteral("-"))
               << " focusp=" << (m_liveChip ? static_cast<int>(m_liveChip->focusPolicy()) : -1)
               << " pano_visible=" << (m_panoChip && m_panoChip->isVisible() ? 1 : 0)
               << " pano_geo=" << (m_panoChip ? QStringLiteral("%1,%2 %3x%4")
                                                    .arg(m_panoChip->x()).arg(m_panoChip->y())
                                                    .arg(m_panoChip->width()).arg(m_panoChip->height())
                                                  : QStringLiteral("-"))
               << "\n";
        }
    }
    // liveextstatus[:out] —— 实况组件状态快照（安装前后对照、回执证据）。
    else if (c.startsWith(QLatin1String("liveextstatus"))) {
        QString out = QStringLiteral("Temp/live-ext-status.txt");
        if (c.startsWith(QLatin1String("liveextstatus:")))
            out = c.mid(15).trimmed();
        const LivePhotoExt::Status st = LivePhotoExt::Manager::instance().status();
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << "state="
               << (st.state == LivePhotoExt::State::Installed    ? "installed"
                   : st.state == LivePhotoExt::State::Installing ? "installing"
                   : st.state == LivePhotoExt::State::Failed     ? "failed"
                                                                 : "not-installed")
               << " version=" << st.version << " compatible=" << (st.compatible ? 1 : 0)
               << " percent=" << st.percent << "\n"
               << "path=" << st.path << "\n"
               << "source=" << LivePhotoExt::Manager::instance().sourceUrl() << "\n"
               << "error=" << st.error << "\n";
        }
    }
    else if (c == QLatin1String("liveextinstall")) {
        LivePhotoExt::Manager::instance().startInstall();
    }
    else if (c == QLatin1String("liveextcancel")) {
        LivePhotoExt::Manager::instance().cancelInstall();
    }
    else if (c == QLatin1String("liveextuninstall")) {
        QString error;
        const bool ok = LivePhotoExt::Manager::instance().uninstall(&error);
        m_lastLoadError = ok ? QStringLiteral("uninstalled") : error;
    }
    // liveopen —— 走入口真实链路（未装会定位「设置 → 扩展」，已装拉起组件）
    else if (c == QLatin1String("liveopen")) {
        onOpenLive();
    }
    // liveexport:<dest> —— 当前图直接无损导出到 dest（不开保存框），结果落盘。
    else if (c.startsWith(QLatin1String("liveexport:"))) {
        const QString dest = c.mid(11).trimmed();
        const QString src = !m_displayedPath.isEmpty() ? m_displayedPath : m_currentPath;
        LivePhoto::Info info = (m_live.valid() && m_livePath == src) ? m_live
                                                                    : LivePhoto::probeFile(src);
        QString error;
        const bool ok = LivePhoto::extractVideoToFile(info, dest, &error);
        QFile f(QStringLiteral("Temp/live-export.txt"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << "src=" << src << "\n" << "dest=" << dest << "\n"
               << "ok=" << (ok ? 1 : 0) << " error=" << error << "\n---\n";
        }
    }
    // extpage —— 直接定位「设置 → 扩展」组件行（截图与深连取证用）
    else if (c == QLatin1String("extpage")) {
        onSettings();
        if (auto *dlg = qobject_cast<SettingsDialog *>(m_settingsDlg.data()))
            dlg->focusExtensionsPage();
        // 行内几何落到 Temp/ext-row.txt：组件行的文字列是否被挤成窄条，
        // 光看截图容易误判，这里直接量。
        QTimer::singleShot(300, this, [this]() {
            if (!m_settingsDlg)
                return;
            QFile f(QStringLiteral("Temp/ext-row.txt"));
            if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
                return;
            QTextStream ts(&f);
            const auto labels = m_settingsDlg->findChildren<QLabel *>(QStringLiteral("rowLabel"));
            for (QLabel *l : labels) {
                if (!l->text().contains(QStringLiteral("360")))
                    continue;
                auto *row = l->parentWidget();
                ts << "row=" << row->width() << "x" << row->height() << " label="
                   << l->width() << "x" << l->height() << " text=" << l->text() << "\n";
                for (QWidget *w : row->findChildren<QWidget *>()) {
                    if (!w->objectName().isEmpty())
                        ts << "  child " << w->objectName() << " " << w->width() << "x"
                           << w->height() << "\n";
                }
            }
        });
    }
    // resize:WxH —— 模拟用户拖窗口改变尺寸（验收「调窗口不打回适合窗口」）
    else if (c.startsWith(QLatin1String("resize:"))) {
        const QStringList wh = c.mid(7).split(QLatin1Char('x'));
        if (wh.size() == 2) {
            const int rw = wh[0].toInt();
            const int rh = wh[1].toInt();
            if (rw > 200 && rh > 200) {
                resize(rw, rh);
            }
        }
    }
    else if (c.startsWith(QLatin1String("sort:"))) {
        bool ok = false;
        const int mode = c.mid(5).toInt(&ok);
        if (ok) {
            switch (mode) {
            case 0: actSortName->trigger(); break;
            case 1: actSortTime->trigger(); break;
            case 2: actSortSize->trigger(); break;
            case 3: actSortType->trigger(); break;
            default: break;
            }
        }
    }
    else if (c == QLatin1String("sortdesc"))   actSortDesc->toggle();
    // groupon / groupoff / showraw / showjpg —— RAW+JPG 分组显示开关（验收探针，
    // 与右键菜单勾选项走同一条槽，不绕过配置落盘与列表重建）。
    else if (c == QLatin1String("groupon"))    onToggleGroupRawJpg(true);
    else if (c == QLatin1String("groupoff"))   onToggleGroupRawJpg(false);
    else if (c == QLatin1String("showraw"))    onToggleGroupShowRaw(true);
    else if (c == QLatin1String("showjpg"))    onToggleGroupShowRaw(false);
    else if (c == QLatin1String("browser")) {
        toggleBrowserPanel();
    }
    // overview / ovselect:N / ovopen / ovesc —— 图片总览验收探针。
    else if (c == QLatin1String("overview")) {
        toggleOverview();
    }
    else if (c.startsWith(QLatin1String("ovselect:")) && m_overview) {
        const int index = c.mid(9).toInt();
        if (index >= 0 && index < (m_dir ? m_dir->count() : 0)) {
            m_overview->setCurrent(index);
            if (m_control) m_control->setPage(pageForIndex(index), m_dir->count());
        }
    }
    else if (c == QLatin1String("ovzoomin") && m_overview && m_overview->isVisible()) {
        // 验收探针：走与底栏/快捷键相同的 onZoomIn 分流路径，放大缩略图一档。
        onZoomIn();
    }
    else if (c == QLatin1String("ovzoomout") && m_overview && m_overview->isVisible()) {
        onZoomOut();
    }
    // ovwheel:up|down[:ctrl] —— 总览滚轮验收探针：构造真实 QWheelEvent 送进网格。
    // 带 ctrl 走 Ctrl+滚轮改档分支；不带 ctrl 用于对照「仍只滚网格、不改档」。
    else if (c.startsWith(QLatin1String("ovwheel:")) && m_overview && m_overview->isVisible()) {
        const QStringList a = c.mid(8).split(QLatin1Char(':'));
        const int dy = (a.value(0) == QLatin1String("up")) ? 120 : -120;
        const bool ctrl = (a.value(1) == QLatin1String("ctrl"));
        const QPointF local(m_overview->width() / 2.0, m_overview->height() / 2.0);
        QWheelEvent ev(local, m_overview->mapToGlobal(local.toPoint()), QPoint(0, 0),
                       QPoint(0, dy), Qt::NoButton,
                       ctrl ? Qt::ControlModifier : Qt::NoModifier,
                       Qt::NoScrollPhase, false);
        QApplication::sendEvent(m_overview, &ev);
    }
    else if (c == QLatin1String("ovopen") && m_overview && m_overview->isVisible()) {
        const int index = m_overview->currentIndex();
        if (index >= 0) {
            closeOverview();
            onActivateImage(index);
        }
    }
    else if (c == QLatin1String("ovesc")) {
        closeOverview();
    }
    else if (c == QLatin1String("minimapstate")) {
        QFile f(QStringLiteral("Temp/minimap-state.txt"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            const QRect mr = m_canvas ? m_canvas->minimapRect() : QRect();
            const QRectF hl = m_canvas ? m_canvas->minimapHighlightRect() : QRectF();
            ts << "visible=" << (m_canvas && m_canvas->minimapVisible() ? 1 : 0)
               << " zoom=" << (m_canvas ? m_canvas->zoom() : 0.0)
               << " rect=" << mr.x() << "," << mr.y() << "," << mr.width() << "," << mr.height()
               << " hl=" << hl.x() << "," << hl.y() << "," << hl.width() << "," << hl.height()
               << "\n";
        }
    }
    else if (c.startsWith(QLatin1String("minimapjump:"))) {
        const QStringList parts = c.mid(12).split(QLatin1Char(':'));
        if (parts.size() == 2 && m_canvas) {
            m_canvas->navigateMinimapNormalized(parts[0].toDouble(), parts[1].toDouble());
        }
    }
    else if (c.startsWith(QLatin1String("renamedlg:"))) {
        const QString arg = c.mid(10);
        const int sep = arg.lastIndexOf(QLatin1Char(':'));
        if (sep > 0) {
            const QString out = arg.left(sep);
            const QString mode = arg.mid(sep + 1);
            QStringList files;
            if (m_dir) {
                for (const QString &p : m_dir->files()) {
                    if (!ArchiveStore::isEntryPath(p)) {
                        files.append(p);
                    }
                }
            }
            auto *dlg = new RenameDialog(m_currentPath, files, this);
            dlg->setAttribute(Qt::WA_DeleteOnClose);
            dlg->probeSetPattern(
                mode == QLatin1String("conflict") ? QStringLiteral("same_name")
                                                  : QStringLiteral("{name}_{index:03}"),
                true);
            dlg->show();
            QTimer::singleShot(180, dlg, [dlg, out]() {
                dlg->grab().save(out);
            });
        }
    }
    else if (c.startsWith(QLatin1String("photofolders:"))) {
        const QString out = c.mid(13).trimmed();
        onTogglePhotoFolderPanel();
        if (m_photoFolderPanel) {
            QTimer::singleShot(180, m_photoFolderPanel, [this, out]() {
                if (m_photoFolderPanel && !out.isEmpty()) {
                    m_photoFolderPanel->grab().save(out);
                }
            });
        }
    }
    else if (c == QLatin1String("ovend") && m_overview && m_overview->isVisible()) {
        // 验收探针：选中最后一张并滚到底，核对末排与文件名可见性。
        if (m_dir && m_dir->count() > 0) {
            const int last = m_dir->count() - 1;
            m_overview->setCurrent(last);
            if (m_control) {
                m_control->setPage(pageForIndex(last), m_dir->count());
            }
        }
        m_overview->scrollToEnd();
    }
    else if (c == QLatin1String("oventer") && m_overview && m_overview->isVisible()) {
        // 验收探针：走 OverviewPanel 的真实 Enter 分支（不是直接调 ovopen）。
        QKeyEvent event(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(m_overview, &event);
    }
    else if (c == QLatin1String("ovesckey") && m_overview && m_overview->isVisible()) {
        // 验收探针：走 OverviewPanel 的真实 Esc 分支。
        QKeyEvent event(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(m_overview, &event);
    }
    else if (c.startsWith(QLatin1String("ovdblclick:")) && m_overview
             && m_overview->isVisible()) {
        // 验收探针：发真实双击事件，走 OverviewPanel::mouseDoubleClickEvent。
        m_overview->probeDoubleClick(c.mid(11).toInt());
    }
    // —— 图片总览网格返工验收探针（2026-11-21 派单 §1–§3）——
    // ovmetrics —— 当前网格几何、滚动位置、选中格与页码落盘（宽/普通/窄窗对照用）
    else if (c == QLatin1String("ovmetrics")) {
        if (m_overview) {
            QFile f(QStringLiteral("Temp/overview-metrics.txt"));
            if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
                QTextStream ts(&f);
                const QPoint origin = mapToGlobal(QPoint(0, 0));
                const QRect slider = m_control
                    ? QRect(m_control->mapToGlobal(m_control->sliderRect().topLeft()),
                            m_control->sliderRect().size())
                    : QRect();
                ts << "window=" << width() << "x" << height()
                   << " at=" << origin.x() << "," << origin.y()
                   << " slider=" << slider.x() << "," << slider.y() << " "
                   << slider.width() << "x" << slider.height()
                   << " mode=" << (m_overview->isVisible() ? "overview" : "canvas")
                   << " " << m_overview->probeMetrics()
                   << " page=" << (m_control ? m_control->page() : -1) << "/"
                   << (m_dir ? m_dir->count() : -1) << "\n";
            }
        }
    }
    // ovfollow:N —— 直接让网格选中第 N 张并滚到可见（拖进度条的目标态）
    else if (c.startsWith(QLatin1String("ovfollow:")) && m_overview
             && m_overview->isVisible()) {
        m_overview->probeFollow(c.mid(9).toInt());
    }
    // —— 分组验收探针（2026-11-22 派单）——
    // ovgroup:none|date|size —— 与点菜单同一入口（点当前项即反转，故连发两次 = 反转一次）
    else if (c.startsWith(QLatin1String("ovgroup:")) && m_overview
             && m_overview->isVisible()) {
        const QString arg = c.mid(8).trimmed();
        if (arg == QLatin1String("none")) {
            m_overview->selectGroupMode(OverviewPanel::GroupMode::None);
        } else if (arg == QLatin1String("date")) {
            m_overview->selectGroupMode(OverviewPanel::GroupMode::Date);
        } else if (arg == QLatin1String("size")) {
            m_overview->selectGroupMode(OverviewPanel::GroupMode::Size);
        }
    }
    // ovgroupreset —— 退出分组回到目录顺序（等价切到「不分组」）
    else if (c == QLatin1String("ovgroupreset") && m_overview && m_overview->isVisible()) {
        m_overview->setGroupMode(OverviewPanel::GroupMode::None, false);
    }
    // ovgroupmenu —— 打开底栏「分组方式」单选菜单（配合 --screenshot-ui 抓勾与方向）
    else if (c == QLatin1String("ovgroupmenu")) {
        showOverviewGroupMenu();
    }
    // ovpos —— 当前显示顺序摘要落盘（位置 ↔ 文件名、组标题、方向）
    else if (c == QLatin1String("ovpos") && m_overview) {
        QFile f(QStringLiteral("Temp/overview-order.txt"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << m_overview->probeMetrics() << "\n";
            if (m_dir) {
                const QStringList files = m_dir->files();
                for (int pos = 0; pos < m_overview->positionCount(); ++pos) {
                    const int idx = m_overview->fileAtPosition(pos);
                    if (idx < 0 || idx >= files.size()) continue;
                    ts << "pos=" << pos + 1 << " file=" << idx + 1 << " "
                       << QFileInfo(files.at(idx)).fileName()
                       << (idx == m_overview->currentIndex() ? "  <selected>" : "") << "\n";
                }
            }
        }
    }
    // ovkey:Left|Right|Up|Down|Home|End —— 走 OverviewPanel 真实 keyPressEvent，
    // 核对键盘导航与当前可见顺序一致。
    else if (c.startsWith(QLatin1String("ovkey:")) && m_overview && m_overview->isVisible()) {
        const QString key = c.mid(6).trimmed();
        Qt::Key code = Qt::Key_unknown;
        if (key == QLatin1String("Left")) code = Qt::Key_Left;
        else if (key == QLatin1String("Right")) code = Qt::Key_Right;
        else if (key == QLatin1String("Up")) code = Qt::Key_Up;
        else if (key == QLatin1String("Down")) code = Qt::Key_Down;
        else if (key == QLatin1String("Home")) code = Qt::Key_Home;
        else if (key == QLatin1String("End")) code = Qt::Key_End;
        if (code != Qt::Key_unknown) {
            QKeyEvent event(QEvent::KeyPress, code, Qt::NoModifier);
            QApplication::sendEvent(m_overview, &event);
        }
    }
    // ovdragpress:N / ovdragto:N / ovdragrelease —— 对底栏滑杆合成真实鼠标序列，
    // 走 ControlBar::applyPageFromX → pagePreviewRequested → 网格跟随的完整链路。
    else if (c.startsWith(QLatin1String("ovdragpress:")) && m_control && m_dir
             && m_overview && m_overview->isVisible()) {
        const int page = qBound(1, c.mid(12).toInt(), qMax(1, m_dir->count()));
        const QRect r = m_control->sliderRect();
        const qreal left = r.left() + 7.0;
        const qreal right = r.right() - 7.0;
        const int count = qMax(1, m_dir->count());
        const qreal ratio = count > 1 ? qreal(page - 1) / (count - 1) : 0.0;
        const QPoint pos(qRound(left + ratio * (right - left)), r.center().y());
        QMouseEvent press(QEvent::MouseButtonPress, pos, m_control->mapToGlobal(pos),
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(m_control, &press);
    }
    else if (c.startsWith(QLatin1String("ovdragto:")) && m_control && m_dir
             && m_overview && m_overview->isVisible()) {
        const int page = qBound(1, c.mid(9).toInt(), qMax(1, m_dir->count()));
        const QRect r = m_control->sliderRect();
        const qreal left = r.left() + 7.0;
        const qreal right = r.right() - 7.0;
        const int count = qMax(1, m_dir->count());
        const qreal ratio = count > 1 ? qreal(page - 1) / (count - 1) : 0.0;
        const QPoint pos(qRound(left + ratio * (right - left)), r.center().y());
        QMouseEvent move(QEvent::MouseMove, pos, m_control->mapToGlobal(pos),
                         Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(m_control, &move);
    }
    else if (c == QLatin1String("ovdragrelease") && m_control && m_overview
             && m_overview->isVisible()) {
        const QRect r = m_control->sliderRect();
        const QPoint pos(r.center());
        QMouseEvent release(QEvent::MouseButtonRelease, pos, m_control->mapToGlobal(pos),
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(m_control, &release);
    }
    else if (c == QLatin1String("filmright")) {
        QKeyEvent event(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
        QApplication::sendEvent(m_canvas, &event);
    }
    else if (c == QLatin1String("filmclick") && m_browser->isExpanded()) {
        const QPointF local(25, m_browser->height() / 2);
        const QPointF global(m_browser->mapToGlobal(local.toPoint()));
        QMouseEvent press(QEvent::MouseButtonPress, local, global,
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, local, global,
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(m_browser, &press);
        QApplication::sendEvent(m_browser, &release);
    }
    else if (c.startsWith(QLatin1String("filmwheel:")) && m_browser->isExpanded()) {
        const QPointF local = m_browser->rect().center();
        const int delta = c.mid(10).toInt();
        QWheelEvent event(local, m_browser->mapToGlobal(local.toPoint()), QPoint(),
                          QPoint(0, delta), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(m_browser, &event);
    }
    else if (c == QLatin1String("locktop")) { if (!m_topLocked) toggleTopLock(); }
    else if (c == QLatin1String("lockdock")) { if (!m_dockLocked) toggleDockLock(); }
    else if (c == QLatin1String("unlocktop")) { if (m_topLocked) toggleTopLock(); }
    else if (c == QLatin1String("unlockdock")) { if (m_dockLocked) toggleDockLock(); }
    // dockstyle:floating|capsule|edge —— 底栏样式探针：切换后立即按新外壳重排铬件，
    // 供三档样式 × 深浅主题的截图验收使用（不写配置；未知值回落悬浮）。
    else if (c.startsWith(QLatin1String("dockstyle:"))) {
        const QString v = c.mid(10);
        if (m_control) {
            m_control->setStyle(Chrome::ControlBar::styleFromString(v));
            applyChromeLayout();
            layoutPlayBar();
        }
    }
    // topshow/tophide/dockshow/dockhide —— 联动验收探针：直接驱动显隐状态机（不走热区
    // 150ms 滞回），相位赋值与 updateTopProximity/updateDockProximity 同一套；已在目标态
    // 时不重写相位，避免动画未启动、finished 回调不复位而把相位卡在 Hiding/Showing。
    else if (c == QLatin1String("topshow")) {
        m_topHideTimer->stop();
        if (m_topPhase != ChromePhase::Visible && m_topPhase != ChromePhase::Showing) {
            setTopChromeVisible(true);
            m_topPhase = ChromePhase::Showing;
        }
    }
    else if (c == QLatin1String("tophide")) {
        m_topHideTimer->stop();
        if (m_topPhase != ChromePhase::Hidden) {
            setTopChromeVisible(false);
            m_topPhase = ChromePhase::Hiding;
        }
    }
    else if (c == QLatin1String("dockshow")) {
        m_dockHideTimer->stop();
        if (m_dockPhase != ChromePhase::Visible && m_dockPhase != ChromePhase::Showing) {
            setDockVisible(true);
            m_dockPhase = ChromePhase::Showing;
        }
    }
    else if (c == QLatin1String("dockhide")) {
        m_dockHideTimer->stop();
        if (m_dockPhase != ChromePhase::Hidden) {
            setDockVisible(false);
            m_dockPhase = ChromePhase::Hiding;
        }
    }
    // chromeflip:top|dock:<次数>:<间隔ms> —— 进程内快速反复显隐，验证浮层位移从中途
    // 位置反向续动、最终收敛到锚点（与 burst: 同一定时器套路）。
    else if (c.startsWith(QLatin1String("chromeflip:"))) {
        const QStringList a = c.mid(11).split(QLatin1Char(':'));
        const QString which = a.value(0);
        const int n = a.value(1).toInt();
        const int gap = a.value(2).toInt();
        if ((which == QLatin1String("top") || which == QLatin1String("dock"))
            && n > 0 && gap > 0) {
            auto *flipTimer = new QTimer(this);
            auto *count = new int(0);
            auto *show = new bool(true);
            connect(flipTimer, &QTimer::timeout, this, [this, flipTimer, count, show, which, n]() {
                if (*count >= n) {
                    flipTimer->stop();
                    flipTimer->deleteLater();
                    delete count;
                    delete show;
                    return;
                }
                ++(*count);
                if (which == QLatin1String("top")) {
                    m_topHideTimer->stop();
                    setTopChromeVisible(*show);
                    m_topPhase = *show ? ChromePhase::Showing : ChromePhase::Hiding;
                } else {
                    m_dockHideTimer->stop();
                    setDockVisible(*show);
                    m_dockPhase = *show ? ChromePhase::Showing : ChromePhase::Hiding;
                }
                *show = !*show;
            });
            flipTimer->start(gap);
        }
    }
    else if (c == QLatin1String("pin")) { toggleAlwaysOnTop(); }
    else if (c == QLatin1String("hamburger")) {
        QMenu *menu = buildHamburgerMenu();
        markTopBarMenu(menu);
        menu->setAttribute(Qt::WA_DeleteOnClose);
        menu->popup(m_topBar ? m_topBar->menuAnchorGlobal()
                             : mapToGlobal(QPoint(width() - 120, 20)));
    }
    // 验收探针：导出三横（汉堡）菜单结构到 Temp/hamburger-report.txt，
    // 逐项给出 visible= 与目录 id，供断言汉堡菜单最终可见条目集合。
    else if (c == QLatin1String("hamburgerreport")) {
        QMenu *menu = buildHamburgerMenu();
        if (QFile f(QStringLiteral("Temp/hamburger-report.txt"));
            f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts.setEncoding(QStringConverter::Utf8);
            menu->ensurePolished();
            menu->adjustSize();
            int seq = 0;
            const std::function<void(QMenu *, int, const QString &)> dump =
                [&](QMenu *m, int depth, const QString &path) {
                    const QList<QAction *> acts = m->actions();
                    for (int i = 0; i < acts.size(); ++i) {
                        QAction *a = acts.at(i);
                        const QString here = path + QString::number(i);
                        const QString indent(depth * 2, QChar(' '));
                        if (a->isSeparator()) {
                            ts << here << '\t' << indent << "<sep>\n";
                            continue;
                        }
                        ++seq;
                        const QString label = a->text().section(QLatin1Char('\t'), 0, 0);
                        const QString id = a->property("appmenu.id").toString();
                        ts << here << '\t' << indent << label
                           << "\tvisible=" << (a->isVisible() ? 1 : 0)
                           << "\tid=" << id
                           << "\tchecked=" << (a->isCheckable() && a->isChecked() ? 1 : 0)
                           << '\n';
                        if (a->menu()) {
                            dump(a->menu(), depth + 1, here + QLatin1Char('.'));
                        }
                    }
                };
            dump(menu, 0, QString());
            ts << "commands=" << seq << '\n';
        }
        menu->deleteLater();
    }
    // printprobe:<menu|key> —— 打印入口端到端探针：menu 从汉堡菜单根级行触发，
    // key 注入真实 Ctrl+P 按键；随后抓当前模态 QPrintDialog 落证据并主动关闭，
    // 证明两条入口都能弹原生打印对话框且不卡死。报告里的 hamburgerPrintDepth
    // 是 print 在汉堡菜单里的层级（0=根级，>0=被折进子菜单）。
    else if (c.startsWith(QLatin1String("printprobe:"))) {
        const QString mode = c.mid(11);
        // 证据落绝对路径，不依赖进程 CWD；冒烟用独立配置路径天然指向用例目录。
        const QString cfgPath = qEnvironmentVariable("SOLEVIEW_CONFIG_PATH");
        const QString outDir = cfgPath.isEmpty()
                               ? QDir::current().absoluteFilePath(QStringLiteral("Temp"))
                               : QFileInfo(cfgPath).absolutePath()
                                     + QStringLiteral("/Temp");
        QDir().mkpath(outDir);
        QMenu *root = buildHamburgerMenu();
        const std::function<int(QMenu *, int)> findPrint =
            [&findPrint](QMenu *m, int depth) -> int {
            for (QAction *a : m->actions()) {
                if (a->property("appmenu.id").toString() == QLatin1String("print")) {
                    return depth;
                }
                if (QMenu *sub = a->menu()) {
                    const int nested = findPrint(sub, depth + 1);
                    if (nested >= 0) {
                        return nested;
                    }
                }
            }
            return -1;
        };
        const int depth = findPrint(root, 0);
        QAction *printAction = nullptr;
        for (QAction *a : root->actions()) {
            if (a->property("appmenu.id").toString() == QLatin1String("print")) {
                printAction = a;
                break;
            }
        }
        // 检测定时器必须先挂：onPrint 的 QPrintDialog::exec() 会阻塞当前调用栈，
        // 若等触发返回后再挂，定时器要排到对话框关闭之后，截图前根本来不及跑。
        const bool willSend = mode == QLatin1String("key")
                              || (mode == QLatin1String("menu") && printAction);
        QTimer::singleShot(1000, this, [this, mode, depth, willSend, outDir]() {
            QWidget *top = QApplication::activeModalWidget();
            if (!top) {
                for (QWidget *w : QApplication::topLevelWidgets()) {
                    if (w->isVisible() && qobject_cast<QPrintDialog *>(w)) {
                        top = w;
                        break;
                    }
                }
            }
            QPrintDialog *dlg = qobject_cast<QPrintDialog *>(top);
            QDir().mkpath(outDir);
            const QString png = outDir + QStringLiteral("/print-dialog-") + mode
                                + QStringLiteral(".png");
            if (dlg) {
                dlg->grab().save(png);
            }
            if (QFile f(outDir + QStringLiteral("/print-probe.txt"));
                f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream ts(&f);
                ts.setEncoding(QStringConverter::Utf8);
                ts << "mode=" << mode
                   << " sent=" << (willSend ? 1 : 0)
                   << " hamburgerPrintDepth=" << depth
                   << " dialog=" << (dlg ? 1 : 0)
                   << " class=" << (top ? QString::fromLatin1(top->metaObject()->className())
                                        : QStringLiteral("none"))
                   << " png=" << png << '\n';
            }
            if (dlg) {
                dlg->reject();
            }
        });

        if (mode == QLatin1String("key")) {
            QKeyEvent ev(QEvent::KeyPress, Qt::Key_P, Qt::ControlModifier);
            QCoreApplication::sendEvent(this, &ev);
        } else if (mode == QLatin1String("menu") && printAction) {
            printAction->trigger();
        }
        root->deleteLater();
    }
    // previewkeyprobe —— 注入真实 Ctrl+Shift+P，证明独立快捷键能弹出预览窗。
    else if (c == QLatin1String("previewkeyprobe")) {
        const QString cfgPath = qEnvironmentVariable("SOLEVIEW_CONFIG_PATH");
        const QString outDir = cfgPath.isEmpty()
                               ? QDir::current().absoluteFilePath(QStringLiteral("Temp"))
                               : QFileInfo(cfgPath).absolutePath() + QStringLiteral("/Temp");
        QDir().mkpath(outDir);
        QTimer::singleShot(900, this, [outDir]() {
            QWidget *top = QApplication::activeModalWidget();
            if (!top) {
                for (QWidget *w : QApplication::topLevelWidgets()) {
                    if (w->isVisible() && QString::fromLatin1(w->metaObject()->className())
                                              == QLatin1String("PrintPreviewDialog")) {
                        top = w;
                        break;
                    }
                }
            }
            const QString cls = top ? QString::fromLatin1(top->metaObject()->className())
                                    : QStringLiteral("none");
            const bool ok = cls == QLatin1String("PrintPreviewDialog");
            QFile f(outDir + QStringLiteral("/print-preview-key-probe.txt"));
            if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream ts(&f);
                ts.setEncoding(QStringConverter::Utf8);
                ts << "dialog=" << (ok ? 1 : 0) << " class=" << cls << '\n';
            }
            if (top && ok) {
                QMetaObject::invokeMethod(top, "reject");
            }
        });
        QKeyEvent ev(QEvent::KeyPress, Qt::Key_P,
                     Qt::ControlModifier | Qt::ShiftModifier);
        QCoreApplication::sendEvent(this, &ev);
    }
    // previewprobe:<方向idx>;<模式idx>;<左>;<上>;<右>;<下>（mm）
    // 分隔符用 ';'：--smoke 本身按 ',' 拆命令。
    // 打开真实预览窗，注入控件变更并落布局摘要，证明方向/模式/页边距即时生效。
    else if (c.startsWith(QLatin1String("previewprobe:"))) {
        const QStringList p = c.mid(13).split(QLatin1Char(';'));
        if (m_currentImage.isNull() || p.size() < 6) {
            return;
        }
        const ExifParser::Dpi dpi = ExifParser::dpi(m_currentPath);
        auto *dlg = new PrintPreviewDialog(m_currentImage, dpi.x, dpi.y, this);
        const QString cfgPath = qEnvironmentVariable("SOLEVIEW_CONFIG_PATH");
        const QString outDir = cfgPath.isEmpty()
                               ? QDir::current().absoluteFilePath(QStringLiteral("Temp"))
                               : QFileInfo(cfgPath).absolutePath() + QStringLiteral("/Temp");
        QDir().mkpath(outDir);
        QTimer::singleShot(900, dlg, [dlg, p, outDir]() {
            if (auto *cb = dlg->findChild<QComboBox *>(QStringLiteral("previewOrientation"))) {
                cb->setCurrentIndex(p[0].toInt());
            }
            if (auto *cb = dlg->findChild<QComboBox *>(QStringLiteral("previewMode"))) {
                cb->setCurrentIndex(p[1].toInt());
            }
            const struct { const char *name; int idx; } spins[] = {
                { "previewLeft", 2 }, { "previewTop", 3 },
                { "previewRight", 4 }, { "previewBottom", 5 }
            };
            for (const auto &s : spins) {
                if (auto *sb = dlg->findChild<QDoubleSpinBox *>(QLatin1String(s.name))) {
                    sb->setValue(p[s.idx].toDouble());
                }
            }
            QFile f(outDir + QStringLiteral("/print-preview-probe.txt"));
            if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream ts(&f);
                ts.setEncoding(QStringConverter::Utf8);
                ts << dlg->stateReport() << '\n';
            }
            // 留窗 2.5s，便于 --screenshot-ui 抓到切换后的真实状态。
            QTimer::singleShot(2500, dlg, &QDialog::accept);
        });
        dlg->show();
    }
    else if (c.startsWith(QLatin1String("tophover:"))) {
        if (m_topBar) m_topBar->probeHover(c.mid(9).toInt());
    }
    else if (c.startsWith(QLatin1String("toppress:"))) {
        if (m_topBar) m_topBar->probePress(c.mid(9).toInt());
    }
    else if (c == QLatin1String("topclosehover")) {
        if (m_topBar) m_topBar->probeHover(8);
    }
    else if (c.startsWith(QLatin1String("ctrlhover:"))) {
        if (m_control) m_control->probeHover(c.mid(10).toInt());
    }
    else if (c.startsWith(QLatin1String("ctrlpress:"))) {
        if (m_control) m_control->probePress(c.mid(10).toInt());
    }
    // topfocus / ctrlfocus —— 键盘聚焦铬件并右移一格，验证焦点态与「聚焦不淡出」。
    else if (c == QLatin1String("topfocus") || c == QLatin1String("ctrlfocus")) {
        if (c == QLatin1String("topfocus")) {
            setTopChromeVisible(true, false);
            m_topPhase = ChromePhase::Visible;
            m_topHideTimer->stop();
            if (m_topBar) {
                m_topBar->setFocus(Qt::TabFocusReason);
                QKeyEvent ev(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
                QApplication::sendEvent(m_topBar, &ev);
            }
        } else {
            setDockVisible(true, false);
            m_dockPhase = ChromePhase::Visible;
            m_dockHideTimer->stop();
            if (m_control) {
                m_control->setFocus(Qt::TabFocusReason);
                QKeyEvent ev(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
                QApplication::sendEvent(m_control, &ev);
            }
        }
    }
    // panstart/panend —— 用真实鼠标事件驱动画布左键拖动，验证底岛「拖动图片时弱化」。
    else if (c == QLatin1String("panstart") || c == QLatin1String("panend")) {
        if (!m_canvas) {
            return;
        }
        QWidget *vp = m_canvas->viewport();
        const QPoint p = vp->rect().center();
        if (c == QLatin1String("panstart")) {
            QMouseEvent press(QEvent::MouseButtonPress, QPointF(p),
                              QPointF(vp->mapToGlobal(p)), Qt::LeftButton,
                              Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(vp, &press);
            const QPoint p2 = p + QPoint(10, 10);
            QMouseEvent move(QEvent::MouseMove, QPointF(p2),
                             QPointF(vp->mapToGlobal(p2)), Qt::NoButton,
                             Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(vp, &move);
        } else {
            QMouseEvent release(QEvent::MouseButtonRelease, QPointF(p),
                                QPointF(vp->mapToGlobal(p)), Qt::LeftButton,
                                Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(vp, &release);
        }
    }
    // panpress:x:y:btn / panmove:x:y / panrelease:x:y:btn —— 合成真实鼠标序列驱动
    // 画布拖动（btn 1=左键 2=中键；坐标为 viewport 内坐标），仅 --smoke 取证用。
    else if (c.startsWith(QLatin1String("panpress:"))) {
        if (!m_canvas) return;
        const QStringList a = c.mid(9).split(QLatin1Char(':'));
        const QPoint p(a.value(0).toInt(), a.value(1).toInt());
        m_panProbeButton = a.value(2).toInt() == 2 ? Qt::MiddleButton : Qt::LeftButton;
        QWidget *vp = m_canvas->viewport();
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(p),
                          QPointF(vp->mapToGlobal(p)), m_panProbeButton,
                          m_panProbeButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &press);
    }
    else if (c.startsWith(QLatin1String("panmove:"))) {
        if (!m_canvas) return;
        const QStringList a = c.mid(8).split(QLatin1Char(':'));
        const QPoint p(a.value(0).toInt(), a.value(1).toInt());
        QWidget *vp = m_canvas->viewport();
        QMouseEvent move(QEvent::MouseMove, QPointF(p),
                         QPointF(vp->mapToGlobal(p)), Qt::NoButton,
                         m_panProbeButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &move);
    }
    else if (c.startsWith(QLatin1String("panrelease:"))) {
        if (!m_canvas) return;
        const QStringList a = c.mid(11).split(QLatin1Char(':'));
        const QPoint p(a.value(0).toInt(), a.value(1).toInt());
        QWidget *vp = m_canvas->viewport();
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(p),
                            QPointF(vp->mapToGlobal(p)), m_panProbeButton,
                            Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &release);
    }
    // cropenter / cropstate —— 探针：进入裁剪模式 / 落盘当前模式与选区（仅 --smoke 取证）。
    else if (c == QLatin1String("cropenter")) {
        onCrop();
    }
    else if (c == QLatin1String("cropstate")) {
        QFile f(QStringLiteral("Temp/crop.txt"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            const QRect r = m_canvas ? m_canvas->selectionRect() : QRect();
            ts << "cropmode=" << (m_cropMode ? 1 : 0)
               << " selection=" << r.x() << "," << r.y() << "," << r.width() << "," << r.height()
               << "\n";
        }
    }
    // swapimg:<path>:<animated> —— 探针：经 replacePixmapInPlace 换一张不同尺寸图，
    // 实测回退保视图分支（animated=0 非动画 / animated=1 尺寸不一致），仅 --smoke 取证。
    else if (c.startsWith(QLatin1String("swapimg:"))) {
        if (!m_canvas) return;
        const QStringList a = c.mid(8).split(QLatin1Char(':'));
        const QImage img(a.value(0));
        if (!img.isNull()) {
            m_canvas->replacePixmapInPlace(QPixmap::fromImage(img), a.value(1).toInt() == 1);
        }
    }
    else if (c == QLatin1String("ctrldragstart") || c.startsWith(QLatin1String("ctrldragto:"))
             || c == QLatin1String("ctrldragend")) {
        // 用真实 QMouseEvent 驱动底岛滑杆：按下 / 拖动 / 松手走同一条业务路径。
        if (!m_control) {
            return;
        }
        setDockVisible(true, false);
        m_dockPhase = ChromePhase::Visible;
        const QRect track = m_control->sliderRect();
        const int total = qMax(2, m_dir ? m_dir->count() : 2);
        const int target = c.startsWith(QLatin1String("ctrldragto:"))
                               ? qBound(1, c.mid(11).toInt(), total)
                               : m_control->page();
        const qreal ratio = (target - 1) / qreal(total - 1);
        const int x = track.left() + 7 + qRound(ratio * qMax(1, track.width() - 14));
        const QPoint pos(x, track.center().y());
        if (c == QLatin1String("ctrldragstart")) {
            QMouseEvent ev(QEvent::MouseButtonPress, QPointF(pos),
                           QPointF(m_control->mapToGlobal(pos)), Qt::LeftButton,
                           Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(m_control, &ev);
        } else if (c == QLatin1String("ctrldragend")) {
            QMouseEvent ev(QEvent::MouseButtonRelease, QPointF(pos),
                           QPointF(m_control->mapToGlobal(pos)), Qt::LeftButton,
                           Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(m_control, &ev);
        } else {
            QMouseEvent ev(QEvent::MouseMove, QPointF(pos),
                           QPointF(m_control->mapToGlobal(pos)), Qt::NoButton,
                           Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(m_control, &ev);
        }
    }
    else if (c == QLatin1String("layers")) { togglePsdLayers(); }
    else if (c.startsWith(QLatin1String("settheme:"))) {
        // 设置页入口：确保对话框开着，再走下拉真实信号路径（与鼠标选择同链路）。
        const QString mode = c.mid(9);
        if (!m_settingsDlg || !m_settingsDlg->isVisible())
            onSettings();
        if (auto *dlg = qobject_cast<SettingsDialog *>(m_settingsDlg.data()))
            dlg->probeTheme(mode);
    }
    else if (c.startsWith(QLatin1String("theme:"))) {
        const QString mode = c.mid(6);
        ThemeProbe::begin("menu-select", mode.toUtf8().constData());
        Config::instance().settings().setValue(QStringLiteral("config/theme"), mode);
        Theme::applySetting(*qApp, mode, themeScopeForLiveChange());
        refreshThemeSurfaces();
        if (m_topBar) m_topBar->update();
        if (m_control) m_control->update();
        if (m_statusOverlay) m_statusOverlay->update();
        update();
    }
    // 图像效果 / 几何（第一批功能验收用）
    else if (c == QLatin1String("negative")) { onNegative(); }
    else if (c.startsWith(QLatin1String("gamma:"))) {
        m_gamma = qBound(0.10, c.mid(6).toDouble(), 3.00);
        applyAdjustments(m_canvas ? m_canvas->viewCenterNormalized() : QPointF(0.5, 0.5));
    }
    else if (c == QLatin1String("rotatenone")) { resetGeometry(); }
    else if (c == QLatin1String("stretchon") || c == QLatin1String("stretchoff")) {
        onStretchSmall(c == QLatin1String("stretchon"));
    }
    else if (c.startsWith(QLatin1String("interp:"))) { setInterpolationMode(c.mid(7)); }
    // cshot:<png> —— 只抓画布（插值/背景类验收要看像素，不能只看 ini）
    else if (c.startsWith(QLatin1String("cshot:"))) {
        if (m_canvas)
            m_canvas->grab().save(c.mid(6).trimmed());
    }
    // wshot:<png> —— 抓主窗口本体（顶/底栏与浮层都在），联动验收按可见/收起两态各取证一张。
    else if (c.startsWith(QLatin1String("wshot:"))) {
        grab().save(c.mid(6).trimmed());
    }
    // wdump —— 临时取证：列出直接子控件类名/几何/可见性，定位残留浮层归属。
    else if (c == QLatin1String("wdump")) {
        QFile f(QStringLiteral("Temp/zoom-report.txt"));
        if (f.open(QIODevice::Append | QIODevice::Text)) {
            QTextStream ts(&f);
            const auto tops = QApplication::topLevelWidgets();
            for (QWidget *t : tops) {
                ts << "  top=" << t->metaObject()->className()
                   << " geo=" << t->x() << ',' << t->y() << ',' << t->width() << ',' << t->height()
                   << " vis=" << (t->isVisible() ? 1 : 0)
                   << " win=" << static_cast<int>(t->windowType()) << '\n';
            }
            const auto kids = findChildren<QWidget *>();
            for (QWidget *kid : kids) {
                ts << "  child=" << kid->metaObject()->className()
                   << " name=" << kid->objectName()
                   << " geo=" << kid->x() << ',' << kid->y() << ',' << kid->width() << ',' << kid->height()
                   << " vis=" << (kid->isVisible() ? 1 : 0) << '\n';
            }
        }
    }
    // zoomto:<pct> —— 缩放到指定百分比（插值档差异在 25%~50% 最明显）
    else if (c.startsWith(QLatin1String("zoomto:"))) {
        if (m_canvas && c.mid(7).toDouble() > 0)
            m_canvas->setZoom(c.mid(7).toDouble() / 100.0);
    }
    // centeron:<nx>:<ny> — 把图内归一化坐标移到视口中心（S3a 巨图 1:1 取证用）
    else if (c.startsWith(QLatin1String("centeron:"))) {
        const QStringList parts = c.mid(9).split(QLatin1Char(':'));
        if (m_canvas && parts.size() == 2) {
            bool okX = false;
            bool okY = false;
            const qreal nx = parts.at(0).toDouble(&okX);
            const qreal ny = parts.at(1).toDouble(&okY);
            if (okX && okY)
                m_canvas->centerImageAt(QPointF(nx, ny));
        }
    }
    // —— 批次05 图像处理页五项验收探针 ——
    // iprobe:<k=v+k=v> —— 打开设置页并切到对应页，按配置键真实切档（下拉走
    // currentIndexChanged、开关走 PillToggle::click），逐项 dump 控件/getter/ini/运行态。
    else if (c.startsWith(QLatin1String("iprobe:"))) {
        if (!m_settingsDlg || !m_settingsDlg->isVisible())
            onSettings();
        // 语法：iprobe:<k=v+…>[@cancel|esc|close|save] —— 一条命令跑「切档 → 截图 → 关窗」
        QString spec = c.mid(7);
        QString close;
        const int at = spec.indexOf(u'@');
        if (at >= 0) {
            close = spec.mid(at + 1).trimmed();
            spec = spec.left(at);
        }
        if (auto *dlg = qobject_cast<SettingsDialog *>(m_settingsDlg.data()))
            dlg->probeImgProcLive(spec, close);
    }
    // ipclose:<cancel|esc|close|save> —— 走「取消」钮 / Esc / 标题栏 ✕ / 保存设置
    // 四条真实关闭路径（回滚与保留都用同一条 reject / accept 链路）。
    else if (c.startsWith(QLatin1String("ipclose:"))) {
        if (auto *dlg = qobject_cast<SettingsDialog *>(m_settingsDlg.data()))
            dlg->probeImgProcLive(QString(), c.mid(8).trimmed());
    }
    // ipstep:<k=v+…> —— 设置页已开时追加一次切档（不关窗），用于「先切档再翻页」的时序验收
    else if (c.startsWith(QLatin1String("ipstep:"))) {
        if (auto *dlg = qobject_cast<SettingsDialog *>(m_settingsDlg.data()))
            dlg->probeImgProcApply(c.mid(7));
    }
    // perfbudget:<step>+<step>… —— #96 四档性能预算与缓存大小联动取证：
    // 实例化设置页，按 step 真实驱动下拉 / 数值框，逐行落盘到 SOLEVIEW_PROBE_OUT。
    else if (c.startsWith(QLatin1String("perfbudget:"))) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->probePerfBudget(c.mid(11).trimmed());
    }
    // ipdump[:<out>] —— 运行态 + ini 一次落盘（翻页前后各打一次，比较 lastfx）
    else if (c.startsWith(QLatin1String("ipdump"))) {
        const QString out = c.startsWith(QLatin1String("ipdump:"))
                                ? c.mid(7).trimmed() : QStringLiteral("Temp/ip-live-dump.txt");
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
            QTextStream ts(&f);
            const QSettings &s = Config::instance().settings();
            QString probeLabel = qEnvironmentVariable("SOLEVIEW_PROBE_LABEL");
            if (probeLabel.isEmpty())
                probeLabel = qEnvironmentVariable("QUIKVIEW_PROBE_LABEL");
            ts << "label=" << probeLabel
               << " runtime " << imageProcLiveStateDump()
               << " ini preview_mode="
               << s.value(QStringLiteral("config/imageproc/preview_mode")).toString()
               << " interpolate="
               << s.value(QStringLiteral("config/imageproc/interpolate")).toString()
               << " pageturn_fx="
               << s.value(QStringLiteral("config/imageproc/pageturn_fx")).toString()
               << " gif_transparent="
               << s.value(QStringLiteral("config/imageproc/gif_transparent")).toString()
               << " canvas_bg="
               << s.value(QStringLiteral("config/imageproc/canvas_bg")).toString()
               << "\n";
        }
    }
    // 双页维度：l2r/r2l = 直接设定方向（不 toggle，冒烟要确定性）；
    // off = 关双页（缩放保留）；toggle / toggle:r2l = 走菜单勾选项同一条 QAction::triggered，
    // 等价于按 7 / 6（验证「点已勾项=取消」的语义）。
    else if (c == QLatin1String("spread:l2r")) { setSpreadMode(3); }
    else if (c == QLatin1String("spread:r2l")) { setSpreadMode(4); }
    else if (c == QLatin1String("spread:off")) { setSpreadMode(0); }
    else if (c == QLatin1String("spread:toggle")) { actTwoL2R->trigger(); }
    else if (c == QLatin1String("spread:toggle:r2l")) { actTwoR2L->trigger(); }
    else if (c == QLatin1String("zoomlock")) { toggleZoomLock(); }
    else if (c.startsWith(QLatin1String("page:"))) {
        const int n = c.mid(5).toInt();
        if (m_dir->isValid() && n >= 1 && n <= m_dir->count()) {
            m_dir->setIndex(n - 1);
            const QString p = m_dir->current();
            if (!p.isEmpty()) loadAsync(p);
        }
    }
    // 循环开关（用于验收「首尾边界」两种模式）。applyRuntimeSettings() 会从配置回读，
    // 所以这里必须写配置，否则下一次加载就被覆盖。
    else if (c == QLatin1String("loopon") || c == QLatin1String("loopoff")) {
        const QString edge = (c == QLatin1String("loopon")) ? QStringLiteral("first")
                                                            : QStringLiteral("stop");
        Config::instance().settings().setValue(QStringLiteral("config/edge_action"), edge);
        m_dir->setEdgeAction(edge);
    }
    else if (c == QLatin1String("fullscreen")) toggleFullscreen();
    else if (c == QLatin1String("maximize")) { onToggleMaximize(); }
    else if (c == QLatin1String("pictureborderless")) { togglePictureBorderless(); }
    // wheel:slider|bar:up|down[:ctrl] —— 合成一次滚轮事件，验证「滑杆上滚翻页 / 其余位置缩放 / Ctrl 保留缩放」。
    // 外部注入滚轮要过 DPI 与消息循环，结果不可复现；这里直接把事件送到胶囊，判定只依赖胶囊自身逻辑。
    else if (c.startsWith(QLatin1String("wheel:"))) {
        const QStringList a = c.mid(6).split(QLatin1Char(':'));
        const bool onSlider = (a.value(0) == QLatin1String("slider"));
        const int dy = (a.value(1) == QLatin1String("up")) ? 120 : -120;
        const bool ctrl = (a.value(2) == QLatin1String("ctrl"));
        // 胶囊几何固定 440x72：第一排滑杆在该点，第二排取一个非滑杆位置
        const QPointF local(onSlider ? 193.0 : 150.0, onSlider ? 19.0 : 50.0);
        QWheelEvent ev(local, m_control->mapToGlobal(local.toPoint()), QPoint(0, 0),
                       QPoint(0, dy), Qt::NoButton,
                       ctrl ? Qt::ControlModifier : Qt::NoModifier,
                       Qt::NoScrollPhase, false);
        QApplication::sendEvent(m_control, &ev);
    }
    // hover:x:y —— 灌入合成光标（窗口内坐标）驱动热区；hover:off 交回真实鼠标。
    // 外部真挪鼠标的时序 + 窗口定位都会漂，测滞回不可信，这里直接喂点。
    else if (c.startsWith(QLatin1String("hover:"))) {
        const QString v = c.mid(6);
        if (v == QLatin1String("off")) {
            m_probeCursorActive = false;
        } else {
            const QStringList a = v.split(QLatin1Char(':'));
            if (a.size() == 2) {
                m_probeCursor = QPoint(a.at(0).toInt(), a.at(1).toInt());
                m_probeCursorActive = true;
            }
        }
        updateChromeProximity();
    }
    // cursor:<x>:<y> —— 移动**真实**系统光标到屏幕坐标（区别于 hover: 的合成
    // 探针光标）。菜单弹层的悬停底跟随真实光标，验收截图用它把光标移出
    // 弹出区，避免「默认菜单带着悬停底」的假象。
    else if (c.startsWith(QLatin1String("cursor:"))) {
        const QStringList a = c.mid(7).split(QLatin1Char(':'));
        if (a.size() == 2) {
            QCursor::setPos(a.at(0).toInt(), a.at(1).toInt());
        }
    }
    // openpath:<绝对路径> —— 直接走 openFile（大文件夹首图响应竞态验收用）。
    // 冒烟命令间隔 1.3s，足以让上一张的后台索引在飞；连开两张验证旧索引
    // 不覆盖当前画面，索引完成后页码/胶片栏仍指向最后打开的那张。
    else if (c.startsWith(QLatin1String("openpath:"))) {
        openFile(c.mid(9));
    }
    // gifbg:<0-4>[:#RRGGBB] —— GIF 铺底即时重绘探针（翻页批次 2）：走与
    // 设置页相同的「写盘 + applyLiveSetting」链路，验证当前 GIF 不重载即重铺。
    else if (c.startsWith(QLatin1String("gifbg:"))) {
        const QStringList parts = c.mid(6).split(QLatin1Char(':'));
        const int mode = qBound(0, parts.value(0).toInt(), 4);
        Config::instance().settings().setValue(
            QStringLiteral("config/imageproc/gif_transparent"), mode);
        if (parts.size() > 1 && !parts.at(1).isEmpty()) {
            Config::instance().settings().setValue(
                QStringLiteral("config/imageproc/gif_custom_color"), parts.at(1));
            applyLiveSetting(QStringLiteral("imageproc/gif_custom_color"),
                             parts.at(1), nullptr);
        }
        Config::instance().settings().sync();
        applyLiveSetting(QStringLiteral("imageproc/gif_transparent"), mode, nullptr);
    }
    // monitoricc:<0|1> —— 显示器 ICC 开关即时对照探针（SDR 验证版）：
    // 与设置页同一写盘 + applyLiveSetting 链路。
    else if (c.startsWith(QLatin1String("monitoricc:"))) {
        const bool on = c.mid(11) == QLatin1String("1");
        Config::instance().settings().setValue(
            QStringLiteral("config/imageproc/monitor_icc"), on);
        Config::instance().settings().sync();
        applyLiveSetting(QStringLiteral("imageproc/monitor_icc"), on, nullptr);
    }
    // —— 二级界面（截图冒烟用，非模态打开以便截到窗口本身）——
    else if (c == QLatin1String("settings")) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
    }
    // settingsctx:<leaf> —— 上下文菜单页开关联动探针：打开设置、切到上下文
    // 菜单页、点击 ctxmenu.<leaf> 开关（与真实点击同一条 writeValues 写盘
    // 链路）。资源管理器右键验收用它驱动设置页开关。
    // #25 K5 验收：按生产拨动链路把 tile_store 设为 0/1，验证即时写盘 + 下次打开生效。
    else if (c.startsWith(QLatin1String("tilestoretoggle:"))) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->probeTileStoreToggle(c.mid(16).trimmed() != QLatin1String("0"));
    }
    // #25 K5 验收：点击设置页「清除」，2.2s 后把占用文案写入探针文件。
    else if (c.startsWith(QLatin1String("tilestoreclear:"))) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->probeTileStoreClear(c.mid(15));
    }
    else if (c.startsWith(QLatin1String("settingsctx:"))) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->probeCtxToggle(c.mid(12));
    }
    // setio:<steps> —— 设置导出/导入验收探针（需求池 H1-3）：把原生文件对话框
    // 换成探针给的路径，其余链路与「导出设置 / 导入设置」两个按钮完全相同。
    else if (c.startsWith(QLatin1String("setio:"))) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->probeSettingsIO(c.mid(6));
    }
    // etcprobe:<spec> —— 批次22 即时化验收：驱动 #84/#85/#86 开关真实点击，
    // dump 切换前后控件态/Config getter/QSettings 原始值到 Temp/etc-live-probe.txt。
    else if (c.startsWith(QLatin1String("etcprobe:"))) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->probeEtcLive(c.mid(9));
    }
    // folderprobe:<root> —— 批次18「图片文件夹 1」行（#72/#73/#74）即时化验收：
    // 走真实输入框 / 「浏览…」回填 / 「打开」按钮链路，逐态把「输入框 / 配置原始值 /
    // 行内状态行 / 真实复制落点」dump 到 <root>/folder1-live-probe.txt 并抓截图。
    // root 传独立临时目录，样本图与落点都在里面，不碰用户图片目录。
    else if (c.startsWith(QLatin1String("folderprobe:"))) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->probeFolderLive(c.mid(12).trimmed());
    }
    // langprobe:<root> —— 批次23 语言页三项（#87/#88/#89）即时化验收：逐档切换
    // 界面语言（含缺 .qm 回退）、打开语言文件夹三态、下载更多语言两态；外部打开
    // 走 QUIKVIEW_TEST_OPENURL 注入，不真拉起浏览器 / 文件管理器。
    else if (c.startsWith(QLatin1String("langprobe:"))) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->probeLanguageLive(c.mid(10).trimmed());
    }
    // folderrestore:<root> —— 新进程按同一隔离 ini 重新打开设置页，dump 输入框回填值
    // 与配置原始值，证明「关闭重开 / 进程重启读回一致」。
    else if (c.startsWith(QLatin1String("folderrestore:"))) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->probeFolderRestore(c.mid(14).trimmed());
    }
    // batch21probe:<mode>[:<arg>] —— 批次21 即时化验收（#81/#82/#83）：
    // 打开设置页走真实点击链路，切换后 dump 控件态/getter/落盘值/页面状态行/
    // 主窗口目录列表与上屏结果；截图落在 QUIKVIEW_B21_PROBE_DIR。
    else if (c.startsWith(QLatin1String("batch21probe:"))) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->probeBatch21(c.mid(13));
    }
    // setcfglive:<cfgKey>=on|off —— 旋转后自动保存开关真实点击探针
    else if (c.startsWith(QLatin1String("setcfglive:"))) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->probeCfgLive(c.mid(11));
    }
    // cfgclick:<页名>|<key>=<值>+… —— 九页逐项即时化取证（2026-11-22）：
    // 先按页签建页，再按绑定表定位开关/下拉走真实链路，逐项 dump 到
    // Temp/cfgclick-probe.txt（控件态 / ini 原始值 / present / 运行态 / 是否达目标态）。
    else if (c.startsWith(QLatin1String("cfgclick:"))) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->probeCfgClick(c.mid(9));
    }
    // kblive:<action>+<step>…[|<输出路径>] —— 批次13 键盘页即时化验收（幻灯片启用 / 热键）：
    // 设置页保持打开，按真实控件链路点「启用」、录入热键、保存 / 关闭，
    // 每步 dump 到 Temp/key-live-probe.txt（第 2 段可指定绝对路径）。
    else if (c.startsWith(QLatin1String("kblive:"))) {
        const QStringList parts = c.mid(7).split(QLatin1Char('|'));
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->probeKeyLive(parts.value(0).trimmed(), parts.value(1).trimmed());
    }
    // keypress:<键>[|<输出路径>] —— 批次13 真实按键取证：向本窗口投递原生
    // WM_KEYDOWN/WM_KEYUP（与物理键盘同一条系统消息路径，Qt 快捷表按真实键位
    // 分发），随后把「放映运行态 / 键位表」落盘。
    else if (c.startsWith(QLatin1String("keypress:"))) {
        const QStringList parts = c.mid(9).split(QLatin1Char('|'));
        const QString seqText = parts.value(0).trimmed();
        const QString out = parts.value(1).trimmed().isEmpty()
                                ? QStringLiteral("Temp/keypress-probe.txt")
                                : parts.value(1).trimmed();
        const QKeySequence seq(seqText);
        if (!seq.isEmpty()) {
            const int code = seq[0].toCombined();
            const Qt::KeyboardModifiers mods =
                Qt::KeyboardModifiers(code & Qt::KeyboardModifierMask);
            const int baseKey = code & ~Qt::KeyboardModifierMask;
#ifdef Q_OS_WIN
            // Qt 键码 → Windows 虚拟键：字母/数字用大写字符码，其余按同名常量。
            quint32 vk = 0;
            if (baseKey >= Qt::Key_A && baseKey <= Qt::Key_Z)
                vk = quint32('A' + (baseKey - Qt::Key_A));
            else if (baseKey >= Qt::Key_0 && baseKey <= Qt::Key_9)
                vk = quint32('0' + (baseKey - Qt::Key_0));
            else if (baseKey == Qt::Key_F1) vk = VK_F1 + 0;
            else if (baseKey == Qt::Key_F2) vk = VK_F1 + 1;
            else if (baseKey == Qt::Key_F3) vk = VK_F1 + 2;
            else if (baseKey == Qt::Key_F4) vk = VK_F1 + 3;
            else if (baseKey == Qt::Key_F5) vk = VK_F1 + 4;
            else if (baseKey == Qt::Key_F6) vk = VK_F1 + 5;
            else if (baseKey == Qt::Key_F7) vk = VK_F1 + 6;
            else if (baseKey == Qt::Key_F8) vk = VK_F1 + 7;
            else if (baseKey == Qt::Key_F9) vk = VK_F1 + 8;
            else if (baseKey == Qt::Key_F10) vk = VK_F1 + 9;
            else if (baseKey == Qt::Key_Space) vk = VK_SPACE;
#else
            // 没有虚拟键码：用 Qt 键码本身当标识（只用于落盘取证，不参与分发）。
            const quint32 vk = quint32(baseKey);
#endif
            if (vk) {
                QWidget *target = QApplication::focusWidget();
                if (!target)
                    target = this;
#ifdef Q_OS_WIN
                HWND hw = reinterpret_cast<HWND>(target->window()->winId());
                // 修饰键先按下再抬起，与真实组合键顺序一致。
                QList<quint32> modVks;
                if (mods & Qt::ControlModifier) modVks << VK_CONTROL;
                if (mods & Qt::ShiftModifier)   modVks << VK_SHIFT;
                if (mods & Qt::AltModifier)     modVks << VK_MENU;
                for (quint32 mvk : modVks)
                    PostMessageW(hw, WM_KEYDOWN, WPARAM(mvk), 0);
                PostMessageW(hw, WM_KEYDOWN, WPARAM(vk), LPARAM(1));
                PostMessageW(hw, WM_KEYUP, WPARAM(vk), LPARAM(0xC0000001));
                for (quint32 mvk : modVks)
                    PostMessageW(hw, WM_KEYUP, WPARAM(mvk), LPARAM(0xC0000001));
#else
                // 非 Windows 没有 WM_KEYDOWN 可投；直接投 Qt 键盘事件，
                // 走的是同一条 QApplication 分发链（快捷表同样按真实键位匹配）。
                QWindow *win = target->window()->windowHandle();
                if (win) {
                    QCoreApplication::postEvent(
                        win, new QKeyEvent(QEvent::KeyPress, baseKey, mods));
                    QCoreApplication::postEvent(
                        win, new QKeyEvent(QEvent::KeyRelease, baseKey, mods));
                } else {
                    QKeyEvent press(QEvent::KeyPress, baseKey, mods);
                    QCoreApplication::sendEvent(target, &press);
                    QKeyEvent release(QEvent::KeyRelease, baseKey, mods);
                    QCoreApplication::sendEvent(target, &release);
                }
#endif
                QTimer::singleShot(400, this, [this, out, seqText, vk]() {
                    QFile f(out);
                    if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
                        QTextStream ts(&f);
                        ts << "key=" << seqText << " vk=" << int(vk)
                           << " slide=" << (m_slideshow ? 1 : 0)
                           << " slide_timer=" << (m_slideshowTimer && m_slideshowTimer->isActive() ? 1 : 0)
                           << " kept=" << shortcutsReport() << "\n";
                    }
                });
            }
        }
    }
    // switchprobe:<cfgKey>=on|off —— 启动恢复开关（2026-11-21 单）真实点击探针：
    // 与 setcfglive 同链路，但 getter/键由这里给，dump 到 Temp/restore-live-probe.txt。
    else if (c.startsWith(QLatin1String("switchprobe:"))) {
        const QString spec = c.mid(12);
        const int eq = spec.indexOf(u'=');
        const QString key = eq < 0 ? spec.trimmed() : spec.left(eq).trimmed();
        const bool want = eq >= 0 && spec.mid(eq + 1).trimmed() == QLatin1String("on");
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->probeOneSwitch(key, want,
                            []() { return Config::instance().restoreLastFileOnStart(); },
                            QStringLiteral("Temp/restore-live-probe.txt"));
    }
    // appmenu:<id>[,<id>…] / appmenureset —— 应用内右键菜单可见性开关探针
    // （右键菜单派单 2026-11-14）：驱动「父关子灰 / 组关整树灰 / 父开全量 /
    // 恢复默认」等设置页状态，供截图与回归验证。
    else if (c.startsWith(QLatin1String("appmenu:"))) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->probeAppMenuToggle(c.mid(8));
    }
    // 批次03 浏览页四项（缩放记忆 / 文件名浮层 / 动画帧号 / 悬浮提示）即时化验收：
    // viewprobe:<spec> 只切换；viewcancel / vievesc / viewclose:<spec> 切换后分别
    // 走「取消」按钮 / Esc / 标题栏 ✕ 三条真实关闭链路验回滚；viewsave:<spec>
    // 切换后点「保存设置」验保留。
    else if (c.startsWith(QLatin1String("viewprobe:"))
             || c.startsWith(QLatin1String("viewcancel:"))
             || c.startsWith(QLatin1String("vievesc:"))
             || c.startsWith(QLatin1String("viewclose:"))
             || c.startsWith(QLatin1String("viewsave:"))) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        QString spec;
        int mode = 0;
        if (c.startsWith(QLatin1String("viewcancel:"))) { mode = 1; spec = c.mid(11); }
        else if (c.startsWith(QLatin1String("vievesc:"))) { mode = 2; spec = c.mid(8); }
        else if (c.startsWith(QLatin1String("viewclose:"))) { mode = 3; spec = c.mid(10); }
        else if (c.startsWith(QLatin1String("viewsave:"))) { mode = 4; spec = c.mid(9); }
        else { spec = c.mid(10); }
        dlg->probeViewLive(spec.trimmed(), mode, mode == 4);
    }
    // 批次04 图像处理四项（强锐化 / 缓存下一张 / 缓存大小 / 大图顶部对齐）：
    // iprobe:<spec> 只切换；ipcancel / ipesc / ipclose:<spec> 切换后分别走
    // 「取消」/ Esc / 标题栏 ✕ 三条真实关闭链路验回滚；ipsave:<spec> 验保存保留。
    else if (c.startsWith(QLatin1String("iprobe:"))
             || c.startsWith(QLatin1String("ipcancel:"))
             || c.startsWith(QLatin1String("ipesc:"))
             || c.startsWith(QLatin1String("ipclose:"))
             || c.startsWith(QLatin1String("ipsave:"))) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        QString spec;
        int mode = 0;
        if (c.startsWith(QLatin1String("ipcancel:"))) { mode = 1; spec = c.mid(9); }
        else if (c.startsWith(QLatin1String("ipesc:"))) { mode = 2; spec = c.mid(6); }
        else if (c.startsWith(QLatin1String("ipclose:"))) { mode = 3; spec = c.mid(8); }
        else if (c.startsWith(QLatin1String("ipsave:"))) { mode = 4; spec = c.mid(7); }
        else { spec = c.mid(7); }
        dlg->probeImageProcLive(spec.trimmed(), mode, mode == 4);
    }
    else if (c == QLatin1String("appmenureset")) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->probeAppMenuReset();
    }
    // ctxsettings:<out> —— 打开设置并切到上下文菜单页，把**整页内容**渲染落盘
    //（长图不受视口裁剪），验收完整开关列表 / 父关子灰显 / 恢复默认入口。
    else if (c.startsWith(QLatin1String("ctxsettings:"))) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->probeAppMenuPageGrab(c.mid(12));
    }
    // appmenushot:<out>[:<W>x<H>] —— 大纲视图整窗截图（2026-11-16 开关层级
    // 修订验收）：切到「查看器右键菜单」页，可指定窗口尺寸后抓整个设置窗。
    else if (c.startsWith(QLatin1String("appmenushot:"))) {
        const QStringList parts = c.mid(12).split(QLatin1Char('|'));
        const QString arg = parts.value(0);
        int w = 0;
        int h = 0;
        QString scrollTo;
        if (parts.size() > 1) {
            const int x = parts.at(1).indexOf(QLatin1Char('x'));
            if (x > 0) {
                w = parts.at(1).left(x).toInt();
                h = parts.at(1).mid(x + 1).toInt();
            }
        }
        if (parts.size() > 2) {
            scrollTo = parts.at(2);
        }
        const QString steps = parts.size() > 3 ? parts.at(3) : QString();
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        pushAppMenuRunState(dlg);
        dlg->show();
        dlg->probeAppMenuWindow(arg, w, h, scrollTo, steps);
    }
    // settingssearch:<text> —— 打开设置并在搜索框输入文字（验证首次搜索补建全部页）。
    else if (c.startsWith(QLatin1String("settingssearch:"))) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        pushAppMenuRunState(dlg);
        dlg->show();
        const QString text = c.mid(15);
        QTimer::singleShot(400, dlg, [dlg, text]() { dlg->probeSearch(text); });
    }
    // settingspages —— 打开设置并逐页切一遍（延后构建的每页首开耗时取证）。
    else if (c == QLatin1String("settingspages")) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        pushAppMenuRunState(dlg);
        dlg->show();
        QTimer::singleShot(400, dlg, [dlg]() { dlg->probeVisitAllPages(); });
    }
    // settingswheel:<dir> —— 设置正文留白滚轮验收（派单 2026-11-22）：宽窗 / 窄窗
    // 分别在卡片列、左留白、右留白注入真实滚轮刻度，dump 滚动位置、边界与截图。
    else if (c.startsWith(QLatin1String("settingswheel:"))) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->probeWheelMargins(c.mid(14));
    }
    // ctxsub:<out>:<id> —— 按目录 id 抓取对应子菜单渲染图（grab，不经屏幕）；
    // 如 ctxsub:Temp\sort-sub.png:parent_sort。子菜单不存在（父关）时不落盘。
    else if (c.startsWith(QLatin1String("ctxsub:"))) {
        const QString arg = c.mid(7);
        const int sc = arg.indexOf(QLatin1Char(':'));
        if (sc > 0) {
            const QString out = arg.left(sc);
            const QString id = arg.mid(sc + 1);
            QMenu *menu = buildContextMenu();
            QMenu *sub = findSubmenuDeep(menu->actions(), [id](QMenu *m) {
                return m->menuAction()->property("appmenu.id").toString() == id;
            });
            if (sub) {
                sub->grab().save(out);
            }
        }
    }
    // ctxmenufocus:<path> —— 弹出菜单并把键盘焦点行设到 path（如 6、8.2 或
    // q3 = 快捷区第 3 个按钮），截图验收 2px 蓝色焦点内框（正文/快捷区）。
    else if (c.startsWith(QLatin1String("ctxmenufocus:"))) {
        const QString path = c.mid(13);
        auto *menu = qobject_cast<CtxMenu *>(buildContextMenu());
        if (path.startsWith(QLatin1Char('q'))) {
            menu->popup(mapToGlobal(QPoint(width() / 2 - 120, height() / 3)));
            QTimer::singleShot(200, menu, [menu, n = path.mid(1).toInt()]() {
                menu->setQuickFocus(n);
                menu->update();
            });
        } else {
            QMenu *cur = menu;
        const QStringList idxs = path.split(u'.');
        bool ok = true;
        for (int i = 0; ok && i + 1 < idxs.size(); ++i) {
            const int k = idxs.at(i).toInt();
            const QList<QAction *> body = appMenuBodyActions(cur);
            if (k < 0 || k >= body.size() || !body.at(k)->menu()) {
                ok = false;
                break;
            }
            cur = body.at(k)->menu();
        }
        const int last = ok ? idxs.last().toInt() : -1;
        const QList<QAction *> body = appMenuBodyActions(cur);
        if (ok && last >= 0 && last < body.size()) {
            cur->popup(mapToGlobal(QPoint(width() / 2 - 120, height() / 3)));
            cur->setActiveAction(body.at(last));
        }
        }
    }
    // topmenu:<browse|slideshow|bookmark|edit|copyto|more> —— 顶栏下拉与「更多」
    // 菜单取证：这 6 个入口此前是裸 QMenu（只有 QSS，没有图标列/快捷键列），
    // 第 3 批统一到 CtxMenu 自绘层后逐项核对图标、快捷键、勾选与禁用态。
    else if (c.startsWith(QLatin1String("topmenu:"))) {
        const QString id = c.mid(8);
        QMenu *menu = nullptr;
        if (id == QLatin1String("browse"))
            menu = buildBrowseMenu();
        else if (id == QLatin1String("slideshow"))
            menu = buildSlideshowMenu();
        else if (id == QLatin1String("bookmark"))
            menu = buildBookmarkMenu();
        else if (id == QLatin1String("edit"))
            menu = buildEditMenu();
        else if (id == QLatin1String("copyto"))
            menu = buildCopytoMenu();
        else if (id == QLatin1String("more"))
            menu = buildSystemMenu();
        if (menu) {
            markTopBarMenu(menu);
            menu->setAttribute(Qt::WA_DeleteOnClose);
            menu->popup(m_topBar ? m_topBar->menuAnchorGlobal()
                                 : mapToGlobal(QPoint(width() - 200, 20)));
        }
    }
    // topmenugrab:<id>:<out.png> —— 把顶栏下拉**本体**渲染成 png。
    // offscreen 平台下 QMenu::popup 不进 activePopupWidget，--screenshot-ui 抓不到弹层，
    // 因此用 WA_DontShowOnScreen + QWidget::grab 取渲染结果（像素与实机同源，均为 QSS 渲染）。
    else if (c.startsWith(QLatin1String("topmenugrab:"))) {
        const QString rest = c.mid(12);
        const int sep = rest.indexOf(QLatin1Char(':'));
        const QString id = sep > 0 ? rest.left(sep) : rest;
        const QString out = sep > 0 ? rest.mid(sep + 1) : QStringLiteral("Temp/topmenu-grab.png");
        QMenu *menu = id == QLatin1String("browse") ? buildBrowseMenu()
                    : id == QLatin1String("slideshow") ? buildSlideshowMenu()
                    : id == QLatin1String("bookmark") ? buildBookmarkMenu()
                    : id == QLatin1String("edit") ? buildEditMenu()
                    : id == QLatin1String("copyto") ? buildCopytoMenu()
                    : id == QLatin1String("more") ? buildSystemMenu() : nullptr;
        if (menu) {
            menu->setAttribute(Qt::WA_DontShowOnScreen);
            menu->ensurePolished();
            menu->adjustSize();
            if (menu->actions().value(0) && !menu->actions().at(0)->isSeparator()) {
                menu->setActiveAction(menu->actions().at(0));
            }
            const QPixmap px = menu->grab();
            QDir().mkpath(QFileInfo(out).absolutePath());
            px.save(out);
            menu->deleteLater();
        }
    }
    // toprclick —— 走真实标题栏右键链路（TopBar 发出 systemMenuRequested）。
    else if (c == QLatin1String("toprclick")) {
        if (m_topBar) {
            m_topBar->probeSystemMenu();
        }
    }
    // topmenudump:<id> —— 打印顶栏下拉的行几何/标签宽度/可用宽度（列宽诊断）。
    else if (c.startsWith(QLatin1String("topmenudump:"))) {
        const QString id = c.mid(12);
        QMenu *menu = id == QLatin1String("browse") ? buildBrowseMenu()
                    : id == QLatin1String("edit") ? buildEditMenu()
                    : id == QLatin1String("more") ? buildSystemMenu() : nullptr;
        if (menu) {
            menu->popup(mapToGlobal(QPoint(40, 40)));
            const QFont fL = UiStyle::font(13);
            const QFontMetrics fmL(fL);
            QStringList lines;
            lines << QStringLiteral("menu=%1x%2 hint=%3x%4 fontpx=%5 pt=%6")
                         .arg(menu->width()).arg(menu->height())
                         .arg(menu->sizeHint().width()).arg(menu->sizeHint().height())
                         .arg(fL.pixelSize()).arg(fL.pointSizeF());
            for (QAction *a : menu->actions()) {
                const QRect row = menu->actionGeometry(a);
                if (a->isSeparator())
                    continue;
                const QString label = a->text().section(QLatin1Char('\t'), 0, 0);
                const int adv = fmL.horizontalAdvance(label);
                lines << QStringLiteral("row=%1,%2,%3,%4 adv=%5 text=%6")
                             .arg(row.x()).arg(row.y()).arg(row.width()).arg(row.height())
                             .arg(adv).arg(label);
            }
            QDir().mkpath(QStringLiteral("Temp"));
            QFile f(QStringLiteral("Temp/topmenu-dump.txt"));
            if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream(&f) << lines.join(QLatin1Char('\n')) << QLatin1Char('\n');
            }
            menu->close();
            menu->deleteLater();
        }
    }
    // ctxhoverdel —— 弹出菜单并把光标移到「删除」行上，截图验收危险行
    // （图标危险色 + 低饱和危险悬停底、文字保持中性）。
    else if (c == QLatin1String("ctxhoverdel")) {
        QMenu *menu = buildContextMenu();
        menu->popup(mapToGlobal(QPoint(width() / 2 - 120, height() / 3)));
        for (QAction *a : menu->actions()) {
            if (a->property(CtxMenu::kDangerProp).toBool()) {
                QCursor::setPos(menu->mapToGlobal(menu->actionGeometry(a).center()));
                break;
            }
        }
    }
    // quickcfg:<id/id/... | empty | default> —— 回归前置：直接改顶部快捷区配置。
    //   用 '/' 分隔 id：逗号是 --smoke 的命令分隔符，这里不能再抢。
    //   id/id/... = 自定义顺序（内部仍归一化：去重 / 过滤非法 / 截断 5 项）
    //   empty     = 显式清空（整行与分隔线消失）
    //   default   = 删键，回到出厂五项
    // 下一次 buildContextMenu() 即生效（配置每次弹菜单现读，不缓存）。
    else if (c.startsWith(QLatin1String("quickcfg:"))) {
        const QString arg = c.mid(9);
        if (arg == QLatin1String("default")) {
            Config::instance().settings().remove(
                QStringLiteral("config/appmenu/quick_actions"));
            Config::instance().settings().sync();
        } else if (arg == QLatin1String("empty")) {
            Config::instance().setAppMenuQuickActions({});
        } else {
            Config::instance().setAppMenuQuickActions(
                arg.split(QLatin1Char('/'), Qt::SkipEmptyParts));
        }
    }
    // ctxquickhover:<n> —— 弹出菜单并把**真实光标**移到快捷区第 n 个按钮上，
    // 截图验收普通悬停（12）与删除悬停（15，Tooltip 同帧可见）。
    else if (c.startsWith(QLatin1String("ctxquickhover:"))) {
        auto *menu = qobject_cast<CtxMenu *>(buildContextMenu());
        menu->popup(mapToGlobal(QPoint(width() / 2 - 120, height() / 3)));
        QTimer::singleShot(200, menu, [menu, n = c.mid(14).toInt()]() {
            if (n >= 0 && n < menu->quickActions().size()) {
                menu->setQuickHover(n);
                QCursor::setPos(menu->mapToGlobal(menu->quickButtonRect(n).center()));
            }
        });
    }
    // ctxquickleave —— 验收 leaveEvent 清理：对当前已弹出的快捷菜单先强制悬停
    // 第 2 格，再发送 QEvent::Leave，截图应看不到悬停底与 Tooltip。
    else if (c == QLatin1String("ctxquickleave")) {
        if (auto *menu = qobject_cast<CtxMenu *>(QApplication::activePopupWidget())) {
            menu->setQuickHover(2);
            // 真实场景鼠标已移出菜单；探针也把光标挪到菜单左侧再发 Leave，
            // 否则 paint 的“光标兜底悬停”会把高亮重新算回来。
            const QRect g = menu->geometry();
            QCursor::setPos(QPoint(g.left() - 40, g.center().y()));
            QEvent leave(QEvent::Leave);
            QApplication::sendEvent(menu, &leave);
        }
    }
    // ctxquickdel —— 快捷区删除悬停（按 id 定位，不再依赖“删除在最后”的旧顺序）。
    else if (c == QLatin1String("ctxquickdel")) {
        auto *menu = qobject_cast<CtxMenu *>(buildContextMenu());
        menu->popup(mapToGlobal(QPoint(width() / 2 - 120, height() / 3)));
        QTimer::singleShot(200, menu, [menu]() {
            const QList<QAction *> qas = menu->quickActions();
            for (int i = 0; i < qas.size(); ++i) {
                if (qas.at(i)->property(CtxMenu::kIdProp).toString()
                    == QLatin1String("delete_file")) {
                    menu->setQuickHover(i);
                    QCursor::setPos(menu->mapToGlobal(menu->quickButtonRect(i).center()));
                    break;
                }
            }
        });
    }
    // ctxquickpress:<n> —— 弹出菜单并对快捷区第 n 个按钮注入真实鼠标按下
    // （不释放），截图验收按下态（14，深 #171819 / 浅 #DCDDE1）。
    else if (c.startsWith(QLatin1String("ctxquickpress:"))) {
        auto *menu = qobject_cast<CtxMenu *>(buildContextMenu());
        menu->popup(mapToGlobal(QPoint(width() / 2 - 120, height() / 3)));
        QTimer::singleShot(200, menu, [menu, n = c.mid(14).toInt()]() {
            if (n >= 0 && n < menu->quickActions().size()) {
                const QPoint local = menu->quickButtonRect(n).center();
                QApplication::sendEvent(menu, new QMouseEvent(
                    QEvent::MouseButtonPress, local, menu->mapToGlobal(local),
                    Qt::LeftButton, Qt::LeftButton, Qt::NoModifier));
            }
        });
    }
    // ctxquickclick:<n> —— 与鼠标释放同一条触发路径触发快捷区第 n 个按钮
    // （QAction::trigger + 关闭菜单），验收「从顶部触发同一命令」。
    else if (c.startsWith(QLatin1String("ctxquickclick:"))) {
        auto *menu = qobject_cast<CtxMenu *>(buildContextMenu());
        menu->popup(mapToGlobal(QPoint(width() / 2 - 120, height() / 3)));
        QTimer::singleShot(200, menu, [menu, n = c.mid(14).toInt()]() {
            menu->triggerQuick(n);
        });
    }
    // ctxmenuenter:<path> —— 弹出菜单、焦点落到 path 后注入回车走 QMenu 原生激活。
    // path 三种写法：id:<id>（#70 按 id 寻址，快捷区/正文均可命中）、q<N>（旧快捷区
    // 下标，保留兼容）、纯数字（旧正文下标，保留兼容）。
    else if (c.startsWith(QLatin1String("ctxmenuenter:"))) {
        const QString path = c.mid(13);
        auto *menu = qobject_cast<CtxMenu *>(buildContextMenu());
        menu->popup(mapToGlobal(QPoint(width() / 2 - 120, height() / 3)));
        QTimer::singleShot(200, menu, [menu, path]() {
            if (path.startsWith(QLatin1String("id:"))) {
                const QString id = path.mid(3);
                bool hitQuick = false;
                const QList<QAction *> qas = menu->quickActions();
                for (int i = 0; i < qas.size(); ++i) {
                    if (qas.at(i)->property(CtxMenu::kIdProp).toString() == id) {
                        menu->setQuickFocus(i);
                        hitQuick = true;
                        break;
                    }
                }
                if (!hitQuick) {
                    std::function<QAction *(QMenu *)> findById = [&](QMenu *m) -> QAction * {
                        const QList<QAction *> acts = m->actions();
                        for (QAction *a : acts) {
                            if (a->property(CtxMenu::kIdProp).toString() == id) {
                                return a;
                            }
                            if (QMenu *sub = a->menu()) {
                                if (QAction *hit = findById(sub)) {
                                    return hit;
                                }
                            }
                        }
                        return nullptr;
                    };
                    if (QAction *a = findById(menu)) {
                        menu->setActiveAction(a);
                    }
                }
            } else if (path.startsWith(QLatin1Char('q'))) {
                menu->setQuickFocus(path.mid(1).toInt());
            } else {
                const int k = path.toInt();
                const QList<QAction *> acts = appMenuBodyActions(menu);
                if (k >= 0 && k < acts.size()) {
                    menu->setActiveAction(acts.at(k));
                }
            }
            QTimer::singleShot(150, menu, [menu]() {
                QApplication::postEvent(menu, new QKeyEvent(
                    QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier));
            });
        });
    }
    // ctxmenuclick:<id> —— #85 回归探针：用**真实鼠标事件**（QMouseEvent press +
    // release，走 CtxMenu 的 mousePressEvent / mouseReleaseEvent 全链路）点击
    // id 对应的正文行，把「鼠标点击到底有没有生效」落成可断言的事实。
    // 与 ctxmenuenter 的区别：后者走 setActiveAction + 回车，**绕过** Qt 的鼠标
    // 命中测试，因此此前一直测不出 #85。键盘路径正常而鼠标路径失效正是本单根因。
    // 报告必须在关闭生效**之前**同步落盘（窗口一关进程就退，延后写会丢证据）：
    // 先发 press/release，再 processEvents 让排队的 close() 真正执行，然后立刻写
    // Temp/ctxclick-report.txt（closed=1 即主窗口确实关了）。
    else if (c.startsWith(QLatin1String("ctxmenuclick:"))) {
        const QString id = c.mid(13);
        auto *menu = qobject_cast<CtxMenu *>(buildContextMenu());
        menu->popup(mapToGlobal(QPoint(width() / 2 - 120, height() / 3)));
        QTimer::singleShot(300, menu, [this, menu, id]() {
            std::function<QAction *(QMenu *)> findById = [&](QMenu *m) -> QAction * {
                const QList<QAction *> acts = m->actions();
                for (QAction *a : acts) {
                    if (a->property(CtxMenu::kIdProp).toString() == id) {
                        return a;
                    }
                    if (QMenu *sub = a->menu()) {
                        if (QAction *hit = findById(sub)) {
                            return hit;
                        }
                    }
                }
                return nullptr;
            };
            QAction *target = findById(menu);
            const QRect row = target ? menu->actionGeometry(target) : QRect();
            const QPoint c = row.center();
            const int menuH = menu->height();
            const bool inMenu = target && row.isValid() && row.bottom() + 1 <= menuH;
            // 真实鼠标按下 + 释放（与用户左键点击同一条事件链路）
            QMouseEvent press(QEvent::MouseButtonPress, c, menu->mapToGlobal(c),
                              Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(menu, &press);
            const bool activeAfterPress = (menu->activeAction() == target);
            QMouseEvent release(QEvent::MouseButtonRelease, c, menu->mapToGlobal(c),
                                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(menu, &release);
            // 让排队的 close()（singleShot(0)）与菜单收尾真正跑完，再同步落盘。
            for (int i = 0; i < 20 && isVisible(); ++i) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            }
            const bool closed = !isVisible();
            if (QFile f(QStringLiteral("Temp/ctxclick-report.txt"));
                f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream ts(&f);
                ts.setEncoding(QStringConverter::Utf8);
                ts << "id=" << id
                   << " found=" << (row.isValid() ? 1 : 0)
                   << " rowgeom=" << row.x() << ',' << row.y() << ','
                   << row.width() << ',' << row.height()
                   << " menuh=" << menuH
                   << " inmenu=" << (inMenu ? 1 : 0)
                   << " activeafterpress=" << (activeAfterPress ? 1 : 0)
                   << " closed=" << (closed ? 1 : 0)
                   << '\n';
            }
        });
    }
    // opendialog:<file> —— 「文件 → 打开」链路的验收探针。
    // 原生 Windows 对话框无法在无桌面交互的会话里脚本化，这里用同一个
    // QFileDialog 的非原生模式（选择器语义一致），确认后仍落回 onOpen 使用的
    // 同一个 openFileFitting()，只验证「选择器 → 打开 → 上屏」这段接线。
    else if (c.startsWith(QLatin1String("opendialog:"))) {
        const QString file = c.mid(11);
        QFileDialog dlg(this, tr("打开图片"));
        dlg.setOption(QFileDialog::DontUseNativeDialog, true);
        dlg.setFileMode(QFileDialog::ExistingFile);
        dlg.setNameFilter(DirectoryLoader::imageFilter());
        dlg.setDirectory(QFileInfo(file).absolutePath());
        dlg.selectFile(file);
        QTimer::singleShot(400, &dlg, [&dlg, file]() {
            dlg.selectFile(file);
            // accept() 是 protected slot：走元对象系统调用，等价于用户点「打开」
            QMetaObject::invokeMethod(&dlg, "accept", Qt::DirectConnection);
        });
        if (dlg.exec() == QDialog::Accepted && !dlg.selectedFiles().isEmpty()) {
            openFileFitting(dlg.selectedFiles().first());
        }
    }
    // openpicker|<outdir>|<testdir>|<testfile> —— 统一「打开」选择器取证
    // （2026-11-21 打开入口单）。用 | 分隔而非 :，Windows 路径本身带冒号。
    // 走 makeOpenPickerDialog（与 onOpen 同一个构造函数），量三件事：
    // ① 文件侧：accept 后 selectedFiles 命中测试文件，并抓一张选择器自渲染图；
    // ② 文件夹侧：点「打开文件夹」钮后 folderTarget 等于测试目录、对话框已关闭；
    // ③ 文案清单：确认钮/取消钮/自定义钮的实际文字，防「两个都叫打开」这类回归。
    else if (c.startsWith(QLatin1String("openpicker|"))) {
        const QStringList a = c.mid(11).split(QLatin1Char('|'));
        const QString outDir = a.value(0);
        const QString testDir = a.value(1);
        const QString testFile = a.value(2);
        if (outDir.isEmpty() || testDir.isEmpty() || testFile.isEmpty()) {
            return;
        }
        QDir().mkpath(outDir);
        auto wait = [](int ms) {
            QEventLoop loop;
            QTimer::singleShot(ms, &loop, &QEventLoop::quit);
            loop.exec();
        };
        const QFileInfo wantFile(testFile);
        const QFileInfo wantDir(testDir);

        QStringList log;
        // 分阶段落盘：探针中途若崩，stage 文件能指出停在哪一步（比「没日志」可判定）
        const auto stage = [outDir](const char *t) {
            QFile f(outDir + QStringLiteral("/open-picker-stage.txt"));
            if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
                f.write(t);
                f.write("\n");
            }
        };
        stage("begin");
        // —— ① 文件侧 ——
        QString fileFolderTarget;
        QFileDialog *fileDlg = makeOpenPickerDialog(&fileFolderTarget);
        stage("dialog-built");
        fileDlg->setDirectory(testDir);
        fileDlg->selectFile(testFile);
        fileDlg->show();
        stage("shown");
        wait(500);   // 等目录列表/按钮布局稳定再抓
        stage("waited");
        const QImage shot = fileDlg->grab().toImage();
        stage("grabbed");
        const QString shotPath = outDir + QStringLiteral("/open-picker-file.png");
        shot.save(shotPath);
        fileDlg->selectFile(testFile);
        // accept() 是 protected slot：走元对象系统调用，等价于用户点「打开」
        QMetaObject::invokeMethod(fileDlg, "accept", Qt::DirectConnection);
        stage("accepted");
        const QStringList sel = fileDlg->selectedFiles();
        const bool filePickOk = !sel.isEmpty()
                                && QFileInfo(sel.first()) == wantFile
                                && fileFolderTarget.isEmpty();
        // 文案清单：确认钮/取消钮/自定义钮的实际文字（防「两个都叫打开」回归）
        QStringList texts;
        for (QPushButton *b : fileDlg->findChildren<QPushButton *>()) {
            texts << QStringLiteral("%1[%2]").arg(b->text(), b->objectName());
        }
        log << QStringLiteral("dialogTitle=%1").arg(fileDlg->windowTitle());
        log << QStringLiteral("selectedFiles=%1")
                   .arg(sel.isEmpty() ? QStringLiteral("<empty>") : sel.first());
        log << QStringLiteral("filePick=%1")
                   .arg(filePickOk ? QStringLiteral("PASS") : QStringLiteral("FAIL"));
        log << QStringLiteral("screenshot=%1 size=%2x%3")
                   .arg(shotPath).arg(shot.width()).arg(shot.height());
        log << QStringLiteral("buttons=%1").arg(texts.join(QStringLiteral(", ")));
        fileDlg->deleteLater();
        stage("file-side-done");

        // —— ② 文件夹侧 ——
        stage("dir-side-begin");
        QString dirTarget;
        QFileDialog *dirDlg = makeOpenPickerDialog(&dirTarget);
        dirDlg->setDirectory(testDir);
        dirDlg->show();
        stage("dir-shown");
        wait(500);
        QPushButton *folderBtn = dirDlg->findChild<QPushButton *>(QStringLiteral("openFolderButton"));
        stage(folderBtn ? "dir-btn-found" : "dir-btn-missing");
        bool folderPickOk = false;
        if (folderBtn) {
            folderBtn->click();
            stage("dir-btn-clicked");
            folderPickOk = !dirTarget.isEmpty() && QFileInfo(dirTarget) == wantDir
                           && !dirDlg->isVisible();
        }
        log << QStringLiteral("folderButton=%1")
                   .arg(folderBtn ? QStringLiteral("found") : QStringLiteral("MISSING"));
        log << QStringLiteral("folderTarget=%1")
                   .arg(dirTarget.isEmpty() ? QStringLiteral("<empty>") : dirTarget);
        log << QStringLiteral("folderPick=%1")
                   .arg(folderPickOk ? QStringLiteral("PASS") : QStringLiteral("FAIL"));
        dirDlg->deleteLater();
        stage("dir-side-done");

        log << QStringLiteral("RESULT=%1")
                   .arg(filePickOk && folderPickOk ? QStringLiteral("PASS")
                                                   : QStringLiteral("FAIL"));
        QFile f(outDir + QStringLiteral("/open-picker-log.txt"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << log.join(QLatin1Char('\n')) << '\n';
        }
    }
    // hamgroupmenu|<outbase> —— 三横线菜单二级（嵌套）子菜单四角取证
    // （2026-11-21 子菜单修整单）。与 groupmenu 的区别：根菜单是顶栏三横线，
    // 二级菜单走 makeHamburgerMenu(nested=true) 的 rounded 分支；采样四角，
    // 四角颜色应与页面背景一致（真透明），而不是 #ffffff 方角或纯黑块。
    else if (c.startsWith(QLatin1String("hamgroupmenu|"))) {
        // 可选第三段：hamgroupmenu|<outbase>|keys —— 子菜单弹出后按键盘走两格再截屏
        // （键盘路径与鼠标路径共用同一 popup，四角判定同样成立）。
        const QStringList spec = c.mid(13).split(QLatin1Char('|'));
        const QString outBase = spec.value(0).trimmed();
        const bool withKeys = spec.value(1).trimmed() == QLatin1String("keys");
        if (outBase.isEmpty()) {
            return;
        }
        QDir().mkpath(QFileInfo(outBase).absolutePath());
        // 清理启动期可能弹出的模态提示（如本机缺 libheif 链时的解码提示框）：
        // 它盖在子菜单上会把四角采样量成弹窗底色，取证必须先清场。
        if (QWidget *modal = QApplication::activeModalWidget()) {
            modal->close();
        }
        QMenu *root = buildHamburgerMenu();
        QMenu *sub = findSubmenuDeep(root->actions(), [this](QMenu *m) {
            return m->actions().contains(actPrevFrame);
        });
        const QPoint base = mapToGlobal(QPoint(width() / 2 - 180, height() / 3));
        root->popup(base);
        if (sub) {
            QTimer::singleShot(350, sub, [sub, base, root]() {
                if (root->isVisible() && !sub->isVisible()) {
                    sub->popup(base + QPoint(root->width() - 8, -6));
                }
            });
        }
        if (withKeys && sub) {
            // 键盘：Down ×2 → 选中第二行，再 Up 回一格，证明键盘导航后仍可正常绘制
            QTimer::singleShot(700, sub, [sub]() {
                for (int i = 0; i < 2; ++i) {
                    QKeyEvent ev(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
                    QApplication::sendEvent(sub, &ev);
                }
            });
            QTimer::singleShot(950, sub, [sub]() {
                QKeyEvent ev(QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier);
                QApplication::sendEvent(sub, &ev);
            });
        }
        // 1.2s 后真实截屏：嵌套 popup 的自渲染 grab 与屏幕合成结果可能不同，
        // 四角透明/黑块只有真实屏抓才看得出来（沿用 groupmenu 的取证口径）。
        QTimer::singleShot(1200, this, [this, root, sub, outBase]() {
            QScreen *scr = sub ? QGuiApplication::screenAt(sub->geometry().center()) : nullptr;
            if (!scr) {
                scr = QGuiApplication::primaryScreen();
            }
            if (!scr) {
                return;
            }
            const QImage shot = scr->grabWindow(0).toImage();
            shot.save(outBase + QStringLiteral("-screen.png"));
            QFile f(outBase + QStringLiteral("-pixels.txt"));
            if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                return;
            }
            QTextStream ts(&f);
            ts << "grab=" << shot.width() << "x" << shot.height() << "\n";
            const QRect gr = root->geometry();
            ts << "rootRect=" << gr.x() << "," << gr.y() << " " << gr.width() << "x"
               << gr.height() << "\n";
            if (!sub || !sub->isVisible()) {
                ts << "subVisible=false\n";
                ts << "RESULT=FAIL(no submenu)\n";
                return;
            }
            const QRect gs = sub->geometry();
            ts << "subRect=" << gs.x() << "," << gs.y() << " " << gs.width() << "x"
               << gs.height() << "\n";
            // 截屏是物理像素图，菜单 geometry 是逻辑像素：按「物理宽/逻辑宽」换算
            // （Windows 显示缩放 100%/125%/150% 下 devicePixelRatio 拿不到真实比例）。
            const QRect sg = scr->geometry();
            const qreal sx = sg.width() > 0 ? qreal(shot.width()) / qreal(sg.width()) : 1.0;
            const qreal sy = sg.height() > 0 ? qreal(shot.height()) / qreal(sg.height()) : 1.0;
            auto px = [&shot, &sg, sx, sy](const QPoint &logical) {
                const QPoint p(qRound((logical.x() - sg.x()) * sx),
                               qRound((logical.y() - sg.y()) * sy));
                return shot.pixelColor(p);
            };
            ts << "screenLogical=" << sg.width() << "x" << sg.height() << " scale=" << sx
               << "x" << sy << "\n";
            // 四角：内缩 2px 采样（避开 1px 描边与抗锯齿过渡带）
            const QPoint pts[4] = {
                QPoint(gs.left() + 2, gs.top() + 2),
                QPoint(gs.right() - 2, gs.top() + 2),
                QPoint(gs.left() + 2, gs.bottom() - 2),
                QPoint(gs.right() - 2, gs.bottom() - 2),
            };
            const char *names[4] = { "cornerTL", "cornerTR", "cornerBL", "cornerBR" };
            for (int i = 0; i < 4; ++i) {
                ts << names[i] << '=' << px(pts[i]).name() << "\n";
            }
            ts << "subCenter=" << px(gs.center()).name() << "\n";
            // 页面背景参考点：空状态左下角一块纯背景区（避开居中文字/按钮与底岛）。
            // 探针在无图启动下跑（欢迎页），该点就是菜单圆角应该「露」出来的页面色。
            const QPoint pagePt = mapToGlobal(QPoint(40, height() - 40));
            const QColor page = px(pagePt);
            ts << "pageBg=" << page.name() << " at=" << pagePt.x() << "," << pagePt.y()
               << "\n";
            // 判定：四角 ≈ 页面背景（三通道差和 ≤18）= 真透明；
            // 纯白方角（#ffffff vs 页面 #f3f4f6 之类）差和约 12~18 之内也算通过，
            // 故另加一条硬判：四角不得为纯白 #ffffff 且不得为纯黑 #000000。
            bool ok = true;
            for (int i = 0; i < 4; ++i) {
                const QColor q = px(pts[i]);
                const int d = qAbs(q.red() - page.red()) + qAbs(q.green() - page.green())
                              + qAbs(q.blue() - page.blue());
                if (d > 18) {
                    ok = false;
                }
                if (q == QColor(Qt::white) || q == QColor(Qt::black)) {
                    ok = false;
                }
            }
            ts << "cornerVsPageMaxDelta=" << (ok ? QStringLiteral("<=18") : QStringLiteral(">18"))
               << "\n";
            ts << "RESULT=" << (ok ? QStringLiteral("PASS") : QStringLiteral("FAIL")) << "\n";
        });
    }
    // settingscombo:<page>:<index> —— 切页并展开第 index 个可见下拉。
    // 顶栏回归的验收点：下拉是「设置对话框」的 popup，不是 TopBar 自有菜单，
    // 展开期间主窗口顶栏必须保持隐藏。
    else if (c.startsWith(QLatin1String("settingscombo:"))) {
        const QStringList a = c.mid(14).split(QLatin1Char(':'));
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        // 与 settingspage / switchprobe 一致：未激活的对话框上 showPopup()，
        // 弹层会因父窗口非激活被 Qt 立即收起，探针读到 popup=0。
        dlg->raise();
        dlg->activateWindow();
        dlg->probeOpenCombo(a.value(0).toInt(), a.value(1).toInt());
    }
    // 视觉回归探针：打开设置并切到指定页（settingspage:<序号>，0=通用）。
    // 语言无关定位（P1-4）：页面导航项都是 checkable 的 #navItem，「关于 SoleView」
    // 按钮不 checkable，据此排除，与文案/语言无关；页用数字索引定位，ASCII 别名
    // 映射到固定索引，不再按中文子串（非简中下会失效）匹配。
    // 九页重组（2026-11-21）：旧的 assoc/context/bookmark/misc/language 别名保留，
    // 统一指到内容现在所在的页，避免既有脚本点错页。
    else if (c.startsWith(QLatin1String("settingspage:"))) {
        const QString key = c.mid(13).trimmed();
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        // 探针要能被 --screenshot-ui 截到：该模式在没有弹窗/模态框时按 activeWindow
        // 取图，而主窗口此刻已激活，非模态对话框不会自动抢焦点，会截成主窗口。
        dlg->raise();
        dlg->activateWindow();
        QTimer::singleShot(400, dlg, [dlg, key]() {
            QList<QPushButton *> navs;
            const auto btns = dlg->findChildren<QPushButton *>(QStringLiteral("navItem"));
            for (QPushButton *b : btns) {
                if (b->isCheckable()) {
                    navs.append(b);
                }
            }
            static const QHash<QString, int> kAliases = {
                { QStringLiteral("general"), 0 },    { QStringLiteral("browse"), 1 },
                { QStringLiteral("appearance"), 2 }, { QStringLiteral("image"), 3 },
                { QStringLiteral("keyboard"), 4 },   { QStringLiteral("mouse"), 5 },
                { QStringLiteral("rightclick"), 6 }, { QStringLiteral("windows"), 7 },
                { QStringLiteral("extensions"), 8 },
                // 旧别名 → 内容现在所在的页
                { QStringLiteral("assoc"), 7 },      { QStringLiteral("context"), 7 },
                { QStringLiteral("bookmark"), 1 },   { QStringLiteral("misc"), 0 },
                { QStringLiteral("language"), 0 },
            };
            bool numeric = false;
            const int n = key.toInt(&numeric);
            const int index = numeric ? n : kAliases.value(key, -1);
            if (index >= 0 && index < navs.size()) {
                navs.at(index)->click();
            }
        });
    }
    // switchprobe:<outdir>[:<W>x<H>] —— 开关统一规格验收（2026-11-22）：逐页几何落盘、
    // 点开关 / 整行点击 / 空格 / 父关子灰自检、焦点环与两页整窗截图。
    else if (c.startsWith(QLatin1String("switchprobe:"))) {
        const QStringList a = c.mid(12).split(u':');
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->raise();
        dlg->activateWindow();
        int w = 0;
        int h = 0;
        if (a.size() > 1) {
            const QStringList sz = a.value(1).split(u'x');
            w = sz.value(0).toInt();
            h = sz.value(1).toInt();
        }
        dlg->probeSwitchAcceptance(a.value(0), w, h);
    }
    // settingsgeo:<page>:<W>x<H> —— 最小窗口验收：把设置窗摆到指定尺寸再切页。
    else if (c.startsWith(QLatin1String("settingsgeo:"))) {
        const QStringList a = c.mid(12).split(u':');
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->raise();
        dlg->activateWindow();
        const QStringList sz = a.value(1).split(u'x');
        const int page = a.value(0).toInt();
        dlg->probePageAtSize(page, sz.value(0).toInt(), sz.value(1).toInt(),
                             a.value(2) == QLatin1String("bottom"),
                             a.value(3) == QLatin1String("fold"));
    }
    // menudump —— 把三横菜单的完整信息架构（含二级菜单、快捷键、勾选/可用态）
    // 追加到 Temp/v2-menu.txt，供逐项核对；不弹菜单、不点任何业务槽。
    else if (c == QLatin1String("menudump")) {
        QFile f(QStringLiteral("Temp/v2-menu.txt"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            std::function<void(QMenu *, int)> dump = [&](QMenu *menu, int depth) {
                for (QAction *a : menu->actions()) {
                    const QString pad(depth * 2, QLatin1Char(' '));
                    if (a->isSeparator()) {
                        ts << pad << "----\n";
                        continue;
                    }
                    ts << pad << (a->isChecked() ? "[x] " : "[ ] ") << a->text();
                    if (!a->shortcut().isEmpty()) {
                        ts << "  <" << a->shortcut().toString(QKeySequence::NativeText) << '>';
                    }
                    if (!a->isEnabled()) {
                        ts << "  (disabled)";
                    }
                    if (a->isCheckable()) {
                        ts << "  (checkable)";
                    }
                    ts << '\n';
                    if (a->menu()) {
                        dump(a->menu(), depth + 1);
                    }
                }
            };
            QMenu *menu = buildHamburgerMenu();
            dump(menu, 0);
            menu->deleteLater();
        }
    }
    // scheme:light|dark —— 仅验收用：覆盖应用级 colorScheme，模拟 Windows 深浅色
    // 变化（不动系统设置，不污染用户桌面）。配合 theme=system 验证「跟随系统」：
    // 主题应即时切换、设置页禁用开关应同步刷新，且取消后回到快照值。
    else if (c.startsWith(QLatin1String("scheme:"))) {
        const QString v = c.mid(7).trimmed();
        if (v == QLatin1String("light"))
            QGuiApplication::styleHints()->setColorScheme(Qt::ColorScheme::Light);
        else if (v == QLatin1String("dark"))
            QGuiApplication::styleHints()->setColorScheme(Qt::ColorScheme::Dark);
    }
    // —— 临时几何探针（M-05 返工取证）：打开设置→键盘页，dump 关键部件几何 ——
    // 取证用，M-05 交付前删除。输出追加到 Temp/keyboard-layout-20261105/geom.txt，
    // 每行带 dpr 与窗口尺寸，便于 100%/125% 两档对比。
    else if (c == QLatin1String("keygeom")) {
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        QTimer::singleShot(1500, dlg, [dlg]() {
            // 语言无关：键盘页固定为第 5 个 checkable 导航项（原按「键盘」文案定位）。
            const auto btns = dlg->findChildren<QPushButton *>(QStringLiteral("navItem"));
            QList<QPushButton *> navs;
            for (QPushButton *b : btns) {
                if (b->isCheckable()) {
                    navs.append(b);
                }
            }
            constexpr int kKeyboardPage = 5;
            if (kKeyboardPage < navs.size()) {
                navs.at(kKeyboardPage)->click();
            }
            QTimer::singleShot(900, dlg, [dlg]() {
                QFile f(QStringLiteral("Temp/keyboard-layout-20261105/geom.txt"));
                if (!f.open(QIODevice::Append | QIODevice::Text)) {
                    return;
                }
                QTextStream ts(&f);
                auto fmt = [](QWidget *w) {
                    if (!w) return QStringLiteral("null");
                    const QRect r = w->geometry();
                    return QStringLiteral("x=%1 y=%2 %3x%4 (bottom=%5)")
                        .arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height())
                        .arg(r.y() + r.height());
                };
                auto *rowsArea = dlg->findChild<QScrollArea *>(QStringLiteral("keyRowsArea"));
                auto *rowsBox = dlg->findChild<QWidget *>(QStringLiteral("keyRowsBox"));
                auto *table = dlg->findChild<QWidget *>(QStringLiteral("keyTable"));
                auto *head = dlg->findChild<QWidget *>(QStringLiteral("keyHead"));
                auto *hint = dlg->findChild<QLabel *>(QStringLiteral("pageHint"));
                ts << "=== dpr=" << dlg->devicePixelRatioF()
                   << " dlgClient=" << dlg->width() << 'x' << dlg->height()
                   << " dlgFrame=" << fmt(dlg) << "\n";
                // 外层滚动区（内容区共用）：从 rowsArea 往上找最近的 QScrollArea
                QWidget *w = rowsArea ? rowsArea->parentWidget() : nullptr;
                QScrollArea *outer = nullptr;
                while (w) {
                    if (auto *sa = qobject_cast<QScrollArea *>(w)) {
                        if (sa != rowsArea) { outer = sa; break; }
                    }
                    w = w->parentWidget();
                }
                ts << "outerViewport=" << (outer ? fmt(outer->viewport()) : QStringLiteral("null"))
                   << "\n";
                ts << "hint=" << fmt(hint) << " head=" << fmt(head)
                   << " table=" << fmt(table) << "\n";
                ts << "rowsArea=" << fmt(rowsArea)
                   << " maxH=" << (rowsArea ? rowsArea->maximumHeight() : -1)
                   << " sizeHintH=" << (rowsArea ? rowsArea->sizeHint().height() : -1)
                   << " minH=" << (rowsArea ? rowsArea->minimumHeight() : -1)
                   << "\n";
                if (rowsArea) {
                    ts << "rowsAreaViewport=" << fmt(rowsArea->viewport())
                       << " vbarVisible=" << (rowsArea->verticalScrollBar()->isVisible() ? 1 : 0)
                       << " vbarValue=" << rowsArea->verticalScrollBar()->value()
                       << " vbarMax=" << rowsArea->verticalScrollBar()->maximum() << "\n";
                }
                ts << "rowsBox=" << fmt(rowsBox)
                   << " sizeHint=" << (rowsBox ? rowsBox->sizeHint().height() : -1) << "\n";
                if (rowsBox && rowsBox->layout()) {
                    if (auto *boxLay = qobject_cast<QVBoxLayout *>(rowsBox->layout())) {
                        ts << "rowsBoxLay: count=" << boxLay->count()
                           << " margins=" << boxLay->contentsMargins().left() << ','
                           << boxLay->contentsMargins().top() << ','
                           << boxLay->contentsMargins().right() << ','
                           << boxLay->contentsMargins().bottom()
                           << " spacing=" << boxLay->spacing() << "\n";
                    }
                    // 首行与末行几何：判断行组是否被推离顶部
                    for (int i : {0, 1}) {
                        if (auto *iw = rowsBox->layout()->itemAt(i)
                                           ? rowsBox->layout()->itemAt(i)->widget()
                                           : nullptr) {
                            ts << "  first[" << i << "] " << fmt(iw) << "\n";
                        }
                    }
                    // 最后两行（末行 + 末条分隔线）的几何：留白 = rowsArea 可视底 − 末行底
                    const int n = rowsBox->layout()->count();
                    for (int i = qMax(0, n - 2); i < n; ++i) {
                        if (auto *iw = rowsBox->layout()->itemAt(i)->widget()) {
                            ts << "  item[" << i << "] " << fmt(iw) << "\n";
                        }
                    }
                    const int lastRowBottom = [&]() {
                        for (int i = n - 1; i >= 0; --i) {
                            if (auto *iw = rowsBox->layout()->itemAt(i)->widget()) {
                                if (iw->height() > 4) {   // 分隔线高 1，行高 32
                                    return iw->geometry().y() + iw->geometry().height();
                                }
                            }
                        }
                        return -1;
                    }();
                    const int visBottom = rowsArea ? rowsArea->viewport()->height() : -1;
                    ts << "lastRowBottomInBox=" << lastRowBottom
                       << " viewportBottom=" << visBottom
                       << " gap=" << (visBottom - lastRowBottom) << "\n";
                }
                ts << "\n";
                f.close();

                // 第二次 dump：缩小窗口到 600 高，测整行吸附 + 滚到底留白
                dlg->resize(dlg->width(), 600);
                QTimer::singleShot(800, dlg, [dlg]() {
                    auto *ra = dlg->findChild<QScrollArea *>(QStringLiteral("keyRowsArea"));
                    auto *rb = dlg->findChild<QWidget *>(QStringLiteral("keyRowsBox"));
                    // 先滚到底
                    if (ra) ra->verticalScrollBar()->setValue(ra->verticalScrollBar()->maximum());
                    QTimer::singleShot(300, dlg, [dlg, ra, rb]() {
                        QFile f2(QStringLiteral("Temp/keyboard-layout-20261105/geom.txt"));
                        if (!f2.open(QIODevice::Append | QIODevice::Text)) return;
                        QTextStream ts2(&f2);
                        ts2 << "=== after resize to 600h (scrolled to bottom) ===\n";
                        ts2 << "dlgClient=" << dlg->width() << 'x' << dlg->height() << "\n";
                        ts2 << "rowsAreaH=" << (ra ? ra->height() : -1)
                            << " maxH=" << (ra ? ra->maximumHeight() : -1)
                            << " sizeHintH=" << (ra ? ra->sizeHint().height() : -1) << "\n";
                        if (ra) {
                            ts2 << "viewportH=" << ra->viewport()->height()
                                << " vbarVisible=" << (ra->verticalScrollBar()->isVisible() ? 1 : 0)
                                << " vbarMax=" << ra->verticalScrollBar()->maximum() << "\n";
                        }
                        if (rb && rb->layout() && ra) {
                            const int n = rb->layout()->count();
                            int lastRowBottom = -1;
                            for (int i = n - 1; i >= 0; --i) {
                                if (auto *iw = rb->layout()->itemAt(i)->widget()) {
                                    if (iw->height() > 4) { lastRowBottom = iw->geometry().y() + iw->height(); break; }
                                }
                            }
                            // 滚到底后，可视底 = viewportH + vbarValue，但末行在 box 坐标系
                            // 实际留白 = viewportH - (lastRowBottom - vbarValue)
                            const int vbarVal = ra->verticalScrollBar()->value();
                            const int gap = ra->viewport()->height() - (lastRowBottom - vbarVal);
                            ts2 << "lastRowBottomInBox=" << lastRowBottom
                                << " vbarVal=" << vbarVal
                                << " gapAtBottom=" << gap << "\n";
                        }
                        ts2 << "\n";
                    });
                });
            });
        });
    }
    // —— 键盘自定义验收探针（批次 D1，截图 + config 取证用）——
    else if (c == QLatin1String("keyconflict")) {
        // 把「删除」行热键改成 Ctrl+P（撞固定动作「打印」）走真实保存链路：
        // 应弹占用提示、冲突行高亮、config 不落盘。证据截图落 Temp/keys-conflict-*.png。
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        QTimer::singleShot(400, dlg, [dlg]() { dlg->probeKeyConflict(); });
    }
    else if (c == QLatin1String("keyreset")) {
        // footer「恢复默认」全链路（确认框自动答「是」）→ 14 项回出厂键位；
        // 之后 report 的 keys= 字段应回到出厂值。
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        connect(dlg, &QObject::destroyed, this, [this]() { applyShortcutConfig(); });
        QTimer::singleShot(400, dlg, [dlg]() { dlg->probeResetDefaults(); });
    }
    else if (c == QLatin1String("convert")) {
        auto *dlg = new BatchConvertDialog(m_dir->files(), this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        // 非模态：--screenshot-ui 在没有模态框时按 activeWindow 取图，主窗口已激活，
        // 不主动抢焦点就会截成主窗口而不是本对话框。
        dlg->raise();
        dlg->activateWindow();
    }
    // —— 二级界面第 4 批（弹窗）验收探针，2026-11-22 ——
    // gammadlg：走真实入口 onGamma()（模态 exec），--screenshot-ui 截 activeModalWidget。
    // 需要先有一张图（--smoke 首图就绪后才派发命令，天然满足）。
    else if (c == QLatin1String("gammadlg")) {
        onGamma();
    }
    // bookmarksdlg：走真实入口 onEditBookmarks()（F3 同一槽，模态 exec）。
    // 列表要有内容才看得出行样式，先攒书签：--smoke fav,next,fav,bookmarksdlg
    else if (c == QLatin1String("bookmarksdlg")) {
        onEditBookmarks();
    }
    // saveprompt[:out]：设置窗造一条待保存草稿后走真实 reject() 链路弹
    // 「保存更改？」三选一；按钮顺序/默认/焦点由 SettingsDialog 探针落盘。
    else if (c.startsWith(QLatin1String("saveprompt"))) {
        QString out = QStringLiteral("Temp/saveprompt.txt");
        if (c.startsWith(QLatin1String("saveprompt:")))
            out = c.mid(11).trimmed();
        auto *dlg = new SettingsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->raise();
        dlg->activateWindow();
        QTimer::singleShot(700, dlg, [dlg, out]() { dlg->probeSavePrompt(out); });
    }
    // 验收探针：模拟 Tab 开关信息面板（走 actToggleMeta toggled 同一链路），
    // 用于对比「smoke info 直开」与「Tab 切换」两条路径下面板几何差异
    else if (c == QLatin1String("tabtoggle")) {
        if (actToggleMeta) {
            actToggleMeta->setChecked(!actToggleMeta->isChecked());
        }
    }
    else if (c == QLatin1String("tabname")) {
        // 冒烟：合成 Shift+TAB（与真实按键同一条 keyPressEvent 链路）
        QKeyEvent ev(QEvent::KeyPress, Qt::Key_Backtab, Qt::ShiftModifier);
        QApplication::sendEvent(this, &ev);
    }
    else if (c.startsWith(QLatin1String("clickb:"))) {
        // 冒烟：向画布投递真实鼠标按下/松开（走 ImageCanvas 的映射判定），
        // 用法 clickb:left|right|x|y:<x>:<y>（画布视口坐标）
        const QStringList parts = c.split(QLatin1Char(':'));
        const QString which = parts.value(1);
        const Qt::MouseButton btn = (which == QLatin1String("left")) ? Qt::LeftButton
                                   : (which == QLatin1String("right")) ? Qt::RightButton
                                   : (which == QLatin1String("x")) ? Qt::XButton1
                                                                   : Qt::XButton2;
        const QPoint pos(parts.value(2).toInt(), parts.value(3).toInt());
        if (m_canvas) {
            QMouseEvent pr(QEvent::MouseButtonPress, pos,
                           m_canvas->viewport()->mapToGlobal(pos), btn, btn, Qt::NoModifier);
            QMouseEvent rl(QEvent::MouseButtonRelease, pos,
                           m_canvas->viewport()->mapToGlobal(pos), btn, Qt::NoButton,
                           Qt::NoModifier);
            QApplication::sendEvent(m_canvas->viewport(), &pr);
            QApplication::sendEvent(m_canvas->viewport(), &rl);
        }
    }
    else if (c.startsWith(QLatin1String("dblclickb:"))) {
        // 冒烟：投递 Qt 真实的双击事件序列（四步缺一不可，否则
        // mouseDoubleClickEvent 永不触发，双击最大化就没法自动验）。
        // 用法 dblclickb:left:<x>:<y>（画布视口坐标）。
        const QStringList parts = c.split(QLatin1Char(':'));
        const QString which = parts.value(1);
        const Qt::MouseButton btn = (which == QLatin1String("left")) ? Qt::LeftButton
                                   : (which == QLatin1String("right")) ? Qt::RightButton
                                                                      : Qt::XButton1;
        const QPoint pos(parts.value(2).toInt(), parts.value(3).toInt());
        if (m_canvas) {
            const QPoint global = m_canvas->viewport()->mapToGlobal(pos);
            QMouseEvent pr(QEvent::MouseButtonPress, pos, global, btn, btn, Qt::NoModifier);
            QMouseEvent rl1(QEvent::MouseButtonRelease, pos, global, btn, Qt::NoButton,
                            Qt::NoModifier);
            QMouseEvent dbl(QEvent::MouseButtonDblClick, pos, global, btn, btn, Qt::NoModifier);
            QMouseEvent rl2(QEvent::MouseButtonRelease, pos, global, btn, Qt::NoButton,
                            Qt::NoModifier);
            QApplication::sendEvent(m_canvas->viewport(), &pr);
            QApplication::sendEvent(m_canvas->viewport(), &rl1);
            QApplication::sendEvent(m_canvas->viewport(), &dbl);
            QApplication::sendEvent(m_canvas->viewport(), &rl2);
        }
    }
    else if (c.startsWith(QLatin1String("dragb:"))) {
        // 冒烟：投递 press → 若干 move → release，位移超过 isClick 的 3px 阈值，
        // 用来验「中央拖动不翻页、不最大化」。用法 dragb:left:<x1>:<y1>:<x2>:<y2>
        const QStringList parts = c.split(QLatin1Char(':'));
        const QString which = parts.value(1);
        const Qt::MouseButton btn = (which == QLatin1String("left")) ? Qt::LeftButton
                                   : (which == QLatin1String("right")) ? Qt::RightButton
                                                                      : Qt::XButton1;
        const QPoint from(parts.value(2).toInt(), parts.value(3).toInt());
        const QPoint to(parts.value(4).toInt(), parts.value(5).toInt());
        if (m_canvas) {
            QWidget *vp = m_canvas->viewport();
            QMouseEvent pr(QEvent::MouseButtonPress, from, vp->mapToGlobal(from), btn, btn,
                           Qt::NoModifier);
            QApplication::sendEvent(vp, &pr);
            // 分 5 步移动，模拟真实拖拽轨迹（一步跳过去可能被当成无位移）
            for (int s = 1; s <= 5; ++s) {
                const QPoint mid(from.x() + (to.x() - from.x()) * s / 5,
                                 from.y() + (to.y() - from.y()) * s / 5);
                QMouseEvent mv(QEvent::MouseMove, mid, vp->mapToGlobal(mid), Qt::NoButton,
                               btn, Qt::NoModifier);
                QApplication::sendEvent(vp, &mv);
            }
            QMouseEvent rl(QEvent::MouseButtonRelease, to, vp->mapToGlobal(to), btn, Qt::NoButton,
                           Qt::NoModifier);
            QApplication::sendEvent(vp, &rl);
        }
    }
    else if (c == QLatin1String("filter")) {
        // 冒烟：把打开对话框的过滤器串写出来，用于核对「所有图片」是否在首项、
        // 以及 PSD/RAW/常规图扩展名是否都在首项里。对话框本身不打开。
        if (QFile f(QStringLiteral("Temp/filter-report.txt")); f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            const QStringList all = DirectoryLoader::imageFilter().split(QStringLiteral(";;"));
            QTextStream ts(&f);
            ts.setEncoding(QStringConverter::Utf8);
            ts << "count=" << all.size() << "\n";
            for (int i = 0; i < all.size(); ++i) {
                ts << "[" << i << "] " << all.at(i) << "\n";
            }
        }
    }
    else if (c == QLatin1String("info")) {
        // 直开信息 HUD：走 actToggleMeta 真实链路（动效/几何/菜单勾选同 Tab 开）
        if (actToggleMeta && !actToggleMeta->isChecked()) {
            actToggleMeta->setChecked(true);
        }
    }
    else if (c == QLatin1String("noop")) {
        // 冒烟定时序列的占位命令（用于把两条 previewstate 拉开）。
    }
    else if (c == QLatin1String("previewstate")) {
        // 定向回归探针：只读状态，不改图、不写源。字段供 CTest 断言。
        QDir().mkpath(QStringLiteral("Temp"));
        QFile f(QStringLiteral("Temp/preview-state.txt"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
            QTextStream ts(&f);
            const bool pending = !m_tilePreviewPath.isEmpty()
                                 && m_tilePreviewPath == m_currentPath;
            const bool previewOnly = !m_previewOnlyPath.isEmpty()
                                     && m_previewOnlyPath == m_currentPath;
            ts << "pending=" << (pending ? 1 : 0)
               << " previewOnly=" << (previewOnly ? 1 : 0)
               << " tile=" << (m_displayedPyramid ? 1 : 0)
               << " guarded=" << (previewPixelsPending() ? 1 : 0)
               << " zoommode=" << m_zoomMode
               << " zoom=" << QString::number(m_canvas ? m_canvas->effectiveZoom() : -1.0,
                                              'f', 3)
               << " srcw=" << m_sourceImage.width()
               << " srch=" << m_sourceImage.height()
               << " curw=" << m_currentImage.width()
               << " curh=" << m_currentImage.height()
               << " lastw=" << m_lastShownPixelSize.width()
               << " lasth=" << m_lastShownPixelSize.height()
               << " srcsize=" << m_previewSourceSize.width()
               << "x" << m_previewSourceSize.height()
               << " netrot=" << m_netRotation
               << " file=" << QFileInfo(m_currentPath).fileName()
               << " l0tile=";
            if (m_pyramid && m_displayedPyramid) {
                const QImage l0 = m_pyramid->cachedTile(0, 0, 0);
                ts << (l0.isNull() ? QStringLiteral("0")
                                   : QStringLiteral("%1x%2").arg(l0.width()).arg(l0.height()));
            } else {
                ts << QStringLiteral("0");
            }
            ts << "\n";
            f.close();
        }
    }
    // 验收探针：切换信息 HUD 可见性（= Tab 真实链路：showHud/dismiss+菜单同步），
    // 验证折叠态跨翻图/重开保持
    else if (c == QLatin1String("infotoggle")) {
        if (actToggleMeta) {
            actToggleMeta->setChecked(!actToggleMeta->isChecked());
        }
    }
    // #67 验真探针：切到性能页 / 点真实按钮 / 写当前读数（只走产品同一条链路）。
    else if (c.startsWith(QLatin1String("hudpage:"))) {
        if (m_metadata) {
            m_metadata->setPage(c.endsWith(QLatin1String("perf")) ? 1 : 0);
        }
    }
    else if (c.startsWith(QLatin1String("hudsegclick:"))) {
        if (m_metadata) {
            m_metadata->clickSegment(c.mid(12).toInt());
        }
    }
    else if (c == QLatin1String("perfclear")) {
        if (m_metadata && m_metadata->m_perfClearBtn) {
            m_metadata->m_perfClearBtn->click();
        }
    }
    else if (c == QLatin1String("perfretest")) {
        if (m_metadata && m_metadata->m_perfRetestBtn) {
            m_metadata->m_perfRetestBtn->setEnabled(true);
            m_metadata->m_perfRetestBtn->click();
        }
    }
    else if (c == QLatin1String("perftoggle")) {
        if (m_metadata && m_metadata->m_perfSwitch) {
            m_metadata->m_perfSwitch->click();
        }
    }
    else if (c.startsWith(QLatin1String("perfreport"))) {
        QString out = QStringLiteral("Temp/perf-report.txt");
        if (c.startsWith(QLatin1String("perfreport:"))) {
            out = c.mid(11).trimmed();
        }
        if (m_metadata) {
            QFile f(out);
            if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream ts(&f);
                ts << m_metadata->perfProbeText();
            }
        }
    }
    // 验收探针：合成 Esc 键（与真实按键同一条 keyPressEvent 链路），
    // 验证「HUD 可见时第一次 Esc 只关 HUD」的优先级
    else if (c == QLatin1String("esc")) {
        QKeyEvent ev(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(this, &ev);
    }
    // 验收探针：模拟应用失活（走 onActivationChanged 真实处理函数），
    // 验证失活后信息 HUD 与菜单勾选保持可见
    else if (c == QLatin1String("deactivate")) {
        onActivationChanged(false);
    }
    // #50 验收探针：关闭删除确认后按间隔连续触发 onDeleteFile（后台异步，
    // 每次由 m_deletePending 防重入）。仅 --smoke 可达，不写产品配置以外的状态。
    else if (c.startsWith(QLatin1String("delburst:"))) {
        const QStringList a = c.mid(9).split(QLatin1Char(':'));
        const int n = qBound(1, a.value(0).toInt(), 100);
        const int gap = qBound(100, a.value(1).toInt(), 10000);
        Config::instance().settings().setValue(QStringLiteral("config/delete_confirm"), false);
        Config::instance().settings().sync();
        auto *timer = new QTimer(this);
        auto *count = new int(0);
        connect(timer, &QTimer::timeout, this, [this, timer, count, n]() {
            if (*count >= n) {
                timer->stop();
                timer->deleteLater();
                delete count;
                return;
            }
            ++(*count);
            onDeleteFile();
        });
        timer->start(gap);
    }
    // #50：同一事件循环内连按两次 Delete，验证第二次被 pending 挡下。
    else if (c == QLatin1String("deldouble")) {
        Config::instance().settings().setValue(QStringLiteral("config/delete_confirm"), false);
        Config::instance().settings().sync();
        onDeleteFile();
        onDeleteFile();
    }
    // #50：落盘删除在飞状态与当前目录剩余张数（只读）。
    else if (c.startsWith(QLatin1String("delstate:"))) {
        const QString out = c.mid(9).trimmed();
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << "deletePending=" << (m_deletePending.active() ? 1 : 0)
               << " path=" << m_currentPath
               << " dirCount=" << (m_dir ? m_dir->count() : -1)
               << '\n';
        }
    }
    // #50：给当前模态对话框合成回答（no=Esc 取默认 No，yes=方向键+回车）。
    else if (c.startsWith(QLatin1String("dlganswer:"))) {
        const QStringList parts = c.mid(10).split(QLatin1Char(':'));
        const QString ans = parts.value(0);
        const int delay = qBound(100, parts.value(1).toInt(), 20000);
        QTimer::singleShot(delay, this, [ans]() {
            QWidget *dlg = QApplication::activeModalWidget();
            if (!dlg) {
                return;
            }
            // 直接点对应的 QMessageBox 按钮，避免 Windows 下焦点/键位差异。
            if (auto *mb = qobject_cast<QMessageBox *>(dlg)) {
                QAbstractButton *btn = mb->button(ans == QLatin1String("yes")
                                                      ? QMessageBox::Yes : QMessageBox::No);
                if (btn) {
                    btn->click();
                    return;
                }
            }
            QKeyEvent key(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
            QApplication::sendEvent(dlg, &key);
        });
    }
    // #50 P1 验收探针：确认框显示 A → 嵌套事件循环内由真幻灯片定时器翻到 B →
    // 按 Yes/No/关闭。仅驱动真实入口（onDeleteFile / m_slideshowTimer /
    // onSlideshowTick），测试期间不真删由 AsyncTrash 的 dry-run env 硬拦截。
    // 语法：delrace:<yes|no|close|double>:<stepMs>:<answerMs>:<prefix>
    //   prefix 为相对当前目录的文件前缀（不含盘符冒号，避免和 : 分隔冲突）。
    else if (c.startsWith(QLatin1String("delrace:"))) {
        const QStringList a = c.mid(8).split(QLatin1Char(':'));
        const QString mode = a.value(0);
        const int stepMs = qBound(50, a.value(1).toInt(), 10000);
        const int answerMs = qBound(stepMs + 50, a.value(2).toInt(), 20000);
        const QString prefix = a.value(3).trimmed();
        auto writeFile = [](const QString &path, const QString &text) {
            QFile f(path);
            if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                f.write(text.toUtf8());
            }
        };
        // 硬护栏：没有 dry-run/模拟 env 就拒绝运行，保证该探针任何情况下都不会
        // 走到真实 QFile::moveToTrash（即使外部忘了设置测试 env）。
        const bool dryRunArmed = qgetenv("SOLEVIEW_TRASH_DRYRUN") == "1"
                                 || qgetenv("SOLEVIEW_TRASH_TEST_FAIL") == "1"
                                 || qgetenv("SOLEVIEW_TRASH_TEST_OK") == "1";
        if (!dryRunArmed) {
            writeFile(prefix + QStringLiteral(".refused.txt"),
                      QStringLiteral("refused: dry-run env not set\n"));
            return;
        }
        Config::instance().settings().setValue(QStringLiteral("config/delete_confirm"), true);
        Config::instance().settings().sync();
        if (mode == QLatin1String("double")) {
            // 确认期间从嵌套循环再触发一次 Delete：应被弹窗前占位的 pending 挡下。
            QTimer::singleShot(stepMs, this, [this]() { onDeleteFile(); });
        } else {
            // 真幻灯片定时器：短间隔启动，tick 走 onSlideshowTick → onNext。
            m_slideshowTimer->setInterval(stepMs);
            setSlideshow(true);
        }
        QTimer::singleShot(answerMs, this, [this, mode, prefix, writeFile]() {
            setSlideshow(false);
            QWidget *dlg = QApplication::activeModalWidget();
            QString text;
            if (auto *mb = qobject_cast<QMessageBox *>(dlg)) {
                text = mb->text();
            }
            // 落盘确认框文案与「答话时刻」的当前路径，证明框里是 A、循环里已翻到 B。
            writeFile(prefix + QStringLiteral(".dialog.txt"),
                      QStringLiteral("modal=%1\ntext=%2\npath=%3\n")
                          .arg(dlg ? 1 : 0)
                          .arg(text, m_currentPath));
            if (!dlg) {
                return;
            }
            if (mode == QLatin1String("no")) {
                if (auto *mb = qobject_cast<QMessageBox *>(dlg)) {
                    if (QAbstractButton *btn = mb->button(QMessageBox::No)) {
                        btn->click();
                        return;
                    }
                }
                QKeyEvent key(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                QApplication::sendEvent(dlg, &key);
            } else if (mode == QLatin1String("close")) {
                dlg->close();
            } else {   // yes / double
                if (auto *mb = qobject_cast<QMessageBox *>(dlg)) {
                    if (QAbstractButton *btn = mb->button(QMessageBox::Yes)) {
                        btn->click();
                        return;
                    }
                }
            }
        });
        onDeleteFile();   // 阻塞在模态嵌套循环；上面的 singleShot 在循环内执行
        // 删除完成回调（dry-run 下立即返回）后的状态，用于确认 B 视图未被覆盖。
        QTimer::singleShot(1200, this, [this, prefix, writeFile]() {
            writeFile(prefix + QStringLiteral(".after.txt"),
                      QStringLiteral("pending=%1\npath=%2\ndisplayed=%3\ndirCount=%4\n")
                          .arg(m_deletePending.active() ? 1 : 0)
                          .arg(m_currentPath, m_displayedPath)
                          .arg(m_dir ? m_dir->count() : -1));
        });
    }

    // #68 验收探针：关闭当前可见设置窗（含 --smoke settings 创建的未登记实例），
    // 便于随后 settingshudcheck 观察 HUD 是否保留。仅 --smoke 路径可达。
    else if (c == QLatin1String("settingsclose")) {
        SettingsDialog *dlg = qobject_cast<SettingsDialog *>(m_settingsDlg.data());
        if (!dlg || !dlg->isVisible()) {
            const QWidgetList tops = QApplication::topLevelWidgets();
            for (QWidget *top : tops) {
                if (auto *candidate = qobject_cast<SettingsDialog *>(top)) {
                    if (candidate->isVisible()) {
                        dlg = candidate;
                        break;
                    }
                }
            }
        }
        if (dlg) {
            dlg->close();
        }
    }
    // #68 验收探针：在设置窗激活后调用真实 onActivationChanged(false)，
    // 落盘「是否识别为应用内顶层窗 + HUD/菜单勾选态」。只读观察，不改产品行为。
    else if (c.startsWith(QLatin1String("settingshudcheck"))) {
        const QString prefix = QStringLiteral("settingshudcheck:");
        const QString out = c.startsWith(prefix) ? c.mid(prefix.size()).trimmed()
                                                 : QStringLiteral("Temp/settings-hud-probe.txt");
        const bool inApp = appInternalWindowActive();
        // 只在设置窗确实激活时合成一次 ActivationChange(false)；关闭设置后
        // 主窗是真的 active，强行合成会人为制造失活（探针自身污染验收）。
        if (inApp) {
            onActivationChanged(false);
        }
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            QWidget *aw = QApplication::activeWindow();
            ts << "inAppTopLevel=" << (inApp ? 1 : 0)
               << " hud=" << (m_metadata && m_metadata->isVisible()
                              && !m_metadata->isClosing() ? 1 : 0)
               << " menuhud=" << (actToggleMeta && actToggleMeta->isChecked() ? 1 : 0)
               << " activeWindow=" << (aw ? QString::fromLatin1(aw->metaObject()->className())
                                          : QStringLiteral("null"))
               << " settingsVisible=" << (m_settingsDlg && m_settingsDlg->isVisible() ? 1 : 0)
               << " popup=" << (QApplication::activePopupWidget() ? 1 : 0)
               << " hudpage=" << (m_metadata ? m_metadata->page() : -1)
               << " sampling=" << (m_metadata && m_metadata->perfSampling() ? 1 : 0)
               << '\n';
        }
    }
    // 验收探针：真实 Tab 语义（PSD→图层面板路由 / 普通图→HUD 开关）
    else if (c == QLatin1String("tab")) {
        onTabPressed();
    }
    // 验收探针：点击 HUD「复制参数」按钮（与鼠标点击同一 clicked 链路），
    // 配合退出后读系统剪贴板验证真实复制内容
    else if (c == QLatin1String("hudcopy")) {
        if (m_metadata && m_metadata->m_copyBtn) {
            m_metadata->m_copyBtn->click();
        }
    }
    // 验收探针：把 HUD 键值全文（与「复制参数」同源，含数据行）写盘。
    // 打印尺寸这类数值行用它核对，比截图读数可靠。
    else if (c.startsWith(QLatin1String("hudtext"))) {
        QString out = QStringLiteral("Temp/hud-text.txt");
        if (c.startsWith(QLatin1String("hudtext:"))) {
            out = c.mid(8).trimmed();
        }
        if (m_metadata) {
            QFile f(out);
            if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream ts(&f);
                ts << m_metadata->copyText() << "\n";
            }
        }
    }
    // 验收探针：铬件字体取证（#57）。写当前界面语言、族栈、主字体，以及
    // 「具」「信」两个字最终由哪个字体出形（QTextLayout 的字形 rund 的 rawFont，
    // 这是唯一能证明「拿的是简中还是日文字形来源」的口径，截图看不出族名）。
    else if (c.startsWith(QLatin1String("fontprobe"))) {
        QString out = QStringLiteral("Temp/font-report.txt");
        if (c.startsWith(QLatin1String("fontprobe:"))) {
            out = c.mid(10).trimmed();
        }
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            const QString lang = LangRuntime::Manager::instance().effectiveCode();
            const QFont chrome = UiFont::font(12, QFont::Normal, lang);
            ts << "lang=" << lang << "\n";
            ts << "families=" << Chrome::uiFontFamilies().join(QLatin1Char('|')) << "\n";
            ts << "primary=" << QFontInfo(chrome).family() << "\n";
            for (const QString &ch : {QStringLiteral("具"), QStringLiteral("信")}) {
                QTextLayout layout(ch, chrome);
                QTextOption opt;
                opt.setWrapMode(QTextOption::NoWrap);
                layout.setTextOption(opt);
                layout.beginLayout();
                QTextLine line = layout.createLine();
                layout.endLayout();
                QString fam = QStringLiteral("<none>");
                if (line.isValid()) {
                    const QList<QGlyphRun> runs = line.glyphRuns();
                    for (const QGlyphRun &run : runs) {
                        const QString name = run.rawFont().familyName();
                        if (!name.isEmpty()) {
                            fam = name;
                            break;
                        }
                    }
                }
                ts << "glyph_" << ch << "=" << fam << "\n";
            }
        }
    }
    // 验收探针：单独弹出汉堡「浏览与显示」子菜单并自渲染截图（锁定窗口大小    // 勾选态取证）。定位语言无关：该子菜单同时含 actPrevFrame/actNextFrame。
    else if (c.startsWith(QLatin1String("lockmenu"))) {
        QString out = QStringLiteral("Temp/lock-menu.png");
        if (c.startsWith(QLatin1String("lockmenu:"))) {
            out = c.mid(9).trimmed();
        }
        QMenu *root = buildHamburgerMenu();
        QMenu *view = findSubmenuDeep(root->actions(), [this](QMenu *m) {
            return m->actions().contains(actPrevFrame) && m->actions().contains(actNextFrame);
        });
        if (!view) {
            root->deleteLater();
            return;
        }
        // 先布局再弹出：没布局过的子菜单尺寸为 0，grab() 出空图。
        view->ensurePolished();
        view->adjustSize();
        view->popup(mapToGlobal(QPoint(width() / 2 - 120, height() / 3)));
        // root 是 view 的父菜单，截图落地前不能删（否则 view 跟着没了）。
        QTimer::singleShot(500, view, [view, root, out]() {
            const QPixmap pm = view->grab();
            const bool ok = !pm.isNull() && pm.save(out);
            QFile log(QStringLiteral("Temp/lockmenu-log.txt"));
            if (log.open(QIODevice::Append | QIODevice::Text)) {
                QTextStream ts(&log);
                ts.setEncoding(QStringConverter::Utf8);
                ts << "grab visible=" << (view->isVisible() ? 1 : 0)
                   << " size=" << view->width() << 'x' << view->height()
                   << " pm=" << pm.width() << 'x' << pm.height()
                   << " saved=" << (ok ? 1 : 0) << " out=" << out << '\n';
            }
            root->deleteLater();
        });
    }
    // 验收探针：模拟应用重新激活（走 onActivationChanged 真实处理函数），
    // 验证重新激活后信息 HUD 仍保持可见
    else if (c == QLatin1String("activate")) {
        onActivationChanged(true);
    }
    // 验收探针：折叠/展开直方图（等价点「▾ 直方图」标题），配合 next 验证
    // 折叠态不被翻图重置、卡片高度跟着收紧
    else if (c == QLatin1String("histtoggle")) {
        if (m_metadata && m_metadata->m_histToggle) {
            m_metadata->m_histToggle->click();
        }
    }
    // 验收探针：收藏/取消收藏当前图（等价按 B），配合 next 连打可验收
    // 「最大书签数」上限淘汰（B4）。
    else if (c == QLatin1String("fav")) {
        onToggleFavorite();
    }
    else if (c == QLatin1String("ctxmenu")) {
        QMenu *menu = buildContextMenu();
        // 顺带导出菜单结构：验收「窗口置顶」入口/勾选态用，把「菜单里到底有没有
        // 这一项」从看图猜变成可断言的事实（同时给出各项可点击的中心坐标）。
        // 2026-11-14 起菜单为三层收纳结构：递归导出，路径列给出层级定位。
        if (QFile f(QStringLiteral("Temp/ctxmenu-report.txt"));
            f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts.setEncoding(QStringConverter::Utf8);
            menu->ensurePolished();
            menu->adjustSize();
            const QList<QAction *> acts = appMenuBodyActions(menu);
            ts << "count=" << acts.size()
               << " topmostFlag=" << (actualTopmost() ? 1 : 0)
               << " menusize=" << menu->size().width() << 'x' << menu->size().height()
               << "\n";
            int seq = 0;
            const std::function<void(QMenu *, int, const QString &)> dump =
                [&](QMenu *m, int depth, const QString &path) {
                    // #92：跳过顶部快捷区占位，路径下标与旧版（无占位动作）一致。
                    const QList<QAction *> acts = appMenuBodyActions(m);
                    for (int i = 0; i < acts.size(); ++i) {
                        QAction *a = acts.at(i);
                        const QString here = path + QString::number(i);
                        const QString indent(depth * 2, QChar(' '));
                        if (a->isSeparator()) {
                            ts << here << '\t' << indent << "<sep>\n";
                            continue;
                        }
                        ++seq;
                        const QRect gr = m->actionGeometry(a);
                        const QString label = a->property(CtxMenu::kLabelProp).isValid()
                                                  ? a->property(CtxMenu::kLabelProp).toString()
                                                  : a->text().section(QLatin1Char('\t'), 0, 0);
                        ts << here << '\t' << indent << label
                           << "\tcheckable=" << (a->isCheckable() ? 1 : 0)
                           << "\tchecked=" << (a->isChecked() ? 1 : 0)
                           << "\tradio=" << (a->property(CtxMenu::kRadioProp).toBool() ? 1 : 0)
                           << "\tenabled=" << (a->isEnabled() ? 1 : 0)
                           << "\tgeom=" << gr.x() << ',' << gr.y() << ','
                           << gr.width() << ',' << gr.height()
                           << "\tid=" << a->property(CtxMenu::kIdProp).toString();
                        if (a->menu()) {
                            ts << "\tsubmenu=" << a->menu()->size().width() << 'x'
                               << a->menu()->size().height();
                        }
                        ts << '\n';
                        if (a->menu()) {
                            dump(a->menu(), depth + 1, here + QLatin1Char('.'));
                        }
                    }
                };
            dump(menu, 0, QString());
            ts << "commands=" << seq << '\n';
            // 顶部快捷区：每个按钮是独立 QAction（#88 起顺序/内容由配置决定，
            // 不与正文共用实例），这里导出绑定 id / 可用 / 勾选 / 几何，供同步断言。
            if (auto *root = qobject_cast<CtxMenu *>(menu); root && root->hasQuickArea()) {
                const QList<QAction *> quickActs = root->quickActions();
                ts << "quick=" << quickActs.size() << '\n';
                for (int i = 0; i < quickActs.size(); ++i) {
                    QAction *qa = quickActs.at(i);
                    const QRect gr = root->quickButtonRect(i);
                    const QString label = qa->property(CtxMenu::kLabelProp).isValid()
                                              ? qa->property(CtxMenu::kLabelProp).toString()
                                              : qa->text().section(QLatin1Char('\t'), 0, 0);
                    ts << 'q' << i << '\t' << label
                       << "\tenabled=" << (qa->isEnabled() ? 1 : 0)
                       << "\tchecked=" << (qa->isCheckable() && qa->isChecked() ? 1 : 0)
                       << "\tgeom=" << gr.x() << ',' << gr.y() << ','
                       << gr.width() << ',' << gr.height()
                       << "\tid=" << qa->property(CtxMenu::kIdProp).toString()
                       << "\tshort=" << qa->property(CtxMenu::kQuickLabelProp).toString()
                       << '\n';
                }
            } else {
                ts << "quick=0\n";
            }
        }
        menu->popup(mapToGlobal(QPoint(width() / 2 - 120, height() / 3)));
    }
    // 验收探针：置顶切换的闪一下取证。在进程内逐拍记录可见性/激活态/几何/HWND，
    // 比外部轮询可靠（外部采样会漏掉短于采样间隔的隐藏）。判定「闪」= 出现
    // visible=0 的拍，或几何/HWND 中途变化。写 Temp/topmost-flash.txt。
    else if (c == QLatin1String("topflash")) {
        if (QFile f(QStringLiteral("Temp/topmost-flash.txt"));
            f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts.setEncoding(QStringConverter::Utf8);
            auto dump = [this, &ts](const char *tag) {
                const QRect g = geometry();
                ts << tag
                   << " visible=" << (isVisible() ? 1 : 0)
                   << " active=" << (isActiveWindow() ? 1 : 0)
                   << " minimized=" << (isMinimized() ? 1 : 0)
                   << " topmost=" << (actualTopmost() ? 1 : 0)
                   << " hwnd=" << static_cast<qulonglong>(winId())
                   << " geo=" << g.x() << ',' << g.y() << ',' << g.width() << ',' << g.height()
                   << '\n';
            };
            dump("before");
            // 连拍：用 0ms singleShot 递归抓取切换过程中的中间态
            QElapsedTimer timer;
            timer.start();
            QStringList frames;
            toggleAlwaysOnTop();
            dump("after-toggle");
            // 立刻再抓 20 拍，捕捉异步的隐藏/显示
            for (int i = 0; i < 20; ++i) {
                QCoreApplication::processEvents();
                const QRect g = geometry();
                frames << QStringLiteral("%1 visible=%2 active=%3 topmost=%4 hwnd=%5 geo=%6,%7,%8,%9")
                              .arg(i)
                              .arg(isVisible() ? 1 : 0)
                              .arg(isActiveWindow() ? 1 : 0)
                              .arg(actualTopmost() ? 1 : 0)
                              .arg(static_cast<qulonglong>(winId()))
                              .arg(g.x()).arg(g.y()).arg(g.width()).arg(g.height());
            }
            for (const QString &s : frames) {
                ts << "  " << s << '\n';
            }
            dump("settled");
            ts << "elapsed_ms=" << timer.elapsed() << '\n';
        }
    }
    // 验收探针：直接弹出「浏览方式」子菜单 —— 勾选态（缩放✔ + 双页✔ 同亮）只能靠
    // --screenshot-ui 截子菜单本身来判定。按 actTwoL2R 定位，不依赖菜单文案/语言；
    // 菜单改为三层收纳后按子菜单树递归查找。
    else if (c == QLatin1String("viewmenu")) {
        QMenu *menu = buildContextMenu();
        QMenu *show = findSubmenuDeep(menu->actions(), [this](QMenu *m) {
            return m->actions().contains(actTwoL2R);
        });
        if (show) {
            show->popup(mapToGlobal(QPoint(width() / 2 - 120, height() / 3)));
        }
    }
    // 验收探针（2026-11-16 嵌套子菜单黑块复现）：先弹右键主菜单，主菜单
    // popup 活动中再嵌套弹出「浏览与显示」分组子菜单——与用户实机操作路径
    // 一致。必须配合 grab:<out.png> 抓真实合成屏幕：--screenshot-ui 的
    // QWidget::grab 不走 DWM 合成，看不出嵌套 popup 丢 per-pixel alpha 的
    // 整块黑。定位语言无关：找「其某个子菜单含 actSortName」的分组菜单。
    else if (c == QLatin1String("groupmenu")) {
        QMenu *menu = buildContextMenu();
        QMenu *browse = findSubmenuDeep(menu->actions(), [this](QMenu *m) {
            for (QAction *a : m->actions()) {
                if (a->menu() && a->menu()->actions().contains(actSortName)) {
                    return true;
                }
            }
            return false;
        });
        const QPoint base = mapToGlobal(QPoint(width() / 2 - 180, height() / 3));
        menu->popup(base);
        if (browse) {
            QTimer::singleShot(350, browse, [browse, base, menu]() {
                if (menu->isVisible() && !browse->isVisible()) {
                    browse->popup(base + QPoint(menu->width() - 8, -6));
                }
            });
        }
        // 真实屏幕色值采样（嵌套 popup 黑块诊断）：1.2s 后子菜单已稳定，
        // 抓整屏并采样主/子菜单面板空白处的 RGB 落盘——纯黑 = 未绘制/未合成，
        // #242528 = 面板色正常（黑块另有来源）。
        QTimer::singleShot(1200, this, [this, menu, browse]() {
            QScreen *scr = QGuiApplication::primaryScreen();
            if (!scr) {
                return;
            }
            const QImage shot = scr->grabWindow(0).toImage();
            shot.save(QStringLiteral("Temp/ctx-group-screen.png"));
            QFile f(QStringLiteral("Temp/menu-pixels.txt"));
            if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                return;
            }
            QTextStream ts(&f);
            ts << "grab=" << shot.width() << "x" << shot.height() << "\n";
            const QRect gMain = menu->geometry();
            ts << "mainRect=" << gMain.x() << "," << gMain.y() << " "
               << gMain.width() << "x" << gMain.height() << "\n";
            if (gMain.width() > 60) {
                ts << "mainTopPad=" << QColor(shot.pixelColor(
                           gMain.left() + 30, gMain.top() + 3)).name() << "\n";
                ts << "mainPanel=" << QColor(shot.pixelColor(
                           gMain.left() + 30, gMain.top() + 40)).name() << "\n";
            }
            if (browse && browse->isVisible()) {
                const QRect gSub = browse->geometry();
                ts << "subRect=" << gSub.x() << "," << gSub.y() << " "
                   << gSub.width() << "x" << gSub.height() << "\n";
                ts << "subTopPad=" << QColor(shot.pixelColor(
                           gSub.left() + gSub.width() / 2, gSub.y() + 2)).name() << "\n";
                ts << "subBottomPad=" << QColor(shot.pixelColor(
                           gSub.left() + gSub.width() / 2, gSub.bottom() - 2)).name() << "\n";
                ts << "subMidLeft=" << QColor(shot.pixelColor(
                           gSub.left() + 6, gSub.top() + gSub.height() / 2)).name() << "\n";
            } else {
                ts << "subVisible=false\n";
            }
        });
    }
    // cropzoom:<in.png>:<out.png>:<x>:<y>:<w>:<h> —— 截图局部最近邻放大 3x。
    // 整屏 grab 里的小浮层区域人工看不清，外部图像工具不进验收链路，
    // 用本探针放大后肉眼对照（前后对照验收嵌套子菜单黑块修复时引入）。
    else if (c.startsWith(QLatin1String("cropzoom:"))) {
        const QStringList parts = c.mid(9).split(':');
        if (parts.size() == 6) {
            const QImage src(parts.at(0));
            if (!src.isNull()) {
                const QRect rect(parts.at(2).toInt(), parts.at(3).toInt(),
                                 parts.at(4).toInt(), parts.at(5).toInt());
                src.copy(rect)
                    .scaled(rect.width() * 3, rect.height() * 3,
                            Qt::IgnoreAspectRatio, Qt::FastTransformation)
                    .save(parts.at(1));
            }
        }
    }
    // 验收探针：把右键菜单的「浏览导航」子菜单**自身**渲染成 png（第 12 期文案验收用）。
    // 用法 navmenu:<out.png>；按 ] 快捷键定位该子菜单，不依赖菜单文案/语言。
    // 弹窗在后台窗口里会被系统收回，--screenshot-ui 抓不到，所以直接 grab 控件。
    else if (c.startsWith(QLatin1String("navmenu"))) {
        QString out = QStringLiteral("Temp/navmenu.png");
        const int sep = c.indexOf(QLatin1Char(':'));
        if (sep > 0) {
            out = c.mid(sep + 1);
        }
        QMenu *menu = buildContextMenu();
        // 语言无关：按 action 对象定位「浏览导航」子菜单（原按「文件夹」文案子串，
        // 非简中下会失效）。与 viewmenu 探针同一手法。
        QMenu *nav = findSubmenuDeep(menu->actions(), [this](QMenu *m) {
            return m->actions().contains(actNextFolder)
                || m->actions().contains(actPrevFolder);
        });
        if (nav) {
            nav->popup(mapToGlobal(QPoint(width() / 2 - 120, height() / 3)));
            QTimer::singleShot(400, nav, [nav, out]() {
                nav->grab().save(out);
            });
        }
    }
    // 调试/验收：把缩放与边距的**真实数值**追加到日志（截图只能看个大概）
    // 验收探针：信息面板各层高度 dump（配合有/无 EXIF 图对比定位高度 bug）
    else if (c == QLatin1String("metadump")) {
        if (m_metadata) {
            m_metadata->dumpHeights(QStringLiteral("Temp/meta-dump.txt"));
        }
    }
    // PSD 解析验收探针：psdprobe 取全量，psdprobe0 只取元信息+合成图（定位解码卡点）。
    else if (c.startsWith(QLatin1String("psdprobe0:")) || c.startsWith(QLatin1String("psdprobe:"))) {
        const bool metaOnly = c.startsWith(QLatin1String("psdprobe0:"));
        const QString psdPath = c.mid(metaOnly ? 10 : 9).trimmed();
        const PsdDocument psdDoc = PsdLoader::load(psdPath, !metaOnly);
        QFile f(QStringLiteral("Temp/psd-probe.txt"));
        if (f.open(QIODevice::Append | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << "PATH=" << psdPath
               << " canvas=" << psdDoc.canvasSize.width() << 'x' << psdDoc.canvasSize.height()
               << " composite=" << psdDoc.composite.width() << 'x' << psdDoc.composite.height()
               << " layers=" << psdDoc.layers.size()
               << " error=" << psdDoc.error
               << " limits=" << psdDoc.limitations.join(QStringLiteral(" / ")) << '\n';
            for (int i = 0; i < psdDoc.layers.size(); ++i) {
                const PsdLayer &L = psdDoc.layers.at(i);
                ts << "  [" << i << "] name=" << L.name
                   << " visible=" << (L.visible ? 1 : 0)
                   << " opacity=" << L.opacity
                   << " bounds=" << L.bounds.x() << ',' << L.bounds.y()
                   << ' ' << L.bounds.width() << 'x' << L.bounds.height()
                   << " groupDepth=" << L.groupDepth
                   << " groupStart=" << (L.groupStart ? 1 : 0)
                   << " groupEnd=" << (L.groupEnd ? 1 : 0)
                   << " blend=" << L.blendKey
                   << " previewable=" << (L.previewable ? 1 : 0)
                   << " image=" << L.image.width() << 'x' << L.image.height()
                   << " limit=" << L.limitation << '\n';
            }
        }
        if (!psdDoc.composite.isNull())
            psdDoc.composite.save(QStringLiteral("Temp/psd-composite.png"));
    }
    // wingeom —— 窗口几何读回探针（窗口几何持久化验收用）：把当前几何、
    // 还原态几何、最大化态与配置里的记录值落盘，供脚本逐像素比对。
    else if (c == QLatin1String("wingeom")) {
        const QRect g = geometry();
        const QRect ng = normalGeometry();
        Config &cfg = Config::instance();
        QFile f(QStringLiteral("Temp/wingeom-report.txt"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << "geom=" << g.x() << ',' << g.y() << ',' << g.width() << ',' << g.height() << '\n'
               << "normal=" << ng.x() << ',' << ng.y() << ',' << ng.width() << ',' << ng.height() << '\n'
               << "maximized=" << (isMaximized() ? 1 : 0) << '\n'
               << "cfg_has=" << (cfg.hasWindowGeometry() ? 1 : 0) << '\n'
               << "cfg=" << cfg.winX() << ',' << cfg.winY() << ','
               << cfg.winW() << ',' << cfg.winH() << ',' << (cfg.winMaximized() ? 1 : 0) << '\n';
            QScreen *scr = QGuiApplication::screenAt(g.center());
            if (!scr) scr = QGuiApplication::primaryScreen();
            if (scr) {
                const QRect av = scr->availableGeometry();
                ts << "screen_avail=" << av.x() << ',' << av.y() << ',' << av.width() << ',' << av.height() << '\n';
            }
        }
    }
    // winpos|x|y —— 把主窗口移到指定屏幕坐标（子菜单靠边翻转验收用：
    // 窗口贴右边时二级菜单应向左翻，不再压屏外）。用 | 分隔，避免与
    // --smoke 的逗号分命令冲突。
    else if (c.startsWith(QLatin1String("winpos|"))) {
        const QStringList a = c.mid(7).split(QLatin1Char('|'));
        if (a.size() >= 3) {
            move(a.value(1).trimmed().toInt(), a.value(2).trimmed().toInt());
        }
    }
    // PSD 图层验收探针（仅 --smoke 路径）：模拟面板/眼睛/单层预览操作
    else if (c == QLatin1String("psdpanel")) {
        togglePsdLayers();
    }
    else if (c.startsWith(QLatin1String("psdeye:"))) {
        const int i = c.mid(7).trimmed().toInt();
        if (i >= 0 && i < m_psdVisible.size()) {
            m_psdVisible[i] = !m_psdVisible.at(i);
            refreshPsdView();
        }
    }
    else if (c.startsWith(QLatin1String("psdpreview:"))) {
        const int i = c.mid(11).trimmed().toInt();
        if (i >= 0 && i < m_psdDoc.layers.size()) {
            m_psdPreviewIndex = i;
            refreshPsdView();
        }
    }
    else if (c.startsWith(QLatin1String("psdfold:"))) {
        if (m_layerPanel) m_layerPanel->toggleGroup(c.mid(8).trimmed().toInt());
    }
    else if (c == QLatin1String("psdcomposite")) {
        m_psdPreviewIndex = -1;
        refreshPsdView();
    }
    // grab:<path> —— 抓主屏整屏（不是自渲染）：验证「设置对话框的下拉展开时，
    // 主窗口顶栏是否露出来」必须让两个顶层窗口同框。
    else if (c.startsWith(QLatin1String("grab:"))) {
        const QString path = c.mid(5);
        if (QScreen *screen = QGuiApplication::primaryScreen()) {
            screen->grabWindow(0).save(path);
        }
    }
    // archreport —— 压缩包直读取证（派单 2026-11-18 §五.2 / §五.3）：
    // 条目数、自然排序抽样、当前条目三档解码耗时、进程峰值工作集。
    else if (c == QLatin1String("archreport")) {
        QFile f(QStringLiteral("Temp/archive-report.txt"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            const QString archivePath = ArchiveStore::archivePathOf(m_currentPath);
            ts << "archive=" << (archivePath.isEmpty() ? QStringLiteral("(none)") : archivePath)
               << "\n";
            ts << "isEntry=" << (ArchiveStore::isEntryPath(m_currentPath) ? 1 : 0) << "\n";
            ts << "current=" << m_currentPath << "\n";
            ts << "displayName=" << ArchiveStore::displayName(m_currentPath) << "\n";
            ts << "windowTitle=" << windowTitle() << "\n";
            ts << "entries=" << (m_dir ? m_dir->count() : -1)
               << " index=" << (m_dir ? m_dir->index() : -1) << "\n";
            if (m_dir && !m_dir->files().isEmpty()) {
                const QStringList files = m_dir->files();
                QStringList head;
                QStringList tail;
                for (int i = 0; i < qMin(6, int(files.size())); ++i) {
                    head << QFileInfo(files.at(i)).fileName();
                }
                for (int i = qMax(0, int(files.size()) - 6); i < files.size(); ++i) {
                    tail << QFileInfo(files.at(i)).fileName();
                }
                ts << "head=" << head.join(QLatin1String(" | ")) << "\n";
                ts << "tail=" << tail.join(QLatin1String(" | ")) << "\n";
            }
            if (ArchiveStore::isEntryPath(m_currentPath)) {
                QString entryErr;
                QElapsedTimer clock;
                clock.start();
                const QImage thumb = ArchiveStore::decode(m_currentPath, QSize(240, 320), &entryErr);
                const qint64 thumbMs = clock.elapsed();
                clock.restart();
                const QImage full = ArchiveStore::decode(m_currentPath, QSize(), &entryErr);
                const qint64 fullMs = clock.elapsed();
                ts << "thumbMs=" << thumbMs << " thumb=" << thumb.width() << 'x'
                   << thumb.height() << "\n";
                ts << "fullMs=" << fullMs << " full=" << full.width() << 'x' << full.height()
                   << "\n";
                if (!entryErr.isEmpty()) {
                    ts << "decodeError=" << entryErr << "\n";
                }
            }
#ifdef Q_OS_WIN
            PROCESS_MEMORY_COUNTERS pmc{};
            if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
                ts << "peakWorkingSetMb="
                   << QString::number(double(pmc.PeakWorkingSetSize) / (1024.0 * 1024.0), 'f', 1)
                   << "\n";
                ts << "currentWorkingSetMb="
                   << QString::number(double(pmc.WorkingSetSize) / (1024.0 * 1024.0), 'f', 1)
                   << "\n";
            }
#endif
        }
    }
    // loadreport —— 图像加载诊断：把插件搜索路径、已注册的图像格式与最近一次
    // 解码失败原因落盘。空白画布取证时，这一份是唯一的可读证据。
    else if (c == QLatin1String("loadreport")) {
        QFile f(QStringLiteral("Temp/load-report.txt"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << "appDir=" << QCoreApplication::applicationDirPath() << "\n";
            ts << "libraryPaths=" << QCoreApplication::libraryPaths().join(QLatin1Char(';')) << "\n";
            ts << "supported="
               << QString::fromLatin1(QImageReader::supportedImageFormats().join(',')) << "\n";
            ts << "current=" << m_currentPath << "\n";
            ts << "idx=" << (m_dir ? m_dir->index() : -1) << "/"
               << (m_dir ? m_dir->count() : -1) << "\n";
            ts << "pixmap=" << (m_currentImage.isNull() ? 0 : 1) << " size="
               << currentImageLogicalSize().width() << "x"
               << currentImageLogicalSize().height() << "\n";
            ts << "lastError="
               << (m_lastLoadError.isEmpty() ? QStringLiteral("(none)") : m_lastLoadError)
               << "\n";
        }
    }
    // metareport[:out] —— #53 信息浮层内容转储：把面板当前键值行原样落盘，
    // 供 offscreen 验收读「大小/修改日期/EXIF」是否随内容代次更新。
    else if (c.startsWith(QLatin1String("metareport"))) {
        QString out = QStringLiteral("Temp/meta-report.txt");
        if (c.startsWith(QLatin1String("metareport:")))
            out = c.mid(11).trimmed();
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << m_metadata->copyText() << "\n";
        }
    }
    // watchreport[:Temp/xxx.txt] —— 目录监视取证：监视目录/页位/重建次数/耗时。
    // 防抖验收读 rebuilds（100 文件批量写入应只 +1）；大目录读 lastScanMs/lastRefreshMs。
    else if (c.startsWith(QLatin1String("watchreport"))) {
        QString out = QStringLiteral("Temp/watch-report.txt");
        if (c.startsWith(QLatin1String("watchreport:"))) {
            out = c.mid(12).trimmed();
        }
        if (!out.isEmpty()) {
            writeWatchReport(out);
        }
    }
    // —— 命令注册表取证（派单 2026-11-18 H1-7 第一阶段）——
    // cmd:<CMD_ID>[:<arg>] —— 走 triggerCommand 真执行一次命令，结果追加落盘，
    // 用来证明「快捷键/鼠标/探针/后续 CLI 共用同一张动作表」不是纸面约定。
    else if (c.startsWith(QLatin1String("cmd:"))) {
        const QStringList a = c.mid(4).split(QLatin1Char(':'));
        const QString id = a.value(0).trimmed();
        const QString arg = a.value(1).trimmed();
        const bool ok = triggerCommand(id, arg);
        QFile f(QStringLiteral("Temp/command-trigger.txt"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << "cmd=" << id << " arg=" << arg << " ok=" << (ok ? 1 : 0)
               << " idx=" << (m_dir ? m_dir->index() : -1) << '/' << (m_dir ? m_dir->count() : 0)
               << "\n";
        }
    }
    // cmdreport[:out] —— 命令 ID 全表 + 当前键位（回执「ID 全表」证据）
    else if (c.startsWith(QLatin1String("cmdreport"))) {
        QString out = QStringLiteral("Temp/command-report.txt");
        if (c.startsWith(QLatin1String("cmdreport:")))
            out = c.mid(10).trimmed();
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << commandReport() << "\n";
        }
    }
    // cmdcheck[:out] —— 命令表与 mk() 注册表对账（验收第 1 条的漏项证据）
    else if (c.startsWith(QLatin1String("cmdcheck"))) {
        QString out = QStringLiteral("Temp/command-check.txt");
        if (c.startsWith(QLatin1String("cmdcheck:")))
            out = c.mid(9).trimmed();
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << commandCheckReport() << "\n";
        }
    }
    else if (c == QLatin1String("report")) {
        // 顶部快捷区探针（#88 回归断言）：只描述**当前弹出的**右键菜单，没弹层时
        // 各字段给 -1，避免把上一次的残留当成本次结果。
        QStringList ctxQuick;
        QStringList ctxBody;
        int ctxQuickCount = -1;
        int ctxDup = 0;
        int ctxWidth = -1;
        bool ctxTopInBody = false;
        bool ctxSettings = false;
        if (auto *ctx = qobject_cast<CtxMenu *>(QApplication::activePopupWidget())) {
            for (QAction *a : ctx->quickActions()) {
                const QString id = a->property(CtxMenu::kIdProp).toString();
                if (!id.isEmpty()) {
                    ctxQuick << id;
                }
            }
            ctxQuickCount = int(ctxQuick.size());
            ctxWidth = ctx->width();
            std::function<void(QMenu *)> collect = [&](QMenu *m) {
                for (QAction *a : m->actions()) {
                    if (a->isSeparator() || CtxMenu::isQuickSpacer(a)) {
                        continue;
                    }
                    const QString id = a->property(CtxMenu::kIdProp).toString();
                    if (!id.isEmpty()) {
                        ctxBody << id;
                    }
                    if (a->menu()) {
                        collect(a->menu());
                    }
                }
            };
            collect(ctx);
            for (const QString &id : std::as_const(ctxBody)) {
                if (ctxQuick.contains(id)) {
                    ++ctxDup;   // 同一命令同时出现在快捷区与正文 = 去重漏了
                }
                if (id == QLatin1String("always_on_top")) {
                    ctxTopInBody = true;
                }
                if (id == QLatin1String("settings")) {
                    ctxSettings = true;
                }
            }
            if (ctxQuick.contains(QStringLiteral("settings"))) {
                ctxSettings = true;
            }
        }
        QFile f(QStringLiteral("Temp/zoom-report.txt"));
        if (f.open(QIODevice::Append | QIODevice::Text)) {
            QTextStream ts(&f);
            const QPointF ctr = m_canvas->viewCenterNormalized();
            ts << "mode=" << m_zoomMode
               << " zoom=" << QString::number(m_canvas->zoom(), 'f', 4)
               << " center=" << QString::number(ctr.x(), 'f', 4) << '/' << QString::number(ctr.y(), 'f', 4)
               << " fitWin=" << (m_canvas->isFitToWindow() ? 1 : 0)
               << " fitW=" << (m_canvas->isFitToWidth() ? 1 : 0)
               << " canvas=" << m_canvas->width() << 'x' << m_canvas->height()
               << " viewport=" << m_canvas->viewport()->width() << 'x' << m_canvas->viewport()->height()
               // 可拖行程实测：拖动验收/自由拖动返工用（range=单侧×2）
               << " scrH=" << m_canvas->horizontalScrollBar()->value() << '/'
               << m_canvas->horizontalScrollBar()->maximum()
               << " scrV=" << m_canvas->verticalScrollBar()->value() << '/'
               << m_canvas->verticalScrollBar()->maximum()
               << " margins=" << m_canvasInsets.left() << ',' << m_canvasInsets.top() << ','
               << m_canvasInsets.right() << ',' << m_canvasInsets.bottom()
               << " win=" << width() << 'x' << height()
               << " idx=" << m_dir->index() << '/' << m_dir->count()
               << " cap=" << (m_control ? m_control->size().width() : 0) << 'x'
               << (m_control ? m_control->size().height() : 0)
               << " page=" << (m_control ? m_control->page() : 0)
               << " group=" << (Config::instance().groupRawJpg() ? 1 : 0)
               << " gshowraw=" << (Config::instance().groupShowRaw() ? 1 : 0)
               << " track=" << (m_control ? m_control->trackWidth() : -1)
               << " zoomtxt=" << (m_control ? m_control->zoomText() : QString())
               << " dockfocus=" << (m_control && m_control->hasFocus() ? 1 : 0)
               << " tophidden=" << (m_topBar ? m_topBar->hiddenActionIds().size() : -1)
               << " toplock=" << (m_topLocked ? 1 : 0)
               << " borderless=" << (m_pictureBorderless ? 1 : 0)
               << " fullscreen=" << (isFullScreen() ? 1 : 0)
               << " shownTop=" << (m_topBar->isVisible() ? 1 : 0)
               << " shownDock=" << (m_control->isVisible() ? 1 : 0)
               << " geometry=" << x() << ',' << y() << ',' << width() << ',' << height()
               << " docklock=" << (m_dockLocked ? 1 : 0)
               << " pinned=" << (m_topBar && m_topBar->isPinned() ? 1 : 0)
               << " topmost=" << (actualTopmost() ? 1 : 0)
               << " weakened=" << (m_control && m_control->isWeakened() ? 1 : 0)
               << " inset=" << (m_statusOverlay ? m_statusOverlay->bottomInset() : -1)
               << " rot=" << m_netRotation
               << " vm=" << (isSpreadMode() ? m_spreadMode : m_zoomMode)
               << " spread=" << m_spreadMode
               << " icon=" << (m_control ? m_control->trackWidth() : -1)
               << " zlock=" << (m_zoomLocked ? 1 : 0)
               << " neg=" << (m_negative ? 1 : 0)
               // 连续翻页加载反馈（派单 2026-11-14）：探针据此断言等待/失败态
               << " disp=" << QFileInfo(m_displayedPath).fileName()
               << " cur=" << QFileInfo(m_currentPath).fileName()
               << " loadstate=" << (m_loadFailed ? "failed"
                                   : (m_loadStatus && m_loadStatus->isVisible()
                                          ? "waiting" : "off"))
               << " loadfail=" << (m_loadFailed ? 1 : 0)
               << " gam=" << QString::number(m_gamma, 'f', 2)
               << " stretch=" << (m_canvas && m_canvas->stretchSmall() ? 1 : 0)
               << " interp=" << m_interpMode
               // 显隐状态机相位（0 Hidden / 1 Showing / 2 Visible / 3 Hiding），
               // 滞回与防闪烁只能靠它验证，截图看不出中间态
               << " dock=" << static_cast<int>(m_dockPhase)
               << " filmstrip=" << (m_browser && m_browser->isExpanded() ? 1 : 0)
               << " filmgeo=" << (m_browser && m_browser->isVisible()
                                     ? QStringLiteral("%1,%2,%3,%4").arg(m_browser->x())
                                           .arg(m_browser->y())
                                           .arg(m_browser->width())
                                           .arg(m_browser->height())
                                     : QStringLiteral("-"))
               << " filmcurrent=" << (m_browser ? m_browser->currentIndex() : -1)
               << " filminview=" << (m_browser && m_browser->currentInView() ? 1 : 0)
               << " dockbottom=" << (m_control ? height() - m_control->y() : -1)
               << " dockvis=" << (m_control && m_control->isVisible() ? 1 : 0)
               << " dockop=" << (m_dockOpacity ? QString::number(m_dockOpacity->progress(), 'f', 2) : QStringLiteral("na"))
               << " top=" << static_cast<int>(m_topPhase)
               << " topvis=" << (m_topBar && m_topBar->isVisible() ? 1 : 0)
               << " topop=" << (m_captionOpacity ? QString::number(m_captionOpacity->opacity(), 'f', 2) : QStringLiteral("na"))
               // 弹窗归属（显隐回归断言用）：popup 表示当前确有弹层，
               // popuptop 表示它是顶栏自有菜单。两者都不参与显隐判定本身。
               << " popup=" << (QApplication::activePopupWidget() ? 1 : 0)
               << " popuptop=" << (isTopBarPopup(QApplication::activePopupWidget()) ? 1 : 0)
               // 顶部快捷区（#88）：ctxquick=实际格数 / ctxquickids=渲染顺序 /
               // ctxdup=同一 id 在正文重复出现的次数（必须 0）/
               // ctxbodytop=置顶是否在正文（快捷区没它时应为 1）/
               // ctxsettings=设置入口可达（快捷区或正文原位，critical 入口必须 1）/
               // ctxwin=弹出菜单宽度（5 格与更少格数的收窄断言）
               << " ctxquick=" << ctxQuickCount
               << " ctxquickids=" << (ctxQuick.isEmpty()
                                         ? QStringLiteral("-")
                                         : ctxQuick.join(QLatin1Char('/')))
               << " ctxdup=" << ctxDup
               << " ctxbodytop=" << (ctxTopInBody ? 1 : 0)
               << " ctxsettings=" << (ctxSettings ? 1 : 0)
               << " ctxwin=" << ctxWidth
               // 信息 HUD 状态机（Tab-HUD 回归断言用）：hud= 有效可见（关闭动画
               // 85ms 窗口内不算），menuhud= 菜单勾选态，hudfold= 直方图折叠，
               // hudgeo= 浮层几何 x,y,w,h（锚点/宽度约束验收）
               << " hud=" << (m_metadata && m_metadata->isVisible() && !m_metadata->isClosing() ? 1 : 0)
               << " menuhud=" << (actToggleMeta && actToggleMeta->isChecked() ? 1 : 0)
               << " hudfold=" << (m_metadata && m_metadata->histFolded() ? 1 : 0)
               << " hudpage=" << (m_metadata ? m_metadata->page() : -1)
               << " hudgeo=" << (m_metadata && m_metadata->isVisible()
                                     ? QStringLiteral("%1,%2,%3,%4").arg(m_metadata->x())
                                           .arg(m_metadata->y())
                                           .arg(m_metadata->width())
                                           .arg(m_metadata->height())
                                     : QStringLiteral("-"))
               // 图层浮层状态机（浮层标准统一回归断言用）：与 hud= 同口径，
               // 关闭动画 85ms 窗口内不算可见；layergeo= 浮层几何 x,y,w,h
               << " layers=" << (m_layerPanel && m_layerPanel->isVisible()
                                         && !m_layerPanel->isClosing() ? 1 : 0)
               << " layergeo=" << (m_layerPanel && m_layerPanel->isVisible()
                                       ? QStringLiteral("%1,%2,%3,%4").arg(m_layerPanel->x())
                                             .arg(m_layerPanel->y())
                                             .arg(m_layerPanel->width())
                                             .arg(m_layerPanel->height())
                                       : QStringLiteral("-"))
               << " dpr=" << devicePixelRatioF()
               << " maximized=" << (isMaximized() ? 1 : 0)
               << " winstate=" << static_cast<int>(windowState())
               // 幻灯片运行态（批次13 真实按键取证：slide=1 计时器在走，0 已停）
               << " slide=" << (m_slideshow ? 1 : 0)
               << " slide_timer=" << (m_slideshowTimer && m_slideshowTimer->isActive() ? 1 : 0)
               << " keys=" << shortcutsReport()
               << "\n";
        }
    }
    // animreport[:out] —— 动画播放探针：逐帧 tick 时刻/延迟统计丢帧与卡顿，
    // 仅 --smoke 取证用；不落配置、不参与产品行为。
    else if (c.startsWith(QLatin1String("animreport"))) {
        QString out = QStringLiteral("Temp/anim-report.txt");
        if (c.startsWith(QLatin1String("animreport:"))) {
            out = c.mid(11).trimmed();
        }
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            const int n = m_animTraceMs.size();
            const qint64 span = n > 1 ? m_animTraceMs.last() - m_animTraceMs.first() : 0;
            qint64 nominal = 0;
            for (int d : m_animTraceDelay) {
                nominal += d;
            }
            qint64 minIv = -1, maxIv = -1, sumIv = 0;
            int late = 0;
            for (int i = 1; i < n; ++i) {
                const qint64 iv = m_animTraceMs[i] - m_animTraceMs[i - 1];
                sumIv += iv;
                if (minIv < 0 || iv < minIv) minIv = iv;
                if (maxIv < 0 || iv > maxIv) maxIv = iv;
                const int d = m_animTraceDelay.value(i, 100);
                if (iv > qRound(d * 1.5)) ++late;
            }
            ts << "playing=" << (m_animPlaying ? 1 : 0)
               << " ticks=" << n
               << " span_ms=" << span
               << " nominal_ms=" << nominal
               << " frame=" << (m_frames ? m_frames->frameIndex() : -1)
               << " frames_total=" << (m_frames ? m_frames->frameCount() : 0)
               << " behind=" << m_animBehind
               << " late=" << late;
            if (n > 1) {
                ts << " iv_min=" << minIv
                   << " iv_avg=" << QString::number(sumIv / qreal(n - 1), 'f', 1)
                   << " iv_max=" << maxIv;
            }
            ts << "\n";
            for (int i = 0; i < n; ++i) {
                ts << i << " t=" << m_animTraceMs[i]
                   << " delay=" << m_animTraceDelay[i] << "\n";
            }
        }
    }
    // playbarstate[:out] —— 播放控制栏取证：可见性/帧号/总帧/播放态/本地几何，
    // 仅 --smoke 通道落盘，不参与产品行为。
    else if (c.startsWith(QLatin1String("playbarstate"))) {
        QString out = QStringLiteral("Temp/playbar-state.txt");
        if (c.startsWith(QLatin1String("playbarstate:"))) {
            out = c.mid(13).trimmed();
        }
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            const bool vis = m_playBar && m_playBar->isVisible();
            ts << "visible=" << (vis ? 1 : 0)
               << " playing=" << (m_playBar ? (m_playBar->playing() ? 1 : 0) : -1)
               << " index=" << (m_playBar ? m_playBar->frameIndex() : -1)
               << " total=" << (m_playBar ? m_playBar->frameTotal() : -1)
               << " slider=" << (m_playBar && m_playBar->sliderEnabled() ? 1 : 0)
               << " eligible=" << (playBarEligible() ? 1 : 0)
               << " file_index=" << (m_dir ? m_dir->index() : -1)
               << " file_total=" << (m_dir ? m_dir->count() : 0) << "\n";
            ts << "window=" << width() << "x" << height()
               << "@" << pos().x() << "," << pos().y() << "\n";
            if (m_control) {
                ts << "control=" << m_control->geometry().left() << ","
                   << m_control->geometry().top() << ","
                   << m_control->geometry().width() << "x"
                   << m_control->geometry().height()
                   << " visible=" << (m_control->isVisible() ? 1 : 0) << "\n";
            }
            if (m_browser) {
                ts << "browser=" << m_browser->geometry().left() << ","
                   << m_browser->geometry().top() << ","
                   << m_browser->geometry().width() << "x"
                   << m_browser->geometry().height()
                   << " visible=" << (m_browser->isVisible() ? 1 : 0) << "\n";
            }
            if (m_statusOverlay) {
                ts << "status=" << m_statusOverlay->geometry().left() << ","
                   << m_statusOverlay->geometry().top() << ","
                   << m_statusOverlay->geometry().width() << "x"
                   << m_statusOverlay->geometry().height() << "\n";
            }
            if (m_playBar) {
                ts << "playbar=" << m_playBar->geometry().left() << ","
                   << m_playBar->geometry().top() << ","
                   << m_playBar->geometry().width() << "x"
                   << m_playBar->geometry().height() << "\n";
                ts << m_playBar->layoutDump();
            }
            if (m_canvas) {
                const QPointF c = m_canvas->viewCenterNormalized();
                ts << "canvas_zoom=" << QString::number(m_canvas->zoom(), 'f', 3)
                   << " canvas_center=" << QString::number(c.x(), 'f', 3) << ","
                   << QString::number(c.y(), 'f', 3) << "\n";
            }
        }
    }
    // frameseek:<index> / framefirst / framelast / framerev / framefwd /
    // frameplaypause —— 播放栏动作的冒烟通道，走真实槽位，仅 --smoke 用。
    // hdrpanel / hdrev:<档> —— HDR 浮层验收（H1-8）：开合面板、设曝光。
    else if (c == QLatin1String("hdrpanel")) {
        toggleHdrPanel();
    }
    else if (c.startsWith(QLatin1String("hdrev:"))) {
        applyHdrExposure(c.mid(6).toDouble());
    }
    // hdrstat[:out] —— 曝光验收：等刷新帧落屏后，把「当前显示帧」的亮度统计写盘
    //（sRGB 均值 / 线性均值 / 过曝占比 / 当时 EV）。+1 EV 应约等于线性均值 ×2。
    else if (c.startsWith(QLatin1String("hdrstat"))) {
        QString out = QStringLiteral("Temp/hdr-stat.txt");
        if (c.startsWith(QLatin1String("hdrstat:"))) {
            out = c.mid(8).trimmed();
        }
        QTimer::singleShot(1800, this, [this, out]() {
            QFile f(out);
            if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                return;
            }
            QTextStream ts(&f);
            ts << "path=" << m_displayedPath << "\n";
            ts << "refresh_pending=" << (m_hdrRefreshPath.isEmpty() ? 0 : 1) << "\n";
            const QImage img = m_currentImage;
            if (img.isNull()) {
                ts << "image=none\n";
                return;
            }
            const QImage s = img.scaled(320, 320, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                                 .convertToFormat(QImage::Format_RGB32);
            double srgbSum = 0.0;
            double linSum = 0.0;
            qint64 over = 0;
            qint64 n = 0;
            for (int y = 0; y < s.height(); ++y) {
                const QRgb *row = reinterpret_cast<const QRgb *>(s.constScanLine(y));
                for (int x = 0; x < s.width(); ++x) {
                    const QRgb p = row[x];
                    const double r = qRed(p) / 255.0;
                    const double g = qGreen(p) / 255.0;
                    const double b = qBlue(p) / 255.0;
                    const double y8 = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                    srgbSum += y8;
                    linSum += std::pow(y8, 2.2);
                    if (qRed(p) >= 254 && qGreen(p) >= 254 && qBlue(p) >= 254) {
                        ++over;
                    }
                    ++n;
                }
            }
            ts << QStringLiteral("mean_srgb=%1 mean_linear=%2 over_ratio=%3 ev=%4\n")
                      .arg(srgbSum / n * 255.0, 0, 'f', 2)
                      .arg(linSum / n, 0, 'f', 5)
                      .arg(double(over) / double(n) * 100.0, 0, 'f', 2)
                      .arg(double(Config::instance().hdrExposureEv()), 0, 'f', 2);
        });
    }
    // hdrprobe[:out] —— H1-8 验收探针：全部走产品同一条事件链路（顶栏按钮命中区 /
    // 面板自身事件 / 滑条 / 快捷键），不直接改成员。依次验证：
    //   ① 顶栏 HDR 按钮点击开合 ② 段位点击切档（面板 mode 与配置同步）
    //   ③ 双击滑条归零 ④ Esc 关面板并回收焦点 ⑤ 开合前后画布视口一致、浮层位置合规。
    else if (c.startsWith(QLatin1String("hdrprobe"))) {
        QString out = QStringLiteral("Temp/hdr-probe.txt");
        if (c.startsWith(QLatin1String("hdrprobe:"))) {
            out = c.mid(9).trimmed();
        }
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            const auto canvasState = [this]() {
                if (!m_canvas) {
                    return QStringLiteral("zoom=none center=none");
                }
                const QPointF c = m_canvas->viewCenterNormalized();
                return QStringLiteral("zoom=%1 center=%2,%3")
                    .arg(QString::number(m_canvas->zoom(), 'f', 4),
                         QString::number(c.x(), 'f', 4), QString::number(c.y(), 'f', 4));
            };
            // 顶栏 HDR 按钮的真实点击：按下 + 抬起都送给 TopBar 自己命中区。
            const auto clickTopBarHdr = [this]() {
                if (!m_topBar) {
                    return false;
                }
                const QRect r = m_topBar->hdrButtonRect();
                if (r.isNull()) {
                    return false;
                }
                const QPoint local = r.center();
                const QPointF global(m_topBar->mapToGlobal(local));
                QMouseEvent press(QEvent::MouseButtonPress, QPointF(local), global, Qt::LeftButton,
                                  Qt::LeftButton, Qt::NoModifier);
                QApplication::sendEvent(m_topBar, &press);
                QMouseEvent release(QEvent::MouseButtonRelease, QPointF(local), global,
                                    Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                QApplication::sendEvent(m_topBar, &release);
                return true;
            };
            ts << "canvas_before=" << canvasState() << "\n";
            ts << "topbar_hdr_rect=" << (m_topBar ? m_topBar->hdrButtonRect().x() : -1) << ","
               << (m_topBar ? m_topBar->hdrButtonRect().y() : -1) << ","
               << (m_topBar ? m_topBar->hdrButtonRect().width() : -1) << "x"
               << (m_topBar ? m_topBar->hdrButtonRect().height() : -1) << "\n";
            if (m_hdrPanel && m_hdrPanel->isVisible()) {
                m_hdrPanel->hide();
            }
            ts << "click_open=" << (clickTopBarHdr() ? 1 : 0)
               << " panel_visible=" << (m_hdrPanel && m_hdrPanel->isVisible() ? 1 : 0) << "\n";
            if (m_hdrPanel) {
                ts << "panel_geo=" << m_hdrPanel->x() << "," << m_hdrPanel->y() << ","
                   << m_hdrPanel->width() << "x" << m_hdrPanel->height() << "\n";
                ts << "mode_initial=" << m_hdrPanel->mode() << "\n";
                // ① 段位点击：按面板真实命中区发左键
                for (int seg = 2; seg >= 0; --seg) {
                    const QRect r = m_hdrPanel->segmentGeometry(seg);
                    const QPoint local = r.center();
                    QMouseEvent press(QEvent::MouseButtonPress, QPointF(local),
                                      QPointF(m_hdrPanel->mapToGlobal(local)), Qt::LeftButton,
                                      Qt::LeftButton, Qt::NoModifier);
                    QApplication::sendEvent(m_hdrPanel, &press);
                    ts << "segment_click=" << seg << " panel_mode=" << m_hdrPanel->mode()
                       << " config_mode=" << Config::instance().hdrMode() << "\n";
                }
                // ② 双击滑条归零：先把 EV 拨到 +1.5，再发真实双击
                applyHdrExposure(1.5);
                ts << "ev_before_dblclick=" << m_hdrPanel->ev() << "\n";
                if (QSlider *slider = m_hdrPanel->exposureSlider()) {
                    const QPoint local = slider->rect().center();
                    QMouseEvent dbl(QEvent::MouseButtonDblClick, QPointF(local),
                                    QPointF(slider->mapToGlobal(local)), Qt::LeftButton,
                                    Qt::LeftButton, Qt::NoModifier);
                    QApplication::sendEvent(slider, &dbl);
                    ts << "slider_value_after=" << slider->value() << "\n";
                }
                ts << "ev_after_dblclick=" << m_hdrPanel->ev()
                   << " config_ev=" << Config::instance().hdrExposureEv() << "\n";
                ts << "canvas_open=" << canvasState() << "\n";
                // ③ Esc：关面板 + 焦点回落
                QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                QApplication::sendEvent(m_hdrPanel, &esc);
                ts << "panel_visible_after_esc=" << (m_hdrPanel->isVisible() ? 1 : 0) << "\n";
                QWidget *focus = QApplication::focusWidget();
                ts << "focus_widget="
                   << (focus ? QString::fromLatin1(focus->metaObject()->className())
                             : QStringLiteral("none"))
                   << " focus_is_canvas=" << (focus && focus == m_canvas ? 1 : 0) << "\n";
                // ④ 再点一次顶栏按钮：应重新打开；再点一次：应关闭（开合双向）
                ts << "click_reopen=" << (clickTopBarHdr() ? 1 : 0)
                   << " visible=" << (m_hdrPanel->isVisible() ? 1 : 0) << "\n";
                ts << "click_close=" << (clickTopBarHdr() ? 1 : 0)
                   << " visible=" << (m_hdrPanel->isVisible() ? 1 : 0) << "\n";
                ts << "canvas_after=" << canvasState() << "\n";
            }
        }
    }
    else if (c.startsWith(QLatin1String("frameseek:"))) {
        onSeekFrame(c.mid(10).toInt());
    }
    else if (c == QLatin1String("frameplaypause")) onPlayPause();
    else if (c == QLatin1String("framefirst")) onFirstFrame();
    else if (c == QLatin1String("framelast")) onLastFrame();
    else if (c == QLatin1String("framerev")) onPrevFrame();
    else if (c == QLatin1String("framefwd")) onNextFrame();
    // topaudit[:out] —— 顶栏结构取证：按钮 id/提示/命中区 + 文件名块。
    // 顶栏四入口移除后据此断言：没有 2..5 号残留槽、文件名块接到右组前。
    else if (c.startsWith(QLatin1String("topaudit"))) {
        QString out = QStringLiteral("Temp/topbar-audit.txt");
        if (c.startsWith(QLatin1String("topaudit:"))) {
            out = c.mid(9).trimmed();
        }
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << (m_topBar ? m_topBar->layoutDump() : QStringLiteral("(no topbar)\n"));
        }
    }
    // hamsub:<标题> —— 弹出三横菜单并展开指定二级子菜单（配合 --screenshot-ui
    // 抓级联实拍；子菜单此时是最上层窗口）。
    else if (c.startsWith(QLatin1String("hamsub:"))) {
        const QString title = c.mid(7).trimmed();
        QMenu *menu = buildHamburgerMenu();
        markTopBarMenu(menu);
        menu->setAttribute(Qt::WA_DeleteOnClose);
        menu->popup(mapToGlobal(QPoint(40, 52)));
        for (QAction *a : menu->actions()) {
            if (a->menu() && a->text() == title) {
                QMenu *sub = a->menu();
                sub->popup(menu->mapToGlobal(
                    QPoint(menu->width() + 2, menu->actionGeometry(a).top() - 6)));
                break;
            }
        }
    }
    // keyfind:<PortableText> 或 keyfind:<out>:<PortableText> —— 键盘安装结果取证：
    // 扫描全部 QAction 的快捷键，返回持有该键的动作数量与名字。旧「裁剪」绑定
    // 删除后应 hits=0。同一份报告里 cropaction=1 表示注册表仍留着 crop，必须为 0。
    else if (c.startsWith(QLatin1String("keyfind:"))) {
        const QString arg = c.mid(8).trimmed();
        QString out = QStringLiteral("Temp/keyfind.txt");
        QString seqArg = arg;
        // 键位 PortableText 不含 ':'；带前缀的写法是「输出文件:键位」。
        const int sep = arg.indexOf(QLatin1Char(':'));
        if (sep > 0) {
            out = arg.left(sep).trimmed();
            seqArg = arg.mid(sep + 1).trimmed();
        }
        const QKeySequence seq = QKeySequence::fromString(seqArg, QKeySequence::PortableText);
        int hits = 0;
        QStringList owners;
        for (QAction *a : findChildren<QAction *>()) {
            for (const QKeySequence &s : a->shortcuts()) {
                if (!seq.isEmpty() && s == seq) {
                    ++hits;
                    QString label = a->text();
                    label.remove(QLatin1Char('&'));
                    owners << label;
                }
            }
        }
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << "seq=" << seqArg << " parsed=" << seq.toString(QKeySequence::PortableText)
               << " hits=" << hits << " owners=" << owners.join(QLatin1Char('|'))
               << " cropaction=" << (m_actions.contains(QStringLiteral("crop")) ? 1 : 0)
               << " actions=" << m_actions.size() << "\n";
        }
    }
    // mouseact:<action> —— 直接走画布鼠标派发器（旧 mouse/btn_* 映射的落点），
    // 落盘动作名与裁剪模式状态。已移除的 crop 不应再进入裁剪模式。
    else if (c.startsWith(QLatin1String("mouseact:"))) {
        const QString action = c.mid(9).trimmed();
        onMouseAction(action);
        QFile f(QStringLiteral("Temp/mouseact.txt"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << "action=" << action << " cropmode=" << (m_cropMode ? 1 : 0)
               << " cropaction=" << (m_actions.contains(QStringLiteral("crop")) ? 1 : 0)
               << "\n";
        }
    }
    // hamact:<二级标题>:<项文本前缀> —— 在真实构建出来的三横菜单里定位条目并
    // 触发其 QAction（与鼠标点选走同一个槽）。落盘 found/触发文本，配合
    // --screenshot-ui 可拍「转换图片」对话框，确认入口仍在且可用。
    else if (c.startsWith(QLatin1String("hamact:"))) {
        const QString arg = c.mid(7);
        const int sep = arg.indexOf(QLatin1Char(':'));
        const QString title = sep > 0 ? arg.left(sep) : arg;
        const QString item = sep > 0 ? arg.mid(sep + 1) : QString();
        int found = 0;
        QString hit;
        QMenu *menu = buildHamburgerMenu();
        for (QAction *a : menu->actions()) {
            if (!a->menu() || a->text() != title) {
                continue;
            }
            for (QAction *leaf : a->menu()->actions()) {
                if (leaf->isSeparator() || !leaf->text().startsWith(item)) {
                    continue;
                }
                found = 1;
                hit = leaf->text();
                leaf->trigger();
                break;
            }
            break;
        }
        menu->deleteLater();
        QFile f(QStringLiteral("Temp/hamact.txt"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << "submenu=" << title << " item=" << item << " found=" << found
               << " text=" << hit << "\n";
        }
    }
    // —— 复制与剪贴板三件 验收探针（--smoke）——
    // clipcopy:exif|path|visible|file 执行对应复制；clippaste 取图；
    // clipsettext:<txt文件> / clipsetimg:<img> / clipseturl:<file> / clipclear 注入；
    // clipdump:<out> / clipstate:<out> 落证据。文本用文件传入以避开命令行中文乱码。
    else if (c.startsWith(QLatin1String("clipcopy:"))) {
        const QString kind = c.mid(9);
        if (kind == QLatin1String("exif"))          onCopyExif();
        else if (kind == QLatin1String("path"))     onCopyImagePath();
        else if (kind == QLatin1String("visible"))  onCopyVisibleImage();
        else if (kind == QLatin1String("file"))     onCopyImageFile();
        else if (kind == QLatin1String("orig"))     onCopyToClipboard();
        // J-4 取证：复制动图当前帧，配合 clipdump 校验剪贴板里的图与当前帧一致。
        else if (kind == QLatin1String("frame"))    onCopyCurrentFrame();
    }
    else if (c == QLatin1String("clippaste")) {
        onPasteFromClipboard();
    }
    else if (c.startsWith(QLatin1String("clipsettext:"))) {
        QFile f(c.mid(12));
        if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
            QGuiApplication::clipboard()->setText(
                QString::fromUtf8(f.readAll()).trimmed());
        }
    }
    else if (c.startsWith(QLatin1String("clipsetimg:"))) {
        const QImage img(c.mid(11));
        if (!img.isNull()) {
            QGuiApplication::clipboard()->setImage(img);
        }
    }
    else if (c.startsWith(QLatin1String("clipseturl:"))) {
        const QString p = c.mid(11);
        auto *mime = new QMimeData();
        mime->setUrls({ QUrl::fromLocalFile(QFileInfo(p).absoluteFilePath()) });
        QGuiApplication::clipboard()->setMimeData(mime);
    }
    else if (c == QLatin1String("clipclear")) {
        QGuiApplication::clipboard()->clear();
    }
    else if (c.startsWith(QLatin1String("clipdump:"))) {
        QFile f(c.mid(9));
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            const QMimeData *m = QGuiApplication::clipboard()->mimeData();
            ts << "formats=" << (m ? m->formats().join(QLatin1Char(' ')) : QString()) << "\n";
            ts << "hasText=" << (m && m->hasText()) << " hasImage="
               << (m && m->hasImage()) << " hasUrls=" << (m && m->hasUrls()) << "\n";
            if (m && m->hasText()) {
                ts << "text=" << m->text().left(500) << "\n";
            }
            if (m && m->hasImage()) {
                const QImage im = qvariant_cast<QImage>(m->imageData());
                ts << "imageSize=" << im.width() << "x" << im.height() << "\n";
            }
            if (m && m->hasUrls()) {
                for (const QUrl &u : m->urls()) {
                    ts << "url=" << u.toLocalFile() << "\n";
                }
            }
        }
    }
    else if (c.startsWith(QLatin1String("clipstate:"))) {
        QFile f(c.mid(10));
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << "current=" << m_currentPath << "\n"
               << "displayed=" << m_displayedPath << "\n"
               << "hasImage=" << (!m_currentImage.isNull()) << "\n";
        }
    }
    // 浏览行为三小件验收：按 config/etc/image_editor 触发一次「用外部编辑器打开」，
    // 用于断言参数模板切分、%1 替换与无效路径回退（走的是 Ctrl+E 同一个入口）。
    else if (c == QLatin1String("editor")) {
        onOpenWithEditor();
    }
    // 浏览行为三小件验收：向画布视口投递一次真实 QKeyEvent（L/R/U/D 或 Left/Right/Up/Down）。
    // 等价于「该键没有被 QAction 快捷键吃掉」之后的送达路径；键到底还在不在
    // 快捷键表里由同一次 report 的 keys= 字段证明，两者合起来才是完整断言。
    else if (c.startsWith(QLatin1String("arrow:"))) {
        const QString d = c.mid(6).trimmed().toUpper();
        Qt::Key key = Qt::Key_unknown;
        if (d == QLatin1String("L") || d == QLatin1String("LEFT")) {
            key = Qt::Key_Left;
        } else if (d == QLatin1String("R") || d == QLatin1String("RIGHT")) {
            key = Qt::Key_Right;
        } else if (d == QLatin1String("U") || d == QLatin1String("UP")) {
            key = Qt::Key_Up;
        } else if (d == QLatin1String("D") || d == QLatin1String("DOWN")) {
            key = Qt::Key_Down;
        }
        if (key != Qt::Key_unknown && m_canvas) {
            QKeyEvent ev(QEvent::KeyPress, key, Qt::NoModifier);
            QApplication::sendEvent(m_canvas->viewport(), &ev);
        }
    }
}

// 首尾边界：所有翻页入口（胶囊、菜单、快捷键、滚轮）都走这里，规则只有一份。
//   非循环（edge_action=stop）：停在边界并提示；
//   循环（edge_action=first）：回绕，但明确告知回到了另一端；
//   询问（edge_action=ask，翻页批次 2）：弹一次确认，确认后从另一端继续，
//   取消留在当前图片；幻灯片到边界暂停，确认后恢复、取消后停止。
void MainWindow::loadPageStep(const QString &path)
{
    const bool fastRapid = !isSpreadMode()
                           && !Config::instance().decodeViewportScaled()
                           && m_seqNavClock.isValid() && m_seqNavClock.elapsed() < 250;
    m_seqNavClock.restart();
    if (fastRapid) {
        jumpTo(path);
    } else {
        loadAsync(path);
    }
}

void MainWindow::onPrev()
{
    if (!m_dir->isValid()) {
        return;
    }
    // 总览内左右翻页沿「当前显示顺序」走，只移动网格选中、不换画布图（2026-11-22）。
    if (m_overview && m_overview->isVisible()) {
        if (m_overview->stepPosition(-1)) {
            syncOverviewPage(m_overview->currentIndex());
        } else if (m_toast) {
            m_toast->showMessage(tr("已经是第一张图片"));
        }
        return;
    }
    // 双页阅览一次翻一跨页（2 张），普通浏览是 1 张；封面模式下封面页只走 1 张
    const int step = spreadBackwardStep();
    const int before = m_dir->index();
    const QString p = m_dir->advance(-step);
    if (p.isEmpty()) {
        if (Config::instance().edgeAction() == QLatin1String("ask") && askEdgeWrap(false)) {
            return;
        }
        if (m_toast) m_toast->showMessage(tr("已经是第一张图片"));
        return;
    }
    loadPageStep(p);
    playPageturnTone();
    if (before - step < 0 && m_dir->count() > 1 && m_toast) {
        m_toast->showMessage(tr("已回到最后一张图片"));
    }
}

void MainWindow::onNext()
{
    if (!m_dir->isValid()) {
        return;
    }
    // 总览内左右翻页沿「当前显示顺序」走，只移动网格选中、不换画布图（2026-11-22）。
    if (m_overview && m_overview->isVisible()) {
        if (m_overview->stepPosition(1)) {
            syncOverviewPage(m_overview->currentIndex());
        } else if (m_toast) {
            m_toast->showMessage(tr("已经是最后一张图片"));
        }
        return;
    }
    const int step = spreadForwardStep();
    const int before = m_dir->index();
    const QString p = m_dir->advance(step);
    if (p.isEmpty()) {
        if (Config::instance().edgeAction() == QLatin1String("ask") && askEdgeWrap(true)) {
            return;
        }
        if (m_toast) m_toast->showMessage(tr("已经是最后一张图片"));
        return;
    }
    loadPageStep(p);
    playPageturnTone();
    if (before + step >= m_dir->count() && m_dir->count() > 1 && m_toast) {
        m_toast->showMessage(tr("已回到第一张图片"));
    }
}

// 首尾「询问」的唯一实现（派单 HDR入口与设置功能缺口 第二批）。
// 手动向前/向后翻到边界时询问是否循环：确认=从另一端继续；取消=留在当前。
// 单图目录直接停住不弹；连续触发只出现一次确认（m_edgeAskBusy 挡重入）。
// 幻灯片到边界先暂停计时器，确认后恢复，取消后停止放映。
bool MainWindow::askEdgeWrap(bool forward)
{
    if (m_edgeAskBusy || !m_dir || !m_dir->isValid() || m_dir->count() <= 1) {
        return false;
    }
    const bool slideshowPaused = m_slideshow && m_slideshowTimer
                                 && m_slideshowTimer->isActive();
    if (slideshowPaused) {
        m_slideshowTimer->stop();
    }
    m_edgeAskBusy = true;
    QMessageBox box(this);
    box.setIcon(QMessageBox::Question);
    box.setWindowTitle(tr("首尾翻页"));
    box.setText(forward ? tr("已经是最后一张图片。要转到第一张继续吗？")
                        : tr("已经是第一张图片。要转到最后一张继续吗？"));
    QPushButton *yes = box.addButton(tr("继续(&C)"), QMessageBox::YesRole);
    QPushButton *no = box.addButton(tr("停止(&S)"), QMessageBox::NoRole);
    box.setDefaultButton(no);
    box.exec();
    m_edgeAskBusy = false;
    const bool confirmed = box.clickedButton() == yes;
    if (confirmed) {
        // 与「循环」档同语义回绕：双页配对也按 first 档的落点（0 / 末张）。
        m_dir->setIndex(forward ? 0 : m_dir->count() - 1);
        jumpTo(m_dir->current());
        playPageturnTone();
        if (m_toast) {
            m_toast->showMessage(forward ? tr("已回到第一张图片")
                                         : tr("已回到最后一张图片"));
        }
        if (slideshowPaused) {
            m_slideshowTimer->start();
        }
    } else if (slideshowPaused) {
        // 取消：幻灯片停止（不是继续暂停）。走勾选态让菜单同步。
        if (actSlideshow) {
            actSlideshow->setChecked(false);
        } else {
            setSlideshow(false);
        }
    }
    return confirmed;
}

// 10 张跳转：边界 clamp 停住（原版 CMD_PREV10/NEXT10 语义）；已在边界再跳
// 按首尾规则处理——ask 档弹询问（与单张翻页同一入口），其余档提示停住。
void MainWindow::onPrev10()
{
    if (qEnvironmentVariableIsSet("SOLEVIEW_PERF") || qEnvironmentVariableIsSet("QUIKVIEW_PERF")) { qWarning("PERF onPrev10 fired"); }
    const QString p = m_dir->prev10();
    if (!p.isEmpty()) {
        loadAsync(p);
    } else if (m_dir->isValid()) {
        if (Config::instance().edgeAction() == QLatin1String("ask") && askEdgeWrap(false)) {
            return;
        }
        m_toast->showMessage(tr("已经是第一张图片"));
    }
}

void MainWindow::onNext10()
{
    if (qEnvironmentVariableIsSet("SOLEVIEW_PERF") || qEnvironmentVariableIsSet("QUIKVIEW_PERF")) { qWarning("PERF onNext10 fired"); }
    const QString p = m_dir->next10();
    if (!p.isEmpty()) {
        loadAsync(p);
    } else if (m_dir->isValid()) {
        if (Config::instance().edgeAction() == QLatin1String("ask") && askEdgeWrap(true)) {
            return;
        }
        m_toast->showMessage(tr("已经是最后一张图片"));
    }
}

void MainWindow::onFirst()
{
    if (m_dir->count() > 0) {
        m_dir->setIndex(0);
        jumpTo(m_dir->current());
    }
}

void MainWindow::onLast()
{
    if (m_dir->count() > 0) {
        m_dir->setIndex(m_dir->count() - 1);
        jumpTo(m_dir->current());
    }
}

// 同级含图文件夹列表（名称序）。边界 = 列表首/尾。
QStringList MainWindow::listSiblingFolders()
{
    if (m_currentPath.isEmpty()) {
        return {};
    }
    // 当前图所在目录的父目录，其下各子目录即「同级文件夹」
    QDir parent = QFileInfo(m_currentPath).dir();
    if (!parent.cdUp()) {
        return {};
    }
    const QStringList dirs = parent.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Readable,
                                              QDir::Name | QDir::LocaleAware);
    QStringList out;
    out.reserve(dirs.size());
    for (const QString &d : dirs) {
        const QString abs = parent.absoluteFilePath(d);
        if (!listImagesInDir(abs).isEmpty()) {
            out << abs;
        }
    }
    return out;
}

void MainWindow::onNextFolder()
{
    const QStringList folders = listSiblingFolders();
    if (folders.isEmpty()) {
        return;
    }
    const int i = folders.indexOf(QFileInfo(m_currentPath).absolutePath());
    if (i < 0 || i >= folders.size() - 1) {
        m_toast->showMessage(tr("已是最后一个文件夹"));
        return;
    }
    const QString target = folders.at(i + 1);
    const QStringList files = listImagesInDir(target);
    if (files.isEmpty()) {
        return;
    }
    m_toast->showMessage(tr("下一个文件夹：") + QFileInfo(target).fileName());
    openFile(files.first());
}

void MainWindow::onPrevFolder()
{
    const QStringList folders = listSiblingFolders();
    if (folders.isEmpty()) {
        return;
    }
    const int i = folders.indexOf(QFileInfo(m_currentPath).absolutePath());
    if (i <= 0) {
        m_toast->showMessage(tr("已是第一个文件夹"));
        return;
    }
    const QString target = folders.at(i - 1);
    const QStringList files = listImagesInDir(target);
    if (files.isEmpty()) {
        return;
    }
    m_toast->showMessage(tr("上一个文件夹：") + QFileInfo(target).fileName());
    openFile(files.first());
}

void MainWindow::onSort(int mode)
{
    m_dir->setSort(mode);
    Config::instance().settings().setValue(QStringLiteral("config/sort_mode"), mode);
    if (m_currentPath.isEmpty() || !m_dir->isValid()) {
        return;
    }
    // 包内条目：排序作用在中央目录条目上（QCollator 数字模式的自然排序），
    // 重排后仍停在当前这张（派单 §五.1）
    if (ArchiveStore::isEntryPath(m_currentPath)) {
        const auto idx = DirectoryLoader::buildIndexArchive(
            ArchiveStore::archivePathOf(m_currentPath),
            ArchiveStore::entryNameOf(m_currentPath), m_dir->sort(),
            m_dir->sortDescending());
        if (m_dir->applyIndex(idx)) {
            m_browser->setFiles(m_dir->files(), m_dir->index());
            if (m_overview) {
                m_overview->setFiles(m_dir->files(), m_dir->index());
            }
            jumpTo(m_currentPath);
        }
        return;
    }
    if (m_dir->open(m_currentPath)) {
        m_browser->setFiles(m_dir->files(), m_dir->index());
        if (m_overview) {
            m_overview->setFiles(m_dir->files(), m_dir->index());
        }
        jumpTo(m_currentPath);
    }
}

void MainWindow::onSortDescending(bool on)
{
    m_dir->setSortDescending(on);
    Config::instance().settings().setValue(QStringLiteral("config/sort_desc"), on);
    if (m_currentPath.isEmpty() || !m_dir->isValid()) {
        return;
    }
    if (ArchiveStore::isEntryPath(m_currentPath)) {
        const auto idx = DirectoryLoader::buildIndexArchive(
            ArchiveStore::archivePathOf(m_currentPath),
            ArchiveStore::entryNameOf(m_currentPath), m_dir->sort(),
            m_dir->sortDescending());
        if (m_dir->applyIndex(idx)) {
            m_browser->setFiles(m_dir->files(), m_dir->index());
            if (m_overview) {
                m_overview->setFiles(m_dir->files(), m_dir->index());
            }
            jumpTo(m_currentPath);
        }
        return;
    }
    if (m_dir->open(m_currentPath)) {
        m_browser->setFiles(m_dir->files(), m_dir->index());
        if (m_overview) {
            m_overview->setFiles(m_dir->files(), m_dir->index());
        }
        jumpTo(m_currentPath);
    }
}

void MainWindow::setSlideshow(bool on)
{
    m_slideshow = on;
    if (on) {
        m_slideshowTimer->start();
        m_toast->showMessage(tr("幻灯片放映：开"));
    } else {
        m_slideshowTimer->stop();
        m_toast->showMessage(tr("幻灯片放映：停"));
    }
}

void MainWindow::onSlideshow() { setSlideshow(!m_slideshow); }

// Ctrl+0：停止放映（勾选态经由 actSlideshow toggled 回到 setSlideshow(false)）
void MainWindow::onSlideshowStop()
{
    if (m_slideshow) {
        actSlideshow->setChecked(false);
    }
}

// Ctrl+1..9：记住间隔并开始放映（已在放映则只换节奏）
void MainWindow::onSlideshowInterval(int sec)
{
    Config::instance().settings().setValue(QStringLiteral("config/slideshow_interval_ms"),
                                           sec * 1000);
    m_slideshowTimer->setInterval(sec * 1000);
    if (m_slideshow) {
        m_slideshowTimer->start();
    } else {
        actSlideshow->setChecked(true);
    }
}

// Ctrl+Alt+PageUp/Down：随机跳转。向后 = 只在当前位置之后取（越界回绕到前段），
// 向前对称；与原版 MENUSTR_PAGEMOVE_RAND_* 语义一致。
void MainWindow::onJumpRandom(bool forward)
{
    const int n = m_dir->count();
    if (n < 2) {
        return;
    }
    const int cur = m_dir->index();
    int lo = 0;
    int hi = n - 1;
    if (forward) {
        lo = cur + 1;
        if (lo > hi) {
            lo = 0;
            hi = cur - 1;
        }
    } else {
        hi = cur - 1;
        if (hi < lo) {
            lo = cur + 1;
            hi = n - 1;
        }
    }
    if (hi < lo) {
        return;
    }
    const int target = lo + QRandomGenerator::global()->bounded(hi - lo + 1);
    m_dir->setIndex(target);
    jumpTo(m_dir->current());
}

// 幻灯片翻页 tick：随机模式跳到不同于当前的随机张（count>1），否则顺序下一张
void MainWindow::onSlideshowTick()
{
    if (m_slideshowRandom && m_dir->count() > 1) {
        int i = m_dir->index();
        while (i == m_dir->index()) {
            i = QRandomGenerator::global()->bounded(m_dir->count());
        }
        m_dir->setIndex(i);
        loadAsync(m_dir->current());
    } else {
        onNext();
    }
}

// ---------------------------------------------------------------------------
// 帧导航
// ---------------------------------------------------------------------------

void MainWindow::onNextFrame()
{
    stopAnimation();    // 手动翻帧后暂停自动播放，不自动恢复（需求硬规则）
    const QImage img = m_frames->nextFrame();
    if (img.isNull()) {
        return;
    }
    showAnimFrame(img);
    updateInfoOverlay();
    syncPlayBarState();
}

void MainWindow::onPrevFrame()
{
    stopAnimation();
    const QImage img = m_frames->prevFrame();
    if (img.isNull()) {
        return;
    }
    showAnimFrame(img);
    updateInfoOverlay();
    syncPlayBarState();
}

// 播放/暂停统一入口：按钮、空格、菜单命令都走这里，播放钮图标与可访问状态由此同步。
void MainWindow::onPlayPause()
{
    if (!m_frames || !m_frames->hasFrames() || !m_frames->animatable()) {
        return;
    }
    if (m_animPlaying) {
        stopAnimation();
        m_toast->showMessage(tr("已暂停 · 空格继续"));
    } else {
        startAnimation();
        m_toast->showMessage(tr("GIF 播放中 · 空格暂停"));
    }
    syncPlayBarState();
}

void MainWindow::onFirstFrame()
{
    stopAnimation();
    if (!m_frames || m_frames->frameCount() < 2) {
        return;
    }
    const QImage img = m_frames->frameAt(0);
    if (img.isNull()) {
        return;
    }
    showAnimFrame(img);
    updateInfoOverlay();
    syncPlayBarState();
}

void MainWindow::onLastFrame()
{
    stopAnimation();
    if (!m_frames || m_frames->frameCount() < 2) {
        return;
    }
    const QImage img = m_frames->frameAt(m_frames->frameCount() - 1);
    if (img.isNull()) {
        return;
    }
    showAnimFrame(img);
    updateInfoOverlay();
    syncPlayBarState();
}

// 滑条定位（0-based）：拖动即暂停，松手定位到目标帧并保持暂停；点播放从该帧继续。
void MainWindow::onSeekFrame(int index)
{
    stopAnimation();
    if (!m_frames) {
        return;
    }
    const int total = m_frames->frameCount();
    if (total < 2) {
        return;
    }
    const int clamped = qBound(0, index, total - 1);
    const QImage img = m_frames->frameAt(clamped);
    if (img.isNull()) {
        return;
    }
    showAnimFrame(img);
    updateInfoOverlay();
    syncPlayBarState();
}

// 当前图是否该出播放栏：多帧且可播、非双页阅览、设置「动画播放控制」开关打开。
bool MainWindow::playBarEligible() const
{
    if (!m_frames || !m_frames->hasFrames() || !m_frames->animatable()) {
        return false;
    }
    if (isSpreadMode()) {
        return false;
    }
    // 与底部信息行帧号共用 view/show_anim_control 开关（运行态覆盖优先）。
    const bool show = m_liveAnimControlOverrideSet
                          ? m_liveAnimControlOverride
                          : Config::instance().showAnimControl();
    return show;
}

// 把当前帧号 / 总帧数 / 播放状态推给播放栏；不 eligible 时收起并清零旧帧状态。
void MainWindow::syncPlayBarState()
{
    if (!m_playBar) {
        return;
    }
    if (!playBarEligible()) {
        m_playBar->setState(0, 0, false);
        m_playBar->hide();
        return;
    }
    m_playBar->setState(m_frames->frameIndex(), m_frames->frameCount(), m_animPlaying);
    // 窄档由「更多」菜单接管播放/暂停与逐帧，播放栏不得被状态同步重新唤出。
    const bool narrowDock = m_control && m_control->tierLevel() == 2;
    const bool wasVisible = m_playBar->isVisible();
    m_playBar->setVisible(!narrowDock && (!m_pictureBorderless || m_dockVisible));
    // 帧表由后台异步打开（D1-2b）：到达时窗口通常不会再收到 resize，播放栏会
    // 带着构造时的默认几何（100×40）贴在左上角。刚显示出来、或几何还是默认值时
    // 补一次重排；几何正常后不再每次状态同步都重排（播放中每帧都会走到这里）。
    const bool staleGeometry = m_playBar->width() != m_playBar->preferredWidth();
    if (m_playBar->isVisible() && (!wasVisible || staleGeometry)) {
        layoutPlayBar();
    }
}

// 播放栏几何：底栏展开时贴其上方 8px；收起时与浏览器同为 16px 底边距。
// 底栏显隐切换（锁定 / 热区 / 总览）走 setDockVisible 统一回到这里重排。
void MainWindow::layoutPlayBar()
{
    if (!m_playBar) {
        return;
    }
    if (!playBarEligible()) {
        m_playBar->hide();
        return;
    }
    // 窄档：底岛只剩上一张/下一张/更多，播放栏整体让位——播放、暂停与逐帧
    // 走「更多」菜单，避免两条浮动控件在 240px 级窗口里互相压住。
    if (m_control && m_control->tierLevel() == 2) {
        m_playBar->hide();
        return;
    }
    m_playBar->setVisible(!m_pictureBorderless || m_dockVisible);
    const int pw = m_playBar->preferredWidth();
    const int ph = m_playBar->height();
    // 用目标态 m_dockVisible 判定：setDockVisible 内先排播放栏、相位随后才置位，
    // 读相位会拿到上一轮的旧状态（锁定/热区切换瞬间播放栏落错锚点）。
    const int py = (m_control && m_dockVisible)
                       ? m_control->y() - 8 - ph
                       : height() - 16 - ph;
    const int px = qMax(0, (width() - pw) / 2);
    m_playBar->setGeometry(px, py, pw, ph);
    m_playBar->raise();
}

// ---------------------------------------------------------------------------
// 动图自动播放（P0：GIF）
// ---------------------------------------------------------------------------

// 动画帧上屏。不能走 ImageCanvas::setPixmap——那会 fitToWindow() 重置缩放，
// 用户播放中一缩放就被打回适合窗口。走 replacePixmapInPlace 原地换图：
// 自动播放中同尺寸帧不重建 scene，缩放比例、平移位置、浏览方式原样保留；
// 帧尺寸变化或手动翻帧时由接口内部回退保视图路径。
void MainWindow::showAnimFrame(const QImage &img)
{
    // GIF 透明底色（键 "config/imageproc/gif_transparent"）：帧与首帧走同一铺底，
    // 否则底部黑区会随播放忽隐忽现。
    const bool gifPath = !m_currentPath.isEmpty()
                         && QFileInfo(m_currentPath).suffix().compare(QLatin1String("gif"),
                                                                     Qt::CaseInsensitive) == 0;
    const QImage display = gifPath ? applyGifBackdrop(img) : img;
    m_currentImage = display;
    // 逐帧上屏走原地换图：自动播放中（m_animPlaying）同尺寸帧不重建 scene，
    // 视图/裁剪/叠加层原样保住；帧尺寸变化或手动翻帧时由接口内部回退保视图路径。
    m_canvas->replacePixmapInPlace(QPixmap::fromImage(display), m_animPlaying);
}

// "0" 默认调色板 = 不铺底，透明区透出画布底色；1/2/3 = 白/黑/固定中灰；
// 4 = 自定义颜色（翻页批次 2，2026-11-20）：取色器选色存
// imageproc/gif_custom_color，只影响显示铺底，源文件/复制/导出保持原透明。
QImage MainWindow::applyGifBackdrop(const QImage &img) const
{
    // 即时档位优先：设置页先下运行态再写盘，重绘必须按「刚切的那一档」铺底，
    // 否则选完档当屏仍按旧底色，只有下一帧/下次开图才变（假即时）。
    const int mode = m_liveGifTransparent >= 0 ? m_liveGifTransparent
                                               : Config::instance().gifTransparent();
    if (mode <= 0 || !img.hasAlphaChannel()) {
        return img;
    }
    const QColor bg = (mode == 1) ? QColor(Qt::white)
                     : (mode == 2) ? QColor(Qt::black)
                     : (mode == 4) ? Config::instance().gifCustomColor()
                                   : QColor(128, 128, 128);
    QImage out(img.size(), QImage::Format_ARGB32_Premultiplied);
    out.fill(bg);
    QPainter p(&out);
    p.drawImage(0, 0, img);
    p.end();
    return out;
}

// GIF 背景即时重绘（翻页批次 2）：设置页改铺底档/自定义色时，按新背景重铺
// 当前帧（动画取帧导航器当前帧，静态取源图），再走统一渲染管线补反相/Gamma/
// 滤镜，缩放/平移保持不动。非 GIF 当前图不做任何事。
void MainWindow::redrawGifBackdrop()
{
    if (!m_canvas || m_currentPath.isEmpty()) {
        return;
    }
    if (QFileInfo(m_currentPath).suffix().toLower() != QLatin1String("gif")) {
        return;
    }
    QImage base;
    if (m_frames && m_frames->hasFrames()) {
        base = m_frames->frameAt(m_frames->frameIndex());
    }
    if (base.isNull()) {
        base = m_sourceImage;
    }
    if (base.isNull()) {
        return;
    }
    m_originalImage = applyGifBackdrop(base);
    applyAdjustments(m_canvas->viewCenterNormalized());
}

void MainWindow::startAnimation()
{
    if (m_animPlaying || !m_frames || !m_frames->hasFrames() || !m_frames->animatable()) {
        return;
    }
    m_animPlaying = true;
    m_animClock.start();
    m_animNextDeadline = 0;
    m_animTraceMs.clear();
    m_animTraceDelay.clear();
    m_animBehind = 0;
    m_animTimer->start(1);
    syncPlayBarState();
}

void MainWindow::stopAnimation()
{
    m_animPlaying = false;
    if (m_animTimer) {
        m_animTimer->stop();
    }
    syncPlayBarState();
}

// 单发定时器 tick：推一帧、按文件自带延迟重设下一次间隔。
// 硬规则：帧延迟读 QImageReader::nextImageDelay()（FrameNavigator 已在
// read() 前记录）；累计误差用绝对时间点校正，绝不允许每帧 sleep 固定值。
void MainWindow::animationTick()
{
    if (!m_animPlaying || !m_frames || !m_frames->hasFrames()) {
        return;
    }
    const QImage img = m_frames->nextFrame();
    if (img.isNull()) {
        // 解码失败就停，不许空转烧 CPU
        stopAnimation();
        return;
    }
    showAnimFrame(img);
    updateInfoOverlay();
    syncPlayBarState();
    int delay = m_frames->lastDelay();
    if (delay <= 10) {
        delay = 100;    // 0/超短延迟按 GIF 惯例当 100ms，防 busy-loop
    }
    m_animNextDeadline += delay;
    const qint64 now = m_animClock.elapsed();
    if (m_animNextDeadline < now) {
        // 落后已超过一个周期（解码/绘制太慢）：放弃追帧重新对齐，
        // 避免「连发补偿」变成全速空转。
        m_animNextDeadline = now + delay;
        ++m_animBehind;
    }
    // 播放探针：逐帧记账（时刻 / 延迟），animreport 落盘统计丢帧与卡顿。
    m_animTraceMs.append(now);
    m_animTraceDelay.append(delay);
    m_animTimer->start(int(qMax<qint64>(1, m_animNextDeadline - now)));
}

// ---------------------------------------------------------------------------
// 编辑
// ---------------------------------------------------------------------------

// 原地旋转：保留当前缩放比例与「视口中心看到的那一点」，转完后这一点仍在
// 视口中心，所以图像不会跳位、也不会被悄悄退回适配窗口。
void MainWindow::rotateImage(int degrees)
{
    if (m_sourceImage.isNull() || !m_canvas) {
        return;
    }
    if (guardPreviewPixels(tr("旋转"))) {
        return;
    }
    const QPointF n = m_canvas->viewCenterNormalized();

    // 净角度累加后取模：反复转 90° 四次回到 0，且每次都从**源图**重算，
    // 不会在已经转过的图上再转（那样重采样损失会一遍遍叠上去）。
    m_netRotation = ((m_netRotation + degrees) % 360 + 360) % 360;

    // 方向标签增量合成：文件原方向 × 本次屏幕变换。应用内「右转」= 屏幕顺时针 90°。
    if (degrees == 90) {
        m_composedOrientation = RotateLossless::composeRotateCw(m_composedOrientation);
    } else if (degrees == -90) {
        m_composedOrientation = RotateLossless::composeRotateCcw(m_composedOrientation);
    } else if (degrees == 180 || degrees == -180) {
        m_composedOrientation = RotateLossless::composeRotate180(m_composedOrientation);
    }

    // 归一化锚点跟着画布一起转：顺 90°(u,v)→(1-v,u)，逆 90°(u,v)→(v,1-u)
    QPointF anchor = n;
    if (degrees == 90) {
        anchor = QPointF(1.0 - n.y(), n.x());
    } else if (degrees == -90) {
        anchor = QPointF(n.y(), 1.0 - n.x());
    } else if (degrees == 180 || degrees == -180) {
        anchor = QPointF(1.0 - n.x(), 1.0 - n.y());
    }
    m_rotateSavePending = true;   // #6：本次 rebuild 落地后按模式决定待保存 / 自动写回
    rebuildFromSource(anchor);
}

// 从源图重新应用「净旋转 + 翻转」，再走一遍反相 / Gamma / 图片效果，最后保视图刷新。
// 所有几何类操作（旋转、翻转、不旋转）都收敛到这一个入口，规则只有一份。
void MainWindow::rebuildFromSource(const QPointF &anchor)
{
    if (m_sourceImage.isNull() || !m_canvas) {
        return;
    }
    QTransform t;
    t.rotate(m_netRotation);
    if (m_flipH) {
        t.scale(-1, 1);   // 屏幕方向左右镜像
    }
    if (m_flipV) {
        t.scale(1, -1);
    }
    m_originalImage = m_sourceImage.transformed(t);
    onGeometryChanged();   // #6：按三模式处理待写回变更；写回成功会把源图与净角度归位
    m_effect = 0;
    if (actEffectNone) {
        actEffectNone->setChecked(true);
    }
    applyAdjustments(anchor);
    updateInfoOverlay();
}

// 不旋转：清空所有几何变换，回到文件原始像素
void MainWindow::resetGeometry()
{
    if (m_sourceImage.isNull() || !m_canvas) {
        return;
    }
    if (guardPreviewPixels(tr("旋转复位"))) {
        return;
    }
    if (m_netRotation == 0 && !m_flipH && !m_flipV) {
        if (m_toast) {
            m_toast->showMessage(tr("图像未旋转"));
        }
        return;
    }
    m_netRotation = 0;
    m_flipH = false;
    m_flipV = false;
    m_composedOrientation = m_fileOrientation ? m_fileOrientation : 1;
    m_rotateSavePending = true;   // 旋回原方向（净变换归零）：落地后清待保存状态
    rebuildFromSource(QPointF(0.5, 0.5));
}

void MainWindow::onRotateLeft()
{
    rotateImage(-90);
}

void MainWindow::onRotateRight()
{
    rotateImage(90);
}

void MainWindow::onFlipH()
{
    if (m_sourceImage.isNull()) {
        return;
    }
    if (guardPreviewPixels(tr("翻转"))) {
        return;
    }
    const QPointF n = m_canvas->viewCenterNormalized();
    m_flipH = !m_flipH;
    m_composedOrientation = RotateLossless::composeFlipH(m_composedOrientation);
    // 屏幕左右镜像：锚点的 u 跟着翻，v 不动
    m_rotateSavePending = true;
    rebuildFromSource(QPointF(1.0 - n.x(), n.y()));
}

void MainWindow::onFlipV()
{
    if (m_sourceImage.isNull()) {
        return;
    }
    if (guardPreviewPixels(tr("翻转"))) {
        return;
    }
    const QPointF n = m_canvas->viewCenterNormalized();
    m_flipV = !m_flipV;
    m_composedOrientation = RotateLossless::composeFlipV(m_composedOrientation);
    m_rotateSavePending = true;
    rebuildFromSource(QPointF(n.x(), 1.0 - n.y()));
}

// #6 几何操作落地后的三模式分派：
//   仅预览  —— 不探写回，待保存状态清除；
//   手动    —— 置待保存，底栏出独立「无损保存」按钮，点击才写回；
//   自动    —— 置待保存（失败保留重试入口），立即尝试写回；成功静默，失败轻提示。
void MainWindow::onGeometryChanged()
{
    // 净变换归零（含翻转）：待保存状态清除。
    if (m_netRotation == 0 && !m_flipH && !m_flipV) {
        m_rotateSavePending = false;
        updateSavePendingUi();
        return;
    }
    const auto mode = static_cast<RotateLossless::Mode>(Config::instance().rotateSaveMode());
    if (mode == RotateLossless::Mode::PreviewOnly) {
        m_rotateSavePending = false;
        updateSavePendingUi();
        return;
    }
    m_rotateSavePending = true;
    updateSavePendingUi();
    if (mode == RotateLossless::Mode::Auto) {
        trySaveLossless();
    }
}

void MainWindow::updateSavePendingUi()
{
    if (m_control) {
        m_control->setSavePending(m_rotateSavePending);
    }
}

// 手动按钮 / 自动模式共用的无损写回入口。只改方向元数据，绝不重编码压缩数据；
// 写回成功把当前预览像素作为新基线源图、净变换归零；失败保留预览角度与重试入口。
void MainWindow::trySaveLossless()
{
    if (m_currentPath.isEmpty() || m_sourceImage.isNull()) {
        return;
    }
    if (guardPreviewPixels(tr("无损保存"))) {
        return;
    }
    const RotateLossless::Probe probe = RotateLossless::probe(m_currentPath);
    if (!probe.supported) {
        if (!m_autoSaveSkipSeen.contains(probe.reason)) {
            m_autoSaveSkipSeen.insert(probe.reason);
            if (m_toast) {
                m_toast->showMessage(tr("当前格式不支持无损旋转保存，仅保留预览"),
                                      Chrome::Toast::Tone::Warning);
            }
        }
        // 不支持：保持预览角度；待保存状态保留，按钮作为重试入口不收起。
        return;
    }
    QString err;
    const bool ok = RotateLossless::writeOrientation(m_currentPath, m_composedOrientation, err);
    if (ok) {
        m_sourceImage = m_originalImage;
        m_fileOrientation = m_composedOrientation;
        m_netRotation = 0;
        m_flipH = false;
        m_flipV = false;
        m_composedOrientation = m_fileOrientation ? m_fileOrientation : 1;
        m_rotateSavePending = false;
        m_autoSaveSkipSeen.clear();
        updateSavePendingUi();
        if (m_metadata) {
            m_metadata->showImage(m_currentPath, m_originalImage);
        }
        const auto mode = static_cast<RotateLossless::Mode>(Config::instance().rotateSaveMode());
        // 自动模式成功静默无提示；手动模式给一次成功反馈。
        if (m_toast && mode == RotateLossless::Mode::Manual) {
            m_toast->showMessage(tr("已无损保存回原文件"), Chrome::Toast::Tone::Success);
        }
    } else {
        if (m_toast) {
            m_toast->showMessage(tr("无损保存失败：%1").arg(err), Chrome::Toast::Tone::Warning);
        }
        m_rotateSavePending = true;   // 失败保留重试入口
        updateSavePendingUi();
    }
}

void MainWindow::onEffect(int mode)
{
    if (guardPreviewPixels(tr("图片效果"))) {
        return;
    }
    m_effect = mode;
    applyEffect();
}

void MainWindow::applyEffect()
{
    applyAdjustments(m_canvas ? m_canvas->viewCenterNormalized() : QPointF(0.5, 0.5));
}

// 统一渲染管线：m_originalImage（几何已就位）→ 反相 → Gamma → 减淡/锐化 → 画布。
// 顺序固定，每一步都读上一步的副本、不写回 m_originalImage，
// 所以反复切换（反相开关几十次、Gamma 拖着滑）不会累积误差或越调越糊。
void MainWindow::applyAdjustments(const QPointF &anchor)
{
    if (m_originalImage.isNull()) {
        return;
    }
    // 最后一道防线：预览/总览未装源时，任何像素派生都不得覆盖画面。
    if (previewPixelsPending()) {
        return;
    }
    QImage img = m_originalImage;
    if (m_negative) {
        img = applyNegative(img);
    }
    if (!qFuzzyCompare(m_gamma, 1.0)) {
        img = applyGamma(img, m_gamma);
    }
    switch (m_effect) {
    case 1:
        img = applySoften(img);
        break;
    case 2:
        img = applySharpen(applySoften(img));
        break;
    default:
        break;
    }
    m_currentImage = img;
    if (!m_canvas) {
        return;
    }
    m_canvas->setPixmapPreservingView(QPixmap::fromImage(m_currentImage), anchor,
                                      m_canvas->zoom(), m_canvas->isFitToWindow(),
                                      m_canvas->isFitToWidth());
}

void MainWindow::onNegative()
{
    if (m_originalImage.isNull() || !m_canvas) {
        return;
    }
    if (guardPreviewPixels(tr("反色"))) {
        return;
    }
    m_negative = !m_negative;
    applyAdjustments(m_canvas->viewCenterNormalized());
    if (m_toast) {
        m_toast->showMessage(m_negative ? tr("反色：开") : tr("反色：关"),
                             Chrome::Toast::Tone::Info);
    }
}

void MainWindow::onGamma()
{
    if (m_originalImage.isNull() || !m_canvas) {
        return;
    }
    if (guardPreviewPixels(tr("Gamma 调整"))) {
        return;
    }
    GammaDialog dlg(m_gamma, this);
    // 拖动滑块实时预览：直接改 m_gamma 再重算，取消时回滚原值。
    const qreal before = m_gamma;
    connect(&dlg, &GammaDialog::valueChanged, this, [this](qreal g) {
        m_gamma = g;
        applyAdjustments(m_canvas->viewCenterNormalized());
    });
    if (dlg.exec() != QDialog::Accepted) {
        m_gamma = before;
        applyAdjustments(m_canvas->viewCenterNormalized());
        return;
    }
    m_gamma = dlg.value();
    applyAdjustments(m_canvas->viewCenterNormalized());
    if (m_toast) {
        m_toast->showMessage(qFuzzyCompare(m_gamma, 1.0)
                                 ? tr("Gamma 补偿：已还原")
                                 : tr("Gamma 补偿：%1").arg(m_gamma, 0, 'f', 2));
    }
}

// 拉伸小图像（原版 Z）：只影响「适合窗口」——开启后小于窗口的图会等比放大填满。
void MainWindow::onStretchSmall(bool on)
{
    Config::instance().settings().setValue(QStringLiteral("config/stretch_small"), on);
    if (m_canvas) {
        m_canvas->setStretchSmall(on);
    }
    if (m_toast) {
        m_toast->showMessage(on ? tr("拉伸小图像：开") : tr("拉伸小图像：关"));
    }
}

// Z：拉伸小图开关（同步勾选态；具体行为在 onStretchSmall）
void MainWindow::onToggleStretchSmall()
{
    onStretchSmall(!Config::instance().stretchSmall());
    actStretchSmall->setChecked(Config::instance().stretchSmall());
}

void MainWindow::setInterpolationMode(const QString &mode)
{
    int m = 1;
    if (mode == QLatin1String("bilinear")) {
        m = 0;
    } else if (mode == QLatin1String("lanczos")) {
        m = 2;
    }
    m_interpMode = m;
    if (m_canvas) {
        m_canvas->setInterpolationMode(m);
    }
    Config::instance().settings().setValue(QStringLiteral("config/interpolation"), mode);
    // 双向桥：设置页「插值算法」下拉绑的是 config/imageproc/interpolate（"0"/"1"/"2"），
    // 菜单切插值后必须同步写回，否则设置页回显的还是旧档位（bicubic→1、lanczos→2）。
    Config::instance().settings().setValue(QStringLiteral("config/imageproc/interpolate"),
                                           QString::number(m));
    if (actInterpFast) {
        actInterpFast->setChecked(m == 0);
    }
    if (actInterpSmooth) {
        actInterpSmooth->setChecked(m == 1);
    }
    if (actInterpLanczos) {
        actInterpLanczos->setChecked(m == 2);
    }
}

void MainWindow::resetEffect()
{
    m_originalImage = m_currentImage;
    m_effect = 0;
    if (actEffectNone) {
        actEffectNone->setChecked(true);
    }
}

// 锁定缩放（原版 TEXT_MSG_ZOOMFIX_ON/OFF）：开启后翻页不做适配，沿用同一比例。
// 和「适合窗口」是互斥的两条路：锁定时改窗口尺寸也不会重算，符合「锁定」的直觉。
void MainWindow::toggleZoomLock()
{
    m_zoomLocked = !m_zoomLocked;
    if (m_zoomLocked) {
        // 开锁瞬间记住当前缩放方式，锁定期间不再被改写（双页维度不参与）。
        if (m_zoomModeBeforeLock < 0) {
            m_zoomModeBeforeLock = m_zoomMode;
        }
    } else {
        // 解锁还原：没有记录（例如启动时配置就是锁定态）则回到「适合窗口」。
        m_zoomMode = (m_zoomModeBeforeLock >= 0) ? m_zoomModeBeforeLock : 1;
        m_zoomModeBeforeLock = -1;
        syncViewModeActions();
        updateShowModeIcon();
    }
    Config::instance().settings().setValue(QStringLiteral("config/zoom_fix"), m_zoomLocked);
    if (m_toast) {
        m_toast->showMessage(m_zoomLocked ? tr("锁定缩放：开") : tr("锁定缩放：关"));
    }
}

// 选择图片（原版 MENUSTR_PAGESELECT / Enter）：按序号跳到序列里的某一张。
void MainWindow::onLocateFile()
{
    if (m_currentPath.isEmpty())
        return;

    // 包内图片没有独立的资源管理器条目，定位到实际存在的压缩包。
    const QString archivePath = ArchiveStore::archivePathOf(m_currentPath);
    const QFileInfo file(archivePath.isEmpty() ? m_currentPath : archivePath);
#ifdef Q_OS_WIN
    const QString nativePath = QDir::toNativeSeparators(file.absoluteFilePath());
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (SUCCEEDED(initialized) || initialized == RPC_E_CHANGED_MODE) {
        PIDLIST_ABSOLUTE item = nullptr;
        HRESULT result = SHParseDisplayName(reinterpret_cast<LPCWSTR>(nativePath.utf16()),
                                            nullptr, &item, 0, nullptr);
        if (SUCCEEDED(result))
            result = SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
        CoTaskMemFree(item);
        if (SUCCEEDED(initialized))
            CoUninitialize();
        if (SUCCEEDED(result))
            return;
    }
#endif
    QDesktopServices::openUrl(QUrl::fromLocalFile(file.absolutePath()));
}

void MainWindow::onPageSelect()
{
    if (!m_dir || !m_dir->isValid() || m_dir->count() <= 1) {
        if (m_toast) {
            m_toast->showMessage(tr("当前目录没有可跳转的图片序列"),
                                 Chrome::Toast::Tone::Info);
        }
        return;
    }
    bool ok = false;
    const int cur = m_dir->index() + 1;
    const int total = m_dir->count();
    const int n = QInputDialog::getInt(this, tr("选择图片"),
                                       tr("跳到第几张（共 %1 张）：").arg(total),
                                       cur, 1, total, 1, &ok);
    if (!ok || n == cur) {
        return;
    }
    m_dir->setIndex(n - 1);
    const QString p = m_dir->current();
    if (!p.isEmpty()) {
        jumpTo(p);
    }
}

// 编辑书签（F3）：列出已存书签，支持打开 / 删除选中 / 全部删除。
// 2026-11-22 第 4 批（弹窗统一）：原先是「原生标题栏 + QDialogButtonBox」的裸 QDialog，
// 和图片转换 / Gamma 两套骨架不是一回事（没有自绘标题栏、没有底栏分隔、危险动作与
// 主操作同等重量、"Close" 还是英文）。现改为 UiShell::DialogShell 外壳：
//   · 标题栏 43px（→ 与其它二级界面同高同字）；
//   · 主体：说明行 +（右侧）条数 + 书签列表；
//   · 底栏：左「全部删除」(危险文字钮) + 「改动即时保存」提示，右「删除选中/关闭/打开」；
//   · 语义不变：没有保存按钮，任何删除立即落盘并刷新菜单。
void MainWindow::onEditBookmarks()
{
    UiShell::DialogShell dlg(this);
    dlg.setWindowTitle(tr("编辑书签"));
    dlg.setModal(true);
    dlg.resize(620, 440);
    dlg.setStyleSheet(UiShell::DialogShell::shellQss() + QStringLiteral(R"(
QListWidget#bookmarkList { padding: 4px; outline: 0; }
QListWidget#bookmarkList::item { padding: 7px 8px; border-radius: 4px; }
)"));

    auto *root = new QVBoxLayout(&dlg);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // —— 标题栏 43px ——
    auto *titleBar = new QWidget(&dlg);
    titleBar->setObjectName(QStringLiteral("dlgTitleBar"));
    titleBar->setFixedHeight(UiStyle::TitleBarH);
    dlg.attachTitleBar(titleBar);
    auto *tb = new QHBoxLayout(titleBar);
    tb->setContentsMargins(18, 0, 14, 0);
    tb->setSpacing(9);
    auto *title = new QLabel(tr("编辑书签"), titleBar);
    title->setObjectName(QStringLiteral("dlgTitle"));
    tb->addWidget(title);
    tb->addStretch(1);
    auto *closeX = new QPushButton(QStringLiteral("\u2715"), titleBar);
    closeX->setObjectName(QStringLiteral("closeBtn"));
    closeX->setFixedSize(32, 30);
    closeX->setCursor(Qt::PointingHandCursor);
    QObject::connect(closeX, &QPushButton::clicked, &dlg, &QDialog::reject);
    tb->addWidget(closeX);
    root->addWidget(titleBar);

    // —— 主体：说明行 + 列表 ——
    auto *body = new QWidget(&dlg);
    auto *bl = new QVBoxLayout(body);
    bl->setContentsMargins(20, 16, 20, 14);
    bl->setSpacing(8);

    auto *head = new QHBoxLayout;
    head->setSpacing(8);
    auto *hint = new QLabel(tr("双击一行可直接打开；书签就是收藏过的图片路径。"), body);
    hint->setObjectName(QStringLiteral("hint"));
    head->addWidget(hint);
    head->addStretch(1);
    auto *countLabel = new QLabel(body);
    countLabel->setObjectName(QStringLiteral("footerNote"));
    head->addWidget(countLabel);
    bl->addLayout(head);

    auto *list = new QListWidget(body);
    list->setObjectName(QStringLiteral("bookmarkList"));
    list->setAlternatingRowColors(false);
    list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    // 路径很长：单行 + 中间省略 + 关横向滚动条，别让列表底下压一条 h-scrollbar
    list->setTextElideMode(Qt::ElideMiddle);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list->setUniformItemSizes(true);

    // 空列表用独立占位页，不再往列表里塞一条「不可选行」——
    // 塞行会在全删后既要重建行、又要处理选中/计数口径，占位页更干净。
    auto *stack = new QStackedWidget(body);
    stack->addWidget(list);
    auto *emptyPage = new QLabel(tr("还没有书签。在查看器里按 B，可把当前图片加为书签。"), stack);
    emptyPage->setObjectName(QStringLiteral("hint"));
    emptyPage->setAlignment(Qt::AlignCenter);
    emptyPage->setWordWrap(true);
    stack->addWidget(emptyPage);
    bl->addWidget(stack, 1);
    root->addWidget(body, 1);

    // —— 底栏 62px ——
    auto *footer = new QWidget(&dlg);
    footer->setObjectName(QStringLiteral("dlgFooter"));
    footer->setFixedHeight(UiStyle::FooterH);
    auto *fl = new QHBoxLayout(footer);
    fl->setContentsMargins(18, 0, 18, 0);
    fl->setSpacing(9);
    auto *clearBtn = new QPushButton(tr("全部删除"), footer);
    clearBtn->setObjectName(QStringLiteral("btnDangerText"));
    clearBtn->setCursor(Qt::PointingHandCursor);
    fl->addWidget(clearBtn);
    auto *note = new QLabel(tr("改动即时保存"), footer);
    note->setObjectName(QStringLiteral("footerNote"));
    fl->addWidget(note);
    fl->addStretch(1);
    auto *delBtn = new QPushButton(tr("删除选中"), footer);
    delBtn->setObjectName(QStringLiteral("genNeutral"));
    delBtn->setCursor(Qt::PointingHandCursor);
    fl->addWidget(delBtn);
    auto *closeBtn = new QPushButton(tr("关闭"), footer);
    closeBtn->setObjectName(QStringLiteral("genNeutral"));
    closeBtn->setCursor(Qt::PointingHandCursor);
    QObject::connect(closeBtn, &QPushButton::clicked, &dlg, &QDialog::reject);
    fl->addWidget(closeBtn);
    auto *openBtn = new QPushButton(tr("打开"), footer);
    openBtn->setObjectName(QStringLiteral("btnPrimary"));
    openBtn->setCursor(Qt::PointingHandCursor);
    fl->addWidget(openBtn);
    root->addWidget(footer);

    // 占位行（空列表）：不可选但保留解除引用，靠 disabled 前景色压成说明文字

    const QStringList favs = Config::instance().favorites();
    for (const QString &f : favs) {
        auto *item = new QListWidgetItem(QFileInfo(f).fileName() + QStringLiteral("    ") + f, list);
        item->setData(Qt::UserRole, f);
        item->setToolTip(f);
    }

    const auto rowCount = [list]() {
        int n = 0;
        for (int i = 0; i < list->count(); ++i) {
            if (!list->item(i)->data(Qt::UserRole).toString().isEmpty()) {
                ++n;
            }
        }
        return n;
    };
    const auto syncState = [list, stack, countLabel, clearBtn, delBtn, openBtn, rowCount]() {
        const int n = rowCount();
        countLabel->setText(n > 0 ? tr("共 %1 条").arg(n) : QString());
        clearBtn->setEnabled(n > 0);
        stack->setCurrentIndex(n > 0 ? 0 : 1);
        const auto sel = list->selectedItems();
        bool anySel = false;
        for (auto *it : sel) {
            if (!it->data(Qt::UserRole).toString().isEmpty()) {
                anySel = true;
                break;
            }
        }
        delBtn->setEnabled(anySel);
        openBtn->setEnabled(anySel);
    };
    QObject::connect(list, &QListWidget::itemSelectionChanged, &dlg, syncState);

    // 书签改动立即落盘：对话框关掉以后菜单里的「最近/书签」列表要跟着变。
    auto persist = [this, list, syncState]() {
        QStringList out;
        for (int i = 0; i < list->count(); ++i) {
            const QString p = list->item(i)->data(Qt::UserRole).toString();
            if (!p.isEmpty()) {
                out << p;
            }
        }
        Config::instance().settings().setValue(QStringLiteral("favorites"), out);
        refreshLibraryMenus();
        syncState();
    };

    QObject::connect(openBtn, &QPushButton::clicked, &dlg, [this, list]() {
        auto *cur = list->currentItem();
        if (!cur || cur->data(Qt::UserRole).toString().isEmpty()) {
            return;
        }
        const QString p = cur->data(Qt::UserRole).toString();
        if (!QFileInfo::exists(p)) {
            m_toast->showMessage(tr("文件已不存在"), Chrome::Toast::Tone::Warning);
            return;
        }
        jumpTo(p);
    });
    QObject::connect(list, &QListWidget::itemDoubleClicked, &dlg, [this](QListWidgetItem *item) {
        if (!item) {
            return;
        }
        const QString p = item->data(Qt::UserRole).toString();
        if (p.isEmpty()) {
            return;
        }
        if (!QFileInfo::exists(p)) {
            m_toast->showMessage(tr("文件已不存在"), Chrome::Toast::Tone::Warning);
            return;
        }
        jumpTo(p);
    });
    QObject::connect(delBtn, &QPushButton::clicked, &dlg, [list, persist]() {
        const auto sel = list->selectedItems();
        for (auto *it : sel) {
            delete it;
        }
        persist();
    });
    QObject::connect(clearBtn, &QPushButton::clicked, &dlg, [list, persist]() {
        list->clear();
        persist();
    });

    syncState();
    // 首行选中，键盘上下即可挑；打开按钮随即可用（与设计原型的「默认可用」一致）
    if (rowCount() > 0) {
        list->setCurrentRow(0);
        list->setFocus();
    }
    dlg.exec();
}

// ---------------------------------------------------------------------------
// 智能双页阅览（原版 MENUSTR_SHOWMODE_TWO_L2R / R2L，快捷键 7 / 6）
// 实现方式：把相邻两页横向拼成一张大图，当作单图交给画布。这样 fit / 缩放 /
// 拖动 / 旋转 / 反相 / Gamma 全部自动沿用单图那套逻辑，不需要在画布层开双槽，
// 也不会出现「左页缩了右页没缩」这类两套坐标打架的问题。
// ---------------------------------------------------------------------------

bool MainWindow::isSpreadMode() const
{
    return m_spreadMode == 3 || m_spreadMode == 4;
}

QString MainWindow::spreadSecondPath() const
{
    if (!m_dir || !m_dir->isValid() || pyramidActive()) {
        return {};
    }
    const int i = m_dir->index();
    if (Config::instance().twoPageCover()
        && (i == 0 || (i % 2 == 0 && m_spreadSinglePages.isEmpty()))) {
        return {};
    }
    const int n = i + 1;
    if (n >= m_dir->count()) {
        return {};
    }
    const QString second = m_dir->files().at(n);
    return m_spreadSinglePages.contains(second) ? QString() : second;
}

int MainWindow::spreadForwardStep() const
{
    const QString second = isSpreadMode() ? spreadSecondPath() : QString();
    if (second.isEmpty() || m_pyramidProbePath == m_currentPath) {
        return 1;
    }
    // 第二页尚未判明为可合成的 TIFF 时，先让它成为下一次打开的目标。
    if (PyramidEngine::isTiffPath(second)
        && (m_pendingSpreadFirst == m_currentPath || m_displayedPath != m_currentPath)) {
        return 1;
    }
    return 2;
}

int MainWindow::spreadBackwardStep() const
{
    if (!isSpreadMode() || !m_dir || !m_dir->isValid() || pyramidActive()) {
        return 1;
    }
    const int i = m_dir->index();
    if (i > 0 && (m_spreadSinglePages.contains(m_dir->files().at(i - 1))
                  || m_spreadSinglePages.contains(m_dir->files().at(i)))) {
        return 1;
    }
    return Config::instance().twoPageCover() && i == 1 ? 1 : 2;
}

void MainWindow::requestSpreadSecond(const QString &first, const QString &second)
{
    m_pendingSpreadFirst = first;
    m_pendingSpreadSecond = second;
    if (!PyramidEngine::isTiffPath(second) || ArchiveStore::isEntryPath(second)) {
        m_cache->requestFull(second, QSize(), false, false, /*spreadFill=*/true);
        return;
    }
    const quint64 token = m_pyramidProbeToken;
    auto *watcher = new QFutureWatcher<bool>(this);
    connect(watcher, &QFutureWatcher<bool>::finished, this,
            [this, watcher, first, second, token]() {
        watcher->deleteLater();
        if (token != m_pyramidProbeToken || !isSpreadMode() || first != m_currentPath
            || first != m_pendingSpreadFirst || second != m_pendingSpreadSecond) {
            return;
        }
        if (watcher->result()) {
            m_spreadSinglePages.insert(second);
            m_pendingSpreadFirst.clear();
            m_pendingSpreadSecond.clear();
            return;
        }
        m_cache->requestFull(second, QSize(), false, false, /*spreadFill=*/true);
    });
    // S2.5：双页铺开时第二页的金字塔资格探测收口到共享工作池的 Heavy 车道。
    watcher->setFuture(DecodeService::instance().submit(DecodeService::Lane::Heavy, [second]() {
        const auto engine = PyramidEngine::create(second);
        return engine && engine->isEligible();
    }));
}

// P0-c：第二页后台解码完成后的补拼。first 取当前已上屏的第一页就绪帧，second 为
// 后台回传帧；代次/路径校验在 onFullReady 入口已做，这里只负责合成与上屏。
void MainWindow::composePendingSpread(const QImage &second)
{
    if (pyramidActive() || !isSpreadMode() || m_currentPath.isEmpty() || second.isNull())
        return;
    const QImage first = m_sourceImage;
    if (first.isNull())
        return;
    m_sourceImage = (m_spreadMode == 3) ? composeSpread(first, second)
                                        : composeSpread(second, first);
    m_netRotation = 0;
    m_flipH = false;
    m_flipV = false;
    m_negative = false;
    m_gamma = 1.0;
    m_effect = 0;
    if (actEffectNone)
        actEffectNone->setChecked(true);
    m_currentImage = m_sourceImage;
    m_originalImage = m_sourceImage;
    applyAdjustments(QPointF(0.5, 0.5));
    applyCurrentZoom();
    updateInfoOverlay();
}

// 双页维度统一入口：mode 0=关 3=左→右 4=左←右。缩放维度原样保留。
void MainWindow::setSpreadMode(int mode)
{
    if (mode != 0 && mode != 3 && mode != 4) {
        mode = 0;
    }
    if (mode == m_spreadMode) {
        syncViewModeActions();
        updateShowModeIcon();
        return;
    }
    m_spreadMode = mode;
    if (mode != 0 && m_toast) {
        m_toast->showMessage(mode == 3 ? tr("智能双页阅览（左→右）")
                                       : tr("智能双页阅览（左←右）"));
    }
    // 加载中的目标会按最新模式上屏。已显示的普通图走统一的缓存/后台解码入口。
    if (!m_currentPath.isEmpty() && m_currentPath == m_displayedPath && !m_displayedPyramid
        && m_pyramidProbePath != m_currentPath && !pyramidActive()
        && !m_cache->isFullPending(m_currentPath)) {
        m_pendingSpreadFirst.clear();
        m_pendingSpreadSecond.clear();
        m_cache->requestFull(m_currentPath, QSize(), true);
    } else {
        applyCurrentZoom();
    }
    syncViewModeActions();
    updateShowModeIcon();
}

// 2026-11-22：独立「裁剪」命令已从三横菜单与设置动作表移除，画布框选裁剪
// 不再有入口；裁剪（含尺寸处理）统一走「转换图片」对话框。下面这段保留为
// 模式切换/取消的内部实现，当前没有可达入口。
void MainWindow::onCrop()
{
    if (guardPreviewPixels(tr("裁剪"))) {
        return;
    }
    leavePictureBorderless();
    m_cropMode = !m_cropMode;
    m_canvas->setCropMode(m_cropMode);
    m_canvas->refreshEdgeHover();   // 裁剪进出：箭头收起/恢复按真实光标重算
    if (m_cropMode) {
        m_toast->showMessage(tr("拖拽框选裁剪区域，回车确认，Esc 取消"));
    } else {
        m_canvas->clearSelection();
    }
}

void MainWindow::applyCrop()
{
    if (guardPreviewPixels(tr("裁剪"))) {
        return;
    }
    const QRect r = m_canvas->selectionRect();
    if (r.isEmpty() || r.width() < 2 || r.height() < 2) {
        m_toast->showMessage(tr("请先框选裁剪区域"), Chrome::Toast::Tone::Warning);
        return;
    }
    m_currentImage = m_currentImage.copy(r);
    showImage(m_currentImage, m_currentPath);
    onCrop(); // 退出裁剪模式
}

void MainWindow::onResize()
{
    if (m_currentImage.isNull()) {
        return;
    }
    if (guardPreviewPixels(tr("调整大小"))) {
        return;
    }
    if (pyramidActive()) {
        m_toast->showMessage(tr("巨图瓦片浏览模式暂不支持该操作"), Chrome::Toast::Tone::Error);
        return;
    }
    bool ok = false;
    const int pct = QInputDialog::getInt(this, tr("调整大小"),
                                         tr("缩放比例（%）："), 100, 1, 400, 1, &ok);
    if (!ok || pct == 100) {
        return;
    }
    const QSize ns = m_currentImage.size() * pct / 100;
    m_currentImage = m_currentImage.scaled(ns, Qt::KeepAspectRatio,
                                            m_interpMode == 0 ? Qt::FastTransformation
                                                              : Qt::SmoothTransformation);
    showImage(m_currentImage, m_currentPath);
}

// ---------------------------------------------------------------------------
// 文件操作
// ---------------------------------------------------------------------------

// 统一「打开」入口（2026-11-21 打开入口单）：顶栏 / 底栏 / 空状态 / 三横菜单 /
// 查看器右键共用这一条路径。同一个对话框里两件事都能确认：
//   「打开」= 选中的图片文件（沿用既有图片过滤器）；
//   「打开文件夹」= 当前所在目录（或列表里选中的那个子目录），直接打开首张。
// 原生 Windows 对话框一次只支持「选文件」或「选目录」其中一种模式，给不出两个
// 确认动作，所以这里用 Qt 非原生选择器（与本文件 opendialog 探针同一套语义），
// 外观由全局 QSS 统一；不新造选择器样式。
// 选择器构造单独抽出：onOpen 与 `openpicker|` 探针共用同一个对话框，
// 保证「验收量到的就是真实入口」——探针不从另一份复用逻辑里造一个长得像的框。
QFileDialog *MainWindow::makeOpenPickerDialog(QString *folderTarget)
{
    auto *dlg = new QFileDialog(this, tr("打开图片或文件夹"));
    dlg->setObjectName(QStringLiteral("openPickerDialog"));
    dlg->setOption(QFileDialog::DontUseNativeDialog, true);
    dlg->setAcceptMode(QFileDialog::AcceptOpen);
    dlg->setFileMode(QFileDialog::ExistingFile);
    dlg->setNameFilter(DirectoryLoader::imageFilter());
    dlg->setLabelText(QFileDialog::Accept, tr("打开"));
    dlg->setLabelText(QFileDialog::Reject, tr("取消"));
    // 起始目录：当前图所在目录 > 上次浏览目录 > 系统默认
    const QString startDir = !m_currentPath.isEmpty()
                                 ? QFileInfo(m_currentPath).absolutePath()
                                 : Config::instance().settings()
                                       .value(QStringLiteral("config/last_open_dir"))
                                       .toString();
    if (!startDir.isEmpty() && QFileInfo(startDir).isDir()) {
        dlg->setDirectory(startDir);
    }

    // 「打开文件夹」：ActionRole 自定义钮，只关闭对话框并把目标目录写回交给调用方；
    // 不抢回车默认位，回车仍然是「打开文件」。QPointer 守住：对话框可能先被销毁。
    QDialogButtonBox *box = dlg->findChild<QDialogButtonBox *>();
    QPushButton *folderBtn = box ? box->addButton(tr("打开文件夹"),
                                                  QDialogButtonBox::ActionRole)
                                 : nullptr;
    if (folderBtn) {
        folderBtn->setObjectName(QStringLiteral("openFolderButton"));
        folderBtn->setToolTip(tr("打开当前所在文件夹（或列表中选中的子文件夹）里的第一张图片"));
        QPointer<QFileDialog> guard(dlg);
        connect(folderBtn, &QPushButton::clicked, dlg, [guard, folderTarget]() {
            if (!guard) {
                return;
            }
            // 先看列表里是否选中了一个目录（单击子文件夹行），否则用当前目录
            const QStringList picked = guard->selectedFiles();
            const QString first = picked.isEmpty() ? QString() : picked.first();
            const QString dir = (!first.isEmpty() && QFileInfo(first).isDir())
                                    ? QFileInfo(first).absoluteFilePath()
                                    : guard->directory().absolutePath();
            if (folderTarget) {
                *folderTarget = dir;
            }
            guard->reject();
        });
    }
    return dlg;
}

void MainWindow::resetOpenPickerActive()
{
    if (m_topBar) {
        m_topBar->setOpenPickerActive(false);
    }
    if (m_control) {
        m_control->setOpenPickerActive(false);
    }
    if (m_emptyState) {
        m_emptyState->setOpenPickerActive(false);
    }
}

void MainWindow::onOpen(OpenSource source)
{
    // 先清掉其余入口的存续态：菜单 / F2 / 快捷键等无按钮入口，以及上一轮异常早退的防御复位。
    resetOpenPickerActive();
    // 只点亮发起的那一个入口；未被发起的「打开」按钮保持 Regular。
    switch (source) {
    case OpenSource::TopBar:
        if (m_topBar) m_topBar->setOpenPickerActive(true);
        break;
    case OpenSource::ControlBar:
        if (m_control) m_control->setOpenPickerActive(true);
        break;
    case OpenSource::EmptyState:
        if (m_emptyState) m_emptyState->setOpenPickerActive(true);
        break;
    case OpenSource::None:
        break;
    }

    // 先把填充态同步刷出来再弹原生模态框：原生框会盖住主窗，模态期间主窗可能不重绘，
    // 否则图标要等对话框关闭后才「跳」成填充，等于没做。
    repaint();

    // 起始目录：当前图所在目录 > 上次浏览目录 > 系统默认（沿用既有规则）。
    const QString startDir = !m_currentPath.isEmpty()
                                 ? QFileInfo(m_currentPath).absolutePath()
                                 : Config::instance().settings()
                                       .value(QStringLiteral("config/last_open_dir"))
                                       .toString();

    // 容器过滤器与 ArchiveStore::isArchiveFile 同源（ArchiveKinds 后缀表），
    // 否则会出现「拖进来能看、对话框里选不到」的两套口径。
    QStringList archivePatterns;
    for (const QString &suffix : ArchiveKinds::openableSuffixes()) {
        archivePatterns << QStringLiteral("*.") + suffix;
    }

#ifdef Q_OS_WIN
    const OpenPicker::Result res = OpenPicker::showNativeDialog(
        reinterpret_cast<void *>(winId()), startDir,
        DirectoryLoader::imageExtensions(),
        archivePatterns,
        tr("打开文件夹"), tr("打开图片或文件夹"));
#else
    // 非 Windows 没有 IFileOpenDialog 的「双确认」能力，改用本项目自带的 Qt 选择器
    // （makeOpenPickerDialog，与 openpicker 探针同一份语义）：确认 = 打开文件，
    // 「打开文件夹」按钮 = 把目标目录写回 folderTarget 后 reject。
    (void) archivePatterns;   // Qt 选择器只用图片过滤器；归档后缀已并入 imageFilter
    OpenPicker::Result res;
    QString folderTarget;
    {
        QFileDialog *dlg = makeOpenPickerDialog(&folderTarget);
        if (dlg->directory().absolutePath().isEmpty() && !startDir.isEmpty()) {
            dlg->setDirectory(startDir);
        }
        const int code = dlg->exec();
        const QStringList picked = dlg->selectedFiles();
        dlg->deleteLater();
        if (!folderTarget.isEmpty()) {
            res.outcome = OpenPicker::Outcome::Folder;
            res.folder = folderTarget;
        } else if (code == QDialog::Accepted && !picked.isEmpty()) {
            res.outcome = OpenPicker::Outcome::File;
            res.file = picked.first();
        }
    }
#endif

    // 对话框生命周期结束（确认选图 / 确认打开文件夹 / 取消 / Esc / 右上角关闭 / 早退）：
    // 发起按钮一律恢复线性。复位放在业务分支之前，任何 return 都不会留下常亮。
    resetOpenPickerActive();

    if (res.outcome == OpenPicker::Outcome::Folder) {
        openFolderFirstImage(res.folder);
        return;
    }

    if (res.outcome != OpenPicker::Outcome::File || res.file.isEmpty()) {
        return;   // 取消 / 空结果：什么都不做
    }

    // 记住本次选择所在目录（只用于下次对话框起始位置，不影响其他偏好）
    Config::instance().settings().setValue(QStringLiteral("config/last_open_dir"),
                                           QFileInfo(res.file).absolutePath());
    // 文件→打开：按图片尺寸调窗（受设置「根据图片大小调节窗口大小」控制）
    openFileFitting(res.file);
}

QStringList MainWindow::listImagesInDir(const QString &dirPath)
{
    const QDir dir(dirPath);
    const QStringList entries = dir.entryList(DirectoryLoader::imageExtensions(),
                                              QDir::Files | QDir::Readable,
                                              QDir::Name | QDir::LocaleAware);
    QStringList out;
    out.reserve(entries.size());
    for (const QString &name : entries) {
        out << dir.absoluteFilePath(name);
    }
    return out;
}

// 选目录后的统一落点：目录里第一张可浏览图片直接上屏，目录索引照常建立，
// 因此可以继续翻图/翻文件夹。空目录或无支持格式时给一条明确的 toast。
void MainWindow::openFolderFirstImage(const QString &dir)
{
    if (dir.isEmpty()) {
        return;
    }
    const QStringList files = listImagesInDir(dir);
    if (files.isEmpty()) {
        m_toast->showMessage(tr("该文件夹没有可识别的图片：%1").arg(dir),
                             Chrome::Toast::Tone::Warning);
        return;
    }
    Config::instance().settings().setValue(QStringLiteral("config/last_open_dir"), dir);
    openFile(files.first());
}

void MainWindow::onDeleteFile()
{
    if (m_currentPath.isEmpty()) {
        return;
    }
    // 包内条目在磁盘上没有独立文件：删除动作会「删掉一个不存在的东西」，
    // 直接在入口挡下并说清原因（派单 §二.5）
    if (ArchiveStore::isEntryPath(m_currentPath)) {
        m_toast->showMessage(tr("压缩包内文件暂不支持此操作"));
        return;
    }
    // #50：后台删除在飞时挡下重复 Delete（所有出口统一复位 pending）。
    if (m_deletePending.active()) {
        m_toast->showMessage(AsyncTrash::busyToast(), Chrome::Toast::Tone::Warning);
        return;
    }
    // #50 P1：确认框会开嵌套事件循环，幻灯片定时器等回调能在这期间把
    // m_currentPath 翻到 B。目标路径、显示名、导航代次必须在弹窗前一次固定，
    // 确认后只认这份快照——否则「确认 A、实删 B」。
    const QString deleteTarget = m_currentPath;
    const quint64 deleteNav = m_navGeneration;
    const QString name = QFileInfo(deleteTarget).fileName();
    // 防重门在弹窗前占位：确认期间任何重入（连按/自动化）都被挡下，
    // No/关闭出口负责复位。
    if (!m_deletePending.begin()) {
        m_toast->showMessage(AsyncTrash::busyToast(), Chrome::Toast::Tone::Warning);
        return;
    }
    if (Config::instance().deleteConfirm()) {
        const auto ret = QMessageBox::question(
            this, tr("删除文件"), tr("删除文件 %1？此操作进入回收站").arg(name),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (ret != QMessageBox::Yes) {
            m_deletePending.end();
            return;
        }
    }
    const QString deletedPath = deleteTarget;
    m_deleteNavGeneration = deleteNav;
    m_toast->showMessage(tr("正在删除…"), Chrome::Toast::Tone::Info);

    // #50：回收站操作移出 GUI 线程。GUI 线程只装 watcher、收结果与弹窗。
    auto *watcher = new QFutureWatcher<TrashResult>(this);
    connect(watcher, &QFutureWatcher<TrashResult>::finished, this,
            [this, watcher, deletedPath, name]() {
        const TrashResult result = watcher->result();
        watcher->deleteLater();
        if (result.ok) {
            finishDelete(deletedPath, true);
            return;
        }
        // 失败：明确提示网络盘可能不支持回收站，默认 No，绝不擅自永久删除。
        const auto ret = QMessageBox::question(
            this, tr("删除失败"), AsyncTrash::trashFailurePrompt(name),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (ret != QMessageBox::Yes) {
            m_deletePending.end();
            m_toast->showMessage(AsyncTrash::cancelledToast(), Chrome::Toast::Tone::Info);
            return;
        }
        // 用户明确选择永久删除：再起一条后台 remove，pending 保持到此回调。
        auto *purge = new QFutureWatcher<TrashResult>(this);
        connect(purge, &QFutureWatcher<TrashResult>::finished, this,
                [this, purge, deletedPath, name]() {
            const TrashResult pr = purge->result();
            purge->deleteLater();
            if (!pr.ok) {
                m_deletePending.end();
                m_toast->showMessage(AsyncTrash::permanentFailedToast(pr.error),
                                     Chrome::Toast::Tone::Warning);
                return;
            }
            m_toast->showMessage(AsyncTrash::permanentDeletedToast(name),
                                 Chrome::Toast::Tone::Success);
            finishDelete(deletedPath, true);
        });
        purge->setFuture(QtConcurrent::run(&AsyncTrash::removePermanently, deletedPath));
    });
    watcher->setFuture(QtConcurrent::run(&AsyncTrash::moveToTrash, deletedPath));
}

// #50：只有 ok=true 才走原删除成功后的状态更新；所有失败/取消出口在调用方复位。
void MainWindow::finishDelete(const QString &deletedPath, bool ok)
{
    m_deletePending.end();
    if (!ok) {
        return;
    }
    if (m_cache) {
        m_cache->forgetPath(deletedPath);
    }
    // #50：同步时代「删完必前进」的前提在异步下失效——pending 期间用户可能
    // 已翻图。路径 + 导航代次双条件都成立才 onNext，否则保持用户当前图。
    const AsyncTrash::DeleteAdvance advance = AsyncTrash::shouldAdvanceAfterDelete(
        deletedPath, m_currentPath, m_deleteNavGeneration, m_navGeneration,
        m_dir ? m_dir->count() : 0);
    if (advance == AsyncTrash::DeleteAdvance::Keep) {
        // 目录重扫负责同步页码；保留当前图片的动画和帧缓冲。
        m_toast->showMessage(tr("已删除"), Chrome::Toast::Tone::Success);
        return;
    }
    stopAnimation();
    if (m_frames) {
        m_frames->clear();
    }
    if (advance == AsyncTrash::DeleteAdvance::Advance) {
        onNext();
    } else {
        m_currentPath.clear();
        m_displayedPath.clear();
        m_displayedIndex = -1;
        m_sourceImage = QImage();
        m_currentImage = QImage();
        m_originalImage = QImage();
        m_dir->setFilesAndIndex({}, -1);
        m_canvas->clear();
        updateCanvasLogo();
        m_browser->setFiles({}, -1);
        if (m_control) {
            m_control->setPage(0, 0);
        }
        if (m_statusOverlay) {
            m_statusOverlay->hide();
        }
        if (m_panoChip) {
            m_panoChip->hide();
        }
        if (m_liveChip) {
            m_liveChip->setActive(false);
        }
        m_live = LivePhoto::Info();
        m_livePath.clear();
        if (m_overview) {
            closeOverview();
            m_overview->setFiles({}, -1);
        }
        setWindowTitle(QGuiApplication::applicationDisplayName());
        m_topBar->setTitle(tr("未打开图片"));
        m_toast->showMessage(tr("已删除"), Chrome::Toast::Tone::Success);
    }
}

void MainWindow::onRename()
{
    if (m_currentPath.isEmpty()) {
        return;
    }
    if (ArchiveStore::isEntryPath(m_currentPath)) {
        if (m_toast) {
            m_toast->showMessage(tr("压缩包内图片不支持重命名"), Chrome::Toast::Tone::Info);
        }
        return;
    }
    QStringList dirFiles;
    if (m_dir) {
        for (const QString &p : m_dir->files()) {
            if (!ArchiveStore::isEntryPath(p)) {
                dirFiles.append(p);
            }
        }
    }
    if (dirFiles.isEmpty()) {
        dirFiles.append(m_currentPath);
    }
    RenameDialog dlg(m_currentPath, dirFiles, this);
    if (dlg.exec() != QDialog::Accepted) {
        return;
    }
    const BatchRename::ExecuteResult &res = dlg.result();
    if (!res.ok || res.renamedCount <= 0) {
        return;
    }
    if (m_cache) {
        for (auto it = res.pathMap.cbegin(); it != res.pathMap.cend(); ++it) {
            m_cache->forgetPath(it.key());
        }
    }
    if (res.pathMap.contains(m_currentPath)) {
        const QString nextPath = res.pathMap.value(m_currentPath);
        m_currentPath = nextPath;
        m_displayedPath = nextPath;
        updateStatus(nextPath);
        updateInfoOverlay();
        updatePanoProbe(nextPath);
        updateLiveProbe(nextPath);   // 改名会换掉路径（含侧车 stem），实况判定要跟着重探
    }
    startDirectoryRefresh();
    if (m_toast) {
        m_toast->showMessage(tr("已重命名 %1 个文件").arg(res.renamedCount),
                             Chrome::Toast::Tone::Success);
    }
}

void MainWindow::onCopyToFolder()
{
    if (m_currentPath.isEmpty()) {
        return;
    }
    if (ArchiveStore::isEntryPath(m_currentPath)) {
        m_toast->showMessage(tr("压缩包内文件暂不支持此操作"));
        return;
    }
    const QString dir = QFileDialog::getExistingDirectory(this, tr("复制到图片文件夹"));
    if (dir.isEmpty()) {
        return;
    }
    const QString dest = QDir(dir).filePath(QFileInfo(m_currentPath).fileName());
    if (QFileInfo::exists(dest)) {
        QMessageBox::information(this, tr("复制失败"),
                                 tr("目标文件已存在，不覆盖：%1").arg(dest));
        return;
    }
    if (QFile::copy(m_currentPath, dest)) {
        m_toast->showMessage(tr("已复制到：%1").arg(dest), Chrome::Toast::Tone::Success);
    } else {
        QMessageBox::warning(this, tr("复制失败"), tr("无法复制到：%1").arg(dest));
    }
}

void MainWindow::executePhotoFolderTransfer(const QString &cfgKey, bool moveFile)
{
    const QString srcPath = m_currentPath;
    QString dest;
    QString error;
    if (!transferCurrentToFolder(cfgKey, moveFile, &dest, &error)) {
        if (m_toast) {
            m_toast->showMessage(error, Chrome::Toast::Tone::Warning);
        }
        return;
    }
    if (moveFile) {
        stopAnimation();
        if (m_frames) {
            m_frames->clear();
        }
        if (m_cache && !srcPath.isEmpty()) {
            m_cache->forgetPath(srcPath);
        }
        if (m_dir && m_dir->count() > 1) {
            onNext();
        } else {
            m_currentPath.clear();
            m_displayedPath.clear();
            m_displayedIndex = -1;
            m_sourceImage = QImage();
            m_currentImage = QImage();
            m_originalImage = QImage();
            if (m_dir) {
                m_dir->setFilesAndIndex({}, -1);
            }
            m_canvas->clear();
            updateCanvasLogo();
            m_browser->setFiles({}, -1);
            if (m_control) {
                m_control->setPage(0, 0);
            }
            if (m_statusOverlay) {
                m_statusOverlay->hide();
            }
            setWindowTitle(QGuiApplication::applicationDisplayName());
            m_topBar->setTitle(tr("未打开图片"));
        }
        startDirectoryRefresh();
    }
    if (m_toast) {
        m_toast->showMessage(moveFile ? tr("已移动到：%1").arg(dest)
                                      : tr("已复制到：%1").arg(dest),
                             Chrome::Toast::Tone::Success);
    }
}

void MainWindow::openPhotoFolderIndex(int index1Based)
{
    const QString dir = Config::instance().photoFolder(index1Based);
    if (dir.isEmpty() || !QFileInfo(dir).isDir()) {
        if (m_toast) {
            m_toast->showMessage(tr("图片文件夹 %1 未配置或不存在").arg(index1Based),
                                 Chrome::Toast::Tone::Warning);
        }
        return;
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
}

void MainWindow::onMoveToFolder()
{
    executePhotoFolderTransfer(QStringLiteral("config/etc/photo_folder_1"), true);
}

void MainWindow::onTogglePhotoFolderPanel()
{
    if (!m_photoFolderPanel) {
        m_photoFolderPanel = new PhotoFolderPanel(this);
        connect(m_photoFolderPanel, &PhotoFolderPanel::copyRequested, this, [this](int idx1) {
            executePhotoFolderTransfer(QStringLiteral("config/etc/photo_folder_%1").arg(idx1), false);
        });
        connect(m_photoFolderPanel, &PhotoFolderPanel::moveRequested, this, [this](int idx1) {
            executePhotoFolderTransfer(QStringLiteral("config/etc/photo_folder_%1").arg(idx1), true);
        });
        connect(m_photoFolderPanel, &PhotoFolderPanel::openRequested, this, [this](int idx1) {
            openPhotoFolderIndex(idx1);
        });
    }
    if (m_photoFolderPanel->isVisible()) {
        m_photoFolderPanel->hide();
        return;
    }
    m_photoFolderPanel->refreshThemeStyles();
    m_photoFolderPanel->reloadFromConfig();
    const QRect fg = frameGeometry();
    m_photoFolderPanel->move(fg.center() - m_photoFolderPanel->rect().center());
    m_photoFolderPanel->show();
    m_photoFolderPanel->raise();
    m_photoFolderPanel->activateWindow();
}

namespace {
// 「设置 → 杂项 → 图像编辑器」的参数模板切分（key config/etc/image_editor）：
//   * 空格/制表符分隔，双引号内的空格不切 —— "D:\a b\viewer.exe" "%1" 不会被拆散；
//   * 连续两个双引号 "" 视为一个字面量双引号；
//   * 未闭合的引号按「到结尾都算引号内」处理，不丢字符。
QStringList splitEditorTemplate(const QString &tpl)
{
    QStringList out;
    QString cur;
    bool inQuote = false;
    bool has = false;
    for (int i = 0; i < tpl.size(); ++i) {
        const QChar ch = tpl.at(i);
        if (ch == QLatin1Char('"')) {
            if (inQuote && i + 1 < tpl.size() && tpl.at(i + 1) == QLatin1Char('"')) {
                cur.append(QLatin1Char('"'));
                ++i;
            } else {
                inQuote = !inQuote;
            }
            has = true;
            continue;
        }
        if (!inQuote && (ch == QLatin1Char(' ') || ch == QLatin1Char('\t'))) {
            if (has) {
                out << cur;
                cur.clear();
                has = false;
            }
            continue;
        }
        cur.append(ch);
        has = true;
    }
    if (has) {
        out << cur;
    }
    return out;
}
} // namespace

void MainWindow::onOpenWithEditor()
{
    if (m_currentPath.isEmpty()) {
        return;
    }
    if (ArchiveStore::isEntryPath(m_currentPath)) {
        m_toast->showMessage(tr("压缩包内文件暂不支持此操作"));
        return;
    }
    const QString tpl = Config::instance()
                            .settings()
                            .value(QStringLiteral("config/etc/image_editor"))
                            .toString()
                            .trimmed();
    if (tpl.isEmpty()) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_currentPath));
        return;
    }
    // 模板切分后才知道真正的程序是什么：旧式配置只填 exe 路径，新式可带参数
    // （如 "C:\Windows\System32\notepad.exe" "%1"）。
    const QStringList parts = splitEditorTemplate(tpl);
    QString program = parts.value(0);
    if (program.isEmpty()) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_currentPath));
        return;
    }
    if (!QFile::exists(program)) {
        // 允许只写可执行名（notepad.exe）：按 PATH 解析一次，避免误判为无效路径
        const QString resolved = QStandardPaths::findExecutable(program);
        if (resolved.isEmpty()) {
            // 配了但路径无效：提示一次，仍回退系统默认程序打开，不让 Ctrl+E 变哑键
            m_toast->showMessage(QCoreApplication::translate(
                "MainWindow", "图像编辑器路径无效，已改用系统默认程序打开"));
            QDesktopServices::openUrl(QUrl::fromLocalFile(m_currentPath));
            return;
        }
        program = resolved;
    }
    QStringList args = parts.mid(1);
    bool substituted = false;
    for (QString &a : args) {
        if (a.contains(QStringLiteral("%1"))) {
            // %1 已经在切分后的单个参数里，替换后仍是一个 argv，图片路径带空格也安全
            a.replace(QStringLiteral("%1"), m_currentPath);
            substituted = true;
        }
    }
    if (!substituted) {
        // 模板没写 %1（旧式配置）→ 图片路径作为最后一个参数追加，保持旧行为
        args << m_currentPath;
    }
    QProcess::startDetached(program, args);
}

void MainWindow::onCopyToClipboard()
{
    if (m_currentImage.isNull()) {
        return;
    }
    if (guardPreviewPixels(tr("复制到剪贴板"))) {
        return;
    }
    if (m_displayedPyramid) {
        m_toast->showMessage(tr("巨图瓦片浏览模式暂不支持该操作"), Chrome::Toast::Tone::Error);
        return;
    }
    QGuiApplication::clipboard()->setImage(m_currentImage);
    m_toast->showMessage(tr("已复制到剪贴板"), Chrome::Toast::Tone::Success);
}

// —— 复制四变体（复制与剪贴板三件）——
// 统一空态口径：无图 toast「请先打开图片」，不崩。文案走 tr()（MainWindow 非
// 命名空间 Chrome 内，裸 tr 安全），AppMenu 菜单文案走 QT_TRANSLATE_NOOP。

void MainWindow::onCopyExif()
{
    if (m_currentImage.isNull()) {
        m_toast->showMessage(tr("请先打开图片"), Chrome::Toast::Tone::Warning);
        return;
    }
    if (guardPreviewPixels(tr("复制 EXIF"))) {
        return;
    }
    const QString text = m_metadata ? m_metadata->copyText() : QString();
    if (text.isEmpty()) {
        m_toast->showMessage(tr("该图片没有可复制的信息"), Chrome::Toast::Tone::Warning);
        return;
    }
    QGuiApplication::clipboard()->setText(text);
    m_toast->showMessage(tr("已复制 EXIF 数据"), Chrome::Toast::Tone::Success);
}

void MainWindow::onCopyImagePath()
{
    if (m_currentPath.isEmpty()) {
        m_toast->showMessage(tr("请先打开图片"), Chrome::Toast::Tone::Warning);
        return;
    }
    if (ArchiveStore::isEntryPath(m_currentPath)) {
        // 包内条目没有独立路径：复制「包/条目」这种伪路径给别的程序没有意义
        m_toast->showMessage(tr("压缩包内文件暂不支持此操作"));
        return;
    }
    if (m_currentPath.isEmpty()) {
        m_toast->showMessage(tr("该图片没有可复制的路径"), Chrome::Toast::Tone::Warning);
        return;
    }
    QGuiApplication::clipboard()->setText(QFileInfo(m_currentPath).absoluteFilePath());
    m_toast->showMessage(tr("已复制图片路径"), Chrome::Toast::Tone::Success);
}

void MainWindow::onCopyVisibleImage()
{
    if (m_currentImage.isNull()) {
        m_toast->showMessage(tr("请先打开图片"), Chrome::Toast::Tone::Warning);
        return;
    }
    if (guardPreviewPixels(tr("复制可见图像"))) {
        return;
    }
    // 「画布当前所见」= viewport 自渲染帧：含视图缩放/旋转/效果/裁剪的合成分辨率，
    // 与 Ctrl+C 复制的 m_currentImage（原图合成帧）有意区分。
    const QImage frame = m_canvas->viewport()->grab().toImage();
    if (frame.isNull()) {
        m_toast->showMessage(tr("复制当前可见图像失败"), Chrome::Toast::Tone::Error);
        return;
    }
    QGuiApplication::clipboard()->setImage(frame);
    m_toast->showMessage(tr("已复制当前可见图像"), Chrome::Toast::Tone::Success);
}

void MainWindow::onCopyImageFile()
{
    if (m_currentPath.isEmpty()) {
        m_toast->showMessage(tr("请先打开图片"), Chrome::Toast::Tone::Warning);
        return;
    }
    if (ArchiveStore::isEntryPath(m_currentPath)) {
        m_toast->showMessage(tr("压缩包内文件暂不支持此操作"));
        return;
    }
    if (m_currentPath.isEmpty() || !QFileInfo::exists(m_currentPath)) {
        m_toast->showMessage(tr("该图片没有可复制的文件"), Chrome::Toast::Tone::Warning);
        return;
    }
    auto *mime = new QMimeData();
    mime->setUrls({ QUrl::fromLocalFile(QFileInfo(m_currentPath).absoluteFilePath()) });
    QGuiApplication::clipboard()->setMimeData(mime);
    m_toast->showMessage(tr("已复制图像文件"), Chrome::Toast::Tone::Success);
}

// J-4：复制播放栏当前帧。取 m_currentImage——它就是 showAnimFrame 刚上屏的那一帧
// （若用户给 GIF 选了铺底，铺底已合成在内）。不走 frameAt() 重新解码：顺序模式会
// 重建 reader 从头读，既慢又可能扰动播放位置。粘贴结果因此与暂停时的画面一致。
// ---------------------------------------------------------------------------
// 顶栏 HDR 浮层（H1-8）
// ---------------------------------------------------------------------------

// 当前图是否走 HdrPreview 曲线的格式。包内条目暂不判定（后缀里带条目名）。
bool MainWindow::currentIsHdrImage() const
{
    if (m_currentPath.isEmpty()) {
        return false;
    }
    const QString suffix = QFileInfo(m_currentPath).suffix().toLower();
    return suffix == QLatin1String("hdr") || suffix == QLatin1String("pic")
           || suffix == QLatin1String("exr");
}

void MainWindow::syncHdrPanelState()
{
    if (!m_hdrPanel || !m_hdrPanel->isVisible()) {
        return;
    }
    m_hdrPanel->setState(Config::instance().hdrMode(), Config::instance().hdrExposureEv(),
                         currentIsHdrImage());
}

void MainWindow::placeHdrPanel()
{
    if (!m_hdrPanel || !m_topBar) {
        return;
    }
    // 贴顶栏左组下方，避免盖住右侧窗口按钮。
    const QPoint anchor = m_topBar->mapToGlobal(QPoint(96, 0));
    QPoint target(anchor.x(), anchor.y() + m_topBar->height() + 2);
    const QRect screen = m_topBar->screen() ? m_topBar->screen()->availableGeometry()
                                            : QRect(0, 0, 1920, 1080);
    target.setX(qBound(screen.left() + 8, target.x(), screen.right() - m_hdrPanel->width() - 8));
    target.setY(qBound(screen.top() + 8, target.y(), screen.bottom() - m_hdrPanel->height() - 8));
    m_hdrPanel->move(target);
}

void MainWindow::toggleHdrPanel()
{
    if (!m_hdrPanel) {
        return;
    }
    if (m_hdrPanel->isVisible()) {
        m_hdrPanel->hide();
        return;
    }
    m_hdrPanel->setState(Config::instance().hdrMode(), Config::instance().hdrExposureEv(),
                         currentIsHdrImage());
    placeHdrPanel();
    m_hdrPanel->show();
    m_hdrPanel->setFocus();
}

void MainWindow::applyHdrMode(int mode)
{
    Config::instance().setHdrMode(mode);
    // 本版没有原生 HDR 输出路径：三档都落到 SDR 预览，面板底部已写清原因。
    // 仍按用户选择持久化，等真 HDR 输出（H1-8 后半）接回来时语义不变。
    // 切档后立刻重判面板状态：不能等下次开合才更新文案。
    syncHdrPanelState();
}

void MainWindow::applyHdrExposure(double ev)
{
    // 面板滑条只有半档步进，这里保留 ±3 EV 的硬边界（配置口本身可到 ±8）。
    const float exposure = qBound(-3.0f, float(ev), 3.0f);
    if (!m_cache || !currentIsHdrImage()) {
        syncHdrPanelState();
        return;
    }
    if (m_cache->hdrExposureEv() == exposure) {
        syncHdrPanelState();
        return;
    }
    Config::instance().setHdrExposureEv(exposure);
    m_cache->setHdrExposureEv(exposure);
    // 曝光刷新同一张图，不发可能带默认曝光的通用预览帧。
    m_hdrRefreshPath = m_currentPath;
    m_cache->requestFull(m_currentPath, QSize(), true);
    m_preloadTimer->start();
    syncHdrPanelState();
}

void MainWindow::onCopyCurrentFrame()
{
    if (!m_frames || !m_frames->hasFrames()) {
        m_toast->showMessage(tr("当前图片不是多帧图片"), Chrome::Toast::Tone::Warning);
        return;
    }
    if (m_currentImage.isNull()) {
        m_toast->showMessage(tr("复制当前帧失败"), Chrome::Toast::Tone::Error);
        return;
    }
    if (guardPreviewPixels(tr("复制当前帧"))) {
        return;
    }
    QGuiApplication::clipboard()->setImage(m_currentImage);
    const int total = m_frames->frameCount();
    if (total > 1) {
        m_toast->showMessage(tr("已复制当前帧 · 第 %1/%2 帧")
                                 .arg(m_frames->frameIndex() + 1)
                                 .arg(total),
                             Chrome::Toast::Tone::Success);
    } else {
        // 顺序模式（MNG）帧数未知，只报「已复制」，不编造序号。
        m_toast->showMessage(tr("已复制当前帧"), Chrome::Toast::Tone::Success);
    }
}

// 前向声明：下方粘贴槽引用的匿名命名空间助手定义在文件后部（拖放链同区）。
namespace {
QString firstLocalFileInText(const QString &text);
QString savePastedImage(const QImage &image, const QString &subDir,
                        const QString &prefix, QString *errOut);
void cleanupTempDir(const QString &dirPath, const QString &prefix,
                    const QString &currentPath, int maxCount, int maxAgeDays);
QImage readDibFromClipboard();
}

// Ctrl+V 从剪贴板取图：优先级 图像 > 文件 URL > 文本路径 > toast。
// 临时 PNG 落 %TEMP%\soleview-clip\，文件名带日期+序号，不污染图片目录；
// 不进「最近打开」（绕过 addRecentFile），翻页仍按临时目录的同目录逻辑处理。
void MainWindow::onPasteFromClipboard()
{
    QClipboard *clip = QGuiApplication::clipboard();
    const QMimeData *mime = clip->mimeData();
    if (!mime) {
        m_toast->showMessage(tr("剪贴板中没有图片"), Chrome::Toast::Tone::Warning);
        return;
    }

    QString path;
    QString saveError;
    const bool hadImage = mime->hasImage();
    QImage image;

    // ① 图像数据（截图场景）：QImage → QPixmap → Win32 DIB 回退，落临时 PNG。
    if (hadImage || mime->hasFormat(QLatin1String("image/png"))
        || mime->hasFormat(QLatin1String("image/bmp"))
        || mime->hasFormat(QLatin1String("image/jpeg"))) {
        const QVariant data = mime->imageData();
        image = data.value<QImage>();
        if (image.isNull()) {
            image = data.value<QPixmap>().toImage();
        }
    }
    // 回退：Qt variant 为空，或解出的图丢掉了 alpha 通道（裸 32bpp DIB 常被压成
    // RGB32）时，直读原生 CF_DIB/CF_DIBV5 字节手工解码，保留掩码与 alpha 口径。
    if (image.isNull() || !image.hasAlphaChannel()) {
        const QImage dibImage = readDibFromClipboard();
        if (!dibImage.isNull()) {
            image = dibImage;
        }
    }

    if (!image.isNull()) {
        path = savePastedImage(image, QStringLiteral("soleview-clip"),
                               QStringLiteral("clip"), &saveError);
        if (path.isEmpty()) {
            // 有图但落盘失败：与「剪贴板无图」区分提示；不再下沉到 URL/文本分支。
            qWarning() << "[paste] save failed:" << saveError
                       << "formats=" << mime->formats();
            m_toast->showMessage(tr("图片保存到临时目录失败"), Chrome::Toast::Tone::Error);
            return;
        }
    }

    // ② 文件 URL 列表（资源管理器 Ctrl+C 的文件）：取第一个支持的图片。
    // 多张文件当前只开首张、不入队（F9：多图入队牵动浏览/翻页链路，本次不改）。
    if (path.isEmpty() && mime->hasUrls()) {
        const QList<QUrl> urls = mime->urls();
        for (const QUrl &url : urls) {
            if (!url.isLocalFile()) {
                continue;
            }
            const QString local = url.toLocalFile();
            if (MainWindow::isSupportedImagePath(local)) {
                path = local;
                break;
            }
        }
    }

    // ③ 纯文本路径：先单行直判，失败再复用拖放链的多行 uri-list 解析助手。
    if (path.isEmpty() && mime->hasText()) {
        QString text = mime->text().trimmed();
        if (text.startsWith(QLatin1String("file://"), Qt::CaseInsensitive)) {
            text = QUrl(text).toLocalFile();
        }
        if (MainWindow::isSupportedImagePath(text)) {
            path = text;
        } else {
            path = firstLocalFileInText(mime->text());
        }
    }

    if (path.isEmpty()) {
        // 失败分层：hasImage 但解码落空 / 剪贴板确实无图；formats 落日志便于诊断。
        qWarning() << "[paste] no usable image, formats=" << mime->formats();
        if (hadImage) {
            m_toast->showMessage(tr("剪贴板中的图片无法解码"), Chrome::Toast::Tone::Warning);
        } else {
            m_toast->showMessage(tr("剪贴板中没有图片"), Chrome::Toast::Tone::Warning);
        }
        return;
    }

    // 临时目录的 PNG 只作为「本次看图」打开，不写最近打开/书签。
    const bool transient = path.startsWith(
        QDir::tempPath() + QStringLiteral("/soleview-clip/"), Qt::CaseInsensitive);
    openFile(path, transient);
}

void MainWindow::cleanupTempClipDirs()
{
    const QString temp = QDir::tempPath();
    cleanupTempDir(temp + QStringLiteral("/soleview-clip"), QStringLiteral("clip-"),
                   m_currentPath, 20, 7);
    cleanupTempDir(temp + QStringLiteral("/SoleView"), QStringLiteral("drop-"),
                   m_currentPath, 20, 7);
}

void MainWindow::onSetWallpaper()
{
    if (m_currentPath.isEmpty()) {
        return;
    }
    if (ArchiveStore::isEntryPath(m_currentPath)) {
        m_toast->showMessage(tr("压缩包内文件暂不支持此操作"));
        return;
    }
    QString err;
    if (setDesktopWallpaper(m_currentPath, &err)) {
        m_toast->showMessage(tr("已设为壁纸"), Chrome::Toast::Tone::Success);
    } else {
        m_toast->showMessage(tr("设壁纸失败：") + err, Chrome::Toast::Tone::Error);
    }
}

void MainWindow::onSaveAs()
{
    if (m_currentImage.isNull()) {
        return;
    }
    if (guardPreviewPixels(tr("另存为"))) {
        return;
    }
    if (m_displayedPyramid) {
        m_toast->showMessage(tr("巨图瓦片浏览模式暂不支持该操作"), Chrome::Toast::Tone::Error);
        return;
    }
    // 包内条目：另存为是「导出」的正路，默认文件名取条目名、目录取包所在目录
    const QImage image = m_currentImage;
    const QString displayedPath = m_displayedPath;
    QString suggested = displayedPath;
    if (ArchiveStore::isEntryPath(displayedPath)) {
        const QFileInfo archive(ArchiveStore::archivePathOf(displayedPath));
        suggested = archive.dir().filePath(
            QFileInfo(ArchiveStore::entryNameOf(displayedPath)).completeBaseName()
            + QStringLiteral(".png"));
    }
    const QString out = QFileDialog::getSaveFileName(
        this, tr("另存为"), suggested,
        tr("PNG (*.png);;JPEG (*.jpg *.jpeg);;BMP (*.bmp);;WebP (*.webp);;TIFF (*.tif *.tiff)"));
    if (out.isEmpty()) {
        return;
    }

    // #52：另存为写出的是已应用旋转/裁剪的像素，EXIF 不能原样照搬——方向归零、
    // 宽高改成实际尺寸，其余条目保留。必须在 image.save() **之前**从源文件提取
    // 原始 TIFF：默认保存名往往就是原图本身（out == displayedPath），先 save 会
    // 把源文件覆写掉，之后再去「读源」只能读到没有 EXIF 的新文件，元数据必然丢失。
    const QString sourcePath = ArchiveStore::isEntryPath(displayedPath) ? QString() : displayedPath;
    QByteArray srcTiff;
    QString extractError;
    if (SaveMetadata::canPreserveFormats(sourcePath, out)) {
        srcTiff = SaveMetadata::extractTiffFromFile(sourcePath, &extractError);
    }

    if (image.save(out)) {
        SaveMetadata::Result meta = SaveMetadata::Result::Skipped;
        QString metaError;
        if (!extractError.isEmpty()) {
            meta = SaveMetadata::Result::Failed;   // 读源失败（I/O / 体积上限）
        } else if (!srcTiff.isEmpty()) {
            meta = SaveMetadata::injectTiffToFile(srcTiff, out, image.size(), &metaError);
        }
        if (meta == SaveMetadata::Result::Failed) {
            const QString reason = extractError.isEmpty() ? metaError : extractError;
            m_toast->showMessage(tr("已保存，但元数据未能写入：%1").arg(reason),
                                 Chrome::Toast::Tone::Warning);
        } else if (meta == SaveMetadata::Result::Done) {
            m_toast->showMessage(tr("已保存（含元数据）：%1").arg(out), Chrome::Toast::Tone::Success);
        } else {
            m_toast->showMessage(tr("已保存：%1").arg(out), Chrome::Toast::Tone::Success);
        }
    } else {
        m_toast->showMessage(tr("保存失败"), Chrome::Toast::Tone::Error);
    }
}

void MainWindow::onBatchConvert()
{
    if (m_dir->files().isEmpty()) {
        m_toast->showMessage(tr("当前目录没有可转换的图片"), Chrome::Toast::Tone::Warning);
        return;
    }
    // 批量转换按磁盘路径工作：包内条目要么先解包（第二阶段），要么导单张
    if (ArchiveStore::isEntryPath(m_currentPath)) {
        m_toast->showMessage(tr("压缩包内文件暂不支持此操作"));
        return;
    }
    BatchConvertDialog dlg(m_dir->files(), this);
    dlg.exec();
}

void MainWindow::onPrint()
{
    if (m_currentImage.isNull()) {
        return;
    }
    if (guardPreviewPixels(tr("打印"))) {
        return;
    }
    if (m_displayedPyramid) {
        // 瓦片模式下 m_currentImage 是低清总览，不能当原图打印/导出 PDF。
        m_toast->showMessage(tr("巨图瓦片浏览模式暂不支持原图打印"), Chrome::Toast::Tone::Error);
        return;
    }
    const QImage image = m_currentImage;
    QPrinter printer(QPrinter::HighResolution);
    QPrintDialog dlg(&printer, this);
    if (dlg.exec() != QDialog::Accepted) {
        return;
    }
    // Ctrl+P 仍是原生 QPrintDialog + 既有「适应页面」语义，入口与交互不变；
    // 绘制改走与打印预览完全相同的 PrintLayout → paintPrintPage 管线。
    const ExifParser::Dpi dpi = ExifParser::dpi(m_currentPath);
    PrintRender::renderPage(printer, image, dpi.x, dpi.y,
                            PrintLayout::MarginsMm{}, PrintLayout::Mode::FitPage);
}

void MainWindow::onPrintPreview()
{
    if (m_currentImage.isNull()) {
        return;
    }
    if (guardPreviewPixels(tr("打印预览"))) {
        return;
    }
    if (m_displayedPyramid) {
        // 与 Ctrl+P 同口径：瓦片模式 m_currentImage 是低清总览，不能当原图打印。
        m_toast->showMessage(tr("巨图瓦片浏览模式暂不支持原图打印"), Chrome::Toast::Tone::Error);
        return;
    }
    const ExifParser::Dpi dpi = ExifParser::dpi(m_currentPath);
    PrintPreviewDialog dlg(m_currentImage, dpi.x, dpi.y, this);
    dlg.exec();
}

void MainWindow::onToggleFavorite()
{
    if (m_currentPath.isEmpty()) {
        return;
    }
    // 包内条目：收藏的是「包」本身——条目路径下次启动时没有已挂载的包可解析
    QString favPath = m_currentPath;
    if (ArchiveStore::isEntryPath(favPath)) {
        favPath = ArchiveStore::archivePathOf(favPath);
    }
    const int before = Config::instance().favorites().size();
    const bool wasFav = Config::instance().favorites().contains(favPath);
    Config::instance().toggleFavorite(favPath);
    refreshLibraryMenus();
    if (wasFav) {
        m_toast->showMessage(tr("已取消收藏"), Chrome::Toast::Tone::Info);
        return;
    }
    // 上限淘汰提示（键 config/bookmark/max_bookmarks，Config::maxBookmarks）：
    // 加入前已到上限 → 这一次必然挤掉最早的那条，如实告知而不是只说「已收藏」。
    const int cap = Config::instance().maxBookmarks();
    if (before >= cap) {
        m_toast->showMessage(tr("已收藏（书签已满 %1 个，最早的书签已移除）").arg(cap),
                             Chrome::Toast::Tone::Success);
    } else {
        m_toast->showMessage(tr("已收藏"), Chrome::Toast::Tone::Success);
    }
}

// 鼠标按键映射（C9~C12）：旧动作名 → 命令 ID → triggerCommand。
// 命令 ID 化（H1-7）之后不再维护第二份「动作名 → 槽」分支表：旧鼠标配置里的
// next/prev/fullscreen/close/context_menu… 全部由 CommandCatalog::findLegacy
// 解析成命令（.alias 就是为这几个非键盘动作名准备的），行为与改动前逐项一致。
// none / pan 仍由画布侧过滤，不到这里。
void MainWindow::onMouseAction(const QString &action)
{
    const CommandCatalog::Entry *e = CommandCatalog::findLegacy(action);
    if (!e) {
        qWarning() << "[mouse] 未知动作:" << action;
        return;
    }
    if (!triggerCommand(QString::fromLatin1(e->id))) {
        qWarning() << "[mouse] 命令未接线:" << QString::fromLatin1(e->id);
    }
}

void MainWindow::refreshLibraryMenus()
{
    auto fill = [this](QMenu *menu, const QStringList &list) {
        if (!menu) return;
        menu->clear();
        if (list.isEmpty()) {
            menu->addAction(tr("（空）"))->setEnabled(false);
            return;
        }
        for (const QString &p : list) {
            menu->addAction(QFileInfo(p).fileName(), this, [this, p]() {
                openFile(p);
            });
        }
    };
    fill(m_favMenu, Config::instance().favorites());
}

void MainWindow::syncThemeActions()
{
    // 勾选态=实际生效的模式：跟随系统时随系统深浅色走，菜单里显示的是真相。
    // 程序化 setChecked 必须挡信号：否则启动/系统切换时 toggled 会把本次勾选
    // 当成用户点击，反向写库并把「跟随系统」覆盖成显式 dark/light（实测翻车）。
    if (actDark) {
        // 勾选态取「运行态」而不是 config：设置页即时预览期间 config 还没写盘，
        // 用 config 会让菜单停在旧模式（预览 light 时仍勾着深色）。
        const bool dark = Theme::resolveMode(Theme::currentSetting()) == Theme::Mode::Dark;
        if (actDark->isChecked() != dark) {
            const QSignalBlocker b(actDark);
            actDark->setChecked(dark);
        }
    }
    // 系统深浅色切换（跟随系统）也走这里：局部 QSS 表面要一起刷新。
    refreshThemeSurfaces();
}

// ---------------------------------------------------------------------------
// SET-02 即时预览：设置页会话中的运行态下发 / 快照
// ---------------------------------------------------------------------------
bool MainWindow::applyLiveSetting(const QString &key, const QVariant &value, QString *error)
{
    // 验收注入：QUIKVIEW_TEST_LIVE_FAIL=1 时第一次即时应用强制失败，用来验证
    // 「应用失败 → 控件与运行态回退、不写盘、错误可见」。只影响进程内首次调用。
    // 验收注入：QUIKVIEW_TEST_LIVE_FAIL=1 时第一次即时应用强制失败（沿用 SET-02
    // 的老口径）；也可以写成具体的 setting key（如 view/show_tooltip），只让这一项
    // 的首次下发失败——批次03 验收要定向验证某个开关的失败回退，用后者。
    static const QString failTarget = []() {
        const QString v = qEnvironmentVariable("SOLEVIEW_TEST_LIVE_FAIL");
        return v.isEmpty() ? qEnvironmentVariable("QUIKVIEW_TEST_LIVE_FAIL") : v;
    }();
    static bool failUsed = false;
    if (!failUsed && !failTarget.isEmpty()
        && (failTarget == QLatin1String("1") || failTarget == key)) {
        failUsed = true;
        if (error)
            *error = tr("模拟失败：运行态拒绝本次即时应用（验收注入）。");
        return false;
    }

    if (key == QLatin1String("view/exif_small_font")) {
        const bool small = value.toBool();
        if (m_metadata)
            m_metadata->setSmallFont(small);
        if (m_statusOverlay)
            m_statusOverlay->setSmallFont(small);
        // 字号变化会改信息面板高度：预览时必须立刻按新尺寸排浮层，否则要等到
        // 关闭设置页才「跳」一下。重建布局是延迟激活的，紧接着再排一次校正。
        applyChromeLayout();
        QTimer::singleShot(0, this, [this]() { applyChromeLayout(); });
        return true;
    }

    if (key == QLatin1String("always_on_top")) {
        // SET-03：运行期一律走 applyTopmost 原生切带（无隐藏、无重建、无焦点丢失）。
        const bool wantTop = value.toBool();
        if (actualTopmost() != wantTop)
            applyTopmost(wantTop);
        // 勾选态跟真实窗口置顶走：设置页开关、Ctrl+A、右键菜单是三条入口，
        // 都改同一个运行态，菜单勾选必须反映实际，否则「勾着却没置顶」。
        if (actAlwaysOnTop) {
            const bool real = actualTopmost();
            if (actAlwaysOnTop->isChecked() != real) {
                const QSignalBlocker block(actAlwaysOnTop);
                actAlwaysOnTop->setChecked(real);
            }
        }
        return true;
    }

    if (key == QLatin1String("view/show_side_arrow")) {
        if (m_canvas)
            m_canvas->setSideArrowsEnabled(value.toBool());
        return true;
    }

    if (key == QLatin1String("view/show_zoom_control")) {
        // 运行态覆盖：会话内不写配置；关掉立即收浮标，打开立即按当前缩放补一次。
        m_liveZoomControlOverride = value.toBool();
        m_liveZoomControlOverrideSet = true;
        if (!m_liveZoomControlOverride) {
            if (m_zoomBadge)
                m_zoomBadge->hide();
        } else if (m_zoomBadge && m_canvas && !m_currentImage.isNull()) {
            refreshZoomBadge(m_canvas->zoom());
        }
        return true;
    }

    if (key == QLatin1String("view/show_anim_control")) {
        // SET-04 浏览页批次：运行态覆盖，会话内不写配置；帧号行由
        // updateInfoOverlay() 立即重排，模态设置页打开时也能看到信息行变化。
        // 该开关同时管辖播放控制栏（语义为超集）：显隐变化后一并重排。
        m_liveAnimControlOverride = value.toBool();
        m_liveAnimControlOverrideSet = true;
        updateInfoOverlay();
        syncPlayBarState();
        applyChromeLayout();
        return true;
    }

    // —— 全量即时化 B1 · 一般页四项 ——
    // 三项的运行态就是「下一次动作按新值判断」，消费点每次动作都现读 Config
    // （记忆文件夹 :2767 / 删除确认 :6406 / ESC 退出 :7311），设置页已写盘 sync()，
    // 会话内立刻按新值走；这里给出显式成功返回，失败注入时走设置页的统一回滚。
    if (key == QLatin1String("remember_browsed_folders")
        || key == QLatin1String("esc_exit")
        || key == QLatin1String("delete_confirm")) {
        return true;
    }

    if (key == QLatin1String("notify_corner")) {
        // 通知位置有真实的运行态：换位后立刻按新位置弹一条示例，切换即见效果，
        // 不必等下一次通知（单内 §2：不可只换控件形态，须有会话内可见反馈）。
        const bool corner = value.toBool();
        if (m_toast) {
            m_toast->setCorner(corner);
            m_toast->showMessage(corner ? tr("通知已改到右下角") : tr("通知已改到顶部居中"),
                                 Chrome::Toast::Tone::Success);
        }
        return true;
    }

    if (key.startsWith(QLatin1String("keyboard/"))
        && key.endsWith(QLatin1String("_enabled"))) {
        // 键盘页「启用」是即时项：配置由设置页在调用前写入，这里在切换点
        // 立即按新配置重装 13 个动作的热键表，保证会话内按键立刻按新表分发，
        // 不再等对话框关闭后的 onSettings() 统一重放。
        applyShortcutConfig();
        return true;
    }

    if (key == QLatin1String("theme")) {
        // 外观页即时预览：只切运行态，不写 config。appQss / 调色板由
        // Theme::applySetting 全局换；画布底色与信息浮层是各自 setStyleSheet 的
        // 局部表，必须单独重装，否则会停在旧主题（见 refreshThemeSurfaces 注释）。
        const QString theme = value.toString();
        if (theme != QLatin1String("dark") && theme != QLatin1String("light")
            && theme != QLatin1String("system")) {
            if (error)
                *error = tr("未知的主题值：%1").arg(theme);
            return false;
        }
        Theme::applySetting(*qApp, theme, themeScopeForLiveChange());
        syncThemeActions();          // 菜单勾选 + 局部表面刷新
        return true;
    }

    // —— 全量即时化批次18 · 浏览页「图片文件夹 1」行（#72）——
    // 消费点全是「动作期现读 Config」：菜单「复制到 / 移动到 1」与「打开 1」走
    // buildCopytoMenu（每次展开重建），转换对话框默认值走 BatchConvertDialog。
    // 设置页写盘 sync() 后本会话内即读到新值，这里只做可用性判定 + 探针留痕；
    // 空值与失效路径都允许保存（入口自行提示，不会把文件写错目录）。
    if (key == QLatin1String("etc/photo_folder_1")) {
        const QString path = value.toString().trimmed();
        const bool isDir = !path.isEmpty() && QFileInfo(path).isDir();
        if (etcProbeEnabled()) {
            QString out = qEnvironmentVariable("SOLEVIEW_FOLDER_PROBE_LOG");
            if (out.isEmpty())
                out = qEnvironmentVariable("QUIKVIEW_FOLDER_PROBE_LOG",
                                           QStringLiteral("Temp/etc-photo-folder-live.txt"));
            if (QFile f(out); f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
                QTextStream ts(&f);
                ts << "apply path=" << path
                   << " empty=" << (path.isEmpty() ? 1 : 0)
                   << " isdir=" << (isDir ? 1 : 0)
                   << " current=" << QFileInfo(m_currentPath).fileName()
                   << " copy_dest="
                   << (isDir ? QDir(path).filePath(QFileInfo(m_currentPath).fileName())
                             : QStringLiteral("-"))
                   << "\n";
            }
        }
        return true;
    }

    // —— 全量即时化批次22 · 杂项页三项（#84/#85/#86）——
    // 三项运行态都在动作期读 Config（单一 QSettings 实例），设置页 applyInstantValue
    // 写盘 sync() 后本会话内 getter 立即读到新值；这里补「会话内可见 / 即时动作」。
    if (key == QLatin1String("etc/disable_screensaver")) {
        // #86：屏保抑制是可即时调用的原生 API，切换点立即下发/还原，不等重启。
        // 退出时的兜底还原在 MainWindow 析构（applyScreensaverPrevention(false)）。
        const bool on = value.toBool();
        applyScreensaverPrevention(on);
        if (m_toast)
            m_toast->showMessage(on ? tr("已禁用屏幕保护（退出后自动恢复）")
                                    : tr("已恢复屏幕保护"),
                                 Chrome::Toast::Tone::Success);
        return true;
    }

    if (key == QLatin1String("etc/fit_window_to_image")) {
        // #85：消费点是「打开新图片时一次性」读 Config。会话内切换后，若当前
        // 已显示图片，立即按当前图调一次窗作为可见即时反馈；翻页/拖放仍不触发
        // （保持既有设计）。resize 引起的 zoomChanged 用 guard 屏蔽，不污染缩放记忆。
        if (value.toBool() && !m_currentImage.isNull()) {
            const QSize before = size();
            // 设置页非模态/模态 show 会在同一事件循环里回写主窗口尺寸；把调窗
            // 推到事件循环末尾，避免被这次 show 的布局回放覆盖（实测同步 resize
            // 当场就被还原）。m_fitWindowPending 由 fitWindowToImage 自清理。
            QTimer::singleShot(0, this, [this, before]() {
                if (m_currentImage.isNull())
                    return;
                m_zoomSaveGuard = true;
                m_fitWindowPending = true;
                fitWindowToImage();
                m_zoomSaveGuard = false;
                // 取证开关：仅验收探针置位时落盘调窗前后尺寸
                if (etcProbeEnabled()) {
                    if (QFile f(QStringLiteral("Temp/etc-fit-live.txt"));
                        f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                        QTextStream ts(&f);
                        ts << "image=" << m_currentImage.width() << "x" << m_currentImage.height() << "\n"
                           << "window_before=" << before.width() << "x" << before.height() << "\n"
                           << "window_after=" << width() << "x" << height() << "\n"
                           << "fit_applied=true\n";
                    }
                }
            });
        }
        if (m_toast)
            m_toast->showMessage(value.toBool() ? tr("已按图片大小调整窗口")
                                                : tr("已关闭按图调窗，窗口尺寸不再自动变化"),
                                 Chrome::Toast::Tone::Success);
        return true;
    }

    if (key == QLatin1String("etc/raw_thumbnail")) {
        // #84：后台解码线程在打开 RAW 时读 Config（rawThumbnail && !noRawLoad）。
        // 写盘后本会话内新值立即生效；提示区分与 #82「不打开 RAW」的联动。
        if (m_toast)
            m_toast->showMessage(value.toBool()
                                     ? tr("已开启 RAW 内嵌缩略图（下次打开 RAW 生效）")
                                     : tr("已关闭 RAW 内嵌缩略图（下次打开 RAW 生效）"),
                                 Chrome::Toast::Tone::Success);
        return true;
    }

    // —— 全量即时化批次21 · 杂项页三项（#81 翻页音效 / #82 不打开 RAW / #83 JPEG 同名 RAW）——
    if (key == QLatin1String("etc/pageturn_wav")) {
        // #81：消费点在每次翻页 / 幻灯片切页现读 Config，写盘后下一动作即按新值走。
        // 这一步补「点了就听得见」：打开时当场播同款 40ms 短音（跨过尚未写盘的旧值），
        // 关闭时明确说「翻页将静音」，不留「点了只写盘」的准假动作。
        const bool on = value.toBool();
        if (on)
            playPageturnTone(/*force=*/true);
        if (m_toast) {
            m_toast->showMessage(on ? tr("已开启翻页音效：翻页与幻灯片切页会响一声")
                                    : tr("已关闭翻页音效：翻页将静音"),
                                 Chrome::Toast::Tone::Success);
        }
        if (etcProbeEnabled())
            probeAppend(QStringLiteral("LIVE etc/pageturn_wav=%1 preview_played=%2")
                            .arg(on ? 1 : 0).arg(on ? 1 : 0));
        return true;
    }

    if (key == QLatin1String("etc/no_raw_load")) {
        // #82：消费点在解码线程与 onLoadFailed 两处现读 Config。这里给页面内可见反馈，
        // 并说明「当前已显示的图不会被撤掉」——设置项关的是「打开」，不是「换掉画面」。
        const bool on = value.toBool();
        if (m_toast) {
            m_toast->showMessage(on ? tr("已禁止打开 RAW：再打开 .nef/.cr2/.dng 会提示「已在设置中禁用 RAW 解码」")
                                    : tr("已允许打开 RAW：下次打开 RAW 走正常解码"),
                                 Chrome::Toast::Tone::Success);
        }
        if (etcProbeEnabled())
            probeAppend(QStringLiteral("LIVE etc/no_raw_load=%1").arg(on ? 1 : 0));
        return true;
    }

    if (key == QLatin1String("etc/skip_raw_when_jpg")) {
        // #83：过滤只在 open()/buildIndex 扫描时读键。已打开的目录不重开也能生效——
        // 直接复用既有「枚举+排序+过滤」重扫（同一纯函数、后台线程、只刷列表不解码），
        // 当前页位按锚点跟回，收尾再报一句「现在是几张」。
        const bool on = value.toBool();
        if (etcProbeEnabled())
            probeAppend(QStringLiteral("LIVE etc/skip_raw_when_jpg=%1").arg(on ? 1 : 0));
        if (activeWatchedDirectory().isEmpty()) {
            if (m_toast)
                m_toast->showMessage(tr("已保存同名 RAW 过滤设置：当前没有打开的文件夹，下次打开时生效"),
                                     Chrome::Toast::Tone::Success);
            return true;
        }
        if (m_dirRefreshInFlight) {
            // 正在扫：置脏补跑（本轮结果按旧口径），不谎报「已重扫」。
            m_dirRefreshDirty = true;
            if (m_toast)
                m_toast->showMessage(tr("正在扫描当前文件夹，完成后按新设置刷新列表"),
                                     Chrome::Toast::Tone::Success);
            return true;
        }
        m_dirRefreshNote = on ? tr("已按新设置重扫：同名 RAW 不再带进列表")
                              : tr("已按新设置重扫：同名 RAW 重新带进列表");
        startDirectoryRefresh(/*skipRawKnown=*/true, /*skipRawValue=*/on);
        return true;
    }

    if (key == QLatin1String("dock/buttons")) {
        // #9：自定义顺序即时预览。空串 = 出厂布局（走现行分支）。
        if (m_control) {
            const QString raw = value.toString().trimmed();
            // 空串必须传空表：sanitize("") 只剩「翻页组 + 锁」，会把四钮抹掉。
            m_control->setButtonLayout(raw.isEmpty() ? QStringList()
                                                     : DockLayout::sanitize(raw));
            applyChromeLayout();
            layoutPlayBar();
        }
        return true;
    }

    if (key == QLatin1String("dock/style")) {
        // DOCK-2：换样式只改外壳与滑条长度/排布，动作/锁定/自动显隐全共用。
        // 这里同时重排铬件，播放栏、总览、缩略图栏的让位关系都挂在 m_control
        // 的几何上，必须立刻跟着走；未知值回落悬浮。
        if (m_control) {
            m_control->setStyle(Chrome::ControlBar::styleFromString(value.toString()));
            applyChromeLayout();
            layoutPlayBar();
        }
        return true;
    }

    if (key == QLatin1String("imageproc/canvas_bg")) {
        // UI-001 §3.8：画布背景材质即时预览（棋盘/纯色），颜色随当前主题令牌。
        if (m_canvas)
            m_canvas->setCanvasBackdrop(value.toString() == QLatin1String("solid")
                                            ? int(UiStyle::canvas::Backdrop::Solid)
                                            : int(UiStyle::canvas::Backdrop::Checker));
        return true;
    }

    if (key == QLatin1String("imageproc/show_transparency")) {
        // 显示透明区域即时预览（返工三控件之二）。
        if (m_canvas)
            m_canvas->setShowTransparency(value.toBool());
        return true;
    }

    if (key == QLatin1String("imageproc/canvas_shadow")) {
        // 图片阴影即时预览：只切屏幕预览层，不触碰任何导出路径。
        if (m_canvas)
            m_canvas->setImageShadowEnabled(value.toBool());
        return true;
    }

    if (key == QLatin1String("view/overlay_filename")) {
        // 批次03 #10：消费点在 showNameOverlay()（Shift+Tab 触发时读 Config）。
        // 开启时立刻预览一次当前图，关闭时把已经在屏上的浮层收掉——设置页是模态的，
        // 只看 ini 变化不算「可观察」，这里是会话内真实可见的那一下。
        if (!value.toBool()) {
            if (m_nameOverlayTimer)
                m_nameOverlayTimer->stop();
            if (m_nameOverlayFade)
                m_nameOverlayFade->stop();
            if (m_nameOverlay) {
                m_nameOverlay->hide();
                if (m_nameOverlayFx)
                    m_nameOverlayFx->setOpacity(0.0);
            }
        } else if (!m_livePreviewQuiet && m_canvas && !m_currentPath.isEmpty()) {
            showNameOverlayNow();   // 写盘发生在门槛之后，这里不能再回读旧值
        }
        return true;
    }

    if (key == QLatin1String("view/save_zoom_state")) {
        // 批次03 #11：消费点在 zoomChanged（上一处 lambda，配置开关 + 当前路径）。
        // 开启时立刻按当前画面补记一次，让「下次打开这张图恢复」在本会话就有基线；
        // 关闭不回清既有记忆——和旧行为一致，不替用户删数据。
        if (value.toBool() && m_canvas && !m_currentPath.isEmpty() && !m_currentImage.isNull()) {
            const QString st = m_canvas->isFitToWindow() ? QStringLiteral("fit")
                             : m_canvas->isFitToWidth()  ? QStringLiteral("width")
                                                         : QString::number(m_canvas->zoom(), 'f', 4);
            Config::instance().setSavedViewState(m_currentPath, st);
        }
        return true;
    }

    if (key == QLatin1String("view/show_tooltip")) {
        // 批次03 #15：两处消费点（Chrome::TooltipHint::hover 与 QEvent::ToolTip 过滤）
        // 都读同一个键，写盘后下一次悬停即生效；这里负责把已经亮着的提示当场收掉。
        // TooltipHint 的 m_tip 是铬件私有成员，主窗口只做 QToolTip::hideText() 并按
        // 主题令牌重绘两条铬件，自绘提示在下一帧自然消失（不反向依赖私有接口）。
        if (!value.toBool()) {
            QToolTip::hideText();
            if (m_topBar)
                m_topBar->update();
            if (m_control)
                m_control->update();
        }
        return true;
    }

    if (key == QLatin1String("imageproc/gif_transparent")
        || key == QLatin1String("imageproc/gif_custom_color")) {
        // GIF 铺底档 / 自定义色即时重绘（翻页批次 2）：当前图是 GIF 才重铺，
        // 其他格式不受影响；动画下一帧起也按新背景铺（showAnimFrame 现读）。
        if (key == QLatin1String("imageproc/gif_transparent"))
            m_liveGifTransparent = qBound(0, value.toInt(), 4);
        redrawGifBackdrop();
        return true;
    }

    // —— 全量即时化批次05 · 图像处理页五项（#24/#29/#30）——
    if (key == QLatin1String("imageproc/interpolate")) {
        // #29 插值算法：设置页值是 "0"/"1"/"2"（0 bilinear / 1 bicubic / 2 lanczos）。
        // setInterpolationMode 会同步桥键 config/interpolation、菜单勾选，并对当前
        // 画面做一次重新采样——缩放到 25% 时切换，锯齿/锐度当场可见。
        const QString v = value.toString();
        const QString mode = (v == QLatin1String("0"))   ? QStringLiteral("bilinear")
                           : (v == QLatin1String("1"))   ? QStringLiteral("bicubic")
                           : (v == QLatin1String("2"))   ? QStringLiteral("lanczos")
                                                         : QString();
        if (mode.isEmpty()) {
            if (error)
                *error = tr("未知的插值档位：%1").arg(v);
            return false;
        }
        setInterpolationMode(mode);
        return true;
    }

    if (key == QLatin1String("imageproc/preview_mode")) {
        // #24 先显示低品质图片：解码在后台线程，消费点是「下一次 startFullDecode」。
        // 覆盖位给解码线程读，设置页随后写盘；失败注入时覆盖不落地，不会分叉。
        m_livePreviewMode = value.toBool() ? 1 : 0;
        if (m_cache)
            m_cache->setPreviewModeLive(true, value.toBool());
        return true;
    }

    if (key == QLatin1String("imageproc/pageturn_fx")) {
        // #30 翻页效果：showImage 的换页分支现读这一档。覆盖位让「下一次翻页」
        // 当场按新档位过渡；实际用到的档位记进 m_lastPageTurnFxUsed 供验收。
        const int fx = qBound(0, value.toInt(), 3);
        m_livePageTurnFx = fx;
        return true;
    }

    if (key == QLatin1String("imageproc/image_icc")) {
        // P0-d：就绪帧缓存键含 ICC 开关；切换后旧就绪帧作废，强制按新开关重解，不串帧。
        // （HDR tone map 开关同理：本版无入口，若后续启用也须在此 clearFull。）
        if (m_cache)
            m_cache->clearFull();
        return true;
    }

    if (key == QLatin1String("imageproc/monitor_icc")) {
        // 显示器 ICC 开关即时对照（SDR 验证版）：开=按当前屏 profile 重转，
        // 关=还原 sRGB 显示。源 pixmap 始终是 sRGB，来回切换不累积误差。
        if (m_canvas)
            m_canvas->reapplyMonitorIcc();
        return true;
    }

    // —— 全量即时化批次04 · 图像处理页四项（#20 / #21 / #22 / #23）——
    // 四项的运行态都在画布/缓存对象上，切换点直接改对象并当场给一次可见结果，
    // 不读配置、不写盘（写盘由设置页 applyInstantValue 紧接着做，避免时序分叉）。
    if (key == QLatin1String("imageproc/strong_sharpen")) {
        // #20：锐化只在「Lanczos + 缩小到 100% 以下」的重采样路径上有差异。
        // 改值后作废采样记账并立刻重算一次，这次重算就是会话内可见的那一下；
        // 100% / 放大 / 非 Lanczos 下画面不变属预期（状态行会写明当前条件）。
        if (m_canvas)
            m_canvas->setStrongSharpen(value.toBool());
        return true;
    }

    if (key == QLatin1String("imageproc/cache_image")) {
        // #21：空闲预读开关。打开＝当场把前后相邻图排进预读队列（状态行里的
        // 预读启动次数/命中计数立刻会动）；关闭＝不再发起新预读，已缓存的图保留。
        const bool on = value.toBool();
        if (on) {
            // 推一拍再预读：不在开关信号栈里同步解码，也不让刚写入的配置与
            // 本次下发互相覆盖。
            QTimer::singleShot(0, this, [this]() { preloadNeighborsNow(); });
            if (m_toast)
                m_toast->showMessage(tr("已开启缓存下一张：正在预读相邻图片"),
                                     Chrome::Toast::Tone::Success);
        } else if (m_toast) {
            m_toast->showMessage(tr("已关闭缓存下一张：不再预读相邻图片（已缓存的图保留）"),
                                 Chrome::Toast::Tone::Success);
        }
        return true;
    }

    if (key == QLatin1String("imageproc/cache_size_mb")) {
        // #22：缓存大小数值框。运行态就是 ImageCache 的淘汰水位，切换点立即改，
        // 越界值与 Config 同一夹取口径（64..4096）；toast 报「上限 + 当前已用」，
        // 让用户当场看到落到了哪个值、现在占了多少。
        const int mb = qBound(64, value.toInt(), 4096);
        if (m_cache) {
            m_cache->setFullCacheLimit(mb);
            if (m_toast) {
                m_toast->showMessage(
                    tr("缓存上限已改为 %1 MB（当前已用 %2 MB）")
                        .arg(mb)
                        .arg(QString::number(m_cache->fullCacheBytes() / 1048576.0, 'f', 1)),
                    Chrome::Toast::Tone::Success);
            }
        }
        return true;
    }

    if (key == QLatin1String("imageproc/tile_store")) {
        // K5：开关只决定「下一次打开」是否走瓦片路径；当前画面与在飞建层不动，
        // 不即时重排画布。返回 true 让设置页按既有即时项流程立刻写盘。
        return true;
    }

    if (key == QLatin1String("imageproc/align_top_when_large")) {
        // #23：大图从顶部显示。切到关＝大图当场回到垂直居中，切到开＝当场滚到顶；
        // 图不高于视口时两态没有可观察差异（属预期）。
        if (m_canvas)
            m_canvas->applyAlignTopWhenLargeLive(value.toBool());
        return true;
    }

    if (key == QLatin1String("imageproc/perf_budget")) {
        // #96：运行态就是配置本身——消费点（wholeImageBudgetFor）在下次打开大图时
        // 现读 Config，没有需要下发的镜像状态。返回 true 让设置页按即时项流程写盘。
        return true;
    }

    if (error)
        *error = tr("未知的即时设置项：%1").arg(key);
    return false;
}

// 设置页开着时，把换肤范围收窄到主窗口：qApp 级 setStyleSheet 会对整个应用
// 做一次全量 repolish，设置页那棵大树让这段从 ~4ms 涨到 0.9~1.2s；主窗口级
// 只 repolish 自己这棵树（设置页作为子窗口跟着一起换），实测约 0.1s。
// 真正的 qApp 全局表在设置页销毁后补装（见 openSettings 里的 destroyed 连接），
// 那时应用里只剩主窗口，代价回落到几毫秒。
QWidget *MainWindow::themeScopeForLiveChange() const
{
    return (m_settingsDlg && m_settingsDlg->isVisible()) ? const_cast<MainWindow *>(this)
                                                         : nullptr;
}

void MainWindow::refreshThemeSurfaces()
{    for (auto *dialog : findChildren<SettingsDialog *>())
        dialog->syncAppliedTheme(Theme::currentSetting());
    if (m_canvas)
        m_canvas->setCanvasBackdrop(Config::instance().canvasBackdrop()
                                        == QLatin1String("solid")
                                    ? int(UiStyle::canvas::Backdrop::Solid)
                                    : int(UiStyle::canvas::Backdrop::Checker));
    if (m_loadStatus && m_loadStatus->isVisible()) {
        // 主题切换：状态标签重取令牌色（等待/失败两种样式在显示时重算）
        const bool error = m_loadFailed;
        const QString text = m_loadStatus->text();
        showLoadStatus(text, error);
    }
    if (m_metadata)
        m_metadata->refreshThemeStyle();
    if (m_layerPanel)
        m_layerPanel->setStyleSheet(UiStyle::panelQss());
    if (m_photoFolderPanel)
        m_photoFolderPanel->refreshThemeStyles();
    if (m_topBar)
        m_topBar->update();
    if (m_control)
        m_control->update();
    ThemeProbe::mark(ThemeProbe::currentSeq(), "surfaces-done", "");
}

QVariant MainWindow::liveSettingValue(const QString &key) const
{    if (key == QLatin1String("dock/buttons")) {
        if (!m_control)
            return QString();
        // 未自定义 = 空串（不把出厂序当成"已保存"）。
        return m_control->hasCustomLayout()
                   ? DockLayout::serialize(m_control->buttonLayout())
                   : QString();
    }
    if (key == QLatin1String("view/exif_small_font")) {
        if (m_metadata)
            return m_metadata->smallFont();
        if (m_statusOverlay)
            return m_statusOverlay->smallFont();
        return Config::instance().exifSmallFont();
    }
    if (key == QLatin1String("always_on_top"))
        return actualTopmost();
    if (key == QLatin1String("view/show_side_arrow"))
        return m_canvas ? m_canvas->sideArrowsEnabled() : true;
    if (key == QLatin1String("view/show_zoom_control")) {
        return m_liveZoomControlOverrideSet ? m_liveZoomControlOverride
                                            : Config::instance().showZoomControl();
    }
    if (key == QLatin1String("view/show_anim_control")) {
        return m_liveAnimControlOverrideSet ? m_liveAnimControlOverride
                                            : Config::instance().showAnimControl();
    }
    // 批次03：这三项的运行态就是配置本身（消费点每次读 Config），没有额外覆盖态；
    // 返回配置值，验收脚本可以直接对「设置页显示值 ↔ 运行态」做一致性比对。
    if (key == QLatin1String("view/overlay_filename"))
        return Config::instance().overlayFilename();
    if (key == QLatin1String("view/save_zoom_state"))
        return Config::instance().saveZoomState();
    if (key == QLatin1String("view/show_tooltip"))
        return Config::instance().showTooltip();
    // 批次04：四项的运行态各读真实对象（画布强锐化/大图对齐、缓存淘汰水位），
    // 不做镜像成员，避免「控件显示值」与「实际生效值」两套来源。
    if (key == QLatin1String("imageproc/strong_sharpen"))
        return m_canvas ? m_canvas->strongSharpen() : Config::instance().strongSharpen();
    if (key == QLatin1String("imageproc/cache_image"))
        return Config::instance().cacheNextImage();
    if (key == QLatin1String("imageproc/cache_size_mb"))
        return m_cache ? m_cache->fullCacheLimitMb() : Config::instance().cacheSizeMb();
    if (key == QLatin1String("imageproc/perf_budget"))
        return Config::instance().perfBudgetTier();
    if (key == QLatin1String("imageproc/align_top_when_large"))
        return m_canvas ? m_canvas->alignTopWhenLarge() : Config::instance().alignTopWhenLarge();
    // 批次05：五项优先返回会话内覆盖，没有覆盖时回落配置。
    if (key == QLatin1String("imageproc/interpolate"))
        return QString::number(m_interpMode);   // 与设置页 data（"0"/"1"/"2"）同口径
    if (key == QLatin1String("imageproc/preview_mode"))
        return m_livePreviewMode >= 0 ? (m_livePreviewMode != 0)
                                      : Config::instance().previewMode();
    if (key == QLatin1String("imageproc/pageturn_fx"))
        return m_livePageTurnFx >= 0 ? m_livePageTurnFx : Config::instance().pageTurnFx();
    if (key == QLatin1String("imageproc/gif_transparent"))
        return m_liveGifTransparent >= 0 ? m_liveGifTransparent
                                         : Config::instance().gifTransparent();
    if (key == QLatin1String("imageproc/canvas_bg"))
        return m_canvas ? (m_canvas->canvasBackdrop() == int(UiStyle::canvas::Backdrop::Solid)
                               ? QStringLiteral("solid") : QStringLiteral("checker"))
                        : Config::instance().canvasBackdrop();
    // 底栏样式（DOCK-2）：运行态读控件自身，回滚基线以此为准。
    if (key == QLatin1String("dock/style"))
        return m_control ? Chrome::ControlBar::styleKey(m_control->style())
                        : QStringLiteral("floating");
    return QVariant();
}

QString MainWindow::batch21RuntimeDump() const
{
    const QString dir = activeWatchedDirectory();
    const QStringList files = m_dir ? m_dir->files() : QStringList();
    QStringList names;
    for (const QString &f : files)
        names << QFileInfo(f).fileName();
    QString out;
    out += QStringLiteral("dir=%1 count=%2 files=%3\n")
               .arg(dir.isEmpty() ? QStringLiteral("(none)") : dir)
               .arg(files.size())
               .arg(names.isEmpty() ? QStringLiteral("(empty)") : names.join(QLatin1Char('|')));
    out += QStringLiteral("current=%1 img=%2 failed=%3 failure=\"%4\"\n")
               .arg(m_currentPath.isEmpty() ? QStringLiteral("(none)")
                                            : QFileInfo(m_currentPath).fileName())
               .arg(m_currentImage.isNull()
                        ? QStringLiteral("null")
                        : QStringLiteral("%1x%2").arg(m_currentImage.width())
                                                 .arg(m_currentImage.height()))
               .arg(m_loadFailed ? 1 : 0)
               .arg(m_lastFailureText);
    return out;
}

QString MainWindow::imageProcLiveStateDump() const
{
    // 批次04：只读真实对象——插值档、当前缩放、画布强锐化标记、大图对齐标记、
    // 缓存上限与实际占用、预读是否开、命中/未命中/预读启动次数。验收脚本据此判
    // 「切换后运行态真的变了」，而不只是 ini 变了。
    const QString cur = m_currentPath.isEmpty() ? QStringLiteral("(none)")
                                                : QFileInfo(m_currentPath).fileName();
    QString out = QStringLiteral(
                      "interp=%1 zoom=%2 sharp=%3 align=%4 cacheLimit=%5 cacheUsed=%6 "
                      "hits=%7 misses=%8 preloadStarts=%9 preloadOn=%10 cur=%11")
                      .arg(m_canvas ? m_canvas->interpolationMode() : -1)
                      .arg(m_canvas ? QString::number(m_canvas->zoom(), 'f', 4)
                                    : QStringLiteral("na"))
                      .arg(m_canvas && m_canvas->strongSharpen() ? 1 : 0)
                      .arg(m_canvas && m_canvas->alignTopWhenLarge() ? 1 : 0)
                      .arg(m_cache ? m_cache->fullCacheLimitMb() : -1)
                      .arg(m_cache ? m_cache->fullCacheBytes() : -1)
                      .arg(m_cache ? m_cache->cacheHits() : -1)
                      .arg(m_cache ? m_cache->cacheMisses() : -1)
                      .arg(m_cache ? m_cache->preloadStarts() : -1)
                      .arg(Config::instance().cacheNextImage() ? 1 : 0)
                      .arg(cur);
    if (m_canvas) {
        // 大图对齐的可观察量：视口纵向滚动位置（0=顶、居中=中段），以及图片显示
        // 高度是否超过视口（否则两态本来就无差异，说明原因用）。
        auto *vb = m_canvas->verticalScrollBar();
        out += QStringLiteral(" vscroll=%1/%2 larger=%3")
                   .arg(vb->value())
                   .arg(vb->maximum())
                   .arg(m_canvas->viewport() && m_canvas->zoom() > 0.0
                             && m_currentImage.height() * m_canvas->zoom()
                                    > m_canvas->viewport()->height()
                             ? 1
                             : 0);
    }
    // 批次05：解码覆盖位、翻页档、画布背景、GIF 铺底、菜单勾选态。
    out += QStringLiteral(" preview=%1 pagefx=%2 lastfx=%3 backdrop=%4 gif=%5 menu=%6")
               .arg(m_livePreviewMode >= 0 ? (m_livePreviewMode != 0 ? 1 : 0)
                                           : (Config::instance().previewMode() ? 1 : 0))
               .arg(m_livePageTurnFx >= 0 ? m_livePageTurnFx : Config::instance().pageTurnFx())
               .arg(m_lastPageTurnFxUsed)
               .arg(m_canvas ? (m_canvas->canvasBackdrop()
                                        == int(UiStyle::canvas::Backdrop::Solid)
                                    ? QStringLiteral("solid") : QStringLiteral("checker"))
                             : QStringLiteral("na"))
               .arg(m_liveGifTransparent >= 0 ? m_liveGifTransparent
                                              : Config::instance().gifTransparent())
               .arg(QStringLiteral("%1%2%3")
                        .arg(actInterpFast && actInterpFast->isChecked() ? 1 : 0)
                        .arg(actInterpSmooth && actInterpSmooth->isChecked() ? 1 : 0)
                        .arg(actInterpLanczos && actInterpLanczos->isChecked() ? 1 : 0));
    return out;
}

QString MainWindow::viewLiveStateDump() const
{
    // 「运行态」不读配置、只读真实对象：浮层在不在屏上、这张图的缩放记忆条目、
    // 系统工具提示是否可见。验收脚本据此判断「切换后行为真的变了」，而不是只看 ini。
    return QStringLiteral("overlayvis=%1 opacity=%2 saved=%3 tipvis=%4 cur=%5")
        .arg(m_nameOverlay && m_nameOverlay->isVisible() ? 1 : 0)
        .arg(m_nameOverlayFx ? QString::number(m_nameOverlayFx->opacity(), 'f', 2)
                             : QStringLiteral("na"))
        .arg(Config::instance().savedViewState(m_currentPath))
        .arg(QToolTip::isVisible() ? 1 : 0)
        .arg(m_currentPath.isEmpty() ? QStringLiteral("(none)")
                                     : QFileInfo(m_currentPath).fileName());
}

bool MainWindow::grabCanvasTo(const QString &path) const
{
    return m_canvas && !path.isEmpty() && m_canvas->grab().save(path);
}

// 退出流程（2026-11-10 返工）：标题栏 × / F4 / 右键退出 / X / Ctrl+Q /
// Esc 退出 / 自定义按键 close / 系统 Alt+F4 最终都汇聚到 closeEvent。
// 设置窗口是非模态 QDialog，Qt 的 WA_QuitOnClose 只认主窗口，主窗口一关
// 应用就结束，确认框里的「继续编辑」形同虚设。这里先把退出决定交给设置
// 窗口自己的三选一：选完窗口仍可见（继续编辑，或保存被冲突/写盘失败拦下）
// 就作废本次关闭，主窗口与草稿都保留。
void MainWindow::cancelBackgroundBuild()
{
    m_closing = true;
    if (m_pngCancel) {
        m_pngCancel->store(true);
        m_pngCancel.reset();
    }
    m_pngBuilding = false;
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (m_settingsDlg && m_settingsDlg->isVisible()) {
        m_settingsDlg->reject();
        if (m_settingsDlg && m_settingsDlg->isVisible()) {
            event->ignore();
            return;
        }
    }
    // P1：关闭路径只置取消令牌，不等待 Heavy（build 在下一 256 行带边界自行退出）。
    // 晚到回投由 m_closing + QPointer 丢弃，窗口销毁后不会再有裸 this 目标。
    PerfProbe::mark(PerfProbe::currentSeq(), "png-close-cancel",
                    m_pngBuilding ? "building=1" : "building=0");
    cancelBackgroundBuild();
    // #53：停止两路目录监视。网络那路的 removePaths 在监视线程里做，退出流程
    // 不会因为共享已断而卡在 SMB 超时上（m_closing 已置位，迟到事件全部丢弃）。
    stopDirectoryWatching();
    // 关闭时落盘窗口几何（窗口几何持久化单）：最大化态记 true，但 x/y/w/h
    // 一律取 normalGeometry() 的还原态，恢复时才能「先摆普通态再最大化」。
    // 设置窗仍可见而本次关闭被作废时上面已 return，不会误记。
    const QRect ng = normalGeometry();
    QRect g = ng.isValid() ? ng : geometry();
    if (m_pictureBorderless)
        g = m_pictureBorderless->normalGeometry;
    // Windows 最大化时会给窗口外包一层不可见缩放边框（本机 8px），normalGeometry()
    // 返回的是「缩进后」的还原矩形；直接落盘会让下次「取消最大化」整体右下偏移
    // 并缩水 2×内缩量。这里用「最大化帧矩形 − 所在屏可用区左上」反推内缩量补回，
    // 使落盘口径与普通态 geometry() 一致（普通态实测 geometry()==帧矩形）。
    if (isMaximized() && windowHandle()) {
        if (QScreen *scr = windowHandle()->screen()) {
            const QPoint d = frameGeometry().topLeft() - scr->availableGeometry().topLeft();
            if (d.x() < 0 && d.x() >= -64 && d.y() < 0 && d.y() >= -64) {
                g.translate(d.x(), d.y());
                g.setWidth(g.width() - 2 * d.x());
                g.setHeight(g.height() - 2 * d.y());
            }
        }
    }
    Config::instance().setWindowGeometry(g.x(), g.y(), g.width(), g.height(),
        m_pictureBorderless ? m_pictureBorderless->maximized : isMaximized());

    QMainWindow::closeEvent(event);
}

void MainWindow::pushAppMenuRunState(SettingsDialog *dlg)
{
    if (!dlg) {
        return;
    }
    SettingsDialog::AppMenuRunState s;
    s.hasImage = !m_currentImage.isNull();
    s.sortMode = Config::instance().sortMode();
    s.sortDescending = Config::instance().sortDescending();
    s.currentViewMode = (m_spreadMode == 3) ? QStringLiteral("spread_l2r")
                      : (m_spreadMode == 4) ? QStringLiteral("spread_r2l")
                      : (m_zoomMode == 0)   ? QStringLiteral("actual")
                      : (m_zoomMode == 1)   ? QStringLiteral("fit")
                                            : QStringLiteral("fitwidth");
    s.currentInterp = (m_interpMode == 0) ? QStringLiteral("fast")
                    : (m_interpMode == 1) ? QStringLiteral("smooth")
                                          : QStringLiteral("lanczos");
    s.currentEffect = (m_effect == 0) ? QStringLiteral("none")
                    : (m_effect == 1) ? QStringLiteral("soften")
                                      : QStringLiteral("sharpen");
    s.zoomLocked = m_zoomLocked;
    s.netRotation = m_netRotation;
    s.negative = m_negative;
    s.flippedH = m_flipH;
    s.flippedV = m_flipV;
    s.alwaysOnTop = actualTopmost();
    s.checked.insert(QStringLiteral("always_on_top"), s.alwaysOnTop);
    s.checked.insert(QStringLiteral("zoom_lock"), s.zoomLocked);
    s.checked.insert(QStringLiteral("fx_negative"), s.negative);
    s.checked.insert(QStringLiteral("fx_flipv"), s.flippedV);
    s.checked.insert(QStringLiteral("fx_fliph"), s.flippedH);
    s.checked.insert(QStringLiteral("sort_desc"), s.sortDescending);
    s.checked.insert(QStringLiteral("group_raw_jpg"), Config::instance().groupRawJpg());
    s.checked.insert(QStringLiteral("group_show_raw"), Config::instance().groupShowRaw());
    // 依赖当前图片的命令在没有图片时禁用（与真实菜单的可用态同源）
    for (const char *id : { "nav_next", "nav_prev", "nav_first", "nav_last", "nav_next10",
                            "nav_prev10", "nav_rand_back", "nav_rand_fwd", "nav_folder_next",
                            "nav_folder_prev", "zoom_in", "zoom_out", "zoom_in1", "zoom_out1",
                            "zoom_100", "image_info", "copy_clipboard", "copy_folder",
                            "copy_exif", "copy_path", "copy_visible", "copy_file",
                            "rename_file", "open_editor", "delete_file", "wallpaper",
                            "print" }) {
        s.enabled.insert(QLatin1String(id), s.hasImage);
    }
    dlg->setAppMenuRunState(s);
}

void MainWindow::onSettings()
{    // 已开着就把它提到前面，不叠第二个（F5 连按、菜单重复点击都会走到这里）。
    if (m_settingsDlg) {
        m_settingsDlg->raise();
        m_settingsDlg->activateWindow();
        return;
    }

    // 非模态打开：模态（exec）会让 Qt 把主窗口在 Win32 层 disable，主窗口收不到
    // 鼠标消息，标题栏拖动失效——这正是需求池里「设置打开时主窗口无法拖动」的成因。
    // 用 show() 后主窗口保持可交互，设置窗口自身也能拖（它自己的标题栏拖动实现）。
    auto *dlg = new SettingsDialog(this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    m_settingsDlg = dlg;
    pushAppMenuRunState(dlg);
    // 关闭（accept / reject / 点 ×）后统一收尾；destroyed 保证点 × 走的 close()
    // 也不会漏掉运行态重放。
    connect(dlg, &QDialog::finished, this, [this]() { finishSettings(); });
    // 预览期主窗口挂着自己的局部样式表（见 themeScopeForLiveChange），全局表则
    // 停在换肤前的旧值。设置页销毁后：清掉主窗局部表，按最终配置补装一次 qApp
    // 全局表——此时设置页那棵树已不在，代价回落到几毫秒；否则菜单、提示等
    // 独立顶层窗口会停在旧主题。
    connect(dlg, &QObject::destroyed, this, [this]() {
        // destroyed 发出时设置页的子控件还没析构，此刻清局部表/装全局表仍要 0.3~0.9s。
        // 排到下一轮事件循环：整棵树已析构，两步合计回落到毫秒级。清表在前、装表
        // 在后，同一轮里完成，用户只会看到最终态，不会闪一帧旧配色。
        QTimer::singleShot(0, this, [this]() {
            ThemeProbe::mark(ThemeProbe::currentSeq(), "close-clear-start", "");
            setStyleSheet(QString());
            ThemeProbe::mark(ThemeProbe::currentSeq(), "close-clear-done", "");
            Theme::applySetting(*qApp, Config::instance().theme());
            ThemeProbe::mark(ThemeProbe::currentSeq(), "close-global-done", "");
            syncThemeActions();
        });
    });
    dlg->show();
}

// 设置关闭后的收尾。内容与原 exec() 返回后那段完全一致：清预览会话覆盖、
// 重放主题/磨砂/幻灯片间隔/运行态/键盘自定义。设置页是即时写盘，
// 所以「取消」不需要在这里回滚（草稿回滚由 SettingsDialog 自己负责）。
void MainWindow::finishSettings()
{
    m_settingsDlg = nullptr;
    // 预览会话结束：清掉运行态覆盖，之后一律以配置为准（保存=新值，取消=旧值）。
    m_liveZoomControlOverrideSet = false;
    m_liveAnimControlOverrideSet = false;
    // 批次05：五项覆盖位一并复位。取消/✕ 时设置页已把配置回滚到基线，这里清覆盖
    // 正好让运行态跟着配置回到基线；保存时配置=新值，覆盖清掉后行为不变。
    m_livePreviewMode = -1;
    m_livePageTurnFx = -1;
    m_liveGifTransparent = -1;
    if (m_cache)
        m_cache->setPreviewModeLive(false, true);
    // 设置页可能改了主题（三档）；按当前取值重新解析应用（system 时随系统）。
    // 磨砂开关要先落进 UiStyle，否则 appQss() 里菜单底还是旧的不透明度。
    const QString theme = Config::instance().theme();
    // 换肤本身已由预览链路按新令牌做完；这里只把令牌开关与来源值对齐。
    // 真正的 qApp 全局表补齐放到设置页销毁之后（onSettings 里的 destroyed 连接）：
    // 此刻设置页那棵树还在，qApp 级 setStyleSheet 要 0.9~1.2s，会表现成
    // 「关设置页卡一下」。销毁后再装，代价回落到几毫秒。
    UiStyle::setBlurMaterial(Config::instance().blurMaterial());
    Theme::currentSetting() = theme;
    syncThemeActions();   // 菜单勾选态跟着新主题走
    m_slideshowTimer->setInterval(Config::instance().slideshowIntervalMs());
    applyRuntimeSettings();
    applyShortcutConfig();   // 键盘自定义：保存立即生效；取消时配置已回滚，重装回旧值
    // 设置页关闭后按最终配置回补播放栏显隐与几何。
    syncPlayBarState();
    applyChromeLayout();
}

void MainWindow::onAbout()
{
    QMessageBox::about(this, tr("关于 SoleView"),
                       tr("<h3>SoleView</h3>"
                          "<p>版本 %1</p>"
                          "<p>MIT 许可证开源，零遥测、零推广。</p>"
                          "<p>官网：<a href=\"https://xdst2.github.io/soleview/\">https://xdst2.github.io/soleview/</a><br>"
                          "GitHub：<a href=\"https://github.com/xdsT2/soleview\">https://github.com/xdsT2/soleview</a><br>"
                          "QQ 交流群：1134122173</p>")
                           .arg(QStringLiteral(SOLEVIEW_VERSION)));
}

// ---------------------------------------------------------------------------
// 键盘 / 拖放
// ---------------------------------------------------------------------------

// 「顶端菜单隐藏时显示文件名 (Shift+TAB)」：胶囊（控制栏）隐藏时才响应，
// 画布顶部居中显示「文件名 + 序号」，3s 后淡出（键 view/overlay_filename）。
void MainWindow::showNameOverlay()
{
    if (!m_canvas || !Config::instance().overlayFilename()) {
        return;
    }
    showNameOverlayNow();
}

void MainWindow::showNameOverlayNow()
{
    if (!m_canvas) {
        return;
    }
    if (!m_nameOverlay) {
        m_nameOverlay = new QLabel(m_canvas->viewport());
        m_nameOverlay->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_nameOverlay->setAlignment(Qt::AlignCenter);
        m_nameOverlay->setStyleSheet(QStringLiteral(
            "background: %1; color: %2; border-radius: 6px;"
            "padding: 6px 14px; font-size: 13px;")
            .arg(QLatin1String(UiStyle::OverlayBg), QLatin1String(UiStyle::OverlayText)));
        m_nameOverlayFx = new QGraphicsOpacityEffect(m_nameOverlay);
        m_nameOverlayFx->setOpacity(0.0);
        m_nameOverlay->setGraphicsEffect(m_nameOverlayFx);
        m_nameOverlayFade = new QPropertyAnimation(m_nameOverlayFx, "opacity", this);
        m_nameOverlayTimer = new QTimer(this);
        m_nameOverlayTimer->setSingleShot(true);
        m_nameOverlayTimer->setInterval(3000);   // 交办单验收：3s 消失
        connect(m_nameOverlayTimer, &QTimer::timeout, this, [this]() {
            m_nameOverlayFade->stop();
            m_nameOverlayFade->setDuration(280);
            m_nameOverlayFade->setStartValue(m_nameOverlayFx->opacity());
            m_nameOverlayFade->setEndValue(0.0);
            m_nameOverlayFade->start();
        });
    }
    const QString name = m_currentPath.isEmpty()
                             ? tr("(无图片)") : QFileInfo(m_currentPath).fileName();
    QString text = name;
    if (m_dir && m_dir->isValid() && m_dir->count() > 0) {
        text += QStringLiteral("   %1 / %2").arg(m_dir->index() + 1).arg(m_dir->count());
    }
    m_nameOverlay->setText(text);
    placeNameOverlay();
    m_nameOverlay->show();
    m_nameOverlay->raise();
    m_nameOverlayFade->stop();
    m_nameOverlayFx->setOpacity(1.0);
    m_nameOverlayTimer->start();
}

void MainWindow::placeNameOverlay()
{
    if (!m_nameOverlay || !m_canvas) {
        return;
    }
    const QRect vp = m_canvas->viewport()->rect();
    m_nameOverlay->adjustSize();
    const int w = qMin(m_nameOverlay->width(), vp.width() - 32);
    const int h = m_nameOverlay->height();
    m_nameOverlay->setGeometry(vp.x() + (vp.width() - w) / 2, vp.y() + 16, w, h);
}

// Tab 语义单点：PSD 文档按项目规则路由到图层面板（不改成信息 HUD），
// 普通图片开关信息 HUD。Tab 快捷键、--smoke tab 共用这一条链路。
void MainWindow::onTabPressed()
{
    if (m_psdDoc.valid()) {
        togglePsdLayers();
    } else {
        actToggleMeta->toggle();
    }
}

// #68：判断失活是否由「本应用内另一个顶层窗」造成。
// Qt/Windows 下非模态无边框 Dialog 激活时 activeWindow() 可能短暂为 null，
// 故三重识别：① activeWindow() 非空且不是本窗（且没有弹层菜单）；
// ② m_settingsDlg 可见且激活（onSettings 正常路径）；
// ③ 扫描 topLevelWidgets 找激活的 SettingsDialog（--smoke settings 路径不写 m_settingsDlg）。
// 切到别的程序时 activeWindow() 为 null、上述兜底也都不成立 → false。
bool MainWindow::appInternalWindowActive() const
{
    if (QWidget *aw = QApplication::activeWindow()) {
        if (aw != this && !QApplication::activePopupWidget()) {
            return true;
        }
    }
    if (m_settingsDlg && m_settingsDlg->isVisible() && m_settingsDlg->isActiveWindow()) {
        return true;
    }
    const QWidgetList tops = QApplication::topLevelWidgets();
    for (QWidget *top : tops) {
        if (top != this && top->isVisible() && top->isActiveWindow()
            && qobject_cast<const SettingsDialog *>(top)) {
            return true;
        }
    }
    return false;
}

// 应用激活状态变化：信息 HUD 是主窗口内的非模态子浮层，点桌面或切到别的应用时
// 保持可见与菜单勾选态（方便并排对照 EXIF/性能，与 PSD 图层浮层一致），
// 只通过 Tab / Esc / 关闭按钮 / 菜单勾选关闭。保留该入口供既有 --smoke 探针调用。
void MainWindow::onActivationChanged(bool active)
{
    Q_UNUSED(active);
}

// ---------------------------------------------------------------------------
// Issue #67：图片信息 HUD「性能」页采样。
// 只读 PerfProbe 已有阶段时间戳 + 进程工作集/CPU 时间；不新增解码、不读盘。
// ---------------------------------------------------------------------------

void MainWindow::perfBeginLoad(const QString &path, bool force)
{
    // 上一张的测速若因换图被代次丢弃，按钮也要复位（不能卡在「测速中…」）。
    if (m_metadata && m_metadata->m_perfRetestBtn) {
        m_metadata->m_perfRetestBtn->setEnabled(true);
        m_metadata->m_perfRetestBtn->setText(tr("重新测速"));
    }
    m_perfLoadActive = true;
    m_perfPath = path;
    m_perfClock.start();
    m_perfCpuStart = processCpuTime100ns();
    m_perfRssStart = processRssBytes();
    m_perfPeakRss = m_perfRssStart;
    // 新图开始就把上一张的耗时清掉（资源占用稍后由本次加载填），避免性能页
    // 在「预览已出、全量未到」的空窗里挂着上一张的数据。
    m_perfSnapshot = ImagePerf::Snapshot();
    m_perfSnapshot.path = path;
    if (m_metadata) {
        m_metadata->setPerformance(m_perfSnapshot);
    }
    if (m_perfRssTimer) {
        m_perfRssTimer->start();
    }
    m_perfOneShot = force && !m_perfSampling;
    if (m_perfSampling || force) {
        if (m_perfOneShot) {
            ImagePerf::setLiveEnabled(true);   // 单次测速：本窗口临时采集
        }
        const QByteArray detail = QFileInfo(path).fileName().toUtf8();
        m_perfSeq = PerfProbe::begin("nav", detail.constData());
    } else {
        // 采样关闭：只开时间线之外的东西，耗时保持空快照（上面已清）。
        m_perfSeq = -1;
    }
}

void MainWindow::perfNotePreview()
{
    if (!m_perfLoadActive) {
        return;
    }
    const qint64 rss = processRssBytes();
    if (rss > m_perfPeakRss) {
        m_perfPeakRss = rss;
    }
}

void MainWindow::perfFinishLoad()
{
    if (m_perfRssTimer) {
        m_perfRssTimer->stop();
    }
    if (!m_perfLoadActive) {
        return;
    }
    const qint64 rss = processRssBytes();
    if (rss > m_perfPeakRss) {
        m_perfPeakRss = rss;
    }
    const qint64 cpuEnd = processCpuTime100ns();
    const qint64 elapsedMs = m_perfClock.isValid() ? m_perfClock.elapsed() : -1;

    ImagePerf::Snapshot snapshot;
    if (m_perfSeq >= 0) {
        snapshot = ImagePerf::summarize(ImagePerf::timelineFor(m_perfSeq), m_perfPath);
    } else {
        snapshot.path = m_perfPath;
    }
    snapshot.pixelBytes = m_currentImage.isNull()
                              ? (m_sourceImage.isNull() ? -1 : m_sourceImage.sizeInBytes())
                              : m_currentImage.sizeInBytes();
    snapshot.rssBytes = rss;
    snapshot.peakRssBytes = m_perfPeakRss;
    if (cpuEnd >= 0 && m_perfCpuStart >= 0 && elapsedMs > 0) {
        const double cpuMs = double(cpuEnd - m_perfCpuStart) / 10000.0;
        snapshot.cpuPercent = qBound(0.0, cpuMs / elapsedMs * 100.0, 100.0 * 32.0);
        snapshot.coresUsed = snapshot.cpuPercent / 100.0;
    }
    snapshot.cacheUsedBytes = m_cache ? m_cache->fullCacheBytes() : -1;
    snapshot.cacheLimitBytes = m_cache ? qint64(m_cache->fullCacheLimitMb()) * 1024 * 1024 : -1;
    m_perfSnapshot = snapshot;
    m_perfLoadActive = false;
    if (m_perfOneShot) {
        m_perfOneShot = false;
        ImagePerf::setLiveEnabled(m_perfSampling);
    }
    if (m_metadata) {
        m_metadata->setPerformance(m_perfSnapshot);
        if (m_metadata->m_perfRetestBtn) {
            m_metadata->m_perfRetestBtn->setEnabled(true);
            m_metadata->m_perfRetestBtn->setText(tr("重新测速"));
        }
    }
}

void MainWindow::perfRefreshPanel()
{
    if (!m_metadata) {
        return;
    }
    m_perfSnapshot.cacheUsedBytes = m_cache ? m_cache->fullCacheBytes() : -1;
    m_perfSnapshot.cacheLimitBytes = m_cache ? qint64(m_cache->fullCacheLimitMb()) * 1024 * 1024
                                             : -1;
    m_metadata->setPerformance(m_perfSnapshot);
}

void MainWindow::onPerfClearCache()
{
    if (!m_cache) {
        return;
    }
    // 真清理：ImageCache 同步回填内存账本；屏上 QImage 由 MainWindow 持有，画面不消失。
    m_cache->clearFull();
    m_perfSnapshot.cacheCleared = true;
    m_perfSnapshot.cacheUsedBytes = m_cache->fullCacheBytes();
    m_perfSnapshot.cacheLimitBytes = qint64(m_cache->fullCacheLimitMb()) * 1024 * 1024;
    perfRefreshPanel();
}

void MainWindow::onPerfRetest()
{
    if (!m_cache || m_currentPath.isEmpty()) {
        return;
    }
    // 真绕过缓存：ImageCache::requestRetest 先移除条目再走 Heavy 解码，且不上屏。
    perfBeginLoad(m_currentPath, /*force=*/true);
    if (m_metadata && m_metadata->m_perfRetestBtn) {
        m_metadata->m_perfRetestBtn->setEnabled(false);
        m_metadata->m_perfRetestBtn->setText(tr("测速中…"));
    }
    m_cache->requestRetest(m_currentPath, m_lastPreviewSize);
}

void MainWindow::onPerfSamplingToggled(bool on)
{
    m_perfSampling = on;
    ImagePerf::setLiveEnabled(on);
    if (!on) {
        // 关闭即停：丢弃进行中的时间线，当前图耗时显示「—」；资源占用仍读实时值。
        m_perfSeq = -1;
        m_perfSnapshot.sampled = false;
        m_perfSnapshot.path = m_currentPath;
        perfRefreshPanel();
    }
}

void MainWindow::keyPressEvent(QKeyEvent *event)
{
    switch (event->key()) {
    case Qt::Key_Left:
    case Qt::Key_Right:
        // 「仅方向键滚动」：出厂键位下 ←/→ 已从翻页 QAction 摘除，事件能到这里，
        // 只做水平滚动。可滚动判据用「图像实际宽度 > 视口宽度」——画布场景带
        // 留白 padding，滚动条行程在小图上也不为 0，不能用滚动条行程当判据，
        // 否则图小于视口时仍会平移留白，与「无操作」不符。
        // 图不大于视口 → 直接不动，也不翻页、不 toast。Shift 加大到半屏。
        if (Config::instance().arrowKeysScroll()) {
            const qreal frac = (event->modifiers() & Qt::ShiftModifier) ? 0.5 : 0.1;
            const qreal imgW = m_canvas->zoom() * m_sourceImage.width();
            if (imgW > qreal(m_canvas->viewport()->width())) {
                m_canvas->scrollHorizontallyBy(event->key() == Qt::Key_Right ? frac : -frac);
            }
            event->accept();
            return;
        }
        break;
    case Qt::Key_Up:
    case Qt::Key_Down: {
        // ↑/↓ = 上移/下移（原版语义，不是翻页）；Shift 加大到半屏。
        // 开关关闭时行为与改动前逐帧一致（不过滤尺寸）；开启时按同一判据过滤，
        // 让四个方向在「仅方向键滚动」模式下口径统一。
        const qreal frac = (event->modifiers() & Qt::ShiftModifier) ? 0.5 : 0.1;
        const bool down = event->key() == Qt::Key_Down;
        if (Config::instance().arrowKeysScroll()) {
            const qreal imgH = m_canvas->zoom() * m_sourceImage.height();
            if (imgH > qreal(m_canvas->viewport()->height())) {
                m_canvas->scrollVerticallyBy(down ? frac : -frac);
            }
        } else {
            m_canvas->scrollVerticallyBy(down ? frac : -frac);
        }
        event->accept();
        return;
    }
    case Qt::Key_Backtab:
        // Shift+TAB（Qt 归一成 Backtab）：胶囊隐藏时显示文件名浮层；
        // 胶囊可见时按无效，直接吞掉，避免落到焦点导航。
        if (!m_dockVisible) {
            showNameOverlay();
        }
        event->accept();
        return;
    case Qt::Key_Space:
        // 空格：多帧动图 = 播放/暂停（统一入口，播放钮状态同步）；静态图保持原行为（下一张）
        if (m_frames && m_frames->hasFrames() && m_frames->animatable()) {
            onPlayPause();
            return;
        }
        onNext();
        return;
    case Qt::Key_Escape:
        // HUD 优先：HUD 可见时第一次 Esc 只收起 HUD 并消费该键（本轮新增，
        // 优先于裁剪/全屏/退出）；HUD 隐藏后的 Esc 才走原有规则。
        if (m_metadata && m_metadata->isVisible()) {
            m_metadata->dismiss();
            event->accept();
            return;
        }
        // 图层浮层同规则（浮层标准统一 2026-11-14）：打开时第一次 Esc 只收起
        // 浮层并消费该键，不再直接退出全屏/退出程序。
        if (m_layerPanel && m_layerPanel->isVisible() && !m_layerPanel->isClosing()) {
            togglePsdLayers();
            event->accept();
            return;
        }
        if (m_cropMode) {
            onCrop(); // 取消裁剪
            return;
        }
        if (isFullScreen()) {
            showNormal();
            return;
        }
        if (m_pictureBorderless) {
            leavePictureBorderless();
            event->accept();
            return;
        }
        if (Config::instance().escExit()) {
            close();
        }
        break;
    case Qt::Key_F11:
        toggleFullscreen();
        break;
    default:
        break;
    }
    QMainWindow::keyPressEvent(event);
}

// ---------------------------------------------------------------------------
// 外部拖放（Explorer / 微信 / QQ / 截图工具）
//
// 两条硬约束：
// 1) enter / move 阶段只枚举 formats，绝不读数据内容。微信、QQ 这类源在松手前
//    不给数据（延迟渲染），此时读内容要么落空、要么把 UI 卡在对方的 GetData 上。
// 2) 口径是「宁多收勿错杀」：enter 多收的代价只是光标变一下，误杀的代价是
//    用户拖不进来而且没有任何提示。真正的筛选放在 drop。
// ---------------------------------------------------------------------------
namespace {

bool dropMimeLooksUsable(const QMimeData *mime)
{
    if (!mime) {
        return false;
    }
    if (mime->hasUrls() || mime->hasImage()) {
        return true;
    }
    const QStringList formats = mime->formats();
    for (const QString &format : formats) {
        if (format == QLatin1String("text/uri-list")
            || format == QLatin1String("text/plain")) {
            return true;
        }
    }
    // 其余格式也收下：Qt 对 CF_HDROP / 私有剪贴板格式的包装名各不相同，
    // 逐个点名会漏；这里只要枚举出格式就当作潜在可拖放对象。
    return !formats.isEmpty();
}

void acceptDropAsCopy(QDropEvent *event)
{
    event->setDropAction(Qt::CopyAction);
    event->accept();
}

// 多选拖入时 urls() 里可能先出现 http 链接 / 已删除的路径，
// first() 直接用会静默失败，这里取第一个真实存在的本地文件。
QString firstExistingLocalFile(const QMimeData *mime)
{
    if (!mime) {
        return {};
    }
    const QList<QUrl> urls = mime->urls();
    for (const QUrl &url : urls) {
        if (!url.isLocalFile()) {
            continue;
        }
        const QString path = url.toLocalFile();
        if (!path.isEmpty() && QFileInfo::exists(path)) {
            return path;
        }
    }
    return {};
}

// 纯位图拖放没有文件名，落盘到 %TEMP%\SoleView\drop-<时间戳>.png 再走 openFile，
// 这样标题栏、目录索引、后续翻页都按普通文件处理，不额外开一条显示通道。
QString saveDroppedImage(const QImage &image)
{
    if (image.isNull()) {
        return {};
    }
    const QString dir = QDir::tempPath() + QStringLiteral("/SoleView");
    if (!QDir().mkpath(dir)) {
        return {};
    }
    const QString name = QStringLiteral("drop-")
        + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz"))
        + QStringLiteral(".png");
    const QString path = dir + QLatin1Char('/') + name;
    return image.save(path, "PNG") ? path : QString();
}

// 兜底：某些源只给纯文本，但内容是 file:// 的 uri-list。
QString firstLocalFileInText(const QString &text)
{
    if (text.isEmpty()) {
        return {};
    }
    const QStringList lines = text.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (QString line : lines) {
        line = line.trimmed();
        if (line.startsWith(QLatin1String("file://"), Qt::CaseInsensitive)) {
            const QString path = QUrl(line).toLocalFile();
            if (!path.isEmpty() && QFileInfo::exists(path)) {
                return path;
            }
        }
    }
    return {};
}

#ifdef Q_OS_WIN
// 颜色掩码：取出最低位 lo 与分量位数 bits。
void dibMaskRange(quint32 mask, int &lo, int &bits)
{
    lo = 0; bits = 0;
    if (!mask) return;
    while (!(mask & (1u << lo))) ++lo;
    int hi = lo;
    while (mask & (1u << hi)) ++hi;
    bits = hi - lo;
}

int dibExpand(quint32 val, quint32 mask, int lo, int bits)
{
    if (!mask) return 0;
    const quint32 max = (bits >= 32) ? 0xFFFFFFFFu : ((1u << bits) - 1);
    const quint32 v = (val & mask) >> lo;
    return int(round(double(v) * 255.0 / double(max)));
}

// 手工解析 CF_DIB / CF_DIBV5 字节（BITMAPINFO + 像素）。Qt variant 解不出裸
// 32bpp DIB 时走这条回退；只补取像素，落盘后仍走 openFile，不另开内存图通道。
QImage imageFromDibBytes(const unsigned char *dib, size_t sz)
{
    if (!dib || sz < 40) return {};
    const auto *bh = reinterpret_cast<const BITMAPINFOHEADER *>(dib);
    if (bh->biSize < 40 || static_cast<size_t>(bh->biSize) > sz) return {};
    const int w = bh->biWidth;
    int h = bh->biHeight;
    const bool topDown = h < 0;
    if (topDown) h = -h;
    const int bpp = bh->biBitCount;
    const size_t headerSize = bh->biSize;
    if (w <= 0 || h <= 0 || (bpp != 24 && bpp != 32)) return {};

    quint32 rm = 0, gm = 0, bm = 0, am = 0;
    size_t pixOff = headerSize;
    if (bpp == 32 && bh->biCompression == BI_BITFIELDS) {
        if (headerSize >= sizeof(BITMAPV5HEADER)) {
            const auto *v5 = reinterpret_cast<const BITMAPV5HEADER *>(dib);
            rm = v5->bV5RedMask; gm = v5->bV5GreenMask;
            bm = v5->bV5BlueMask; am = v5->bV5AlphaMask;
        } else {
            const quint32 *m = reinterpret_cast<const quint32 *>(dib + headerSize);
            rm = m[0]; gm = m[1]; bm = m[2];
            pixOff = headerSize + 12;
        }
    }
    if (!rm) rm = 0x00FF0000;
    if (!gm) gm = 0x0000FF00;
    if (!bm) bm = 0x000000FF;
    // 32bpp 未登记 alpha 掩码时，按 BGRA 惯例把第 4 字节当作 alpha。
    if (bpp == 32 && !am) am = 0xFF000000;
    if (pixOff > sz) return {};

    int rLo, rW, gLo, gW, bLo, bW, aLo, aW;
    dibMaskRange(rm, rLo, rW); dibMaskRange(gm, gLo, gW);
    dibMaskRange(bm, bLo, bW); dibMaskRange(am, aLo, aW);

    const int rowBytes = ((w * bpp + 31) / 32) * 4;
    const unsigned char *pix = dib + pixOff;

    QImage img(w, h, QImage::Format_RGBA8888);
    for (int y = 0; y < h; ++y) {
        const int srcY = topDown ? y : (h - 1 - y);
        const unsigned char *row = pix + static_cast<size_t>(srcY) * rowBytes;
        uchar *dst = img.scanLine(y);
        for (int x = 0; x < w; ++x) {
            if (bpp == 32) {
                const quint32 val = reinterpret_cast<const quint32 *>(row)[x];
                dst[x*4+0] = static_cast<uchar>(dibExpand(val, rm, rLo, rW));
                dst[x*4+1] = static_cast<uchar>(dibExpand(val, gm, gLo, gW));
                dst[x*4+2] = static_cast<uchar>(dibExpand(val, bm, bLo, bW));
                dst[x*4+3] = am ? static_cast<uchar>(dibExpand(val, am, aLo, aW)) : uchar(255);
            } else {
                const unsigned char *p = row + x * 3;
                dst[x*4+0] = p[2]; dst[x*4+1] = p[1]; dst[x*4+2] = p[0];
                dst[x*4+3] = 255;
            }
        }
    }
    return img;
}

// 直读剪贴板原生 DIB（CF_DIB=8 / CF_DIBV5=17）。owner 已退出、取数落空时返回空。
QImage readDibFromClipboard()
{
    QImage out;
    if (!OpenClipboard(nullptr)) {
        return {};
    }
    const UINT formats[] = { CF_DIB, CF_DIBV5 };
    for (UINT fmt : formats) {
        HANDLE h = GetClipboardData(fmt);
        if (!h) {
            continue;
        }
        const size_t sz = GlobalSize(h);
        void *p = GlobalLock(h);
        if (p && sz >= 40) {
            out = imageFromDibBytes(static_cast<const unsigned char *>(p), sz);
        }
        GlobalUnlock(h);
        if (!out.isNull()) {
            break;
        }
    }
    CloseClipboard();
    return out;
}
#else
inline QImage readDibFromClipboard() { return {}; }
#endif

// 临时位图落盘：毫秒时间戳 + 序号避让 + NewOnly 独占创建（不覆盖既有文件）；
// 编码失败即删刚建的残缺候选。返回路径，空串=失败，errOut 填失败原因。
QString savePastedImage(const QImage &image, const QString &subDir,
                         const QString &prefix, QString *errOut)
{
    if (image.isNull()) {
        if (errOut) *errOut = QStringLiteral("image-null");
        return {};
    }
    const QString dir = QDir::tempPath() + QLatin1Char('/') + subDir;
    if (!QDir().mkpath(dir)) {
        if (errOut) *errOut = QStringLiteral("mkpath-failed");
        return {};
    }
    const QString stamp = QDateTime::currentDateTime().toString(
        QStringLiteral("yyyyMMdd-HHmmss-zzz"));
    for (int seq = 1; seq <= 9999; ++seq) {
        const QString name = QStringLiteral("%1-%2-%3.png")
            .arg(prefix, stamp)
            .arg(seq, 3, 10, QLatin1Char('0'));
        // prefix 为不含尾连字符的名前缀（如 clip），拼接出 clip-<stamp>-001.png
        const QString candidate = dir + QLatin1Char('/') + name;
        QFile f(candidate);
        if (!f.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            continue;  // 已被占用（含多进程同时落盘）：换下一个序号
        }
        if (image.save(&f, "PNG")) {
            f.close();
            return candidate;
        }
        f.close();
        QFile::remove(candidate);  // 清掉 0 字节 / 残缺候选，不占名
    }
    if (errOut) *errOut = QStringLiteral("save-failed");
    return {};
}

// 临时目录清理：只枚举 prefix*.png，按数量+年龄双阈值，先把待删清单写进日志再删；
// currentPath（当前正在显示的图）跳过；canonical 前缀校验，越出目录一律不碰。
void cleanupTempDir(const QString &dirPath, const QString &prefix,
                    const QString &currentPath, int maxCount, int maxAgeDays)
{
    QDir dir(dirPath);
    if (!dir.exists()) {
        return;
    }
    const QString absRoot = dir.absolutePath() + QLatin1Char('/');
    const QFileInfoList entries = dir.entryInfoList(
        QStringList{ prefix + QStringLiteral("*.png") }, QDir::Files, QDir::Time);
    if (entries.isEmpty()) {
        return;
    }
    const QDateTime now = QDateTime::currentDateTime();
    const qint64 ageLimitSec = static_cast<qint64>(maxAgeDays) * 24 * 3600;
    const QString curCanon = QFileInfo(currentPath).canonicalFilePath();

    QStringList victims;
    for (const QFileInfo &fi : entries) {
        const QString abs = fi.absoluteFilePath();
        if (!abs.startsWith(absRoot, Qt::CaseInsensitive)) {
            continue;  // 越出目录，不删
        }
        if (!curCanon.isEmpty()
            && QFileInfo(abs).canonicalFilePath() == curCanon) {
            continue;  // 跳过当前显示的那张
        }
        victims << abs;
    }

    QStringList toDelete;
    for (int i = 0; i < victims.size(); ++i) {
        const QFileInfo fi(victims[i]);
        const qint64 ageSec = fi.lastModified().secsTo(now);
        const bool overAge = ageSec > ageLimitSec;
        const bool overCount = victims.size() > maxCount && i >= maxCount;
        if (overAge || overCount) {
            toDelete << victims[i];
        }
    }
    // 先清单后删除：清单留痕，范围可审计。
    for (const QString &p : toDelete) {
        qWarning() << "[paste-temp] cleanup delete:" << p;
    }
    for (const QString &p : toDelete) {
        QFile::remove(p);
    }
}

} // namespace

// 画布是 QGraphicsView，落在光标下的是它的 viewport（一个普通 QWidget，
// 且 QGraphicsView 给 viewport 开了 acceptDrops）——Qt 把拖放事件交给
// viewport 后就不再往 MainWindow 传，主窗口的 dragEnterEvent / dropEvent
// 根本收不到。这就是「有时拿不到」的另一半原因：落点在画布上必丢。
// 这里把发给子控件的拖放事件统一转给主窗口处理，保证整窗都能落图。
bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    const QEvent::Type type = event->type();

    // 「不显示鼠标悬浮工具提示」：原生 QToolTip（setToolTip 的控件）由这里统一拦。
    // 铬件自绘的 400ms 悬停提示在 TooltipHint::hover 里读同一个键，两处一个口径。
    if (type == QEvent::ToolTip && !Config::instance().showTooltip()) {
        QToolTip::hideText();
        return true;
    }
    if (type == QEvent::DragEnter || type == QEvent::DragMove || type == QEvent::Drop) {
        QWidget *child = qobject_cast<QWidget *>(watched);
        if (child && child != this && isAncestorOf(child)) {
            switch (type) {
            case QEvent::DragEnter:
                dragEnterEvent(static_cast<QDragEnterEvent *>(event));
                break;
            case QEvent::DragMove:
                dragMoveEvent(static_cast<QDragMoveEvent *>(event));
                break;
            default:
                dropEvent(static_cast<QDropEvent *>(event));
                break;
            }
            // 已经按主窗口口径处理过，别再让 viewport 自己吞一遍。
            return true;
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::dragEnterEvent(QDragEnterEvent *event)
{
    if (dropMimeLooksUsable(event->mimeData())) {
        acceptDropAsCopy(event);
    }
}

void MainWindow::dragMoveEvent(QDragMoveEvent *event)
{
    // 鼠标在窗口内移动时持续确认可放置，否则部分源会在中途把光标改成禁止。
    if (dropMimeLooksUsable(event->mimeData())) {
        acceptDropAsCopy(event);
    }
}

void MainWindow::dropEvent(QDropEvent *event)
{
    const QMimeData *mime = event->mimeData();
    if (!mime) {
        return;
    }

    // 1) 真实文件（含多选）：取第一个存在的本地文件
    QString path = firstExistingLocalFile(mime);
    if (path.isEmpty() && mime->hasImage()) {
        // 2) 纯位图（截图工具 / 网页 / 部分聊天软件）：没有 URL，只有 CF_DIB
        const QVariant data = mime->imageData();
        QImage image = data.value<QImage>();
        if (image.isNull()) {
            image = data.value<QPixmap>().toImage();
        }
        path = saveDroppedImage(image);
    }
    if (path.isEmpty()) {
        // 3) 兜底：纯文本里带 file:// 路径
        path = firstLocalFileInText(mime->text());
    }
    if (path.isEmpty()) {
        // 4) 认不出来就静默忽略：不弹错、不崩溃，也别把无效内容顶上去
        return;
    }

    if (QFileInfo(path).isDir()) {
        acceptDropAsCopy(event);
        openFolderFirstImage(path);
        return;
    }
    if (!isSupportedImagePath(path)) {
        return;
    }

    acceptDropAsCopy(event);
    openFile(path);
}
