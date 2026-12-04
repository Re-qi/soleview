#pragma once

#include <QDateTime>

#include <atomic>
#include <memory>
#include <QHash>
#include <QImage>
#include <QList>
#include <QPair>
#include <QPointer>
#include <QString>
#include <QWidget>

#include "UiStyle.h"   // hud:: 材质令牌用于成员默认值
#include "ImagePerf.h"
#include "FileMetaProbe.h"

class QCheckBox;
class QGridLayout;
class QLabel;
class QPushButton;
class QVBoxLayout;
class QFrame;

class HistogramView;
class HudBackdrop;
class HudEffect;
class WrappingLabel;
class PageSegments;
class PerfBar;

// 图片信息 HUD（左上覆盖层，Tab-HUD 设计定稿 2026-11-13）。
// 结构：30px 标题栏（「图片信息」+ 右侧 28×28 复制/关闭）→ 28px 两段式分段控件
//       （信息｜性能，#67）→ 信息页键值 grid（键列 76、列间 8、行框 18、行间 2；
//       组间 4+1px 细分隔+4；有值才显示，长值 WrapAnywhere 换行读全，Tooltip/复制
//       保留全文）→ GPS 行下「在地图中查看」中性文字链接 → 底部可折叠直方图。
//       「性能」页展示真实加载链路耗时（PerfProbe 阶段时间戳）与进程资源占用，
//       不改变信息页任何内容与顺序；切换只改可见性。
// 材质：固定深色（亮暗主题同套）。磨砂材质开（config/ui/blur_material）时背板
//       实时采样画布做 ~20px 模糊 + #212121@91% 染色；关/不可用时回退 #242424
//       实底。外圆角 12、1px 白 16% 边界，阴影经 HudEffect（下 5 / 模糊 18 / 强度随主题）。
// 动效：开 110ms（透明度 0→1、缩放 0.99→1，原点左上）；关 85ms 仅淡出；
//       系统减少动效时直接切换。HudEffect 常驻（静息时只画阴影）。
// 交互：非模态浮层，画布焦点保留；Esc 优先关闭由 MainWindow::keyPressEvent 分支；
//       应用失活由 MainWindow::onActivationChanged 调 hideNow()。
// 布局：宽度自适应 [314, 340]，确需扩宽 ≤440 且受 MainWindow 下发的可用宽约束；
//       位置（含全屏贴顶）由 MainWindow::applyChromeLayout 决定，不参与
//       updateCanvasInsets，不挤压画布。
class MetadataPanel : public QWidget
{
    Q_OBJECT
public:
    explicit MetadataPanel(QWidget *parent = nullptr);

    // knownBytes / knownModified：包内条目没有磁盘 stat 可读，由调用方（ArchiveStore）
    // 从 zip 中央目录注入；knownBytes < 0 表示走 QFileInfo（普通文件路径）。
    void showImage(const QString &path, const QImage &image,
                   qint64 knownBytes = -1, const QDateTime &knownModified = QDateTime(),
                   const QSize &declaredSize = QSize());

    // 与信息浮层同源的键值文本（多行，组间空行）；供「复制 EXIF 数据」使用，
    // 口径与浮层「复制参数」按钮完全一致，不另搞一套字段。
    QString copyText();

    // #53：内容代次失效（目录监视事件 / 外部覆盖）。丢掉已缓存的元数据并推进代次，
    // 浮层可见时立刻按新代次重建（后台重取）；在飞的旧代次结果回来会被丢弃。
    void invalidateFileMeta();

    // 「用小字体显示 EXIF / 文件信息」：键值行 12px ↔ 10px。切换后按最近一次
    // showImage 的入参重建 grid，宽度与折行随之更新。
    void setSmallFont(bool small);
    // 当前字号档位（SET-02 即时预览：设置页开窗时快照运行态用）
    bool smallFont() const { return m_smallFont; }

