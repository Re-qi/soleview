#pragma once

#include <QHash>
#include <QImage>
#include <QKeySequence>
#include <QList>
#include <QMainWindow>
#include <QMargins>
#include <QElapsedTimer>
#include <QPair>
#include <QPointer>
#include <QSet>
#include <QSize>
#include <QVariant>
#include <QVector>

#include <atomic>
#include <memory>
#include <optional>

#include "AsyncTrash.h"
#include "LoadError.h"
#include "PsdLoader.h"
#include "DirectoryLoader.h"
#include "PanoMetadata.h"
#include "LivePhotoMetadata.h"
#include "ImagePerf.h"

class QFileDialog;
class EdgeResizer;
class PhotoFolderPanel;

class ImageCanvas;
class PanoChip;
class LivePhotoChip;
class ImageCache;
class PyramidEngine;
class ITileSource;
class TileStoreSource;
namespace TileRowPump { struct SourceInfo; }
namespace TileStore { struct Key; struct Manifest; }
namespace TileBuilder { class WholeImageReserve; }
class DirectoryLoader;
class UncDirectoryWatcher;
class SettingsDialog;
class MetadataPanel;
class LayerPanel;
class ThumbnailBrowser;
class OverviewPanel;
class FrameNavigator;
class QAction;
class QCloseEvent;
class QLabel;
class QPushButton;
class QTimer;
class QMenu;
class CtxMenu;
class StyledMenu;
class QMouseEvent;
class QResizeEvent;
class QShowEvent;
class QKeyEvent;
class QGraphicsOpacityEffect;
class HudEffect;
class QPropertyAnimation;

namespace Chrome {
class TopBar;
class ControlBar;
class PlayBar;
class Toast;
class ZoomBadge;
class StatusOverlay;
class EmptyState;
class ProgressPill;
}

// 主窗口：对照 Honeyview 5.53 的可观察布局（尺寸/间距参数）。
// 无边框窗口：6px 外框 + 25px 标题栏 + 31px 工具栏 + 画布 + 底部胶囊控制栏。
// 功能动作（createActions）为唯一真源，右键菜单 / 工具栏下拉菜单共用。
class MainWindow : public QMainWindow
{
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr, bool gpuCanvas = false);
    ~MainWindow() override;

    void openFile(const QString &path, bool transient = false);
    // 打开压缩包（.zip/.cbz）：包内图片作为「虚拟目录」序列浏览（派单 2026-11-18）。
    // 与目录打开共用翻页/胶片栏/双页/幻灯片，只是索引来源换成包内中央目录。
    void openArchive(const QString &archivePath, bool transient = false);
    // 路径后缀是否属于可解码图片（剪贴板取图/拖放共用，避免另起白名单）
    static bool isSupportedImagePath(const QString &path);
    // 打开文件并按图片尺寸调窗（仅「启动带文件 / 文件→打开」两条路径用；
    // 见 fitWindowToImage()，受设置「根据图片大小调节窗口大小」控制）
    void openFileFitting(const QString &path);
    // #16 首版：用当前图 + 另选一张打开双图对比窗口。
    void openCompareWindow();
    // 菜单宽度探针（SOLEVIEW_MENU_PROBE）：导出汉堡菜单及各级子菜单的
    // sizeHint / Qt 原生 sizeHint，用于定位宽度是被内容还是被 Qt 口径撑开。
    QString menuProbeReport();
    // 冷开首绘策略：当前目标是否有「快速视口预览」通道（JPEG/PNG/WebP 等）。
    // true 时 main() 才在 show() 期间暂停重绘等首帧；其它格式保持原节奏。
    bool startupPaintDeferralWanted() const
    {
        return m_startupFastPreview && !m_loadFailed
               && !m_currentPath.isEmpty()
               && m_displayedPath != m_currentPath
               && m_previewOnlyPath != m_currentPath;
    }
    // 窗口几何恢复（窗口几何持久化单）：在 main() 的 show() 之前调用。
    // 读 config 的整数键，离屏 clamp 后 setGeometry；最大化态先摆普通态再最大化。
    // 空 ini（无记录）直接返回，保持构造默认——即「无记录=现行为不变」。
    void restoreWindowGeometry();
    // 会话恢复（窗口几何与会话恢复单）：启动后调用一次。读 config/session_last_file，
    // 路径存在且扩展名在白名单才 openFile（非调窗），否则静默回空态、不弹错不 toast。
    // main() 里在命令行带文件之后调用，且只在用户打开「启动时恢复上次查看的图片」
    // （config/restore_last_file，默认关）时调用——命令行显式指定优先于会话恢复。
    void restoreSession();
    void openSettings() { onSettings(); }   // 调试/自动化：直接打开设置对话框
    // P1：退出前显式取消首建 Heavy；不等待，由 main 在事件循环结束后 shutdown 收尾。
    void cancelBackgroundBuild();
    void setZoomMode(int mode);             // 调试/自动化 + 菜单共用：0原始/1适合窗口/2适合宽度
    void runSmokeCommand(const QString &cmd); // 调试/自动化：--smoke 单命令驱动（P0 冒烟）
    // 换肤落点：设置页开着时只装到主窗口（设置页是它的子窗口，跟着一起换），
    // 避免 qApp 级全量 repolish；设置页关闭销毁后再补装全局表。
    QWidget *themeScopeForLiveChange() const;
    // Tab 语义单点（真实快捷键与 --smoke tab 共用）：PSD→图层面板，普通图→信息 HUD
    void onTabPressed();
    // 应用激活状态变化（changeEvent 与 --smoke deactivate 共用）：
    // 信息 HUD 为主窗口内子浮层，应用失活时保持可见不自动收起。
    void onActivationChanged(bool active);
    // #68：失活瞬间是否由本应用内的顶层窗（典型设置窗）取得焦点。
    // 切到别的程序时 QApplication::activeWindow() 为 null → false → 照原设计收 HUD。
    bool appInternalWindowActive() const;

    // —— Issue #67：图片信息 HUD「性能」页 ——
    // 采样只记录 PerfProbe 的单调时间戳与进程占用，不增加解码/转换工作。
    void perfBeginLoad(const QString &path, bool force = false);
    void perfNotePreview();
    void perfFinishLoad();
    void perfRefreshPanel();
    void onPerfClearCache();
    void onPerfRetest();
    void onPerfSamplingToggled(bool on);

    // —— SET-02/03 设置页即时预览 ——
    // 设置页在会话中直接下发运行态（不等「保存设置」）。已接：
    // view/exif_small_font（SET-02）；always_on_top / view/show_side_arrow /
    // view/show_zoom_control（SET-03 小批 A）；view/show_anim_control（SET-04
    // 浏览页批次）；theme（外观页跟进单）。
    // 应用失败返回 false 并写入 error。
    bool applyLiveSetting(const QString &key, const QVariant &value, QString *error);
    // 主题切换后刷新「局部 QSS / 位置相关」的表面：画布底色 + 信息浮层 QSS。
    // appQss 由 Theme::applySetting 覆盖全局；这两处各自 setStyleSheet 过，
    // 不刷新会停在旧主题（SET-02 交接里 3.1.1 的「重复切换残留」即指此）。
    void refreshThemeSurfaces();
    // 打开设置时的运行态快照来源（与配置值独立，供取消回滚）。
    QVariant liveSettingValue(const QString &key) const;
    // 批次03 验收用：把三项「只能靠真实行为看出来」的运行态打成一行
    // （浮层是否真的在屏上、当前图的缩放记忆条目、系统工具提示是否可见）。
    QString viewLiveStateDump() const;
    // 批次21 验收用：目录列表 / 当前图 / 失败文案一次打全，供三项（#81/#82/#83）
    // 的「切换后动作是否真按新值走」比对，不用从截图里读页数。
    QString batch21RuntimeDump() const;
    // 图像处理页即时化验收：把运行态（强锐化/大图对齐、缓存上限、插值档、
    // 快帧策略、翻页档、GIF 铺底档、画布背景）一次打成一行，供状态行与探针共用。
    QString imageProcLiveStateDump() const;
    // 验收探针：把画布当前渲染结果落成 PNG（像素级证据，不看 ini）。
    bool grabCanvasTo(const QString &path) const;
    // 回滚期间抑制「设置项 → 画布预览」的一次性动作（目前只有文件名浮层用到）。
    void setLivePreviewQuiet(bool quiet) { m_livePreviewQuiet = quiet; }
    // 批次18：菜单「复制到 / 移动到 图片文件夹 N」与验收探针共用同一条动作链路。
    // 每次动作现读 config/<cfgKey>（设置页即时写盘后本会话即用新值）；失败时 error 说明原因。
    bool transferCurrentToFolder(const QString &cfgKey, bool moveFile, QString *dest,
                                 QString *error);
    // 冒烟取证：13 个可配置动作的当前键位（PortableText，无键记 '-'）。
    // 公开：设置页的 kblive 探针（probeKeyLive）在会话内要读运行态键位表。
    QString shortcutsReport() const;
    // 幻灯片是否正在放映（探针取证：真实按键后据此判断「开始 / 停止」是否发生）。
    bool slideshowRunning() const { return m_slideshow; }
    // 设置页关闭后重装热键表。与关窗链路（对话框 destroyed → applyShortcutConfig）
    // 是同一个函数；验收探针需要在同一进程、设置页对象仍在时取证「保存后旧键
    // 失效 / 新键生效」，因此单独开这个入口，不改生产路径。
    void reapplyShortcuts();

    // 键盘页冲突检测数据源：13 个可配置动作之外、持有键位的动作清单
    // （每个快捷键一条，含副键；显示名已剥 & 助记符与 '\t' 后缀）。
    QList<QPair<QString, QKeySequence>> fixedShortcutActions() const;
    // 13 个可配置动作的出厂键位全表（id → 键位列表，含副键）。设置页冲突检测用：
    // 自定义键位不得撞上「仍处于出厂态」的其他动作的任何键。
    QHash<QString, QList<QKeySequence>> factoryShortcutLists() const;

