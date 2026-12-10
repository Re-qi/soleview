#pragma once

#include <QColor>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QGraphicsView>
#include <QHash>
#include <QImage>
#include <QMargins>
#include <QString>
#include <QTimer>

#include <memory>

#include "MinimapMath.h"
#include "SvgLoader.h"
#include "ZoomMotion.h"

class QGraphicsPixmapItem;
class QGraphicsRectItem;
class ITileSource;
class TiledImageItem;
class RhiCanvas;
class QLabel;
class QVariantAnimation;
class QWheelEvent;
class QMouseEvent;
class QKeyEvent;

// 图片画布：缩放 + 平移 + 适配窗口 + 裁剪选区。M0 用 QGraphicsView 实现；
// 后续 M1 接自绘高性能渲染（自定义 QWidget + 分块纹理）再替换。
class ImageCanvas : public QGraphicsView
{
    Q_OBJECT
public:
    explicit ImageCanvas(QWidget *parent = nullptr);
#ifdef Q_OS_WIN
    void enableGpuCanvas();
#endif

    // fitAfter=false 时不做适配，只装图（调用方随后自行 fit/setZoomMode），
    // 用于消除「setPixmap 内部 fit 一次 + setZoomMode 又 fit 一次」的双重计算。
    // fitAllowUpscale=true 只给「快帧预览」用：预览图（RAW 内嵌缩略图等）常小于
    // 视口，若还套「拉伸小图像」的 100% 上限就会先显示成小一圈、全图到达再弹大。
    // 该标志随本次装图生效并保留到下一次装图（窗口 resize 时沿用同一档）。
    void setPixmap(const QPixmap &pixmap, bool fitAfter = true, bool fitAllowUpscale = false);
    // 矢量图（SVG）专用：path 非空表示当前画面是矢量，intrinsicSize 是 SVG 自带
    // 像素尺寸（如 128×96）。设置后 100% 按 intrinsicSize 算，pixmap 只是更高分辨率
    // 的栅格化结果（通过 devicePixelRatio 折算回逻辑尺寸）；缩放落点 160ms 后若目标
    // 像素超过当前栅格，会按 natural × zoom × DPR 重新栅格化并原地替换，保持清晰。
    // 非 SVG 传空 path + 空 size，恢复位图原有的 100% / DPR 语义。
    void setVectorSource(const QString &path, const QSize &intrinsicSize);
    QSize logicalSourceSize() const { return m_logicalSourceSize; }
    QSize sourceRasterSize() const;
    int vectorRasterCount() const { return m_vectorRasterCount; }
    bool vectorRasterPending() const { return m_vectorRasterPending; }
    // S3a：把下一次 setPixmap/setPixmapPreservingView 装成瓦片项而不是整图位图。
    // 只由 MainWindow 在原生分块 TIFF 打开路径调用；普通图不触碰。
    // orientation：EXIF/TIFF 方向 1..4（2/3/4 用项目变换表达，像素不动）。
    void setPendingTiled(const std::shared_ptr<ITileSource> &engine, const QSize &sourceSize,
                         int orientation = 1);
    // 有挂着未消费的 pending 瓦片源（下一次 setPixmap 会装成瓦片项）。
    bool pendingTiledActive() const { return bool(m_pendingTiled); }
    // 直接安装（内部使用；pending 路径也会走这里）。overview 只做垫底总览。
    void setTiledImage(const QPixmap &overview, const std::shared_ptr<ITileSource> &engine,
                       const QSize &sourceSize, bool fitAfter = true, int orientation = 1);
    void setTileRequestsEnabled(bool enabled);
    // 「翻页效果」：从当前 pixmap 过渡到新 pixmap。mode 0 无 / 1 淡入淡出 /
    // 2 Alpha 滑动 / 3 滑动；时长固定 140ms。只在翻页路径调用，滑块跟手预览
    // 与平滑缩放不经过这里。
    void setPixmapAnimated(const QPixmap &pixmap, int mode, bool fitAfter = false);
    // 旋转/翻转等原地替换：保持当前缩放与视口中心（anchorNorm 为新图中要占据
    // 视口中心的归一化坐标），避免转完后图像跳位或被重新适配。
    void setPixmapPreservingView(const QPixmap &pixmap, const QPointF &anchorNorm,
                                 qreal zoom, bool fitWindow, bool fitWidth);
    // 视口中心落在当前图片内的归一化坐标（0..1），无图时返回 (0.5, 0.5)
    // 同尺寸只更新位图，原样保留视口与叠加层。animated=true 跳过重采样。
    // 尺寸变化时保留图内视口中心、当前倍率和适配模式。
    void replacePixmapInPlace(const QPixmap &pixmap, bool animated = false);
    QPointF viewCenterNormalized() const;
    QRect imageViewportRect() const;
    // K3 T4：视口预热用只读几何（原图像素坐标 + 当前有效倍率）。
    QRectF visibleSceneRect() const
    {
        return mapToScene(viewport()->rect()).boundingRect();
    }
    qreal effectiveZoom() const { return transform().m11(); }
    // A9：warm 必须先于 showImage，但块要按「showImage 落定后」的视口算。
    // viewportSize 供 MainWindow 只读预测目标倍率（不改画布状态）。
    QSize viewportSize() const { return viewport()->size(); }
    void centerImageAt(const QPointF &normalized);
    void clear();