    // 背板采样源（画布视口）：磨砂开时对它做区域渲染 + 模糊
    void setBackdropSource(QWidget *canvasViewport);

    // 可用宽度约束（MainWindow 按「窗口宽 - 左边距 - 右侧余量」下发）
    void setAvailableWidth(int w);

    // 显隐语义（Tab/关闭按钮/Esc/失焦统一走这三条路径）：
    //   showHud()  显示并播 110ms 开启动效（减少动效时直接显示）
    //   dismiss()  动画关闭（85ms 淡出）+ 发 closed 同步菜单勾选
    //   hideNow()  失活等场景直接隐藏（无动画）+ 发 closed
    void showHud();
    void dismiss();
    void hideNow();
    // 关闭动画进行中（report 的 hud= 字段用它判定，85ms 窗口内不算可见）
    bool isClosing() const { return m_closing; }
    bool histFolded() const;

    // 主题切换后重装面板局部 QSS（磨砂设置也可能变了，背板一并重采样）
    void refreshThemeStyle();

    // 验收探针：把面板各层 sizeHint/实际高度写到文件（smoke 命令 metadump）
    void dumpHeights(const QString &path, const QString &tag = QString()) const;

    // 验收探针：直方图折叠开关（smoke 命令 histtoggle 触发 click）
    QPushButton *m_histToggle = nullptr;
    // 验收探针：复制参数按钮（smoke 命令 hudcopy 触发 click，验证真实剪贴板动作）
    QPushButton *m_copyBtn = nullptr;

    // —— 性能页（Issue #67）——
    // 0 = 信息页（原布局原样），1 = 性能页。切换只改可见性，不重建信息页内容。
    int page() const { return m_page; }
    void setPage(int index);
    // 段位命中区（面板坐标）：与 HdrPanel 同口径，冒烟探针按它发真实点击。
    QRect segmentGeometry(int index) const;
    // 验收探针：按 segmentGeometry 命中区发真实按下/松开（与鼠标点击同一链路）。
    void clickSegment(int index);
    // 性能数据（MainWindow 在装图完成/重测完成后下发；真实埋点，不估算）。
    void setPerformance(const ImagePerf::Snapshot &snapshot);
    bool perfSampling() const { return m_perfOn; }
    // 验收探针：把当前页、分段几何、各项文本与状态写盘（格式 key=value）。
    QString perfProbeText() const;
    QPushButton *m_perfClearBtn = nullptr;
    QPushButton *m_perfRetestBtn = nullptr;
    QCheckBox *m_perfSwitch = nullptr;

signals:
    void closed();
    void copied();   // 复制参数成功（MainWindow 负责 toast 反馈）
    void heightChanged();   // 直方图折叠/展开改了内容高度（MainWindow 重排浮层几何）
    // 性能页真实动作：清理主帧缓存 / 绕过缓存重新解码 / 采集开关变化。
    void clearCacheRequested();
    void retestRequested();
    void perfSamplingChanged(bool on);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    void buildUi();
    void buildPerfPage();
    void applyPerfTheme();
    void syncPageVisibility();
    void renderPerformance();
    QString routeText(ImagePerf::Route route) const;
    void ensureContent();
    void clear();
    void rebuildGrid();
    struct Row {
        QString key;
        QString value;
        bool strong = false;   // 文件名 600 字重
    };
    void addGroup(const QList<Row> &rows);
    void addGroupGap();
    void finishLayout();   // 组装完 grid 后算宽度/行高
    void updateHeights();   // 确定性总高：键值 grid + 标题栏 + 直方图逐项求和
    void renderHistogram(const QImage &image);
    void updateFocusProperty(QObject *watched, QEvent *event);

    QStringList m_copyLines;     // 与界面行序一致的「键: 值」文本（组间为空行）