protected:
    void closeEvent(QCloseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    bool nativeEvent(const QByteArray &eventType, void *message,
                     qint64 *result) override;
    void changeEvent(QEvent *event) override;

    // 「打开」选择器由哪个界面入口发起：决定对话框存续期间点亮哪一个按钮；
    // None = 菜单 / 快捷键 / F2 等无可见按钮的入口（不点亮任何按钮）。
    enum class OpenSource { None, TopBar, ControlBar, EmptyState };

private slots:
    // 文件
    // 统一「打开」入口（2026-11-21 打开入口单）：顶栏/底栏/空状态/菜单共用，
    // 同一对话框里可确认图片文件，也可确认「打开文件夹」。
    void onOpen(OpenSource source = OpenSource::None);
    void onSaveAs();
    void onPrint();
    void onPrintPreview();          // X-1 / #13：独立打印预览入口（Ctrl+Shift+P）
    void onBatchConvert();
    void onSettings();
    // 「深色模式」勾选态跟随实际生效的主题（跟随系统时显示系统解析出的实际模式）。
    void syncThemeActions();
    void onToggleFavorite();
    // 鼠标按键映射（C9~C12）：把配置里的动作名派发到已有槽
    void onMouseAction(const QString &action);
    void onDeleteFile();
    // #50：后台删除结果落地（只有 ok=true 才走原删除成功后的状态更新）。
    void finishDelete(const QString &path, bool ok);
    void onRename();
    void onCopyToFolder();
    void onMoveToFolder();
    void onTogglePhotoFolderPanel();
    void onOpenWithEditor();
    void onCopyToClipboard();
    // 复制四变体（复制与剪贴板三件）：四键均沿用现有 Ctrl+C 空态口径
    void onCopyExif();
    void onCopyImagePath();
    void onCopyVisibleImage();
    void onCopyImageFile();
    // J-4：播放栏「复制当前帧」——把正在显示的那一帧放进剪贴板（不写盘）。
    void onCopyCurrentFrame();
    // H1-8 顶栏 HDR 浮层：三档显示模式 + 曝光 EV（解码期生效，0 EV = 自动预览）。
    void toggleHdrPanel();
    void applyHdrMode(int mode);
    void applyHdrExposure(double ev);
    // 面板开着时按最新状态重判（换图 / 跨屏 / 切档 / 系统 HDR 变化都要跟上）。
    void syncHdrPanelState();
    // 面板定位：贴顶栏左组下方，约束在顶栏所在屏幕的可用区内。
    void placeHdrPanel();
    bool currentIsHdrImage() const;
    // Ctrl+V 从剪贴板取图（图像 → 文件 URL → 文本路径 → toast）
    void onPasteFromClipboard();
    void onSetWallpaper();
    void onAbout();
    // 视图
    void onFit();
    void onFitWidth();
    void onZoomIn();
    void onZoomOut();
    void onZoomCapsuleToggle();   // 底岛缩放胶囊：自定义→100%→适合窗口 循环
    void onActualSize();
    void onSlideshow();
    void onPrev();
    void onNext();
    void onPrev10();
    void onNext10();
    void onFirst();
    void onLast();
    void onPrevFolder();
    void onNextFolder();
    void onSort(int mode);
    void onSortDescending(bool on);
    // 编辑
    void onRotateLeft();
    void onRotateRight();
    void onFlipH();
    void onFlipV();
    // #6 旋转保存：几何操作落地后按「仅预览 / 手动 / 自动」三模式处理待写回变更；
    // 无损写回只改方向元数据（见 RotateLossless），不重编码压缩数据。
    void onGeometryChanged();
    // 手动按钮 / 自动模式共用的写回入口；成功归位净变换，失败保留重试入口。
    void trySaveLossless();
    // 按待保存状态同步底栏独立「无损保存」按钮显隐。
    void updateSavePendingUi();
    void onCrop();
    void onResize();
    void onEffect(int mode);
    void onJumpRandom(bool forward);   // 随机跳转（Ctrl+Alt+PageUp/Down，原版语义）
    void onSlideshowStop();            // Ctrl+0：停止放映
    void onSlideshowInterval(int sec); // Ctrl+1..9 = 以 N 秒间隔开始放映
    void onToggleStretchSmall();       // 拉伸小图（Z）开关
    void onActivateImage(int index);
    // 帧
    void onNextFrame();
    void onPrevFrame();
    // 播放控制栏：播放/暂停、首帧、末帧、滑条定位（0-based）。
    void onPlayPause();
    void onFirstFrame();
    void onLastFrame();
    void onSeekFrame(int index);
    // 动图自动播放（P0：GIF）
    void startAnimation();
    void stopAnimation();
    void animationTick();
    void showAnimFrame(const QImage &img);
    // GIF 透明区域底色：0 不铺底 / 1 白 / 2 黑 / 3 固定自定义色（#808080）。
    // UI-001 §3.8 起仅内部兼容读取（设置页不再暴露下拉）；32 位透明图的
    // 画布背景/阴影改由 ImageCanvas 绘制层负责（applyImage32Backdrop 已删）。
    QImage applyGifBackdrop(const QImage &img) const;
    // GIF 背景即时重绘（翻页批次 2）：设置页改 GIF 铺底档/自定义色时，按新
    // 背景重铺当前帧并走统一渲染管线，缩放/平移保持不动。
    void redrawGifBackdrop();
    // 异步加载
    void loadPageStep(const QString &path);
    void onFullReady(const QString &path, const QImage &image, bool preview);
    // 拖动滑杆跟手预览（只换画布与标题，索引/元数据等松手后由 jumpTo 走全图）
    void onDragPreviewReady(const QString &path, const QImage &image);
    void onLoadFailed(const QString &path, const QString &error, LoadErrorCategory category);
    // 幻灯片
    void onSlideshowTick();

private:
    // —— 连续翻页加载反馈（派单 2026-11-14 §二）——
    // 页码 / 缩略图选中 / 信息浮层对应「已显示」的图（m_displayedPath），
    // 请求中的目标（m_currentPath）超过 200ms 未出画面时在页码旁显示等待提示；
    // 预览或全图一落地即撤。失败就地持久显示文件名与原因，换图/重试即清。
    void startLoadWaitTimer();
    void updateLoadWait();
    void showLoadStatus(const QString &text, bool error);
    void hideLoadStatus();
    void positionLoadStatus();
    // —— #96 冷开进度条 ——
    // 只有「真在解析大图」的冷开才有进度（热开命中 / 普通图解码不显示）；
    // 250 ms 延迟出现、完成/失败/取消/切图立刻清零隐藏。
    void beginColdOpenProgress(const QString &path);
    void updateColdOpenProgress(int percent);
    void endColdOpenProgress();
    void positionColdOpenProgress();

private:
    // 动作系统：所有 QAction 只创建一次，右键菜单 / 工具栏下拉菜单共用
    void applyNativeFrameStyles();   // Win11：补回 DWM 帧（描边/阴影/圆角）
    // 置顶真值只认原生 WS_EX_TOPMOST：运行期切换走 applyTopmost 的原生切带，
    // Qt 的 windowFlags() 缓存不会回写，再读它就会「勾着却没置顶」。
    bool actualTopmost() const;
    // 置顶切换唯一入口：可见窗口走 SetWindowPos 原生切带（不隐藏、不重建、
    // 不夺焦点，无闪），仅启动期不可见时才允许 setWindowFlag 缓存路径。
    void applyTopmost(bool top);
    bool canEnterPictureBorderless() const;
    void togglePictureBorderless();
    void leavePictureBorderless();
    void fitPictureBorderless(const QRect &target, const QPointF &imageCenter);
    void toggleFullscreen();         // 全屏/还原唯一入口：标题栏 · F11 · 中键 · smoke
    void createActions();
    // 命令注册表（派单 2026-11-18 H1-7）：CMD_* 是快捷键、设置页、冒烟探针与后续
    // 公开 CLI 的唯一动作入口。表在 src/CommandCatalog.h；这里负责把表里的每条命令
    // 落到真实 QAction（或直接槽）上。triggerCommand 返回 false = 未知命令/未接线。
    bool triggerCommand(const QString &cmdId, const QString &arg = QString());
    QString commandReport() const;       // 命令 ID 全表 + 当前键位（取证）
    QString commandCheckReport() const;  // 命令表 ↔ mk() 注册表对账（漏项/孤儿）
    QMenu *buildContextMenu();
    QMenu *buildBrowseMenu();
    QMenu *buildSlideshowMenu(StyledMenu *parentMenu = nullptr);
    QMenu *buildBookmarkMenu();
    QMenu *buildEditMenu();
    QMenu *buildCopytoMenu(StyledMenu *parentMenu = nullptr);
    QMenu *buildSystemMenu();
    // 三横菜单：完整一级信息架构（文件 / 幻灯片 / 书签 / 编辑与转换 / 复制到 /
    // 浏览与显示 / 参数 / 窗口与应用）。每次弹出重建，勾选态取真实运行态。
    QMenu *buildHamburgerMenu();

    void applyRuntimeSettings();
    void setupPsdDocument(const QString &path);
    void clearPsdDocument();
    void togglePsdLayers();
    void refreshPsdView();
    bool psdSimplified() const;
    // 键盘快捷键自定义（批次 D1）：按 config/keyboard/* 给 13 个可配置动作
    // 重装键位。启动（createActions 末尾）与设置页保存返回后各走一次。
    void applyShortcutConfig();
    // preempt=true：显式跳转的抢占式加载（允许不等旧任务解完就启动新目标）；
    // 顺序翻页保持默认 false —— FIFO 逐张上屏，连按体感不变。
    void loadAsync(const QString &path, bool preempt = false);
    // #53：UNC 打开的两个半段。startNetworkOpen 只投递后台探测（存在性 / 长名归一
    // / 父目录可达性），GUI 线程不碰网络；探测回来且代次仍是最新时才走
    // continueOpenFile（原来的同步打开主体）。本地路径直接走 continueOpenFile。
    void startNetworkOpen(const QString &path, bool transient);
    void continueOpenFile(const QString &canonical, bool transient);
    // #53：所有「打开意图」的唯一失效入口。本地图、压缩包、网络图、会话恢复都先
    // 走它——否则慢 UNC A 的探测结果会盖掉随后打开的 B（含压缩包），还会写最近记录。
    void invalidatePendingOpen();
    // 空闲预读：翻页停手 300ms 且解码队列空了，向当前页前后各预读 1 张
    void preloadNeighbors();
    // 预读的实际执行段（不含开关判断）：设置页把「缓存下一张」当场打开时立即调一次，
    // 不等 300ms 空闲计时器，也不受刚写入配置的时序影响（批次04 #21）。
    void preloadNeighborsNow();
    // —— 目录监视（外部增删/重命名自动刷新）——
    // 防抖后的目录事件 → 后台重扫；同一时刻只跑一个扫描，期间新事件置脏补跑。
    // 回调（onWatchedDirectoryChanged）里不扫描、不解码。
    void onWatchedDirectoryChanged();
    // #53：当前生效的监视目录。本地盘用 DirectoryLoader（GUI 线程 watcher），
    // 网络盘用 UncDirectoryWatcher（独立线程）；两者最多只有一个非空。
    QString activeWatchedDirectory() const;
    // #53：网络目录的首次挂载——只投递到监视线程，GUI 线程不碰 addPath。
    void startUncDirectoryWatch(const QString &dirPath);
    // #53：撤销网络目录监视，并把在飞/迟到的挂载结果与事件全部作废。
    void stopUncDirectoryWatch();
    // #53：同时停掉本地与网络两路监视（目录消失/切到包时用）。
    void stopDirectoryWatching();
    void onUncWatchFinished(const QString &dirPath, quint64 token, bool ok);
    void onUncDirectoryEvent(const QString &dirPath);
    // 启动时清理粘贴/拖放遗留的临时 PNG：只在各自临时目录内、按数量+年龄双阈值，
    // 先落清单到日志再删，跳过当前正在显示的那张；越出目录一律不碰。
    void cleanupTempClipDirs();
    // skipRawKnown=true 时按调用方给的值扫（批次21 #83：设置页切换的那一刻
    // 配置还没写盘，按 getter 读会拿旧值，重扫出来的列表就还是旧口径）。
    void startDirectoryRefresh(bool skipRawKnown = false, bool skipRawValue = false);
    void applyDirectoryRefresh(const DirectoryLoader::Index &idx, const QString &anchor,
                               qint64 startedMs);
    void writeWatchReport(const QString &path) const;
    // RAW+JPG 分组显示（config/group_raw_jpg / config/group_show_raw）：
    // 总开关落盘并重扫列表；「显示原始数据」只按组表换显示侧，不重扫。
    void onToggleGroupRawJpg(bool on);
    void onToggleGroupShowRaw(bool on);
    void rebuildDirectoryForGrouping();
    // 显式跳转：先清空解码队列再加载（区别于顺序翻页的逐张播放）
    void jumpTo(const QString &path);
    // 首尾「询问」（edge_action=ask，翻页批次 2）：边界弹一次确认对话框。
    // 确认=回绕到另一端继续；取消=留在当前图片。幻灯片到边界先暂停，
    // 确认后恢复、取消后停止。单图目录/空目录不弹。返回 true=已回绕。
    bool askEdgeWrap(bool forward);
    // fitAfter=false：装图后不再由 applyCurrentZoom 做一次适配（切源保视口时
    // installTiled 已恢复用户视图，再 fit 会覆盖）。默认 true 保持所有旧调用点。
    void showImage(const QImage &image, const QString &path, bool preview = false,
                   bool fitAfter = true);
    // 瓦片冷开早帧：只把稀疏全览放上画布，不写 m_sourceImage/m_currentImage；
    // 用 m_tilePreviewPath 标明「瓦片源尚未装好」，保存/复制/旋转/打印等像素动作
    // 在 installPngTile 完成前一律拦住。高清装源后自动清状态、恢复动作。
    void showTilePreview(const QImage &image, const QString &path);
    bool previewPixelsPending() const;
    bool guardPreviewPixels(const QString &action);
    void clearTilePreviewState();
    // #96 轨道一：整图直出的额度交接。releaseWholeImageReserve() 还额度（幂等，
    // 令牌删除器保证恰好一次）；discardResidualWholeImage() 在建层失败时把仍在屏上
    // 的 1:1 整图显式降采样丢弃，否则「保留降采样视图」是假的、整图还会无账驻留。
    // dropResidualWholeImagePixels() 只换像素、不碰账本（供切图出口与上面的丢弃共用）。
    void releaseWholeImageReserve();
    void discardResidualWholeImage(const QString &path);
    void dropResidualWholeImagePixels(const QString &path, const QSize &wholeSize);
    // 「顶端菜单隐藏时显示文件名 (Shift+TAB)」：画布顶部居中浮层，3s 后淡出。
    void showNameOverlay();
    // 批次03 #10：设置页把开关刚打开时运行态要先于写盘生效（此路径不再回读
    // Config 的旧值），显示逻辑与 Shift+Tab 共用同一段实现。
    void showNameOverlayNow();
    void placeNameOverlay();
    // 按当前图片像素尺寸 + 铬件高度 resize 窗口，clamp 到可用屏幕 80%。
    // 只对 m_fitWindowPending 标记的「启动打开 / 文件→打开」生效一次，
    // 翻页/拖放/换目录都不触发（避免每翻一页窗口跟着跳）。
    void fitWindowToImage();
    // 锁定窗口大小（视图菜单勾选项，键 config/lock_window_size）：
    //   开 → setFixedSize 钉住当前尺寸，窗口边缘不再出 resize 命中；关 → 解除。
    //   互斥：开启时把「根据图片大小调节窗口大小」落盘为关（锁定优先）；
    //   全屏优先：进全屏临时松绑，退出全屏按 m_lockSizeHint 锁回（不崩）。
    void onToggleWindowSizeLock(bool on);
    void applyWindowSizeLock();   // 只按配置落/解约束，不改配置、不弹 toast
    void onToggleMaximize();      // 最大化/还原唯一入口（锁定时拦下）
    void setSlideshow(bool on);
    void applyCrop();
    void executePhotoFolderTransfer(const QString &cfgKey, bool moveFile);
    void openPhotoFolderIndex(int index1Based);
    void refreshLibraryMenus();
    void applyEffect();
    void resetEffect();
    void updateStatus(const QString &path);
    // 页码去重：胶囊（ControlBar）可见时只在胶囊内显示「n / total」，
    // 状态浮层右下角不重复画；胶囊隐藏时由状态浮层顶上。m_pendingCounter 存最新页码文本。
    void applyCounterVisibility();
    void updatePageCounter();                 // 目录刷新后重算「n / total」（不重解码画面）
    QString m_pendingCounter;
    void toggleAlwaysOnTop();
    void refreshZoomBadge(qreal z);           // 缩放浮标文案：当前缩放方式/百分比
    void syncZoomCapsule();                   // 底岛缩放胶囊：按画布真实状态同步文案与语义
    void syncOverviewZoomCapsule();           // 总览态胶囊：显示缩略图档位，不误报画布倍率
    void applyChromeLayout();
    void updateCanvasInsets();               // 缩略图栏展开时让出左侧可视区
    void toggleBrowserPanel();
    void toggleOverview();                   // 图片总览：网格选择 / 双击或 Enter 打开
    void closeOverview();
    void muteShortcutsForOverview(bool mute);
    // 总览内的「分组方式」单选菜单（不分组 / 按日期 / 按图片大小）。
    void showOverviewGroupMenu();
    // 总览内页码 = 当前显示顺序里的位置 + 1；不在总览时就是目录下标 + 1。
    int pageForIndex(int fileIndex) const;
    void syncOverviewPage(int fileIndex);
    void rotateImage(int degrees);           // 原地旋转（保持缩放与视图中心）
    void resetGeometry();                    // 不旋转：清空旋转/翻转，回到源图
    void rebuildFromSource(const QPointF &anchor);   // 从源图重算净几何变换
    void applyAdjustments(const QPointF &anchor);    // 反相 + Gamma + 效果，保视图刷新
    void onNegative();
    void onGamma();
    void onStretchSmall(bool on);
    void setInterpolationMode(const QString &mode);
    void toggleZoomLock();                   // 锁定缩放（Ctrl+K）：翻页沿用同一比例
    void onLocateFile();
    void onPageSelect();                     // 选择图片（Enter）：按序号跳转
    void onEditBookmarks();                  // 编辑书签（F3）：书签管理对话框
    bool isSpreadMode() const;               // 智能双页阅览（m_spreadMode 3/4 且非 0）
    void setSpreadMode(int mode);            // 0 = 关，3 = 左→右，4 = 左←右
    void applyCurrentZoom();                 // 只用 m_zoomMode 适配画布（单图/拼图共用）
    void syncViewModeActions();              // 勾选态与内部状态对齐（硬规则：三者同步）
    void updateShowModeIcon();               // 工具栏图标：双页开取 spread，关取 zoom
    QString spreadSecondPath() const;        // 跨页的右/左手那张
    // 双页翻页步进：默认恒为 2；开启「首图视为封面」后，封面页与第 2 张之间
    // 只走 1 张（封面单独成页），其余跨页仍走 2 张。返回值用于 m_dir->advance()。
    int spreadForwardStep() const;
    int spreadBackwardStep() const;
    void requestSpreadSecond(const QString &first, const QString &second);
    void composePendingSpread(const QImage &second); // 第二页后台就绪后补拼跨页
    void updateCanvasLogo();
    void updateInfoOverlay();
    // 播放控制栏：当前图是否 eligible（多帧可播、非双页、设置开关开）；同步栏上状态。
    bool playBarEligible() const;
    void syncPlayBarState();
    void layoutPlayBar();   // 并入既有铬件几何重排：底栏上方居中，收起时 16px 底边距
    // —— 360° 全景（派单 2026-11-20）——
    // 识别只读 JPEG 头部的 XMP，异步跑在线程池里；m_panoGen 是代次令牌，
    // 快速翻图时旧结果回来直接丢弃（「连续切到普通图时旧图的入口不会留在新图上」）。
    void updatePanoProbe(const QString &path);
    // D1-2(b)：动图帧表/整套帧解码移出 GUI 线程，后台备好后按代次+路径双令牌换入；
    // 首帧已随全图上屏，其余帧后台补齐。
    void openFramesAsync(const QString &path);
    // 全景入口唯一落点：组件已装 → 显式启动独立进程；未装 → 定位到「设置 → 扩展」
    // 的组件行；启动失败保留原图与缩放，只给可操作的 toast。
    void onOpenPano();
    // —— 实况照片（B1 / Issue #12）——
    // 与全景探测同一口径：切图即异步探一次（纯字节扫，无解码），m_liveGen 代次
    // 令牌保证快速翻图时旧结果不会落到新图上；只有命中才显示「实况播放」入口。
    void updateLiveProbe(const QString &path);
    // 实况入口统一落点：组件已装 → 拉起 soleview-live；未装 → 定位「设置 → 扩展」。
    void onOpenLive();
    // 「导出动态视频…」：主程序里直接做字节拷贝，不装组件也能无损导出。
    void onExportLiveVideo();
    void setTopChromeVisible(bool visible, bool animate = true);
    void setDockVisible(bool visible, bool animate = true);
    // 工具栏实际可见状态（Visible/Showing 算可见）；浮层位置联动只认这两个相位。
    bool topChromeShown() const;
    bool dockChromeShown() const;
    // 工具栏显隐时把已打开的浮层/胶片栏搬到对应锚点；时长与缓动复用工具栏那一套。
    void relocateTopPanels(bool shown, bool animate);
    void relocateBrowser(bool shown, bool animate);
    // 胶片栏侵入底部文字带时把 StatusOverlay 两角文字抬到胶片栏上缘之上；按胶片栏当前
    // 位置逐帧跟随位移动画，保证整段动画期间文字不落在胶片栏矩形内。
    void updateStatusBottomInset();
    void startPanelPosAnim(QPropertyAnimation *&anim, QWidget *w, const QPoint &target,
                           int duration, bool animate);
    void toggleTopLock();
    void toggleDockLock();
    // 底栏「更多」：当前档位收起的命令弹成 Fluent 菜单。内容取自
    // ControlBar::hiddenActionIds()，动作与快捷键沿用命令注册表，勾选/禁用态同源。
    void showDockMoreMenu(const QPoint &globalPos);
    // #9 自定义布局里的普通命令按钮：key → 已有命令（不新增命令体系）。
    void onDockCommand(const QString &key);
    void updateChromeProximity();
    void updateTopProximity();
    void updateDockProximity();
    QPoint probeLocalPoint() const;
    QStringList listSiblingFolders();   // 同级含图文件夹（名称序），文件夹跳转用
    static QStringList listImagesInDir(const QString &dirPath);
    // 统一「打开」的目录落点：打开该目录里第一张可浏览图片并建立目录索引
    // （可继续翻图）；空目录/无支持格式给明确 toast。
    void openFolderFirstImage(const QString &dir);
    // 统一「打开」选择器（文件 + 文件夹两个确认动作）的唯一构造函数。
    // folderTarget 非空即用户点了「打开文件夹」；onOpen 与 openpicker 探针共用。
    QFileDialog *makeOpenPickerDialog(QString *folderTarget);
    // 复位三个「打开」入口的选择器存续填充态（对话框关闭 / 早退 / 无按钮入口时调用）。
    void resetOpenPickerActive();

    // —— 共享动作（唯一真源）——
    QAction *actOpen = nullptr;
    // 「打开文件夹」并入统一「打开」（2026-11-21 打开入口单）后的兼容动作：
    // 命令 CMD_FILE_OPEN_FOLDER、旧键位 openfolder、快捷键 F 仍指到这里，
    // 行为与统一「打开」完全一致；走 mk() 登记进 m_actions，不挂任何菜单，
    // 界面上只有那一个「打开」入口。
    QAction *actOpenFolder = nullptr;
    QAction *actSaveAs = nullptr;
    QAction *actPrint = nullptr;
    QAction *actPrintPreview = nullptr;
    QAction *actBatchConvert = nullptr;
    // 设置对话框改为非模态打开（2026-11-09）：模态时 Qt 会把主窗口在 Win32 层
    // disabled，鼠标消息到不了主窗口，标题栏拖动随之失效（需求池「设置打开时主窗口
    // 无法拖动」）。改为 show() 后主窗口保持可交互，关闭收尾走 finishSettings()。
    // QPointer 天然处理「用户点 × 已销毁」的悬空，重复 F5 也能识别已开着的实例。
    QPointer<QDialog> m_settingsDlg;
    // 非 Windows：无边框窗口的边框缩放（Windows 由系统 WM_NCHITTEST 负责）。
    EdgeResizer *m_edgeResizer = nullptr;
    QPointer<PhotoFolderPanel> m_photoFolderPanel;
    void finishSettings();   // 设置关闭后重放运行态（原 exec() 之后的收尾）
    // 打开设置时把运行态（有图、勾选、互斥当前值、可用性）一次性推给
    // 「查看器右键菜单」的常驻预览，避免设置页自己维护第二份动作真源。
    void pushAppMenuRunState(SettingsDialog *dlg);

    QAction *actSettings = nullptr;
    QAction *actFavorite = nullptr;
    QAction *actDelete = nullptr;
    QAction *actRename = nullptr;
    QAction *actCopyToFolder = nullptr;
    QAction *actMoveToFolder = nullptr;
    QAction *actPhotoFolderPanel = nullptr;
    QAction *actOpenWithEditor = nullptr;
    QAction *actCopyToClipboard = nullptr;
    QAction *actCopyExif = nullptr;
    QAction *actCopyImagePath = nullptr;
    QAction *actCopyVisibleImage = nullptr;
    QAction *actCopyImageFile = nullptr;
    QAction *actPasteImage = nullptr;
    QAction *actWallpaper = nullptr;
    QAction *actAbout = nullptr;
    QAction *actQuit = nullptr;
    QAction *actFit = nullptr;
    QAction *actFitWidth = nullptr;
    QAction *actTwoL2R = nullptr;    // 智能双页阅览（左→右）7
    QAction *actTwoR2L = nullptr;    // 智能双页阅览（左←右）6
    QAction *actZoomIn = nullptr;
    QAction *actZoomOut = nullptr;
    QAction *actActualSize = nullptr;
    QAction *actSlideshow = nullptr;
    QAction *actPrev = nullptr;
    QAction *actNext = nullptr;
    QAction *actPrev10 = nullptr;
    QAction *actNext10 = nullptr;
    QAction *actFirst = nullptr;
    QAction *actLast = nullptr;
    QAction *actPrevFolder = nullptr;
    QAction *actNextFolder = nullptr;
    QAction *actRotateLeft = nullptr;
    QAction *actRotateRight = nullptr;
    QAction *actFlipH = nullptr;
    QAction *actFlipV = nullptr;
    QAction *actNegative = nullptr;    // 反色（Ctrl+I）
    QAction *actGamma = nullptr;       // Gamma 补偿（Ctrl+G）
    QAction *actZoomLock = nullptr;    // 缩放锁定（Ctrl+K）
    QAction *actResize = nullptr;
    QAction *actNextFrame = nullptr;
    QAction *actPrevFrame = nullptr;
    QAction *actDark = nullptr;
    QAction *actToggleMeta = nullptr;
    QAction *actEffectNone = nullptr;
    QAction *actEffectSoften = nullptr;
    QAction *actEffectSharpen = nullptr;
    // 键盘页可配置动作注册表（动作 id → QAction）。13 个 id 见
    // applyShortcutConfig 的槽位表；键位下发与冲突检测都按 id 走这里。
    QHash<QString, QAction *> m_actions;
    QAction *actInterpFast = nullptr;
    QAction *actInterpSmooth = nullptr;
    QAction *actInterpLanczos = nullptr;
    QAction *actSortName = nullptr;
    QAction *actSortTime = nullptr;
    QAction *actSortSize = nullptr;
    QAction *actSortType = nullptr;
    QAction *actSortDesc = nullptr;
    QAction *actStretchSmall = nullptr;   // 拉伸小图（Z，原版 MENUSTR_FILTER_STRETCHWHENSMALL）
    // 窗口置顶（Ctrl+A）。可勾选，勾选态以真实 windowFlags 为准，菜单与快捷键共用这一个
    // QAction——避免出现「菜单里没有入口」「设置页写着 Ctrl+A 但没绑定」这类分叉。
    QAction *actAlwaysOnTop = nullptr;

    // —— 命令注册表落地（派单 2026-11-18 H1-7）——
    // m_cmdActions：CMD_* → QAction（表里能落到 QAction 的命令都必须在这里；
    // 全屏/上下文菜单/总览/缩略图栏/幻灯片开始 走 triggerCommand 的直接槽）。
    QHash<QString, QAction *> m_cmdActions;
    void registerCommands();
    // 出厂无独立槽、但需要 QAction 承载键位的动作（mkFn 的返回值，原来被丢弃）
    QAction *actClose = nullptr;          // 关闭 F4
    QAction *actSlideshowStop = nullptr;  // 停止放映 Ctrl+0
    QAction *actZoomStepIn = nullptr;     // 放大 1% Ctrl++
    QAction *actZoomStepOut = nullptr;    // 缩小 1% Ctrl+-
    QAction *actSelectImage = nullptr;    // 选择图片 Enter
    QAction *actLocateFile = nullptr;     // 定位文件 Ctrl+Enter
    QAction *actRandomNext = nullptr;     // 向后随机（Ctrl+Alt+PageDown）
    QAction *actRandomPrev = nullptr;     // 向前随机（Ctrl+Alt+PageUp）
    QAction *actRotate180 = nullptr;      // 旋转 180° Alt+Down
    QAction *actInfoToggle = nullptr;     // 信息面板 Tab（actToggleMeta 的触发器）

    // —— 引擎成员 ——
    ImageCanvas *m_canvas = nullptr;
    ImageCache *m_cache = nullptr;
    // S3a：原生分块 TIFF 瓦片模式（只对达到阈值的 tiled TIFF 生效）
    std::shared_ptr<ITileSource> m_pyramid;   // K3：TIFF 或 PNG 瓦片源（基类句柄）
    QString m_pyramidPath;
    quint64 m_pyramidToken = 0;
    QString m_iccFallbackPath;   // 带 ICC 的 TIFF：已提示并回退普通解码
    quint64 m_pyramidProbeToken = 0;
    QString m_pyramidProbePath;
    // K3 T4：PNG 首建在飞取消令牌 + 建层标志（都是 GUI 线程读写，
    // atomic 只为 worker lambda 安全捕获；zoom 门据此抑制整图解）。
    std::shared_ptr<std::atomic<bool>> m_pngCancel;
    bool m_pngBuilding = false;
    bool m_closing = false;   // closeEvent 已接受：所有晚到 GUI 回投一律丢弃
    bool m_tileL0FallbackDone = false;   // L0 缺失时每会话仅 1 次整图回退
    bool m_pngL0Complete = false;        // 当前瓦片源 L0 是否全量落盘
    bool m_tileOnDemandL0 = false;       // 当前瓦片源 L0 走按需流式（manifest.minDiskLevel>0）
    // #104：已提前装源（provisional 磁盘闸门未放行）的图路径；空 = 没有。
    // 期间该图走「全层按需」，installPngTile 命中它时只换清单，不重建源。
    QString m_provisionalTilePath;
    std::weak_ptr<TileStoreSource> m_provisionalTile;
    bool pyramidActive() const;
    bool tileManagedActive() const;
    QSize currentImageLogicalSize() const;
    // 瓦片分派统一入口（PNG/JPEG/BMP 共用同一装源路径）。
    void openTiledStore(const QString &path, const QSize &previewSize,
                        bool preempt, bool deferFull,
                        const TileRowPump::SourceInfo &info, bool useIcc, quint64 token);
    // 命中 manifest / 首建完成后统一装源：读 overview、切源保视口、视口预热。
    // A9：warm 完成（或 250ms 兜底）后才 setPendingTiled + showImage。
    // storeLoadMs/overviewMs >=0 时由命中分支传入，warm 回投后打 tile-store-hit。
    void installPngTile(const QString &path, const TileStore::Key &key,
                        const TileStore::Manifest &manifest, int seq, bool warm,
                        qint64 storeLoadMs = -1, qint64 overviewMs = -1);
    // #104 阶段二：条带 TIFF 冷开提前装源。建层未完成时先拿稀疏预览当垫底帧把
    // TileStoreSource 装上，磁盘闸门顶到「全层按需」（一行磁盘都不碰）。
    // 建层完成后由 installPngTile 的 adopt 分支换清单 + 放行磁盘读，不再重建源。
    bool installProvisionalTile(const QString &path, const TileStore::Key &key,
                                const TileRowPump::SourceInfo &info, const QImage &preview,
                                bool useIcc, int seq);
    // 装源公共接线：账本淘汰器 + tileFailed 提示 + A10② 整代失效。
    // installPngTile 与 installProvisionalTile 共用同一份，避免两套失效口径。
    void wireTileSource(const std::shared_ptr<TileStoreSource> &src, int seq);
    // A9：按 showImage 的 fitAfter 分支预测本次装图落定后的有效倍率。warm 必须先于
    // showImage，不能拿当前画布（上一张图）的场景坐标算层/块；返回 <=0 表示无法预测。
    qreal projectedTileZoom(const QString &path, const QSize &sourceSize) const;
    // 瓦片路径统一回退：限内图照旧回落整图；超过整图门限的巨图绝不整图解码，
    // 只保留降采样视图并在状态栏说明（K2③：12 亿像素整图会把进程拖死）。
    void fallbackFromTile(const QString &path, const QSize &sourceSize, int seq,
                          const QString &reason);
    // A11：打开完成 / 建层完成后 2s、每 10 分钟，统一延迟到后台做 pruneTo。
    // 多次触发由同一个 singleShot 合并；目录遍历绝不进打开路径/读块路径。
    void scheduleTileStoreMaintenance();
    qint64 evictTiles(qint64 needBytes);   // 账本瓦片淘汰器（GUI 线程）
    void startPyramidProbe(const QString &path, const QSize &previewSize, bool preempt,
                           bool deferFull, quint64 token);
    void startPyramidLoad(const QString &path, const std::shared_ptr<PyramidEngine> &engine);
    DirectoryLoader *m_dir = nullptr;
    MetadataPanel *m_metadata = nullptr;
    ThumbnailBrowser *m_browser = nullptr;
    OverviewPanel *m_overview = nullptr;
    bool m_overviewStatusWasVisible = false;
    QVector<QAction *> m_overviewMutedActions;   // 总览打开期间临时停用的快捷键动作
    // —— PSD 图层（仅当前文件的会话内临时状态，不写回源文件）——
    LayerPanel *m_layerPanel = nullptr;
    PsdDocument m_psdDoc;
    QVector<bool> m_psdVisible;
    QString m_psdPath;
    int m_psdPreviewIndex = -1;   // -1 = 整图，>=0 = 单层预览
    FrameNavigator *m_frames = nullptr;
    QTimer *m_slideshowTimer = nullptr;
    // 翻页停手 300ms 后触发空闲预读（前后各一张，只进缓存不上屏）
    QTimer *m_preloadTimer = nullptr;
    // —— 动图自动播放（P0：GIF）——
    // 绝对时间点校正：nextDeadline 是“下一帧应出现的绝对时刻”（m_animClock 起点），
    // 每帧 += 当前帧延迟；解码慢导致的落后不再累加，防止长动图越播越慢。
    QTimer *m_animTimer = nullptr;
    QElapsedTimer m_animClock;
    qint64 m_animNextDeadline = 0;
    bool m_animPlaying = false;
    // 动画播放探针（仅 --smoke animreport 取证用，不参与产品行为）：
    // 逐帧记录 tick 时刻与帧延迟，落盘统计丢帧/卡顿；落后对齐次数单独记账。
    QVector<qint64> m_animTraceMs;
    QVector<int> m_animTraceDelay;
    int m_animBehind = 0;
    // 画布拖动探针记录按住的按键（panpress/panmove/panrelease，仅 --smoke 用）。
    Qt::MouseButton m_panProbeButton = Qt::LeftButton;
    QMenu *m_favMenu = nullptr;
    QMenu *m_recentMenu = nullptr;

    // —— 铬件（Honeyview 贴图复刻）——
    // 三个常驻栏用 QPointer 持有（2026-10-25 悬空指针防御审计）：
    // 若未来任何路径提前销毁 widget，指针自动置空而不是留悬空值，
    // 现有的 `if (m_caption)` 判空检查直接生效。
    QPointer<Chrome::TopBar> m_topBar;
    QPointer<Chrome::ControlBar> m_control;
    QPointer<Chrome::PlayBar> m_playBar;
    QPointer<QMenu> m_dockMoreMenu;   // 底栏「更多」弹层（关闭即销毁）
    Chrome::Toast *m_toast = nullptr;
    // Shift+TAB 文件名浮层（惰性创建，挂在画布 viewport 顶部居中）
    QLabel *m_nameOverlay = nullptr;
    QGraphicsOpacityEffect *m_nameOverlayFx = nullptr;
    QPropertyAnimation *m_nameOverlayFade = nullptr;
    QTimer *m_nameOverlayTimer = nullptr;
    Chrome::ZoomBadge *m_zoomBadge = nullptr;
    Chrome::StatusOverlay *m_statusOverlay = nullptr;
    Chrome::EmptyState *m_emptyState = nullptr;
    // 「360° 查看」常驻入口：只对完整球形图出现，Qt::NoFocus 不抢画布键盘焦点。
    PanoChip *m_panoChip = nullptr;
    Pano::Info m_pano;              // 当前图识别结果（默认 NotFound）
    QString m_panoPath;             // m_pano 对应的路径
    quint64 m_panoGen = 0;          // 识别代次：换图即自增，旧回调据此丢弃
    // 实况照片入口与探测结果（与全景同一套代次防竞态口径）。
    LivePhotoChip *m_liveChip = nullptr;
    LivePhoto::Info m_live;
    QString m_livePath;
    quint64 m_liveGen = 0;
    bool m_liveExportBusy = false;  // 导出进行中：重复点击直接忽略
    QWidget *m_sidePrev = nullptr;
    QWidget *m_sideNext = nullptr;

    // 悬浮铬件显隐：上下两套状态完全独立，各自可锁定常显。
    // 21:15：显隐是独立视觉状态机（Hidden → Showing → Visible → Hiding 单一状态源），
    // 只改 opacity / 鼠标命中，绝不动画布几何；热区带滞回，避免边缘来回抖动导致闪烁。
    enum class ChromePhase { Hidden, Showing, Visible, Hiding };
    QTimer *m_chromeTimer = nullptr;
    QTimer *m_topHideTimer = nullptr;
    QTimer *m_dockHideTimer = nullptr;
    ChromePhase m_topPhase = ChromePhase::Visible;
    bool m_probeCursorActive = false;   // --smoke hover:x:y 时用合成坐标代替真实光标
    QPoint m_probeCursor;
    // 合成光标定时重放：等价于「鼠标一直停在那里」，否则热区只算一次、截图前已淡出。
    QTimer *m_probeTimer = nullptr;
    ChromePhase m_dockPhase = ChromePhase::Visible;
    QGraphicsOpacityEffect *m_captionOpacity = nullptr;
    HudEffect *m_dockOpacity = nullptr;
    QPropertyAnimation *m_captionFade = nullptr;
    QPropertyAnimation *m_dockFade = nullptr;
    // 浮层/胶片栏跟随工具栏显隐的位移动画（pos）；中断重入从当前位置反向续动。
    QPropertyAnimation *m_metaMoveAnim = nullptr;
    QPropertyAnimation *m_layerMoveAnim = nullptr;
    QPropertyAnimation *m_browserMoveAnim = nullptr;
    bool m_topLocked = false;
    bool m_dockLocked = false;
    struct PictureBorderlessState {
        QRect normalGeometry;
        QPointF imageCenter;
        qreal zoom;
        int zoomMode;
        bool fitWindow;
        bool fitWidth;
        bool maximized;
        bool filmstripExpanded;
    };
    std::optional<PictureBorderlessState> m_pictureBorderless;

    bool m_topVisible = true;
    bool m_dockVisible = true;
    QMargins m_canvasInsets{-1, -1, -1, -1};   // 当前画布可视区边距（-1 = 未应用）

    bool m_fullscreen = false;
    // 浏览方式 = 两个正交维度：「缩放」与「双页」。别再加第三个复合枚举。
    int m_zoomMode = 1;      // 0=原始 1=适合窗口 2=适合宽度
    int m_spreadMode = 0;    // 0=关 3=双页左→右 4=双页左←右
    bool m_firstImage = true;

    QString m_currentPath;
    // 大文件夹首图响应：目录索引后台化后的代次令牌。每次 openFile 自增，
    // 旧索引/旧首图结果回来时发现 token 不匹配就丢弃，绝不覆盖当前画面与导航。
    quint64 m_openGeneration = 0;
    // #53：UNC 打开的异步探测令牌。每次 openFile 自增，旧探测回来发现不匹配就丢弃，
    // 保证「慢网络结果」绝不覆盖用户随后打开的本地图（也不弹错、不写最近记录）。
    // #53：UNC 打开的异步探测代次。GUI 与探测线程共读一个原子值：换打开意图即自增，
    // 排队中还没开始的探测在 worker 里先比代次，过期直接返回、不碰网络。
    std::shared_ptr<std::atomic<quint64>> m_netOpenSeq =
        std::make_shared<std::atomic<quint64>>(0);
    QString m_netOpenPath;
    // 翻图计时探针的输入模式（load/next/prev/…）：只用于 FlipProbe 的 CSV 标注，
    // 不参与任何业务判断。burst 冒烟命令设置，序列结束后复位。
    QString m_flipMode = QStringLiteral("load");
    // #53：网络目录的异步监视。挂载在 UncDirectoryWatcher 的独立线程里做，
    // m_uncWatchDir 只在结果回到 GUI 线程、代次匹配后写入；m_uncWatchToken
    // 每次 watch/stop 自增，旧结果与旧事件据此丢弃。
    UncDirectoryWatcher *m_uncWatch = nullptr;
    QString m_uncWatchDir;
    quint64 m_uncWatchToken = 0;
    QTimer *m_uncWatchDebounce = nullptr;
    // 最近一次解码失败的原因（QImageReader::errorString + 当时支持的格式列表）。
    // --smoke loadreport 会把它落到 Temp/load-report.txt：加载失败不能只剩一张空白
    // 画布，验收时必须能读出「为什么失败」。
    QString m_lastLoadError;
    // 最近一次「上屏失败」的完整文案（showFailure 写入）：批次21 探针要读真实提示，
    // 而不是从 m_lastLoadError 反推（RAW 被设置拦下时那条日志里没有原因）。
    QString m_lastFailureText;
    QString m_lastShownPath;   // 上一次完整上屏的路径，用于判断是否触发翻页过渡
    // #50：删除在飞状态机（所有出口统一 end()，失败弹窗期间也保持 pending）。
    AsyncTrash::DeletePending m_deletePending;
    // #50：导航代次。loadAsync 是所有「真正换图」入口的汇合点，统一在此自增；
    // 删除发起时捕获代次，回调据此判断用户是否在 pending 期间手动翻了图。
    quint64 m_navGeneration = 0;
    quint64 m_deleteNavGeneration = 0;
    QString m_dragPreviewPath; // 最近一次滑块跟手预览的路径（它的全图落地不算翻页）
    // 连续翻页加载反馈：m_displayedPath = 当前画布实际显示的图（预览或全图），
    // 页码 / 缩略图选中 / 信息浮层全部对应它；m_currentPath 是请求中的目标。
    QString m_displayedPath;
    // #73：上一次上屏的位图像素尺寸。全览被全分辨率替换时，用它换算出新的缩放
    // 比例（保持屏上显示大小不变），否则同一张图位图放大 15 倍、缩放比例照抄，
    // 画面会突然炸开。
    QSize m_lastShownPixelSize;
    bool m_pendingPixelUpgrade = false;
    int m_displayedIndex = -1;
    // P0-c：双页第二页后台解码期间，登记等待补拼的第一/第二页路径；代次不符即丢弃。
    QString m_pendingSpreadFirst;
    QString m_pendingSpreadSecond;
    QSet<QString> m_spreadSinglePages;
    bool m_displayedPyramid = false;
    // 目录监视（外部增删）：防抖后的后台重扫状态与取证计数。
    bool m_dirRefreshInFlight = false;
    bool m_dirRefreshDirty = false;
    bool m_displayedFileMissing = false;   // 正在显示的图已被外部删除（画面保留）
    int m_dirRefreshCount = 0;             // 完成的重扫次数（防抖验收用）
    qint64 m_dirRefreshLastMs = -1;        // 最近一次「事件 → 列表应用」耗时
    qint64 m_dirRefreshScanMs = -1;        // 最近一次扫描线程耗时
    bool m_dirRefreshChanged = false;      // 最近一次重扫是否真的改了列表
    // 重扫收尾要说的一句话（批次21 #83 用）：设置页切「打开 JPEG 不打开同名 RAW」
    // 后主动重扫当前目录，扫描是异步的，文案要等结果回来才算得准张数。
    QString m_dirRefreshNote;
    bool m_loadFailed = false;      // 目标图最终打开失败：状态保留到换图/重试
    // S0 冷开去阻塞：首图加载期间先不画空状态（它的首帧 paint 会卡住 window.show）。
    bool m_firstLoadPending = false;
    bool m_startupFastPreview = false;   // 当前目标支持 ScaledSize 快预览（冷开暂停重绘用）
    // S1.5 视口档：当前画布上是「预览档」而非全量的路径；空 = 已是全量。
    QString m_previewOnlyPath;
    // 瓦片冷开：从开始建层到 installPngTile 装源之间，画布上的早帧/2048 总览
    // 都不是全分辨率；此路径非空时像素动作必须走 guardPreviewPixels()。
    QString m_tilePreviewPath;
    QSize m_previewSourceSize;   // 早帧显示态的真实源尺寸（状态栏/缩放标尺用）
    // 当前瓦片图的 EXIF/TIFF 方向（1..4）：2/3/4 由画布项目变换表达；装源前
    // 走普通位图的瓦片帧（JPEG/BMP 早帧、末尾总览）在这里按同一方向翻好再上屏。
    int m_tileOrientation = 1;
    // #96 轨道一：整图直出期间的在飞预留令牌。整图从解码预留 → 上屏 → 被瓦片源
    // 替换（或失败丢弃）全程必须在账，绝不能出现「已还额度但整图仍驻留」的无账窗口。
    // 令牌由 shared_ptr 删除器兜底释放，窗口关闭 / 切图时同样恰好一次。
    std::shared_ptr<TileBuilder::WholeImageReserve> m_wholeImageReserve;
    QString m_wholeImageReservePath;
    QSize m_wholeImageSize;   // 接管时那张整图的原始尺寸（裁剪/调整大小判定用）
    bool m_zoomActualPending = false;   // 瓦片预览期间点了100%，装源后兑现一次
    QSize m_lastPreviewSize;   // 最近一次 loadAsync 的视口目标尺寸（升清时复用）
    QElapsedTimer m_seqNavClock;   // 关闭 S1.5 时的连续翻页节奏统计（高频连按转抢占）
    QTimer *m_loadWaitTimer = nullptr;   // 200ms 未出画面 → 页码旁等待提示

    // Issue #67 性能页采样（只在 GUI 线程读写；RSS 定时器随一次加载启停）。
    QTimer *m_perfRssTimer = nullptr;
    QElapsedTimer m_perfClock;
    QString m_perfPath;
    int m_perfSeq = -1;
    qint64 m_perfCpuStart = 0;
    qint64 m_perfRssStart = 0;
    qint64 m_perfPeakRss = 0;
    bool m_perfLoadActive = false;
    bool m_perfSampling = true;   // 与 HUD 开关一致；关闭时 perfBeginLoad 不取时
    bool m_perfOneShot = false;   // 关闭采样时的「重新测速」一次性采集
    ImagePerf::Snapshot m_perfSnapshot;
    // 瓦片库维护：2s 单次防抖 + 10 分钟周期，均只在后台车道 pruneTo。
    QTimer *m_tilePruneTimer = nullptr;
    QTimer *m_tilePeriodicPruneTimer = nullptr;
    QLabel *m_loadStatus = nullptr;      // 浮动状态标签（页码旁 / 空状态共用文案）
    // #96 冷开进度：真实百分比（解码行数）+ 250 ms 延迟出现，避免小图闪一下。
    Chrome::ProgressPill *m_coldProgress = nullptr;
    QTimer *m_coldProgressDelay = nullptr;
    int m_coldProgressPercent = 0;
    QString m_coldProgressPath;
    QImage m_sourceImage;      // 文件原始像素，不做任何旋转/翻转/效果（「不旋转」的基准）
    QImage m_currentImage;
    class HdrPanel *m_hdrPanel = nullptr;
    QString m_hdrRefreshPath;
    QImage m_originalImage;
    int m_effect = 0;
    int m_netRotation = 0;     // 净旋转角：0 / 90 / 180 / 270
    bool m_flipH = false;
    bool m_flipV = false;
    // #6 旋转保存：本次 rebuild 是否由旋转/翻转触发（待写回标记）；跳过类格式每
    // 会话每类只提示一次的去重集合。
    bool m_rotateSavePending = false;
    QSet<QString> m_autoSaveSkipSeen;
    // 文件基线方向标签（读文件原始元数据；0 = 无标签/未知）；当前合成方向
    // （文件原方向 × 屏幕净旋转/镜像），写回时作为新标签。
    int m_fileOrientation = 0;
    int m_composedOrientation = 1;
    bool m_negative = false;   // 反相
    qreal m_gamma = 1.0;       // Gamma 补偿（1.0 = 不变）
    bool m_zoomLocked = false; // 锁定缩放：翻页后不做适配，沿用同一比例
    // SET-03 即时预览：「不显示缩放信息控制」的运行态覆盖值。设置页会话内
    // 不写配置，zoomChanged 先看这里；关闭设置页后清空标志，回到配置值。
    bool m_liveZoomControlOverride = false;
    bool m_liveZoomControlOverrideSet = false;
    // SET-04 浏览页批次：「不显示动画信息控制」的运行态覆盖值。设置页会话内
    // 不写配置，updateInfoOverlay 先看这里；关闭设置页后清空标志，回到配置值。
    bool m_liveAnimControlOverride = false;
    bool m_liveAnimControlOverrideSet = false;
    // 批次03：回滚到「显示文件名浮层 = 开」时不要再弹一次预览（取消设置不该在
    // 画布上诈出一层文件名）。回滚期间由设置页置真，回滚结束立即复位。
    bool m_livePreviewQuiet = false;
    // 装图/适配期间屏蔽「保存缩放状态」写盘（见 zoomChanged 连接处）
    bool m_zoomSaveGuard = false;
    // 开锁前的缩放方式（0=原始 1=适合窗口 2=适合宽度），-1 表示未记录。
    // 锁定只影响缩放这一维，双页模式不参与记忆。
    int m_zoomModeBeforeLock = -1;
    bool m_hdrTonemap = false; // HDR 色调映射（解码侧 loader 口保留，入口由 HdrPanel 三档接管）
    int m_interpMode = 1;      // 0 bilinear / 1 bicubic / 2 lanczos
    // —— 批次05 图像处理页五项：会话内运行态覆盖（-1 = 无覆盖，读配置）——
    // 快帧策略与翻页档的消费点都是「下一次解码 / 下一次换页才读值」，设置页
    // 又是先下发运行态、后写盘，直接读配置会读到旧值；这里各留一个覆盖位，
    // 关闭设置页（finishSettings）统一复位，以配置为准。
    int m_livePreviewMode = -1;      // 0 关 / 1 开
    int m_livePageTurnFx = -1;       // 0..3
    int m_liveGifTransparent = -1;   // 0..4
    // 最近一次换页实际用到的档位（验收要看「真的按新档位过渡」而不是只看 ini）
    int m_lastPageTurnFxUsed = -1;
    bool m_slideshow = false;
    bool m_slideshowRandom = false;
    // 首尾「询问」确认框正在显示：连续触发只弹一次（模态期间幻灯片已暂停，
    // 排队到达的翻页事件在这里被挡掉，不再叠第二个对话框）。
    bool m_edgeAskBusy = false;
    bool m_cropMode = false;
    // 下一次全图就绪后做一次「按图调窗」（openFileFitting / 文件→打开 置位，
    // 见 fitWindowToImage()；翻页等其它打开路径不动它）
    bool m_fitWindowPending = false;
    // 锁定窗口大小（config/lock_window_size）：m_windowSizeLocked = 当前确实挂着
    // 固定尺寸约束（全屏期间为 false，全屏优先）；m_lockSizeHint = 要锁住的尺寸，
    // 进全屏时保留，退出全屏按它锁回。
    bool m_windowSizeLocked = false;
    QSize m_lockSizeHint;
#ifdef Q_OS_WIN
    // 主窗口的 IME 上下文（BUG-20261129-09 / #55）。看图窗口没有文本输入，
    // 建窗后 ImmAssociateContext(hwnd, nullptr) 断开，句柄留着重挂时回填；
    // 为空表示「本窗本来就没挂上下文」，无需恢复。
    void *m_imeContext = nullptr;
#endif
};
