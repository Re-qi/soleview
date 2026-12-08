#pragma once

#include <QColor>
#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QPixmap>
#include <QPoint>
#include <QRect>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QWidget>

class QTimer;
class QGraphicsOpacityEffect;
class QPropertyAnimation;
class QVariantAnimation;
class QFocusEvent;
class QKeyEvent;
class QWheelEvent;
class QContextMenuEvent;

// ---------------------------------------------------------------------------
// SoleView Windows 11 铬件。
// 全部为自绘控件：标题栏 / 命令栏 / 浮动控制胶囊 / 状态浮层 / 空状态 / 消息条。
// 视觉参数来自 Temp/soleview-win11-prototype.html。
// ---------------------------------------------------------------------------
namespace Chrome {

// resources/skin 目录解析（构建树与部署树都覆盖）
QString skinDir();
QPixmap skinPixmap(const QString &name);
QPixmap skinFrame(const QString &name, int idx);

// 铬件字体族栈（按界面语言，见 UiFont.h）。验收探针与单测用这一份，避免取证
// 口径与实际绘制各说一套。
QStringList uiFontFamilies();

// ===========================================================================
// 按钮状态（标题栏 / 命令栏 / 底部胶囊共用的唯一一份状态描述）
// 说明：状态与插值量只参与**绘制**，绝不改动按钮 geometry、行高或胶囊尺寸。
// ===========================================================================
struct BtnState {
    bool hover = false;      // 指针悬停
    bool pressed = false;    // 按下（鼠标按下 / 键盘 Space、Enter 按住）
    bool checked = false;    // 锁定 / 选中（淡蓝底 + 蓝描边 + 蓝图标）
    bool focus = false;      // 键盘焦点（2px 淡蓝焦点环）
    bool disabled = false;   // 降低不透明度，不响应 Hover / Pressed 动画
    bool danger = false;     // 关闭按钮：红色 Hover，不套蓝色选中态
};

// 由 ButtonFeedback 推进的绘制插值量（0..1）。
struct BtnVisual {
    qreal hover = 0.0;   // 80ms 淡入
    qreal press = 0.0;   // 65ms 按下 / 100ms 松开；绘制时压暗 + 图标缩至 98%
    qreal checked = 0.0; // 120ms 选中态切换（锁定图标交叉淡化）
};

// 系统「减少动画」：SOLEVIEW_REDUCE_MOTION（兼容 QUIKVIEW_REDUCE_MOTION）环境变量优先，其次 Windows 客户端动画设置。
// 开启时关掉缩放与淡入动画，但保留背景色反馈。
bool reducedMotion();

// 一个铬件内所有按钮共用的状态动画器。
// 单一 16ms 定时器推进所有按钮的插值，中断/连点/拖出都能收尾干净。
class ButtonFeedback : public QObject
{
    Q_OBJECT
public:
    explicit ButtonFeedback(QObject *parent = nullptr);

    void setHover(int index);      // -1 = 无悬停（会淡出）
    void setPressed(int index);    // -1 = 松开（100ms 恢复，不弹跳）
    void setChecked(int index, bool on); // 选中态目标（锁定按钮交叉淡化）
    void reset();                  // 清除悬停与按压，选中态落到目标值
    BtnVisual visual(int index) const;
    int pressedIndex() const { return m_pressed; }

signals:
    void changed();                // 插值变化，宿主调用 update()

private:
    void tick();
    void start();
    void snap();

    QHash<int, BtnVisual> m_vals;
    QSet<int> m_checked;
    int m_hover = -1;
    int m_pressed = -1;
    QTimer *m_timer = nullptr;
    QElapsedTimer m_clock;
};

// ===========================================================================
// 统一 Tooltip 提示器（标题栏 / 命令栏 / 底部胶囊共用）
// 悬停 400ms 出现；离开、按下、滚动由宿主调用 hideNow() 立即消失。
// 显示位置按文本宽度估算后夹在宿主窗口 frameGeometry 内，不越出窗口。
// ===========================================================================
class TooltipHint : public QObject
{
    Q_OBJECT
public:
    explicit TooltipHint(QWidget *host);