    // K3 §12.2 切源保视口：缩放模式与视口快照。
    enum class ZoomMode { Fit, OneToOne, Manual };
    struct ViewportSnapshot {
        qreal scale = 1.0;                 // view->transform().m11()
        QPointF centerNorm{0.5, 0.5};       // 视口中心在原图 item 内的归一化坐标；(-1,-1)=不可用
        ZoomMode mode = ZoomMode::Fit;
        // §12.2：捕获时 item 几何宽度（overview 态约 2048）。QGraphicsView::scale()
        // 是场景单位，装源后几何变 32000，必须按几何比换算才能保持视觉尺度连续。
        qreal oldGeomWidth = 0.0;
    };
    // 视觉尺度连续换算（纯函数、单测可直调）：scaleAfter = scale × oldW/newW。
    // 几何非法时返回 fallbackScale（降级保当前 transform，绝不 fitInView）。
    static qreal visualScaleAfterRestore(qreal scale, qreal oldGeomWidth,
                                         qreal newGeomWidth, qreal fallbackScale)
    {
        if (scale <= 0.0 || oldGeomWidth <= 0.0 || newGeomWidth <= 0.0) {
            return fallbackScale;
        }
        const qreal ratio = oldGeomWidth / newGeomWidth;
        return ratio > 0.0 ? scale * ratio : fallbackScale;
    }
    // 首屏 fit 后写基线、清 pending；装图链路末尾由 MainWindow 调用。
    void noteFitBaseline();
    ViewportSnapshot fitBaseline() const { return m_fitBaseline; }
    // 阈值：mode != Fit 或 |Δscale| > 1% 或 |ΔcenterNorm| > 0.5% 即判手动调整。
    bool userAdjustedSince(const ViewportSnapshot &base) const;
    // 命中手动调整则写快照 + 置 pending，供 installTiled 恢复；返回是否命中。
    bool armViewportRestoreIfAdjusted();
    // A9：arm 后待恢复的快照（供 MainWindow 预测 showImage 落定后的视口）。
    ViewportSnapshot pendingRestoreViewport() const { return m_viewportToRestore; }
    // 冒烟只读/模拟钩子（仅 --smoke 路径调用，不参与产品行为）。
    QString viewStateDump() const;
    void smokePanBy(int dx, int dy);