    QWidget *m_body = nullptr;
    QVBoxLayout *m_bodyLayout = nullptr;
    QWidget *m_gridHolder = nullptr;
    QGridLayout *m_grid = nullptr;
    QPushButton *m_mapBtn = nullptr;
    QString m_mapUrl;

    QWidget *m_histBody = nullptr;
    HistogramView *m_histogram = nullptr;
    QFrame *m_histSep = nullptr;
    QWidget *m_histSepHolder = nullptr;
    // 直方图展开态独立于当前页：切到性能页再切回不改变用户此前的折叠选择。
    bool m_histExpanded = true;

    // —— 性能页（Issue #67）——
    PageSegments *m_segments = nullptr;
    QWidget *m_perfPage = nullptr;
    PerfBar *m_perfBar = nullptr;
    QLabel *m_perfStatus = nullptr;
    QLabel *m_perfTotalVal = nullptr;
    QLabel *m_perfRouteVal = nullptr;
    QLabel *m_perfCacheVal = nullptr;
    QLabel *m_perfLinkVal[5] = {};
    QLabel *m_perfResVal[4] = {};
    QList<QLabel *> m_perfDots;
    int m_page = 0;
    bool m_perfOn = true;                 // 性能检测默认开（轻量时间戳采样）
    ImagePerf::Snapshot m_perf;

    QPointer<QWidget> m_backdropSource;
    HudBackdrop *m_backdrop = nullptr;
    HudEffect *m_effect = nullptr;
    bool m_closing = false;

    QList<QPair<WrappingLabel *, int>> m_valueRows;   // 值标签 → grid 行（行高按折行数求出）
    QHash<int, int> m_fixedRows;   // 固定高行（组分隔 9 / 地图链接 20）→ 行高
    int m_gridRow = 0;             // 自管行号：Qt6 空 QGridLayout::rowCount() 返回 1，不可信

    int m_contentWidth = UiStyle::hud::WidthBase;   // 两列 grid 的自然宽度（钳到 [314, 440]）
    int m_availW = 0;            // MainWindow 下发的窗口可用宽约束（0 = 不约束）
    int m_maxValW = 0;           // 自然宽度的值列度量（单行宽，钳 330）
    bool m_smallFont = false;    // 键值行字号档位（false=12px，true=10px）
    bool m_contentPending = false;
    QString m_lastPath;          // 最近一次 showImage 的入参（字号切换时重建用）
    QImage m_lastImage;
    QSize m_lastDeclaredSize;   // S3a 巨图：垫底总览不是原图，尺寸由调用方声明
    qint64 m_lastKnownBytes = -1;          // 包内条目的字节数（-1 = 无注入）
    QDateTime m_lastKnownModified;

    // #53：信息浮层的文件元数据（大小 / 修改时间 / DPI / EXIF）要 2 次 stat + 3 次
    // 文件读。本地盘仍在 GUI 线程同步取（行为与耗时不变）；UNC 路径改到独立网络池
    // 后台取，先按「未知」出基础行，结果回来再重建。缓存按「内容代次」失效：每次
    // 新的 showImage 或目录监视事件都会推进代次，旧代次的结果一律丢弃。
    void requestFileMeta(const QString &path);
    void applyFileMeta(const QString &path, quint64 gen, const FileMeta &meta);

    QString m_metaPath;        // m_meta 对应的 UNC 路径（本地路径不走缓存）
    FileMeta m_meta;
    quint64 m_metaGenAtFetch = 0;   // m_meta 是哪个代次取回的
    QString m_metaFetchPath;        // 在飞请求的路径
    quint64 m_metaFetchGen = 0;     // 在飞请求的代次（同路径但代次过期要重投）
    // 内容代次：GUI 与网络池共读。换图 / 目录事件 / 手动失效都自增；排队任务在
    // worker 开头先比代次，过期直接返回、不碰网络。
    std::shared_ptr<std::atomic<quint64>> m_metaGen =
        std::make_shared<std::atomic<quint64>>(0);
};