    // text 为空 = 取消；anchorGlobal 为指针的全局坐标。文本变化才重新计时。
    void hover(const QString &text, const QPoint &anchorGlobal, bool immediate = false);
    void hideNow();
    bool isShown() const { return m_shown; }

private:
    void reveal();

    QWidget *m_host = nullptr;
    QTimer *m_timer = nullptr;
    QString m_text;
    QPoint m_anchor;
    bool m_shown = false;
};

// ==================== 顶部单行工具栏（38px，标题与工具同一行） ====================
class TopBar : public QWidget
{
    Q_OBJECT
public:
    explicit TopBar(QWidget *parent = nullptr);

    void setTitle(const QString &title);
    QString title() const { return m_title; }

    // 三个独立状态中的两个：顶部工具栏锁定 / 图片窗口置顶。
    // 底栏锁定由 ControlBar 自己持有，三者互不代管。
    void setTopLocked(bool locked);
    void setOverlayBackground(bool on);
    bool isTopLocked() const { return m_topLocked; }
    void setPinned(bool pinned);
    bool isPinned() const { return m_pinned; }
    void setLayerButtonVisible(bool visible);
    void setLayerState(bool available, bool open);
    bool layersAvailable() const { return m_layersAvailable; }
    // 「打开」选择器对话框存续期间，本顶栏发起按钮保持 Filled（2026-11-25 填充态跟随生命周期单）。
    void setOpenPickerActive(bool active);
    bool isOpenPickerActive() const { return m_openPickerActive; }
    // 取证探针：Open 按钮本地矩形（找不到返回空矩形）。
    QRect openButtonRect() const;
    // 取证探针：HDR 文字入口本地矩形（窄窗收进收纳档后为空矩形）。
    QRect hdrButtonRect() const;

    // 窄窗收起探针：0打开 1浏览 2图层 3顶栏锁 4置顶 5三横菜单
    // 6最小化 7最大化 8关闭
    QVector<int> hiddenActionIds() const;
    QPoint menuAnchorGlobal() const;
    QPoint closeAnchorGlobal() const;
    QPoint actionAnchorGlobal(int id) const;

    // 冒烟取证：按 id 合成 hover / pressed，截图不必依赖真实光标。
    void probeHover(int id);
    void probePress(int id);
    // 冒烟取证：当前布局的按钮 id / 提示 / 命中区与文件名块（不含绘制态）。
    QString layoutDump() const;
    // 冒烟取证：走真实标题栏右键链路（与 contextMenuEvent 同一信号、同一锚点）。
    void probeSystemMenu();

signals:
    void openClicked();
    void browseMenuRequested(const QPoint &globalPos);
    void layersClicked();
    // 顶栏 HDR 文字入口（H1-8）：点击开合浮层，浮层本身由主窗口管理。
    void hdrClicked();
    void topLockToggled();
    void pinToggled();
    void menuRequested(const QPoint &globalPos);
    void minimizeClicked();
    void maximizeClicked();
    void closeClicked();
    void systemMenuRequested(const QPoint &globalPos);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
    void focusInEvent(QFocusEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    // 键盘焦点在顶栏时，方向键/空格必须用于按钮导航，不能被「上一张/下一张」
    // 等窗口级快捷键抢走；ShortcutOverride 是 Qt 里唯一能在快捷键分发前拦下的钩子。
    bool event(QEvent *event) override;

private:
    enum class Action {
        None, Open, Browse, Hdr, Layers, TopLock, Pin, Menu, Minimize, Maximize, Close
    };
    struct Btn {
        Action action = Action::None;
        QRect rect;
        QString label;
        bool iconOnly = true;
        bool caret = false;
        bool disabled = false;
    };
    QVector<Btn> buttons() const;
    int hitTest(const QPoint &pos) const;
    void activate(Action action, const QPoint &globalPos);
    void moveFocus(int step);
    QString tipText(Action action) const;
    static int idForAction(Action action);
    static Action actionForId(int id);

    QString m_title;
    bool m_topLocked = false;
    bool m_overlayBackground = false;
    bool m_pinned = false;
    bool m_showLayers = false;
    bool m_layersAvailable = false;
    bool m_layersOpen = false;
    bool m_openPickerActive = false;
    int m_hover = -1;
    int m_press = -1;
    int m_focus = -1;
    bool m_keyboardFocus = false;
    ButtonFeedback *m_feedback = nullptr;
    TooltipHint *m_tip = nullptr;
    // buttons() 每次重算的布局结果（const 方法内写探针/文件名矩形）
    mutable QVector<int> m_hiddenIds;
    mutable QRect m_filenameRect;
};

// ==================== 底部控制岛（44px 长矩形，浮于画布下缘 17px） ====================
class ControlBar : public QWidget
{
    Q_OBJECT
public:
    explicit ControlBar(QWidget *parent = nullptr);