    void setSmooth(bool on);
    // 插值算法："bilinear"(0) / "bicubic"(1) / "lanczos"(2)。bicubic 走 GPU 平滑，
    // lanczos 在缩小显示时按目标尺寸做一次高质量重采样（原版标注「慢，高品质」）。
    enum InterpMode { InterpBilinear = 0, InterpBicubic = 1, InterpLanczos = 2 };
    void setInterpolationMode(int mode);
    int interpolationMode() const { return m_interp; }
    // 「使用强锐化滤镜」（键 imageproc/strong_sharpen，默认关）：Lanczos 且缩小到
    // 100% 以下时走锐化核。切换点由 MainWindow::applyLiveSetting 即时下发：作废
    // 采样记账并立刻按新值重算一次，不再等下一次开图（批次04 #20）。
    void setStrongSharpen(bool on);
    bool strongSharpen() const { return m_strongSharpen; }
    // 原版「拉伸小图像」：关（默认）时小于窗口的图保持 100% 不放大
    void setStretchSmall(bool on);
    bool stretchSmall() const { return m_stretchSmall; }
    // 滚轮上下 / 中键单击与拖动已独立映射（翻页批次 2）：画布在事件里现读
    // Config::wheelUpAction / wheelDownAction / middleClickAction / middleDragAction，
    // 设置改动下次触发即生效，不再需要运行态 setter。

    // 显示器 ICC（SDR 验证版，翻页批次 2）：开关/跨屏后按当前屏幕 profile
    // 重转当前画面（源 pixmap 保持 sRGB，只换显示项）。
    void reapplyMonitorIcc();
    // 「图片大于窗口时显示图片顶部」（键 imageproc/align_top_when_large，默认开）：
    // 适合宽度 / 原始大小两种模式下图片高度超出视口时，开=滚到顶，关=垂直居中。
    // 适合窗口模式图片恒不超出视口，该开关在那条路径上无可观测差异。
    void setAlignTopWhenLarge(bool on) { m_alignTopWhenLarge = on; }
    bool alignTopWhenLarge() const { return m_alignTopWhenLarge; }
    // 设置页切换点（批次04 #23）：改值并当场重排当前画面——开＝大图滚到顶，
    // 关＝大图垂直居中；没有图或图不高于视口时只记住新值，下一次适配按它走。
    void applyAlignTopWhenLargeLive(bool on);
    // 双击最大化/还原开关（设置页「双击最大化 / 还原」）：开启时边缘单击翻页
    // 延迟 220ms 等第二击，收到双击就取消翻页只做最大化；关闭时边缘单击零延迟。
    void setDoubleClickMaximizeEnabled(bool on) { m_dblClickMaximize = on; }
    void setContentMargins(const QMargins &margins);

    // 画布外观（设置页「背景颜色 / 边框颜色 / 不显示侧边箭头」）。
    // setBackgroundColor 必须同时改 backgroundBrush 与 stylesheet：QGraphicsView
    // 的 stylesheet 优先级高于 brush，只改一处画布底色不会变。
    // —— 第 18 期起暂无 UI 入口（下线），能力保留 ——
    void setBackgroundColor(const QColor &color);
    // —— UI-001 §3.8 全画布背景（M-05）：棋盘/纯色二选一，颜色随主题 ——
    // kind 取 UiStyle::canvas::Backdrop；铺满整个视口（绘制层先画背景再画
    // 图片），棋盘 tile 固定在视口逻辑坐标，不随缩放/平移变化。同值重调
    // 也会按当前主题重取令牌色并重绘（主题切换后 MainWindow 调它刷新）。
    void setCanvasBackdrop(int kind);
    int canvasBackdrop() const { return m_backdrop; }
    // 透明图像阴影（UI-001 §3.8.3）：开关默认关，仅对带 Alpha 的 32 位透明
    // 图片生效（eligible 由 MainWindow 按当前图是否为 GIF 判定，GIF 恒不画）。
    // 阴影按图片最外层矩形（场景外接框）在图片下方绘制，主题令牌决定颜色
    // 与模糊半径；只属于屏幕预览层，导出链路不走画布绘制，天然隔离。
    void setImageShadowEnabled(bool on);
    void setImageShadowEligible(bool eligible);
    // 「显示透明区域」（UI-001 §3.8 返工三控件之二）：开启时纯色模式下在
    // 图片矩形内为透明像素铺指示棋盘；关闭时透明像素直接透出全画布背景。
    // 棋盘模式下全画布棋盘本身连续透出，该开关视觉上无差异（与果核一致）。
    void setShowTransparency(bool on);
    // 空图恢复纯色。图片按可见场景区拉伸铺满，画在图像下方、纯色之上；
    // 不进入 QGraphicsScene，不参与缩放/旋转。暂无 UI 入口（第 18 期下线），能力保留。
    void setBackgroundImage(const QImage &image);
    // 视口 1px 内沿描边；color 无效（默认）时不画，保持原来的无边框观感。
    // 暂无 UI 入口（第 18 期下线），能力保留。
    void setBorderColor(const QColor &color);
    // false：两支 SideArrow 一律不显示，但 edgeTurnDelta 的命中矩形保留，
    // 悬停两侧仍出鼠标手型、点击两侧仍翻页——只是没有箭头这个视觉提示。
    void setSideArrowsEnabled(bool on);
    bool sideArrowsEnabled() const { return m_sideArrowsEnabled; }