    void setPage(int current, int total);
    // 图片总览入口的选中态（总览打开时保持按下样式）。
    void setOverviewActive(bool active);
    // 总览内的分组态：为真时按钮点亮（Filled 图标 + 中性底板）。
    void setGroupingActive(bool active);
    // 「打开」选择器对话框存续期间，本底栏发起按钮保持 Filled（2026-11-25 填充态跟随生命周期单）。
    void setOpenPickerActive(bool active);
    bool isOpenPickerActive() const { return m_openPickerActive; }
    // 取证探针：Open 按钮本地矩形（找不到返回空矩形）。
    QRect openButtonRect() const;
    // 分组按钮的局部矩形（总览打开时该位置是「分组方式」，关闭时是「缩略图栏」），
    // 菜单以上缘对齐它弹出。
    QRect groupButtonRect() const;
    // 进度块（滑杆 + 页码）几何，ControlBar 局部坐标。连续翻页加载反馈用它
    // 把「正在打开第 N 张」锚到页码旁；胶囊隐藏时调用方自行回落画布底部。
    QRect progressRect() const;
    int page() const { return m_page; }
    void setLocked(bool locked);
    bool isLocked() const { return m_locked; }
    // 有待保存的旋转 / 翻转变更（#6）：为真时宽档在旋转钮右侧常驻独立「无损保存」
    // 钮；中 / 窄档收进「更多」菜单。该按钮不参与工具栏自定义排序体系。
    void setSavePending(bool pending);
    bool isSavePending() const { return m_savePending; }
    // 缩放胶囊独立显示（与目录进度无关）。kind: 0=自定义比例 1=原始 100%
    // 2=适合窗口；决定悬停提示（下一步操作）与点击切换语义，文案由 MainWindow 同步。
    void setZoomState(const QString &text, int kind);
    QString zoomText() const { return m_zoomText; }
    int zoomKind() const { return m_zoomKind; }
    // 画布拖动时弱化（不隐藏）。
    void setWeakened(bool weakened);
    bool isWeakened() const { return m_weakened; }
    // 栏内交互 / 进度拖动 / 键盘焦点期间必须保持可见。
    bool keepVisible() const;
    // 窗口可用宽度 -> 档位与自身宽度。阈值按各档「按钮 + 文案 + 留边」的实测
    // 自然宽度加左右各 24px 呼吸位算，宽档 596 轨道、中档收到页码、窄档只留
    // 上一张/下一张/更多；跨档带回滞 6px，避免阈值附近来回跳。
    void setAvailableWidth(int width);
    int preferredWidth() const { return m_preferredWidth; }
    int trackWidth() const { return m_trackWidth; }
    QRect sliderRect() const;
    // 档位真源：0 宽 / 1 中 / 2 窄。冒烟探针与「更多」菜单内容都读它。
    int tierLevel() const;
    // 当前档位已收进「更多」的动作 id（0 打开 1 总览 2 缩略图/分组 3 缩小
    // 4 倍率 5 放大 6 旋转 7 全屏 8 上一张 9 进度滑杆 10 页码 11 下一张
    // 12 锁定）。宽档返回空。
    QVector<int> hiddenActionIds() const;
    // 「更多」按钮局部矩形（宽档没有该按钮，返回空矩形）。
    QRect moreButtonRect() const;
    // 菜单关闭后把键盘焦点交回「更多」按钮（Esc 关闭同一条路径）。
    void focusMore();
    // 焦点是否停在「更多」上（探针用：验证 Esc 关菜单后焦点回收）。
    bool moreFocusHeld() const;
    // 冒烟取证：档位、可用宽、实际宽、轨道宽、隐藏 id、更多按钮矩形一次一行。
    QString layoutDump() const;

    // 底栏样式（DOCK-2 底栏样式收口，2026-11-29）：
    //   Floating = 现有悬浮控制岛（44px 高、14px 圆角、贴画布下缘 17px 居中）；
    //   Capsule  = 第二种悬浮：全圆角长胶囊、长圆头轨道 + 大圆形滑块，整体居中
    //              悬于窗口下缘（参考《底栏样式-长滑条参考-20261128.png》）；
    //   Edge     = 贴窗口下沿的扁平工具条：无圆角外壳、无投影，背景铺满窗口宽度，
    //              操作区与滑条作为一组整体水平居中，各自限宽，窄窗先压滑条。
    // 三套共用动作、锁定、自动显隐与文件序号，只是外壳、滑条长度与排布不同。
    enum class Style { Floating, Capsule, Edge };
    // 配置键 ↔ 样式枚举互转；未知字符串一律回落 Floating（与 Config::dockStyle 口径一致）。
    static Style styleFromString(const QString &key);
    static QString styleKey(Style style);
    void setStyle(Style style);
    Style style() const { return m_style; }

    // 冒烟取证：合成 hover / pressed（不依赖真实光标）。
    void probeHover(int index);
    void probePress(int index);

    // —— #9 底栏自定义（2026-11-29 定稿）——
    // 空列表 = 出厂布局，渲染走既有 itemsFor 分支，保证默认观感逐像素不变；
    // 非空时按 DockLayout 的顺序表排布，分隔线是布局元素，翻页组整体不拆。
    void setButtonLayout(const QStringList &keys);
    QStringList buttonLayout() const;      // 当前生效顺序（默认时返回出厂表）
    bool hasCustomLayout() const { return !m_layoutKeys.isEmpty(); }
    // 自定义布局下被收进「更多」的 key（默认布局返回空，仍走 hiddenActionIds）。
    QStringList hiddenKeys() const;
    // 取证：按 key 取当前可见项的局部矩形（找不到返回空）。
    QRect itemRectFor(const QString &key) const;
    // 取证：可见项 key 序列，逗号分隔。
    QString buttonLayoutDump() const;

signals:
    void openClicked();
    void listClicked();
    void overviewClicked();
    // 总览内的「分组方式」入口（与「缩略图栏」同位置，按总览状态切换）
    void groupByClicked();
    void zoomInClicked();
    void zoomOutClicked();
    void zoomToggleClicked();   // 缩放胶囊：100% ↔ 适合窗口 循环切换
    void rotateLeftClicked();
    void rotateRightClicked();
    // 独立「无损保存」按钮（#6）：只写方向元数据、不重编码；不挂工具栏排序体系。
    void saveLosslessClicked();
    void fullscreenClicked();
    void lockToggled();
    void prevClicked();
    void nextClicked();
    void prev10Clicked();
    void next10Clicked();
    void prevFolderClicked();
    void nextFolderClicked();
    void pageRequested(int index);
    void pagePreviewRequested(int index);
    // 自定义布局里的普通命令按钮：key 交给宿主换算成已有命令，不新增命令体系。
    void commandRequested(const QString &key);
    // 已收进「更多」的命令集合需要弹菜单：宿主在此锚点上方弹出，内容由
    // hiddenActionIds() 决定。点击/键盘激活同一入口。
    void moreClicked(const QPoint &globalPos);
    // 档位变化（0 宽 / 1 中 / 2 窄）。宿主据此决定动图播放栏是否让位给「更多」。
    void tierChanged(int level);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    // 底栏内的右键由本栏自己消化：右键语义在 mousePressEvent 里按动作分发
    // （旋转顺时针 / 上一张·下一张跨 10 张），松开右键产生的 QContextMenuEvent
    // 不得冒泡到主窗口弹出画布右键菜单。
    void contextMenuEvent(QContextMenuEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
    void focusInEvent(QFocusEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    // 同 TopBar：底岛有键盘焦点时方向键用于按钮导航，不触发翻页快捷键。
    bool event(QEvent *event) override;

private:
    enum class Action {
        None, Open, List, GroupBy, Overview, ZoomOut, ZoomValue, ZoomIn,
        Rotate, SaveLossless, Fullscreen, Prev, PageSlider, PageValue, Next, Lock, More,
        Command, Separator
    };
    struct Item {
        Action action = Action::None;
        QRect rect;
        QString key;        // 自定义布局的语义 key（默认布局为空）
    };
    // 三档：宽 = 全部；中 = 缩放加减 + 倍率 + 上一张 + 下一张 + 页码 + 锁定 +
    // 更多（进度滑杆与总览/打开/旋转/全屏收进菜单）；窄 = 上一张 + 下一张 + 更多。
    // 翻页两键相邻且都在进度区左侧（Edge 窄档滑条排在其右）。
    enum class Tier { Wide, Medium, Narrow };

    QVector<Item> items() const;
    QVector<Item> itemsFor(Tier t, int trackWidth) const;
    QVector<Item> customItems(Tier t, int trackWidth) const;
    int customNaturalWidth(Tier t, int trackWidth) const;
    static Action actionForKey(const QString &key);
    Tier tier() const { return m_tier; }
    // 单档自然宽度（末项右缘 + 右内边距）。阈值 = 自然宽 + 左右各 24px 呼吸位。
    int naturalWidthFor(Tier t, int trackWidth) const;
    Tier resolveTier(int availableWidth) const;
    void recomputeWidth();
    int hitIndex(const QPoint &pos) const;
    void activate(Action action, Qt::MouseButton button, const QString &key = QString());
    void moveFocus(int step);
    void applyPageFromX(int x);
    int sliderPageFromX(int x) const;
    qreal sliderInset() const;
    void showCapsulePageWhileDragging();
    QString tipText(Action action) const;
    QString keyTip(const QString &key) const;
    bool sliderEnabled() const { return m_pageCount >= 2; }
    int clampedPage(int page) const;

    int m_hover = -1;
    int m_press = -1;
    bool m_dragging = false;
    bool m_overviewActive = false;
    bool m_groupingActive = false;   // 总览内已按日期/大小分组（按钮点亮）
    bool m_openPickerActive = false;  // 「打开」选择器存续期间本按钮保持 Filled
    QElapsedTimer m_previewClock;
    bool m_locked = false;
    bool m_weakened = false;
    bool m_savePending = false;   // #6：有待无损写回的几何变更
    int m_page = 1;              // 1-based 当前页
    int m_pageCount = 0;         // 0 = 未打开；1 = 单张（滑杆禁用）
    QPointF m_capsulePointer{-1, -1};
    int m_pressPage = 1;
    QString m_zoomText = QStringLiteral("100%");
    int m_zoomKind = 1;          // 0=自定义比例 1=原始 100% 2=适合窗口
    // 档位文字交叉淡化：胶囊宽度固定，只做内容淡化，不做伸缩。
    QString m_prevZoomText;
    QVariantAnimation *m_zoomFade = nullptr;
    int m_availableWidth = 2000;
    int m_preferredWidth = 0;
    int m_trackWidth = 188;
    // Edge 宽档整组（操作区 + 滑条）在满宽条内水平居中时的左移偏移（其余样式为 0）。
    int m_groupOffset = 0;
    Tier m_tier = Tier::Wide;
    Style m_style = Style::Floating;
    QStringList m_layoutKeys;   // 空 = 出厂布局
    mutable QStringList m_hiddenCache;   // 自定义布局下收进「更多」的 key
    bool m_tierResolved = false;
    ButtonFeedback *m_feedback = nullptr;
    TooltipHint *m_tip = nullptr;
    int m_focus = -1;
    bool m_keyboardFocus = false;
};

// ==================== GIF / MNG 播放控制栏（40px 胶囊，贴底栏上方居中） ====================
// 六个图标钮：首帧 / 上一帧 / 播放暂停 / 下一帧 / 末帧 / 复制当前帧；右侧一条细帧进度滑条。
// 「复制当前帧」只在动图播放栏出现（本栏本就只在可播多帧时显示），点击把当前显示帧
// 送进剪贴板，不写盘、不弹确认。
// 滑条只对当前动图的帧生效，与底栏文件进度条互相独立。总帧数未知（顺序模式
// MNG，frameCount()==0）时滑条与首尾帧钮禁用，上一/下一帧保留可用。
class PlayBar : public QWidget
{
    Q_OBJECT
public:
    explicit PlayBar(QWidget *parent = nullptr);

    // index 0-based；total=0 表示顺序模式帧数未知。playing = 当前是否自动播放。
    void setState(int index, int total, bool playing);
    int frameIndex() const { return m_index; }
    int frameTotal() const { return m_total; }
    bool playing() const { return m_playing; }
    bool sliderEnabled() const { return m_total >= 2; }
    bool canJumpEnds() const { return m_total >= 2; }
    int preferredWidth() const;

    // 取证探针：本地几何矩形（找不到返回空矩形）。
    QRect playButtonRect() const;
    QRect sliderRect() const;
    QString layoutDump() const;

signals:
    void firstClicked();
    void prevClicked();
    void playToggleClicked();
    void nextClicked();
    void lastClicked();
    // 复制当前帧（J-4）：由主窗口把「正在显示的那一帧」放进剪贴板。
    void copyFrameClicked();
    // 拖动松手：定位到目标帧（0-based），保持暂停；播放从该帧继续。
    void frameRequested(int index);
    // 拖动跟手预览：经过的帧即时上屏（Chrome 侧已节流），松手仍由 frameRequested 落一次。
    void framePreviewRequested(int index);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;

private:
    enum class Action {
        None, First, Prev, Play, Next, Last, CopyFrame, FrameSlider
    };
    struct Item {
        Action action = Action::None;
        QRect rect;
    };
    QVector<Item> items() const;
    int hitIndex(const QPoint &pos) const;
    QString tipText(Action action) const;
    int frameFromX(int x) const;
    void activate(Action action);

    int m_index = 0;
    int m_total = 0;
    bool m_playing = false;
    bool m_dragging = false;
    int m_pressFrame = 0;
    int m_hover = -1;
    int m_press = -1;
    QElapsedTimer m_previewClock;
    ButtonFeedback *m_feedback = nullptr;
    TooltipHint *m_tip = nullptr;
};

// ============================ 状态浮层 ============================
// 左下图片信息、右下图片序号；始终显示，不拦截鼠标。
class StatusOverlay : public QWidget
{
    Q_OBJECT
public:
    explicit StatusOverlay(QWidget *parent = nullptr);
    void setImageInfo(const QString &text);
    void setCounter(const QString &text);
    void clear();
    // 「用小字体显示 EXIF / 文件信息」：底部信息行 11px ↔ 10px。
    void setSmallFont(bool small);
    bool smallFont() const { return m_smallFont; }
    // 底部控制岛显示时把信息行抬到岛上方，避免被岛压住半行字。
    void setBottomInset(int inset);
    int bottomInset() const { return m_bottomInset; }

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QString m_info;
    QString m_counter;
    bool m_smallFont = false;
    int m_bottomInset = 0;
};

// ============================ 空状态 ============================
class EmptyState : public QWidget
{
    Q_OBJECT
public:
    explicit EmptyState(QWidget *parent = nullptr);
    // 首次打开的加载/失败反馈（连续翻页派单 §二）：画布还没有上一张图可顶时，
    // 空状态里直接给出「正在打开 …」或「无法打开 … 文件名 + 原因」。
    // 空文本隐藏该行；isError 用警示色。换图/重试由 MainWindow 调 setStatus("").
    void setStatus(const QString &text, bool isError = false);
    // 「打开」选择器对话框存续期间，空状态主按钮图标保持 Filled（2026-11-25 填充态跟随生命周期单）。
    void setOpenPickerActive(bool active);
    bool isOpenPickerActive() const { return m_openPickerActive; }
    // 取证探针：主按钮本地矩形。
    QRect openButtonRect() const;

signals:
    // 统一「打开」入口（2026-11-21）：一个按钮同时承担「选图片」与「选文件夹」，
    // 原 folderClicked 已随「打开文件夹」并入「打开」删除。
    void openClicked();

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    QRect primaryRect() const;
    int m_hover = -1;
    int m_press = -1;
    QString m_status;
    bool m_statusError = false;
    bool m_openPickerActive = false;
};

// ============================ 消息提示 ============================
class Toast : public QWidget
{
    Q_OBJECT
public:
    // 静态提示按语义取 Fluent 图标（2026-11-19 定稿）：
    // Info / Checkmark Circle / Warning / Error Circle。
    enum class Tone { Info, Success, Warning, Error };

    explicit Toast(QWidget *parent = nullptr);
    void showMessage(const QString &text, Tone tone = Tone::Info);
    // 取证探针：最近一次提示文本（空串 = 尚未提示）。
    QString lastMessage() const { return m_text; }
    // 通知位置（键 config/notify_corner，默认 true）：true=右下角，false=顶部居中。
    void setCorner(bool corner);
    // 父窗口尺寸变化时重算几何（applyChromeLayout 调用）。
    void reposition();

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QString m_text;
    Tone m_tone = Tone::Info;
    QTimer *m_timer = nullptr;
    bool m_corner = true;
};

// ==================== 冷开进度条 ====================
// #96 实测需求：超大图冷开 16–18 s 期间画布无图、无任何进度反馈。这里给一条
// 克制的胶囊进度：细轨道 + 百分比 + 一句状态文案，浮在画布下方居中。
// 只画不说：不抢焦点、不挡鼠标；切图 / 完成 / 失败 / 取消由调用方立刻 end()。
class ProgressPill : public QWidget
{
    Q_OBJECT
public:
    explicit ProgressPill(QWidget *parent = nullptr);
    void begin(const QString &text);   // 0% 出现
    void setProgress(int percent);     // 0..100（单调；只重绘不重排）
    void end();                        // 立刻隐藏（不淡出、不留残影）
    int progress() const { return m_percent; }
    QString text() const { return m_text; }

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QString m_text;
    int m_percent = 0;
};

// ==================== 左下角缩放浮标 ====================
class ZoomBadge : public QWidget
{
    Q_OBJECT
public:
    explicit ZoomBadge(QWidget *parent = nullptr);
    void showText(const QString &text);

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QString m_text;
    QTimer *m_timer = nullptr;
    QGraphicsOpacityEffect *m_opacity = nullptr;
    QPropertyAnimation *m_fade = nullptr;
};

} // namespace Chrome