    // 鸟瞰图（B2）：仅当图片溢出视口时显示在画布右下角；支持点击/拖动定位。
    void setMinimapEnabled(bool on);
    bool minimapEnabled() const { return m_minimapEnabled; }
    void setMinimapBottomInset(int px);
    bool minimapVisible() const;
    QRect minimapRect() const;
    QRectF minimapHighlightRect() const;
    bool navigateMinimapNormalized(qreal nx, qreal ny);

    void fitToWindow();
    void fitToWidth();                    // 浏览模式 2：按图宽缩放，垂直可滚
    void zoomIn();
    void zoomOut();
    void zoomActual();
    qreal zoom() const { return m_zoom; }
    qreal targetZoom() const { return m_zoomMotion.active ? qreal(m_zoomMotion.target) : m_zoom; }
    bool isZoomAnimating() const { return m_zoomMotion.active; }
    void setZoom(qreal zoom);
    // 以 anchorViewportPt（视口坐标）为锚点应用缩放，进入手动模式且不触发 Fit。
    // 滚轮用鼠标位置，按钮/键盘/滑杆用视口中心。
    void applyZoomAt(qreal zoom, const QPoint &anchorViewportPt);
    bool isFitToWindow() const { return m_fitToWindow; }
    bool isFitToWidth() const { return m_fitWidth; }

    // ↑/↓（原版「上移/下移」）：按视口高度比例滚动，边界由滚动条自己钳制。
    // 画面小于视口（适应窗口）时没有可滚动范围，等于不动。
    void scrollVerticallyBy(qreal fraction);

    // ←/→ 同语义的水平版本（「仅方向键滚动」模式用）：按视口宽度比例滚动，
    // 边界同样交给滚动条钳制；无可滚动行程时不动。
    void scrollHorizontallyBy(qreal fraction);

    // 裁剪模式：进入后左键拖拽画选区，selectionRect() 返回图像像素坐标
    void setCropMode(bool on);

    // 按**当前真实光标位置**重算侧边箭头显隐/光标形状。换图、Resize、缩略图
    // 开合、全屏进出、裁剪切换、show/enter 时鼠标不动也要刷新，统一走这里。
    void refreshEdgeHover();
    bool cropMode() const { return m_cropMode; }
    QRect selectionRect() const;
    void clearSelection();

    // 空态风车 logo（原版画布中央灰色 4 菱形）
    void setLogoVisible(bool on);

signals:
    void gpuCanvasFailed(const QString &reason);
    // 任何缩放来源（滚轮/按钮/适配模式）变更后发出，供控制栏滑条与浮标联动
    void zoomChanged(qreal zoom);
    // 画布两侧 40px 箭头带内「点击」（位移 <3px、按压 <300ms）翻页：
    // -1 = 上一张 / +1 = 下一张。首尾行为由 MainWindow 走 onPrev/onNext
    // 复用 config/edge_action，不在这里另写一套。
    void edgeTurnRequested(int delta);
    // 中键「点击」（位移 <3px、按压 <300ms，与左侧箭头带同一套阈值）：
    // 派发 config/mouse/btn_middle_click 映射的动作（默认 fullscreen）。
    // 按住拖动由 btn_middle_drag 独立控制（默认 pan），不走点击派发。
    // 左键双击（开启双击最大化时）：请求窗口最大化/还原。边缘双击会先取消
    // 220ms 内挂起的单击翻页（见 mouseReleaseEvent / mouseDoubleClickEvent）。
    void doubleClickRequested();
    // 鼠标按键映射（C9~C12）：右键 / XButton1 / XButton2 在按下时派发，
    // 左键在松手且判定为「点击」时派发（拖动平移不受影响）。
    // action 取 SettingsDialog 的动作表（next / prev / zoom_in / ...）。
    void mouseActionRequested(const QString &action);
    // 画布平移（左键拖动 / 中键拖动）起止：底部控制岛据此弱化，不隐藏。
    void panStateChanged(bool panning);

protected:
    // 视口 1px 内沿边框：基类画完图像后直接描一圈，与 scene 缩放/平移无关
    void paintEvent(QPaintEvent *event) override;
    // 背景图（设置页「更改默认背景图片」）画在纯色之上、图像之下
    void drawBackground(QPainter *painter, const QRectF &rect) override;
    // §3.8 棋盘 tile（按 DPR 预渲染）与透明图像阴影缓存（低分辨率预模糊）
    void rebuildCheckerTile(bool indicator = false);
    void rebuildShadowCache(const QRectF &projected, bool light);
    // 翻页过渡画在场景最上层而不是 paintEvent 里另起 QPainter：后者与
    // QWidget::grab 的渲染画笔画到同一 viewport 会冲突（截图抓不到过渡）。
    void drawForeground(QPainter *painter, const QRectF &rect) override;
    void wheelEvent(QWheelEvent *event) override;
    // 画布不消费导航键：QGraphicsView/QAbstractScrollArea 默认会把方向键吃掉做滚动，
    // 事件就传不到 MainWindow::keyPressEvent。这里统一 ignore() 冒泡。
    // 注意不能用 setFocusPolicy(NoFocus) 一刀切——裁剪模式还要靠画布收 Esc。
    void keyPressEvent(QKeyEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void scrollContentsBy(int dx, int dy) override;

private:
#ifdef Q_OS_WIN
    bool syncGpuCanvas();
    RhiCanvas *m_rhiCanvas = nullptr;
    bool m_gpuAnimationFrame = false;
    // #96 补充条款 1：单边超显卡纹理上限的 1:1 整图只软绘，不打 renderFailed。
    // 该标志只用于「每张图只记一条探针」，不参与渲染决策。
    bool m_gpuTextureLimitWarned = false;
#endif
    // 把场景点重新对回指定的视口点（用于边距/缩放变化后还原缩放锚点）
    void keepScenePointAt(const QPointF &scenePt, const QPoint &viewportPt);
    void applyZoomAtInternal(qreal zoom, const QPoint &anchorViewportPt, bool deferSampling);
    void animateZoomBy(qreal factor, const QPoint &anchorViewportPt);
    void stopZoomAnimation();
    void stepZoomAnimation();
    // Lanczos：缩小显示时按目标尺寸重采样一次，用 devicePixelRatio 保持逻辑尺寸
    // 不变（scene 几何、fit/center/归一化锚点全都不受影响），只提高采样质量。
    // 重采样本身跑在 DecodeService 共享工作池的 InteractiveFast 车道（见 SamplingTask），
    // GUI 线程只投任务和应用结果；refreshSampling() 只对「拖窗口」保留 150ms 收尾闸门。
    void refreshSampling();
    void doRefreshSampling();
    // SVG 重栅格化：缩放落点 → 算目标 → 后台栅格化 → 校验代次后原地换图。
    void scheduleVectorRaster();
    void startVectorRaster(qreal zoom, const QSize &target);
    void applyVectorRaster(quint64 generation, const QString &path, const QImage &image,
                           const QSize &target, qint64 baseKey);
    // 给 SVG 的栅格位图补 devicePixelRatio，使其逻辑尺寸回到 intrinsic size。
    QPixmap adaptVectorPixmap(const QPixmap &src) const;
    // 投后台任务 / 校验并应用回来结果 / 让已上屏与在飞结果一起作废。
    void startPendingSample();
    void applySampleResult(quint64 generation, QImage result, const QSize &target,
                           qint64 sourceKey, int interp, bool sharp);
    void invalidateSampling();
    // 等后台结果期间顶画面的廉价帧（长边 1600 的快速缩小版，按源图缓存）。
    QPixmap samplingPreview();
    class SamplingTask;
    // fit/fitWidth 的纯几何部分（resetTransform+scale+flags+centerOn+emit），
    // 与 fitToWindow()/fitToWidth() 共用；resizeEvent 拖动期只调这里不算采样。
    void fitToWindowGeom();
    void fitToWidthGeom();
    // 场景矩形收口：图片矩形四周各加 2 倍视口 padding，fit 态也有滚动行程
    // → 打开即可拖、可拖出边界。m_item 始终保持 (0,0) 起，pad 只在 sceneRect。
    void updateSceneRect();
    // 「图片大于窗口时显示图片顶部」：高于视口时滚到顶（fit / 100% 适配路径共用）
    void applyAlignTopIfLarge();
    // 长图轴锁（D2）：当前图满足「高/宽 ≥ 2.5 且纵向溢出视口」时返回 true。
    // 尺寸取 pixmap 的 deviceIndependentSize，旋转已在 MainWindow 落到 pixmap 上，
    // 所以 90° 后高宽互换，这里判的永远是当前显示方向；全览（纵向不溢出）即失效。
    bool longStripLock() const;
    // 把横向滚动条钉在图片水平中心：padding 对称，滚动条中点即图像中心。
    void pinHorizontalCenter();
    // 侧边翻页箭头带：命中判定 + 悬停光标/箭头显隐。pos 为视口坐标，
    // 与图片缩放无关；左带被缩略图面板压缩时随视口边距自动右移。
    int edgeTurnDelta(const QPoint &pos) const;
    void updateEdgeHover(const QPoint &pos);
    void placeEdgeArrows();

    // 矢量重栅格化：只有 m_vectorPath 非空时启用。gen/key 双校验保证换图或
    // 连续缩放后迟到的后台结果不会盖掉当前画面（单飞 + latest-wins）。
    QString m_vectorPath;
    QSize m_logicalSourceSize;
    SvgLoader::SvgRasterGate m_vectorGate;
    quint64 m_vectorGeneration = 0;
    qint64 m_vectorBaseKey = 0;
    int m_vectorRasterCount = 0;
    bool m_vectorRasterPending = false;
    QFutureWatcher<QImage> *m_vectorWatcher = nullptr;

    // §12.2 切源保视口状态：首屏 fit 基线 + 装源前捕获的待恢复快照。
    ViewportSnapshot m_fitBaseline{};
    bool m_hasFitBaseline = false;
    bool m_restoreViewportPending = false;
    ViewportSnapshot m_viewportToRestore{};
    ZoomMode m_zoomMode = ZoomMode::Fit;

    QGraphicsPixmapItem *m_item = nullptr;
    TiledImageItem *m_tiledItem = nullptr;   // 非空 = 当前处于 S3a 瓦片模式
    // 每次 installTiled 递增：作为 GPU 瓦片显存缓存的换源 token，
    // 保证新源绝不复用旧源的瓦片纹理，也是 rhi-tiled-frame 的一次性打点键。
    quint64 m_tiledSourceSeq = 0;
    std::shared_ptr<ITileSource> m_pendingTiled;
    QSize m_pendingTiledSize;
    int m_pendingTiledOrientation = 1;
    QMetaObject::Connection m_tileConn;
    void installTiled(const QPixmap &overview, const std::shared_ptr<ITileSource> &engine,
                      const QSize &sourceSize, bool fitAfter, int orientation);
    // §12.2：捕获/检测/恢复视口。restoreViewport 只赋回 transform + centerOn，
    // 绝不调用 fitInView；口径不一致或 centerNorm 取不到时保持当前比例与中心。
    ViewportSnapshot captureViewport() const;
    void restoreViewport(const ViewportSnapshot &snap);
    void noteZoomMode(ZoomMode m) { m_zoomMode = m; }
    // 当前显示的逻辑尺寸：普通图 = pixmap.dpr 尺寸；瓦片图 = 原图像素尺寸。
    QSizeF imageDisplaySize() const;
    QImage m_backgroundImage;   // 空 = 只用纯色背景
    // 翻页过渡：m_transPixmap 是上一张的屏幕位图，进度 0→1 画在视图最上层
    QPixmap m_transPixmap;
    QRectF m_transSceneRect;
    qreal m_transProgress = 1.0;
    int m_transMode = 0;
    QVariantAnimation *m_transAnim = nullptr;
    QGraphicsRectItem *m_rubber = nullptr;
    QLabel *m_logo = nullptr;
    QPoint m_lastPan;
    QPointF m_origin;
    bool m_panning = false;
    bool m_selecting = false;
    bool m_fitToWindow = true;
    // 本次装的是「快帧预览」：fit 不受「拉伸小图像」的 100% 上限约束，
    // 保证预览尺寸与随后的全图 fit 尺寸一致（否则全屏/大窗口下会先小一圈再弹）。
    bool m_fitAllowUpscale = false;
    bool m_fitWidth = false;
    bool m_cropMode = false;
    bool m_smooth = true;
    bool m_stretchSmall = false;
    bool m_alignTopWhenLarge = true;   // 图片大于窗口时显示图片顶部（默认开）
    bool m_strongSharpen = false;      // 使用强锐化滤镜（Lanczos 缩小重采样时生效）
    bool m_resizeBurst = false;  // 窗口边界拖动进行中（resizeEvent 置位，收尾定时器复位）
    bool m_sideArrowsEnabled = true;   // 侧边箭头开关（关=不显示但仍可点）
    QColor m_backgroundColor;    // 画布底色（brush 与 stylesheet 同步维护）
    QColor m_borderColor;        // 视口内沿描边色，无效值=不画
    // UI-001 §3.8：全画布背景材质 + 透明图像阴影（颜色都从 UiStyle::canvas::
    // 按当前主题现取，不缓存 QColor，主题切换后重绘即生效）
    int m_backdrop = 0;                 // UiStyle::canvas::Backdrop（0=棋盘 1=纯色）
    bool m_showTransparency = true;     // 「显示透明区域」开关（默认开）
    bool m_shadowOn = false;            // 「图片阴影」开关（默认关）
    bool m_shadowEligible = false;      // 当前图非 GIF（MainWindow 按路径判定）
    QPixmap m_checkerTile;              // 棋盘 tile（按 DPR 预渲染，保证边缘清晰）
    qreal m_tileDpr = 0.0;              // tile 对应的 devicePixelRatio（变了就重铺）
    QImage m_shadowCache;               // 预模糊的阴影图（外扩 margin，含主题 alpha）
    QRectF m_shadowCacheRect;           // 缓存对应的场景外接框
    bool m_shadowCacheLight = false;    // 缓存生成时的主题（变了就重建）
    int m_interp = InterpBicubic;
    QPixmap m_sourcePixmap;      // 未经 Lanczos 预处理的原图，缩放变化时按它重算
    // 显示器 ICC SDR 验证版：sRGB 显示图 → 当前屏幕 profile（ACM 开启的
    // 屏幕跳过，避免与系统合成转换叠加）。非 Windows / 开关关 = 原样返回。
    QPixmap toMonitorSpace(const QPixmap &src) const;
    // P0-b：显示器 profile 转换结果位图缓存。键含屏幕标识 + profile 路径/修改时间 +
    // 源图 cacheKey；首屏/换屏/profile 变化/换图都不会取到错帧。toMonitorSpace 为 const，
    // 缓存置 mutable。
    mutable QHash<QString, QPixmap> m_monitorFrameCache;
    QImage m_sourceImage;        // 与 m_sourcePixmap 同源（隐式共享），后台线程只读重采样
    QPixmap m_previewPixmap;     // 廉价预览帧：等采样结果时顶画面，避免重绘几十 MP 原图
    qint64 m_previewSourceKey = 0;   // 预览帧对应的原图 cacheKey（换图就重建）
    QSize m_samplingSize;        // 已上屏结果的目标像素尺寸（相同就跳过重算）
    qint64 m_samplingSourceKey = 0;  // 已上屏结果对应的原图 cacheKey
    int m_samplingInterp = -1;       // 已上屏结果对应的插值档
    bool m_samplingSharp = false;    // 已上屏结果对应的强锐化态
    quint64 m_sampleGeneration = 0;  // 每次启动/失效自增，旧任务凭它作废
    bool m_sampleRunning = false;    // 是否有任务在跑（单飞）
    qreal m_zoom = 1.0;
    // 平滑缩放动画（D1）：log-space 匀速叠加引擎 + 60Hz 定时器；拖动/切图/重置时即停。
    ZoomMotion::State m_zoomMotion;
    QTimer m_zoomTimer;
    QElapsedTimer m_zoomClock;
    QPointF m_zoomAnchorScene;
    QPoint m_zoomAnchorWindow;
    // 长图首次装图时的一次性意图：由 fitToWindowGeom 消费成一次 fitToWidth，
    // 让条漫从「适合宽度」起读。用户随后主动选「适合窗口」不会再被改写。
    bool m_pendingLongStripFitWidth = false;
    // 交互收尾定时器：拖动连续缩放停止 150ms 后补做一次重采样（单发）
    QTimer m_sampleFlush;
    // 左键按下记账：松手时「位移 <3px 且 <300ms 且在箭头带内」才算点击翻页，
    // 其余仍是 ScrollHandDrag 拖拽平移
    QElapsedTimer m_pressClock;
    QPoint m_pressPos;
    bool m_pressTracked = false;
    // 中键按下记账：与左键那套分开，互不干扰。松手时「位移 <3px 且 <300ms」
    // 判定为单击（切全屏），否则算拖动平移。m_item 为空 / 裁剪模式不记。
    QElapsedTimer m_midPressClock;
    QPoint m_midPressPos;
    bool m_midPressTracked = false;
    bool m_panSignalActive = false;   // 已发 panStateChanged(true)，保证成对发出 false
    bool m_dblClickMaximize = false;    // 双击最大化开关（applyRuntimeSettings 下发）
    // 中央单击「待判」：当左键映射为翻页类动作且双击最大化开启时，中央单击不立即派发，
    // 暂存动作并等系统双击间隔；若间隔内收到中央双击则取消待判改走最大化，避免一次双击
    // 既翻一页又最大化。侧边热区与「双击最大化关闭」时仍即时派发，不延迟。
    QTimer m_pendingActionTimer;
    QString m_pendingAction;
    class SideArrow;
    SideArrow *m_arrowPrev = nullptr;   // 悬停带内 160ms 淡入，纯视觉不接鼠标
    SideArrow *m_arrowNext = nullptr;
    class Minimap;
    Minimap *m_minimap = nullptr;
    bool m_minimapEnabled = true;
    int m_minimapBottomInset = 14;
    void updateMinimap();
    void placeMinimap();
};
