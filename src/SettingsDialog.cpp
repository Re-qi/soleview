#include "PopupComboBox.h"
#include "SettingsDialog.h"

#include "EdgeResizer.h"

#include "AppMenuPreview.h"
#include "Chrome.h"
#include "CommandCatalog.h"
#include "DecodeService.h"
#include "DockLayout.h"
#include "DirectoryLoader.h"
#include "LanguageRuntime.h"
#include "PanoExtension.h"
#include "LivePhotoExtension.h"
#include "PerfBudget.h"
#include "TileStore.h"

#include "sole_config_keys.h"

#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QColorDialog>
#include <QComboBox>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QFileInfo>
#include <QTextStream>
#include <QToolTip>
#include <QCursor>
#include <QDateTime>
#include <QTime>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QFontMetrics>
#include <QFrame>
#include <QGridLayout>
#include <QElapsedTimer>

#include <cstdio>
#include <functional>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QMessageBox>
#include <QMouseEvent>
#include <QDrag>
#include <QMimeData>
#include <QToolButton>
#include <QPalette>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QScreen>
#include <QSet>
#include <QSizePolicy>
#include <QShowEvent>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStyledItemDelegate>
#include <QAbstractItemView>
#include <QFont>
#include <QStyle>
#include <QStyleHints>
#include <QStyleOptionButton>
#include <QStylePainter>
#include <QTimer>
#include <QUrl>
#include <QVersionNumber>
#include <QVBoxLayout>
#include <QWidget>
#include <QWheelEvent>
#include <functional>
#include <algorithm>
#include <memory>
#include <cmath>
#ifdef Q_OS_WIN
#  include <shobjidl.h>
#endif
#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

#include "Config.h"
#include "MainWindow.h"
#include "MenuCatalog.h"
#include "MenuIcons.h"
#include "PillToggle.h"
#include "Theme.h"
#include "UpdateChecker.h"
#include "UiStyle.h"
#include "AppIcon.h"

#include <QOperatingSystemVersion>

namespace {

// 2026-11-17 注释精简：把原本占第二行的说明搬到整行 tooltip。
// 传开关 / 下拉 / 行控件都可以：传行控件时 tooltip 就落在行上，传控件时落在它所在的行上。
// 行高仍由「有没有第二行」决定（applyPageRhythm 的 38 / 44），不改版式。
void descToRowTip(QWidget *control, const QString &text)
{
    if (!control)
        return;
    const bool isRow = control->objectName() == QLatin1String("settingRow");
    QWidget *target = isRow ? control : control->parentWidget();
    (target ? target : control)->setToolTip(text);
}

} // namespace

// ---------------------------------------------------------------------------
// 输入来源追踪（v2 焦点可见性，2026-11-11 修订规格）
// 鼠标点击控件时不得出现蓝色焦点框，再次点击已聚焦控件也要隐藏；只有
// Tab / Shift+Tab 等键盘导航显示 2px #1688F8 环并留 2px 外距。这里不改任何
// 控件的 FocusPolicy（保留 StrongFocus、Tab 顺序与高对比模式），只用一条应用级
// 过滤器记录最近一次输入来源，把结果写成每个控件的 kbFocus 动态属性；
// QSS 与 PillToggle 自绘都只在「有焦点 且 kbFocus」时画环。
// 菜单 Esc 返回是 KeyPress，自然延续键盘模式；程序性恢复焦点由 Qt 的
// focusChanged 触发 refresh，继承同一份模式状态。
// ---------------------------------------------------------------------------
class InputModeWatcher : public QObject
{
public:
    explicit InputModeWatcher(SettingsDialog *dialog)
        : QObject(dialog), m_dialog(dialog)
    {
    }

    bool keyboardMode() const { return m_keyboard; }

    // 焦点变化 / 切页 / 打开菜单后按当前焦点重刷一次属性。
    void refresh()
    {
        if (!m_dialog)
            return;
        QWidget *host = m_dialog->window();
        if (!host)
            return;
        QWidget *focus = host->focusWidget();
        // focusProxy 链：QKeySequenceEdit / 可编辑 QComboBox 的实际焦点在内层
        // QLineEdit 上，环要画在真正可见的那个控件上。
        QSet<QWidget *> ringTargets;
        for (QWidget *f = focus; f; f = f->focusProxy())
            ringTargets.insert(f);
        const QList<QWidget *> widgets = host->findChildren<QWidget *>();
        for (QWidget *w : widgets) {
            const bool on = m_keyboard && ringTargets.contains(w);
            if (w->property("kbFocus").toBool() != on) {
                w->setProperty("kbFocus", on);
                w->update();
            }
        }
        // focusWidget 可能尚未进入 findChildren（首次显示 / 刚切页）。
        for (QWidget *f : ringTargets) {
            if (f->property("kbFocus").toBool() != m_keyboard) {
                f->setProperty("kbFocus", m_keyboard);
                f->update();
            }
        }
    }

protected:
    bool eventFilter(QObject *obj, QEvent *event) override
    {
        switch (event->type()) {
        case QEvent::KeyPress: {
            auto *ke = static_cast<QKeyEvent *>(event);
            // 单独按修饰键不算导航，避免 Ctrl 起手的组合键先闪一下环。
            if (ke->key() != Qt::Key_Shift && ke->key() != Qt::Key_Control
                && ke->key() != Qt::Key_Alt && ke->key() != Qt::Key_Meta) {
                setKeyboardMode(true);
            }
            break;
        }
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonDblClick:
        case QEvent::Wheel:
        case QEvent::TouchBegin:
            setKeyboardMode(false);
            break;
        default:
            break;
        }
        return QObject::eventFilter(obj, event);
    }

private:
    void setKeyboardMode(bool keyboard)
    {
        if (m_keyboard == keyboard)
            return;
        m_keyboard = keyboard;
        refresh();
    }

    SettingsDialog *m_dialog = nullptr;
    bool m_keyboard = false;
};

namespace {

// ---------------------------------------------------------------------------
// 设置窗口标准尺寸 1068 × 784，最小 900 × 660。
// 其余十页沿用 2026-11-11 的 kPage* 节奏，取值不变。
// ---------------------------------------------------------------------------
// 2026-11-12 用户纠偏：窗口随内容收紧（参考 macOS 设置窗口），默认逻辑宽
// 920（原 1068 让卡片两侧留出大片无用空白），侧栏 208，卡片最大 640，
// 超出继续拉宽时额外空间均分两侧、卡片不再变宽。实测：卡片 638、左右留白
// 36/37；125% 下物理 1150 × 980。
constexpr int kDlgW = 1068;   // 2026-11-16 开关层级修订：按设计稿恢复到 1068（覆盖 11-12 的 920 定档）
constexpr int kDlgH = 784;
constexpr int kDlgMinW = 900;
constexpr int kDlgMinH = 660;
constexpr int kTitleBarH = 41;     // v2：标题栏 41（窄窗 40）
constexpr int kNavW = 208;         // 收紧后左栏 208（窄窗 180），11 项不挤
constexpr int kFooterH = 44;       // v2：底栏 44（窄窗 43）
constexpr int kComboH = 30;
constexpr int kInputH = 30;
// 其余十页的设置行节奏（既有实现，不变）
constexpr int kRowMinH = 40;
constexpr int kRowPadX = 11;
constexpr int kRowPadY = 5;
constexpr int kGroupTop = 16;
// v2 修订（2026-11-11）：组间 14；行高不再统一加高，按行型由内容撑开——
// 单行设置 38、标题+说明 44（说明换行继续按文字增长），控件列 154。
constexpr int kPageFirstGap = 16;
constexpr int kPageGroupGap = 14;
constexpr int kPageRowH = 44;        // 标题+说明
constexpr int kPageRowHSingle = 38;  // 单行设置
constexpr int kPageCtlW = 190;

// —— 「设置 › 一般」v2 母版专用尺寸 ——
// 标准 920×784：卡片列居中最大 640（实测 638）、两侧留白 36/37；组间距 12、
// 行高按内容撑开、导航行 36 / 行距 4、图标底板 22、控件高 30、下拉宽 190。
// 窄窗 900×660：左栏 180、导航行 34 / 行距 2、组间距 8、行高约 38、
// 标题栏 40、底栏 43；卡片仍 638、左右各 40/41（实测）。
constexpr int kGenContentMaxW = 640;   // 卡片上限 640（620–640 区间取上沿）
constexpr int kGenColumnPadX = 28;
constexpr int kGenCompactPadX = 24;
constexpr int kGenPaneTop = 20;
constexpr int kGenFirstGap = 14;
constexpr int kGenGroupGap = 12;
constexpr int kGenRowH = 47;
constexpr int kGenRowPadX = 14;
constexpr int kGenTextGap = 16;
constexpr int kGenCtlW = 190;
constexpr int kGenNavRowH = 36;
constexpr int kGenCtrlH = 30;
constexpr int kGenNavSpacing = 4;
constexpr int kGenComboW = 190;
// 紧凑档（窗口宽 < 1000 时启用）
constexpr int kGenCompactNavW = 180;
constexpr int kGenCompactNavRowH = 34;
constexpr int kGenCompactNavSpacing = 2;
constexpr int kGenCompactTitleH = 40;
constexpr int kGenCompactFooterH = 43;
constexpr int kGenCompactGroupGap = 8;
constexpr int kGenCompactRowH = 38;
constexpr int kGenCompactFirstGap = 8;
constexpr int kGenCompactPaneTop = 12;
constexpr int kGenCompactHeadGap = 4;
constexpr int kGenCompactThreshold = 920;   // 小于默认宽度才进紧凑档

// ---------------------------------------------------------------------------
// QSettings 便捷读写（统一 config/ 前缀）
// ---------------------------------------------------------------------------
QString sGet(const char *key, const QString &def = QString())
{
    return Config::instance().settings().value(QStringLiteral("config/") + key, def).toString();
}
bool bGet(const char *key, bool def)
{
    return Config::instance().settings().value(QStringLiteral("config/") + key, def).toBool();
}
int iGet(const char *key, int def)
{
    return Config::instance().settings().value(QStringLiteral("config/") + key, def).toInt();
}

// ---------------------------------------------------------------------------
// DOCK-2 底栏样式预览卡：QPainter 自绘缩略示意图 + 标题/说明，选中态高亮边框
// 与右上勾选徽标；点击回调由宿主接到隐藏数据孪生下拉，复用既有即时预览链路。
// ---------------------------------------------------------------------------
class DockStyleCard : public QWidget
{
public:
    QString key;        // floating | capsule | edge
    QString title;
    QString desc;
    std::function<void()> onClick;

    explicit DockStyleCard(QWidget *parent = nullptr) : QWidget(parent)
    {
        setCursor(Qt::PointingHandCursor);
        // 120px 按中文单行说明定高；英文说明会折成两行（如 "long track and
        // large thumb"），底部降部会被卡片边框裁掉。增高 12px 给两行留呼吸位。
        setMinimumSize(150, 132);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setAttribute(Qt::WA_Hover);
    }

    void setSelected(bool on)
    {
        if (m_selected == on)
            return;
        m_selected = on;
        update();
    }
    bool isSelected() const { return m_selected; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF r = rect().adjusted(0.5, 0.5, -0.5, -0.5);

        const QColor base(UiStyle::isLight() ? QColor(255, 255, 255, 190)
                                            : QColor(255, 255, 255, 16));
        p.setPen(Qt::NoPen);
        p.setBrush(base);
        p.drawRoundedRect(r, 10, 10);

        QColor border(QString::fromLatin1(UiStyle::pick("#3a3d42", "#c8ccd1")));
        if (m_selected)
            border = UiStyle::accent();
        p.setPen(QPen(border, m_selected ? 1.6 : 1.0));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(r, 10, 10);

        // 上半：底栏缩略示意图
        const QRectF glyph(rect().left() + 12, 12, rect().width() - 24, 52);
        drawGlyph(p, glyph);

        // 下半：标题 + 说明
        const QColor ink(QString::fromLatin1(UiStyle::pick("#e6e7ea", "#1f2124")));
        const QColor muted(QString::fromLatin1(UiStyle::pick("#9aa0a6", "#626365")));
        const QRectF textRect(rect().left() + 12, glyph.bottom() + 8,
                               rect().width() - 24, rect().bottom() - glyph.bottom() - 12);
        QFont f = font();
        f.setPixelSize(12);
        p.setFont(f);
        p.setPen(ink);
        const QRectF titleRect = QRectF(textRect.left(), textRect.top(),
                                        textRect.width(), 18);
        p.drawText(titleRect, Qt::AlignLeft | Qt::AlignVCenter, title);
        f.setPixelSize(10);
        p.setFont(f);
        p.setPen(muted);
        const QRectF descRect = QRectF(textRect.left(), titleRect.bottom() + 2,
                                       textRect.width(), textRect.bottom() - titleRect.bottom() - 2);
        p.drawText(descRect, Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, desc);

        // 选中勾选徽标（右上圆形底 + 白色对勾）
        if (m_selected) {
            const qreal d = 18;
            const QRectF badge(rect().right() - 12 - d, 10, d, d);
            p.setPen(Qt::NoPen);
            p.setBrush(UiStyle::accent());
            p.drawEllipse(badge);
            const QPointF c = badge.center();
            p.setPen(QPen(QColor(255, 255, 255), 1.8, Qt::SolidLine,
                          Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(QPointF(c.x() - 4.5, c.y() + 0.5), QPointF(c.x() - 1.2, c.y() + 3.8));
            p.drawLine(QPointF(c.x() - 1.2, c.y() + 3.8), QPointF(c.x() + 4.5, c.y() - 3.2));
        }
    }

    void mouseReleaseEvent(QMouseEvent *e) override
    {
        if (e->button() == Qt::LeftButton && rect().contains(e->pos()) && onClick)
            onClick();
    }

private:
    void drawGlyph(QPainter &p, const QRectF &area) const
    {
        // 窗台基线（窗口下缘示意）
        const QColor line(QString::fromLatin1(UiStyle::pick("#43464b", "#d4d7db")));
        p.setPen(QPen(line, 1, Qt::SolidLine, Qt::RoundCap));
        const qreal baseY = area.bottom() - 6;
        p.drawLine(QPointF(area.left(), baseY), QPointF(area.right(), baseY));

        const QColor bar(QString::fromLatin1(UiStyle::pick("#26282b", "#3a3d42")));
        const QColor track(QString::fromLatin1(UiStyle::pick("#55585e", "#8a8e94")));
        const QColor thumb(245, 245, 245);
        const qreal barH = 12;
        const qreal barY = baseY - barH - 4;

        if (key == QLatin1String("edge")) {
            // 贴底扁平条：铺满示意宽度；操作钮 + 滑条整组水平居中。
            p.setPen(Qt::NoPen);
            p.setBrush(bar);
            p.drawRect(QRectF(area.left(), barY, area.width(), barH));
            const qreal btn = 8;
            const qreal trackW = 56;
            const qreal groupW = 3 * btn + 2 * 3 + 10 + trackW;
            qreal gx = area.center().x() - groupW / 2;
            p.setBrush(QColor(255, 255, 255, 40));
            for (int i = 0; i < 3; ++i) {
                p.drawRoundedRect(QRectF(gx, barY + 2, btn, btn), 2, 2);
                gx += btn + 3;
            }
            gx += 7;
            p.setPen(QPen(track, 3, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(gx, barY + barH / 2), QPointF(gx + trackW, barY + barH / 2));
            p.setPen(Qt::NoPen);
            p.setBrush(thumb);
            p.drawEllipse(QPointF(gx + trackW * 0.4, barY + barH / 2), 4, 4);
            return;
        }

        // 两套悬浮：短圆角岛 / 全圆长胶囊，居中悬于基线之上。
        const bool capsule = (key == QLatin1String("capsule"));
        const qreal barW = capsule ? area.width() - 24 : area.width() * 0.62;
        const QRectF barRect(area.center().x() - barW / 2, barY, barW, barH);
        p.setPen(Qt::NoPen);
        p.setBrush(bar);
        p.drawRoundedRect(barRect, capsule ? barH / 2.0 : 4.0, capsule ? barH / 2.0 : 4.0);
        // 左侧小钮组
        p.setBrush(QColor(255, 255, 255, 40));
        qreal gx = barRect.left() + 5;
        for (int i = 0; i < 3; ++i) {
            p.drawRoundedRect(QRectF(gx, barY + 2, 8, 8), 2, 2);
            gx += 11;
        }
        // 轨道 + 滑块（Capsule 轨道更粗、滑块更大）
        const qreal trackL = gx + 4;
        const qreal trackR = barRect.right() - 12;
        p.setPen(QPen(track, capsule ? 3 : 2, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(trackL, barY + barH / 2), QPointF(trackR, barY + barH / 2));
        p.setPen(Qt::NoPen);
        p.setBrush(thumb);
        const qreal tr = capsule ? 5.0 : 3.5;
        p.drawEllipse(QPointF(trackL + (trackR - trackL) * 0.35, barY + barH / 2), tr, tr);
    }

    bool m_selected = false;
};

// ---------------------------------------------------------------------------
// #9 底栏自定义（2026-11-29 定稿）：预览条 + 可用按钮区。
// 两处共用同一份 key 顺序表（DockLayout），拖入 / 拖动换位 / 拖回移除都只改这份
// 顺序；图标一律走 DockLayout → AppIcon 的同一映射，不在这里另存图标表。
// ---------------------------------------------------------------------------
QString dockKeyLabel(const QString &key)
{
    using namespace DockLayout;
    if (key == QLatin1String(Key::Open))         return QCoreApplication::translate("SettingsDialog", "打开");
    if (key == QLatin1String(Key::Overview))     return QCoreApplication::translate("SettingsDialog", "图片总览");
    if (key == QLatin1String(Key::List))         return QCoreApplication::translate("SettingsDialog", "缩略图栏");
    if (key == QLatin1String(Key::ZoomOut))      return QCoreApplication::translate("SettingsDialog", "缩小");
    if (key == QLatin1String(Key::ZoomValue))    return QCoreApplication::translate("SettingsDialog", "适合 / 100%");
    if (key == QLatin1String(Key::ZoomIn))       return QCoreApplication::translate("SettingsDialog", "放大");
    if (key == QLatin1String(Key::Rotate))       return QCoreApplication::translate("SettingsDialog", "向左旋转");
    if (key == QLatin1String(Key::RotateRight))  return QCoreApplication::translate("SettingsDialog", "向右旋转");
    if (key == QLatin1String(Key::SaveLossless)) return QCoreApplication::translate("SettingsDialog", "无损保存");
    if (key == QLatin1String(Key::Fullscreen))   return QCoreApplication::translate("SettingsDialog", "全屏");
    if (key == QLatin1String(Key::Delete))       return QCoreApplication::translate("SettingsDialog", "删除");
    if (key == QLatin1String(Key::Copy))         return QCoreApplication::translate("SettingsDialog", "复制图片");
    if (key == QLatin1String(Key::SaveAs))       return QCoreApplication::translate("SettingsDialog", "另存为");
    if (key == QLatin1String(Key::Print))        return QCoreApplication::translate("SettingsDialog", "打印");
    if (key == QLatin1String(Key::Info))         return QCoreApplication::translate("SettingsDialog", "图片信息");
    if (key == QLatin1String(Key::Reveal))       return QCoreApplication::translate("SettingsDialog", "定位文件");
    if (key == QLatin1String(Key::Resize))       return QCoreApplication::translate("SettingsDialog", "调整大小");
    if (key == QLatin1String(Key::Pin))          return QCoreApplication::translate("SettingsDialog", "窗口置顶");
    if (key == QLatin1String(Key::Borderless))   return QCoreApplication::translate("SettingsDialog", "无边框查看");
    if (key == QLatin1String(Key::Bookmark))     return QCoreApplication::translate("SettingsDialog", "添加书签");
    if (key == QLatin1String(Key::OpenWith))     return QCoreApplication::translate("SettingsDialog", "用图像编辑器打开");
    if (key == QLatin1String(Key::Separator))    return QCoreApplication::translate("SettingsDialog", "分隔线");
    if (key == QLatin1String(Key::Pager))        return QCoreApplication::translate("SettingsDialog", "翻页与进度");
    if (key == QLatin1String(Key::Lock))         return QCoreApplication::translate("SettingsDialog", "底栏锁");
    return key;
}

// #69：「适合 / 100%」是文字胶囊，不再和「无边框查看」共用 frame 图标。
// 预览条与可用区共用同一段绘制，深浅主题都走 UiStyle::dockPreview 令牌。
void drawDockZoomCapsule(QPainter &p, const QRectF &r, const QString &text)
{
    p.save();
    p.setPen(Qt::NoPen);
    p.setBrush(UiStyle::dockPreview::capsuleBg());
    p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), 6, 6);
    p.setFont(UiStyle::font(9));
    p.setPen(UiStyle::dockPreview::capsuleInk());
    p.drawText(r, Qt::AlignCenter, text);
    p.restore();
}

QPixmap dockZoomCapsulePixmap(const QString &text)
{
    QPixmap pm(56, 20);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    drawDockZoomCapsule(p, QRectF(0, 0, pm.width(), pm.height()), text);
    return pm;
}

// 分隔线单独摆放：可用区里画成竖线，和普通功能按钮的方框图标明显区分。
QPixmap dockSeparatorPixmap(const QColor &ink)
{
    QPixmap pm(20, 20);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(ink, 1.5, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(QPointF(10, 3), QPointF(10, 17));
    return pm;
}

namespace {
constexpr int kDockBtn = 30;
constexpr int kDockGap = 3;
constexpr int kDockSep = 13;
constexpr int kDockPad = 8;
const char *kDockMime = "application/x-soleview-dockkey";
// 拖动载荷由 DockLayout 严格解析（#80）：可用区 = "add:<key>"，预览内 =
// "move:<下标>:<key>"。格式不对或 key 不在表内一律 invalid，落点必须拒绝，
// 不能退回成「按 key 插入 / 删除」。
DockLayout::DragPayload dockMimePayload(const QMimeData *m)
{
    DockLayout::DragPayload p;
    if (!m || !m->hasFormat(QLatin1String(kDockMime)))
        return p;
    return DockLayout::parseDragPayload(QString::fromUtf8(m->data(QLatin1String(kDockMime))));
}
// 可信来源：预览条内拖动的 QDrag 源就是预览条本身；可用区拖动的源是设置对话框
// （可用区的 QDrag 在 SettingsDialog 上创建）。外部伪造的 MIME 没有这两个 source。
bool dockDragFromPalette(const QDropEvent *e)
{
    return e && qobject_cast<SettingsDialog *>(e->source()) != nullptr;
}
bool dockDragFromPreview(const QDropEvent *e, const QWidget *preview)
{
    return e && e->source() == preview;
}
int dockEntryWidth(const QString &key)
{
    if (key == QLatin1String(DockLayout::Key::Separator))
        return kDockSep;
    if (key == QLatin1String(DockLayout::Key::Pager))
        return kDockBtn * 2 + 8 + 40;   // 预览里滑条画 40px 示意
    if (key == QLatin1String(DockLayout::Key::ZoomValue))
        return 56;   // 文字胶囊宽度（与 dockZoomCapsulePixmap 一致）
    return kDockBtn;
}
} // namespace

// 预览条：一条横向工具栏，图标按钮 + 竖分隔线 + 翻页组。
class DockPreviewBar : public QWidget
{
public:
    QStringList keys;
    std::function<void(const QStringList &)> onChanged;
    QScrollArea *scrollHost = nullptr;

    explicit DockPreviewBar(QWidget *parent = nullptr) : QWidget(parent)
    {
        setAcceptDrops(true);
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setMinimumHeight(44);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setObjectName(QStringLiteral("dockPreviewBar"));
        setToolTip(QCoreApplication::translate("SettingsDialog",
                                               "拖动按钮调整顺序；拖到下方可用区可移除。"));
    }

    void setKeys(const QStringList &k)
    {
        keys = k;
        focused = keys.isEmpty() ? -1 : qBound(0, focused, keys.size() - 1);
        setMinimumWidth(sizeHint().width());
        updateGeometry();
        update();
    }

    QSize sizeHint() const override
    {
        int w = kDockPad * 2;
        for (const QString &k : keys)
            w += dockEntryWidth(k) + kDockGap;
        return QSize(w, 44);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF r = rect().adjusted(0.5, 0.5, -0.5, -0.5);
        p.setPen(QPen(UiStyle::isLight() ? QColor(0, 0, 0, 30) : QColor(255, 255, 255, 34), 1));
        p.setBrush(UiStyle::isLight() ? QColor(255, 255, 255, 220) : QColor(45, 47, 51));
        p.drawRoundedRect(r, 10, 10);

        const QColor ink(QString::fromLatin1(UiStyle::pick("#d7d9dc", "#26282a")));
        int x = kDockPad;
        int idx = 0;
        for (const QString &key : keys) {
            const int w = dockEntryWidth(key);
            const QRect cell(x, (height() - kDockBtn) / 2, w, kDockBtn);
            if (key == QLatin1String(DockLayout::Key::Separator)) {
                // 竖线走语义令牌：浅色下不再隐身（#80 排查 §19）。
                p.setPen(QPen(UiStyle::dockPreview::separator(), 1.5));
                p.drawLine(QPointF(cell.center().x() + 0.5, cell.top() + 5),
                           QPointF(cell.center().x() + 0.5, cell.bottom() - 5));
                x += w + kDockGap;
                ++idx;
                continue;
            }
            if (idx == hovered) {
                p.setPen(Qt::NoPen);
                p.setBrush(UiStyle::feedback::hover());
                p.drawRoundedRect(QRectF(cell), 7, 7);
            }
            if (idx == focused && hasFocus()) {
                p.setPen(QPen(UiStyle::hud::focusRing(), 2));
                p.setBrush(Qt::NoBrush);
                p.drawRoundedRect(QRectF(cell).adjusted(1, 1, -1, -1), 7, 7);
            }
            if (key == QLatin1String(DockLayout::Key::Pager)) {
                // 实机底栏用 18px 图标；这里不能用 30px 命中缺失的 24 档资源，
                // 否则翻页箭头静默消失，只剩一条裸横线（#80 排查现象 1）。
                const QRectF left(cell.left(), cell.center().y() - 9, 18, 18);
                const QRectF right(cell.right() - 18, cell.center().y() - 9, 18, 18);
                AppIcon::paint(p, QStringLiteral("chevron-left"), left, ink);
                AppIcon::paint(p, QStringLiteral("chevron-right"), right, ink);
                const qreal trackL = cell.left() + kDockBtn + 6;
                const qreal trackR = cell.right() - kDockBtn - 6;
                const QRectF track(trackL, cell.center().y() - 1.5, trackR - trackL, 3);
                p.setPen(Qt::NoPen);
                p.setBrush(UiStyle::dockPreview::track());
                p.drawRoundedRect(track, 1.5, 1.5);
                p.setBrush(UiStyle::dockPreview::thumb());
                p.drawEllipse(QPointF(trackL + track.width() * 0.35, track.center().y()), 5, 5);
            } else if (key == QLatin1String(DockLayout::Key::Lock)) {
                const bool locked = Config::instance().dockLocked();
                AppIcon::paint(p, QLatin1String(locked ? "lock-closed" : "lock-open"),
                               QRectF(cell.left() + 6, cell.top() + 6, 18, 18), ink,
                               locked ? AppIcon::Style::Filled : AppIcon::Style::Regular);
            } else if (key == QLatin1String(DockLayout::Key::ZoomValue)) {
                drawDockZoomCapsule(p, QRectF(cell.left(), cell.center().y() - 10, w, 20),
                                    dockKeyLabel(key));
            } else {
                const QString id = DockLayout::iconId(key);
                if (!id.isEmpty())
                    AppIcon::paint(p, id, QRectF(cell.left() + 6, cell.top() + 6, 18, 18), ink);
            }
            x += w + kDockGap;
            ++idx;
        }
    }

    void mousePressEvent(QMouseEvent *e) override
    {
        if (e->button() != Qt::LeftButton)
            return;
        pressed = indexAt(e->position().toPoint());
        if (pressed >= 0) {
            focused = pressed;
            update();
        }
        pressPos = e->position().toPoint();
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton)
            pressed = -1;
        QWidget::mouseReleaseEvent(event);
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        if (!scrollHost || keys.isEmpty()) {
            QWidget::keyPressEvent(event);
            return;
        }
        switch (event->key()) {
        case Qt::Key_Left: focused = qMax(0, focused - 1); break;
        case Qt::Key_Right: focused = qMin(keys.size() - 1, focused + 1); break;
        case Qt::Key_Home: focused = 0; break;
        case Qt::Key_End: focused = keys.size() - 1; break;
        default: QWidget::keyPressEvent(event); return;
        }
        int left = kDockPad;
        for (int index = 0; index < focused; ++index) {
            left += dockEntryWidth(keys.at(index)) + kDockGap;
        }
        auto *bar = scrollHost->horizontalScrollBar();
        const int right = left + dockEntryWidth(keys.at(focused));
        const int visibleWidth = scrollHost->viewport()->width();
        if (left < bar->value()) {
            bar->setValue(left);
        } else if (right > bar->value() + visibleWidth) {
            bar->setValue(right - visibleWidth);
        }
        update();
        event->accept();
    }

    void mouseMoveEvent(QMouseEvent *e) override
    {
        const QPoint pos = e->position().toPoint();
        const int idx = indexAt(pos);
        if (idx != hovered) {
            hovered = idx;
            if (idx >= 0 && idx < keys.size())
                QToolTip::showText(e->globalPosition().toPoint(),
                                   dockKeyLabel(keys.at(idx)), this);
            update();
        }
        if (pressed >= 0 && (e->buttons() & Qt::LeftButton)
            && (pos - pressPos).manhattanLength() >= QApplication::startDragDistance()) {
            const int sourceIndex = pressed;
            const QString key = keys.value(sourceIndex);
            // 锁固定在末端，不允许拖走。
            if (key == QLatin1String(DockLayout::Key::Lock)) {
                pressed = -1;
                return;
            }
            auto *drag = new QDrag(this);
            auto *mime = new QMimeData;
            // 带上源下标：落回预览时只移动这一条。分隔线可重复，不能按 key 全删（#80）。
            mime->setData(QLatin1String(kDockMime),
                          DockLayout::makeDragPayload(key, sourceIndex).toUtf8());
            drag->setMimeData(mime);
            const QColor ink(230, 231, 234);
            if (key == QLatin1String(DockLayout::Key::Separator)) {
                drag->setPixmap(dockSeparatorPixmap(ink));
            } else if (key == QLatin1String(DockLayout::Key::ZoomValue)) {
                drag->setPixmap(dockZoomCapsulePixmap(dockKeyLabel(key)));
            } else {
                const QString id = DockLayout::iconId(key);
                drag->setPixmap(AppIcon::pixmap(id.isEmpty() ? QStringLiteral("dots") : id,
                                               18, ink, AppIcon::Style::Regular, 2.0));
            }
            pressed = -1;
            drag->exec(Qt::MoveAction, Qt::MoveAction);
            update();
        }
    }

    void leaveEvent(QEvent *) override
    {
        hovered = -1;
        update();
    }

    void dragEnterEvent(QDragEnterEvent *e) override
    {
        if (acceptsDrag(e))
            e->acceptProposedAction();
        else
            e->ignore();
    }

    void dragMoveEvent(QDragMoveEvent *e) override
    {
        if (acceptsDrag(e))
            e->acceptProposedAction();
        else
            e->ignore();
    }

    void dropEvent(QDropEvent *e) override
    {
        if (!acceptsDrag(e)) {
            e->ignore();   // 格式/来源/下标不匹配：整次拒绝，不插也不删
            return;
        }
        const DockLayout::DragPayload drag = dockMimePayload(e->mimeData());
        const int at = insertIndexAt(e->position().toPoint());
        // 预览内拖动只移动源下标那一条；从可用区拖入的分隔线是新增一条，
        // 其它动作仍按 key 去重（原规则）。语义集中在 DockLayout::insertAt。
        const QStringList next = DockLayout::insertAt(
            keys, drag.key, at, drag.fromPalette ? -1 : drag.sourceIndex);
        e->acceptProposedAction();
        if (next != keys && onChanged)
            onChanged(next);
    }

private:
    bool acceptsDrag(const QDropEvent *e) const
    {
        const DockLayout::DragPayload p = dockMimePayload(e->mimeData());
        if (!p.valid)
            return false;
        if (p.fromPalette)
            return dockDragFromPalette(e);
        if (!dockDragFromPreview(e, this))
            return false;
        // 带源下标的 move 必须指向当前表里的同一条；越界/错项视为伪造或过期。
        return p.sourceIndex >= 0 && p.sourceIndex < keys.size()
               && keys.at(p.sourceIndex) == p.key;
    }
    int indexAt(const QPoint &pos) const
    {
        int x = kDockPad;
        for (int i = 0; i < keys.size(); ++i) {
            const int w = dockEntryWidth(keys.at(i)) + kDockGap;
            if (pos.x() >= x && pos.x() < x + w && pos.y() >= 0 && pos.y() <= height())
                return i;
            x += w;
        }
        return -1;
    }
    int insertIndexAt(const QPoint &pos) const
    {
        int x = kDockPad;
        for (int i = 0; i < keys.size(); ++i) {
            const int w = dockEntryWidth(keys.at(i)) + kDockGap;
            if (pos.x() < x + w / 2)
                return i;
            x += w;
        }
        return keys.size();
    }

    int pressed = -1;
    int hovered = -1;
    int focused = -1;
    QPoint pressPos;
};

// 可用按钮区：网格按钮，拖出即加入；双击加到末尾。
class DockPaletteButton : public QToolButton
{
public:
    QString key;
    std::function<void(const QString &)> onDragStart;
    std::function<void(const QString &)> onActivate;

    explicit DockPaletteButton(QWidget *parent = nullptr) : QToolButton(parent)
    {
        setAutoRaise(true);
        setFocusPolicy(Qt::StrongFocus);
        setCursor(Qt::OpenHandCursor);
        setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
        setIconSize(QSize(20, 20));
        setMinimumWidth(84);
        setFixedHeight(58);
    }

protected:
    void mouseDoubleClickEvent(QMouseEvent *e) override
    {
        if (e->button() == Qt::LeftButton && onActivate) {
            onActivate(key);
            e->accept();
            return;
        }
        QToolButton::mouseDoubleClickEvent(e);
    }
    void keyPressEvent(QKeyEvent *e) override
    {
        if (onActivate && (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter
                           || e->key() == Qt::Key_Space)) {
            if (!e->isAutoRepeat())
                onActivate(key);
            e->accept();
            return;
        }
        QToolButton::keyPressEvent(e);
    }

    void mousePressEvent(QMouseEvent *e) override
    {
        pressPos = e->position().toPoint();
        QToolButton::mousePressEvent(e);
    }
    void mouseMoveEvent(QMouseEvent *e) override
    {
        if (e->buttons() & Qt::LeftButton
            && (e->position().toPoint() - pressPos).manhattanLength() >= QApplication::startDragDistance()) {
            setDown(false);
            if (onDragStart)
                onDragStart(key);
            e->accept();
            return;
        }
        QToolButton::mouseMoveEvent(e);
    }
private:
    QPoint pressPos;
};

// 可用区容器：在确认接受预览条的放置事件后，按源下标移除单个条目。
class DockPaletteGrid : public QWidget
{
public:
    DockPreviewBar *preview = nullptr;

    explicit DockPaletteGrid(QWidget *parent = nullptr) : QWidget(parent)
    {
        setAcceptDrops(true);
    }

protected:
    void dragEnterEvent(QDragEnterEvent *e) override
    {
        if (acceptsPreviewMove(e))
            e->acceptProposedAction();
        else
            e->ignore();
    }
    void dragMoveEvent(QDragMoveEvent *e) override
    {
        if (acceptsPreviewMove(e))
            e->acceptProposedAction();
        else
            e->ignore();
    }
    void dropEvent(QDropEvent *e) override
    {
        if (!acceptsPreviewMove(e) || !preview->onChanged) {
            e->ignore();
            return;
        }
        const DockLayout::DragPayload drag = dockMimePayload(e->mimeData());
        const QStringList next = DockLayout::removeAt(preview->keys, drag.sourceIndex, drag.key);
        e->acceptProposedAction();
        if (next != preview->keys)
            preview->onChanged(next);
    }

private:
    // 只接「预览条把某一条拖回可用区」：来源必须是预览条、格式必须是 move、
    // 下标必须指向同一条。翻页组与锁不从这里移除（翻页组删掉会被 sanitize
    // 补回锁前，等于漂移）。
    bool acceptsPreviewMove(const QDropEvent *e) const
    {
        if (!preview || !dockDragFromPreview(e, preview))
            return false;
        const DockLayout::DragPayload p = dockMimePayload(e->mimeData());
        if (!p.valid || p.fromPalette)
            return false;
        if (p.key == QLatin1String(DockLayout::Key::Pager)
            || p.key == QLatin1String(DockLayout::Key::Lock))
            return false;
        return p.sourceIndex >= 0 && p.sourceIndex < preview->keys.size()
               && preview->keys.at(p.sourceIndex) == p.key;
    }
};

// 右键命令处理器与 WebP/PSD/PSB 缩略图分开检查；核对 InprocServer32 的完整
// DLL 路径（不再只比文件名），区分 未安装 / 未注册 / 指向其他安装 / 当前
// 安装已注册。右键命令核对 64 与 32 位两个视图（安装器把 solethumb-<ver>.dll
// 写 64 位视图、solethumb32-<ver>.dll 写 WOW6432Node；兼容旧版 quikthumb*.dll）。
// ---------------------------------------------------------------------------
// 壳扩展 DLL 定位。0.5.4 起安装的是带版本号的文件名（64 位 solethumb-<ver>.dll、
// 32 位 solethumb32-<ver>.dll，兼容旧版 quikthumb*.dll）：升级换新文件名，旧文件
// 即使被资源管理器占用删不掉也会留在目录里，所以同目录可能同时存在多个版本 ——
// 按版本号取最高的一份。只有一份带版本号的都没有时，才回退到无版本号 DLL。
// ---------------------------------------------------------------------------
// 壳扩展注册探测（2026-11-13 修订，上下文菜单派单 §3）：
// 右键命令处理器与 WebP/PSD/PSB 缩略图分开检查；核对 InprocServer32 记录的
// DLL 路径（不再只比文件名），区分未安装 / 未注册 / 指向旧目录 / 当前安装已注册。
// 右键命令核对 64 与 32 位两个视图（安装器把 solethumb-<ver>.dll 写 64 位视图、
// solethumb32-<ver>.dll 写 WOW6432Node；兼容旧版 quikthumb*.dll）。
// ---------------------------------------------------------------------------
QString qvShellDllInDir(const QString &appDir, bool is32)
{
    const QStringList prefixes = is32
        ? QStringList{ QStringLiteral("solethumb32-"), QStringLiteral("quikthumb32-") }
        : QStringList{ QStringLiteral("solethumb-"), QStringLiteral("quikthumb-") };
    QString bestName;
    QVersionNumber bestVer;
    const QFileInfoList entries = QDir(appDir).entryInfoList(QDir::Files);
    for (const QFileInfo &fi : entries) {
        const QString name = fi.fileName();
        if (!name.endsWith(QStringLiteral(".dll"), Qt::CaseInsensitive))
            continue;
        for (const QString &prefix : prefixes) {
            if (!name.startsWith(prefix, Qt::CaseInsensitive))
                continue;
            const QVersionNumber ver = QVersionNumber::fromString(
                name.mid(prefix.size(), name.size() - prefix.size() - 4));
            if (ver.isNull())
                continue;
            const bool isNew = prefix.startsWith(QStringLiteral("solethumb"));
            const bool bestIsNew = bestName.startsWith(QStringLiteral("solethumb"), Qt::CaseInsensitive);
            const int cmp = QVersionNumber::compare(ver, bestVer);
            if (bestName.isEmpty() || cmp > 0 || (cmp == 0 && isNew && !bestIsNew)) {
                bestName = name;
                bestVer = ver;
            }
            break;
        }
    }
    if (!bestName.isEmpty())
        return appDir + QLatin1Char('/') + bestName;
    const QStringList legacys = is32
        ? QStringList{ appDir + QStringLiteral("/solethumb32.dll"), appDir + QStringLiteral("/quikthumb32.dll") }
        : QStringList{ appDir + QStringLiteral("/solethumb.dll"), appDir + QStringLiteral("/quikthumb.dll") };
    for (const QString &legacy : legacys) {
        if (QFileInfo::exists(legacy))
            return legacy;
    }
    return QString();
}

bool shellExtDllPresent()
{
    const QString appDir = QCoreApplication::applicationDirPath();
    return !qvShellDllInDir(appDir, false).isEmpty()
        || !qvShellDllInDir(appDir, true).isEmpty();
}

namespace {

enum ShellRegState {
    ShellNotInstalled,   // 本机没有可用的注册记录，本安装也没有壳扩展文件
    ShellNotRegistered,  // 本安装带壳扩展文件，但注册表没有指向它的记录
    ShellOtherInstall,   // 注册表指向另一处安装的 solethumb*.dll / quikthumb*.dll
    ShellRegistered      // 注册表指向本安装的 DLL（当前安装已注册）
};

struct ShellComponent {
    ShellRegState state = ShellNotInstalled;
    QString boundPath;   // 注册表当前指向的 DLL（「指向其他安装」详情展示用）
};

// 右键菜单 Handler 的注册位置。0.5.4 起逐扩展名一份；与 shell-ext/src/module.cpp
// 的 kSupportedExts 保持一致（菜单本来就只在这些格式上出现）。
const char *const kShellMenuExts[] = {".png", ".jpg",  ".jpeg", ".bmp", ".gif",
                                      ".webp", ".tif", ".tiff", ".psd", ".psb"};

// 归一化路径比较（分隔符与大小写不敏感）
bool qvSamePath(const QString &a, const QString &b)
{
    const QString na = QDir::fromNativeSeparators(a).trimmed();
    const QString nb = QDir::fromNativeSeparators(b).trimmed();
    return !na.isEmpty() && na.compare(nb, Qt::CaseInsensitive) == 0;
}

// 读注册表键的默认值。keyPath 形如
// HKEY_LOCAL_MACHINE\Software\Classes\...\InprocServer32；32 位视图用
// 字面 WOW6432Node 路径（64 位进程直接可读）。先查 HKLM 再查 HKCU
//（regsvr32 /i 按用户注册时写 HKCU）。
QString qvRegDefault(const QString &keyPath)
{
    const QString roots[] = {
        QStringLiteral("HKEY_LOCAL_MACHINE"),
        QStringLiteral("HKEY_CURRENT_USER"),
    };
    for (const QString &root : roots) {
        QSettings reg(root + QLatin1Char('\\') + keyPath,
                      QSettings::NativeFormat);
        const QString v = reg.value(QStringLiteral(".")).toString();
        if (!v.isEmpty())
            return v;
    }
    return QString();
}

// 只读 HKEY_CURRENT_USER 下的默认值：Explorer 取缩略图时按用户注册优先，
// 「被别家占用」必须按 HKCU 判断，不能只看 HKLM 写的是谁。
QString qvRegDefaultUser(const QString &keyPath)
{
    QSettings reg(QStringLiteral("HKEY_CURRENT_USER\\") + keyPath,
                  QSettings::NativeFormat);
    return reg.value(QStringLiteral(".")).toString();
}

// 由「注册表指向的 DLL 路径 + 本安装 DLL 是否在」推导四态。
// appDir 用来识别「指向本安装目录里的另一份 solethumb*.dll / quikthumb*.dll」——
// 那是同一套安装的旧版本号文件（升级后才换成当前版本），仍算本安装已注册，不能误报。
ShellRegState qvStateFromPath(const QString &bound, const QString &ourDll,
                              const QString &appDir, bool dllFilePresent)
{
    if (bound.isEmpty())
        return dllFilePresent ? ShellNotRegistered : ShellNotInstalled;
    if (qvSamePath(bound, ourDll))
        return ShellRegistered;
    const bool isOurDllName = bound.contains(QStringLiteral("solethumb"), Qt::CaseInsensitive)
                              || bound.contains(QStringLiteral("quikthumb"), Qt::CaseInsensitive);
    if (isOurDllName
        && qvSamePath(QFileInfo(QDir::fromNativeSeparators(bound)).absolutePath(),
                      appDir))
        return ShellRegistered;
    if (isOurDllName)
        return ShellOtherInstall;
    return dllFilePresent ? ShellNotRegistered : ShellNotInstalled;
}

} // namespace

// 右键命令处理器注册态：handler 键 + 64/32 位 CLSID 的 InprocServer32 全部
// 指向本安装才算「已注册」；任一指向别处即为「指向其他安装」；位数不全为
// 「部分注册」。partial 返回 true 时 state 是 Registered 但位数不全。
static ShellComponent probeShellMenu()
{
    ShellComponent out;
    const QString appDir = QCoreApplication::applicationDirPath();
    const QString dll64 = qvShellDllInDir(appDir, false);
    const QString dll32 = qvShellDllInDir(appDir, true);

    // handler 键：逐扩展名任一份指向本产品即算已注册（SoleView 优先，兼容旧 QuikView 键）；
    // 再看 0.5.3 及以前的 `*` 宽注册（升级时由安装器清掉，清掉前仍视为已注册）。
    bool handlerBound = false;
    for (const char *ext : kShellMenuExts) {
        const QString keyNew =
            QStringLiteral("Software\\Classes\\%1\\shellex\\"
                           "ContextMenuHandlers\\SoleView")
                .arg(QLatin1String(ext));
        const QString keyOld =
            QStringLiteral("Software\\Classes\\%1\\shellex\\"
                           "ContextMenuHandlers\\QuikView")
                .arg(QLatin1String(ext));
        if (qvRegDefault(keyNew).compare(
                QStringLiteral("{C9FFAFAD-7C1C-4CCC-A37C-A075ED1F27AF}"),
                Qt::CaseInsensitive) == 0
            || qvRegDefault(keyOld).compare(
                   QStringLiteral("{C9FFAFAD-7C1C-4CCC-A37C-A075ED1F27AF}"),
                   Qt::CaseInsensitive) == 0) {
            handlerBound = true;
            break;
        }
    }
    if (!handlerBound) {
        handlerBound =
            qvRegDefault(QStringLiteral("Software\\Classes\\*\\shellex\\"
                                        "ContextMenuHandlers\\SoleView"))
                .compare(
                    QStringLiteral("{C9FFAFAD-7C1C-4CCC-A37C-A075ED1F27AF}"),
                    Qt::CaseInsensitive) == 0
            || qvRegDefault(QStringLiteral("Software\\Classes\\*\\shellex\\"
                                           "ContextMenuHandlers\\QuikView"))
                   .compare(
                       QStringLiteral("{C9FFAFAD-7C1C-4CCC-A37C-A075ED1F27AF}"),
                       Qt::CaseInsensitive) == 0;
    }

    const QString clsid64 = qvRegDefault(QStringLiteral(
        "Software\\Classes\\CLSID\\{C9FFAFAD-7C1C-4CCC-A37C-A075ED1F27AF}\\InprocServer32"));
    const QString clsid32 = qvRegDefault(QStringLiteral(
        "Software\\Classes\\WOW6432Node\\CLSID\\{C9FFAFAD-7C1C-4CCC-A37C-A075ED1F27AF}\\InprocServer32"));

    const ShellRegState s64 =
        (handlerBound ? qvStateFromPath(clsid64, dll64, appDir, !dll64.isEmpty())
                      : (dll64.isEmpty() ? ShellNotInstalled : ShellNotRegistered));
    const ShellRegState s32 =
        (handlerBound ? qvStateFromPath(clsid32, dll32, appDir, !dll32.isEmpty())
                      : (dll32.isEmpty() ? ShellNotInstalled : ShellNotRegistered));

    // 综合位数：任一指向别处 → 其他安装；两者都已注册 → 已注册（位数全）；
    // 只有一边 → 部分注册（state=Registered + partial 标记由位数比较得出）
    if (s64 == ShellOtherInstall || s32 == ShellOtherInstall) {
        out.state = ShellOtherInstall;
        out.boundPath = s64 == ShellOtherInstall ? clsid64 : clsid32;
        return out;
    }
    const bool ok64 = s64 == ShellRegistered;
    const bool ok32 = s32 == ShellRegistered;
    if (ok64 && ok32) {
        out.state = ShellRegistered;
        out.boundPath = QStringLiteral("64+32");
    } else if (ok64 || ok32) {
        out.state = ShellRegistered;   // 部分注册：boundPath 记录已绑定位数
        out.boundPath = ok64 ? QStringLiteral("64") : QStringLiteral("32");
    } else {
        out.state = (dll64.isEmpty() && dll32.isEmpty()) ? ShellNotInstalled
                                                         : ShellNotRegistered;
    }
    return out;
}

// 文件缩略图注册态（.ext\ShellEx\{类别} → 缩略图 CLSID → 本安装 DLL）
// 被别家缩略图处理器占住时统一报 ShellOtherInstall + 占用方 CLSID：
// 产品语义是「检测到被别人占用就提示、不接管」，所以不覆盖、只如实展示。
static ShellComponent probeShellThumb(const QString &ext)
{
    ShellComponent out;
    const QString appDir = QCoreApplication::applicationDirPath();
    const QString dll64 = qvShellDllInDir(appDir, false);
    const QString ourClsid =
        QStringLiteral("{D8A1C4E2-7B35-4F69-92A4-5C6D7E8F1A2B}");
    const QString extKey = QStringLiteral(
        "Software\\Classes\\%1\\ShellEx\\{e357fccd-a995-4576-b01f-234630154e96}")
                               .arg(ext);

    // 用户级优先：HKCU 写着别家 CLSID 时 Explorer 用的是对方的缩略图，
    // 这时哪怕 HKLM 写着本产品也不能报「已注册」。
    const QString userBound = qvRegDefaultUser(extKey);
    if (!userBound.isEmpty()
        && userBound.compare(ourClsid, Qt::CaseInsensitive) != 0) {
        out.state = ShellOtherInstall;
        out.boundPath = userBound;
        return out;
    }

    const QString bound = qvRegDefault(extKey);
    const bool boundToUs = bound.compare(ourClsid, Qt::CaseInsensitive) == 0;
    if (!bound.isEmpty() && !boundToUs && bound.startsWith(QLatin1Char('{'))) {
        // HKLM 上是别家处理器的 CLSID（不是 DLL 路径）：同样是「被占用」
        out.state = ShellOtherInstall;
        out.boundPath = bound;
        return out;
    }
    const QString clsid = boundToUs
        ? qvRegDefault(QStringLiteral(
            "Software\\Classes\\CLSID\\{D8A1C4E2-7B35-4F69-92A4-5C6D7E8F1A2B}\\InprocServer32"))
        : bound;
    out.state = qvStateFromPath(clsid, dll64, appDir, !dll64.isEmpty());
    out.boundPath = clsid;
    return out;
}

// ---------------------------------------------------------------------------
// 键盘页行区：高度按整行吸附（行 32 + 分隔线 1），自己滚。
// 起因（2026-11-04 09:44 用户截图）：表格直接放页面里时，内容区底边会把最后
// 一行「删除」切成半行，看上去像被裁坏。改成整行数高度后，要么完整显示某一行，
// 要么整行藏起来等滚动，不会再出现半行。
// ---------------------------------------------------------------------------
class KeyRowsArea : public QScrollArea
{
public:
    explicit KeyRowsArea(QWidget *parent = nullptr) : QScrollArea(parent)
    {
        setFrameShape(QFrame::NoFrame);
        setWidgetResizable(true);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        // sizeHint 跟随内容：行区不再吃 stretch（M-05），若仍用 QScrollArea 的默认
        // sizeHint（与内容无关的预置值），表格只按 360 高分配、键盘行会被逼出滚动条。
        setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);
    }

    // hint / head 是行区之外、同样占据纵向空间的固定部件。
    // extra：行区之外新增的部件（键盘页状态图例），也要从可用高度里扣掉，
    // 否则键盘行会算出过高、表格底部越出页面。其余页不传，行为不变。
    void snapTo(QWidget *hint, QWidget *head, int rowStep, QWidget *extra = nullptr,
                int fixedContent = 0)
    {
        m_hint = hint;
        m_head = head;
        m_extra = extra;
        m_step = rowStep;
        m_fixedContent = fixedContent;
        QWidget *w = parentWidget();
        while (w && !qobject_cast<QScrollArea *>(w)) {
            w = w->parentWidget();
        }
        if (auto *outer = qobject_cast<QScrollArea *>(w)) {
            m_outer = outer;
            m_page = outer->widget();
            outer->viewport()->installEventFilter(this);
            outer->installEventFilter(this);
            if (m_page)
                m_page->installEventFilter(this);
        }
        apply();
        // showEvent 时布局还没激活，viewport 高度常是旧值；等一轮事件循环再算一次。
        QTimer::singleShot(0, this, [this]() { apply(); });
    }

protected:
    bool eventFilter(QObject *o, QEvent *e) override
    {
        // 页面在 QStackedWidget 里时，隐藏页的 geometry 会先被清空、显示时才重排；
        // 只监听 viewport 的 Resize 会读到旧高度。这里把外层滚动区、viewport、页面
        // 本体一起监听，统一走 queued 重算，等布局激活后再取最终几何。
        if (e->type() == QEvent::Resize || e->type() == QEvent::Show) {
            if (m_outer && (o == m_outer || o == m_outer->viewport() || o == m_page))
                scheduleApply();
        }
        return QScrollArea::eventFilter(o, e);
    }

    void showEvent(QShowEvent *e) override
    {
        QScrollArea::showEvent(e);
        scheduleApply();
    }

    // 高度直接由内容 sizeHint 决定：QScrollArea 默认 sizeHint 是固定值（360），
    // 与 AdjustToContents 无关——stretch=0 时布局按 sizeHint 给高度，所以必须自己重写。
    // NoFrame 时 frameWidth()=0，高度 = 内容 sizeHint 高度。宽度沿用父类（跟随外层表格）。
    // stretch 模式（键盘页 2026-11-11 起）：表格吃满页面剩余高度，行区可压缩，
    // sizeHint 必须给一个小值；否则 QBoxLayout 先按内容自然高分配，页面被撑出
    // 外层滚动条。滚动范围仍由 widget 内容决定，不受这里影响。
    QSize sizeHint() const override
    {
        return QSize(QScrollArea::sizeHint().width(), 120);
    }

private:
    void scheduleApply()
    {
        // 重算放到下一轮事件循环：等页面/视口布局激活完，读到的才是最终高度。
        if (m_applyQueued)
            return;
        m_applyQueued = true;
        QTimer::singleShot(0, this, [this]() {
            m_applyQueued = false;
            apply();
        });
    }

    void apply()
    {
        if (!m_hint || !m_head || !m_outer) {
            return;
        }
        // 内容自然高 = 13 行 + 12 条分隔线 + 底部 12px 安全留白（在 rowsBox margin 里）
        const int natural = widget() ? qMax(1, widget()->sizeHint().height())
                                     : m_step * 13;
        // 可用高 = 外层可视高 − 提示行 − 表头 − 表格上下 1px 边框。
        // 页面 layout 在这三段之外已无其它纵向占用（margins/spacing 均 0，
        // 表格外 spacing 已随 M-05 删除），不再重复扣减。
        constexpr int kTableBorder = 2;
        // 分组头等固定内容也占纵向空间：先扣掉，再按整行数封顶。
        const int avail = m_outer->viewport()->height() - m_hint->height()
                          - m_head->height() - (m_extra ? m_extra->height() : 0)
                          - kTableBorder - m_fixedContent;

        // 高度两步走：
        // 1) 窗口够高 → 就取内容自然高，表格不再吃满页面，剩余纵向空间由页面底部弹簧吸收；
        // 2) 窗口不够高 → 封顶到「k 整行」= k*33−1（k 行 + (k−1) 条线），仅行区内部滚动，
        //    页面不出现外层滚动条；k 下限 1，避免极矮窗口算出 0。
        // 统一用固定高度而不是只设 maximumHeight：表格已不再是 stretch 项，
        // 只设 max 时布局仍按 sizeHint 撑开，封顶不会真正生效。
        int target = natural;
        if (avail < natural) {
            const int k = qBound(1, avail / m_step, 14);
            target = k * m_step - 1;
        }
        if (maximumHeight() != target) {
            setFixedHeight(target);
            updateGeometry();
        }
    }

    QWidget *m_hint = nullptr;
    QWidget *m_head = nullptr;
    QWidget *m_extra = nullptr;
    QWidget *m_page = nullptr;
    QScrollArea *m_outer = nullptr;
    int m_step = 33;
    int m_fixedContent = 0;   // 分组头等不参与整行吸附的固定内容高
    bool m_applyQueued = false;
};

// ---------------------------------------------------------------------------
// v2 checkbox（2026-11-11 修订）：表格内逐项启用用它，16×16 外框、勾选为
// 中性填充 + 对比色勾（不是蓝色）。自绘而不用 QSS ::indicator，原因有二：
//   1) 深/浅主题的勾色需要跟随填充色反转，QSS 只能靠两张位图；
//   2) 焦点环只在键盘导航时出现（kbFocus），和 PillToggle 用同一套规则。
// 命中区 24×24：16 外框 + 2px 环 + 2px 外距，正好满足规格的外距要求。
// ---------------------------------------------------------------------------
class V2CheckBox : public QCheckBox
{
public:
    explicit V2CheckBox(QWidget *parent = nullptr) : QCheckBox(parent)
    {
        setText(QString());
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
        setFixedSize(24, 24);
    }

    QSize sizeHint() const override { return QSize(24, 24); }
    QSize minimumSizeHint() const override { return QSize(24, 24); }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        const QRectF box((width() - 16) / 2.0, (height() - 16) / 2.0, 16, 16);
        const bool on = isChecked();
        QColor fill = on ? UiStyle::fluent::switchOffColor() : QColor(0, 0, 0, 0);
        QColor line = on ? UiStyle::fluent::switchOffColor()
                         : (underMouse() ? UiStyle::fluent::descColor()
                                         : UiStyle::fluent::borderColor());
        if (!isEnabled())
            p.setOpacity(0.45);

        p.setPen(QPen(line, 1));
        p.setBrush(fill);
        p.drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);

        if (on) {
            const QColor mark(Qt::white);
            QPainterPath path;
            path.moveTo(box.left() + 3.6, box.center().y() + 0.2);
            path.lineTo(box.left() + 6.4, box.bottom() - 3.8);
            path.lineTo(box.right() - 3.2, box.top() + 4.0);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(mark, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawPath(path);
        }

        if (isEnabled())
            p.setOpacity(1.0);
        if (hasFocus() && property("kbFocus").toBool()) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(UiStyle::fluent::accentColor(), 2));
            p.drawRoundedRect(box.adjusted(-2, -2, 2, 2), 5, 5);
        }
    }

    bool hitButton(const QPoint &pos) const override { return rect().contains(pos); }
};

// ---------------------------------------------------------------------------
// v2 pop-up（2026-11-11 修订）：持续显示互斥值的字段。
// 规格：行内左文右箭头、当前值、选中项有勾 + 中性底、禁用项灰显并把原因写在
// 次行、菜单宽度按最长值扩展（上限 290）、方向键跳过禁用项、Enter 提交、
// Esc 取消并恢复触发器焦点。QComboBox 本身已提供键盘语义与焦点恢复，
// 这里只替换弹出项绘制与几何。
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// 导航图标：语义 id 交给 AppIcon（图标统一派单 2026-11-18）。
// 历史实现是「不依赖 Qt6::Svg，用 QPainter 画 16px 线性几何图形」；方案 A 落地后
// 那条限制不成立，手绘分支随之删除，只保留语义映射，避免两套真源。
// 颜色仍由调用方给（底板上的白色 / 禁用态半透明），与文字间距保持 9px。
// ---------------------------------------------------------------------------
enum class NavGlyph { Gear, Eye, Image, Dock, Picture, Doc, Cache, Link, Keyboard, Mouse,
                     Bookmark, ContextMenu, Menu, More, Globe, Info };

// 语义 → AppIcon id。顺序沿用历史枚举，避免调用点大改。
const char *navGlyphId(NavGlyph glyph)
{
    switch (glyph) {
    case NavGlyph::Gear:        return "settings";        // 一般
    case NavGlyph::Eye:         return "apps";            // 浏览
    case NavGlyph::Image:       return "color";           // 主题与材质：配色/主题
    case NavGlyph::Dock:        return "list";            // 底栏与工具栏：底岛/工具条
    case NavGlyph::Picture:     return "eye";             // 画面信息：画面上的浮层与提示
    case NavGlyph::Doc:         return "image-edit";      // 渲染与画质
    case NavGlyph::Cache:       return "stack";           // 缓存与载入：缓存层
    case NavGlyph::Link:        return "link";            // 格式关联
    case NavGlyph::Keyboard:    return "keyboard";        // 键盘
    case NavGlyph::Mouse:       return "cursor";          // 鼠标
    case NavGlyph::Bookmark:    return "bookmark";        // 书签
    case NavGlyph::Menu:        return "text-bullet-list";// 上下文菜单
    case NavGlyph::ContextMenu: return "list-tree";       // 查看器右键菜单（大纲）
    case NavGlyph::More:        return "options";         // 杂项
    case NavGlyph::Globe:       return "language";        // 语言
    case NavGlyph::Info:        return "info";            // 关于
    }
    return "settings";
}

void paintNavGlyph(QPainter &p, NavGlyph glyph, const QRect &box, const QColor &color,
                   AppIcon::Style style)
{
    AppIcon::paint(p, QLatin1String(navGlyphId(glyph)), QRectF(box), color, style);
}

// navItem：QSS 负责背景/边框，图标与文字自绘（图标 16px + 间距 9px + 左内边距 11px）
class NavItemButton : public QPushButton
{
public:
    NavItemButton(const QString &text, NavGlyph glyph, QWidget *parent = nullptr,
                  bool muted = false, int categoryIndex = -1)
        : QPushButton(text, parent), m_glyph(glyph), m_muted(muted),
          m_category(categoryIndex)
    {
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QStyleOptionButton opt;
        initStyleOption(&opt);
        const QString label = opt.text;
        opt.text.clear();

        QStylePainter p(this);
        // 整行选中 / 悬停底色由 QSS 的 #navItem:checked / :hover 绘制。
        p.drawControl(QStyle::CE_PushButton, opt);

        // 定稿：20×20 实色圆角底板（半径 5）+ 16×16 网格白色线性图形。
        // 主题切换保留类别色，选中只用整行底色与 600 字重表达。
        const int plateSize = 22;   // v2：底板 22×22、圆角 6
        const int pad = 10;
        const QRect plate(pad, (height() - plateSize) / 2, plateSize, plateSize);
        QColor plateColor = m_muted ? UiStyle::color(UiStyle::fluent::neutralIcon())
                                    : UiStyle::fluent::categoryColor(m_category);
        if (!isEnabled())
            plateColor.setAlpha(140);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(plateColor);
        p.drawRoundedRect(plate, 6, 6);

        const int glyphSize = 16;
        // 设置导航：选中项 Filled，其余 Regular（2026-11-19 定稿状态规则）。
        paintNavGlyph(p, m_glyph,
                      QRect(plate.x() + (plateSize - glyphSize) / 2,
                            plate.y() + (plateSize - glyphSize) / 2,
                            glyphSize, glyphSize),
                      QColor(255, 255, 255),
                      isChecked() ? AppIcon::Style::Filled : AppIcon::Style::Regular);

        QFont f = font();
        if (isChecked())
            f.setWeight(QFont::DemiBold);
        p.setFont(f);
        QColor labelColor = UiStyle::fluent::textColor();
        if (!isEnabled())
            labelColor = UiStyle::fluent::descColor();
        else if (isChecked())
            labelColor = UiStyle::fluent::navSelTextColor();
        p.setPen(labelColor);
        const int gap = 9;
        const int textX = plate.right() + gap;
        p.drawText(QRect(textX, 0, width() - textX - 8, height()),
                   Qt::AlignVCenter | Qt::AlignLeft, label);
    }

    void enterEvent(QEnterEvent *e) override
    {
        QPushButton::enterEvent(e);
        update();
    }
    void leaveEvent(QEvent *e) override
    {
        QPushButton::leaveEvent(e);
        update();
    }

private:
    NavGlyph m_glyph;
    bool m_muted = false;
    int m_category = -1;
};

// 空热键占位修正：QKeySequenceEdit 内部的 QLineEdit 在构造后才挂上，
// 构造期 findChild 拿不到；在 Polish/Show 时再把占位文案换成中文「未设置」（Muted 色）。
class KeySeqPlaceholderFixer : public QObject
{
public:
    explicit KeySeqPlaceholderFixer(QKeySequenceEdit *edit) : QObject(edit)
    {
        edit->installEventFilter(this);
    }
protected:
    bool eventFilter(QObject *, QEvent *ev) override
    {
        if (ev->type() == QEvent::Polish || ev->type() == QEvent::Show) {
            if (auto *le = static_cast<QKeySequenceEdit *>(parent())->findChild<QLineEdit *>()) {
                apply(le);
                // QKeySequenceEdit::clear()/resetState() 会把占位重置回英文
                // "Press shortcut"；文本重新变空时（含 Esc 清空）补回中文占位。
                if (!m_watchingEmpty) {
                    m_watchingEmpty = true;
                    // 延迟到事件循环：resetState() 里 setText 之后紧接着会写回英文占位，
                    // 必须等它写完再覆盖，否则又被冲掉。编辑结束（焦点离开也走
                    // finishEditing→resetState）同样要补一次。
                    auto *edit = static_cast<QKeySequenceEdit *>(parent());
                    auto reapply = [le]() {
                        QTimer::singleShot(0, le, [le]() {
                            if (le->text().isEmpty())
                                apply(le);
                        });
                    };
                    connect(le, &QLineEdit::textChanged, this, [reapply](const QString &t) {
                        if (t.isEmpty())
                            reapply();
                    });
                    connect(edit, &QKeySequenceEdit::editingFinished, this, reapply);
                }
            }
        }
        return false;
    }
private:
    bool m_watchingEmpty = false;
    static void apply(QLineEdit *le)
    {
        // QKeySequenceEdit 不会替内部编辑框保留完整高度；明确固定到键帽的
        // 26px 外形，避免全局 QLineEdit 最小高度把它压成一条矮槽。
        le->setFixedHeight(26);
        const bool editing = le->parentWidget()
            && le->parentWidget()->property("state").toString()
                   == QLatin1String("editing");
        le->setPlaceholderText(editing
            ? QCoreApplication::translate("SettingsDialog", "按下组合键…")
            : QCoreApplication::translate("SettingsDialog", "未设置"));
        QPalette pal = le->palette();
        pal.setBrush(QPalette::PlaceholderText, UiStyle::muted());
        le->setPalette(pal);
    }
};

// Qt 6.11 的 QKeySequenceEdit 会把 Esc 本身记成键位（只有「全选文本后按 Backspace」
// 才清空），而键盘页提示承诺「Esc 清空」。这里在编辑框上补一个过滤器：焦点在热键
// 编辑框内按 Esc → 清空为「未设置」，不再把 Esc 存成快捷键；其余情况 Esc 仍照常
// 交给对话框（关闭设置）。
class KeySeqEscClearFilter : public QObject
{
public:
    explicit KeySeqEscClearFilter(QKeySequenceEdit *edit) : QObject(edit), m_edit(edit)
    {
        edit->installEventFilter(this);
        hookInner();
        // 内部 QLineEdit 在构造后才由 QKeySequenceEdit 挂上；补一次延迟安装，
        // 否则 Esc 会漏到 QDialog::reject 把整个设置窗口关掉（2026-11-11 实测）。
        QTimer::singleShot(0, this, [this]() { hookInner(); });
    }

protected:
    bool eventFilter(QObject *, QEvent *ev) override
    {
        if (ev->type() == QEvent::Show || ev->type() == QEvent::Polish)
            hookInner();
        if (ev->type() == QEvent::KeyPress) {
            auto *ke = static_cast<QKeyEvent *>(ev);
            if (ke->key() == Qt::Key_Escape && !ke->isAutoRepeat()) {
                m_edit->clear();
                return true;   // 吃掉 Esc：不再向上冒泡关闭对话框
            }
        }
        return false;
    }

private:
    void hookInner()
    {
        if (m_hooked)
            return;
        // 焦点实际落在内部 QLineEdit（QKeySequenceEdit 设了 focusProxy），键事件先到它。
        if (auto *le = m_edit->findChild<QLineEdit *>()) {
            le->installEventFilter(this);
            m_hooked = true;
        }
    }

    QKeySequenceEdit *m_edit;
    bool m_hooked = false;
};

// 键盘页热键框状态（2026-11-09 样板）：把「已设置 / 未设置 / 正在录入」写成动态
// 属性 state，交给 QSS 属性选择器；冲突态由整行 [conflict="true"] 级联，不在这里判。
// 属性变化后必须对容器和内部 QLineEdit 都重新 polish，否则后代选择器不会重算。
class KeySeqStateFilter : public QObject
{
public:
    explicit KeySeqStateFilter(QKeySequenceEdit *edit,
                               std::function<void()> onStateChanged = {})
        : QObject(edit), m_edit(edit), m_onStateChanged(onStateChanged)
    {
        edit->installEventFilter(this);
        if (auto *le = edit->findChild<QLineEdit *>())
            le->installEventFilter(this);
        connect(edit, &QKeySequenceEdit::keySequenceChanged, this,
                [this]() { schedule(); });
        schedule();
    }

    void schedule()
    {
        QTimer::singleShot(0, m_edit, [this]() { refresh(); });
    }

    void refresh()
    {
        const bool editing = m_edit->hasFocus()
            || (m_edit->focusProxy() && m_edit->focusProxy()->hasFocus());
        const QString state = editing ? QStringLiteral("editing")
            : (m_edit->keySequence().isEmpty() ? QStringLiteral("empty")
                                               : QStringLiteral("set"));
        if (m_edit->property("state").toString() != state) {
            m_edit->setProperty("state", state);
            m_edit->style()->unpolish(m_edit);
            m_edit->style()->polish(m_edit);
            if (auto *le = m_edit->findChild<QLineEdit *>()) {
                le->style()->unpolish(le);
                le->style()->polish(le);
            }
            m_edit->update();
        }
        // 录入时把旧值从显示上拿掉，键帽直接写「按下组合键…」（设计图 05）。
        // Qt 内部仍保留原序列：直接点走会走 finishEditing→resetState 恢复旧值，
        // 不会把「没按键就离开」误判成清空。
        if (auto *le = m_edit->findChild<QLineEdit *>()) {
            if (editing && !m_wasEditing && !le->text().isEmpty())
                le->clear();
            const QString want = editing ? tr("按下组合键…")
                : (m_edit->keySequence().isEmpty() ? tr("未设置") : QString());
            if (le->placeholderText() != want)
                le->setPlaceholderText(want);
            QPalette pal = le->palette();
            pal.setBrush(QPalette::PlaceholderText, UiStyle::muted());
            le->setPalette(pal);
            if (!editing && !m_edit->keySequence().isEmpty()) {
                QString shown = m_edit->keySequence().toString(QKeySequence::PortableText);
                shown.replace(QStringLiteral("Ctrl+"), QStringLiteral("Ctrl + "));
                shown.replace(QStringLiteral("Shift+"), QStringLiteral("Shift + "));
                shown.replace(QStringLiteral("Alt+"), QStringLiteral("Alt + "));
                shown.replace(QStringLiteral("Meta+"), QStringLiteral("Meta + "));
                shown.replace(QStringLiteral("Right"), QStringLiteral("→"));
                shown.replace(QStringLiteral("Left"), QStringLiteral("←"));
                if (le->text() != shown)
                    le->setText(shown);
            }
        }
        m_wasEditing = editing;

        // 行内「正在录入」与页首说明都靠这一次回调同步（含焦点进出）。
        if (m_onStateChanged)
            m_onStateChanged();
    }

protected:
    bool eventFilter(QObject *, QEvent *ev) override
    {
        const QEvent::Type t = ev->type();
        if (t == QEvent::FocusIn || t == QEvent::FocusOut
            || t == QEvent::Show || t == QEvent::Polish)
            schedule();
        return false;
    }

private:
    QKeySequenceEdit *m_edit;
    std::function<void()> m_onStateChanged;
    bool m_wasEditing = false;
};

// 13 个页签的图标（顺序必须与 addPage 调用顺序一致；漏项会让其后全部错一格）
// 通用 / 浏览 / 主题与材质 / 底栏与工具栏 / 画面信息 / 渲染与画质 / 缓存与载入 /
// 键盘 / 鼠标与滚轮 / 查看器右键菜单 / Windows 集成 / 扩展 / 关于。
NavGlyph navGlyphFor(int index)
{
    static const NavGlyph glyphs[] = { NavGlyph::Gear,        NavGlyph::Eye,
                                       NavGlyph::Image,       NavGlyph::Dock,
                                       NavGlyph::Picture,     NavGlyph::Doc,
                                       NavGlyph::Cache,       NavGlyph::Keyboard,
                                       NavGlyph::Mouse,       NavGlyph::ContextMenu,
#ifdef Q_OS_WIN
                                       NavGlyph::Link,
#endif
                                       NavGlyph::More,
                                       NavGlyph::Info };
    return (index >= 0 && index < int(sizeof(glyphs) / sizeof(glyphs[0])))
               ? glyphs[index]
               : NavGlyph::Menu;
}

// ---------------------------------------------------------------------------
// 动作选项总表（键盘页 / 鼠标页共用）。value 存 config key。
// ---------------------------------------------------------------------------
QList<QPair<QString, QString>> actionOptions()
{
    return {
        { QStringLiteral("none"),          QObject::tr("无操作") },
        { QStringLiteral("next"),          QObject::tr("翻下一张") },
        { QStringLiteral("prev"),          QObject::tr("翻上一张") },
        { QStringLiteral("next_frame"),    QObject::tr("下一帧") },
        { QStringLiteral("prev_frame"),    QObject::tr("上一帧") },
        { QStringLiteral("zoom_in"),       QObject::tr("放大") },
        { QStringLiteral("zoom_out"),      QObject::tr("缩小") },
        { QStringLiteral("pan"),           QObject::tr("拖拽平移") },
        { QStringLiteral("actual_size"),   QObject::tr("实际大小") },
        { QStringLiteral("fit"),           QObject::tr("适配窗口") },
        { QStringLiteral("slideshow"),     QObject::tr("幻灯片") },
        { QStringLiteral("fullscreen"),    QObject::tr("全屏切换") },
        { QStringLiteral("close"),         QObject::tr("关闭窗口") },
        { QStringLiteral("context_menu"),  QObject::tr("上下文菜单") },
        { QStringLiteral("open"),          QObject::tr("打开") },
        // 兼容旧配置的别名动作名（旧鼠标映射仍可指到它），行为与「打开」同一条入口。
        // 独立 crop 命令已在 4b643ff 退役，不再列为可选动作。
        { QStringLiteral("openfolder"),    QObject::tr("打开（备用键）") },
        { QStringLiteral("favorite"),      QObject::tr("收藏") },
        { QStringLiteral("del"),           QObject::tr("删除") },
    };
}

// 到达首尾行为选项
QList<QPair<QString, QString>> lastFileOptions()
{
    return {
        { QStringLiteral("first"), QObject::tr("转到首个文件") },
        { QStringLiteral("stop"),  QObject::tr("停止") },
        { QStringLiteral("ask"),   QObject::tr("询问") },
    };
}

// 语言下拉：跟随系统 + 全部 8 种界面语言。
// 多语言补齐派单（2026-11-15）：三批补齐后全部语言完整可用
// （737 条界面串全覆盖，菜单项与 .qm 一一对应）。
void populateLanguageCombo(QComboBox *combo)
{
    combo->addItem(QObject::tr("跟随系统"), QStringLiteral("system"));
    combo->addItem(QStringLiteral("中文(简体)"), QStringLiteral("zh_CN"));
    combo->addItem(QStringLiteral("中文(繁體)"), QStringLiteral("zh_TW"));
    combo->addItem(QStringLiteral("English"), QStringLiteral("en_US"));
    combo->addItem(QStringLiteral("日本語"), QStringLiteral("ja_JP"));
    combo->addItem(QStringLiteral("한국어"), QStringLiteral("ko_KR"));
    combo->addItem(QStringLiteral("Français"), QStringLiteral("fr_FR"));
    combo->addItem(QStringLiteral("Deutsch"), QStringLiteral("de_DE"));
    combo->addItem(QStringLiteral("Español"), QStringLiteral("es_ES"));
    combo->addItem(QStringLiteral("Русский"), QStringLiteral("ru_RU"));
    // 批次23 验收钩子：SOLEVIEW_TEST_LANG_EXTRA=1（兼容 QUIKVIEW_TEST_LANG_EXTRA=1）
    if (!qEnvironmentVariableIsEmpty("SOLEVIEW_TEST_LANG_EXTRA")
        || !qEnvironmentVariableIsEmpty("QUIKVIEW_TEST_LANG_EXTRA"))
        combo->addItem(QStringLiteral("Italiano"), QStringLiteral("it_IT"));
}

// 把 QSS 里的 @Token@ 占位符换成 UiStyle 常量：界面代码里不再出现裸色值。
QString withColorTokens(QString qss)
{
    // 令牌值按当前主题出深/浅两套（UiStyle::pick）；浅色值 2026-11-04 首版，
    // 以 Win11 浅色控件为基准，后续按实截图微调。
    static const struct {
        const char *key;
        const char *(*fn)();
    } tokens[] = {
        { "@DialogBg@",        []{ return UiStyle::pick("#232427", "#f2f3f5"); } },
        { "@GroupBg@",         []{ return UiStyle::pick("#222427", "#ffffff"); } },
        { "@Line@",            []{ return UiStyle::pick("rgba(255,255,255,0.085)", "rgba(0,0,0,0.085)"); } },
        { "@HeadBg@",          []{ return UiStyle::pick("#292b2f", "#e8e9eb"); } },
        { "@HeadText@",        []{ return UiStyle::pick("#9ca2aa", "#5f6368"); } },
        { "@Body@",            []{ return UiStyle::pick("#d5d7da", "#202124"); } },
        { "@Field@",           []{ return UiStyle::pick("#2d2f34", "#ffffff"); } },
        { "@FieldText@",       []{ return UiStyle::pick("#e0e2e4", "#1b1b1b"); } },
        { "@Border@",          []{ return UiStyle::pick("#787878", "#8a8a8a"); } },
        { "@BorderHover@",     []{ return UiStyle::pick("#686d75", "#6b6b6b"); } },
        { "@Accent@",          []{ return UiStyle::pick("#55c0f0", "#1689bd"); } },
        { "@DisabledTextSoft@",[]{ return UiStyle::pick("#6b7078", "#a0a0a0"); } },
        { "@DisabledBorder@",  []{ return UiStyle::pick("#3a3c40", "#d0d0d0"); } },
        { "@DisabledBg@",      []{ return UiStyle::pick("#26282b", "#f0f0f0"); } },
        { "@HintText@",        []{ return UiStyle::pick("#9aa0a6", "#6b7075"); } },
        { "@DisabledText@",    []{ return UiStyle::pick("#6f747a", "#a0a0a0"); } },
        { "@PureWhite@",       []{ return UiStyle::pick("#ffffff", "#101113"); } },
        { "@DangerBg@",        []{ return UiStyle::pick("rgba(196,43,28,0.20)", "rgba(196,43,28,0.12)"); } },
        { "@SetGroupBg@",      []{ return UiStyle::setGroupBg(); } },
        { "@SetGroupLine@",    []{ return UiStyle::setGroupLine(); } },
        { "@RowHover@",        []{ return UiStyle::setRowHover(); } },
        { "@RowTag@",          []{ return UiStyle::setRowTag(); } },
        // 「一般」v2 母版定稿的语义角色，全部映射到 UiStyle::fluent 令牌，
        // 设置页内部不另存色值。旧版蓝灰色值已全部作废。
        { "@GenTitleBg@",      []{ return UiStyle::fluent::titleBarBg(); } },
        { "@GenNavBg@",        []{ return UiStyle::fluent::navBg(); } },
        { "@OutlineBg@",       []{ return UiStyle::fluent::outlineBg(); } },
        { "@OutlineHeader@",   []{ return UiStyle::fluent::outlineAlt(); } },
        { "@OutlineDisabled@", []{ return UiStyle::fluent::outlineDisabled(); } },
        { "@GenContentBg@",    []{ return UiStyle::fluent::contentBg(); } },
        { "@GenCardBg@",       []{ return UiStyle::fluent::cardBg(); } },
        { "@GenCardLine@",     []{ return UiStyle::fluent::cardLine(); } },
        { "@GenRowLine@",      []{ return UiStyle::fluent::rowLine(); } },
        { "@GenFrameLine@",    []{ return UiStyle::fluent::frameLine(); } },
        { "@GenFooterLine@",   []{ return UiStyle::fluent::footerLine(); } },
        { "@GenText@",         []{ return UiStyle::fluent::text(); } },
        { "@GenDesc@",         []{ return UiStyle::fluent::desc(); } },
        { "@GenLink@",         []{ return UiStyle::fluent::link(); } },
        { "@GenAccent@",       []{ return UiStyle::fluent::focus(); } },
        { "@GenOnAccent@",     []{ return UiStyle::fluent::navSelText(); } },
        { "@GenNavSel@",       []{ return UiStyle::fluent::navSelected(); } },
        { "@ComboPressed@",    []{ return UiStyle::feedback::pressHex(); } },
        { "@GenHover@",        []{ return UiStyle::feedback::hoverHex(); } },
        { "@fbHover@",         []{ return UiStyle::feedback::hoverHex(); } },
        { "@fbPress@",         []{ return UiStyle::feedback::pressHex(); } },
        { "@GenCtrlBg@",       []{ return UiStyle::fluent::controlBg(); } },
        { "@GenCtrlLine@",     []{ return UiStyle::fluent::controlLine(); } },
        { "@GenDisabled@",     []{ return UiStyle::fluent::disabled(); } },
        { "@GenStatusOk@",     []{ return UiStyle::fluent::statusOk(); } },
        { "@GenStatusWarn@",   []{ return UiStyle::fluent::statusWarn(); } },
        { "@GenError@",        []{ return UiStyle::fluent::error(); } },
        { "@GenDangerBg@",     []{ return UiStyle::fluent::dangerBg(); } },
        { "@GenDangerLine@",   []{ return UiStyle::fluent::dangerLine(); } },
        { "@GenDangerIconText@", []{ return UiStyle::fluent::dangerIconText(); } },
    };
    for (const auto &t : tokens)
        qss.replace(QLatin1String(t.key), QLatin1String(t.fn()));
    return qss;
}

// 追加的几何/局部样式：只用 UiStyle 令牌，不引入新色板。
QString extraQss()
{
    return withColorTokens(QStringLiteral(R"(
QDialog { background: transparent; }
QFrame#dlgTitleBar { border-top-left-radius: 10px; border-top-right-radius: 10px; }
QFrame#dlgFooter { border-bottom-left-radius: 10px; border-bottom-right-radius: 10px; }

QFrame#formatGroup { background: @GroupBg@; border: 1px solid @Line@;
    border-radius: 7px; }
/* 设置页分组卡片（2026-11-07 排版统一）：低对比组底 + 1px 描边，行与行之间
   用同色 1px 分隔；整行悬停只提亮背景，不改控件尺寸。 */
QFrame#setGroup { background: @SetGroupBg@; border: 1px solid @SetGroupLine@;
    border-radius: 7px; }
QWidget#settingRow { background: transparent; }
QWidget#settingRow:hover { background: @RowHover@; border-radius: 6px; }
QWidget#rowControls { background: transparent; }
QFrame#rowLine { background: @SetGroupLine@; border: 0; max-height: 1px; }
QLabel#rowDesc { color: @HintText@; font-size: 11px; }
QLabel#rowTag { color: @RowTag@; font-size: 11px; }
QLabel#rowUnit { color: @HintText@; font-size: 11px; }
QLabel#setNote { color: @HintText@; font-size: 11px; }
QLabel#navEmpty { color: @HintText@; font-size: 11px; padding: 2px 2px 6px 2px; }
QFrame#keyTable { border: 1px solid @Line@; border-radius: 7px; }
QWidget#keyHead { background: @HeadBg@; }
QLabel#keyHeadCell { color: @HeadText@; font-size: 11px; }
QLabel#pageHint { color: @HintText@; font-size: 11px; }

QPushButton#miniBtn { min-height: 18px; max-height: 22px; padding: 0 9px; font-size: 10px;
    border-radius: 5px; }
/* 颜色按钮（ColorPickButton）已随第 18 期「背景段下线」删除，QSS 一并清掉 */
/* 键盘页「操作」列：只读动作名（原 flatCombo 可改绑，2026-11-04 锁死为标签） */
QLabel#keyAction { color: @Body@; font-size: 12px; }
/* 键盘页整行悬停（2026-11-09）：与一般页 settingRow 对齐，只提亮行底，
   不改行高/内边距。冲突行必须保持危险底色——`#keyRow:hover` 与
   `#keyRow[conflict="true"]` 特异性相同（id+伪类 / id+属性），冲突规则必须排在其后。 */
QWidget#keyRow { background: transparent; }
QWidget#keyRow:hover { background: @RowHover@; }
QWidget#keyRow[conflict="true"], QWidget#keyRow[conflict="true"]:hover {
    background: transparent; }

QLabel#valueText { color: @Body@; font-size: 11px; }

/* 键盘页热键编辑器（批次 D1 / 2026-11-06 下沿修复）：
   QKeySequenceEdit 是纯 QWidget 容器，自身不绘制 QSS 背景与边框——实际可见的
   底座/描边来自内部 QLineEdit。内部编辑框继承全局 QLineEdit 的 min-height:26px，
   在 26px 高的容器里被裁掉底部 1px 描边（用户图里从 Ctrl+O 到 Del 下边框全消失）。
   改法：容器透明无边框，底座/描边/悬停/焦点全部落到内部 QLineEdit，并解除
   min-height，让四边框完整落在容器内。焦点态由内部 QLineEdit:focus 提供。 */
QKeySequenceEdit { background: transparent; border: 0; padding: 0; }
QKeySequenceEdit QLineEdit { background: @Field@; color: @FieldText@;
    border: 1px solid @Border@; border-radius: 5px; font-size: 11px;
    padding: 0 6px; min-height: 0; }
QKeySequenceEdit QLineEdit:hover { border-color: @BorderHover@; }
QKeySequenceEdit QLineEdit:disabled { color: @DisabledTextSoft@;
    border-color: @DisabledBorder@; background: @DisabledBg@; }

/* 键盘页冲突态由 v2 段按键帽/文字表达，不再整行染色（2026-11-11 修订） */

/* 置灰（尚未实现）项的统一不可用态：文字压暗、底座与边框退到背景层，
   与可交互项一眼可分。UiStyle::dialogQss() 只给了 indicator:disabled，
   没有文字色，直接 setEnabled(false) 时文字仍与正常项同亮度、看不出差别，
   所以这里补一套。设置页底色由 paintEvent 固定为 DialogBg，DisabledText
   对比度约 3.3:1（满足禁用态 ≥3:1），可读且明确「不可点」。 */
QCheckBox:disabled { color: @DisabledText@; }
QLabel:disabled { color: @DisabledText@; }
/* 主题区「浅色模式」整行灰显：rowLabel / hint 是 id 选择器，特异性高于
   QLabel:disabled，必须显式补 id+pseudo，否则 setEnabled(false) 后文字亮度不变。 */
QLabel#rowLabel:disabled, QLabel#rowDesc:disabled,
QLabel#hint:disabled { color: @DisabledText@; }
QComboBox:disabled { color: @DisabledText@; background: @DisabledBg@; border-color: @DisabledBorder@; }
/* 下拉六态（SET-04 阶段 C）：底座/悬停/按下/焦点/展开列表全部走主题令牌。
   QComboBox:pressed 在部分平台不触发，另用 :open 覆盖弹层打开时的按下观感；
   焦点态用强调色描边，键盘 Tab 进入时可见，不加额外光晕避免改变控件尺寸。 */
QComboBox { background: @Field@; color: @FieldText@; border: 1px solid @Border@; }
QComboBox:hover { border-color: @BorderHover@; }
QComboBox:pressed, QComboBox:open { background: @HeadBg@; border-color: @Accent@; }
QComboBox:focus { border-color: @Accent@; }
QComboBox QAbstractItemView { background: @GroupBg@; color: @FieldText@;
    border: 1px solid @Line@; border-radius: 6px; padding: 4px;
    outline: 0; selection-background-color: @HeadBg@; selection-color: @FieldText@; }
QComboBox QAbstractItemView::item { min-height: 24px; padding: 0 8px; }
QComboBox QAbstractItemView::item:hover { background: @HeadBg@; }
QComboBox QAbstractItemView::item:selected { background: @HeadBg@; color: @FieldText@; }
QComboBox QAbstractItemView::item:disabled { color: @DisabledText@; }
/* 数值框（2026-11-07）：与下拉框同一套深浅主题边界与焦点样式。浅色主题
   此前只有全局 appQss（无 QSpinBox 规则）导致「只剩一条底线」，这里补齐。 */
QSpinBox { background: @Field@; color: @FieldText@; border: 1px solid @Border@;
    border-radius: 5px; padding: 0 6px; font-size: 12px; min-height: 28px; }
QSpinBox:hover { border-color: @BorderHover@; }
QSpinBox:focus { border-color: @Accent@; }
QSpinBox:disabled { color: @DisabledText@; background: @DisabledBg@; border-color: @DisabledBorder@; }
QLineEdit:disabled { color: @DisabledText@; background: @DisabledBg@; border-color: @DisabledBorder@; }
QPushButton:disabled { color: @DisabledText@; border-color: @DisabledBorder@; background: @HeadBg@; }

/* ===== 一般 / 键盘 两页样板（2026-11-09）=================================
   用属性选择器与 #keyTable / #keyLegend 后代限定，只作用于这两页；
   其余九页、菜单和弹窗不套用。色值一律走上面的 @Token@，不在此另造。 */
/* 一般页：分组标题提级为独立层级（页标题 21px → 说明 12px → 分组标题 13px/600） */
QLabel#sectionTitle[variant="page"] { font-size: 13px; font-weight: 600;
    color: @Body@; padding-bottom: 2px; }
/* 键盘页：表头与行区分层；三列表头加重，下边线用组卡片同色 1px */
QWidget#keyHead { border-bottom: 1px solid @SetGroupLine@; }
QLabel#keyHeadCell { font-size: 11px; font-weight: 600; color: @HeadText@; }
/* 状态图例：默认（鼠标移开）画面里就能读出热键框四种状态的含义 */
QWidget#keyLegend { background: transparent; }
QLabel#keyLegendChip { font-size: 10px; padding: 2px 8px; border-radius: 4px;
    background: @Field@; color: @FieldText@; border: 1px solid @Border@; }
QLabel#keyLegendChip[state="empty"] { background: transparent;
    color: @HintText@; border-style: dashed; }
QLabel#keyLegendChip[state="editing"] { color: @Accent@; border-color: @Accent@; }
QLabel#keyLegendChip[state="conflict"] { background: @DangerBg@;
    border-color: @DangerBg@; color: @Body@; }
/* 热键输入框：未设置用虚线 + 提示色；正在录入用强调色文字（不改边框宽度，
   避免 26px 容器里再次出现裁边）；冲突由整行 [conflict] 级联，压过前两态。 */
QKeySequenceEdit[state="empty"] QLineEdit { border-style: dashed; color: @HintText@; }
QKeySequenceEdit[state="editing"] QLineEdit { color: @Accent@; border-color: @Accent@; }
QWidget#keyRow[conflict="true"] QKeySequenceEdit QLineEdit {
    background: @Field@; border-color: @DangerBg@; color: @FieldText@; }

/* ===== 设置 › 一般 v2 母版定稿（2026-11-11）============================
   唯一基准：SoleView-一般页-母版定稿/{dark,light,compact}-v2.png +
   颜色与尺寸标注.md。上一版蓝灰色板（#24262B 系 / #83BBFF / 蓝色开关）
   已作废，这里不保留任何旧值。外壳规则只覆盖设置对话框内具名对象；
   一般页规则一律带 [fluent="v2"]。色值全部走 @Gen*@ 令牌。 */
/* —— 外壳：中性石墨黑三档表面，禁止蓝灰 / 蓝紫 —— */
/* 2026-11-17 去线：标题栏不再压底部分隔线，靠 #1a1b1d / #1c1d1f / #252628 三档
   底色直接分区（dialogQss 里那条旧 border-bottom 由这里的 border-bottom: 0 显式压掉，
   其他对话框不受影响）。底栏只留一道极淡顶线，保住「正文滚动区 / 固定按钮栏」的边界。 */
QWidget#dlgTitleBar { background: @GenTitleBg@; border-bottom: 0; }
QLabel#dlgTitle { color: @GenDesc@; font-size: 11px; }
QWidget#navRail { background: @GenNavBg@; }
QFrame#navDivider { background: @GenCardLine@; border: 0; }
/* 导航/正文之间的 1px 占位：2026-11-17 起与导航栏同色，等于没有竖线。 */
QFrame#navRailSeam { background: @GenNavBg@; border: 0; }
QWidget#contentPane { background: @GenContentBg@; }
QWidget#dlgFooter { background: @GenTitleBg@; border-top: 1px solid @GenFooterLine@; }
QLabel#footerNote { color: @GenDesc@; font-size: 11px; }
QLabel#navCaption { color: @GenDesc@; font-size: 11px; }
QLineEdit#navSearch { background: @GenCtrlBg@; color: @GenText@;
    border: 1px solid @GenCtrlLine@; border-radius: 7px;
    min-height: 30px; max-height: 30px; padding: 0 10px; font-size: 11px; }
QLineEdit#navSearch[kbFocus="true"]:focus { border: 2px solid @GenAccent@; padding: 0 9px; }
QFrame#hLine { background: @GenCardLine@; }
QPushButton#closeBtn { color: @GenDesc@; }
QPushButton#closeBtn:hover { background: @GenHover@; color: @GenText@; }

/* 11 项导航：整行选中 #1688F8（圆角 8），彩色图标底板见自绘 */
QPushButton#navItem { background: transparent; border: 1px solid transparent;
    border-radius: 8px; color: @GenText@; font-size: 13px; text-align: left;
    padding: 0 10px; min-height: 36px; }
QPushButton#navItem:hover { background: @GenHover@; }
QPushButton#navItem:checked { background: @GenNavSel@; color: @GenOnAccent@;
    font-weight: 600; }
QPushButton#navItem[kbFocus="true"]:focus { border: 2px solid @GenAccent@; padding: 0 9px; }
QPushButton#navItem:disabled { color: @GenDisabled@; }

QLineEdit#appMenuFind {
    background: @GenCtrlBg@; color: @GenText@;
    border: 1px solid @GenCtrlLine@; border-radius: 7px;
    min-height: 30px; max-height: 30px; padding: 0 7px; font-size: 12px;
}
QLineEdit#appMenuFind[kbFocus="true"]:focus {
    border: 2px solid @GenAccent@; padding: 0 6px; min-height: 28px; max-height: 28px;
}
QPushButton#btnResetAppMenu {
    background: @GenCtrlBg@; color: @GenText@; border: 1px solid @GenCtrlLine@;
    border-radius: 7px; padding: 0 10px; font-size: 12px;
}
QPushButton#btnResetAppMenu:hover { background: @GenHover@; }
QPushButton#btnResetAppMenu[kbFocus="true"]:focus { border: 2px solid @GenAccent@; }
QFrame#appMenuSurface {
    background: @OutlineBg@; border-radius: 9px;
}
QWidget#appMenuColumnHeader {
    background: @OutlineHeader@; border-bottom: 1px solid @GenCardLine@;
    min-height: 30px; max-height: 30px; border-top-left-radius: 8px; border-top-right-radius: 8px;
}
QWidget#appMenuColumnHeader QLabel { color: @GenDesc@; font-size: 12px; font-weight: 600; }
QScrollArea#appMenuScroll, QScrollArea#appMenuScroll QWidget#qt_scrollarea_viewport {
    background: transparent; border: 0;
}
QScrollArea#appMenuScroll QScrollBar:vertical { width: 10px; margin: 4px 2px; }
QScrollArea#appMenuScroll QScrollBar::handle:vertical {
    background: @OutlineDisabled@; border-radius: 2px; margin: 0 3px;
}
QScrollArea#appMenuScroll QScrollBar::handle:vertical:disabled { background: transparent; }
QLabel#appMenuName, QLabel#appMenuBranchName { color: @GenText@; font-size: 13px; }
QLabel#appMenuBranchName { font-weight: 600; }
QLabel#appMenuDescription, QLabel#appMenuMatch { color: @GenDesc@; font-size: 11px; }
QLabel#appMenuName:disabled, QLabel#appMenuBranchName:disabled,
QLabel#appMenuDescription:disabled { color: @OutlineDisabled@; }

/* 页标题 23/600，说明 11 */
QLabel#pageTitle { font-size: 23px; font-weight: 600; color: @GenText@; }
QLabel#pageDesc { font-size: 11px; color: @GenDesc@; }

/* 底栏全部中性：恢复默认 / 取消为文字钮，保存设置为中性描边钮 */
QPushButton#btnSubtle, QPushButton#genNeutral {
    background: transparent; color: @GenText@; border: 1px solid transparent;
    border-radius: 7px; min-height: 30px; padding: 0 12px; font-size: 13px; }
QPushButton#btnSubtle:hover, QPushButton#genNeutral:hover { background: @GenHover@; }
QPushButton#btnPrimary { background: @GenCtrlBg@; color: @GenText@;
    border: 1px solid @GenCtrlLine@; border-radius: 7px; min-height: 30px;
    padding: 0 12px; font-size: 13px; font-weight: 600; }
QPushButton#btnPrimary:hover { background: @fbHover@; }
QPushButton#btnPrimary[kbFocus="true"]:focus, QPushButton#btnSubtle[kbFocus="true"]:focus,
QPushButton#genNeutral[kbFocus="true"]:focus { border: 2px solid @GenAccent@; padding: 0 9px; }

/* —— 一般页：中性灰卡片，靠底色 / 间距 / 轻阴影分层，不再套装饰外圈 —— */
QFrame#setGroup[fluent="v2"] { background: @GenCardBg@;
    border: 0; border-radius: 11px; }
/* genEdge="none" 路径：与基类规则一致的无外圈卡片；组内多行仍用
   @GenRowLine@ 的淡分隔线，单行组（首尾翻页）只剩圆角底色。 */
QFrame#setGroup[fluent="v2"][genEdge="none"] { background: @GenCardBg@;
    border: 0; border-radius: 11px; }
QFrame#rowLine[fluent="v2"] { background: @GenRowLine@;
    margin-left: 14px; margin-right: 14px; }
QWidget#settingRow[fluent="v2"] { background: transparent; }
QWidget#settingRow[fluent="v2"]:hover { background: @GenHover@; border-radius: 10px; }
QWidget#settingRow[comboRow="true"]:hover,
QWidget#settingRow[popupSuppressHover="true"]:hover { background: transparent; }
QLabel#appMenuPreviewTitle { color: @GenText@; font-size: 15px; font-weight: 600; }
QLabel#appMenuPreviewHint { color: @GenDesc@; font-size: 11px; }
QLabel#sectionTitle[fluent="v2"] { font-size: 13px; font-weight: 600;
    color: @GenText@; }
QLabel#rowLabel[fluent="v2"] { font-size: 13px; color: @GenText@; }
QLabel#rowDesc[fluent="v2"] { font-size: 11px; color: @GenDesc@; }
QLabel#setNote[fluent="v2"] { font-size: 11px; color: @GenDesc@; }

QPushButton[fluent="v2"] { background: @GenCtrlBg@; color: @GenText@;
    border: 1px solid @GenCtrlLine@; border-radius: 7px;
    min-height: 30px; max-height: 30px; padding: 0 12px; font-size: 13px; }
QPushButton[fluent="v2"]:hover { background: @fbHover@; }
QPushButton[fluent="v2"]:pressed { background: @fbPress@; }
QPushButton[fluent="v2"][kbFocus="true"]:focus { border: 2px solid @GenAccent@;
    padding: 0 9px; }
QPushButton[fluent="v2"]:disabled { color: @GenDisabled@;
    border-color: @GenCtrlLine@; background: @GenCtrlBg@; }

QComboBox[fluent="v2"] { background: @GenCtrlBg@; color: @GenText@;
    border: 1px solid @GenCtrlLine@; border-radius: 7px;
    min-height: 30px; max-height: 30px; font-size: 13px;
    padding: 0 26px 0 9px; }
QComboBox[fluent="v2"]:focus { border-color: @GenCtrlLine@; }
QComboBox[fluent="v2"]:hover { background: @fbHover@; border-color: @GenDesc@; }
QComboBox[fluent="v2"]:pressed { background: @fbPress@; border-color: @GenDesc@; }
QComboBox[fluent="v2"][kbFocus="true"]:focus {
    border: 2px solid @GenAccent@; padding: 0 25px 0 8px; }
/* 菜单展开不画焦点环：字段保持普通描边，环只在键盘导航进入时出现。 */
QComboBox[fluent="v2"]:open { background: @GenCtrlBg@; border-color: @GenCtrlLine@; }
/* 箭头由 PopupComboBox::paintEvent 自绘，QSS 不再画一份 */
QComboBox[fluent="v2"]::drop-down { border: 0; width: 26px; }
QComboBox[fluent="v2"]::down-arrow { image: none; width: 0; height: 0; }
QComboBox[fluent="v2"]:disabled { color: @GenDisabled@;
    border-color: @GenCtrlLine@; background: @GenCtrlBg@; }
QComboBox[fluent="v2"] QAbstractItemView { background: @GenCardBg@;
    color: @GenText@; border: 0; border-radius: 8px;
    padding: 4px; outline: 0; selection-background-color: @GenNavSel@;
    selection-color: @GenOnAccent@; }
QComboBox[fluent="v2"] QAbstractItemView::item { min-height: 26px;
    padding: 0 8px; }
QComboBox[fluent="v2"] QAbstractItemView::item:selected {
    background: @GenNavSel@; color: @GenOnAccent@; }
QComboBox[fluent="v2"] QAbstractItemView::item:disabled { color: @GenDisabled@; }

/* v2：普通勾选框（格式关联等）与键盘表格，同一套令牌，不退回蓝灰 */
QCheckBox { color: @GenText@; }
QCheckBox::indicator { width: 16px; height: 16px; border: 1px solid @GenCtrlLine@;
    border-radius: 4px; background: @GenCtrlBg@; }
QCheckBox::indicator:hover { border-color: @GenDesc@; }
QCheckBox::indicator:checked { background: @GenAccent@; border-color: @GenAccent@;
    image: url(:/ui/check-light.png); }
QCheckBox::indicator:disabled { border-color: @GenDisabled@; background: @GenCtrlBg@; }
QFrame#keyTable { background: @GenCardBg@; border: 1px solid @GenCardLine@;
    border-radius: 11px; }
/* 表头与行同底色，只靠下分隔线与 600 字重区分；分组头压到内容色，形成
   「表头 → 组 → 行」三级层次（设计图 04/07 实测 #303133 / #252628 / #303133）。 */
QWidget#keyHead { background: @GenCardBg@; border-bottom: 1px solid @GenRowLine@; }
QLabel#keyHeadCell { color: @GenDesc@; font-size: 11px; font-weight: 600; }
QLabel#keyAction { color: @GenText@; font-size: 13px; }
QWidget#keyRow { background: transparent; }
QWidget#keyRow:hover { background: @GenHover@; }
QWidget#keyRow[editing="true"]:hover,
QWidget#keyRow[conflict="true"], QWidget#keyRow[conflict="true"]:hover {
    background: transparent; }
QFrame#keyRowLine { background: @GenRowLine@; }
QWidget#keyGroupHead { background: @GenContentBg@; }
QLabel#keyGroupTitle { color: @GenDesc@; font-size: 11px; font-weight: 600; }
/* 行内状态：录入态蓝字、冲突态红字，和键帽边框一起表达 */
QLabel#keyRowState { font-size: 11px; }
QLabel#keyRowState[state="editing"] { color: @GenAccent@; }
QLabel#keyRowState[state="conflict"] { color: @GenError@; }
/* 批次13：空热键行常驻只读说明（启用已灰显，原因用次要文字色，不抢焦点） */
QLabel#keyRowState[state="empty"] { color: @GenDesc@; }

/* 冲突红条（设计图 06）：深色 #382C2D / 浅色 #FDECEC，文字用状态红 */
QWidget#keyBanner { background: @GenDangerBg@; border: 1px solid @GenDangerLine@;
    border-radius: 8px; }
QLabel#keyBannerIcon { background: @GenError@; color: @GenDangerIconText@;
    border-radius: 8px; font-size: 11px; font-weight: 600; }
QLabel#keyBannerText { color: @GenError@; font-size: 12px; }

/* 冲突行：键帽描边转红 + 行内「冲突」红字（设计图 06 行底不变，不做整行染色） */
QWidget#keyRow[conflict="true"] QKeySequenceEdit QLineEdit {
    background: @GenCtrlBg@; border: 1px solid @GenError@; color: @GenError@; }

QKeySequenceEdit QLineEdit { background: @GenCtrlBg@; color: @GenText@;
    border: 1px solid @GenCtrlLine@; border-radius: 6px; font-size: 12px;
    min-height: 0; max-height: 26px; padding: 0 8px; }
QKeySequenceEdit QLineEdit:hover { border-color: @GenDesc@; }
/* 全局 QLineEdit:focus 会把内部编辑框染成浅蓝；v2 只允许键盘导航画环，
   指针模式下焦点保持普通描边（2026-11-11 焦点规则）。 */
QKeySequenceEdit QLineEdit:focus { border-color: @GenCtrlLine@; }
QKeySequenceEdit QLineEdit[kbFocus="true"]:focus { border: 2px solid @GenAccent@;
    padding: 1px 7px; }
QKeySequenceEdit QLineEdit:disabled { color: @GenDisabled@; border-color: @GenCtrlLine@; }

/* 启用列 checkbox 由 V2CheckBox 自绘（16×16 中性填充 + 对比勾 + 键盘焦点环） */

/* 保存按钮在冲突时禁用：中性底 + 压暗文字，不保留强调描边 */
QPushButton#btnPrimary:disabled { color: @GenDisabled@; border-color: @GenCtrlLine@;
    background: @GenCtrlBg@; }

/* ===== 关于页链接行（2026-11-22）========================================
   链接按钮的样式写在控件内联（取值 UiStyle::fluent::link() / focus()），
   这里不留 #linkBtn 规则：懒构建页上窗口级 QSS 命中不到该按钮的文字色与
   底色（2026-11-22 实测只压掉边框），两处各写一份只会互相打架。 */
)"));
}

} // namespace

namespace {

// 设置窗构建分段计时（验收探针）：SOLEVIEW_SETTINGS_PROBE=<path>（兼容 QUIKVIEW_SETTINGS_PROBE）时
// 每次构建追加一行 "stage,ms"。未设置环境变量时每个打点只做一次静态判断，零开销。
inline QElapsedTimer &probeClock()
{
    static QElapsedTimer t;
    static bool started = false;
    if (!started) {
        t.start();
        started = true;
    }
    return t;
}

void probeMark(const char *stage, qint64 us)
{
    static const QByteArray probePath = []() {
        QByteArray p = qgetenv("SOLEVIEW_SETTINGS_PROBE");
        return p.isEmpty() ? qgetenv("QUIKVIEW_SETTINGS_PROBE") : p;
    }();
    if (probePath.isEmpty())
        return;
    if (FILE *f = std::fopen(probePath.constData(), "a")) {
        std::fprintf(f, "%s,%.1f\n", stage, us / 1000.0);
        std::fclose(f);
    }
}

} // namespace

// ===========================================================================
// 构造：深色三栏骨架 + 逐页构建
// ===========================================================================

SettingsDialog::SettingsDialog(QWidget *parent)
    : QDialog(parent)
{
    const auto mark = [](const char *stage) {
        probeMark(stage, probeClock().nsecsElapsed() / 1000);
    };
    mark("ctor-start");
    setWindowTitle(tr("设置"));
    setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
    setAttribute(Qt::WA_TranslucentBackground, true);
    // 非模态（2026-11-09）：原来 setModal(true) + exec() 会把主窗口在 Win32 层
    // disable，主窗口收不到鼠标消息、标题栏拖不动——需求池「设置打开时主窗口
    // 无法拖动」的成因。设置页是即时写盘，不需要模态来保证一致性；关闭收尾由
    // MainWindow::finishSettings() 负责。设置窗口自身拖动见 mousePressEvent。
    setModal(false);
    resize(kDlgW, kDlgH);
    setMinimumSize(kDlgMinW, kDlgMinH);
    setFont(UiStyle::font(12));
    setStyleSheet(UiStyle::dialogQss() + extraQss());
#ifndef Q_OS_WIN
    // 无边框对话框在 Windows 上靠原生 WM_NCHITTEST 缩放，其它平台要自己判命中。
    m_edgeResizer = new EdgeResizer(this);
#endif

    // Qt's Windows geometry check consults height-for-width even with SetNoConstraint.
    // Scrollable pages can fit in the configured minimum without growing the window.
    class SettingsLayout : public QVBoxLayout
    {
    public:
        using QVBoxLayout::QVBoxLayout;
        int minimumHeightForWidth(int) const override { return kDlgMinH; }
    };
    auto *root = new SettingsLayout(this);
    root->setContentsMargins(1, 1, 1, 1);
    root->setSpacing(0);
    // 允许窗口缩到 900x660：布局最小高（约 716）不得反向撑住窗口，
    // 超出部分由右侧内容区滚动承担（v2 窄窗口径）。
    root->setSizeConstraint(QLayout::SetNoConstraint);

    // —— 标题栏：⚙ 设置 … × ——
    auto *titleBar = new QFrame(this);
    titleBar->setObjectName(QStringLiteral("dlgTitleBar"));
    m_titleBar = titleBar;
    titleBar->setFixedHeight(kTitleBarH);
    auto *tl = new QHBoxLayout(titleBar);
    tl->setContentsMargins(18, 0, 14, 0);
    tl->setSpacing(9);
    auto *title = new QLabel(tr("SoleView — 设置"), titleBar);
    title->setObjectName(QStringLiteral("dlgTitle"));
    tl->addWidget(title);
    tl->addStretch(1);
    auto *btnClose = new QPushButton(QStringLiteral("\u2715"), titleBar);
    btnClose->setObjectName(QStringLiteral("closeBtn"));
    btnClose->setCursor(Qt::PointingHandCursor);
    btnClose->setFixedSize(32, 30);
    tl->addWidget(btnClose);
    connect(btnClose, &QPushButton::clicked, this, [this]() { reject(); });
    root->addWidget(titleBar);

    // —— 主体：导航 | 竖分隔 | 内容 ——
    auto *body = new QWidget(this);
    auto *bl = new QHBoxLayout(body);
    bl->setContentsMargins(0, 0, 0, 0);
    bl->setSpacing(0);

    auto *nav = new QFrame(body);
    nav->setObjectName(QStringLiteral("navRail"));
    nav->setFixedWidth(kNavW);
    m_navRail = nav;
    m_navLayout = new QVBoxLayout(nav);
    m_navLayout->setContentsMargins(10, 16, 10, 16);
    m_navLayout->setSpacing(kGenNavSpacing);   // v2：行距 4（窄窗 2）
    // 侧栏搜索（2026-11-07 排版统一）：按设置名匹配，命中页签保留并跳转；
    // 清空恢复全部导航，无匹配给明确反馈。
    m_search = new QLineEdit(nav);
    m_search->setObjectName(QStringLiteral("navSearch"));
    m_search->setPlaceholderText(tr("搜索设置…"));
    m_search->setClearButtonEnabled(true);
    m_search->setFixedHeight(kGenCtrlH);
    m_search->setAccessibleName(tr("搜索设置"));
    m_navLayout->addWidget(m_search);
    m_navLayout->addSpacing(10);
    auto *caption = new QLabel(tr("偏好设置"), nav);
    caption->setObjectName(QStringLiteral("navCaption"));
    m_navLayout->addWidget(caption);
    m_navLayout->addSpacing(10);
    m_navLayout->addWidget(m_searchEmpty = new QLabel(tr("没有匹配的设置"), nav));
    m_searchEmpty->setObjectName(QStringLiteral("navEmpty"));
    m_searchEmpty->setVisible(false);
    bl->addWidget(nav);

    // 2026-11-17 去线：导航栏与正文之间不再画 1px 竖线。宽度 1px 的占位仍然留着
    // （updateContentColumnWidth() 的列宽算式按它扣了 1px，删掉会连带改列宽），
    // 只把它的底色改成导航底色 → 线与导航栏同色，视觉上不再有分隔线。
    auto *rail = new QFrame(body);
    rail->setObjectName(QStringLiteral("navRailSeam"));
    rail->setFixedWidth(1);
    bl->addWidget(rail);

    auto *content = new QFrame(body);
    content->setObjectName(QStringLiteral("contentPane"));
    // 正文外壳接收列外留白的滚轮：列居中限宽后两侧留白不属于页内滚动区，
    // 事件冒泡到这里由 eventFilter 转交给当前页的滚动区（派单 2026-11-22）。
    m_contentPane = content;
    content->installEventFilter(this);
    auto *cl = new QVBoxLayout(content);
    // 外壳：内容列由 updateContentColumnWidth() 居中限宽到 kGenContentMaxW
    // （2026-11-12 收窗：默认 920 下卡片 638、两侧各留 36/37）。
    cl->setContentsMargins(0, 25, 0, 20);
    cl->setSpacing(0);
    m_contentLay = cl;
    auto *column = new QWidget(content);
    column->setObjectName(QStringLiteral("contentColumn"));
    column->setMaximumWidth(kGenContentMaxW);
    auto *cvl = new QVBoxLayout(column);
    // 左右留白由 updateContentColumnWidth() 统一算（含 pane 内边距），
    // 这里不再叠一层，否则卡片会被吃掉 56px（2026-11-12 收窗实测）。
    cvl->setContentsMargins(0, 0, 0, 0);
    cvl->setSpacing(0);
    m_contentColumn = column;

    m_pageTitle = new QLabel(tr("浏览"), column);
    m_pageTitle->setObjectName(QStringLiteral("pageTitle"));
    m_pageDesc = new QLabel(column);
    m_pageDesc->setObjectName(QStringLiteral("pageDesc"));
    m_pageDesc->setWordWrap(true);
    // 页标题 / 分组标题 / 行文案共享同一条左边线：卡片内行有 11px 内边距，
    // 标题同样左缩进 11px。一般页由 selectPage 把缩进归零，让标题与卡片左缘对齐。
    m_pageTitle->setContentsMargins(11, 0, 0, 0);
    m_pageDesc->setContentsMargins(11, 0, 0, 0);
    auto *headBox = new QWidget(column);
    auto *hb = new QHBoxLayout(headBox);
    hb->setContentsMargins(0, 0, 0, 0);
    hb->setSpacing(8);
    // 标题与副标题纵向排；右侧留一个页专属动作位（「恢复默认菜单」）。
    // 动作位在其它页隐藏，页头排版与既有页面一致。
    auto *headText = new QWidget(headBox);
    auto *ht = new QVBoxLayout(headText);
    ht->setContentsMargins(0, 0, 0, 0);
    ht->setSpacing(5);
    ht->addWidget(m_pageTitle);
    ht->addWidget(m_pageDesc);
    hb->addWidget(headText, 1);
    m_pageActionHost = new QWidget(headBox);
    auto *ha = new QHBoxLayout(m_pageActionHost);
    ha->setContentsMargins(0, 0, 0, 0);
    ha->setSpacing(0);
    m_pageActionHost->setVisible(false);
    hb->addWidget(m_pageActionHost, 0, Qt::AlignTop | Qt::AlignRight);
    cvl->addWidget(headBox);
    // 页头分隔线（原型 .qv-page-head 的 border-bottom）。定稿的一般页无此线，
    // 由 selectPage 只在该页隐藏；其余页保持原样。
    auto *headLine = new QFrame(column);
    headLine->setObjectName(QStringLiteral("hLine"));
    headLine->setFixedHeight(1);
    m_headLine = headLine;
    m_headGapTop = new QSpacerItem(0, 13);
    m_headGapBottom = new QSpacerItem(0, 15);
    cvl->addSpacerItem(m_headGapTop);
    cvl->addWidget(headLine);
    cvl->addSpacerItem(m_headGapBottom);

    m_stack = new QStackedWidget(column);
    cvl->addWidget(m_stack, 1);
    // 内容列居中：宽由 updateContentColumnWidth() 以 min=max 固定到
    // kGenContentMaxW，AlignHCenter 把剩余空间均分两侧。窗口继续拉宽时
    // 卡片不变宽，只有两侧留白变大（2026-11-12 收窗口径）。
    cl->addWidget(column, 1, Qt::AlignHCenter);
    bl->addWidget(content, 1);

    root->addWidget(body, 1);

    // —— 页面（每页一个 QScrollArea，内容 widget 存 m_pages）——
    // 十三页（2026-12-10 左侧分类拆分）：通用 / 浏览 / 主题与材质 / 底栏与工具栏 /
    // 画面信息 / 渲染与画质 / 缓存与载入 / 键盘 / 鼠标与滚轮 / 查看器右键菜单 /
    // Windows 集成 / 扩展 / 关于。配置键一律不变，只改页归属。
    // 首屏只建「通用」页：其余页登记构建器，首次进入（或首次搜索）时才构建。
    buildGeneralPage(addPage(tr("通用"), QString()));
    m_pageBuilt[0] = true;
    addLazyPage(tr("浏览"), QString(), &SettingsDialog::buildViewPage);
    // 原「外观与显示」拆三页：主题与材质 / 底栏与工具栏 / 画面信息。
    m_themePageIndex = m_pages.size();
    addLazyPage(tr("主题与材质"), QString(), &SettingsDialog::buildThemeMaterialPage);
    addLazyPage(tr("底栏与工具栏"), QString(), &SettingsDialog::buildDockToolbarPage);
    addLazyPage(tr("画面信息"), QString(), &SettingsDialog::buildPictureInfoPage);
    // 原「图像处理」拆两页：渲染与画质 / 缓存与载入。
    addLazyPage(tr("渲染与画质"), QString(), &SettingsDialog::buildRenderQualityPage);
    addLazyPage(tr("缓存与载入"), QString(), &SettingsDialog::buildCacheLoadPage);
    // 键盘页不显示 pageDesc：页首说明由 m_keyHint 承担（默认/录入两态切换），
    // 避免标题下出现两条近似文案（设计图 04/05 只有一行）。
    m_keyboardPageIndex = m_pages.size();
    addLazyPage(tr("键盘"), QString(), &SettingsDialog::buildKeyboardPage);
    addLazyPage(tr("鼠标与滚轮"), QString(), &SettingsDialog::buildMousePage);
    // 查看器右键菜单：SoleView 内的右键菜单，独立一页，与 Windows 侧集成分开。
    m_appMenuPage = addLazyPage(tr("查看器右键菜单"), QString(),
                                &SettingsDialog::buildAppMenuSections);
    // 索引在构造期就定位：列宽/页头动作位等判断不依赖该页是否已构建。
    m_appMenuPageIndex = m_pages.indexOf(m_appMenuPage);
    // Windows 集成页要查资源管理器注册状态（四次注册表探测），放首屏最不划算。
    // 非 Windows 平台没有资源管理器/注册表集成，整页不注册（图标表同步少一项）。
#ifdef Q_OS_WIN
    addLazyPage(tr("Windows 集成"), QString(), &SettingsDialog::buildWindowsPage);
#endif
    addLazyPage(tr("扩展"), QString(), &SettingsDialog::buildExtensionsPage);
    m_extPageIndex = m_pages.size() - 1;
    // 关于（2026-11-22 派单）：原侧栏底部的「关于 SoleView」弹窗入口改为普通
    // 设置页，排在「扩展」下一行，选中态 / 行高 / 键盘焦点与其他页完全同一套。
    addLazyPage(tr("关于"), QString(), &SettingsDialog::buildAboutPage);
    m_aboutPageIndex = m_pages.size() - 1;

    // 页面内容不足一屏时，多余空间落在末尾弹簧上（否则各 section 会被均匀拉开）。
    // 弹簧必须在页面内容构建之后加（延后构建的页在 ensurePageBuilt 里补），
    // 否则先加的弹簧会把后建的内容顶到底部。首屏只有「通用」页需要。
    finishPageLayout(0);
    mark("pages");

    // 导航底部：弹簧把全部页签顶到上方。2026-11-22 起「关于」已是普通页，
    // 底部不再有分隔线 + 「关于 SoleView」独立入口。
    m_navLayout->addStretch(1);

    // —— footer：提示 … 恢复默认 / 取消 / 保存设置 ——
    auto *footer = new QFrame(this);
    footer->setObjectName(QStringLiteral("dlgFooter"));
    footer->setFixedHeight(kFooterH);
    m_footer = footer;
    auto *fl = new QHBoxLayout(footer);
    // 定稿页脚：恢复默认贴左栏下方、提示与内容左缘对齐、取消/保存右对齐，
    // 按钮间距 8。148 的间隔按 980 评审画布算（10 + 恢复默认约 76 + 8 + 148
    // ≈ 内容列左缘 242）；窗口变化时提示仍在右栏内、不压按钮。
    fl->setContentsMargins(10, 0, 20, 0);
    fl->setSpacing(8);

    m_btnReset = new QPushButton(tr("恢复默认"), footer);
    m_btnReset->setObjectName(QStringLiteral("btnSubtle"));
    m_btnReset->setCursor(Qt::PointingHandCursor);
    m_btnReset->setFixedHeight(kGenCtrlH);
    connect(m_btnReset, &QPushButton::clicked, this, &SettingsDialog::onReset);
    fl->addWidget(m_btnReset);
    // 提示与卡片左缘对齐：间隔由 updateContentColumnWidth() 按内容列实测左缘
    // 逐帧计算（窗口收窄到 920 后固定 240 会把提示留在 1068 时代的位置）。
    m_footerGap = new QSpacerItem(240, 0, QSizePolicy::Fixed, QSizePolicy::Minimum);
    fl->addSpacerItem(m_footerGap);

    // 2026-11-17 注释精简：删除「普通设置即时生效…」这条常驻页脚；页脚平时不说话，
    // 只在有未保存改动时就地提示（updatePendingNote 保留原语气与位置）。
    auto *note = new QLabel(QString(), footer);
    note->setObjectName(QStringLiteral("footerNote"));
    note->hide();
    m_footerNote = note;
    fl->addWidget(note);
    fl->addStretch(1);

    auto *btnCancel = new QPushButton(tr("取消"), footer);
    btnCancel->setObjectName(QStringLiteral("genNeutral"));
    btnCancel->setCursor(Qt::PointingHandCursor);
    btnCancel->setFixedHeight(kGenCtrlH);
    connect(btnCancel, &QPushButton::clicked, this, [this]() { reject(); });
    fl->addWidget(btnCancel);

    m_btnOk = new QPushButton(tr("保存设置"), footer);
    m_btnOk->setObjectName(QStringLiteral("btnPrimary"));
    m_btnOk->setCursor(Qt::PointingHandCursor);
    m_btnOk->setFixedHeight(kGenCtrlH);
    m_btnOk->setMinimumWidth(92);
    m_btnOk->setDefault(true);
    // 保存按钮只走 accept()：校验与写盘都在 accept()/onAccepted() 里统一处理，
    // 冲突时不关闭窗口（P0-1）。
    connect(m_btnOk, &QPushButton::clicked, this, [this]() { accept(); });
    fl->addWidget(m_btnOk);

    root->addWidget(footer);

    // 同页下拉统一宽度（按最长选项）+ 搜索索引；再回填配置与待保存基线。
    for (int i = 0; i < m_pages.size(); ++i) {
        if (m_pageBuilt.value(i))
            levelComboWidths(m_pages.at(i));
    }
    buildSearchIndex();
    connect(m_search, &QLineEdit::textChanged, this, [this](const QString &text) {
        // 搜索要匹配全部页文案；未构建的页没有控件可匹配，首次搜索时一次性补齐。
        // 这是用户主动操作，付一次构建耗时换「搜得到」。
        if (!text.trimmed().isEmpty())
            ensureAllPagesBuilt();
        filterNavigation(text);
    });

    loadFromConfig();
    mark("load-config");
    selectPage(0);
    mark("select-page0");
    capturePendingBaseline();
    // 批次05：图像处理/外观五项在进入设置时快照档位（取消、Esc、✕ 回滚用）。
    captureImgProcBaseline();
    updatePendingNote();
    // 即时项在加载完控件后再接信号：避免开窗时的 setChecked 触发一次写盘。
    connectLiveChecks();
    connectInstantSignals();
    // 「通用」页在构造函数里直接构建（不走 ensurePageBuilt），补调一次以接上 m_editorPath 等页专属控件。
    connectPageWidgets(m_pages.at(0));
    // 全部控件建完后再放开一次：QDialog 默认会把布局最小高写成窗口最小高，
    // 导致 900×660 窄窗被撑到 716。放最后确保覆盖默认约束。
    layout()->setSizeConstraint(QLayout::SetNoConstraint);
    mark("ctor-end");

    // v2 焦点可见性：应用级追踪最近一次输入来源。窗口首次打开没有主动键盘
    // 输入，全部控件保持无环；Tab 之后才由 kbFocus 属性点亮当前焦点控件。
    m_inputMode = new InputModeWatcher(this);
    qApp->installEventFilter(m_inputMode);
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget *, QWidget *) {
        if (m_inputMode)
            m_inputMode->refresh();
    });

    // 设置窗内的轻提示：直接复用 Chrome::Toast（与主窗同一套外观/图标/时长），
    // 只是把父控件换成设置窗，这样导出/导入结果能贴着当前窗口显示。
    m_toast = new Chrome::Toast(this);
    m_toast->setCorner(true);
}

SettingsDialog::~SettingsDialog()
{
    if (m_inputMode) {
        qApp->removeEventFilter(m_inputMode);
        // 关闭时清理追踪状态，避免下一次打开沿用上一次的键盘模式。
        m_inputMode = nullptr;
    }
}

bool SettingsDialog::keyboardInputMode() const
{
    return m_inputMode && m_inputMode->keyboardMode();
}

void SettingsDialog::refreshFocusVisibility()
{
    if (m_inputMode)
        m_inputMode->refresh();
}

// ===========================================================================
// 页面骨架
// ===========================================================================

QWidget *SettingsDialog::addPage(const QString &title, const QString &desc)
{
    const int index = m_pages.size();

    auto *scroll = new QScrollArea(m_stack);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto *page = new QWidget;
    // 所有页面共用 v2 外壳：卡片 / 行 / 字号 / 控件列都由这枚标记命中。
    page->setProperty("fluent", QStringLiteral("v2"));
    auto *v = new QVBoxLayout(page);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    scroll->setWidget(page);
    m_stack->addWidget(scroll);

    m_pages.append(page);
    m_pageTitles.append(title);
    m_pageDescs.append(desc);
    m_pageBuilders.append(std::function<void()>());
    m_pageBuilt.append(false);

    auto *btn = new NavItemButton(title, navGlyphFor(index), m_navLayout->parentWidget(),
                                  false, index);
    btn->setObjectName(QStringLiteral("navItem"));
    btn->setCheckable(true);
    btn->setCursor(Qt::PointingHandCursor);
    btn->setFixedHeight(kGenNavRowH);
    connect(btn, &QPushButton::clicked, this, [this, index]() { selectPage(index); });
    m_navLayout->addWidget(btn);
    m_tabs.append(btn);

    return page;
}

QWidget *SettingsDialog::addLazyPage(const QString &title, const QString &desc,
                                    void (SettingsDialog::*builder)(QWidget *))
{
    QWidget *page = addPage(title, desc);
    const int index = m_pages.size() - 1;
    m_pageBuilders[index] = [this, builder, page]() { (this->*builder)(page); };
    return page;
}

void SettingsDialog::finishPageLayout(int index)
{
    if (index < 0 || index >= m_pages.size())
        return;
    // 键盘页例外：热键表自带滚动区，尾部弹簧会把表压成半屏（2026-11-16）。
    // 拆页后下标会漂移，统一按构造期登记的 m_keyboardPageIndex 判断。
    if (index == m_keyboardPageIndex)
        return;
    // 查看器右键菜单页同理：大纲列表自己是一个滚动区，要 stretch 吃满高度；
    // 尾部再加弹簧会与它平分剩余空间，列表只占半屏、下面空一截（2026-11-16）。
    if (index == m_appMenuPageIndex)
        return;
    if (auto *pv = qobject_cast<QVBoxLayout *>(m_pages.at(index)->layout()))
        pv->addStretch(1);
}

void SettingsDialog::ensurePageBuilt(int index)
{
    if (index < 0 || index >= m_pages.size())
        return;
    if (m_pageBuilt.value(index, true))   // 已建或越界：直接返回
        return;
    m_pageBuilt[index] = true;

    // 记录本次新增绑定的起点：构建后只回填/连接这一段，避免覆盖其它页的
    // 在编草稿（热键 / 语言是待保存项，重放会把手上的改动抹掉）。
    const int chkFrom = m_chkBinds.size();
    const int comboFrom = m_comboBinds.size();
    const int keyFrom = m_keyRows.size();
    const int mouseFrom = m_mouseRows.size();
    const int liveFrom = m_liveChecks.size();
    const int liveComboFrom = m_liveCombos.size();

    QElapsedTimer pageTimer;
    pageTimer.start();
    if (m_pageBuilders.at(index))
        m_pageBuilders.at(index)();

    QWidget *page = m_pages.at(index);
    loadBindingsFromConfig(chkFrom, comboFrom, keyFrom, mouseFrom);
    loadPageWidgets(page);
    levelComboWidths(page);
    finishPageLayout(index);
    rebuildPageSearchIndex(index);
    connectLiveChecks(liveFrom);
    connectLiveCombos(liveComboFrom);
    connectInstantSignals(chkFrom, comboFrom, keyFrom, mouseFrom);
    connectPageWidgets(page);
    capturePendingBaseline(keyFrom);
    if (m_compact)
        applyCompactMetricsToPage(page);   // 窄窗后建的页也要落到紧凑档
    updatePendingNote();
    updateContentColumnWidth();
    probeMark((QByteArrayLiteral("page") + QByteArray::number(index)).constData(),
              pageTimer.nsecsElapsed() / 1000);
}

void SettingsDialog::ensureAllPagesBuilt()
{
    if (m_allPagesBuilt)
        return;
    m_allPagesBuilt = true;
    for (int i = 0; i < m_pages.size(); ++i)
        ensurePageBuilt(i);
    buildSearchIndex();
}

void SettingsDialog::selectPage(int index)
{
    if (index < 0 || index >= m_pages.size())
        return;
    ensurePageBuilt(index);   // 延后构建：首次进入该页时才建内容
    m_stack->setCurrentIndex(index);
    m_pageTitle->setText(m_pageTitles.at(index));
    const QString desc = m_pageDescs.at(index);
    m_pageDesc->setText(desc);
    m_pageDesc->setVisible(!desc.isEmpty());
    for (int i = 0; i < m_tabs.size(); ++i)
        m_tabs.at(i)->setChecked(i == index);

    // v2 母版：所有页统一无页头分隔线、标题与卡片左缘对齐、内容列 640 居中。
    if (m_headLine)
        m_headLine->setVisible(false);
    updateGeneralHeaderSpacing();
    m_pageTitle->setContentsMargins(0, 0, 0, 0);
    m_pageDesc->setContentsMargins(0, 0, 0, 0);
    updateContentColumnWidth();

    // 页专属动作位（「恢复默认菜单」）只在查看器右键菜单页出现
    if (m_pageActionHost) {
        m_pageActionHost->setVisible(m_appMenuPage && m_pages.at(index) == m_appMenuPage);
    }
}

void SettingsDialog::updateGeneralHeaderSpacing()
{
    // v2：所有页都无页头分隔线；标准档 8+8，紧凑档 6+6。
    const int gap = m_compact ? kGenCompactHeadGap : 8;
    if (m_headGapTop)
        m_headGapTop->changeSize(0, gap);
    if (m_headGapBottom)
        m_headGapBottom->changeSize(0, gap);
    if (m_contentColumn && m_contentColumn->layout())
        m_contentColumn->layout()->invalidate();
}

void SettingsDialog::updateContentColumnWidth()
{
    if (!m_contentLay)
        return;
    // 内容列：宽度封顶到 kGenContentMaxW，靠 QBoxLayout 的居中把多出来的
    // 空间均分到两侧（align=AlignHCenter 已在外壳上设好）。窗口继续拉宽时
    // 卡片不变宽，只有两侧留白变大；窗口变窄时列跟着收，不再叠第二层内边距。
    const bool outline = m_appMenuPageIndex >= 0 && m_stack->currentIndex() == m_appMenuPageIndex;
    const int extraWidth = qBound(0, width() - kDlgMinW, kDlgW - kDlgMinW);
    // 公共外壳按窗口宽度切档，切换页面时保持原位。
    const int navW = m_compact ? kGenCompactNavW : kNavW;
    m_navRail->setFixedWidth(navW);
    m_titleBar->setFixedHeight(m_compact ? kGenCompactTitleH : kTitleBarH);
    m_footer->setFixedHeight(m_compact ? kGenCompactFooterH : kFooterH);
    // 侧栏行数会随拆页增长（10 → 13）：标准档（行高 36 / 行距 4）放不下时切紧凑档，
    // 否则导航项溢出或被底部弹簧挤掉。chrome = 标题栏 + 底栏 + 侧栏内边距 + 搜索框 + 标题。
    const int navRows = m_tabs.size();
    constexpr int kNavChromeH = 190;
    const int stdNeed = navRows * kGenNavRowH + qMax(0, navRows - 1) * kGenNavSpacing
                        + kNavChromeH;
    const bool shortNav = m_compact || height() < qMax(720, stdNeed);
    const int navRowH = shortNav ? kGenCompactNavRowH : kGenNavRowH;
    m_navLayout->setSpacing(shortNav ? kGenCompactNavSpacing : kGenNavSpacing);
    for (QAbstractButton *button : m_tabs) {
        button->setFixedHeight(navRowH);
    }
    const int padX = m_compact ? kGenCompactPadX : kGenColumnPadX;
    int colW = qMin(kGenContentMaxW, qMax(0, width() - navW - 1 - 2 * padX));
    if (outline) {
        // 在最小窗保留可用列宽，过渡到常规窗的 33px 两侧留白。
        // 三栏（大纲 + 间隙 24 + 常驻一级预览）放宽到 1160，与图 01 的
        // 「大纲约 880 / 预览 256」对齐；窄窗先压大纲，预览最后才收窄。
        const int sideMargins = 42 + 24 * extraWidth / (kDlgW - kDlgMinW);
        colW = qMin(1160, width() - navW - 2 - sideMargins);
        constexpr int kPreviewTableGap = 24;
        constexpr int kTableMinW = 420;
        int previewW = 256;
        if (colW - kPreviewTableGap - previewW < kTableMinW) {
            previewW = qMax(200, colW - kPreviewTableGap - kTableMinW);
        }
        if (auto *scroll = m_appMenuPage
                               ? m_appMenuPage->findChild<QScrollArea *>(
                                     QStringLiteral("appMenuPreviewScroll"))
                               : nullptr) {
            scroll->setFixedWidth(previewW);
        }
        if (m_appMenuPreview) {
            m_appMenuPreview->setMinimumWidth(160);
        }
        if (auto *cap = m_appMenuPage ? m_appMenuPage->findChild<QWidget *>(
                               QStringLiteral("appMenuPreviewCaption"))
                                      : nullptr) {
            cap->setVisible(height() >= 720);
        }
        m_layoutAppMenuOutline(qMax(240, colW - kPreviewTableGap - previewW));
    }
    m_contentColumn->setFixedWidth(colW);
    m_contentLay->setContentsMargins(0, m_compact ? kGenCompactPaneTop : kGenPaneTop,
                                    0, 12);

    // 底栏提示对齐到内容列左缘：footer 左边距 + 恢复默认按钮宽 + 布局间距
    // 是固定量（实测合计 20），其余交给弹性间隔，提示文字起点 = 卡片左缘。
    if (m_footerGap && m_btnReset && m_footer && m_footer->layout()) {
        const int columnLeft = navW + 1 + qMax(0, width() - navW - 1 - colW) / 2;
        const int resetW = m_btnReset->width() > 0 ? m_btnReset->width()
                                                   : m_btnReset->sizeHint().width();
        const int gap = qMax(0, columnLeft - 20 - resetW);
        m_footerGap->changeSize(gap, 0, QSizePolicy::Fixed, QSizePolicy::Minimum);
        m_footer->layout()->invalidate();
    }
}

// ---------------------------------------------------------------------------
// 正文外侧留白的滚轮转交（派单 2026-11-22）
// 页内容列居中限宽（kGenContentMaxW），页内滚动区只覆盖这一列；窗口拉宽后
// 两侧留白既不属于卡片列，也不属于页内滚动区，滚轮/触控板事件被沿途控件
// 逐个忽略后冒泡到正文外壳。这里按视口坐标把事件重放给当前页自己的滚动区：
// 沿用它的滚动位置、上下边界与滚动量，卡片宽度不参与滚轮范围。只转发事件，
// 不改任何控件值；已在其它滚动区（页内列表、常驻预览、下拉弹层）消费掉的
// 事件不会走到这里，因此不存在重复消费。
// ---------------------------------------------------------------------------
QScrollArea *SettingsDialog::wheelTarget(const QPoint &contentPos) const
{
    if (!m_stack || !m_contentPane)
        return nullptr;
    auto *page = qobject_cast<QScrollArea *>(m_stack->currentWidget());
    if (!page)
        return nullptr;

    // 「查看器右键菜单」页：大纲与常驻预览保留各自的滚动行为，正文列外留白
    // 跟随大纲。指针落在预览列的标题/说明等非滚动部位时也归预览列自己。
    if (m_appMenuPageIndex >= 0 && m_stack->currentIndex() == m_appMenuPageIndex) {
        if (auto *preview = page->findChild<QScrollArea *>(
                QStringLiteral("appMenuPreviewScroll"))) {
            const QRect previewRect(preview->mapTo(m_contentPane, QPoint(0, 0)),
                                    preview->size());
            if (previewRect.contains(contentPos))
                return preview;
        }
        if (auto *outline = qobject_cast<QScrollArea *>(m_appMenuOutline))
            return outline;
    }
    return page;
}

bool SettingsDialog::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_contentPane && event->type() == QEvent::Wheel && !m_wheelForwarding) {
        auto *wheel = static_cast<QWheelEvent *>(event);
        if (QScrollArea *target = wheelTarget(wheel->position().toPoint())) {
            QWidget *viewport = target->viewport();
            const QPointF local =
                viewport->mapFrom(m_contentPane, wheel->position().toPoint());
            QWheelEvent replay(local, viewport->mapToGlobal(local), wheel->pixelDelta(),
                               wheel->angleDelta(), wheel->buttons(), wheel->modifiers(),
                               wheel->phase(), wheel->inverted(), wheel->source());
            // 滚动区滚到上下边界时会忽略事件并继续向上冒泡，用标志挡住二次转发。
            m_wheelForwarding = true;
            QApplication::sendEvent(viewport, &replay);
            m_wheelForwarding = false;
            return true;
        }
    }
    return QDialog::eventFilter(watched, event);
}

void SettingsDialog::applyCompactLayout(bool compact)
{
    if (m_compact == compact)
        return;
    m_compact = compact;

    // 所有已构建页：组间距与行高按档位收放（字号与控件尺寸不变）。
    // 未构建的页在 ensurePageBuilt() 里按 m_compact 补一次。
    for (int i = 0; i < m_pages.size(); ++i) {
        if (m_pageBuilt.value(i))
            applyCompactMetricsToPage(m_pages.at(i));
    }
    updateGeneralHeaderSpacing();
    updateContentColumnWidth();
}

void SettingsDialog::applyCompactMetricsToPage(QWidget *page)
{
    if (!page)
        return;
    const bool compact = m_compact;
    {
        int index = 0;
        if (auto *lay = page->layout()) {
            for (int i = 0; i < lay->count(); ++i) {
                QWidget *sec = lay->itemAt(i) ? lay->itemAt(i)->widget() : nullptr;
                if (!sec || sec->objectName() != QLatin1String("pageSection"))
                    continue;
                if (auto *v = qobject_cast<QVBoxLayout *>(sec->layout())) {
                    const int gap = index == 0
                        ? (compact ? kGenCompactFirstGap : kGenFirstGap)
                        : (compact ? kGenCompactGroupGap : kGenGroupGap);
                    v->setContentsMargins(0, gap, 0, 0);
                    for (int k = 0; k < v->count(); ++k) {
                        if (auto *sp = v->itemAt(k)->spacerItem())
                            sp->changeSize(0, compact ? 4 : 6);
                    }
                }
                ++index;
            }
        }
        for (QWidget *row : page->findChildren<QWidget *>(QStringLiteral("settingRow"))) {
            row->setMinimumHeight(compact ? kGenCompactRowH : kGenRowH);
            if (auto *h = qobject_cast<QHBoxLayout *>(row->layout())) {
                const int padY = compact ? 2 : kRowPadY;
                h->setContentsMargins(kGenRowPadX, padY, kGenRowPadX, padY);
                if (auto *left = qobject_cast<QVBoxLayout *>(h->itemAt(0)->layout()))
                    left->setSpacing(compact ? 1 : 2);
            }
        }
    }
}

QSize SettingsDialog::minimumSizeHint() const
{
    return QSize(kDlgMinW, kDlgMinH);
}

void SettingsDialog::resizeEvent(QResizeEvent *event)
{
    const auto restore = m_saveAppMenuScroll && m_appMenuPage->isVisible()
                             ? m_saveAppMenuScroll() : std::function<void()>();
    QDialog::resizeEvent(event);
    // 窗口大小变化时即时重排：先切标准/紧凑档，再算内容列宽度。
    applyCompactLayout(width() < kGenCompactThreshold);
    updateContentColumnWidth();
    if (restore) {
        restore();
        QTimer::singleShot(0, this, restore);
    }
    if (m_toast)
        m_toast->reposition();
}

// ===========================================================================
// 控件工厂
// ===========================================================================

// ---------------------------------------------------------------------------
// 分组头：分组图标 + 名称 + 状态摘要。
// 折叠交互已按用户实测反馈停用（点标题会误收起），卡片始终展开，这里只保留
// 标题行本身——不响应鼠标、不给焦点、不画 chevron。将来若要恢复折叠，在
// mouseReleaseEvent 里接回切换即可。标题沿用 sectionTitle 的样式与左边线，
// 图标落在同一 11px 起始位。
// ---------------------------------------------------------------------------
class SectionHeader : public QWidget
{
public:
    SectionHeader(const QString &title, const QString &iconName, QWidget *parent)
        : QWidget(parent)
    {
        setMinimumHeight(26);

        auto *h = new QHBoxLayout(this);
        h->setContentsMargins(kRowPadX, 0, kRowPadX, 0);
        h->setSpacing(8);

        if (!iconName.isEmpty()) {
            auto *icon = new QLabel(this);
            icon->setFixedSize(16, 16);
            icon->setPixmap(MenuIcons::pixmap(iconName, UiStyle::fluent::textColor(), 16));
            h->addWidget(icon, 0, Qt::AlignVCenter);
        }

        auto *t = new QLabel(title, this);
        t->setObjectName(QStringLiteral("sectionTitle"));
        // 左边线由 header 的 11px 内边距承担，applyPageRhythm 不再二次缩进。
        t->setProperty("collapseHead", true);
        h->addWidget(t, 0, Qt::AlignVCenter);
        h->addStretch(1);

        m_summary = new QLabel(this);
        m_summary->setVisible(false);
        h->addWidget(m_summary, 0, Qt::AlignVCenter);
    }

    // 状态摘要：已开启 / 总数；全开绿、全关灰、部分橙（与开关态同源）。
    void setSummary(int on, int total)
    {
        if (total <= 0) {
            m_summary->setVisible(false);
            return;
        }
        m_summary->setVisible(true);
        m_summary->setText(QStringLiteral("%1/%2").arg(on).arg(total));
        const QColor c = (on == total) ? UiStyle::fluent::statusOkColor()
                        : (on == 0)    ? UiStyle::fluent::descColor()
                                       : UiStyle::fluent::statusWarnColor();
        m_summary->setStyleSheet(QStringLiteral("font-size:11px;color:%1;")
                                     .arg(c.name(QColor::HexRgb)));
    }

private:
    QLabel *m_summary = nullptr;
};

// ---------------------------------------------------------------------------
// 父项行末端的展开箭头：指向右 = 子项已收起，指向下 = 已展开。
// 纯绘制、不接收鼠标（点击交给整行判断），颜色每次重绘现取，深浅色切换不残留。
// ---------------------------------------------------------------------------
class RowChevron : public QWidget
{
public:
    explicit RowChevron(QWidget *parent) : QWidget(parent)
    {
        setFixedSize(16, 16);
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
    }
    void setExpanded(bool on)
    {
        if (m_expanded == on)
            return;
        m_expanded = on;
        setProperty("expanded", on);
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(UiStyle::fluent::descColor(), 1.4, Qt::SolidLine,
                      Qt::RoundCap, Qt::RoundJoin));
        p.translate(width() / 2.0, height() / 2.0);
        if (m_expanded)
            p.rotate(90);
        p.drawLine(QPointF(-1.8, -3.0), QPointF(1.6, 0.0));
        p.drawLine(QPointF(1.6, 0.0), QPointF(-1.8, 3.0));
    }

private:
    bool m_expanded = true;
};

// ---------------------------------------------------------------------------
// 行点击转发：父项行本身、标题、说明、图标都不吃鼠标事件，这里统一收左键
// 单击（按下与抬起位移 ≤4px 才算点击），交给回调切换子项显隐。
// 开关是子控件且自己接收事件，点开关不会走到这里。
// ---------------------------------------------------------------------------
class RowClickRelay : public QObject
{
public:
    RowClickRelay(std::function<void()> onClick, QObject *parent)
        : QObject(parent), m_onClick(std::move(onClick))
    {
    }

protected:
    bool eventFilter(QObject *, QEvent *e) override
    {
        if (e->type() == QEvent::MouseButtonPress) {
            auto *me = static_cast<QMouseEvent *>(e);
            if (me->button() == Qt::LeftButton) {
                m_pressPos = me->position().toPoint();
                m_pressed = true;
            }
            return false;   // 不拦截，行照常收到 hover/重绘
        }
        if (e->type() == QEvent::MouseButtonRelease) {
            auto *me = static_cast<QMouseEvent *>(e);
            if (m_pressed && me->button() == Qt::LeftButton) {
                m_pressed = false;
                if ((me->position().toPoint() - m_pressPos).manhattanLength() <= 4) {
                    if (m_onClick)
                        m_onClick();
                    return true;
                }
            }
        }
        return false;
    }

private:
    std::function<void()> m_onClick;
    QPoint m_pressPos;
    bool m_pressed = false;
};

QWidget *SettingsDialog::beginCollapsibleSection(QWidget *page, const QString &title,
                                                 const QString &iconName, int topGap)
{
    auto *pageLay = qobject_cast<QVBoxLayout *>(page->layout());
    if (!pageLay)
        return page;

    auto *sec = new QWidget(page);
    sec->setObjectName(QStringLiteral("pageSection"));
    auto *v = new QVBoxLayout(sec);
    v->setContentsMargins(0, topGap >= 0 ? topGap : kGroupTop, 0, 0);
    v->setSpacing(0);

    auto *card = new QFrame(sec);
    card->setObjectName(QStringLiteral("setGroup"));
    auto *cardLay = new QVBoxLayout(card);
    cardLay->setContentsMargins(0, 0, 0, 0);
    cardLay->setSpacing(0);

    auto *head = new SectionHeader(title, iconName, sec);
    head->setObjectName(QStringLiteral("sectionHeader"));
    v->addWidget(head);
    v->addSpacing(6);
    v->addWidget(card);
    // 卡片常显：折叠交互已停用，标题行只承载图标与摘要，点它不会收起内容。

    pageLay->addWidget(sec);
    return sec;
}

QWidget *SettingsDialog::beginSection(QWidget *page, const QString &title, int topGap)
{
    auto *pageLay = qobject_cast<QVBoxLayout *>(page->layout());
    if (!pageLay)
        return page;

    auto *sec = new QWidget(page);
    // 标记分组壳：applyPageRhythm() 按页面顺序统一首组 / 组间距，不再逐页传参。
    sec->setObjectName(QStringLiteral("pageSection"));
    auto *v = new QVBoxLayout(sec);
    v->setContentsMargins(0, topGap >= 0 ? topGap : kGroupTop, 0, 0);
    v->setSpacing(0);

    if (!title.isEmpty()) {
        auto *t = new QLabel(title, sec);
        t->setObjectName(QStringLiteral("sectionTitle"));
        // 与行文案共用左边线（卡片内行左内边距 11px）。
        t->setContentsMargins(kRowPadX, 0, 0, 0);
        v->addWidget(t);
        v->addSpacing(6);
    }

    auto *card = new QFrame(sec);
    card->setObjectName(QStringLiteral("setGroup"));
    auto *cardLay = new QVBoxLayout(card);
    cardLay->setContentsMargins(0, 0, 0, 0);
    cardLay->setSpacing(0);
    v->addWidget(card);

    pageLay->addWidget(sec);
    return sec;
}

QWidget *SettingsDialog::groupCard(QWidget *section) const
{
    return section ? section->findChild<QFrame *>(QStringLiteral("setGroup")) : nullptr;
}

void SettingsDialog::applyPageRhythm(QWidget *page, int firstGap, int groupGap,
                                    int rowH, int ctlW)
{
    if (!page)
        return;

    // v2 母版：所有设置页共用同一套卡片 / 行 / 字号 / 控件列。每个页面在
    // addPage 时已打上 fluent=v2，这里再把本页生成的控件逐类打标，供
    // extraQss 的属性选择器命中。参数留空即用 v2 默认 16/12/47/154。
    const int fg = firstGap >= 0 ? firstGap : kPageFirstGap;
    const int gg = groupGap >= 0 ? groupGap : kPageGroupGap;
    const int rh = rowH >= 0 ? rowH : kPageRowH;
    const int rowWithDesc = rowH >= 0 ? rowH : kPageRowH;
    const int rowSingle = qMax(28, rowWithDesc - 6);
    const int cw = ctlW >= 0 ? ctlW : kPageCtlW;
    const bool isFirstPage = !m_pages.isEmpty() && m_pages.at(0) == page;

    const char *marks[] = { "setGroup", "rowLine", "settingRow", "rowLabel",
                            "rowDesc", "sectionTitle", "setNote" };
    for (const char *name : marks) {
        for (QWidget *w : page->findChildren<QWidget *>(QLatin1String(name)))
            w->setProperty("fluent", QStringLiteral("v2"));
    }
    // 2026-11-17 去描边先只落「一般」页（首块验收页），其他页等内容样式确认后再推广：
    // 本页卡片单独打 genEdge=none，QSS 用属性选择器压掉外圈描边，其余页保持原样。
    if (isFirstPage) {
        for (QWidget *w : page->findChildren<QWidget *>(QStringLiteral("setGroup")))
            w->setProperty("genEdge", QStringLiteral("none"));
    }
    for (QPushButton *b : page->findChildren<QPushButton *>()) {
        if (b->objectName() == QLatin1String("miniBtn"))
            continue;   // 迷你按钮保持 22 高，不套 30 高控件规格
        b->setProperty("fluent", QStringLiteral("v2"));
    }
    for (QComboBox *c : page->findChildren<QComboBox *>())
        c->setProperty("fluent", QStringLiteral("v2"));
    for (QCheckBox *cb : page->findChildren<QCheckBox *>())
        cb->setProperty("fluent", QStringLiteral("v2"));

    // 分组顶部间距：首组 fg，其余 gg。
    int index = 0;
    if (auto *lay = page->layout()) {
        for (int i = 0; i < lay->count(); ++i) {
            QLayoutItem *item = lay->itemAt(i);
            QWidget *sec = item ? item->widget() : nullptr;
            if (!sec || sec->objectName() != QLatin1String("pageSection"))
                continue;
            if (auto *v = qobject_cast<QVBoxLayout *>(sec->layout()))
                v->setContentsMargins(0, index == 0 ? fg : gg, 0, 0);
            ++index;
        }
    }

    // 行高、卡片内边距 14、文案与控件相隔 16；控件列整页同宽并右对齐。
    // 一般页（首块验收页）控件列固定 154；其他页先量后设，避免杂项路径输入
    // 或上下文菜单长状态被 154 挤扁。
    QList<QWidget *> rows;
    int ctlWidth = cw;
    for (QWidget *row : page->findChildren<QWidget *>(QStringLiteral("settingRow"))) {
        rows.append(row);
        if (isFirstPage)
            continue;
        row->ensurePolished();
        if (auto *ctl = row->findChild<QWidget *>(QStringLiteral("rowControls"))) {
            ctl->ensurePolished();
            ctlWidth = qMax(ctlWidth, ctl->sizeHint().width() + 8);
        }
    }
    for (QWidget *row : rows) {
        // 三类行型（规格 §布局与文字）：单行设置 38 / 标题+说明 44 /
        // 表格与映射行走自己的密度（不在这一支）。minimumHeight 只是下限，
        // 说明换行或多行内容仍由文字自然撑高，不做封顶、不删说明。
        const bool hasDesc = row->findChild<QLabel *>(QStringLiteral("rowDesc")) != nullptr;
        row->setMinimumHeight(hasDesc ? rowWithDesc : rowSingle);
        if (auto *h = qobject_cast<QHBoxLayout *>(row->layout())) {
            h->setContentsMargins(kGenRowPadX, kRowPadY, kGenRowPadX, kRowPadY);
            h->setSpacing(kGenTextGap);
        }
        if (auto *ctl = row->findChild<QWidget *>(QStringLiteral("rowControls"))) {
            ctl->setFixedWidth(ctlWidth);
            if (auto *hl = qobject_cast<QHBoxLayout *>(ctl->layout()))
                hl->insertStretch(0, 1);
        }
    }

    for (QLabel *t : page->findChildren<QLabel *>(QStringLiteral("sectionTitle"))) {
        t->setProperty("variant", QStringLiteral("page"));
        // 折叠头的标题已经落在 header 的 11px 内边距上（前面还有分组图标），
        // 再套一次左边距会和图标错位。
        if (!t->property("collapseHead").toBool())
            t->setContentsMargins(kGenRowPadX, 0, 0, 0);
    }
    for (QLabel *n : page->findChildren<QLabel *>(QStringLiteral("setNote")))
        n->setContentsMargins(kGenRowPadX, 8, kGenRowPadX, 9);
}

SettingsDialog::SettingRowParts SettingsDialog::addSettingRow(QWidget *section,
                                                              const QString &label,
                                                              const QString &desc)
{
    SettingRowParts out;
    auto *card = groupCard(section);
    if (!card)
        return out;

    // 行间 1px 分隔：组卡片里已有内容才插，避免出现首行顶线。
    if (auto *cardLay = qobject_cast<QVBoxLayout *>(card->layout())) {
        if (cardLay->count() > 0) {
            auto *line = new QFrame(card);
            line->setObjectName(QStringLiteral("rowLine"));
            line->setFixedHeight(1);
            cardLay->addWidget(line);
        }
    }

    auto *row = new QWidget(card);
    row->setObjectName(QStringLiteral("settingRow"));
    // 整行悬停：WA_Hover 让行（含子控件的祖先链）收到 HoverEnter/Leave，
    // QSS `#settingRow:hover` 只提亮行底，不改变任何控件尺寸。
    row->setAttribute(Qt::WA_Hover, true);
    row->setMinimumHeight(kRowMinH);
    auto *h = new QHBoxLayout(row);
    h->setContentsMargins(kGenRowPadX, kRowPadY, kGenRowPadX, kRowPadY);
    h->setSpacing(kGenTextGap);

    auto *left = new QVBoxLayout;
    left->setContentsMargins(0, 0, 0, 0);
    // 规格：第一行 18px，第二行 15px，间隔 1px。
    left->setSpacing(1);
    out.label = new QLabel(label, row);
    out.label->setObjectName(QStringLiteral("rowLabel"));
    out.label->setWordWrap(true);
    left->addStretch(1);
    left->addWidget(out.label);
    if (!desc.isEmpty()) {
        out.desc = new QLabel(desc, row);
        out.desc->setObjectName(QStringLiteral("rowDesc"));
        out.desc->setWordWrap(true);
        left->addWidget(out.desc);
    }
    left->addStretch(1);
    h->addLayout(left, 1);

    auto *ctlHost = new QWidget(row);
    ctlHost->setObjectName(QStringLiteral("rowControls"));
    auto *ctl = new QHBoxLayout(ctlHost);
    ctl->setContentsMargins(0, 0, 0, 0);
    ctl->setSpacing(8);
    out.controls = ctl;
    h->addWidget(ctlHost, 0, Qt::AlignVCenter);

    if (auto *cardLay = qobject_cast<QVBoxLayout *>(card->layout()))
        cardLay->addWidget(row);
    out.row = row;
    return out;
}

QHBoxLayout *SettingsDialog::addRow(QWidget *section, const QString &label,
                                    const QString &desc)
{
    return addSettingRow(section, label, desc).controls;
}

QCheckBox *SettingsDialog::addCheck(QWidget *section, const QString &text, const char *key,
                                    bool inverted, bool def)
{
    return addSwitchRow(section, text, QString(), key, inverted, def);
}

PillToggle *SettingsDialog::addSwitchRow(QWidget *section, const QString &label,
                                         const QString &desc, const char *key,
                                         bool inverted, bool def)
{
    SettingRowParts parts = addSettingRow(section, label, desc);
    if (!parts.row)
        return nullptr;

    auto *cb = new PillToggle(parts.row);
    cb->setAccessibleName(label);
    if (!desc.isEmpty())
        cb->setToolTip(desc);
    parts.controls->addWidget(cb, 0, Qt::AlignVCenter);
    if (key) {
        cb->setProperty("cfgKey", QString::fromLatin1(key));   // 即时化取证探针按配置键定位开关
        m_chkBinds.append({ cb, key, inverted, def });
    }
    return cb;
}

QLabel *SettingsDialog::makeToggleLabel(const QString &text, const QString &objectName)
{
    auto *lab = new QLabel(text);
    lab->setObjectName(objectName);
    lab->setWordWrap(true);
    return lab;
}

namespace {

// 主题来源值 → 运行态实际配色（"system" 按 Windows 当前深浅解析）。
QString themeMode(const QString &setting)
{
    return Theme::resolveMode(setting) == Theme::Mode::Light ? QStringLiteral("light")
                                                            : QStringLiteral("dark");
}

// 整行命中：标题 / 说明 / 行内空白都走同一次开关激活。轨道本身由 PillToggle
// 自己处理，不装过滤器，避免一次点击激活两次。按下后移出再松开按取消处理；
// 禁用行只吞事件、不激活。
class ToggleRowHitFilter final : public QObject
{
public:
    ToggleRowHitFilter(PillToggle *toggle, QWidget *row, QObject *parent)
        : QObject(parent)
        , m_toggle(toggle)
        , m_row(row)
    {
    }

protected:
    bool eventFilter(QObject *, QEvent *event) override
    {
        if (event->type() == QEvent::MouseButtonPress) {
            auto *me = static_cast<QMouseEvent *>(event);
            if (me->button() != Qt::LeftButton)
                return false;
            m_pressed = m_toggle->isEnabled();
            return true;   // 吃掉按下：标签不抢焦点，松手仍按整行判定
        }
        if (event->type() == QEvent::MouseButtonRelease) {
            auto *me = static_cast<QMouseEvent *>(event);
            if (me->button() != Qt::LeftButton)
                return false;
            const bool pressed = m_pressed;
            m_pressed = false;
            if (!pressed || !m_toggle->isEnabled())
                return true;   // 禁用行点任何位置都无效
            const QPoint globalPos = me->globalPosition().toPoint();
            if (!QRect(m_row->mapToGlobal(QPoint(0, 0)), m_row->size()).contains(globalPos))
                return true;   // 按下后移出再松开：取消激活
            m_toggle->click();
            return true;
        }
        return false;
    }

private:
    PillToggle *m_toggle = nullptr;
    QWidget *m_row = nullptr;
    bool m_pressed = false;
};

} // namespace

SettingsDialog::ToggleRow SettingsDialog::addToggleRow(QWidget *section, const QString &label,
                                                       const QString &desc,
                                                       const QString &accessibleName)
{
    ToggleRow out;
    SettingRowParts parts = addSettingRow(section, label, desc);
    if (!parts.row)
        return out;

    out.label = parts.label;
    out.desc = parts.desc;
    out.row = parts.row;
    out.toggle = new PillToggle(parts.row);
    out.toggle->setAccessibleName(accessibleName);
    out.toggle->setToolTip(desc);
    parts.controls->addWidget(out.toggle, 0, Qt::AlignVCenter);

    // 启用行的标题、说明和行内空白都是开关命中区；焦点仍只在轨道上。
    out.label->setCursor(Qt::PointingHandCursor);
    if (out.desc)
        out.desc->setCursor(Qt::PointingHandCursor);
    parts.row->setCursor(Qt::PointingHandCursor);
    auto *hit = new ToggleRowHitFilter(out.toggle, parts.row, parts.row);
    out.label->installEventFilter(hit);
    if (out.desc)
        out.desc->installEventFilter(hit);
    parts.row->installEventFilter(hit);
    return out;
}

PillToggle *SettingsDialog::addPillCheck(QWidget *section, const QString &label,
                                         const char *key, bool inverted, bool def,
                                         const QString &timing)
{
    ToggleRow row = addToggleRow(section, label, timing, label);
    // 与 addCheck 同一张绑定表：loadFromConfig 回填、onAccepted 写盘都复用，
    // 保证胶囊只是换了外壳，配置键与保存路径不变。
    if (row.toggle)
        m_chkBinds.append({ row.toggle, key, inverted, def });
    return row.toggle;
}

QComboBox *SettingsDialog::makePopupCombo(QWidget *parent)
{
    auto *combo = new PopupComboBox(parent);
    if (parent && parent->objectName() == QLatin1String("settingRow"))
        parent->setProperty("comboRow", true);
    combo->setFixedHeight(kComboH);
    return combo;
}

QComboBox *SettingsDialog::addComboRow(QWidget *section, const QString &label,
                                       const QString &desc, const char *key,
                                       const QString &def,
                                       const QList<QPair<QString, QString>> &options,
                                       int minWidth)
{
    SettingRowParts parts = addSettingRow(section, label, desc);
    if (!parts.row)
        return nullptr;

    auto *combo = makePopupCombo(parts.row);
    for (const auto &opt : options)
        combo->addItem(opt.second, opt.first);
    combo->setCursor(Qt::PointingHandCursor);
    combo->setFixedHeight(kComboH);
    if (!desc.isEmpty())
        combo->setToolTip(desc);

    // 宽度按最长选项计算（含箭头与左右内边距），同页再由 levelComboWidths
    // 统一到最大需求；上下限避免超长选项把控件列撑爆。
    int req = minWidth;
    if (req <= 0) {
        const QFontMetrics fm(combo->font());
        for (const auto &opt : options)
            req = qMax(req, fm.horizontalAdvance(opt.second));
        req += 44;
        req = qBound(160, req, 260);
    }
    combo->setProperty("reqW", req);
    combo->setFixedWidth(req);
    combo->setMinimumWidth(req);
    combo->setMaximumWidth(req);
    parts.controls->addWidget(combo, 0, Qt::AlignVCenter);

    if (key)
        m_comboBinds.append({ combo, key, def });
    // 把禁用项的 tooltip 复制到 UserRole+1：pop-up 委托在次行显示禁用原因，
    // 不用悬停才看得到（规格 §Pop-up button）。
    for (int i = 0; i < combo->count(); ++i) {
        const QString tip = combo->itemData(i, Qt::ToolTipRole).toString();
        if (!tip.isEmpty())
            combo->setItemData(i, tip, Qt::UserRole + 1);
    }
    return combo;
}

void SettingsDialog::levelComboWidths(QWidget *page)
{
    if (!page)
        return;
    int widest = 0;
    for (QComboBox *combo : page->findChildren<QComboBox *>()) {
        // 键盘页没有下拉；语言页单行自然保持自身需求。
        widest = qMax(widest, combo->property("reqW").toInt());
    }
    if (widest <= 0)
        return;
    for (QComboBox *combo : page->findChildren<QComboBox *>()) {
        if (combo->property("reqW").toInt() <= 0)
            continue;   // 专项控件（书签上限等）保留既有宽度
        combo->setFixedWidth(widest);
        combo->setMinimumWidth(widest);
        combo->setMaximumWidth(widest);
    }
}

QLabel *SettingsDialog::addHint(QWidget *section, const QString &text)
{
    auto *card = groupCard(section);
    if (!card)
        return nullptr;
    auto *lab = new QLabel(text, card);
    lab->setObjectName(QStringLiteral("setNote"));
    lab->setWordWrap(true);
    lab->setContentsMargins(kRowPadX, 8, kRowPadX, 9);
    if (auto *cardLay = qobject_cast<QVBoxLayout *>(card->layout()))
        cardLay->addWidget(lab);
    return lab;
}

QPushButton *SettingsDialog::addButton(QWidget *parent, const QString &text)
{
    auto *btn = new QPushButton(text, parent);
    btn->setCursor(Qt::PointingHandCursor);
    btn->setFixedHeight(kComboH);
    return btn;
}

QPushButton *SettingsDialog::addMiniButton(QWidget *parent, const QString &text)
{
    auto *btn = new QPushButton(text, parent);
    btn->setObjectName(QStringLiteral("miniBtn"));
    btn->setCursor(Qt::PointingHandCursor);
    btn->setFixedHeight(22);
    return btn;
}

// ===========================================================================
// 诚实化：零消费项灰显
// ===========================================================================

namespace {

// 单一文案：所有"尚未实现"项共用一句。文案散落在十几处，将来改动/翻译必走样。
QString unavailableTip()
{
    return QObject::tr("该选项暂未实现，将在后续版本提供。");
}

// 设置导出/导入的新文案：显式写 context，和 SettingsDialog 的裸 tr() 同一个
// context（"SettingsDialog"），但按派单硬约束一律走 QCoreApplication::translate。
QString setioTr(const char *text)
{
    return QCoreApplication::translate("SettingsDialog", text);
}

// 批次23 #88：语言页「下载更多语言」的发布页地址（改前硬编码在按钮 lambda 里，
// 现在状态行也要给出同一个地址，提到一处常量避免两处走样）。
constexpr const char *kLanguagePageUrl = "https://github.com/xdsT2/soleview";

// 批次23 #88/#89：外部打开的唯一入口。SOLEVIEW_TEST_OPENURL=ok|fail（兼容 QUIKVIEW_TEST_OPENURL）
// 时只注入结果、不真的拉起浏览器 / 文件管理器，取证不污染用户系统状态。
bool openExternalUrl(const QUrl &url)
{
    QByteArray inject = qgetenv("SOLEVIEW_TEST_OPENURL").trimmed().toLower();
    if (inject.isEmpty())
        inject = qgetenv("QUIKVIEW_TEST_OPENURL").trimmed().toLower();
    if (inject == "ok")
        return true;
    if (inject == "fail")
        return false;
    return QDesktopServices::openUrl(url);
}

} // namespace

void SettingsDialog::markUnavailable(QWidget *w)
{
    if (!w)
        return;
    w->setEnabled(false);           // 不可交互：点击 / Tab / 键盘都不响应
    w->setCursor(Qt::ArrowCursor);  // 收掉手型，别"看起来能点"
    w->setToolTip(unavailableTip());
}

QCheckBox *SettingsDialog::addCheckUnavailable(QWidget *section, const QString &text,
                                               const char *key, bool inverted, bool def)
{
    QCheckBox *cb = addCheck(section, text, key, inverted, def);
    markUnavailable(cb);
    return cb;
}

QComboBox *SettingsDialog::addComboRowUnavailable(QWidget *section, const QString &label,
                                                  const QString &desc, const char *key,
                                                  const QString &def,
                                                  const QList<QPair<QString, QString>> &options,
                                                  int minWidth)
{
    QComboBox *combo = addComboRow(section, label, desc, key, def, options, minWidth);
    markUnavailable(combo->parentWidget()->parentWidget());   // 整行（行标签 + 下拉）一起灰
    return combo;
}

// ===========================================================================
// 1. 一般
// ===========================================================================

void SettingsDialog::buildGeneralPage(QWidget *page)
{
    // 九页重组（2026-11-21）：只改页面归属，不改配置键、默认值、正反开关语义与
    // 生效时机。原「一般」页保留窗口与应用级行为，吸收杂项页的「按图调窗 /
    // 禁用屏保」、语言整页与设置备份。
    QWidget *sec = beginSection(page, tr("窗口行为"));
    // 「图像编辑器」一行的控件列要单独放宽：输入框 + 浏览… + 预设 三个控件
    // 在 154/160 的统一控件列里放不下（英文下按钮文字会被截成 "owse"）。
    QWidget *editorControls = nullptr;
    addSwitchRow(sec, tr("不允许多个实例"), tr("重启 SoleView 后生效"),
                 "allow_multiple_instances", true, true);
    auto *alwaysOnTop = addSwitchRow(sec, tr("总在最前 (Ctrl+A)"), QString(),
                                     "always_on_top", false, false);
    m_liveChecks.append({ alwaysOnTop, "always_on_top", false, false });
    auto *fitWin = addSwitchRow(sec, tr("根据图片大小调节窗口大小"), QString(),
                                "etc/fit_window_to_image", false, false);
    m_liveChecks.append({ fitWin, "etc/fit_window_to_image", false, false });
    auto *noSaver = addSwitchRow(sec, tr("运行 SoleView 时禁用 Windows 屏幕保护程序"),
                                 tr("退出 SoleView 后恢复系统屏保设置"),
                                 "etc/disable_screensaver", false, false);
    m_liveChecks.append({ noSaver, "etc/disable_screensaver", false, false });

    // —— 启动（2026-11-21 启动恢复单）——
    // 无文件参数启动时是否打开上次查看的图片。默认关闭：全新配置与缺少此键的
    // 旧配置都按关闭处理，无参启动进欢迎页。与「记住浏览过的文件夹」
    // （remember_browsed_folders，记目录）和窗口几何（config/win_*）各自独立，
    // 互不推导；切换即写盘，下次无参启动按本次取值执行。
    sec = beginSection(page, tr("启动"));
    addSwitchRow(sec, tr("启动时恢复上次查看的图片"),
                 tr("通过文件直接启动时，以选中的文件为准；下次启动生效"),
                 "restore_last_file", false, false);

    sec = beginSection(page, tr("操作反馈"));
    auto *deleteConfirm = addSwitchRow(sec, tr("删除文件时确认"), QString(),
                                       "delete_confirm", false, true);
    auto *notifyCorner = addSwitchRow(sec, tr("在边角显示通知信息，而非中心"), QString(),
                                      "notify_corner", false, true);
    // 通知位置有可下发的运行态（Toast 的角位）：切换点立刻换位并弹一条示例，
    // 会话内可见；另外两项同样是消费即读，一起登记保证「切换即写盘」。
    m_liveChecks.append({ deleteConfirm, "delete_confirm", false, false });
    m_liveChecks.append({ notifyCorner, "notify_corner", false, false });

    // 图像编辑器：原杂项页「常用路径」组里唯一仍留在这里的路径项——它是
    // 「编辑」动作的目标程序，属应用级设置；两个图片文件夹归「浏览」。
    {
        SettingRowParts parts = addSettingRow(
            sec, tr("图像编辑器程序路径"), tr("留空时使用系统默认程序"));
        m_editorPath = new QLineEdit(parts.row);
        m_editorPath->setFixedHeight(kInputH);
        m_editorPath->setFixedWidth(210);
        m_editorPath->setAccessibleName(tr("图像编辑器程序路径"));
        parts.controls->addWidget(m_editorPath, 0, Qt::AlignVCenter);
        editorControls =
            parts.row->findChild<QWidget *>(QStringLiteral("rowControls"));
        auto *btnBrowse = addButton(nullptr, tr("浏览…"));
        auto *btnPreset = addButton(nullptr, tr("预设"));
        parts.controls->addWidget(btnBrowse, 0, Qt::AlignVCenter);
        parts.controls->addWidget(btnPreset, 0, Qt::AlignVCenter);
        connect(btnBrowse, &QPushButton::clicked, this, [this]() {
            const QString f = QFileDialog::getOpenFileName(
                this, tr("选择图像编辑器"), m_editorPath->text(),
                tr("程序 (*.exe);;所有文件 (*)"));
            if (!f.isEmpty()) {
                m_editorPath->setText(f);
                applyInstantValue(QStringLiteral("etc/image_editor"), f);
            }
        });
        connect(btnPreset, &QPushButton::clicked, this, [this]() {
            const QString preset = QStringLiteral("C:/Windows/System32/mspaint.exe");
            m_editorPath->setText(preset);
            applyInstantValue(QStringLiteral("etc/image_editor"), preset);
        });
    }

    // —— 检查更新 ——
    // 手动检查不受频控；自动检查默认开（2026-11-12 用户定稿），启动 5s 静默查一次、24h 限频。
    sec = beginSection(page, tr("检查更新"));
    QHBoxLayout *updateRow = addRow(sec, tr("手动检查"), QString());
    m_checkUpdateBtn = addButton(updateRow->parentWidget(), tr("检查更新"));
    updateRow->addWidget(m_checkUpdateBtn, 0, Qt::AlignVCenter);
    addSwitchRow(sec, tr("启动时检查更新"), tr("重启后生效；每 24 小时最多检查一次"),
                 "check_updates", false, true);
    sec->setToolTip(tr("手动检查不受频率限制；检查更新会联网访问发布源，"
                       "失败时提示「检查失败，请检查网络」。"));
    connect(m_checkUpdateBtn, &QPushButton::clicked, this, [this]() {
        m_checkUpdateBtn->setEnabled(false);
        m_checkUpdateBtn->setText(tr("检查中…"));
        if (!UpdateChecker::instance().check(UpdateChecker::Mode::Manual)) {
            // 已有请求在飞（比如刚触发的自动检查）→ 立即恢复，不排队、不重试。
            m_checkUpdateBtn->setEnabled(true);
            m_checkUpdateBtn->setText(tr("检查更新"));
        }
    });
    connect(&UpdateChecker::instance(), &UpdateChecker::finished, this,
            [this](bool manual) {
                if (manual)
                    m_checkUpdateBtn->setEnabled(true);
                m_checkUpdateBtn->setText(tr("检查更新"));
            });

    // —— 界面语言（原「语言」整页并入）——
    // 批次23 #87：改前下拉只更新待保存计数、写盘在 onAccepted()，界面要重启才变
    // （SET-01 台账记的「写配置通、加载断」假开关）。改后选择即装载 .qm、全窗口
    // 重译并立刻写 config/language，行内状态行给出「已切换 / 缺 .qm 已回退」。
    sec = beginSection(page, tr("界面语言"));
    {
        SettingRowParts parts = addSettingRow(
            sec, tr("界面语言"),
            tr("选择后立即切换界面语言并写入配置"));
        descToRowTip(parts.row,
                     tr("选择后立即生效，无需保存；缺少对应 .qm 时保持当前语言并当场说明"));
        m_language = makePopupCombo(parts.row);
        populateLanguageCombo(m_language);
        m_language->setCursor(Qt::PointingHandCursor);
        m_language->setFixedHeight(kComboH);
        m_language->setFixedWidth(kGenCtlW);
        m_language->setAccessibleName(tr("界面语言"));
        parts.controls->addWidget(m_language, 0, Qt::AlignVCenter);
        // 「通用」页在构造函数里直接 build（不走 ensurePageBuilt 的 connectPageWidgets），
        // 所以语言下拉必须在这里就地连接，否则选中事件根本没人接（改前「假开关」）。
        connect(m_language, &QComboBox::currentIndexChanged, this, [this]() {
            applyLanguageSelection();
        });
        m_langStatus = addHint(sec, QString());
    }
    {
        SettingRowParts parts = addSettingRow(sec, tr("打开语言文件夹"), QString());
        descToRowTip(parts.row, tr("从 translations 目录加载 .qm 语言文件"));
        auto *btn = addButton(nullptr, tr("打开文件夹"));
        btn->setObjectName(QStringLiteral("langFolderBtn"));
        parts.controls->addWidget(btn, 0, Qt::AlignVCenter);
        m_langFolderStatus =
            addHint(sec, tr("点击后先创建程序目录下的 translations，再交给系统文件管理器打开。"));
        connect(btn, &QPushButton::clicked, this, [this, btn]() {
            btn->setEnabled(false);
            if (m_langFolderStatus) {
                m_langFolderStatus->setText(
                    tr("正在创建目录并请求系统打开：%1…")
                        .arg(QDir::toNativeSeparators(LangRuntime::translationsDir())));
            }
            // openUrl / mkpath 都是同步调用：先让「进行中」一帧真的画出来，
            // 再走真实调用与成功 / 失败 / 已存在三态。
            QTimer::singleShot(0, this, [this, btn]() { openLanguageFolderNow(btn); });
        });
    }
    {
        SettingRowParts parts = addSettingRow(sec, tr("下载更多语言"), QString());
        auto *btn = addButton(nullptr, tr("下载更多语言"));
        btn->setObjectName(QStringLiteral("langDownloadBtn"));
        parts.controls->addWidget(btn, 0, Qt::AlignVCenter);
        m_langDownloadStatus = addHint(
            sec, tr("点击后在系统浏览器打开 SoleView 发布页；应用内只报告系统是否接受打开请求。"));
        connect(btn, &QPushButton::clicked, this, [this, btn]() {
            btn->setEnabled(false);
            if (m_langDownloadStatus) {
                m_langDownloadStatus->setText(
                    tr("正在请求系统打开：%1…").arg(QLatin1String(kLanguagePageUrl)));
            }
            QTimer::singleShot(0, this, [this, btn]() { openDownloadPageNow(btn); });
        });
    }
    addHint(sec, tr("两个入口都会离开 SoleView，应用内只报告系统是否接受打开请求。"));
    refreshLanguageStatus();

    // —— 设置导出 / 导入（需求池 H1-3）——
    sec = beginSection(page, setioTr("设置备份"));
    {
        SettingRowParts parts = addSettingRow(
            sec, setioTr("导出设置"),
            setioTr("把当前设置写入 .ini，便于备份或换机"));
        m_btnExportSettings = addButton(nullptr, setioTr("导出设置"));
        parts.controls->addWidget(m_btnExportSettings, 0, Qt::AlignVCenter);
        connect(m_btnExportSettings, &QPushButton::clicked,
                this, &SettingsDialog::onExportSettings);
    }
    {
        SettingRowParts parts = addSettingRow(
            sec, setioTr("导入设置"),
            setioTr("从 .ini 文件恢复设置，重启 SoleView 后生效"));
        m_btnImportSettings = addButton(nullptr, setioTr("导入设置"));
        parts.controls->addWidget(m_btnImportSettings, 0, Qt::AlignVCenter);
        connect(m_btnImportSettings, &QPushButton::clicked,
                this, &SettingsDialog::onImportSettings);
    }

    // —— v2 母版：只改视觉，不动任何业务 ——
    m_checkUpdateBtn->setFixedHeight(kGenCtrlH);
    m_checkUpdateBtn->setProperty("fluent", QStringLiteral("v2"));
    for (QCheckBox *cb : page->findChildren<QCheckBox *>())
        cb->setProperty("fluent", QStringLiteral("v2"));
    const char *marks[] = { "setGroup", "rowLine", "settingRow", "rowLabel",
                            "rowDesc", "sectionTitle", "setNote" };
    for (const char *name : marks) {
        for (QWidget *w : page->findChildren<QWidget *>(QLatin1String(name)))
            w->setProperty("fluent", QStringLiteral("v2"));
    }
    applyPageRhythm(page, kGenFirstGap, kGenGroupGap, kGenRowH, kGenCtlW);
    // 统一节奏把每行控件列都固定到 160；编辑器路径这一行按自身 sizeHint 放宽，
    // 避免英文「Browse… / Preset」被截断（其余行不受影响）。
    if (editorControls)
        editorControls->setFixedWidth(qMax(editorControls->sizeHint().width(), kGenCtlW));
}

// ===========================================================================
// 2. 浏览
// ===========================================================================

void SettingsDialog::buildViewPage(QWidget *page)
{
    // 九页重组（2026-11-21）：翻页 / 缩放与记忆 / 图片文件夹 / 书签四组。
    // 原「浏览」页的视觉类开关（侧边箭头、浮层、帧号、缩放浮标、悬浮提示、
    // EXIF 字号）已移到「外观与显示」；这里只留翻页与定位行为。
    QWidget *sec = beginSection(page, tr("翻页"));
    const auto opts = lastFileOptions();
    auto *edge = addComboRow(sec, tr("到达首尾图片时执行"), QString(),
                             "edge_action", QStringLiteral("first"), opts, kGenComboW);
    descToRowTip(edge, tr("「询问」在翻到边界时弹确认；单图目录直接停住，不弹框"));
    sec->setToolTip(tr("「转到首个文件」在末尾继续时回绕到首个；「停止」停在当前图片；"
                       "「询问」弹确认框，确认后从另一端继续，取消留在当前图片。"));
    // 翻页效果（原「图像处理」页）：「无 / 淡入淡出 / Alpha 滑动 / 滑动」四档不变。
    // 批次05 #30：注册为即时项——下一张换页当场按新档位过渡（首图、旋转、滑块
    // 跟手预览都不算换页，见 showImage 的 pageTurn 判定）。
    auto *pageFx = addComboRow(sec, tr("翻页效果"), QString(),
                "imageproc/pageturn_fx", QStringLiteral("1"),
                { { "0", tr("无") }, { "1", tr("淡入淡出") },
                  { "2", tr("Alpha 滑动") }, { "3", tr("滑动") } });
    descToRowTip(pageFx, tr("只对「换到另一张图」生效：翻到下一张、缩略图跳转、幻灯片切页"));
    m_liveCombos.append({ pageFx, QStringLiteral("imageproc/pageturn_fx"),
                          tr("翻页效果"), QString() });
    // 翻页音效（原「杂项」页）：键与默认值不变，消费点仍在每次翻页。
    // 2026-11-21：行名收成「翻页音效」，让搜索「翻页音效」直接命中本页。
    auto *pageturnWav = addSwitchRow(sec, tr("翻页音效"),
                                     tr("翻页时播放音效；关闭后静音"),
                                     "etc/pageturn_wav", false, false);
    descToRowTip(pageturnWav, tr("翻页音效仅在单张翻页与幻灯片切页时播放"));
    // 批次21 #81：即时项——切换即下发运行态（打开时当场播一次）并写盘，
    // 关闭设置后保留（不属「取消即回滚」的浏览页四项）。
    m_liveChecks.append({ pageturnWav, "etc/pageturn_wav", false, false });
    // 状态行：批次05 起统一由本函数末尾的 addLiveNote(page) 贴在页首
    // （批次21 原来的「贴在本组底部」标签已并入同一条，避免一页两条）。

    sec = beginSection(page, tr("缩放与记忆"));
    auto *saveZoom = addSwitchRow(sec, tr("记住缩放状态"),
                                  tr("下次打开这张图时恢复；当前画面不变"),
                                  "view/save_zoom_state", false, false);
    // 大图对齐（原「图像处理 · 渲染」）：显示位置属浏览行为，随本页走。
    // 批次04 #23：改为即时项——切换点当场按新值滚到顶 / 垂直居中。
    auto *alignTop = addSwitchRow(sec, tr("图片大于窗口时显示图片顶部"),
                                  tr("适配宽度／实际大小下、图片高于窗口时生效"),
                                  "imageproc/align_top_when_large", false, true);
    m_liveChecks.append({ alignTop, "imageproc/align_top_when_large", false, false });
    auto *remember = addSwitchRow(sec, tr("不保存浏览过的文件夹路径"), QString(),
                                  "remember_browsed_folders", true, true);
    m_liveChecks.append({ saveZoom, "view/save_zoom_state", false, false });
    m_liveChecks.append({ remember, "remember_browsed_folders", true, false });

    // 图片文件夹（原「杂项 · 常用路径」）：两个快捷入口路径。
    sec = beginSection(page, tr("图片文件夹"));
    auto makeFolderRow = [this, sec](const QString &label, const QString &cfgKey,
                                     QLineEdit **edit, bool live) {
        SettingRowParts parts = addSettingRow(sec, label, tr("留空表示不使用该文件夹"));
        *edit = new QLineEdit(parts.row);
        (*edit)->setFixedHeight(kInputH);
        (*edit)->setFixedWidth(210);
        (*edit)->setAccessibleName(label);
        parts.controls->addWidget(*edit, 0, Qt::AlignVCenter);
        auto *btnBrowse = addButton(nullptr, tr("浏览…"));
        auto *btnOpen = addButton(nullptr, tr("打开"));
        parts.controls->addWidget(btnBrowse, 0, Qt::AlignVCenter);
        parts.controls->addWidget(btnOpen, 0, Qt::AlignVCenter);
        if (live) {
            // 生效时机写进 tooltip，替换「选择后还要保存」的旧口径。
            (*edit)->setToolTip(tr("输入或选择文件夹后立即生效，无需保存；留空表示不使用该文件夹"));
            btnBrowse->setToolTip(tr("选好文件夹后立即生效，并马上用于本页「打开」与菜单动作"));
            btnOpen->setToolTip(tr("用当前已生效的路径打开所在文件夹"));
            m_photoFolder1Status = addHint(
                sec, tr("未设置：复制到 / 移动到「图片文件夹 1」的动作不会执行。"));
        }
        connect(btnBrowse, &QPushButton::clicked, this, [this, edit, cfgKey, live]() {
            const QString d = QFileDialog::getExistingDirectory(
                this, tr("选择一个文件夹."), (*edit)->text());
            if (d.isEmpty()) {
                if (live && m_photoFolder1Status)
                    m_photoFolder1Status->setText(
                        tr("已取消选择，路径没有改动：%1")
                            .arg((*edit)->text().trimmed().isEmpty()
                                     ? tr("（仍为未设置）")
                                     : QDir::toNativeSeparators((*edit)->text().trimmed())));
                return;
            }
            {
                // 回填本身不触发「输入中」中间态，随后一次走完整链路。
                const QSignalBlocker b(*edit);
                (*edit)->setText(d);
            }
            if (live)
                applyPhotoFolderLive(d);
            else
                applyInstantValue(cfgKey, d);
        });
        connect(btnOpen, &QPushButton::clicked, this, [this, edit, live]() {
            if (live) {
                // #74 读「已生效的路径」：先把输入框里的当前值落定，再打开，
                // 保证同一页里选完就能用，不必关页或保存。
                openPhotoFolderFromRow();
                return;
            }
            const QString d = (*edit)->text().trimmed();
            if (d.isEmpty()) {
                QMessageBox::warning(this, tr("打开文件夹"), tr("请先填写文件夹路径。"));
                return;
            }
            if (!QFileInfo::exists(d)) {
                QMessageBox::warning(this, tr("打开文件夹"),
                                     tr("文件夹不存在：\n%1").arg(d));
                return;
            }
            if (!QDesktopServices::openUrl(QUrl::fromLocalFile(d))) {
                QMessageBox::warning(this, tr("打开文件夹"),
                                     tr("无法调用系统文件管理器打开：\n%1").arg(d));
            }
        });
    };
    makeFolderRow(tr("图片文件夹 1"), QStringLiteral("etc/photo_folder_1"), &m_photoFolder1, true);
    makeFolderRow(tr("图片文件夹 2"), QStringLiteral("etc/photo_folder_2"), &m_photoFolder2, false);

    // 书签（原「书签」整页并入）：只在浏览时产生与消费，跟翻页放同一页。
    sec = beginSection(page, tr("书签"));
    addSwitchRow(sec, tr("自动保存当前图片路径为书签"),
                 tr("翻页不追加"),
                 "bookmark/auto_bookmark", false, false);
    {
        SettingRowParts parts = addSettingRow(
            sec, tr("最大书签数"),
            tr("新增书签超过上限时，从最早的书签开始淘汰"));
        m_maxBookmarks = makePopupCombo(parts.row);
        for (int v : { 10, 20, 30, 50, 100 })
            m_maxBookmarks->addItem(QString::number(v), v);
        m_maxBookmarks->setCursor(Qt::PointingHandCursor);
        m_maxBookmarks->setFixedHeight(kComboH);
        m_maxBookmarks->setFixedWidth(110);
        m_maxBookmarks->setAccessibleName(tr("最大书签数"));
        parts.controls->addWidget(m_maxBookmarks, 0, Qt::AlignVCenter);
    }
    addHint(sec, tr("文件移动或重命名后原条目失效；书签只存本机配置，不随安装包或账户同步。"));
    // 批次05 页内状态行：翻页效果切换后说明「下一次换页就按新档位走」。
    m_viewLiveNote = addLiveNote(page);
    applyPageRhythm(page);
}

// ===========================================================================
// 2.5 外观（第 18 期：主题三档 + 磨砂材质）
// ===========================================================================

void SettingsDialog::buildDockToolbarPage(QWidget *page)
{
    // 2026-12-10 拆分：原「外观与显示」的底栏与工具栏两组独立成页。
    // 键与即时下发链路全部不变；dock/style 仍是 m_liveCombos 链路。
    // —— DOCK-2 底栏自定义：三张预览卡（两套悬浮 + 一套贴底）——
    // 即时预览：点卡即改运行态并写盘，取消/关闭由 rollbackImgProcBaseline
    // 回到进入设置时的值；重启按已保存的选择构建。隐藏下拉是数据孪生，
    // 卡片只负责可视化选中态与点击，链路与既有 LiveCombo 完全共用。
    QWidget *dockSec = beginSection(page, tr("底栏自定义"));
    QWidget *dockCardHost = groupCard(dockSec);
    auto *dockCardRows = qobject_cast<QVBoxLayout *>(dockCardHost->layout());
    auto *cardsRow = new QWidget(dockCardHost);
    auto *dockCardLay = new QHBoxLayout(cardsRow);
    dockCardLay->setContentsMargins(kGenRowPadX, kRowPadY, kGenRowPadX, kRowPadY);
    dockCardLay->setSpacing(10);
    if (dockCardRows)
        dockCardRows->addWidget(cardsRow);

    m_dockStyleCombo = makePopupCombo(dockCardHost);
    m_dockStyleCombo->addItem(tr("悬浮控制岛"), QStringLiteral("floating"));
    m_dockStyleCombo->addItem(tr("长胶囊"), QStringLiteral("capsule"));
    m_dockStyleCombo->addItem(tr("贴底工具条"), QStringLiteral("edge"));
    m_dockStyleCombo->hide();
    m_liveCombos.append({ m_dockStyleCombo, QStringLiteral("dock/style"),
                          tr("底栏样式"), QString() });
    // 同时进普通绑定表：恢复默认 / loadFromConfig 按配置回填下拉项（卡片高亮
    // 由 refreshDockStyleCards 跟随）；即时下发仍只走 m_liveCombos 链路。
    m_comboBinds.append({ m_dockStyleCombo, "dock/style", QStringLiteral("floating") });

    struct DockOption { QString key; QString title; QString desc; };
    const QList<DockOption> dockOpts = {
        { QStringLiteral("floating"), tr("悬浮控制岛"), tr("圆角短岛，浮在画布下缘") },
        { QStringLiteral("capsule"), tr("长胶囊"), tr("全圆角长胶囊，长轨道与大滑块") },
        { QStringLiteral("edge"),    tr("贴底工具条"), tr("扁平贴住窗口下沿，滑条更长") },
    };
    for (const DockOption &opt : dockOpts) {
        auto *card = new DockStyleCard(dockCardHost);
        card->key = opt.key;
        card->title = opt.title;
        card->desc = opt.desc;
        card->setAccessibleName(opt.title);
        card->onClick = [this, opt]() {
            if (!m_dockStyleCombo)
                return;
            const int idx = m_dockStyleCombo->findData(opt.key);
            if (idx >= 0)
                m_dockStyleCombo->setCurrentIndex(idx);
        };
        m_dockCards.append(card);
        dockCardLay->addWidget(card);
    }
    {
        // 初始选中态按已保存配置回填（未知值 Config 已回落 floating）。
        const QString dockInit = sGet("dock/style", QStringLiteral("floating"));
        const int idx = m_dockStyleCombo->findData(dockInit);
        const QSignalBlocker b(m_dockStyleCombo);
        m_dockStyleCombo->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    refreshDockStyleCards();
    connect(m_dockStyleCombo, &QComboBox::currentIndexChanged, this,
            [this]() { refreshDockStyleCards(); });

    // —— #9 / #69 工具栏按钮：上方横向预览，下方可用区 ——
    // #69 定稿：可用区只列「尚未在当前布局中」的动作；分隔线是独立布局元素，
    // 用竖线形态单独摆放、可反复添加。每次布局变化（拖入 / 拖回 / 双击 / 恢复默认）
    // 都重建下方列表，保证上下不再出现同一项。
    {
        QWidget *toolSec = beginSection(page, tr("工具栏按钮"));
        QWidget *toolCard = groupCard(toolSec);
        auto *toolLay = qobject_cast<QVBoxLayout *>(toolCard->layout());
        auto *toolHost = new QWidget(toolCard);
        auto *toolHostLay = new QVBoxLayout(toolHost);
        toolHostLay->setContentsMargins(kGenRowPadX, 10, kGenRowPadX, 10);
        toolHostLay->setSpacing(8);

        auto *previewScroll = new QScrollArea(toolHost);
        previewScroll->setFrameShape(QFrame::NoFrame);
        previewScroll->setWidgetResizable(true);
        previewScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        previewScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        previewScroll->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        previewScroll->setFocusPolicy(Qt::NoFocus);
        auto *preview = new DockPreviewBar(previewScroll);
        preview->scrollHost = previewScroll;
        previewScroll->setWidget(preview);
        previewScroll->setFixedHeight(preview->sizeHint().height());
        auto *bar = previewScroll->horizontalScrollBar();
        connect(bar, &QScrollBar::rangeChanged, previewScroll,
                [previewScroll, preview, bar](int minimum, int maximum) {
            previewScroll->setFixedHeight(preview->sizeHint().height()
                + (maximum > minimum ? bar->sizeHint().height() : 0));
        });
        m_dockPreview = preview;
        toolHostLay->addWidget(previewScroll);

        auto *hintRow = new QHBoxLayout;
        hintRow->setContentsMargins(0, 0, 0, 0);
        hintRow->setSpacing(8);
        auto *hint = new QLabel(tr("点工具栏上的按钮可查看名称；拖回下方可用区即移除。"), toolHost);
        hint->setObjectName(QStringLiteral("setNote"));
        hint->setWordWrap(true);
        hintRow->addWidget(hint, 1);
        auto *reset = new QPushButton(tr("恢复默认"), toolHost);
        reset->setObjectName(QStringLiteral("genNeutral"));
        reset->setCursor(Qt::PointingHandCursor);
        reset->setFixedHeight(kGenCtrlH);
        hintRow->addWidget(reset, 0, Qt::AlignVCenter);
        toolHostLay->addLayout(hintRow);
        // 固定控件/条件动作的三点提示：避免把「不在可用区」误判为缺失。
        auto *tip = new QLabel(tr("双击下方按钮也可添加；翻页与滑条、底栏锁为固定控件；无损保存仅在旋转后条件显示。"), toolHost);
        tip->setObjectName(QStringLiteral("setNote"));
        tip->setWordWrap(true);
        toolHostLay->addWidget(tip);
        if (toolLay)
            toolLay->addWidget(toolHost);

        // 可用按钮区并入同一张「工具栏按钮」卡（2026-12-10 拆页后本页保持两个
        // section：底栏自定义 + 工具栏按钮），预览条在上、可用区在下，语义不变。
        auto *grid = new DockPaletteGrid(toolCard);
        grid->preview = static_cast<DockPreviewBar *>(m_dockPreview);
        auto *gridRootLay = new QVBoxLayout(grid);
        gridRootLay->setContentsMargins(kGenRowPadX, 8, kGenRowPadX, 10);
        gridRootLay->setSpacing(6);
        auto makePaletteButton = [this, grid](const QString &key) {
            auto *btn = new DockPaletteButton(grid);
            btn->key = key;
            btn->setText(dockKeyLabel(key));
            if (key == QLatin1String(DockLayout::Key::ZoomValue))
                btn->setIconSize(QSize(56, 20));
            btn->onDragStart = [this](const QString &k) {
                const QColor iconInk(QString::fromLatin1(UiStyle::pick("#d7d9dc", "#26282a")));
                auto *drag = new QDrag(this);
                auto *mime = new QMimeData;
                mime->setData(QLatin1String(kDockMime), DockLayout::makeDragPayload(k).toUtf8());
                drag->setMimeData(mime);
                if (k == QLatin1String(DockLayout::Key::Separator)) {
                    drag->setPixmap(dockSeparatorPixmap(iconInk));
                } else if (k == QLatin1String(DockLayout::Key::ZoomValue)) {
                    drag->setPixmap(dockZoomCapsulePixmap(dockKeyLabel(k)));
                } else {
                    drag->setPixmap(AppIcon::pixmap(DockLayout::iconId(k), 18, iconInk,
                                                    AppIcon::Style::Regular, 2.0));
                }
                drag->exec(Qt::CopyAction, Qt::CopyAction);
            };
            btn->onActivate = [this](const QString &k) {
                QStringList next = m_dockPreview ? static_cast<DockPreviewBar *>(m_dockPreview)->keys : DockLayout::defaultOrder();
                if (k == QLatin1String(DockLayout::Key::Separator)) {
                    // 分隔线只能落在两颗按钮之间：从末尾往左找最近的合法槽，
                    // 找不到就不改布局（不能插到会被 sanitize 删掉的首尾/相邻位置）。
                    const int slot = DockLayout::separatorSlot(next, next.size() - 1);
                    if (slot < 0)
                        return;
                    next = DockLayout::insertAt(next, k, slot);
                } else {
                    // 双击 / 单击加到末尾（普通动作由 sanitize 去重）。
                    next.insert(qMax(0, next.size() - 1), k);   // 锁固定在末尾
                }
                applyDockLayout(next, true);
            };
            return btn;
        };

        // 分隔线独立位：普通功能按钮网格之外的单独一行，竖线形态、始终可添加。
        auto *sepRow = new QHBoxLayout;
        sepRow->setContentsMargins(0, 0, 0, 0);
        sepRow->setSpacing(8);
        auto *sepBtn = makePaletteButton(QString::fromLatin1(DockLayout::Key::Separator));
        sepBtn->setMinimumWidth(56);
        sepRow->addWidget(sepBtn);
        sepRow->addStretch(1);
        gridRootLay->addLayout(sepRow);

        auto *gridLay = new QGridLayout;
        gridLay->setContentsMargins(0, 0, 0, 0);
        gridLay->setHorizontalSpacing(4);
        gridLay->setVerticalSpacing(4);
        gridRootLay->addLayout(gridLay);

        // 按钮按语义键复用：放置事件可能发生在 QDrag::exec 或双击处理期间。
        QVector<DockPaletteButton *> paletteButtons;
        for (const QString &key : DockLayout::availablePalette({}))
            paletteButtons.append(makePaletteButton(key));

        auto rebuildPalette = [this, gridLay, paletteButtons, sepBtn, lastInk = QColor()]() mutable {
            const QColor ink(QString::fromLatin1(UiStyle::pick("#d7d9dc", "#26282a")));
            const bool themeChanged = ink != lastInk;
            if (themeChanged) {
                lastInk = ink;
                sepBtn->setIcon(QIcon(dockSeparatorPixmap(ink)));
            }
            const QStringList available = DockLayout::availablePalette(m_dockKeys);
            int index = 0;
            for (DockPaletteButton *btn : paletteButtons) {
                if (themeChanged) {
                    if (btn->key == QLatin1String(DockLayout::Key::ZoomValue))
                        btn->setIcon(QIcon(dockZoomCapsulePixmap(btn->text())));
                    else
                        btn->setIcon(AppIcon::icon(DockLayout::iconId(btn->key), ink, 20));
                }
                gridLay->removeWidget(btn);
                const bool visible = available.contains(btn->key);
                btn->setVisible(visible);
                if (visible) {
                    gridLay->addWidget(btn, index / 4, index % 4);
                    ++index;
                }
            }
        };
        m_rebuildDockPalette = std::move(rebuildPalette);
        if (toolLay)
            toolLay->addWidget(grid);

        static_cast<DockPreviewBar *>(m_dockPreview)->onChanged = [this](const QStringList &keys) {
            applyDockLayout(keys, true);
        };
        connect(reset, &QPushButton::clicked, this, [this]() { resetDockLayout(); });

        // 初始值：配置里的自定义序，空 = 出厂序。
        const QString rawOrder = Config::instance().settings()
                                     .value(QStringLiteral("config/dock/buttons"), QString())
                                     .toString();
        m_dockKeys = rawOrder.trimmed().isEmpty()
                         ? DockLayout::defaultOrder()
                         : DockLayout::sanitize(rawOrder);
        if (DockLayout::isDefault(m_dockKeys))
            m_dockKeys = DockLayout::defaultOrder();
        static_cast<DockPreviewBar *>(m_dockPreview)->setKeys(m_dockKeys);
        m_rebuildDockPalette();
    }

    // 本页即时项（dock/style）的状态行，贴在页首。
    m_dockLiveNote = addLiveNote(page);
    applyPageRhythm(page);
}

void SettingsDialog::buildThemeMaterialPage(QWidget *page)
{
    // 2026-12-10 拆分：原「外观与显示」的主题与材质两组独立成页。
    // 键、默认值与主题即时下发链路（applyThemePreview）全部不变。

    // —— 主题 ——
    QWidget *sec = beginSection(page, tr("主题"));
    {
        SettingRowParts parts = addSettingRow(
            sec, tr("界面主题"),
            tr("跟随系统时由 Windows 深浅色设置决定"));
        m_themeCombo = makePopupCombo(parts.row);
        m_themeCombo->addItem(tr("跟随系统"), QStringLiteral("system"));
        m_themeCombo->addItem(tr("浅色"), QStringLiteral("light"));
        m_themeCombo->addItem(tr("深色"), QStringLiteral("dark"));
        m_themeCombo->setAccessibleName(tr("界面主题"));
        m_themeCombo->setFixedWidth(kGenComboW);
        parts.controls->addWidget(m_themeCombo, 0, Qt::AlignVCenter);
        connect(m_themeCombo, &QComboBox::currentIndexChanged, this, [this](int) {
            if (!m_themeApplying)
                applyThemePreview();
        });
    }

    const QString theme = sGet("theme", QStringLiteral("dark"));
    syncThemeControls(theme);
    m_themeAppliedSetting = theme;
    m_themeAppliedMode = themeMode(theme);
    updateThemeControlStates();

    // 跟随系统时，Windows 深浅色变化要刷新设置页自身 QSS 与主窗口表面；
    // 字段显示值保持「跟随系统」，不跟着系统色来回跳。
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this,
            [this](Qt::ColorScheme cs) {
                Q_UNUSED(cs);
                if (m_themeApplying || m_themePendingActive || !m_themeCombo)
                    return;
                if (m_themeCombo->currentData().toString() != QLatin1String("system"))
                    return;
                Theme::currentSetting() = QStringLiteral("system");
                refreshDialogStyle();
                if (auto *host = qobject_cast<MainWindow *>(parentWidget()))
                    host->refreshThemeSurfaces();
            });

    // —— 材质 ——
    sec = beginSection(page, tr("材质"));
    ToggleRow blurRow = addToggleRow(
        sec, tr("磨砂材质（右键菜单与信息浮层）"),
        tr("仅作用于右键菜单与信息浮层；Windows 11 效果最佳"),
        tr("磨砂材质"));
    m_blurMaterial = blurRow.toggle;
    m_blurMaterial->setChecked(bGet("ui/blur_material", false));
#if defined(Q_OS_WIN)
    if (QOperatingSystemVersion::current() < QOperatingSystemVersion::Windows11) {
        m_blurMaterial->setEnabled(false);   // 不写回、不落盘，保留用户已有取值
        if (blurRow.desc)
            blurRow.desc->setText(tr("当前系统不支持系统级磨砂，已停用"));
    }
#endif
    addHint(sec, tr("磨砂材质在 Windows 10 上降级为半透明。"));

    applyPageRhythm(page);
}

void SettingsDialog::buildPictureInfoPage(QWidget *page)
{
    // 2026-12-10 拆分：原「外观与显示」的画面信息 + 画布与透明背景独立成页。
    // 键、默认值与即时下发链路（m_liveChecks / m_liveCombos）全部不变。
    QWidget *sec = nullptr;

    // —— 画面信息（原浏览页视觉项整体搬入）——
    sec = beginSection(page, tr("画面信息"));
    auto *sideArrows = addSwitchRow(sec, tr("显示侧边箭头"), QString(),
                                    "view/show_side_arrow", false, true);
    auto *overlayName = addSwitchRow(sec, tr("显示文件名浮层"),
                                     tr("隐藏顶端菜单时按 Shift+Tab 显隐"),
                                     "view/overlay_filename", false, false);
    auto *animInfo = addSwitchRow(sec, tr("显示动画播放控制"), QString(),
                                  "view/show_anim_control", false, true);
    descToRowTip(animInfo, tr("GIF / MNG 时显示底部播放控制栏，并在信息行显示「第 n/N 帧」；关闭后两者一并隐藏"));
    auto *zoomInfo = addSwitchRow(sec, tr("显示缩放浮标"), QString(),
                                  "view/show_zoom_control", false, true);
    auto *tooltip = addSwitchRow(sec, tr("显示鼠标悬浮提示"), QString(),
                                 "view/show_tooltip", false, true);
    auto *smallFont = addSwitchRow(sec, tr("用小字体显示 EXIF / 文件信息"), QString(),
                                   "view/exif_small_font", false, false);
    m_liveChecks.append({ smallFont, "view/exif_small_font", false, false });
    m_liveChecks.append({ sideArrows, "view/show_side_arrow", false, false });
    m_liveChecks.append({ zoomInfo, "view/show_zoom_control", false, false });
    m_liveChecks.append({ animInfo, "view/show_anim_control", false, false });

    m_liveChecks.append({ overlayName, "view/overlay_filename", false, false });
    m_liveChecks.append({ tooltip, "view/show_tooltip", false, false });

    // —— 画布与透明背景（原「图像处理 · 透明背景」组）——
    sec = beginSection(page, tr("画布与透明背景"));
    // UI-001 §3.8：画布背景只有「棋盘 / 纯色」二选一，颜色自动跟随应用深浅
    // 主题；背景由绘制层铺满整个画布视口，不烘焙进图像。
    auto *canvasBgCombo = addComboRow(sec, tr("画布背景"), QString(),
                "imageproc/canvas_bg", QStringLiteral("checker"),
                { { "checker", tr("棋盘") }, { "solid", tr("纯色") } }, kGenComboW);
    descToRowTip(canvasBgCombo, tr("铺满整个画布视口，颜色随深浅主题自动变化，切换主题即时生效"));
    auto *transparency = addSwitchRow(sec, tr("显示透明区域"),
                 tr("关闭后透明像素直接透出画布背景"),
                 "imageproc/show_transparency", false, true);
    descToRowTip(transparency, tr("棋盘格固定在屏幕坐标，不随图片缩放和平移"));
    addSwitchRow(sec, tr("图片阴影"),
                 tr("在图片边缘加一圈阴影，浅色背景下的浅色图片也能看清边界；"
                    "仅屏幕预览，不进入复制、打印、批量转换与另存为"),
                 "imageproc/canvas_shadow", false, false);

    // GIF 透明背景（翻页批次 2，2026-11-20 重新暴露 + 自定义取色）：
    // 只影响 GIF 显示铺底，源文件/复制/导出保持原透明信息。旧 0..3 档语义
    // 不变；新增第 5 档「自定义颜色」，选色独立存 imageproc/gif_custom_color。
    m_gifBgCombo = addComboRow(sec, tr("GIF 透明背景"), QString(),
                               "imageproc/gif_transparent", QStringLiteral("0"),
                               {{QStringLiteral("0"), tr("默认调色板")},
                                {QStringLiteral("1"), tr("白色")},
                                {QStringLiteral("2"), tr("黑色")},
                                {QStringLiteral("3"), tr("中灰背景")},
                                {QStringLiteral("4"), tr("自定义颜色")}},
                               kGenComboW);
    descToRowTip(m_gifBgCombo, tr("只影响 GIF 显示铺底；源文件、复制与导出保持原透明信息"));
    auto gifColorParts = addSettingRow(sec, tr("自定义颜色"), QString());
    m_gifColorBtn = new QPushButton(gifColorParts.row);
    m_gifColorBtn->setFixedSize(56, 26);
    m_gifColorBtn->setCursor(Qt::PointingHandCursor);
    gifColorParts.controls->addWidget(m_gifColorBtn, 0, Qt::AlignVCenter);
    descToRowTip(m_gifColorBtn, tr("点击选择 GIF 透明区域的铺底颜色，选色即时重绘当前 GIF"));
    // 三个控件都即时预览（批次05 #27/#28 复验口径）：写盘与运行态下发统一走
    // applyLiveCombo / applyLiveCheck —— 下拉变更先下发画布，成功才写盘；
    // 失败把选中项退回上次成功值，不留下「配置变了、画面没变」的分叉。
    m_liveCombos.append({ m_gifBgCombo, QStringLiteral("imageproc/gif_transparent"),
                          tr("GIF 透明背景"), QString() });
    m_liveCombos.append({ canvasBgCombo, QStringLiteral("imageproc/canvas_bg"),
                          tr("画布背景"), QString() });
    m_liveChecks.append({ transparency, "imageproc/show_transparency", false, false });
    for (const ChkBind &b : m_chkBinds) {
        if (qstrcmp(b.key, "imageproc/canvas_shadow") != 0)
            continue;
        m_liveChecks.append({ b.cb, "imageproc/canvas_shadow", false, false });
    }
    m_browseLiveNote = addLiveNote(page);

    applyPageRhythm(page);
}

QString SettingsDialog::themeFromControls() const
{
    if (m_themeCombo) {
        const QString v = m_themeCombo->currentData().toString();
        if (v == QLatin1String("system") || v == QLatin1String("light")
            || v == QLatin1String("dark"))
            return v;
    }
    return QStringLiteral("dark");
}

void SettingsDialog::syncThemeControls(const QString &theme)
{
    if (!m_themeCombo)
        return;
    const QString v = (theme == QLatin1String("system") || theme == QLatin1String("light"))
        ? theme : QStringLiteral("dark");
    const int idx = m_themeCombo->findData(v);
    const QSignalBlocker blocker(m_themeCombo);
    m_themeCombo->setCurrentIndex(idx >= 0 ? idx : 2);
    m_themeLast = theme;
}

void SettingsDialog::updateThemeControlStates()
{
    // 单一 pop-up 字段没有互斥禁用项；三个值始终都可选。
    // 保留该入口供既有调用点（加载配置 / 失败回退）复用。
}

void SettingsDialog::syncAppliedTheme(const QString &theme)
{
    if (m_themeApplying)
        return;
    if (m_themeDefer)
        m_themeDefer->stop();
    ++m_themeSerial;
    m_themePendingActive = false;
    m_themePending.clear();
    syncThemeControls(theme);
    m_themeAppliedSetting = theme;
    m_themeAppliedMode = themeMode(theme);
    refreshDialogStyle();
}

void SettingsDialog::refreshDialogStyle()
{
    // 设置页构造时把 dialogQss() 编译进了局部表；主题切换后必须按新令牌重装，
    // 否则设置页（用户正在看的这一面）会停在旧主题。
    setStyleSheet(UiStyle::dialogQss() + extraQss());
    if (m_refreshAppMenuStyle) {
        m_refreshAppMenuStyle();
    }
    if (m_rebuildDockPalette) {
        m_rebuildDockPalette();
    }
    update();
}

void SettingsDialog::applyThemePreview()
{
    if (!m_themeCombo)
        return;

    const QString want = themeFromControls();
    ThemeProbe::begin("settings-select", want.toUtf8().constData());
    // 来源状态立即生效：跟随系统的监听条件与禁用态不依赖是否换肤。
    Theme::currentSetting() = want;
    updateThemeControlStates();

    if (themeMode(want) == m_themeAppliedMode) {
        // 等色：手选深色 ↔ 跟随系统(系统当前为深色) 等场景，运行态配色没变。
        // 只同步来源状态并作废在途请求，不重装全局调色板 / 全局样式。
        ++m_themeSerial;
        m_themePendingActive = false;
        m_themePending.clear();
        m_themeLast = want;
        m_themeAppliedSetting = want;
        // 等色也写盘：来源从「手选深色」变成「跟随系统」，配色虽未变，
        // 但配置必须保存，否则关窗后来源又跳回去。
        applyInstantValue(QStringLiteral("theme"), want);
        ThemeProbe::mark(ThemeProbe::currentSeq(), "settings-same-mode-done",
                         want.toUtf8().constData());
        return;
    }

    // 真正变色：点击回调只排队，重任务压到下一次事件循环执行（不在信号栈内
    // 同步重抛光）。2026-11-16：原来是等 PillToggle 旧胶囊动画 120ms+30ms，
    // 但主题字段早已改成下拉框、没有圆点动画，这段固定等待是纯延迟；
    // 快速连续选择仍由 m_themeSerial 保证只落最后一次。
    m_themePending = want;
    m_themePendingActive = true;
    ++m_themeSerial;
    ThemeProbe::mark(ThemeProbe::currentSeq(), "settings-defer-start",
                     want.toUtf8().constData());
    if (!m_themeDefer) {
        m_themeDefer = new QTimer(this);
        m_themeDefer->setSingleShot(true);
        connect(m_themeDefer, &QTimer::timeout, this, [this]() {
            ThemeProbe::mark(ThemeProbe::currentSeq(), "settings-defer-fire", "");
            applyPendingTheme(m_themeSerial);
        });
    }
    m_themeDefer->start(0);   // 仅排到下一事件循环，不再等旧开关动画 150ms
}

void SettingsDialog::applyPendingTheme(int serial)
{
    if (!m_themePendingActive || serial != m_themeSerial)
        return;   // 已被更新的点击或回滚取代，不能覆盖最终选择
    const QString want = m_themePending;
    m_themePendingActive = false;
    m_themePending.clear();
    if (!m_themeCombo)
        return;
    auto *host = qobject_cast<MainWindow *>(parentWidget());
    if (!host)
        return;

    m_themeApplying = true;
    QString error;
    const bool ok = host->applyLiveSetting(QStringLiteral("theme"), want, &error);
    if (ok) {
        m_themeAppliedSetting = want;
        m_themeAppliedMode = themeMode(want);
        m_themeLast = want;
        ThemeProbe::mark(ThemeProbe::currentSeq(), "dlg-style-start", "");
        refreshDialogStyle();
        ThemeProbe::mark(ThemeProbe::currentSeq(), "dlg-style-done", "");
        // 主题是即时项：切换成功即写盘，关闭窗口（含「不保存」）也保留。
        applyInstantValue(QStringLiteral("theme"), want);
        ThemeProbe::mark(ThemeProbe::currentSeq(), "settings-done",
                         want.toUtf8().constData());
    } else {
        // 运行态没变（失败发生在下发入口）；回退到运行态实际值，而不是
        // 用户最后一次点选值，避免「控件显示浅色、界面还是深色」。
        Theme::currentSetting() = m_themeAppliedSetting;
        syncThemeControls(m_themeAppliedSetting);
        updateThemeControlStates();
        QMessageBox::warning(this, tr("主题未应用"),
                             error.isEmpty() ? tr("本次主题切换失败，已恢复原设置。")
                                             : error);
    }
    m_themeApplying = false;
}

void SettingsDialog::flushPendingTheme()
{
    // 保存前把排队中的真实变色同步做完，避免「配置写浅色、运行态还没换」。
    if (m_themeDefer)
        m_themeDefer->stop();
    if (m_themePendingActive)
        applyPendingTheme(m_themeSerial);
}

// ===========================================================================
// 3. 图像处理
// ===========================================================================

void SettingsDialog::buildRenderQualityPage(QWidget *page)
{
    // 2026-12-10 拆分：原「图像处理」的渲染 / 旋转保存 / 色彩管理独立成「渲染与画质」页。
    // 键、默认值、即时链路保持原样。
    QWidget *sec = beginSection(page, tr("渲染"));
    // 批次05 #29：默认值与运行态对齐——首装无 key 时 Config::interpolation() 是
    // bicubic（"1"），旧 UI 写死 "0"（还标成「最近邻」）等于谎报运行档位。
    // 三档名按运行态口径写：0 = 双线性、1 = 双三次、2 = Lanczos。
    auto *interpCombo = addComboRow(sec, tr("插值算法"), QString(),
                "imageproc/interpolate", QStringLiteral("1"),
                { { "0", tr("双线性 (快)") }, { "1", tr("双三次 (平滑)") },
                  { "2", tr("Lanczos (锐利)") } });
    descToRowTip(interpCombo, tr("缩放重采样时使用；双线性最快、双三次为默认，Lanczos 最锐"));
    m_liveCombos.append({ interpCombo, QStringLiteral("imageproc/interpolate"),
                          tr("插值算法"), QString() });
    // 批次04 #20：强锐化即时项，切换当场重采样；与批次05 共用同一控件，只建一次。
    auto *sharp = addSwitchRow(sec, tr("使用强锐化滤镜"),
                               tr("Lanczos 且缩小到 100% 以下时生效"),
                               "imageproc/strong_sharpen", false, false);
    m_liveChecks.append({ sharp, "imageproc/strong_sharpen", false, false });

    // 图片旋转保存方式（#6）：三档下拉，键 config/rotate_save_mode，默认仅预览。
    // 写回只改方向元数据、不重编码压缩数据；旧版「旋转后自动保存」布尔开关已并入本档。
    sec = beginSection(page, tr("旋转保存"));
    addComboRow(sec, tr("图片旋转保存方式"),
                tr("仅改预览角度，或把旋转 / 翻转无损写回原文件（不改动压缩数据）"),
                "rotate_save_mode", QStringLiteral("0"),
                { { "0", tr("仅预览") }, { "1", tr("手动保存") },
                  { "2", tr("自动保存") } });

    // —— 色彩管理（随本页：与渲染 / 画质同属显示链路）——
    sec = beginSection(page, tr("色彩管理"));
    auto *iccFile = addSwitchRow(sec, tr("使用图片文件的 ICC 设置"), QString(),
                 "imageproc/image_icc", false, true);
    descToRowTip(iccFile, tr("打开带非 sRGB ICC 的图片时按配置转换上屏"));
    auto *iccMonitor = addSwitchRow(sec, tr("使用监视器的 ICC 设置"),
                                    tr("SDR 验证版：显示出口把 sRGB 转到当前屏幕关联配置；"
                                       "已开 Windows 自动颜色管理的屏幕跳过，跨屏自动重估"),
                                    "imageproc/monitor_icc", false, false);
    descToRowTip(iccMonitor, tr("无有效配置或转换失败时保持 sRGB 显示，原因见临时目录日志"));

    // 本页即时项（插值算法 / 强锐化）的状态行，贴在页首。
    m_imageProcLiveNote = addLiveNote(page);
    applyPageRhythm(page);
}

void SettingsDialog::buildCacheLoadPage(QWidget *page)
{
    // 2026-12-10 拆分：原「图像处理」的缓存与载入 + RAW 图片独立成页。
    // 键、默认值、即时下发链路保持原样。
    QWidget *sec = beginSection(page, tr("缓存与载入"));
    // #96：四档性能预算。首次默认「自动」——按本机物理内存落档（<7 / 7~28 / ≥28 GiB）。
    // 切档会同步刷新下方「缓存大小」的建议上限；用户之后手改数值框则以手改值为准。
    {
        const qint64 phys = DecodeService::instance().ledger().totalPhysBytes();
        const double gib = double(phys) / (1024.0 * 1024.0 * 1024.0);
        const PerfBudget::Tier autoTier = PerfBudget::autoTierFor(phys);
        const auto tierName = [](PerfBudget::Tier t) {
            switch (t) {
            case PerfBudget::Tier::Low:       return tr("低档");
            case PerfBudget::Tier::Medium:    return tr("中档");
            case PerfBudget::Tier::High:      return tr("高档");
            case PerfBudget::Tier::Unlimited: return tr("无限制");
            }
            return tr("中档");
        };
        m_perfBudget = addComboRow(sec, tr("性能预算"),
            tr("本机物理内存 %1 GiB，自动档推荐「%2」。决定缓存上限建议值，以及大图冷开"
               "是否整图 1:1 直出（超限一律回落单遍流式，不会报错拒开）")
                .arg(gib, 0, 'f', 1).arg(tierName(autoTier)),
            "imageproc/perf_budget", QStringLiteral("-1"),
            { { QStringLiteral("-1"), tr("自动（推荐）") },
              { QStringLiteral("0"), tr("低档") },
              { QStringLiteral("1"), tr("中档") },
              { QStringLiteral("2"), tr("高档") },
              { QStringLiteral("3"), tr("无限制") } });
    }
    // 批次04 #21：缓存下一张改为即时项——打开即当场预读前后相邻图，关闭即停止发新预读。
    auto *cacheNext = addSwitchRow(sec, tr("缓存下一张图片"), QString(),
                                   "imageproc/cache_image", false, true);
    m_liveChecks.append({ cacheNext, "imageproc/cache_image", false, false });
    {
        SettingRowParts parts = addSettingRow(sec, tr("缓存大小"),
                                              tr("全尺寸解码缓存的占用上限，范围 64–4096 MB，越界按边界值生效"));
        m_cacheSize = new QSpinBox(parts.row);
        m_cacheSize->setRange(64, 4096);   // 与 Config::cacheSizeMb() 同一夹取口径（批次04 #22）
        // 键入过程不逐字符下发：只有 Enter / 失焦（或按钮）提交一次，避免
        // 「输入 1→2→0→4→8」把缓存上限来回抖成 64 的中间态。
        m_cacheSize->setKeyboardTracking(false);
        m_cacheSize->setButtonSymbols(QAbstractSpinBox::NoButtons);
        m_cacheSize->setFixedHeight(kComboH);
        m_cacheSize->setFixedWidth(88);
        m_cacheSize->setAlignment(Qt::AlignCenter);
        m_cacheSize->setAccessibleName(tr("缓存大小"));
        parts.controls->addWidget(m_cacheSize, 0, Qt::AlignVCenter);
        auto *mb = new QLabel(tr("MB"), parts.row);
        mb->setObjectName(QStringLiteral("rowUnit"));
        parts.controls->addWidget(mb, 0, Qt::AlignVCenter);
    }
    // K5：持久开关（默认开）。关掉只影响下一次打开，当前画面继续可用。
    {
        auto *tileSwitch = addSwitchRow(sec, tr("使用大图磁盘瓦片缓存"),
            tr("关闭后下一次打开大图走原有解码路径；当前已打开的图不变"),
            "imageproc/tile_store", false, true);
        m_liveChecks.append({ tileSwitch, "imageproc/tile_store", false, true });
    }
    // K5/C11（A11）：大图缓存占用 + 清除。只清磁盘瓦片，绝不触碰
    // ImageCanvas / ImageCache → 当前画面像素不变；失败只用行内文案，不弹模态框。
    {
        SettingRowParts parts = addSettingRow(
            sec, tr("大图缓存"),
            tr("PNG 磁盘瓦片占用；清除只删缓存文件，不改变当前画面"));
        m_tileUsageLabel = new QLabel(parts.row);
        m_tileUsageLabel->setObjectName(QStringLiteral("rowTag"));
        m_tileUsageLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        m_tileClearButton = addButton(parts.row, tr("清除"));
        m_tileClearButton->setObjectName(QStringLiteral("tileStoreClear"));
        connect(m_tileClearButton, &QPushButton::clicked, this, [this]() {
            if (m_tileClearBusy) {
                return;   // 重复点击直接忽略，不排队第二次清理
            }
            m_tileClearBusy = true;
            m_tileClearButton->setEnabled(false);
            refreshTileUsage(false);   // 先显示「统计/清理中…」
            auto failed = std::make_shared<int>(0);
            auto *watcher = new QFutureWatcher<int>(this);
            connect(watcher, &QFutureWatcher<int>::finished, this,
                    [this, watcher, failed]() {
                watcher->deleteLater();
                m_tileClearBusy = false;
                if (m_tileClearButton) {
                    m_tileClearButton->setEnabled(true);
                }
                refreshTileUsage(*failed > 0);   // 仅真实删除失败才提示残留
            });
            watcher->setFuture(DecodeService::instance().submit(
                DecodeService::Lane::Background,
                [failed]() { return TileStore::wipeAll(failed.get()); }));
        });
        parts.controls->addWidget(m_tileUsageLabel, 0, Qt::AlignVCenter);
        parts.controls->addWidget(m_tileClearButton, 0, Qt::AlignVCenter);
        refreshTileUsage(false);
    }
    auto *previewMode = addSwitchRow(sec, tr("先显示低品质图片以加速渲染"), QString(),
                                     "imageproc/preview_mode", false, true);
    descToRowTip(previewMode, tr("开启时大图先按视口尺寸出一张快帧，随后替换为清晰全图；"
                                "关闭后直接等全图上屏"));
    // 批次05 #24：注册为即时项——切换即改解码策略（下一次打开大图就能看到
    // 先模糊后清晰 / 直接清晰），失败注入时开关退回、配置不写。
    m_liveChecks.append({ previewMode, "imageproc/preview_mode", false, false });

    // RAW（原「杂项 · RAW 图片」组）：三条开关的消费点都在解码链路。
    sec = beginSection(page, tr("RAW 图片"));
    auto *noRaw = addSwitchRow(sec, tr("不打开 RAW 图片文件"),
                               tr("开启后打开 RAW 只提示「已在设置中禁用 RAW 解码」；"
                                  "已在屏上的图不撤掉"),
                               "etc/no_raw_load", false, false);
    descToRowTip(noRaw, tr("拦的是「打开」这一步：翻到 RAW 时同样给这条提示，不显示也不解码"));
    // 批次21 #82：即时项——切换即下发运行态并写盘，关闭设置后保留。
    m_liveChecks.append({ noRaw, "etc/no_raw_load", false, false });
    auto *skipRaw = addSwitchRow(sec, tr("打开 JPEG 文件时，不打开同名 RAW 文件"),
                                 tr("只影响打开 JPEG 时是否带出同目录同名 RAW；"
                                    "直接打开 RAW 时列表照旧全带"),
                                 "etc/skip_raw_when_jpg", false, true);
    descToRowTip(skipRaw, tr("切换后立即重扫当前文件夹，不用重新打开目录"));
    // 批次21 #83：即时项——切换即重扫当前目录并写盘，关闭设置后保留。
    m_liveChecks.append({ skipRaw, "etc/skip_raw_when_jpg", false, true });
    // #84 RAW 缩略图：批次22 起为即时项，注册进 m_liveChecks 走「下发运行态 →
    // 写盘 → 失败回退」链路；与 #82 noRawLoad() 的 && 短路联动由消费点保留。
    auto *rawThumb = addSwitchRow(sec, tr("打开 RAW 图片文件时，显示已有缩略图"),
                 QString(),
                 "etc/raw_thumbnail", false, true);
    m_liveChecks.append({ rawThumb, "etc/raw_thumbnail", false, false });
    // 本页即时项的状态行：批次05 起统一由 addLiveNote(page) 贴在页首
    // （批次21 原来的「贴在本页中段」标签已并入同一条，避免一页两条）。

    // 本页即时项（缓存下一张 / 瓦片缓存 / 预读快帧 / RAW 三项）的状态行，贴在页首。
    m_cacheLiveNote = addLiveNote(page);
    applyPageRhythm(page);
}

// ===========================================================================
// 4. 格式关联：说明 + 两个系统按钮 + 四组格式勾选网格

// ===========================================================================
// 5. 键盘：勾选 | 热键 | 操作 表格（13 行）
// ===========================================================================

void SettingsDialog::buildKeyboardPage(QWidget *page)
{
    auto *pageLay = qobject_cast<QVBoxLayout *>(page->layout());
    if (!pageLay)
        return;

    // 退出行为（2026-11-21 九页重组）：原「一般」页的 Esc 退出挪到键盘页，
    // 与热键表同处一页；键名、默认值、即时下发链路均不变。
    {
        QWidget *escSec = beginSection(page, tr("退出行为"));
        escSec->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        auto *escExit = addSwitchRow(escSec, tr("按 ESC 退出"), QString(),
                                     "esc_exit", false, true);
        m_liveChecks.append({ escExit, "esc_exit", false, false });
    }

    // 页首说明：默认态 / 录入态两种文案（规格 §焦点与键盘状态）。冲突时由
    // 红条顶替，不叠两条提示（设计图 06）。
    m_keyHint = new QLabel(page);
    m_keyHint->setObjectName(QStringLiteral("pageHint"));
    m_keyHint->setWordWrap(true);
    // 退出行为组与热键说明之间留一段呼吸：说明属于整张键盘表，不是上一组的尾部。
    m_keyHint->setContentsMargins(kGenRowPadX, 16, kGenRowPadX, 6);
    m_keyHint->setText(tr("双击热键录入，Esc 清空。勾选即时生效，改绑需保存。"));
    pageLay->addWidget(m_keyHint);

    // 冲突红条：指出涉及的动作与键位，修正后自动消失（可被辅助技术读到）。
    m_keyBanner = new QWidget(page);
    m_keyBanner->setObjectName(QStringLiteral("keyBanner"));
    m_keyBanner->setAttribute(Qt::WA_StyledBackground, true);
    auto *bannerLay = new QHBoxLayout(m_keyBanner);
    bannerLay->setContentsMargins(10, 7, 10, 7);
    bannerLay->setSpacing(8);
    auto *bannerIcon = new QLabel(QStringLiteral("!"), m_keyBanner);
    bannerIcon->setObjectName(QStringLiteral("keyBannerIcon"));
    bannerIcon->setAlignment(Qt::AlignCenter);
    bannerIcon->setFixedSize(16, 16);
    bannerLay->addWidget(bannerIcon, 0, Qt::AlignVCenter);
    m_keyBannerText = new QLabel(m_keyBanner);
    m_keyBannerText->setObjectName(QStringLiteral("keyBannerText"));
    m_keyBannerText->setWordWrap(true);
    m_keyBannerText->setTextInteractionFlags(Qt::TextSelectableByMouse);
    bannerLay->addWidget(m_keyBannerText, 1);
    m_keyBanner->hide();
    pageLay->addWidget(m_keyBanner);

    auto *table = new QFrame(page);
    table->setObjectName(QStringLiteral("keyTable"));
    auto *tl = new QVBoxLayout(table);
    tl->setContentsMargins(0, 0, 0, 0);
    tl->setSpacing(0);

    // 表头 30px：操作 / 热键 / 启用（规格 §布局与文字）。
    auto *head = new QWidget(table);
    head->setObjectName(QStringLiteral("keyHead"));
    head->setFixedHeight(30);
    auto *hl = new QHBoxLayout(head);
    hl->setContentsMargins(0, 0, 0, 0);
    hl->setSpacing(0);
    auto makeHeadCell = [head](const QString &text, int width, int leftPad = 8) {
        auto *lab = new QLabel(text, head);
        lab->setObjectName(QStringLiteral("keyHeadCell"));
        lab->setContentsMargins(leftPad, 0, 8, 0);
        if (width > 0)
            lab->setFixedWidth(width);
        return lab;
    };
    hl->addWidget(makeHeadCell(tr("操作"), 0, kGenRowPadX), 1);
    hl->addWidget(makeHeadCell(tr("热键"), 160, 0));
    hl->addWidget(makeHeadCell(tr("启用"), 52, 0));
    hl->addSpacing(8);
    tl->addWidget(head);

    // 单一滚动区：表头固定，分组头与行一起滚（窄窗 900×660 用同一支）。
    auto *rowsArea = new KeyRowsArea(table);
    rowsArea->setObjectName(QStringLiteral("keyRowsArea"));
    auto *rowsBox = new QWidget;
    rowsBox->setObjectName(QStringLiteral("keyRowsBox"));
    auto *rl0 = new QVBoxLayout(rowsBox);
    rl0->setContentsMargins(0, 0, 0, 6);
    rl0->setSpacing(0);

    // 默认键位 = MainWindow 出厂硬编码值（PortableText；幻灯片出厂无单键）。
    // 四个分组按文件、浏览、显示与缩放、编辑与其他排列（规格 §焦点与键盘状态）。
    struct KeyDef {
        const char *group;
        const char *action;
        const char *hotkey;
        const char *label;
    };
    static const KeyDef defs[] = {
        { "file", "open",        "Ctrl+O",     QT_TR_NOOP("打开") },
        // 「打开文件夹」并入统一「打开」后，F 仍是可用键位：本行是 open 的第二键位槽
        // （槽位 id 沿用 openfolder，旧配置的键位/启用态继续生效，不会变成死键）。
        { "file", "openfolder",  "F",          QT_TR_NOOP("打开（备用键）") },
        { "nav",  "next",        "Right",      QT_TR_NOOP("翻下一张") },
        { "nav",  "prev",        "Left",       QT_TR_NOOP("翻上一张") },
        { "nav",  "next_frame",  "Ctrl+Right", QT_TR_NOOP("下一帧") },
        { "nav",  "prev_frame",  "Ctrl+Left",  QT_TR_NOOP("上一帧") },
        { "nav",  "slideshow",   "",           QT_TR_NOOP("幻灯片") },
        { "view", "zoom_in",     "Ctrl++",     QT_TR_NOOP("放大") },
        { "view", "zoom_out",    "Ctrl+-",     QT_TR_NOOP("缩小") },
        { "view", "actual_size", "0",          QT_TR_NOOP("实际大小") },
        { "view", "fit",         "9",          QT_TR_NOOP("适配窗口") },
        { "edit", "favorite",    "B",          QT_TR_NOOP("收藏") },
        { "edit", "del",         "Del",        QT_TR_NOOP("删除") },
    };
    static const struct { const char *id; const char *title; } groups[] = {
        { "file", QT_TR_NOOP("文件") },
        { "nav",  QT_TR_NOOP("浏览") },
        { "view", QT_TR_NOOP("显示与缩放") },
        { "edit", QT_TR_NOOP("编辑与其他") },
    };

    QString currentGroup;
    int groupCount = 0;
    int groupHeadTotal = 0;   // 交给行区：分组头也占纵向空间
    constexpr int kKeyRowH = 36;
    constexpr int kKeyGroupHeadH = 22;

    for (int i = 0; i < int(sizeof(defs) / sizeof(defs[0])); ++i) {
        const KeyDef &def = defs[i];
        const QString groupId = QString::fromLatin1(def.group);
        if (groupId != currentGroup) {
            currentGroup = groupId;
            auto *gh = new QWidget(table);
            gh->setObjectName(QStringLiteral("keyGroupHead"));
            gh->setAttribute(Qt::WA_StyledBackground, true);
            gh->setFixedHeight(kKeyGroupHeadH);
            auto *gl = new QHBoxLayout(gh);
            gl->setContentsMargins(kGenRowPadX, 0, 8, 0);
            auto *gt = new QLabel(gh);
            gt->setObjectName(QStringLiteral("keyGroupTitle"));
            for (const auto &g : groups) {
                if (groupId == QLatin1String(g.id)) {
                    gt->setText(tr(g.title));
                    break;
                }
            }
            gl->addWidget(gt);
            gl->addStretch(1);
            rl0->addWidget(gh);
            groupHeadTotal += kKeyGroupHeadH;
            ++groupCount;
        } else {
            auto *line = new QFrame(table);
            line->setObjectName(QStringLiteral("keyRowLine"));
            line->setFixedHeight(1);
            rl0->addWidget(line);
        }

        auto *row = new QWidget(table);
        row->setObjectName(QStringLiteral("keyRow"));
        row->setFixedHeight(kKeyRowH - 1);
        row->setAttribute(Qt::WA_StyledBackground, true);
        row->setAttribute(Qt::WA_Hover, true);
        auto *rl = new QHBoxLayout(row);
        rl->setContentsMargins(0, 0, 0, 0);
        rl->setSpacing(0);

        auto *actionLab = new QLabel(tr(def.label), row);
        actionLab->setObjectName(QStringLiteral("keyAction"));
        actionLab->setContentsMargins(kGenRowPadX, 0, 8, 0);
        rl->addWidget(actionLab, 1);

        // 热键列：键帽固定 88 宽、左对齐；右侧留出行内状态文字
        // （「正在录入」/「冲突」），不挤压键帽本身。
        auto *editHost = new QWidget(row);
        editHost->setFixedWidth(160);
        auto *el = new QHBoxLayout(editHost);
        el->setContentsMargins(0, 0, 0, 0);
        el->setSpacing(6);
        auto *edit = new QKeySequenceEdit(editHost);
        edit->setFixedSize(88, 26);
        new KeySeqPlaceholderFixer(edit);
        new KeySeqEscClearFilter(edit);
        new KeySeqStateFilter(edit, [this]() { refreshKeyEditingState(); });
        el->addWidget(edit, 0, Qt::AlignVCenter);
        auto *stateLab = new QLabel(editHost);
        stateLab->setObjectName(QStringLiteral("keyRowState"));
        stateLab->hide();
        el->addWidget(stateLab, 0, Qt::AlignVCenter);
        el->addStretch(1);
        rl->addWidget(editHost);

        auto *chkHost = new QWidget(row);
        chkHost->setFixedWidth(52);
        auto *cl2 = new QHBoxLayout(chkHost);
        cl2->setContentsMargins(0, 0, 0, 0);
        // 启用列统一用 checkbox（表格内逐项启用），不再是 mini switch。
        auto *chk = new V2CheckBox(chkHost);
        chk->setObjectName(QStringLiteral("keyEnable"));
        chk->setAccessibleName(tr("%1 启用").arg(tr(def.label)));
        cl2->addWidget(chk, 0, Qt::AlignCenter);
        rl->addWidget(chkHost);
        rl->addSpacing(8);

        // 任一字段改动即重算冲突：红条、行内标记与保存按钮一起变。
        connect(chk, &QCheckBox::toggled, this, [this]() { refreshKeyConflictBanner(); });
        connect(edit, &QKeySequenceEdit::keySequenceChanged, this,
                [this]() { refreshKeyConflictBanner(); });

        KeyRow kr;
        kr.cb = chk;
        kr.edit = edit;
        kr.actionLab = actionLab;
        kr.row = row;
        kr.action = QString::fromUtf8(def.action);
        // 旧槽位名 → 命令 ID（CommandCatalog 的 legacy 列）。键盘页从此按命令
        // 读写键位；找不到映射时留空，读写退回旧键行为。
        if (const CommandCatalog::Entry *ce =
                CommandCatalog::findLegacy(kr.action)) {
            kr.cmd = QString::fromLatin1(ce->id);
        }
        kr.defHotkey = QString::fromUtf8(def.hotkey);
        kr.label = tr(def.label);
        kr.stateLab = stateLab;
        m_keyRows.append(kr);
        // 批次13：行建好即按当前配置判定「启用」可用性（出厂空键的动作在没有任何
        // 热键时灰显，避免出现勾了却永远按不动的假开关）。
        refreshKeyRowAvail(m_keyRows.size() - 1);
        rl0->addWidget(row);
    }

    // 视口高于表格内容时，把多余空间留在最后一行下方。
    rl0->addStretch(1);
    rowsArea->setWidget(rowsBox);
    // 单一表格滚动区（规格 §审图索引）：表格吃满页面剩余高度，表头在滚动区
    // 之外固定，分组头与 13 行一起滚；900×660 与 1068×822 用同一支布局，
    // 只由可用高度决定露出多少行。不再做整行吸附——设计图 08 本身就允许
    // 末行被视口边缘自然截断。
    tl->addWidget(rowsArea, 1);
    table->ensurePolished();
    table->setMaximumHeight(head->height() + rowsBox->sizeHint().height()
                            + 2 * table->frameWidth());
    pageLay->addWidget(table, 1);
    pageLay->addStretch();

    applyPageRhythm(page);
}

// ===========================================================================
// 6. 鼠标：两条设定 + 两列「按键 → 动作」
// ===========================================================================

void SettingsDialog::buildMousePage(QWidget *page)
{
    QWidget *sec = beginSection(page, tr("鼠标设定"));
    // 两项均已接线：双击最大化/还原走 ImageCanvas::doubleClickRequested →
    // MainWindow 切换窗口；两侧单击翻页走 edgeTurnRequested，且老配置默认值
    // 做过一次性迁移（main.cpp 的 etc/migrated_side_click）。
    addSwitchRow(sec, tr("双击最大化 / 还原"), QString(),
                 "mouse/dblclick_maximize", false, true);
    addSwitchRow(sec, tr("单击屏幕两侧时翻页"), QString(),
                 "mouse/click_side_pageturn", false, false);

    sec = beginSection(page, tr("按键映射"));

    // 翻页批次 2（2026-11-20）：按键与手势独立映射。中键拆成「单击 / 拖动」
    // 两行，滚轮上下各自一行、单向「无」只停用该方向。左/右/X/Y 键由
    // ImageCanvas 判定后发 mouseActionRequested → MainWindow::onMouseAction
    // 派发；中键单击与滚轮翻页走同一派发器；none 保留内置行为（左键拖拽、
    // 右键菜单等）。支持矩阵外的档位灰显并说明原因，不做假开关。
    struct BtnDef { const char *key; const char *label; const char *def; bool configurable; };
    static const BtnDef btns[] = {
        { "mouse/btn_left",         QT_TR_NOOP("鼠标左键"),   "none",       true },
        { "mouse/btn_middle_click", QT_TR_NOOP("中键单击"),   "fullscreen", true },
        { "mouse/btn_middle_drag",  QT_TR_NOOP("中键拖动"),   "pan",        true },
        { "mouse/btn_right",        QT_TR_NOOP("鼠标右键"),   "none",       true },
        { "mouse/btn_x",            QT_TR_NOOP("X 键"),       "none",       true },
        { "mouse/btn_y",            QT_TR_NOOP("Y 键"),       "none",       true },
        { "mouse/wheel_up",         QT_TR_NOOP("滚轮向上"),   "zoom_in",    true },
        { "mouse/wheel_down",       QT_TR_NOOP("滚轮向下"),   "zoom_out",   true },
    };

    const auto opts = actionOptions();
    for (int i = 0; i < 8; ++i) {
        const BtnDef &b = btns[i];
        SettingRowParts parts = addSettingRow(sec, tr(b.label), QString());
        auto *combo = makePopupCombo(parts.row);
        for (const auto &opt : opts)
            combo->addItem(opt.second, opt.first);
        const QString key = QString::fromUtf8(b.key);
        // 支持矩阵：右键 / X / Y 没有拖拽平移实现（按下即派发，无拖动阶段）；
        // 中键单击是点击手势，pan 灰显；中键拖动只支持 none/pan；
        // 滚轮支持 无/放大/缩小/翻下一张/翻上一张（连滚即连翻）。
        QStringList allowed;
        QString denyTip;
        if (key == QLatin1String("mouse/btn_right")
            || key == QLatin1String("mouse/btn_x")
            || key == QLatin1String("mouse/btn_y")) {
            for (int j = 0; j < opts.size(); ++j) {
                if (opts[j].first == QLatin1String("pan")) {
                    if (auto *model = qobject_cast<QStandardItemModel *>(combo->model())) {
                        if (auto *item = model->item(j)) {
                            const QString why = tr("该按键没有拖拽平移实现，灰显不可选");
                            item->setEnabled(false);
                            item->setToolTip(why);
                            item->setData(why, Qt::UserRole + 1);
                        }
                    }
                }
            }
        } else if (key == QLatin1String("mouse/btn_middle_click")) {
            for (int j = 0; j < opts.size(); ++j) {
                if (opts[j].first == QLatin1String("pan")) {
                    if (auto *model = qobject_cast<QStandardItemModel *>(combo->model())) {
                        if (auto *item = model->item(j)) {
                            const QString why = tr("单击手势不支持拖拽平移；拖动请在「中键拖动」单独设置");
                            item->setEnabled(false);
                            item->setToolTip(why);
                            item->setData(why, Qt::UserRole + 1);
                        }
                    }
                }
            }
        } else if (key == QLatin1String("mouse/btn_middle_drag")) {
            allowed << QStringLiteral("none") << QStringLiteral("pan");
            denyTip = tr("拖动手势仅支持「无操作 / 拖拽平移」；点击动作请在「中键单击」单独设置");
        } else if (key == QLatin1String("mouse/wheel_up")
                   || key == QLatin1String("mouse/wheel_down")) {
            allowed << QStringLiteral("none") << QStringLiteral("zoom_in")
                    << QStringLiteral("zoom_out") << QStringLiteral("next")
                    << QStringLiteral("prev");
            denyTip = tr("滚轮仅支持「无操作 / 放大 / 缩小 / 翻下一张 / 翻上一张」；"
                         "单向选「无」只停用该方向");
        }
        if (!allowed.isEmpty()) {
            for (int j = 0; j < opts.size(); ++j) {
                if (allowed.contains(opts[j].first))
                    continue;
                if (auto *model = qobject_cast<QStandardItemModel *>(combo->model())) {
                    if (auto *item = model->item(j)) {
                        item->setEnabled(false);
                        item->setToolTip(denyTip);
                        item->setData(denyTip, Qt::UserRole + 1);
                    }
                }
            }
        }
        // 2026-11-17：与分组页脚同一句话，不再在每个下拉上重复一遍。
        combo->setCursor(Qt::PointingHandCursor);
        combo->setFixedHeight(kComboH);
        combo->setProperty("reqW", 170);
        combo->setFixedWidth(170);
        parts.controls->addWidget(combo, 0, Qt::AlignVCenter);

        if (!b.configurable)
            markUnavailable(parts.row);   // 整行（行标签 + 下拉）一起灰

        m_mouseRows.append({ combo, QString::fromUtf8(b.key), QString::fromUtf8(b.def) });
    }

    addHint(sec, tr("「无」保留内置行为：左键拖拽平移、边缘单击翻页、右键菜单。"
                    "中键单击与拖动分别设置（默认单击全屏、拖动平移）；滚轮上下独立生效，"
                    "单向选「无」只停用该方向。映射在下次触发该按键时生效。"));
    applyPageRhythm(page);
}

// ===========================================================================
// 7. 书签

// ===========================================================================
// 8. 上下文菜单
// ===========================================================================

// 验收探针（--smoke settingsctx:<leaf>）：切到上下文菜单页并点击指定开关。
// 点击走 PillToggle::toggled → writeValues 真实写盘链路，等价鼠标点击。
// 导航/点击都延迟到事件循环稳定后（与 settingspage: 探针同节奏）。
void SettingsDialog::refreshTileUsage(bool clearFailed)
{
    if (!m_tileUsageLabel) {
        return;
    }
    const quint64 gen = ++m_tileStatsGeneration;   // 每次请求作废上一次迟到回投
    m_tileUsageLabel->setText(tr("统计中…"));
    m_tileUsageLabel->setToolTip(QString());
    // QFutureWatcher 的 finished 在 GUI 线程发出；窗口析构时 watcher 随 parent 销毁，
    // 后台任务继续跑完也不会回调已销毁的控件（避免 shutdown 期跨线程 invokeMethod 竞态）。
    auto *watcher = new QFutureWatcher<qint64>(this);
    connect(watcher, &QFutureWatcher<qint64>::finished, this,
            [this, watcher, gen, clearFailed]() {
        watcher->deleteLater();
        if (gen != m_tileStatsGeneration || !m_tileUsageLabel) {
            return;
        }
        const qint64 bytes = watcher->result();
        QString text;
        if (bytes >= (qint64(1) << 30)) {
            text = tr("%1 GiB").arg(double(bytes) / double(qint64(1) << 30), 0, 'f', 2);
        } else if (bytes >= (qint64(1) << 20)) {
            text = tr("%1 MB").arg(double(bytes) / double(qint64(1) << 20), 0, 'f', 1);
        } else if (bytes >= 1024) {
            text = tr("%1 KB").arg(double(bytes) / 1024.0, 0, 'f', 0);
        } else {
            text = tr("%1 B").arg(bytes);
        }
        if (clearFailed && bytes > 0) {
            text = tr("%1 · 部分文件未能清除").arg(text);
        }
        m_tileUsageLabel->setText(text);
        m_tileUsageLabel->setToolTip(tr("实际占用 %1 字节").arg(bytes));
    });
    watcher->setFuture(DecodeService::instance().submit(
        DecodeService::Lane::Background, []() { return TileStore::totalBytes(); }));
}

void SettingsDialog::probeTileStoreClear(const QString &out)
{
    QTimer::singleShot(400, this, [this, out]() {
        ensureAllPagesBuilt();
        auto *btn = findChild<QPushButton *>(QStringLiteral("tileStoreClear"));
        if (btn && btn->isEnabled()) {
            btn->click();   // 生产槽：Background 车道 wipeAll + queued 回填
        }
        QTimer::singleShot(2200, this, [this, out]() {
            QFile f(out);
            if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                f.write((m_tileUsageLabel ? m_tileUsageLabel->text() : tr("<no-label>"))
                            .toUtf8());
            }
        });
    });
}

void SettingsDialog::probeTileStoreToggle(bool on)
{
    QTimer::singleShot(400, this, [this, on]() {
        ensureAllPagesBuilt();
        const auto toggles = findChildren<PillToggle *>();
        for (PillToggle *t : toggles) {
            // cfgKey 由 addSwitchRow 写入，是生产拨动链路绑定的同一份键。
            if (t->property("cfgKey").toString() == QLatin1String("imageproc/tile_store")) {
                if (t->isChecked() != on) {
                    t->setChecked(on);   // 触发 PillToggle::toggled → applyLiveCheck
                }
                return;
            }
        }
    });
}

void SettingsDialog::probeCtxToggle(const QString &leaf)
{
    QTimer::singleShot(400, this, [this, leaf]() {
        const auto navs = findChildren<QPushButton *>(QStringLiteral("navItem"));
        for (QPushButton *b : navs) {
            if (b->text().contains(tr("Windows 集成"))) {
                b->click();
                break;
            }
        }
        QTimer::singleShot(400, this, [this, leaf]() {
            const QString want = QStringLiteral("ctxmenu.") + leaf;
            const auto toggles = findChildren<PillToggle *>();
            for (PillToggle *t : toggles) {
                if (t->accessibleName() == want) {
                    t->click();
                    return;
                }
            }
        });
    });
}

// 本任务验收探针（--smoke appmenu:<id>[,<id>…]）：切到上下文菜单页后依次点击
// 应用内右键菜单可见性开关（appMenuId），驱动「父关子灰 /
// 组关整树灰 / 父开全量」等状态；--smoke appmenureset 点「恢复默认菜单」。
// 同样走真实 PillToggle::toggled / clicked → 写盘链路。
void SettingsDialog::probeAppMenuToggle(const QString &ids)
{
    QTimer::singleShot(400, this, [this, ids]() {
        selectPage(m_appMenuPageIndex);
        QTimer::singleShot(400, this, [this, ids]() {
            const QStringList list = ids.split(u',');
            for (const QString &raw : list) {
                const QString want = raw.trimmed();
                for (PillToggle *t : findChildren<PillToggle *>()) {
                    if (t->property("appMenuId").toString() == want) {
                        t->click();
                        break;
                    }
                }
            }
        });
    });
}

void SettingsDialog::probeAppMenuReset()
{
    QTimer::singleShot(400, this, [this]() {
        selectPage(m_appMenuPageIndex);
        QTimer::singleShot(400, this, [this]() {
            if (auto *btn = findChild<QPushButton *>(QStringLiteral("btnResetAppMenu"))) {
                btn->click();
            }
        });
    });
}

// probeAppMenuPageGrab（--smoke ctxsettings:<out>）：切到上下文菜单页后把
// 整页内容 grab 落盘（长图，不受滚动视口裁剪）。页面按本任务的
// btnResetAppMenu 标记定位，不依赖页序号。
void SettingsDialog::probeAppMenuPageGrab(const QString &out)
{
    QTimer::singleShot(400, this, [this, out]() {
        selectPage(m_appMenuPageIndex);
        QTimer::singleShot(400, this, [this, out]() {
            auto *scroll = qobject_cast<QScrollArea *>(m_appMenuOutline);
            if (scroll && scroll->widget()) {
                scroll->widget()->grab().save(out);
            }
            QCoreApplication::quit();
        });
    });
}

// probeAppMenuWindow（--smoke appmenushot:<out>[:<W>x<H>]）：切到「查看器右键
// 菜单」页，可选改窗口尺寸，再抓整个设置窗（侧栏 + 页头 + 大纲 + 页脚）。
void SettingsDialog::probeAppMenuWindow(const QString &out, int w, int h, const QString &scrollTo,
                                       const QString &steps)
{
    QTimer::singleShot(350, this, [this, out, w, h, scrollTo, steps]() {
        selectPage(m_appMenuPageIndex);
        if (w > 0 && h > 0) {
            resize(w, h);
        }
        QTimer::singleShot(600, this, [this, out, scrollTo, steps]() {
            auto *sc = qobject_cast<QScrollArea *>(m_appMenuOutline);
            const auto rows = m_appMenuPage->findChildren<QWidget *>(QStringLiteral("appMenuRow"));
            auto rowById = [&rows](const QString &id) -> QWidget * {
                for (QWidget *row : rows) {
                    if (row->property("appMenuId").toString() == id)
                        return row;
                }
                return nullptr;
            };
            auto *find = m_appMenuPage->findChild<QLineEdit *>(QStringLiteral("appMenuFind"));
            QStringList states;
            auto snapshot = [&, this](const QString &label) {
                const int top = sc->verticalScrollBar()->value();
                const QWidget *focus = QApplication::focusWidget();
                QString focused;
                QString anchor;
                for (QWidget *row : rows) {
                    if (row->isVisible() && anchor.isEmpty() && row->y() + row->height() > top) {
                        anchor = QStringLiteral("%1@%2")
                            .arg(row->property("appMenuId").toString()).arg(row->y() - top);
                    }
                    if (focus && (focus == row || row->isAncestorOf(focus))) {
                        focused = row->property("appMenuId").toString();
                        if (qobject_cast<const PillToggle *>(focus))
                            focused += QStringLiteral(".switch");
                        else if (focus->objectName() == QLatin1String("outlineChevron"))
                            focused += QStringLiteral(".chevron");
                    }
                }
                states << QStringLiteral("%1 size=%2x%3 scroll=%4 anchor=%5 focus=%6 search=%7 query=%8")
                              .arg(label).arg(width()).arg(height()).arg(top).arg(anchor, focused)
                              .arg(find->hasFocus() ? 1 : 0).arg(find->text());
                states << QStringLiteral("  tableWidth=%1 navWidth=%2")
                              .arg(sc->parentWidget()->width()).arg(m_navRail->width());
                for (QWidget *row : rows) {
                    if (!row->isVisible())
                        continue;
                    auto *chev = row->findChild<QAbstractButton *>(QStringLiteral("outlineChevron"));
                    auto *toggle = row->findChild<PillToggle *>();
                    states << QStringLiteral("  %1 y=%2 h=%3 expanded=%4 switch=%5 enabled=%6 %7")
                                  .arg(row->property("appMenuId").toString()).arg(row->y()).arg(row->height())
                                  .arg(chev ? int(chev->isChecked()) : -1)
                                  .arg(toggle ? int(toggle->isChecked()) : -1)
                                  .arg(toggle ? int(toggle->isEnabled()) : -1)
                                  .arg(row->accessibleDescription());
                }
            };
            if (!steps.isEmpty()) {
                for (const QString &step : steps.split(QLatin1Char(';'))) {
                    QApplication::processEvents();
                    if (step.startsWith(QLatin1String("find="))) {
                        find->setFocus(Qt::ShortcutFocusReason);
                        find->setText(step.mid(5));
                    } else if (step == QLatin1String("clear")) {
                        if (auto *clear = find->findChild<QAction *>(QStringLiteral("appMenuClearSearch")))
                            clear->trigger();
                    } else if (step.startsWith(QLatin1String("state="))) {
                        snapshot(step.mid(6));
                    } else if (step.startsWith(QLatin1String("size="))) {
                        const QStringList size = step.mid(5).split(u'x');
                        resize(size.value(0).toInt(), size.value(1).toInt());
                    } else if (step.startsWith(QLatin1String("page="))) {
                        selectPage(step.mid(5).toInt());
                    } else if (step.startsWith(QLatin1String("theme=")) && m_themeCombo) {
                        m_themeCombo->setCurrentIndex(m_themeCombo->findData(step.mid(6)));
                    } else if (step.startsWith(QLatin1String("scroll="))) {
                        if (QWidget *row = rowById(step.mid(7)))
                            sc->verticalScrollBar()->setValue(row->y() + 3);
                    } else if (step.startsWith(QLatin1String("toggle="))) {
                        const QString id = step.mid(7);
                        const auto boxes = findChildren<QCheckBox *>();
                        for (QCheckBox *cb : boxes) {
                            if (cb->property("appMenuId").toString() == id) {
                                cb->click();
                                break;
                            }
                        }
                    } else if (step.startsWith(QLatin1String("expand="))) {
                        // 展开指定节点（只点三角），用于取证「六个默认关闭项」
                        const QString id = step.mid(7);
                        for (QWidget *w : findChildren<QWidget *>()) {
                            if (w->property("appMenuId").toString() == id && w->objectName() == QLatin1String("appMenuRow")) {
                                const auto chevs = w->findChildren<QAbstractButton *>();
                                for (QAbstractButton *b : chevs) {
                                    // 只点三角，别落到同一行里的胶囊开关上
                                    // （OutlineChevron 无 Q_OBJECT，metaObject 是基类的，
                                    //  只能按 objectName 认）
                                    if (b->objectName() == QLatin1String("outlineChevron")
                                        && b->isVisible()) {
                                        b->click();
                                        break;
                                    }
                                }
                                break;
                            }
                        }
                    } else if (step.startsWith(QLatin1String("focus="))) {
                        const QStringList target = step.mid(6).split(u'.');
                        if (target.first() == QLatin1String("search")) {
                            find->setFocus(Qt::ShortcutFocusReason);
                        } else if (QWidget *row = rowById(target.first())) {
                            QWidget *control = row;
                            if (target.value(1) == QLatin1String("chevron"))
                                control = row->findChild<QAbstractButton *>(QStringLiteral("outlineChevron"));
                            else if (target.value(1) == QLatin1String("switch"))
                                control = row->findChild<PillToggle *>();
                            if (control)
                                control->setFocus(Qt::ShortcutFocusReason);
                        }
                    } else if (step == QLatin1String("expandall")) {
                        // 全量节点核对：把所有折叠的三角点开
                        const auto chevs = findChildren<QAbstractButton *>();
                        for (QAbstractButton *b : chevs) {
                            if (b->objectName() == QLatin1String("outlineChevron")
                                && b->isVisible()
                                && !b->property("expanded").toBool()) {
                                b->click();
                                QApplication::processEvents();
                            }
                        }
                    } else if (step == QLatin1String("save")) {
                        m_btnOk->click();
                        QTimer::singleShot(80, qApp, &QCoreApplication::quit);
                        return;
                    } else if (step == QLatin1String("reset")) {
                        for (QPushButton *b : findChildren<QPushButton *>()) {
                            if (b->objectName() == QLatin1String("btnResetAppMenu")) {
                                b->click();
                                break;
                            }
                        }
                    } else if (step.startsWith(QLatin1String("focusobj="))) {
                        // 按 objectName 直接聚焦（关于页 GitHub 链接的键盘焦点取证）：
                        // 先发一次按键让 InputModeWatcher 切到键盘模式，再设焦点。
                        QKeyEvent wake(QEvent::KeyPress, Qt::Key_F13, Qt::NoModifier);
                        QApplication::sendEvent(this, &wake);
                        if (QWidget *w = findChild<QWidget *>(step.mid(9)))
                            w->setFocus(Qt::ShortcutFocusReason);
                        QApplication::processEvents();
                    } else if (step.startsWith(QLatin1String("preview="))) {
                        // 打开常驻预览的二级浮层（取证：两级菜单与浮动位置）
                        if (auto *pv = qobject_cast<AppMenuPreview *>(m_appMenuPreview)) {
                            pv->setExpanded(step.mid(8));
                            QApplication::processEvents();
                        }
                    } else if (step.startsWith(QLatin1String("locate="))) {
                        // 预览 → 大纲 反向定位：向常驻预览投递真实鼠标按下/松开，
                        // 走 AppMenuPreview::mousePressEvent → localizeOutline。
                        // 叶子行若被执行命令会弹「打开图片」对话框，探针会被卡住，
                        // 因此「大纲滚到该行 + 焦点落在该行」本身就是「不执行命令」的证据。
                        if (auto *pv = qobject_cast<AppMenuPreview *>(m_appMenuPreview)) {
                            const QRect r = pv->probeRowRect(step.mid(7));
                            if (r.isValid()) {
                                const QPoint c = r.center();
                                const QPoint g = pv->mapToGlobal(c);
                                QMouseEvent press(QEvent::MouseButtonPress, c, g, Qt::LeftButton,
                                                  Qt::LeftButton, Qt::NoModifier);
                                QMouseEvent release(QEvent::MouseButtonRelease, c, g,
                                                    Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                QApplication::sendEvent(pv, &press);
                                QApplication::sendEvent(pv, &release);
                                QApplication::processEvents();
                            }
                        }
                    } else if (step.startsWith(QLatin1String("wait="))) {
                        // 等动画/布局落位（开关滑块过渡 120ms）
                        QElapsedTimer t;
                        t.start();
                        const int ms = step.mid(5).toInt();
                        while (t.elapsed() < ms) {
                            QApplication::processEvents(QEventLoop::AllEvents, 10);
                        }
                    } else if (step.startsWith(QLatin1String("keys="))) {
                        const auto names = step.mid(5).split(QLatin1Char(' '), Qt::SkipEmptyParts);
                        for (const QString &n : names) {
                            int key = 0;
                            if (n == QLatin1String("Down")) key = Qt::Key_Down;
                            else if (n == QLatin1String("Up")) key = Qt::Key_Up;
                            else if (n == QLatin1String("Left")) key = Qt::Key_Left;
                            else if (n == QLatin1String("Right")) key = Qt::Key_Right;
                            else if (n == QLatin1String("Enter")) key = Qt::Key_Return;
                            else if (n == QLatin1String("Escape")) key = Qt::Key_Escape;
                            else if (n == QLatin1String("Space")) key = Qt::Key_Space;
                            if (key && QApplication::focusWidget()) {
                                QKeyEvent ev(QEvent::KeyPress, key, Qt::NoModifier);
                                QApplication::sendEvent(QApplication::focusWidget(), &ev);
                                QApplication::processEvents();
                            }
                        }
                    }
                }
                QApplication::processEvents();
            }
            // 可选：把指定节点滚到可视区（验收「应用」等屏外分组用）
            if (!scrollTo.isEmpty() && sc) {
                if (scrollTo == QLatin1String("max")) {
                    sc->verticalScrollBar()->setValue(sc->verticalScrollBar()->maximum());
                } else if (scrollTo == QLatin1String("full")) {
                    // 长图取证：整张大纲表面（不受视口裁剪），供全量节点核对
                    if (QWidget *surface = sc->widget()) {
                        QApplication::processEvents();
                        const QPixmap pm = surface->grab();
                        QImage img(pm.size(), QImage::Format_ARGB32);
                        img.fill(UiStyle::color(UiStyle::fluent::cardBg()));
                        QPainter pp(&img);
                        pp.drawPixmap(0, 0, pm);
                        pp.end();
                        img.save(out);
                        QTimer::singleShot(60, qApp, &QCoreApplication::quit);
                        return;
                    }
                } else {
                    for (QWidget *w : findChildren<QWidget *>()) {
                        if (w->property("appMenuId").toString() == scrollTo && w->objectName() == QLatin1String("appMenuRow")) {
                            const int y = w->mapTo(sc->widget(), QPoint(0, 0)).y();
                            sc->verticalScrollBar()->setValue(y);
                            break;
                        }
                    }
                }
            }
            snapshot(QStringLiteral("final"));
            QFile report(out + QStringLiteral(".txt"));
            if (report.open(QIODevice::WriteOnly | QIODevice::Text)) {
                report.write(states.join(u'\n').toUtf8());
            }
            QPixmap base = grab();
            // 二级浮层是独立顶层窗口，grab() 拍不到：按屏幕坐标叠回同一张图
            for (QWidget *tl : QApplication::topLevelWidgets()) {
                if (tl->objectName() != QLatin1String("appMenuPreviewPopup") || !tl->isVisible()) {
                    continue;
                }
                const QPoint off = tl->mapToGlobal(QPoint(0, 0)) - mapToGlobal(QPoint(0, 0));
                QPainter pp(&base);
                pp.drawPixmap(off, tl->grab());
            }
            base.save(out);
            QTimer::singleShot(80, qApp, &QCoreApplication::quit);
        });
    });
}

// ---------------------------------------------------------------------------
// 查看器右键菜单页 · 大纲视图与开关层级修订（2026-11-16）
// 设计基准：管理/SoleView-右键菜单设计-20261114/全量配置修订/大纲视图方案-开关层级修订
//
// 结构：页内查找栏 → 固定列头 → 单一大纲表面（圆角 9，内部独立纵向滚动）。
// 层级：五个根组各有总开关；三角只切设置页展开，开关只切右键菜单可见性。
// 开关层级（规格 §开关判定）：某父节点「直接子级里可独立配置的入口数」为 0 或 1
//   时子行不再放开关，只保留父组总开关（危险操作 → 删除即此例）；≥2 时父组总开关
//   加子项各自开关。枚举值 / 执行参数行恒为只展示。
// 可见性仍唯一写 config/appmenu/<id>（目录见 MenuCatalog.h）；父关子灰但保原值，
// 重新开启按原值恢复；展开状态写 ui/appmenu_expanded/<id>，与开关值分开保存。
// ---------------------------------------------------------------------------

namespace {

constexpr int kOutlineIndent = 18;
constexpr int kOutlineChevronSize = 24;
constexpr int kOutlineLeft = 4;
constexpr int kOutlineRight = 2;
constexpr int kOutlineScrollWidth = 10;
constexpr int kOutlineGap = 6;

class OutlineChevron : public QAbstractButton
{
public:
    explicit OutlineChevron(QWidget *parent) : QAbstractButton(parent)
    {
        setObjectName(QStringLiteral("outlineChevron"));
        setFixedSize(kOutlineChevronSize, kOutlineChevronSize);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
        setCheckable(true);
    }

    void setExpanded(bool expanded, const QString &label, bool filtering)
    {
        const QSignalBlocker blocker(this);
        setChecked(expanded);
        setProperty("expanded", expanded);
        setAccessibleName(label);
        setAccessibleDescription(filtering
            ? SettingsDialog::tr("查找期间沿匹配路径展开")
            : expanded ? SettingsDialog::tr("已展开") : SettingsDialog::tr("已收起"));
        setToolTip(accessibleDescription());
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF target = QRectF(rect()).adjusted(2, 2, -2, -2);
        if (underMouse() && isEnabled()) {
            p.setPen(Qt::NoPen);
            p.setBrush(UiStyle::fluent::hoverColor());
            p.drawRoundedRect(target, 4, 4);
        }
        if (hasFocus() && property("kbFocus").toBool()) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QColor(UiStyle::fluent::focus()), 2));
            p.drawRoundedRect(target, 4, 4);
        }
        p.translate(width() / 2.0, height() / 2.0);
        if (isChecked()) {
            p.rotate(90);
        }
        p.setPen(Qt::NoPen);
        p.setBrush(UiStyle::fluent::descColor());
        p.drawPolygon(QPolygonF({{-2.5, -4}, {3, 0}, {-2.5, 4}}));
    }

    // The saved or filtered tree is the source of the checked state.
    void nextCheckState() override {}
};

class OutlineRowWidget : public QWidget
{
public:
    explicit OutlineRowWidget(bool root, QWidget *parent) : QWidget(parent), m_root(root)
    {
        setAttribute(Qt::WA_Hover);
        setFocusPolicy(Qt::StrongFocus);
        setMinimumHeight(root ? 33 : 32);
    }

    void setMatchHit(bool hit)
    {
        m_hit = hit;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        if (m_root) {
            p.fillRect(rect(), QColor(UiStyle::fluent::outlineAlt()));
        }
        if (m_hit || underMouse()) {
            p.fillRect(rect(), m_hit ? QColor(UiStyle::fluent::searchHit())
                                     : UiStyle::fluent::hoverColor());
        }
        p.setPen(QColor(UiStyle::fluent::outlineLine()));
        p.drawLine(0, height() - 1, width(), height() - 1);
        if (hasFocus() && property("kbFocus").toBool()) {
            p.setRenderHint(QPainter::Antialiasing);
            p.setPen(QPen(QColor(UiStyle::fluent::focus()), 2));
            p.drawRoundedRect(QRectF(rect()).adjusted(3, 2, -3, -2), 5, 5);
        }
    }

    void enterEvent(QEnterEvent *e) override { QWidget::enterEvent(e); update(); }
    void leaveEvent(QEvent *e) override { QWidget::leaveEvent(e); update(); }
    void focusInEvent(QFocusEvent *e) override { QWidget::focusInEvent(e); update(); }
    void focusOutEvent(QFocusEvent *e) override { QWidget::focusOutEvent(e); update(); }

private:
    bool m_root;
    bool m_hit = false;
};

class OutlineScroll : public QScrollArea
{
public:
    explicit OutlineScroll(QWidget *parent) : QScrollArea(parent)
    {
        setObjectName(QStringLiteral("appMenuScroll"));
        setWidgetResizable(true);
        setFrameShape(QFrame::NoFrame);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
        setFocusPolicy(Qt::NoFocus);
        viewport()->setAutoFillBackground(false);
    }

    QSize sizeHint() const override { return {0, 120}; }
};

struct OutlineRow {
    QString id;
    QString parentId;
    QString label;
    QString iconId;
    QString summary;
    bool group = false;
    int depth = 0;
    OutlineRowWidget *row = nullptr;
    QWidget *nameCell = nullptr;
    OutlineChevron *chev = nullptr;
    QLabel *icon = nullptr;
    QLabel *name = nullptr;
    QLabel *desc = nullptr;
    QWidget *fixedStatus = nullptr;
    PillToggle *toggle = nullptr;

    QWidget *primaryControl() const
    {
        if (toggle && toggle->isEnabled()) {
            return toggle;
        }
        if (chev && chev->isEnabled()) {
            return chev;
        }
        return row;
    }
};

struct OutlineAnchor {
    QWidget *row = nullptr;
    int offset = 0;
};

QString highlightedOutlineLabel(const QString &label, const QString &query)
{
    QString html;
    qsizetype start = 0;
    for (qsizetype match = label.indexOf(query, 0, Qt::CaseInsensitive); match >= 0;
         match = label.indexOf(query, start, Qt::CaseInsensitive)) {
        html += label.mid(start, match - start).toHtmlEscaped();
        html += QStringLiteral("<span style=\"background-color:%1;font-weight:600\">%2</span>")
                    .arg(QLatin1String(UiStyle::fluent::searchWord()),
                         label.mid(match, query.size()).toHtmlEscaped());
        start = match + query.size();
    }
    return html + label.mid(start).toHtmlEscaped();
}

struct OutlineState {
    QVector<OutlineRow> rows;
    QHash<QString, bool> expanded;
    QSet<QString> searchPath;
    QSet<QString> searchAncestors;
    QString query;
    QString priorFocusId;
    QPointer<QWidget> priorFocus;
    OutlineAnchor priorAnchor;
    QFrame *table = nullptr;
    QWidget *header = nullptr;
    OutlineScroll *scroll = nullptr;
    QLineEdit *find = nullptr;
    QLabel *count = nullptr;
    QLabel *empty = nullptr;
    QLabel *nameHead = nullptr;
    QAction *searchIcon = nullptr;
    QAction *clearSearch = nullptr;

    const OutlineRow *rowFor(const QWidget *widget) const
    {
        for (const OutlineRow &item : rows) {
            if (item.row == widget || (widget && item.row->isAncestorOf(widget))) {
                return &item;
            }
        }
        return nullptr;
    }

    bool isExpanded(const QString &id) const
    {
        return query.isEmpty() ? expanded.value(id) : searchAncestors.contains(id);
    }

    OutlineAnchor anchor() const
    {
        const int top = scroll->verticalScrollBar()->value();
        for (const OutlineRow &item : rows) {
            if (!item.row->isHidden() && item.row->y() + item.row->height() > top) {
                return {item.row, item.row->y() - top};
            }
        }
        return {};
    }

    void restoreAnchor(const OutlineAnchor &anchor) const
    {
        scroll->widget()->layout()->activate();
        if (anchor.row && !anchor.row->isHidden()) {
            scroll->verticalScrollBar()->setValue(anchor.row->y() - anchor.offset);
        }
    }

    void updateColumns(int tableWidth) const
    {
        const int nameWidth = (tableWidth - 2) * 48 / 100;
        nameHead->setFixedWidth(nameWidth - 9);
        for (const OutlineRow &item : rows) {
            item.nameCell->setFixedWidth(nameWidth - item.depth * kOutlineIndent);
        }
    }

    void refresh() const
    {
        const Config &config = Config::instance();
        // 顶部快捷区当前项（#88）：现读配置，只用于在大纲行说明里点出
        // 「这一项已在快捷区、开关也会同时摘掉快捷格」，不改变可见性语义。
        const QStringList quickIds =
            AppMenu::normalizeQuickActions(config.appMenuQuickActions());
        for (const OutlineRow &item : rows) {
            bool visible = query.isEmpty() || searchPath.contains(item.id);
            QString disabledBy;
            for (QString parent = item.parentId; !parent.isEmpty(); parent = AppMenu::parentOf(parent)) {
                visible = visible && isExpanded(parent);
                if (disabledBy.isEmpty() && !config.appMenuOwnVisible(parent)) {
                    disabledBy = AppMenu::label(parent);
                }
            }
            const bool inactive = !disabledBy.isEmpty();
            const bool groupOff = item.group && !config.appMenuOwnVisible(item.id);
            // 已在顶部快捷区的单命令：说明里补一句，避免用户以为「正文关掉了、
            // 菜单里也没有」，也提前告知关开关会同时摘掉快捷格。
            const bool inQuick = !item.group
                                 && AppMenu::isQuickCandidate(item.id)
                                 && AppMenu::bodyHiddenByQuick(quickIds, item.id);
            QString summary = item.summary;
            if (inQuick) {
                summary = summary.isEmpty()
                    ? SettingsDialog::tr("在顶部快捷区；关掉开关会同时摘掉快捷格。")
                    : summary + SettingsDialog::tr(" 另在顶部快捷区。");
            }
            item.desc->setText(groupOff ? SettingsDialog::tr("总开关已关闭，可展开查看子项。")
                                        : summary);
            const bool hit = !query.isEmpty() && item.label.contains(query, Qt::CaseInsensitive);
            item.row->setVisible(visible);
            item.row->setMatchHit(hit);
            item.name->setTextFormat(hit ? Qt::RichText : Qt::PlainText);
            item.name->setText(hit ? highlightedOutlineLabel(item.label, query) : item.label);
            item.name->setEnabled(!inactive);
            item.desc->setEnabled(!inactive);
            if (item.fixedStatus) {
                item.fixedStatus->setEnabled(!inactive);
                auto *lock = item.fixedStatus->findChild<QLabel *>(QStringLiteral("appMenuFixedLock"));
                lock->setPixmap(MenuIcons::pixmap(QStringLiteral("lock"),
                    inactive ? QColor(UiStyle::fluent::outlineDisabled())
                             : UiStyle::fluent::descColor(), 12));
            }

            const bool danger = item.id == QLatin1String("delete_file")
                                || item.id == QLatin1String("group_danger");
            const QColor iconColor = inactive ? QColor(UiStyle::fluent::outlineDisabled())
                                     : danger ? QColor(UiStyle::fluent::outlineDanger())
                                              : UiStyle::fluent::textColor();
            item.icon->setPixmap(MenuIcons::pixmap(item.iconId, iconColor, 16));
            const QString level = SettingsDialog::tr("第 %1 级").arg(item.depth + 1);
            const QString reason = inactive ? SettingsDialog::tr("「%1」已关闭").arg(disabledBy)
                                            : item.desc->text();
            item.row->setAccessibleDescription(reason.isEmpty() ? level : level + u'，' + reason);
            if (item.chev) {
                item.chev->setExpanded(isExpanded(item.id),
                    SettingsDialog::tr("%1，%2，展开或收起").arg(item.label, level), !query.isEmpty());
                item.chev->setEnabled(query.isEmpty());
            }
            if (item.toggle) {
                item.toggle->setEnabled(!inactive);
                item.toggle->setAccessibleDescription(item.row->accessibleDescription());
                item.toggle->setToolTip(inactive ? reason : QString());
            }
            item.row->setFocusPolicy(item.primaryControl() == item.row
                                         ? Qt::StrongFocus : Qt::ClickFocus);
        }
        const QMargins margins = table->layout()->contentsMargins();
        const int contentHeight = scroll->widget()->layout()->sizeHint().height();
        table->setMaximumHeight(header->height() + margins.top()
                                + contentHeight + margins.bottom());
    }
};

// ---------------------------------------------------------------------------
// 顶部快捷区槽位条（#88 2026-12-07）
// ---------------------------------------------------------------------------
// 一条「最多 5 格」的紧凑预览：每格 18px 线性图标 + 短标签，选中格描边，
// 悬停格浅底，空格时画一句空态说明（整行在真实菜单里会一起消失）。
// 只负责呈现与「选哪一格」，顺序 / 增删由页面上的「上移 / 下移 / 移除 / 添加」
// 驱动，写盘统一走 SettingsDialog::writeValues（与大纲开关同一条入口）。
class QuickSlotStrip : public QWidget
{
public:
    explicit QuickSlotStrip(QWidget *parent) : QWidget(parent)
    {
        setObjectName(QStringLiteral("appMenuQuickStrip"));
        setAttribute(Qt::WA_Hover);
        setFocusPolicy(Qt::StrongFocus);
        setFixedHeight(kSlotH);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    }

    QStringList ids;
    int selected = -1;                      // 当前选中格（-1 = 无）
    std::function<void(int)> onSelect;      // 点击 / ←→ 改选后回告页面

    void setIds(const QStringList &next, int keepSelected)
    {
        ids = next;
        selected = ids.isEmpty() ? -1 : qBound(0, keepSelected, int(ids.size()) - 1);
        setFixedWidth(sizeHint().width());
        update();
    }

    QSize sizeHint() const override
    {
        const int cells = qMax(1, int(ids.size()));
        return QSize(kSlotPad * 2 + cells * kSlotW + (cells - 1) * kSlotGap, kSlotH);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QFont f = UiStyle::font(11);
        p.setFont(f);
        const QFontMetrics fm(f);
        const QColor ink = UiStyle::fluent::textColor();
        const QColor desc = UiStyle::fluent::descColor();
        if (ids.isEmpty()) {
            p.setPen(QPen(desc));
            p.drawText(rect().adjusted(kSlotPad, 0, -kSlotPad, 0),
                       Qt::AlignLeft | Qt::AlignVCenter,
                       SettingsDialog::tr("尚未选择快捷项：这一行会整个隐藏。"));
            return;
        }
        for (int i = 0; i < ids.size(); ++i) {
            const QRect cell = cellRect(i);
            p.setPen(Qt::NoPen);
            if (i == m_hovered) {
                p.setBrush(UiStyle::fluent::hoverColor());
                p.drawRoundedRect(QRectF(cell), 6, 6);
            } else {
                p.setBrush(QColor(UiStyle::fluent::outlineAlt()));
                p.drawRoundedRect(QRectF(cell), 6, 6);
            }
            if (i == selected) {
                p.setBrush(Qt::NoBrush);
                p.setPen(QPen(QColor(UiStyle::fluent::focus()), 2));
                p.drawRoundedRect(QRectF(cell).adjusted(1, 1, -1, -1), 6, 6);
            }
            const AppMenu::QuickItem *quick = AppMenu::findQuickItem(ids.at(i));
            const QPixmap px = MenuIcons::pixmap(
                quick ? QLatin1String(quick->icon) : QStringLiteral("image"), ink, 18);
            p.drawPixmap(cell.left() + (cell.width() - 18) / 2, cell.top() + 6, px);
            p.setPen(QPen(ink));
            const QString text =
                fm.elidedText(AppMenu::quickLabel(ids.at(i)), Qt::ElideRight, cell.width() - 6);
            p.drawText(cell.adjusted(3, 0, -3, -4), Qt::AlignHCenter | Qt::AlignBottom, text);
        }
    }

    void mousePressEvent(QMouseEvent *e) override
    {
        if (e->button() != Qt::LeftButton) {
            QWidget::mousePressEvent(e);
            return;
        }
        const int idx = indexAt(e->position().toPoint());
        if (idx >= 0) {
            selected = idx;
            update();
            if (onSelect) {
                onSelect(idx);
            }
        }
    }

    void mouseMoveEvent(QMouseEvent *e) override
    {
        const int idx = indexAt(e->position().toPoint());
        if (idx != m_hovered) {
            m_hovered = idx;
            update();
        }
        QWidget::mouseMoveEvent(e);
    }

    void leaveEvent(QEvent *e) override
    {
        m_hovered = -1;
        update();
        QWidget::leaveEvent(e);
    }

    void keyPressEvent(QKeyEvent *e) override
    {
        if (ids.isEmpty()) {
            QWidget::keyPressEvent(e);
            return;
        }
        int next = selected;
        switch (e->key()) {
        case Qt::Key_Left:  next = qMax(0, selected - 1); break;
        case Qt::Key_Right: next = qMin(int(ids.size()) - 1, selected + 1); break;
        case Qt::Key_Home:  next = 0; break;
        case Qt::Key_End:   next = int(ids.size()) - 1; break;
        default: QWidget::keyPressEvent(e); return;
        }
        selected = next;
        update();
        if (onSelect) {
            onSelect(selected);
        }
        e->accept();
    }

    void focusInEvent(QFocusEvent *e) override
    {
        QWidget::focusInEvent(e);
        update();
    }

    void focusOutEvent(QFocusEvent *e) override
    {
        QWidget::focusOutEvent(e);
        update();
    }

private:
    QRect cellRect(int index) const
    {
        return QRect(kSlotPad + index * (kSlotW + kSlotGap),
                     (height() - kSlotCellH) / 2, kSlotW, kSlotCellH);
    }

    int indexAt(const QPoint &pos) const
    {
        for (int i = 0; i < ids.size(); ++i) {
            if (cellRect(i).contains(pos)) {
                return i;
            }
        }
        return -1;
    }

    static constexpr int kSlotW = 60;      // 单格宽（5 格 + 间距 ≈ 316）
    static constexpr int kSlotH = 48;
    static constexpr int kSlotCellH = 42;
    static constexpr int kSlotGap = 4;
    static constexpr int kSlotPad = 0;
    int m_hovered = -1;
};

} // namespace

void SettingsDialog::buildExtensionsPage(QWidget *page)
{
    // 扩展页（派单 2026-11-20）：首版只有「360° 全景查看器」一个可选组件。
    // 左侧组件名与用途，右侧状态 + 当前可用操作；组件状态只认文件事实
    // （与安装向导勾选安装共用），因此两条安装路径不会各说各话。
    QWidget *sec = beginSection(page, tr("可选组件"));
    SettingRowParts row = addSettingRow(
        sec, tr("360° 全景查看器"),
        tr("把等距柱状全景图渲染成可拖动的球形视图，独立进程运行；组件缺失时普通看图不受影响。"));
    m_extRow = row.row;

    // 状态与进度竖排成一列，动作按钮单独一列：整页控件列宽度按 sizeHint 统一，
    // 横排三个控件会把文字列压成窄条（实测 503px 控件列 vs 91px 文字列）。
    auto *statusBox = new QWidget(row.row);
    statusBox->setObjectName(QStringLiteral("extStatusBox"));
    // 进度条平时隐藏，但控件列宽是建页时按 sizeHint 定死的：这里留最小宽度，
    // 保证「安装中」进度条出现时不会把文字列再挤一次（布局不跳）。
    statusBox->setMinimumWidth(100);
    auto *sv = new QVBoxLayout(statusBox);
    sv->setContentsMargins(0, 0, 0, 0);
    sv->setSpacing(4);

    m_extStatus = new QLabel(statusBox);
    m_extStatus->setObjectName(QStringLiteral("rowTag"));
    m_extStatus->setWordWrap(false);
    m_extStatus->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    sv->addWidget(m_extStatus, 0, Qt::AlignRight);

    m_extProgress = new QProgressBar(statusBox);
    m_extProgress->setRange(0, 100);
    m_extProgress->setValue(0);
    m_extProgress->setTextVisible(false);
    m_extProgress->setFixedWidth(96);
    m_extProgress->setFixedHeight(6);
    m_extProgress->setAccessibleName(tr("组件下载进度"));
    sv->addWidget(m_extProgress, 0, Qt::AlignRight);

    row.controls->addWidget(statusBox, 0, Qt::AlignVCenter);

    m_extAction = addButton(row.row, tr("安装"));
    m_extAction->setAccessibleName(tr("360° 全景查看器：安装"));
    row.controls->addWidget(m_extAction, 0, Qt::AlignVCenter);
    connect(m_extAction, &QPushButton::clicked, this, &SettingsDialog::onExtensionsAction);

    addHint(sec, tr("首版范围为本地已拼好的 360°×180° 等距柱状 JPG："
                    "带完整 GPano 标记的图在主窗给出「360° 查看」入口，"
                    "2:1 宽图只在右键提供「尝试以 360° 查看」。"
                    "局部裁切、其它投影与相片拼接不在本版。"));

    // —— 第二张卡片：实况照片扩展（B1 / Issue #12）——
    // 与上一张同构：左侧名称与用途，右侧状态 + 进度竖排、动作按钮单列；
    // 两个组件的状态都只认文件事实，卡片之间互不影响（可以只装其中一个）。
    SettingRowParts liveRow = addSettingRow(
        sec, tr("实况照片扩展（Live / Motion Photo）"),
        tr("播放 iPhone/Android 实况照片里的动态片段，可逐帧选存 PNG/JPEG、无损导出原始视频；"
           "独立进程运行，缺失时主程序仍可查看实况静图并直接导出视频。"));
    m_liveExtRow = liveRow.row;

    auto *liveStatusBox = new QWidget(liveRow.row);
    liveStatusBox->setObjectName(QStringLiteral("extStatusBox"));
    liveStatusBox->setMinimumWidth(100);
    auto *lsv = new QVBoxLayout(liveStatusBox);
    lsv->setContentsMargins(0, 0, 0, 0);
    lsv->setSpacing(4);

    m_liveExtStatus = new QLabel(liveStatusBox);
    m_liveExtStatus->setObjectName(QStringLiteral("rowTag"));
    m_liveExtStatus->setWordWrap(false);
    m_liveExtStatus->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    lsv->addWidget(m_liveExtStatus, 0, Qt::AlignRight);

    m_liveExtProgress = new QProgressBar(liveStatusBox);
    m_liveExtProgress->setRange(0, 100);
    m_liveExtProgress->setValue(0);
    m_liveExtProgress->setTextVisible(false);
    m_liveExtProgress->setFixedWidth(96);
    m_liveExtProgress->setFixedHeight(6);
    m_liveExtProgress->setAccessibleName(tr("实况组件下载进度"));
    lsv->addWidget(m_liveExtProgress, 0, Qt::AlignRight);

    liveRow.controls->addWidget(liveStatusBox, 0, Qt::AlignVCenter);

    m_liveExtAction = addButton(liveRow.row, tr("安装"));
    m_liveExtAction->setAccessibleName(tr("实况照片扩展：安装"));
    liveRow.controls->addWidget(m_liveExtAction, 0, Qt::AlignVCenter);
    connect(m_liveExtAction, &QPushButton::clicked, this,
            &SettingsDialog::onLiveExtensionsAction);

    addHint(sec, tr("范围：Android Motion Photo（Google 新旧 XMP、Samsung 标记、同 stem 侧车）"
                    "与 Apple 实况图（.livp 压缩容器、HEIC/JPG + MOV 侧车）。"
                    "视频解码走系统 Media Foundation，不随包分发解码 DLL；"
                    "系统缺 HEVC 扩展时组件会提示改用「导出动态视频…」。"));
    addHint(sec, tr("首版默认静音：只做画面、逐帧选存与无损导出；"
                    "主程序即便不装本组件，也能在右键菜单直接导出原始动态视频。"));

    // —— 组件信息（安装位置 / 下载源，只读）——
    // 长路径与长地址放「说明行」而不是控件列：控件列整页同宽，塞长路径会把
    // 同页其它行的文字列一起挤窄。
    QWidget *info = beginSection(page, tr("组件信息"));
    addSettingRow(info, tr("全景组件位置"),
                  QDir::toNativeSeparators(PanoExt::Manager::exePath()));
    addSettingRow(info, tr("实况组件位置"),
                  QDir::toNativeSeparators(LivePhotoExt::Manager::exePath()));
    m_extWhereHint = addHint(info, QString());
    m_liveExtWhereHint = addHint(info, QString());

    QWidget *secSource = beginSection(page, tr("下载源"));
    addSettingRow(secSource, tr("全景组件包"),
                  [this]() {
                      const QString source = PanoExt::Manager::instance().sourceUrl();
                      return source.isEmpty() ? tr("未配置") : source;
                  }());
    addSettingRow(secSource, tr("实况组件包"),
                  [this]() {
                      const QString source = LivePhotoExt::Manager::instance().sourceUrl();
                      return source.isEmpty() ? tr("未配置") : source;
                  }());
    addHint(secSource,
            tr("受控下载入口：用户不需要访问代码托管站点。安装包自带组件时无需下载；"
               "未配置地址可运行安装包勾选该组件，或在 config.ini 写入 "
               "config/ext/pano_source（支持 http(s) 与本地 file:// 测试源）。"));
    addHint(secSource,
            tr("实况组件对应 config/ext/live_source（或环境变量 SOLEVIEW_LIVE_SOURCE），"
               "规则与全景组件一致。"));
    addHint(secSource,
            tr("下载包须带同址 .sha256 摘要，校验通过才落盘；取消、断网、摘要不符"
               "都保留原有可用状态。卸载只删组件自身文件，不碰主程序与设置。"));

    refreshExtensionsPage();
    refreshLiveExtensionRow();

    // 安装/取消/卸载/失败都从组件管理器广播，页面开着时即时刷新。
    auto &mgr = PanoExt::Manager::instance();
    connect(&mgr, &PanoExt::Manager::changed, this,
            [this]() { refreshExtensionsPage(); });
    connect(&mgr, &PanoExt::Manager::progressChanged, this,
            [this](int) { refreshExtensionsPage(); });

    auto &liveMgr = LivePhotoExt::Manager::instance();
    connect(&liveMgr, &LivePhotoExt::Manager::changed, this,
            [this]() { refreshLiveExtensionRow(); });
    connect(&liveMgr, &LivePhotoExt::Manager::progressChanged, this,
            [this](int) { refreshLiveExtensionRow(); });

    applyPageRhythm(page);
}

// ===========================================================================
// 关于页（派单 2026-11-22）
// ===========================================================================
// 原侧栏底部的「关于 SoleView」弹窗入口改成设置内的普通页面，层级沿用参考图：
// 页标题「关于」→ SoleView 产品信息卡片 → 链接卡片。卡片 / 行高 / 字号 / 令牌
// 全部复用 v2 母版，不另造样式；版本号取 QCoreApplication::applicationVersion()
// （CMakeLists.txt 的 project(VERSION) 单一来源），界面里不写版本字面量。
// 本页只有只读内容：不登记待保存项、不参与「恢复默认」、不会让页脚出现待保存提示。
void SettingsDialog::buildAboutPage(QWidget *page)
{
    const QString version = QCoreApplication::applicationVersion();
    // 只读值行：右侧右对齐的纯文字，和「Windows 集成」页的注册状态行同一形态。
    const auto addValueRow = [this](QWidget *section, const QString &label,
                                    const QString &value, const QString &tip,
                                    bool muted) {
        SettingRowParts parts = addSettingRow(section, label, QString());
        auto *lab = new QLabel(value, parts.row);
        lab->setObjectName(QStringLiteral("rowTag"));
        lab->setWordWrap(false);
        lab->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        lab->setStyleSheet(QStringLiteral("color:%1;font-size:%2px;")
                               .arg(QLatin1String(muted ? UiStyle::fluent::desc()
                                                        : UiStyle::fluent::text()))
                               .arg(muted ? 11 : 13));
        if (!tip.isEmpty()) {
            lab->setToolTip(tip);
            parts.row->setToolTip(tip);
        }
        parts.controls->addWidget(lab, 0, Qt::AlignVCenter);
    };

    // —— 产品信息 ——
    QWidget *secProduct = beginSection(page, tr("SoleView"));
    addValueRow(secProduct, tr("版本号"),
                version.isEmpty() ? tr("未知") : version,
                tr("当前程序版本，取自构建配置"), false);
    addValueRow(secProduct, tr("开源许可"), QStringLiteral("MIT"),
                tr("MIT 许可证，源码托管在 GitHub"), false);
    addHint(secProduct, tr("SoleView 是开源的 Windows 图片查看器：C++ 与 Qt 6 构建，"
                           "不收集使用数据，不含推广内容。"));

    // —— 链接：官网、GitHub 与 QQ 交流群 ——
    QWidget *secLinks = beginSection(page, tr("链接"));
    const QString linkQss = QStringLiteral(
        "QPushButton{background:transparent;border:0;padding:0 2px;font-size:13px;color:%1;}"
        "QPushButton:hover,QPushButton:pressed{background:transparent;border:0;"
        "padding:0 2px;color:%1;}"
        "QPushButton:focus{border:2px solid %2;border-radius:4px;padding:0;}")
        .arg(QLatin1String(UiStyle::fluent::link()),
             QLatin1String(UiStyle::fluent::focus()));

    const auto addLinkRow = [this, secLinks, &linkQss](
                                const QString &label,
                                const QString &text,
                                const QString &tip,
                                const QString &objName,
                                const QString &accName,
                                std::function<void(QPushButton *)> onClick) {
        SettingRowParts parts = addSettingRow(secLinks, label, QString());
        auto *link = new QPushButton(text, parts.row);
        link->setObjectName(objName);
        link->setCursor(Qt::PointingHandCursor);
        link->setAccessibleName(accName);
        link->setToolTip(tip);
        // 文字链的外观就地写令牌：窗口级 #linkBtn QSS 在懒构建页上命中不到
        // 文字色与底色（只压掉边框，实测 2026-11-22），会退化成灰字方框按钮。
        // 普通态左右各留 2px，焦点态把 2px 边框补到同一位置，环不压字也不抖。
        // 悬停/按下只有指针形状反馈：Qt QSS 不支持 text-decoration，
        // 不给链接另外造一套下划线几何，避免行高跳动。
        link->setFocusPolicy(Qt::TabFocus);   // 指针点击不抢焦点，环只随键盘来
        link->setStyleSheet(linkQss);
        parts.controls->addWidget(link, 0, Qt::AlignVCenter);
        connect(link, &QPushButton::clicked, this, [link, cb = std::move(onClick)]() {
            cb(link);
        });
        return link;
    };

    const auto openExternalUrl = [this](const QString &title, const QString &url) {
        // 外部网页：与语言页同一口径，只报告系统是否接受了打开请求，
        // 网络可达性不在应用内验证。
        if (!QDesktopServices::openUrl(QUrl(url))) {
            QMessageBox::warning(this, title,
                                 tr("无法打开浏览器。请手动访问：\n%1").arg(url));
        }
    };

    const QString websiteUrl = QStringLiteral("https://xdst2.github.io/soleview/");
    addLinkRow(tr("官网"), websiteUrl, websiteUrl,
               QStringLiteral("websiteLinkBtn"), tr("打开 SoleView 官网"),
               [openExternalUrl, this, websiteUrl](QPushButton *) {
                   openExternalUrl(tr("官网"), websiteUrl);
               });

    const QString repoUrl = QStringLiteral("https://github.com/xdsT2/soleview");
    addLinkRow(tr("GitHub"), repoUrl, repoUrl,
               QStringLiteral("linkBtn"), tr("打开 SoleView GitHub 仓库"),
               [openExternalUrl, this, repoUrl](QPushButton *) {
                   openExternalUrl(tr("GitHub"), repoUrl);
               });

    const QString qqGroup = QStringLiteral("1134122173");
    auto qqCopyGen = std::make_shared<quint64>(0);
    addLinkRow(tr("QQ 交流群"), qqGroup, tr("点击复制 QQ 群号：%1").arg(qqGroup),
               QStringLiteral("qqGroupBtn"), tr("复制 SoleView QQ 交流群号"),
               [qqGroup, qqCopyGen](QPushButton *btn) {
                   if (QClipboard *cb = QApplication::clipboard()) {
                       cb->setText(qqGroup);
                   }
                   const quint64 gen = ++(*qqCopyGen);
                   btn->setText(tr("%1（已复制）").arg(qqGroup));
                   QPointer<QPushButton> safeBtn(btn);
                   QTimer::singleShot(2000, btn, [safeBtn, qqGroup, qqCopyGen, gen]() {
                       if (safeBtn && *qqCopyGen == gen) {
                           safeBtn->setText(qqGroup);
                       }
                   });
               });

    addHint(secLinks, tr("官网与 GitHub 在默认浏览器中打开；点击 QQ 交流群号可复制到剪贴板。"));

    applyPageRhythm(page);
}

void SettingsDialog::refreshExtensionsPage()
{
    if (!m_extStatus || !m_extAction || !m_extProgress) {
        return;   // 页面还没建（懒构建）
    }
    const PanoExt::Status st = PanoExt::Manager::instance().status();
    QString stateText;
    const char *color = UiStyle::fluent::desc();
    QString actionText = tr("安装");
    bool actionEnabled = true;

    switch (st.state) {
    case PanoExt::State::Installing:
        // 还没收到第一段数据（percent=0）时说的是「连接中」，不是「安装中 0%」——
        // 后者看着像卡住了。
        stateText = st.percent > 0 ? tr("安装中 %1%").arg(st.percent)
                                   : tr("正在连接下载源");
        actionText = tr("取消");
        color = UiStyle::fluent::statusWarn();
        m_extProgress->setVisible(true);
        m_extProgress->setValue(st.percent);
        break;
    case PanoExt::State::Installed:
        stateText = st.compatible ? tr("已安装 %1").arg(st.version)
                                  : tr("已安装 %1（版本不兼容）").arg(st.version);
        actionText = tr("卸载");
        color = st.compatible ? UiStyle::fluent::statusOk() : UiStyle::fluent::statusWarn();
        m_extProgress->setVisible(false);
        break;
    case PanoExt::State::Failed:
        stateText = tr("安装失败");
        actionText = tr("重试");
        color = UiStyle::Danger;
        actionEnabled = true;
        m_extProgress->setVisible(false);
        break;
    case PanoExt::State::NotInstalled:
    default:
        stateText = tr("未安装");
        actionText = tr("安装");
        color = UiStyle::fluent::desc();
        m_extProgress->setVisible(false);
        break;
    }

    if (!m_extProgress->isVisible() && st.state == PanoExt::State::Installing)
        m_extProgress->setVisible(true);   // 兜底：安装中必须看得到进度

    m_extStatus->setText(stateText);
    m_extStatus->setStyleSheet(
        QStringLiteral("color:%1;font-size:11px;").arg(QLatin1String(color)));
    m_extStatus->setToolTip(st.state == PanoExt::State::Failed ? st.error : stateText);
    m_extAction->setText(actionText);
    m_extAction->setEnabled(actionEnabled);
    m_extLastStatusText = stateText;

    if (m_extWhereHint) {
        const QString dir = QCoreApplication::applicationDirPath();
        QString text;
        if (st.state == PanoExt::State::Failed)
            text = tr("上次操作没有完成：%1").arg(st.error);
        else if (st.state == PanoExt::State::Installed)
            text = tr("组件文件位于 %1，与安装向导勾选安装共用同一份状态；"
                      "主程序升级保留已安装的兼容组件，不会替未安装的用户安装。")
                       .arg(QDir::toNativeSeparators(dir));
        else if (st.state == PanoExt::State::Installing)
            text = tr("正在获取组件包：校验通过后才写入 %1。")
                       .arg(QDir::toNativeSeparators(dir));
        else
            text = tr("尚未安装。安装向导与这里使用同一组件版本；"
                      "安装目录需可写（%1）。")
                       .arg(QDir::toNativeSeparators(dir));
        m_extWhereHint->setText(text);
    }
}

// 实况卡片刷新：与全景卡片同一套状态语义（只认文件事实），但文案与操作各自独立。
void SettingsDialog::refreshLiveExtensionRow()
{
    if (!m_liveExtStatus || !m_liveExtAction || !m_liveExtProgress) {
        return;   // 页面还没建（懒构建）
    }
    const LivePhotoExt::Status st = LivePhotoExt::Manager::instance().status();
    QString stateText;
    const char *color = UiStyle::fluent::desc();
    QString actionText = tr("安装");

    switch (st.state) {
    case LivePhotoExt::State::Installing:
        stateText = st.percent > 0 ? tr("安装中 %1%").arg(st.percent)
                                   : tr("正在连接下载源");
        actionText = tr("取消");
        color = UiStyle::fluent::statusWarn();
        m_liveExtProgress->setVisible(true);
        m_liveExtProgress->setValue(st.percent);
        break;
    case LivePhotoExt::State::Installed:
        stateText = st.compatible ? tr("已安装 %1").arg(st.version)
                                  : tr("已安装 %1（版本不兼容）").arg(st.version);
        actionText = tr("卸载");
        color = st.compatible ? UiStyle::fluent::statusOk() : UiStyle::fluent::statusWarn();
        m_liveExtProgress->setVisible(false);
        break;
    case LivePhotoExt::State::Failed:
        stateText = tr("安装失败");
        actionText = tr("重试");
        color = UiStyle::Danger;
        m_liveExtProgress->setVisible(false);
        break;
    case LivePhotoExt::State::NotInstalled:
    default:
        stateText = tr("未安装");
        actionText = tr("安装");
        color = UiStyle::fluent::desc();
        m_liveExtProgress->setVisible(false);
        break;
    }
    if (!m_liveExtProgress->isVisible() && st.state == LivePhotoExt::State::Installing)
        m_liveExtProgress->setVisible(true);

    m_liveExtStatus->setText(stateText);
    m_liveExtStatus->setStyleSheet(
        QStringLiteral("color:%1;font-size:11px;").arg(QLatin1String(color)));
    m_liveExtStatus->setToolTip(st.state == LivePhotoExt::State::Failed ? st.error : stateText);
    m_liveExtAction->setText(actionText);
    m_liveExtAction->setEnabled(true);
    m_liveExtLastStatusText = stateText;

    if (m_liveExtWhereHint) {
        const QString dir = QCoreApplication::applicationDirPath();
        QString text;
        if (st.state == LivePhotoExt::State::Failed)
            text = tr("上次操作没有完成：%1").arg(st.error);
        else if (st.state == LivePhotoExt::State::Installed)
            text = tr("已装好，播放与逐帧选存都走这个独立进程；升级主程序不会动它。");
        else if (st.state == LivePhotoExt::State::Installing)
            text = tr("正在获取组件包：校验通过后才写入 %1。")
                       .arg(QDir::toNativeSeparators(dir));
        else
            text = tr("尚未安装。不装也能查看实况静图、在右键直接导出动态视频；"
                      "需要播放与逐帧选存时再装（安装目录需可写：%1）。")
                       .arg(QDir::toNativeSeparators(dir));
        m_liveExtWhereHint->setText(text);
    }
}

void SettingsDialog::onLiveExtensionsAction()
{
    auto &mgr = LivePhotoExt::Manager::instance();
    const LivePhotoExt::Status st = mgr.status();
    switch (st.state) {
    case LivePhotoExt::State::Installing:
        mgr.cancelInstall();
        return;
    case LivePhotoExt::State::Installed: {
        QString error;
        if (!mgr.uninstall(&error))
            showSettingsToast(error, false);
        else
            showSettingsToast(tr("已卸载实况照片扩展"), true);
        return;
    }
    case LivePhotoExt::State::Failed:
    case LivePhotoExt::State::NotInstalled:
    default:
        mgr.startInstall();
        refreshLiveExtensionRow();
        return;
    }
}

void SettingsDialog::onExtensionsAction()
{    auto &mgr = PanoExt::Manager::instance();
    const PanoExt::Status st = mgr.status();
    switch (st.state) {
    case PanoExt::State::Installing:
        mgr.cancelInstall();
        return;
    case PanoExt::State::Installed: {
        QString error;
        if (!mgr.uninstall(&error))
            showSettingsToast(error, false);
        else
            showSettingsToast(tr("已卸载 360° 全景查看器"), true);
        return;
    }
    case PanoExt::State::Failed:
    case PanoExt::State::NotInstalled:
    default:
        mgr.startInstall();
        refreshExtensionsPage();
        return;
    }
}

void SettingsDialog::focusExtensionsPage()
{
    // 扩展页下标在构造期登记：2026-11-22 起「关于」排在它后面，不能再用末页。
    const int idx = m_extPageIndex;
    if (idx < 0 || idx >= m_pages.size())
        return;
    selectPage(idx);
    // 两张卡片：全景在上、实况在下。谁没装就把视口与焦点落在谁那一行，
    // 否则用户从实况入口跳过来会停在不相干的全景卡片上。
    const bool panoMissing =
        PanoExt::Manager::instance().status().state == PanoExt::State::NotInstalled;
    const bool liveMissing =
        LivePhotoExt::Manager::instance().status().state == LivePhotoExt::State::NotInstalled;
    QWidget *focusRow = (panoMissing || !liveMissing) ? m_extRow : m_liveExtRow;
    QPushButton *focusAction = (panoMissing || !liveMissing) ? m_extAction : m_liveExtAction;
    if (!focusRow) {
        focusRow = m_extRow;
        focusAction = m_extAction;
    }
    if (focusRow) {
        focusRow->setFocusPolicy(Qt::StrongFocus);
        if (auto *scroll = qobject_cast<QScrollArea *>(m_pages.at(idx)->parentWidget()))
            scroll->ensureWidgetVisible(focusRow, 0, 24);
        focusRow->setFocus(Qt::OtherFocusReason);
    }
    if (focusAction)
        focusAction->setFocus(Qt::OtherFocusReason);
    if (panoMissing)
        showSettingsToast(tr("360° 全景查看器尚未安装：点右侧「安装」后即可用原图打开"), false);
    else if (liveMissing)
        showSettingsToast(tr("实况照片扩展尚未安装：点右侧「安装」后即可播放与逐帧选存"), false);
}

void SettingsDialog::buildAppMenuSections(QWidget *page)
{
    m_appMenuPage = page;
    m_appMenuPageIndex = m_pages.indexOf(page);
    auto *pageLay = qobject_cast<QVBoxLayout *>(page->layout());
    const auto st = std::make_shared<OutlineState>();
    QSettings &settings = Config::instance().settings();

    // ===================== 顶部快捷区自定义（#88 升级版 2026-12-07）=====================
    // 位置：大纲与预览之上的一整条，用户不用在长长的可见性列表里翻找快捷设置。
    // 组成：一条「最多 5 格」的槽位条（选中一格）+ 上移 / 下移 / 移除 + 候选下拉「添加」。
    // 数据：唯一真源 config/appmenu/quick_actions（AppMenu::normalizeQuickActions 归一化，
    //       Config 读写）。每次改动都即时写盘（与大纲开关共用 writeValues 入口，
    //       「保存设置 / 取消」对两者一致：都是即时生效项），随后刷新槽位条、大纲
    //       说明与右侧预览；「恢复默认菜单」会把整组复位回出厂五项。
    auto *quickSec = new QWidget(page);
    quickSec->setObjectName(QStringLiteral("pageSection"));
    auto *quickSecLay = new QVBoxLayout(quickSec);
    quickSecLay->setContentsMargins(0, 0, 0, 14);
    quickSecLay->setSpacing(0);

    auto *quickTitle = new QLabel(tr("顶部快捷区（最多 %1 项）").arg(AppMenu::kMaxQuickActions),
                                  quickSec);
    quickTitle->setObjectName(QStringLiteral("sectionTitle"));
    quickTitle->setContentsMargins(kRowPadX, 0, 0, 0);
    quickSecLay->addWidget(quickTitle);
    quickSecLay->addSpacing(6);

    auto *quickCard = new QFrame(quickSec);
    quickCard->setObjectName(QStringLiteral("setGroup"));
    auto *quickCardLay = new QVBoxLayout(quickCard);
    quickCardLay->setContentsMargins(0, 0, 0, 0);
    quickCardLay->setSpacing(0);
    quickSecLay->addWidget(quickCard);

    auto *slotRow = new QWidget(quickCard);
    auto *slotLay = new QHBoxLayout(slotRow);
    slotLay->setContentsMargins(kGenRowPadX, 12, kGenRowPadX, 8);
    slotLay->setSpacing(8);
    auto *strip = new QuickSlotStrip(slotRow);
    strip->setAccessibleName(tr("顶部快捷区"));
    slotLay->addWidget(strip, 0, Qt::AlignVCenter);

    auto *countLab = new QLabel(slotRow);
    countLab->setObjectName(QStringLiteral("setNote"));
    slotLay->addWidget(countLab, 0, Qt::AlignVCenter);
    slotLay->addStretch(1);

    auto *upBtn = new QPushButton(tr("上移"), slotRow);
    auto *downBtn = new QPushButton(tr("下移"), slotRow);
    auto *removeBtn = new QPushButton(tr("移除"), slotRow);
    for (QPushButton *b : {upBtn, downBtn, removeBtn}) {
        b->setObjectName(QStringLiteral("genNeutral"));
        b->setFixedHeight(kGenCtrlH);
        b->setCursor(Qt::PointingHandCursor);
        slotLay->addWidget(b, 0, Qt::AlignVCenter);
    }
    upBtn->setAccessibleName(tr("快捷区：上移选中项"));
    downBtn->setAccessibleName(tr("快捷区：下移选中项"));
    removeBtn->setAccessibleName(tr("快捷区：移除选中项"));
    upBtn->setToolTip(tr("把选中的快捷项往前挪一格"));
    downBtn->setToolTip(tr("把选中的快捷项往后挪一格"));
    removeBtn->setToolTip(tr("从快捷区移出；该命令回到正文原位。"));
    quickCardLay->addWidget(slotRow);

    auto *addRow = new QWidget(quickCard);
    auto *addLay = new QHBoxLayout(addRow);
    addLay->setContentsMargins(kGenRowPadX, 0, kGenRowPadX, 10);
    addLay->setSpacing(8);
    auto *addLab = new QLabel(tr("从候选添加"), addRow);
    addLay->addWidget(addLab, 0, Qt::AlignVCenter);
    auto *addCombo = makePopupCombo(addRow);
    addCombo->setObjectName(QStringLiteral("appMenuQuickAdd"));
    addCombo->setMinimumWidth(132);
    addCombo->setCursor(Qt::PointingHandCursor);
    addCombo->setAccessibleName(tr("快捷区候选命令"));
    addLay->addWidget(addCombo, 0, Qt::AlignVCenter);
    auto *addBtn = new QPushButton(tr("添加"), addRow);
    addBtn->setObjectName(QStringLiteral("genNeutral"));
    addBtn->setFixedHeight(kGenCtrlH);
    addBtn->setCursor(Qt::PointingHandCursor);
    addBtn->setAccessibleName(tr("快捷区：添加候选命令"));
    addLay->addWidget(addBtn, 0, Qt::AlignVCenter);
    auto *fullLab = new QLabel(tr("已满 %1 项，需先移除一项").arg(AppMenu::kMaxQuickActions),
                               addRow);
    fullLab->setObjectName(QStringLiteral("setNote"));
    addLay->addWidget(fullLab, 0, Qt::AlignVCenter);
    addLay->addStretch(1);
    quickCardLay->addWidget(addRow);

    auto *quickHint = new QLabel(
        tr("进入顶部快捷区的项会自动从正文隐藏，避免重复；移出后回到正文原位。"),
        quickCard);
    quickHint->setObjectName(QStringLiteral("setNote"));
    quickHint->setWordWrap(true);
    quickHint->setContentsMargins(kGenRowPadX, 0, kGenRowPadX, 10);
    quickCardLay->addWidget(quickHint);
    pageLay->insertWidget(0, quickSec);

    // 槽位条 → 页面：刷新显示态与三个按钮 / 候选下拉的可用性。
    std::function<void(int)> refreshQuick;
    refreshQuick = [=](int keepSelected) {
        const QStringList ids = Config::instance().appMenuQuickActions();
        strip->setIds(ids, keepSelected);
        countLab->setText(tr("%1 / %2").arg(ids.size()).arg(AppMenu::kMaxQuickActions));

        // 候选池只列「还没进快捷区」的命令，顺序沿用目录顺序（稳定、好找）。
        const QString prev = addCombo->currentData().toString();
        addCombo->clear();
        for (const AppMenu::QuickItem &item : AppMenu::kQuickCandidates) {
            const QString id = QLatin1String(item.id);
            if (ids.contains(id)) {
                continue;
            }
            addCombo->addItem(AppMenu::quickLabel(id), id);
        }
        const int prevIndex = addCombo->findData(prev);
        if (prevIndex >= 0) {
            addCombo->setCurrentIndex(prevIndex);
        }

        const int selected = strip->selected;
        const bool full = ids.size() >= AppMenu::kMaxQuickActions;
        const bool canAdd = !full && addCombo->count() > 0;
        addCombo->setEnabled(canAdd);
        addBtn->setEnabled(canAdd);
        fullLab->setVisible(full || addCombo->count() == 0);
        if (full || addCombo->count() == 0) {
            fullLab->setText(full
                                 ? tr("已满 %1 项，需先移除一项").arg(AppMenu::kMaxQuickActions)
                                 : tr("候选已全部进入快捷区"));
        }
        upBtn->setEnabled(selected > 0);
        downBtn->setEnabled(selected >= 0 && selected + 1 < ids.size());
        removeBtn->setEnabled(selected >= 0);
        countLab->setToolTip(full ? tr("已满 %1 项：先移除一项，或把多余项挪回正文。")
                                        .arg(AppMenu::kMaxQuickActions)
                                 : QString());
    };

    // 统一提交：归一化 → 写盘（失败弹一次）→ 刷新槽位条与预览。
    auto commitQuick = [=](const QStringList &want, int keepSelected) {
        const QStringList normalized = AppMenu::normalizeQuickActions(want);
        QString error;
        if (!writeValues({{QStringLiteral("appmenu/quick_actions"),
                           normalized.join(QLatin1Char(','))}}, false, &error)) {
            QMessageBox::warning(this, tr("查看器右键菜单"), error);
        }
        refreshQuick(keepSelected);
        refreshAppMenuPreview(false);
        if (st->table) {
            st->refresh();   // 大纲行的「在顶部快捷区」说明随内容变化
        }
    };

    strip->onSelect = [refreshQuick](int index) { refreshQuick(index); };

    connect(upBtn, &QPushButton::clicked, this, [=]() {
        const int at = strip->selected;
        QStringList ids = Config::instance().appMenuQuickActions();
        if (at <= 0 || at >= ids.size()) {
            return;
        }
        ids.move(at, at - 1);
        commitQuick(ids, at - 1);
    });
    connect(downBtn, &QPushButton::clicked, this, [=]() {
        const int at = strip->selected;
        QStringList ids = Config::instance().appMenuQuickActions();
        if (at < 0 || at + 1 >= ids.size()) {
            return;
        }
        ids.move(at, at + 1);
        commitQuick(ids, at + 1);
    });
    connect(removeBtn, &QPushButton::clicked, this, [=]() {
        const int at = strip->selected;
        QStringList ids = Config::instance().appMenuQuickActions();
        if (at < 0 || at >= ids.size()) {
            return;
        }
        ids.removeAt(at);
        commitQuick(ids, qMin(at, int(ids.size()) - 1));
    });
    connect(addBtn, &QPushButton::clicked, this, [=]() {
        const QString id = addCombo->currentData().toString();
        QStringList ids = Config::instance().appMenuQuickActions();
        if (id.isEmpty() || ids.size() >= AppMenu::kMaxQuickActions) {
            return;
        }
        ids.append(id);
        commitQuick(ids, int(ids.size()) - 1);
    });
    refreshQuick(-1);
    // ===================== 顶部快捷区自定义（结束） =====================


    // 2026-11-17 注释精简：分组只数个数、父组只罗列子项、叶子只换说法的一律不写说明；
    // 常驻说明只留三类——父组关闭后的影响、固定项不能关的原因、随某总开关显隐的依赖。
    auto descFor = [this](const QString &id, AppMenu::Kind kind) -> QString {
        if (kind == AppMenu::Section || kind == AppMenu::Group)
            return {};
        if (kind == AppMenu::Fixed)
            return tr("固定项不提供开关；关闭所属分组时一并隐藏。");
        if (id == QLatin1String("copy_clipboard")) {
            return tr("同时遵循已有的剪贴板入口设置。");
        }
        if (id == QLatin1String("parent_nav")) {
            return tr("关闭后仍可展开查看命令。");
        }
        if (id == QLatin1String("delete_file")) {
            return tr("随「危险操作」总开关显示。");
        }
        if (id == QLatin1String("copy_folder")) {
            return tr("执行参数，随「复制更多」显隐。");
        }
        if (id == QLatin1String("open_editor")) {
            return tr("执行参数，随「打开方式」显隐。");
        }
        return {};
    };

    auto *reset = new QPushButton(tr("恢复默认菜单"), m_pageActionHost);
    reset->setObjectName(QStringLiteral("btnResetAppMenu"));
    reset->setFixedHeight(32);
    reset->setMinimumWidth(118);
    m_pageActionHost->layout()->addWidget(reset);

    auto *findHost = new QWidget(page);
    auto *findLay = new QHBoxLayout(findHost);
    findLay->setContentsMargins(0, 0, 0, 14);
    findLay->setSpacing(16);
    st->find = new QLineEdit(findHost);
    st->find->setObjectName(QStringLiteral("appMenuFind"));
    st->find->setPlaceholderText(tr("查找菜单项…"));
    st->find->setFixedSize(242, 32);
    st->find->setAccessibleName(tr("查找菜单项"));
    st->searchIcon = st->find->addAction(QIcon(), QLineEdit::LeadingPosition);
    connect(st->searchIcon, &QAction::triggered, st->find,
            [find = st->find]() { find->setFocus(Qt::MouseFocusReason); });
    st->clearSearch = st->find->addAction(QIcon(), QLineEdit::TrailingPosition);
    st->clearSearch->setObjectName(QStringLiteral("appMenuClearSearch"));
    st->clearSearch->setText(tr("清除查找"));
    st->clearSearch->setVisible(false);
    connect(st->clearSearch, &QAction::triggered, st->find, &QLineEdit::clear);
    st->count = new QLabel(findHost);
    st->count->setObjectName(QStringLiteral("appMenuMatch"));
    findLay->addWidget(st->find);
    findLay->addWidget(st->count);
    findLay->addStretch();

    // 常驻一级预览列（实装派单 2026-11-16）：大纲表与一级预览左右并排。
    // 1440 时大纲宽由表悬停分配、预览固定 256；1068 收窄时仍保留 256；
    // 900 最小窗按「限制可用空间」压缩预览宽度（见 refreshPreviewGeometry）。
    auto *bodySplit = new QWidget(page);
    auto *bodySplitLay = new QHBoxLayout(bodySplit);
    bodySplitLay->setContentsMargins(0, 0, 0, 0);
    bodySplitLay->setSpacing(24);

    auto *leftCol = new QWidget(bodySplit);
    auto *leftLay = new QVBoxLayout(leftCol);
    leftLay->setContentsMargins(0, 0, 0, 0);
    leftLay->setSpacing(0);
    leftLay->addWidget(findHost);
    bodySplitLay->addWidget(leftCol, 1);

    auto *table = new QFrame(leftCol);
    table->setObjectName(QStringLiteral("appMenuSurface"));
    st->table = table;
    auto *tableLay = new QVBoxLayout(table);
    tableLay->setContentsMargins(1, 1, 1, 1);
    tableLay->setSpacing(0);
    leftLay->addWidget(table, 1);
    leftLay->addStretch();

    auto *head = new QWidget(table);
    head->setObjectName(QStringLiteral("appMenuColumnHeader"));
    st->header = head;
    head->setFixedHeight(31);
    tableLay->addWidget(head);
    auto *headLay = new QHBoxLayout(head);
    headLay->setContentsMargins(13, 0, kOutlineRight + kOutlineScrollWidth, 1);
    headLay->setSpacing(kOutlineGap);
    st->nameHead = new QLabel(tr("菜单项"), head);
    headLay->addWidget(st->nameHead);
    headLay->addWidget(new QLabel(tr("说明 / 状态"), head), 1);
    auto *visibility = new QLabel(tr("可见性"), head);
    const int controlsWidth = qMax(72, visibility->sizeHint().width());
    visibility->setFixedWidth(controlsWidth);
    visibility->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    headLay->addWidget(visibility);

    st->scroll = new OutlineScroll(table);
    m_appMenuOutline = st->scroll;
    auto *body = new QWidget;
    auto *bodyLay = new QVBoxLayout(body);
    bodyLay->setContentsMargins(0, 0, 0, 0);
    bodyLay->setSpacing(0);
    st->scroll->setWidget(body);
    tableLay->addWidget(st->scroll, 1);

    // —— 右侧常驻一级预览列 ——
    auto *previewHost = new QWidget(bodySplit);
    auto *previewHostLay = new QVBoxLayout(previewHost);
    previewHostLay->setContentsMargins(0, 0, 0, 0);
    previewHostLay->setSpacing(6);
    {
        // 右列头（规格 §3.1 / 图 01）：标题 + 一句用法 + 菜单小标题
        auto *title = new QLabel(tr("实时预览"), previewHost);
        title->setObjectName(QStringLiteral("appMenuPreviewTitle"));
        previewHostLay->addWidget(title);
        auto *hint = new QLabel(tr("点击菜单项可定位设置。"), previewHost);
        hint->setObjectName(QStringLiteral("appMenuPreviewHint"));
        hint->setWordWrap(true);
        previewHostLay->addWidget(hint);
        // 小标题在短窗口隐藏（900/1068 的高度不足以同时容纳 15 行菜单）
        auto *captionHost = new QWidget(previewHost);
        captionHost->setObjectName(QStringLiteral("appMenuPreviewCaption"));
        auto *captionLay = new QVBoxLayout(captionHost);
        captionLay->setContentsMargins(0, 0, 0, 0);
        captionLay->setSpacing(0);
        captionLay->addSpacing(10);
        auto *caption = new QLabel(tr("查看器右键菜单"), captionHost);
        caption->setObjectName(QStringLiteral("appMenuPreviewHint"));
        captionLay->addWidget(caption);
        previewHostLay->addWidget(captionHost);
    }
    m_appMenuPreview = new AppMenuPreview(previewHost);
    m_appMenuPreview->setObjectName(QStringLiteral("appMenuPreview"));
    // 短窗口（900×660）时预览自身滚动，菜单行高与命中区不变
    auto *previewScroll = new QScrollArea(previewHost);
    previewScroll->setObjectName(QStringLiteral("appMenuPreviewScroll"));
    previewScroll->setFrameShape(QFrame::NoFrame);
    previewScroll->setWidgetResizable(true);
    previewScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    previewScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    previewScroll->viewport()->setAutoFillBackground(false);
    previewScroll->setStyleSheet(
        QStringLiteral("QScrollArea#appMenuPreviewScroll{background:transparent;border:0;}"));
    previewScroll->setWidget(m_appMenuPreview);
    previewHostLay->addWidget(previewScroll, 1);
    bodySplitLay->addWidget(previewHost);

    pageLay->addWidget(bodySplit, 1);

    auto addRows = [&](auto &&walk, const QString &parentId, int depth) -> void {
        for (const AppMenu::Node *node : AppMenu::childrenOf(parentId)) {
            OutlineRow item;
            item.id = QLatin1String(node->id);
            item.parentId = parentId;
            item.label = AppMenu::label(item.id);
            item.iconId = QLatin1String(node->icon);
            item.depth = depth;
            item.group = node->kind == AppMenu::Section || node->kind == AppMenu::Group;
            item.summary = descFor(item.id, node->kind);
            item.row = new OutlineRowWidget(depth == 0, body);
            item.row->setObjectName(QStringLiteral("appMenuRow"));
            item.row->setProperty("appMenuId", item.id);
            item.row->setAccessibleName(item.label);
            auto *layout = new QHBoxLayout(item.row);
            layout->setContentsMargins(kOutlineLeft + depth * kOutlineIndent, 2, kOutlineRight, 2);
            layout->setSpacing(kOutlineGap);

            item.nameCell = new QWidget(item.row);
            auto *nameLay = new QHBoxLayout(item.nameCell);
            nameLay->setContentsMargins(0, 0, 0, 0);
            nameLay->setSpacing(4);
            if (AppMenu::childrenOf(item.id).isEmpty()) {
                nameLay->addSpacing(kOutlineChevronSize);
            } else {
                item.chev = new OutlineChevron(item.nameCell);
                nameLay->addWidget(item.chev);
                st->expanded.insert(item.id, settings.value(
                    QStringLiteral("ui/appmenu_expanded/") + item.id, depth == 0).toBool());
                connect(item.chev, &QAbstractButton::clicked, this, [st, id = item.id]() {
                    if (!st->query.isEmpty()) {
                        return;
                    }
                    const bool expanded = !st->isExpanded(id);
                    st->expanded.insert(id, expanded);
                    QSettings &settings = Config::instance().settings();
                    settings.setValue(QStringLiteral("ui/appmenu_expanded/") + id, expanded);
                    settings.sync();
                    st->refresh();
                });
            }
            item.icon = new QLabel(item.nameCell);
            item.icon->setFixedSize(16, 16);
            nameLay->addWidget(item.icon);
            item.name = new QLabel(item.label, item.nameCell);
            item.name->setObjectName(depth == 0 || node->kind == AppMenu::Group
                                         ? QStringLiteral("appMenuBranchName")
                                         : QStringLiteral("appMenuName"));
            item.name->setWordWrap(true);
            nameLay->addWidget(item.name, 1);
            layout->addWidget(item.nameCell);

            item.desc = new QLabel(item.summary, item.row);
            item.desc->setObjectName(QStringLiteral("appMenuDescription"));
            item.desc->setWordWrap(true);
            layout->addWidget(item.desc, 1);

            // Reserve the same column on every row, including fixed commands.
            auto *control = new QWidget(item.row);
            auto *controlLay = new QVBoxLayout(control);
            controlLay->setContentsMargins(0, 0, 0, 0);
            layout->addWidget(control, 0, Qt::AlignVCenter);
            if (AppMenu::ownsSwitch(*node)) {
                item.toggle = new PillToggle(control);
                item.toggle->setFluent(true);
                item.toggle->setLargeTrack(true);
                item.toggle->setProperty("appMenuId", item.id);
                item.toggle->setAccessibleName(tr("%1，可见性").arg(item.label));
                item.toggle->setChecked(Config::instance().appMenuOwnVisible(item.id));
                controlLay->addWidget(item.toggle, 0, Qt::AlignRight);
                connect(item.toggle, &PillToggle::toggled, this,
                        [this, st, id = item.id, toggle = item.toggle](bool on) {
                    QString error;
                    if (!writeValues({{QStringLiteral("appmenu/") + id, on}}, false, &error)) {
                        const QSignalBlocker blocker(toggle);
                        toggle->setChecked(Config::instance().appMenuOwnVisible(id));
                        QMessageBox::warning(this, tr("查看器右键菜单"), error);
                    }
                    st->refresh();
                    refreshAppMenuPreview(false);
                });
            } else if (item.id == QLatin1String("settings")) {
                auto *status = new QWidget(control);
                auto *statusLay = new QHBoxLayout(status);
                statusLay->setContentsMargins(0, 0, 0, 0);
                statusLay->setSpacing(4);
                auto *lock = new QLabel(status);
                lock->setObjectName(QStringLiteral("appMenuFixedLock"));
                lock->setFixedSize(12, 12);
                statusLay->addWidget(lock);
                auto *label = new QLabel(tr("随组显示"), status);
                label->setObjectName(QStringLiteral("appMenuDescription"));
                label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
                label->setWordWrap(true);
                statusLay->addWidget(label, 1);
                controlLay->addWidget(status);
                item.fixedStatus = status;
            }

            control->setFixedWidth(controlsWidth);
            bodyLay->addWidget(item.row);
            st->rows.append(item);
            walk(walk, item.id, depth + 1);
        }
    };
    addRows(addRows, QString(), 0);

    st->empty = new QLabel(tr("没有匹配的菜单项"), body);
    st->empty->setObjectName(QStringLiteral("appMenuDescription"));
    st->empty->setAlignment(Qt::AlignCenter);
    st->empty->setMinimumHeight(70);
    st->empty->hide();
    bodyLay->addWidget(st->empty);
    bodyLay->addStretch();

    m_layoutAppMenuOutline = [st](int width) { st->updateColumns(width); };
    m_saveAppMenuScroll = [st]() -> std::function<void()> {
        const OutlineAnchor anchor = st->anchor();
        return [st, anchor]() { st->restoreAnchor(anchor); };
    };
    m_refreshAppMenuStyle = [st]() {
        st->searchIcon->setIcon(QIcon(MenuIcons::pixmap(QStringLiteral("search"),
                                                       UiStyle::fluent::descColor(), 14)));
        st->clearSearch->setIcon(QIcon(MenuIcons::pixmap(QStringLiteral("x"),
                                                        UiStyle::fluent::descColor(), 12)));
        st->refresh();
    };
    m_refreshAppMenuStyle();
    // 预览 → 大纲：展开祖先、滚入视口并聚焦对应行（只定位，不执行命令）
    if (auto *preview = qobject_cast<AppMenuPreview *>(m_appMenuPreview)) {
        preview->setLocalizeOutlineFn([st](const QString &id) {
            // 临时展开祖先以带出目标行：只改内存，不写 INI，不覆盖用户的展开状态
            for (QString p = AppMenu::parentOf(id); !p.isEmpty(); p = AppMenu::parentOf(p)) {
                if (!st->expanded.value(p)) {
                    st->expanded.insert(p, true);
                }
            }
            st->refresh();
            for (const OutlineRow &item : std::as_const(st->rows)) {
                if (item.id == id) {
                    st->scroll->ensureWidgetVisible(item.row, 0, 2);
                    item.primaryControl()->setFocus(Qt::OtherFocusReason);
                    break;
                }
            }
        });
    }
    refreshAppMenuPreview();

    // Record the exact control before focus moves into the query, even for mouse entry.
    connect(qApp, &QApplication::focusChanged, page, [this, st](QWidget *old, QWidget *now) {
        if (st->query.isEmpty() && now == st->find) {
            if (const OutlineRow *row = st->rowFor(old)) {
                st->priorFocusId = row->id;
                st->priorFocus = old;
            } else {
                st->priorFocusId.clear();
                st->priorFocus.clear();
            }
        }
        if (const OutlineRow *row = st->rowFor(now); row) {
            if (keyboardInputMode()) {
                st->scroll->ensureWidgetVisible(row->row, 0, 2);
            }
            // 大纲选中 → 预览对应行轻量定位高亮（分组标题定位其首个可见入口）
            if (auto *preview = qobject_cast<AppMenuPreview *>(m_appMenuPreview)) {
                preview->highlightFromOutline(row->id);
            }
        }
    });

    connect(st->find, &QLineEdit::textChanged, this, [st](const QString &text) {
        st->clearSearch->setVisible(!text.isEmpty());
        const QString query = text.trimmed();
        if (query == st->query) {
            return;
        }
        if (st->query.isEmpty()) {
            st->priorAnchor = st->anchor();
            if (const OutlineRow *row = st->rowFor(QApplication::focusWidget())) {
                st->priorFocusId = row->id;
                st->priorFocus = QApplication::focusWidget();
            }
        }
        st->query = query;
        st->searchPath.clear();
        st->searchAncestors.clear();
        int hits = 0;
        if (!query.isEmpty()) {
            for (const OutlineRow &item : std::as_const(st->rows)) {
                if (!item.label.contains(query, Qt::CaseInsensitive)) {
                    continue;
                }
                ++hits;
                st->searchPath.insert(item.id);
                for (QString parent = item.parentId; !parent.isEmpty(); parent = AppMenu::parentOf(parent)) {
                    st->searchPath.insert(parent);
                    st->searchAncestors.insert(parent);
                }
            }
        }
        st->count->setText(query.isEmpty() ? QString() : tr("%1 项匹配").arg(hits));
        st->empty->setVisible(!query.isEmpty() && hits == 0);
        st->refresh();
        if (!query.isEmpty()) {
            st->scroll->verticalScrollBar()->setValue(0);
            return;
        }

        const QString priorId = std::exchange(st->priorFocusId, QString());
        const QPointer<QWidget> prior = std::exchange(st->priorFocus, {});
        const OutlineAnchor anchor = st->priorAnchor;
        // Expanding the original tree changes the scroll range after this input event.
        QTimer::singleShot(0, st->scroll, [st, priorId, prior, anchor]() {
            if (!st->query.isEmpty()) {
                return;
            }
            for (const OutlineRow &item : std::as_const(st->rows)) {
                if (item.id == priorId && item.row->isVisible()) {
                    QWidget *target = prior && prior->isEnabled() ? prior.data() : item.primaryControl();
                    target->setFocus(Qt::OtherFocusReason);
                    break;
                }
            }
            st->restoreAnchor(anchor);
        });
    });

    connect(reset, &QPushButton::clicked, this, [this, st, refreshQuick]() {
        if (!Config::instance().resetAppMenuVisibility()) {
            QMessageBox::warning(this, tr("查看器右键菜单"), tr("无法恢复默认菜单，配置未写入。"));
            return;
        }
        for (const OutlineRow &item : std::as_const(st->rows)) {
            if (item.toggle) {
                const QSignalBlocker blocker(item.toggle);
                item.toggle->setChecked(AppMenu::defaultOn(item.id));
            }
        }
        // 同一组复位也包含 config/appmenu/quick_actions：快捷区回到出厂五项
        // （打开 / 复制 / 重命名 / 删除 / 设置），槽位条与预览同步刷新。
        refreshQuick(-1);
        st->refresh();
        refreshAppMenuPreview(false);
    });

    struct KeyRelay : QObject {
        std::function<bool(QWidget *, QKeyEvent *)> handle;
        bool eventFilter(QObject *object, QEvent *event) override
        {
            return event->type() == QEvent::KeyPress
                   && handle(static_cast<QWidget *>(object), static_cast<QKeyEvent *>(event));
        }
    };
    auto *relay = new KeyRelay;
    relay->setParent(page);
    relay->handle = [st](QWidget *widget, QKeyEvent *event) {
        if (event->key() == Qt::Key_Escape && !st->find->text().isEmpty()) {
            st->find->clear();
            return true;
        }

        QVector<const OutlineRow *> visible;
        for (const OutlineRow &item : std::as_const(st->rows)) {
            if (item.row->isVisible()) {
                visible.append(&item);
            }
        }
        const auto focusRow = [st, &visible](qsizetype index) {
            if (index >= 0 && index < visible.size()) {
                const OutlineRow *item = visible.at(index);
                st->scroll->ensureWidgetVisible(item->row, 0, 2);
                item->primaryControl()->setFocus(Qt::OtherFocusReason);
            }
        };
        if (widget == st->find) {
            if (event->key() == Qt::Key_Down && !visible.isEmpty()) {
                focusRow(0);
                return true;
            }
            return false;
        }
        const OutlineRow *current = st->rowFor(widget);
        const qsizetype index = visible.indexOf(current);
        if (index < 0) {
            return false;
        }
        switch (event->key()) {
        case Qt::Key_Up:
            focusRow(index - 1);
            return true;
        case Qt::Key_Down:
            focusRow(index + 1);
            return true;
        case Qt::Key_Right:
            if (current->chev && current->chev->isEnabled() && !st->isExpanded(current->id)) {
                current->chev->click();
            } else if (index + 1 < visible.size() && visible.at(index + 1)->parentId == current->id) {
                focusRow(index + 1);
            }
            return true;
        case Qt::Key_Left:
            if (current->chev && current->chev->isEnabled() && st->isExpanded(current->id)) {
                current->chev->click();
            } else {
                for (qsizetype parent = index - 1; parent >= 0; --parent) {
                    if (visible.at(parent)->id == current->parentId) {
                        focusRow(parent);
                        break;
                    }
                }
            }
            return true;
        case Qt::Key_Return:
        case Qt::Key_Enter:
        case Qt::Key_Space:
            // Display-only rows consume Enter as well, so it cannot save the dialog.
            if (!event->isAutoRepeat()) {
                QWidget *target = widget == current->row ? current->primaryControl() : widget;
                if (auto *button = qobject_cast<QAbstractButton *>(target); button && button->isEnabled()) {
                    button->click();
                }
            }
            return true;
        default:
            return false;
        }
    };
    st->find->installEventFilter(relay);
    for (const OutlineRow &item : std::as_const(st->rows)) {
        item.row->installEventFilter(relay);
        if (item.chev) {
            item.chev->installEventFilter(relay);
        }
        if (item.toggle) {
            item.toggle->installEventFilter(relay);
        }
    }
}

void SettingsDialog::setAppMenuRunState(const AppMenuRunState &state)
{
    m_appMenuRunState = state;
    refreshAppMenuPreview();
}

// 由 Config::appMenuVisible（生效可见性 = 本项 × 各级祖先总开关）生成两级模型，
// 顺序与 MainWindow::buildContextMenu 一致：五段之间插分段线，空段整段省略。
void SettingsDialog::probeVisitAllPages()
{
    // 延后构建的验收探针：按导航顺序逐页切一次，日志里每页一条
    // "visit<下标>,<毫秒>"（含构建 + 回填 + 布局），供外部脚本算首次打开耗时。
    QString shotDir = qEnvironmentVariable("SOLEVIEW_SETTINGS_PAGES_DIR");
    if (shotDir.isEmpty())
        shotDir = qEnvironmentVariable("QUIKVIEW_SETTINGS_PAGES_DIR");
    for (int i = 0; i < m_pages.size(); ++i) {
        QElapsedTimer t;
        t.start();
        selectPage(i);
        probeMark((QByteArrayLiteral("visit") + QByteArray::number(i)).constData(),
                  t.nsecsElapsed() / 1000);
        if (!shotDir.isEmpty()) {
            // 自渲染取证（QWidget::grab，不经屏幕合成）：每页一张整窗图。
            grab().save(shotDir + QStringLiteral("/page%1.png").arg(i));
        }
    }
}

void SettingsDialog::probeSearch(const QString &text)
{
    // 走真实链路：setText → textChanged → ensureAllPagesBuilt + filterNavigation。
    // 首次搜索是「一次性补建其余页 + 建索引」的最坏路径，这里记一段耗时供回归对比。
    if (m_search) {
        QElapsedTimer t;
        t.start();
        m_search->setText(text);
        probeMark("search-first", t.nsecsElapsed() / 1000);
    }
}

namespace {

// 在屏幕坐标处注入一个滚轮刻度：按窗口内命中测试找落点控件（与 Qt 自己的
// 滚轮派发一致），再走正常派发与冒泡。同时记录屏幕命中是否落在本窗口，
// 避免窗口被遮挡 / 部分移出屏幕时把「假空转」当成行为证据。
QString wheelAtInWindow(QWidget *window, QPoint globalPos, int angleY)
{
    QWidget *receiver = window->childAt(window->mapFromGlobal(globalPos));
    if (!receiver)
        receiver = window;
    // Qt 只对系统自发事件做父链冒泡，合成 QWheelEvent 不会自己往上走；这里按
    // 真实滚轮的最终承受者派发：落点若在滚动区里，事件最终由该区视口消费。
    for (QWidget *w = receiver; w && w != window; w = w->parentWidget()) {
        if (auto *sa = qobject_cast<QAbstractScrollArea *>(w)) {
            receiver = sa->viewport();
            break;
        }
    }
    const QWidget *screenHit = QApplication::widgetAt(globalPos);
    const bool onWindow = screenHit && (screenHit == window || window->isAncestorOf(screenHit));
    const QString name = receiver->objectName().isEmpty()
        ? QString::fromLatin1(receiver->metaObject()->className())
        : receiver->objectName();
    QWheelEvent ev(QPointF(receiver->mapFromGlobal(globalPos)), QPointF(globalPos), QPoint(),
                   QPoint(0, angleY), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(receiver, &ev);
    QApplication::processEvents();
    return QStringLiteral("receiver=%1 screenHit=%2")
        .arg(name, onWindow ? QStringLiteral("window") : QStringLiteral("other"));
}

}  // namespace

void SettingsDialog::probeWheelMargins(const QString &outDir)
{
    // 派单 2026-11-22 验收：拉宽设置窗口，在卡片内、左留白、右留白分别向上 /
    // 向下滚动；再验窄窗、长页面、滚动上下边界、大纲与常驻预览、下拉弹层。
    QTimer::singleShot(400, this, [this, outDir]() {
        const QRect avail = screen()->availableGeometry();
        const int wideW = qMin(1400, avail.width() - 120);
        const int wideH = qMin(820, avail.height() - 160);
        const QString dir = outDir.trimmed().isEmpty() ? QStringLiteral("Temp") : outDir.trimmed();
        QDir().mkpath(dir);

        QStringList log;
        auto note = [&log](const QString &line) { log << line; };

        resize(wideW, wideH);
        move(avail.x() + 8, avail.y() + 8);
        raise();
        activateWindow();
        QApplication::processEvents();
        note(QStringLiteral("screen=%1,%2 %3x%4 dialogAt=%5,%6")
                 .arg(avail.x()).arg(avail.y()).arg(avail.width()).arg(avail.height())
                 .arg(x()).arg(y()));

        // 找一页在当前高度下确实能滚的长页（画面信息 → 底栏与工具栏 → 键盘 →
        // 缓存与载入 → 通用 → 浏览；下标随 2026-12-10 拆页更新）。
        QScrollArea *page = nullptr;
        int pageIndex = -1;
        for (int idx : {4, 3, 7, 6, 0, 1}) {
            selectPage(idx);
            QApplication::processEvents();
            if (auto *sa = qobject_cast<QScrollArea *>(m_stack->currentWidget())) {
                if (sa->verticalScrollBar()->maximum() > 0) {
                    page = sa;
                    pageIndex = idx;
                    break;
                }
            }
        }
        QScrollBar *bar = page ? page->verticalScrollBar() : nullptr;
        const QRect colRect = m_contentColumn->geometry();
        const QRect paneRect = m_contentPane->rect();
        note(QStringLiteral("window=%1x%2 page=%3 %4")
                 .arg(width()).arg(height()).arg(pageIndex)
                 .arg(m_pageTitles.value(pageIndex)));
        note(QStringLiteral("pane=%1,%2 %3x%4 column=%5,%6 %7x%8 scrollValue=%9 max=%10")
                 .arg(paneRect.x()).arg(paneRect.y()).arg(paneRect.width()).arg(paneRect.height())
                 .arg(colRect.x()).arg(colRect.y()).arg(colRect.width()).arg(colRect.height())
                 .arg(bar ? bar->value() : -1).arg(bar ? bar->maximum() : -1));

        const QPoint cardPos = m_stack->mapTo(m_contentPane, m_stack->rect().center());
        const int leftX = qMax(2, colRect.left() / 2);
        const int rightX = qMin(paneRect.width() - 2,
                                (colRect.right() + 1 + paneRect.width()) / 2);

        auto sample = [&](const QString &label, const QPoint &panePos, int angleY) {
            if (!bar)
                return;
            const int before = bar->value();
            const QString hit = wheelAtInWindow(this, m_contentPane->mapToGlobal(panePos), angleY);
            const int after = bar->value();
            note(QStringLiteral("%1 pos=%2,%3 wheel=%4 before=%5 after=%6 %7 %8")
                     .arg(label).arg(panePos.x()).arg(panePos.y()).arg(angleY)
                     .arg(before).arg(after)
                     .arg(after > before ? QStringLiteral("down")
                                          : after < before ? QStringLiteral("up")
                                                           : QStringLiteral("none"))
                     .arg(hit));
        };
        auto setValue = [&](int v) {
            if (!bar)
                return;
            bar->setValue(v);
            QApplication::processEvents();
        };

        // 宽窗：卡片内 / 左留白 / 右留白，向下与向上各一格。
        if (bar) {
            const int mid = bar->maximum() / 2;
            setValue(mid);
            sample(QStringLiteral("wide-card-down"), cardPos, -120);
            setValue(bar->maximum() / 2);
            sample(QStringLiteral("wide-left-down"), QPoint(leftX, cardPos.y()), -120);
            setValue(bar->maximum() / 2);
            sample(QStringLiteral("wide-right-down"), QPoint(rightX, cardPos.y()), -120);
            grab().save(dir + QStringLiteral("/wheel-wide-after-down.png"));
            setValue(bar->maximum() / 2);
            sample(QStringLiteral("wide-left-up"), QPoint(leftX, cardPos.y()), 120);
            setValue(bar->maximum() / 2);
            sample(QStringLiteral("wide-right-up"), QPoint(rightX, cardPos.y()), 120);
            // 上下边界：顶部继续向上、底部继续向下都不应越过。
            setValue(0);
            sample(QStringLiteral("wide-left-top-up"), QPoint(leftX, cardPos.y()), 120);
            setValue(bar->maximum());
            sample(QStringLiteral("wide-right-bottom-down"), QPoint(rightX, cardPos.y()), -120);
            setValue(0);
        }

        // 窄窗（最小尺寸 900×660）：留白收窄后同样应能滚动当前页。
        resize(900, 660);
        QApplication::processEvents();
        if (bar) {
            const QRect narrowCol = m_contentColumn->geometry();
            const int nLeft = qMax(2, narrowCol.left() / 2);
            const int nRight = qMin(m_contentPane->width() - 2,
                                    (narrowCol.right() + 1 + m_contentPane->width()) / 2);
            note(QStringLiteral("narrow column=%1,%2 %3x%4 leftX=%5 rightX=%6")
                     .arg(narrowCol.x()).arg(narrowCol.y()).arg(narrowCol.width())
                     .arg(narrowCol.height()).arg(nLeft).arg(nRight));
            setValue(bar->maximum() / 2);
            sample(QStringLiteral("narrow-left-down"), QPoint(nLeft, cardPos.y()), -120);
            setValue(bar->maximum() / 2);
            sample(QStringLiteral("narrow-right-down"), QPoint(nRight, cardPos.y()), -120);
            grab().save(dir + QStringLiteral("/wheel-narrow.png"));
        }

        // 查看器右键菜单页：正文列外留白跟随大纲，常驻预览保留自己的滚动。
        if (m_appMenuPageIndex >= 0) {
            resize(wideW, wideH);
            selectPage(m_appMenuPageIndex);
            QApplication::processEvents();
            auto *outline = qobject_cast<QScrollArea *>(m_appMenuOutline);
            auto *preview = m_appMenuPage ? m_appMenuPage->findChild<QScrollArea *>(
                                                QStringLiteral("appMenuPreviewScroll"))
                                          : nullptr;
            const QRect menuCol = m_contentColumn->geometry();
            const int menuY = m_stack->mapTo(m_contentPane, QPoint(0, m_stack->height() / 2)).y();
            const QPoint blank(qMax(2, menuCol.left() / 2), menuY);
            if (outline) {
                const int before = outline->verticalScrollBar()->value();
                const QString hit = wheelAtInWindow(this, m_contentPane->mapToGlobal(blank), -120);
                const int after = outline->verticalScrollBar()->value();
                note(QStringLiteral("appmenu-left-down outline before=%1 after=%2 %3 previewValue=%4 %5")
                         .arg(before).arg(after)
                         .arg(after > before ? QStringLiteral("down") : QStringLiteral("none"))
                         .arg(preview ? preview->verticalScrollBar()->value() : -1)
                         .arg(hit));
            }
            if (preview) {
                // 指针压在常驻预览列自己身上：应滚预览，不动大纲。
                const QPoint previewPos =
                    preview->mapTo(m_contentPane, preview->rect().center());
                const int outlineBefore = outline ? outline->verticalScrollBar()->value() : -1;
                const int before = preview->verticalScrollBar()->value();
                const QString hit = wheelAtInWindow(this, m_contentPane->mapToGlobal(previewPos), -120);
                const int after = preview->verticalScrollBar()->value();
                note(QStringLiteral("appmenu-preview-down preview before=%1 after=%2 max=%3 outline=%4->%5 %6")
                         .arg(before).arg(after)
                         .arg(preview->verticalScrollBar()->maximum())
                         .arg(outlineBefore)
                         .arg(outline ? outline->verticalScrollBar()->value() : -1)
                         .arg(hit));
            }
            grab().save(dir + QStringLiteral("/wheel-appmenu.png"));
        }

        // 下拉弹层打开时由弹层自己处理滚轮，正文页不应跟着动。
        if (pageIndex >= 0) {
            selectPage(pageIndex);
            QApplication::processEvents();
            QComboBox *combo = nullptr;
            const auto combos = m_pages.at(pageIndex)->findChildren<QComboBox *>();
            for (QComboBox *cb : combos) {
                if (cb->isVisible() && cb->count() > 1 && cb->isEnabled()) {
                    combo = cb;
                    break;
                }
            }
            if (combo && bar) {
                const int pageBefore = bar->value();
                combo->showPopup();
                QApplication::processEvents();
                QWidget *popup = combo->view() ? combo->view()->window() : nullptr;
                const int popupBefore = combo->view() ? combo->view()->verticalScrollBar()->value() : -1;
                if (popup) {
                    const QString hit =
                        wheelAtInWindow(popup, popup->mapToGlobal(popup->rect().center()), -120);
                    note(QStringLiteral("dropdown wheel popupScroll=%1->%2 page=%3->%4 %5")
                             .arg(popupBefore)
                             .arg(combo->view()->verticalScrollBar()->value())
                             .arg(pageBefore).arg(bar->value())
                             .arg(hit));
                }
                combo->hidePopup();
                QApplication::processEvents();
            }
        }

        QFile report(dir + QStringLiteral("/wheel-margins.txt"));
        if (report.open(QIODevice::WriteOnly | QIODevice::Text))
            report.write(log.join(u'\n').toUtf8());
        QTimer::singleShot(80, qApp, &QCoreApplication::quit);
    });
}

void SettingsDialog::refreshAppMenuPreview(bool relayout)
{
    Q_UNUSED(relayout);
    auto *preview = qobject_cast<AppMenuPreview *>(m_appMenuPreview);
    if (!preview) {
        return;
    }
    const Config &cfg = Config::instance();
    const AppMenuRunState &s = m_appMenuRunState;

    auto checkedOf = [&s](const QString &id) {
        return s.checked.value(id, false);
    };
    auto enabledOf = [&s](const QString &id) {
        return s.enabled.value(id, true);
    };
    // 无图时与真实菜单一致：依赖当前图片的命令禁用（预览照常显示，供对照）
    auto needsImage = [](const QString &id) {
        static const QSet<QString> kImageCmds = {
            QStringLiteral("nav_next"), QStringLiteral("nav_prev"), QStringLiteral("nav_first"),
            QStringLiteral("nav_last"), QStringLiteral("nav_next10"), QStringLiteral("nav_prev10"),
            QStringLiteral("nav_rand_back"), QStringLiteral("nav_rand_fwd"),
            QStringLiteral("nav_folder_next"), QStringLiteral("nav_folder_prev"),
            QStringLiteral("parent_nav"), QStringLiteral("parent_sort"), QStringLiteral("parent_view"),
            QStringLiteral("parent_zoom"), QStringLiteral("zoom_in"), QStringLiteral("zoom_out"),
            QStringLiteral("zoom_100"), QStringLiteral("zoom_in1"), QStringLiteral("zoom_out1"),
            QStringLiteral("parent_interp"), QStringLiteral("parent_fx"), QStringLiteral("parent_rotate"),
            QStringLiteral("parent_transition"), QStringLiteral("image_info"),
            QStringLiteral("copy_clipboard"), QStringLiteral("copy_folder"),
            QStringLiteral("copy_exif"), QStringLiteral("copy_path"),
            QStringLiteral("copy_visible"), QStringLiteral("copy_file"),
            QStringLiteral("open_editor"), QStringLiteral("delete_file"),
            QStringLiteral("wallpaper"), QStringLiteral("print"),
        };
        return kImageCmds.contains(id);
    };

    // 运行态：排序 / 浏览方式 / 插值 / 过渡 / 旋转为互斥单选，其余为勾选
    auto markOf = [&](const QString &id, bool *radio) {
        *radio = false;
        const QString view = s.currentViewMode;
        if (id == QLatin1String("sort_name") || id == QLatin1String("sort_time")
            || id == QLatin1String("sort_size") || id == QLatin1String("sort_type")) {
            *radio = true;
            const int idx = id == QLatin1String("sort_name") ? 0
                          : id == QLatin1String("sort_time") ? 1
                          : id == QLatin1String("sort_size") ? 2 : 3;
            return s.sortMode >= 0 && s.sortMode == idx;
        }
        if (id == QLatin1String("view_actual")) { *radio = true; return view == QLatin1String("actual"); }
        if (id == QLatin1String("view_fit")) { *radio = true; return view == QLatin1String("fit"); }
        if (id == QLatin1String("view_fitwidth")) { *radio = true; return view == QLatin1String("fitwidth"); }
        if (id == QLatin1String("view_two_l2r")) { *radio = true; return view == QLatin1String("spread_l2r"); }
        if (id == QLatin1String("view_two_r2l")) { *radio = true; return view == QLatin1String("spread_r2l"); }
        if (id == QLatin1String("interp_bilinear")) { *radio = true; return s.currentInterp == QLatin1String("fast"); }
        if (id == QLatin1String("interp_bicubic")) { *radio = true; return s.currentInterp == QLatin1String("smooth"); }
        if (id == QLatin1String("interp_lanczos")) { *radio = true; return s.currentInterp == QLatin1String("lanczos"); }
        if (id == QLatin1String("fx_none")) { *radio = true; return s.currentEffect == QLatin1String("none"); }
        if (id == QLatin1String("fx_soften")) { *radio = true; return s.currentEffect == QLatin1String("soften"); }
        if (id == QLatin1String("fx_sharpen")) { *radio = true; return s.currentEffect == QLatin1String("sharpen"); }
        if (id == QLatin1String("rot_none")) { *radio = true; return s.netRotation == 0 && !s.flippedH && !s.flippedV; }
        if (id == QLatin1String("rot_left")) { *radio = true; return s.netRotation == 90; }
        if (id == QLatin1String("rot_right")) { *radio = true; return s.netRotation == 270; }
        if (id == QLatin1String("rot_180")) { *radio = true; return s.netRotation == 180; }
        if (id == QLatin1String("sort_desc")) return s.sortDescending;
        if (id == QLatin1String("always_on_top")) return s.alwaysOnTop;
        if (id == QLatin1String("zoom_lock")) return s.zoomLocked;
        if (id == QLatin1String("fx_negative")) return s.negative;
        if (id == QLatin1String("fx_flipv")) return s.flippedV;
        if (id == QLatin1String("fx_fliph")) return s.flippedH;
        return checkedOf(id);
    };

    auto makeRow = [&](const AppMenu::Node &n, bool group) {
        AppMenuPreview::Row r;
        r.id = QLatin1String(n.id);
        r.label = AppMenu::label(r.id);
        r.icon = QLatin1String(n.icon);
        r.shortcut = AppMenu::shortcut(r.id);
        r.isGroup = group;
        r.danger = r.id == QLatin1String("delete_file");
        bool radio = false;
        const bool on = markOf(r.id, &radio);
        r.checked = on && !radio;
        r.radioOn = on && radio;
        // 互斥组里非当前项画空圈（排序 / 浏览方式 / 插值 / 过渡 / 旋转）
        r.radioOff = radio && !on;
        // 一级子菜单入口（Parent）在真实菜单里始终可展开：无图时只是子项灰显，
        // 入口本身仍是 enabled，预览不能抢先按 needsImage 把它画灰。
        const bool menuEntry = n.kind == AppMenu::Parent;
        r.enabled = enabledOf(r.id)
                    && (menuEntry || s.hasImage || !needsImage(r.id));
        return r;
    };
    auto visible = [&cfg](const AppMenu::Node &n) {
        return AppMenu::canConfigure(n)
                   ? cfg.appMenuVisible(QLatin1String(n.id))
                   : cfg.appMenuVisible(AppMenu::parentOf(QLatin1String(n.id)));
    };

    QVector<AppMenuPreview::Row> level1;
    QHash<QString, QVector<AppMenuPreview::Row>> children;
    bool hasContent = false;      // 已有可见入口（决定要不要画分段线）
    bool segmentStarted = true;   // 当前分段是否已经开始

    // 顶部快捷区（#88）：预览顶端一条「顶部快捷区（N 项）」入口，点开就是快捷格
    // 里的命令；进了快捷区的命令正文不再重复（与真实菜单同一套去重规则），
    // 所以预览与实际弹出顺序一致。全部被关掉 / 用户清空时不画这一条。
    const QStringList quickAll = AppMenu::normalizeQuickActions(cfg.appMenuQuickActions());
    QStringList quickIds;
    for (const QString &id : quickAll) {
        if (!cfg.appMenuQuickVisible(id)) {
            continue;
        }
        if (id == QLatin1String("copy_clipboard") && !cfg.contextCopy()) {
            continue;
        }
        if (quickIds.size() >= AppMenu::kMaxQuickActions) {
            break;
        }
        quickIds.append(id);
    }
    auto hiddenByQuick = [&quickIds](const QString &id) {
        return AppMenu::bodyHiddenByQuick(quickIds, id);
    };

    auto beginSegment = [&]() {
        if (hasContent && !segmentStarted) {
            AppMenuPreview::Row sep;
            sep.id = QStringLiteral("__sep__");
            sep.separator = true;
            sep.enabled = false;
            level1.append(sep);
        }
        segmentStarted = true;
    };
    auto addLeaf = [&](const AppMenu::Node &n) {
        if (!visible(n) || hiddenByQuick(QLatin1String(n.id))) {
            return;
        }
        beginSegment();
        level1.append(makeRow(n, false));
        hasContent = true;
    };
    auto addMenu = [&](const AppMenu::Node &n) {
        if (!visible(n)) {
            return;
        }
        QVector<AppMenuPreview::Row> kids;
        for (const AppMenu::Node *c : AppMenu::childrenOf(QLatin1String(n.id))) {
            if (!visible(*c) || hiddenByQuick(QLatin1String(c->id))) {
                continue;
            }
            if (c->kind == AppMenu::Parent) {
                for (const AppMenu::Node *gc : AppMenu::childrenOf(QLatin1String(c->id))) {
                    if (visible(*gc) && !hiddenByQuick(QLatin1String(gc->id))) {
                        kids.append(makeRow(*gc, false));
                    }
                }
            } else {
                kids.append(makeRow(*c, false));
            }
        }
        if (kids.isEmpty()) {
            return;
        }
        beginSegment();
        const AppMenuPreview::Row row = makeRow(n, true);
        level1.append(row);
        children.insert(row.id, kids);
        hasContent = true;
    };

    if (!quickIds.isEmpty()) {
        // 快捷区分组行：图标用 grid（与「分组显示」同一族），点开看 5 格内容。
        AppMenuPreview::Row quickRow;
        quickRow.id = QStringLiteral("__quick__");
        quickRow.label = tr("顶部快捷区（%1 项）").arg(quickIds.size());
        quickRow.icon = QStringLiteral("grid");
        quickRow.isGroup = true;
        quickRow.enabled = true;
        QVector<AppMenuPreview::Row> quickRows;
        for (const QString &id : quickIds) {
            if (const AppMenu::Node *n = AppMenu::find(id)) {
                AppMenuPreview::Row r = makeRow(*n, false);
                r.label = AppMenu::quickLabel(id);   // 与快捷格里同一短标签
                quickRows.append(r);
            }
        }
        level1.append(quickRow);
        children.insert(quickRow.id, quickRows);
        hasContent = true;
        segmentStarted = true;   // 正文第一段之前补分段线，和真实菜单一致
    }

    for (const AppMenu::Node *root : AppMenu::childrenOf(QString())) {
        if (!cfg.appMenuOwnVisible(QLatin1String(root->id))) {
            continue;
        }
        segmentStarted = false;   // 新的一段：首个可见入口前插分段线
        for (const AppMenu::Node *n : AppMenu::childrenOf(QLatin1String(root->id))) {
            if (n->kind == AppMenu::Parent) {
                addMenu(*n);
            } else if (n->kind == AppMenu::Group) {
                if (QLatin1String(n->id) == QLatin1String("group_file")) {
                    addMenu(*n);   // 文件操作：一级一个入口，二级四命令直达
                } else {
                    for (const AppMenu::Node *p : AppMenu::childrenOf(QLatin1String(n->id))) {
                        if (p->kind == AppMenu::Parent) {
                            addMenu(*p);
                        } else {
                            addLeaf(*p);
                        }
                    }
                }
            } else {
                addLeaf(*n);
            }
        }
    }

    preview->setModel(level1, children, preview->expandedId());
}

void SettingsDialog::buildWindowsPage(QWidget *page)
{
    // 九页重组（2026-11-21）：Windows 默认应用 + 资源管理器右键菜单（注册状态 /
    // 开关 / 缩略图）+ 可展开的支持格式。本页只处理「Windows 侧的集成」。
    // 查看器自己的右键菜单在「查看器右键菜单」页，两套菜单不混。

    // —— Windows 默认应用（原「格式关联」页）——
    QWidget *secWin = beginSection(page, tr("Windows 默认应用"));
    auto *btnDefault = addButton(nullptr, tr("打开默认应用…"));
    auto partsDefault = addSettingRow(secWin, tr("在 Windows 中设置文件关联"),
                                      tr("打开系统设置，再按扩展名选择默认应用"));
    partsDefault.controls->addWidget(btnDefault, 0, Qt::AlignVCenter);
    connect(btnDefault, &QPushButton::clicked, this, [this]() {
#ifdef Q_OS_WIN
        const HINSTANCE r = ShellExecuteW(nullptr, L"open",
                                          L"ms-settings:defaultapps?registeredAppMachine=SoleView",
                                          nullptr, nullptr, SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(r) <= 32) {
            QMessageBox::warning(this, tr("格式关联"),
                                 tr("无法打开 Windows 默认应用，请从 Windows 设置手动打开。"));
        }
#else
        // Linux 没有统一「默认应用」面板：MIME 关联由 desktop 文件 + xdg-mime 决定，
        // 这里给出可直接执行的命令，比打开一个不存在的面板更有用。
        const QString cmd = QStringLiteral(
            "xdg-mime default soleview.desktop image/png image/jpeg image/webp image/tiff");
        QMessageBox::information(
            this, tr("格式关联"),
            tr("Linux 的默认应用由 MIME 关联决定，可用下面的命令把图片类型指向 SoleView：\n\n%1")
                .arg(cmd));
#endif
    });
    addHint(secWin, tr("默认打开方式由 Windows 管理，SoleView 不能直接改写；"
                       "找不到 SoleView 时先运行安装包注册。"));

    // —— 资源管理器右键菜单（注册状态 / 开关 / 缩略图三段）——
    // 原页首的「资源管理器集成」空壳分组已删：它只留标题、没有任何行。
    // 上下文菜单派单（2026-11-13）：注册探测四态 + 把设置页接到真实右键行为。
    // 偏好写 config/ctxmenu/*（与壳扩展读同一份按用户 config.ini），下次右键
    // 弹出时生效；写入失败显示原因并恢复实际值。
    auto addStatusRow = [this](QWidget *section, const QString &label, const QString &visible,
                               const QString &state, const char *color, const QString &tip) {
        SettingRowParts parts = addSettingRow(section, label, visible);
        auto *value = new QLabel(state, parts.row);
        value->setObjectName(QStringLiteral("rowTag"));
        value->setWordWrap(false);
        value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        value->setStyleSheet(QStringLiteral("color:%1;font-size:11px;")
                                 .arg(QLatin1String(color)));
        const QString hover = tip.isEmpty() ? (visible.isEmpty() ? state : visible) : tip;
        value->setToolTip(hover);
        parts.row->setToolTip(hover);
        parts.controls->addWidget(value, 0, Qt::AlignVCenter);
    };

    // —— 注册探测：右键命令（64+32 位）与 WebP/PSD/PSB/SVG 缩略图分开 ——
    const ShellComponent menu = probeShellMenu();
    const ShellComponent thumbWebp = probeShellThumb(QStringLiteral(".webp"));
    const ShellComponent thumbPsd = probeShellThumb(QStringLiteral(".psd"));
    const ShellComponent thumbPsb = probeShellThumb(QStringLiteral(".psb"));
    // SVG 只做缩略图（主程序打不开 SVG、不注册右键菜单），单独探测一行
    const ShellComponent thumbSvg = probeShellThumb(QStringLiteral(".svg"));

    // boundPath 是带大括号的 CLSID ⇒ 占用方是别家缩略图处理器：用户级（HKCU）
    // 优先，本产品「检测到被占用就不接管」，所以不覆盖、只提示。
    // 是文件路径 ⇒ 本产品的另一个安装目录，沿用原来的「指向其他安装」。
    auto isForeignHandler = [](const ShellComponent &c) {
        return c.state == ShellOtherInstall
               && c.boundPath.startsWith(QLatin1Char('{'));
    };

    auto stateView = [](ShellRegState s, bool partial32) -> QPair<QString, const char *> {
        switch (s) {
        case ShellRegistered:
            return { partial32 ? QCoreApplication::translate("SettingsDialog", "已注册（仅 64 位，32 位视图未绑定）")
                               : QCoreApplication::translate("SettingsDialog", "当前安装已注册"),
                     partial32 ? UiStyle::fluent::statusWarn() : UiStyle::fluent::statusOk() };
        case ShellOtherInstall:
            return { QCoreApplication::translate("SettingsDialog", "指向其他安装"),
                     UiStyle::fluent::statusWarn() };
        case ShellNotRegistered:
            return { QCoreApplication::translate("SettingsDialog", "未注册"),
                     UiStyle::fluent::desc() };
        case ShellNotInstalled:
        default:
            return { QCoreApplication::translate("SettingsDialog", "未安装"),
                     UiStyle::fluent::desc() };
        }
    };

    QWidget *sec = beginSection(page, tr("注册状态"));
    // 缩略图行统一构造：被别家处理器占住时文案换成「已被其他程序占用
    // （不接管）」+「占用方：CLSID」，与「指向本产品另一个安装」区分开。
    auto addThumbRow = [&](const QString &label, const ShellComponent &c,
                           const QString &tip) {
        auto view = stateView(c.state, false);
        const bool foreign = isForeignHandler(c);
        addStatusRow(sec, label,
                     foreign ? tr("占用方：%1").arg(c.boundPath)
                             : (c.state == ShellOtherInstall
                                    ? tr("当前指向：%1").arg(c.boundPath)
                                    : QString()),
                     foreign ? tr("已被其他程序占用（不接管）") : view.first,
                     foreign ? UiStyle::fluent::statusWarn() : view.second, tip);
    };
    {
        const bool partial64 = menu.state == ShellRegistered
                               && menu.boundPath == QStringLiteral("64");
        auto view = stateView(menu.state, partial64);
        addStatusRow(sec, tr("右键菜单处理器"),
                     menu.state == ShellOtherInstall
                         ? tr("当前指向：%1").arg(menu.boundPath)
                         : QString(),
                     view.first, view.second,
                     tr("64/32 位扩展的 CLSID 与处理器绑定"));
    }
    addThumbRow(tr("WebP 缩略图"), thumbWebp, QString());
    addThumbRow(tr("PSD 缩略图"), thumbPsd, tr("缺少内嵌 JPEG 时回退默认图标"));
    addThumbRow(tr("PSB 缩略图"), thumbPsb, tr("缺少内嵌 JPEG 时回退默认图标"));
    // SVG：只做缩略图，不做文件关联、不挂右键菜单
    addThumbRow(tr("SVG 缩略图"), thumbSvg,
                tr("只注册缩略图（主程序打不开 SVG）；用户级注册优先，被占用时不接管"));

    // —— 开关区：仅当右键菜单处理器注册到本安装时可操作 ——
    const bool menuUsable = menu.state == ShellRegistered;
    sec = beginSection(page, tr("右键菜单开关"));
    struct CtxToggleRow {
        SettingsDialog::ToggleRow row;
        quikcfg::CtxLeaf leaf;
    };
    auto ctxToggle = [this](QWidget *section, const QString &label,
                            const QString &desc, quikcfg::CtxLeaf leaf) -> CtxToggleRow {
        SettingsDialog::ToggleRow row =
            addToggleRow(section, label, desc, label);
        if (row.toggle) {
            // 键名与壳扩展共用 shared/sole_config_keys.h（唯一来源），
            // 这边拼 "config/ctxmenu/<leaf>"，壳扩展读 [config] ctxmenu\<leaf>。
            const QString key =
                QString::fromWCharArray(solecfg::CtxSettingsKey(leaf).c_str());
            row.toggle->setChecked(
                Config::instance().settings().value(key, true).toBool());
            // 验收探针锚点：smoke settingsctx:<leaf> 按这个名字点开关
            row.toggle->setAccessibleName(
                QStringLiteral("ctxmenu.")
                + QString::fromWCharArray(solecfg::CtxLeafName(leaf)));
            connect(row.toggle, &PillToggle::toggled, this,
                    [this, row, key, leaf](bool on) mutable {
                QString err;
                // writeValues() 自己拼 "config/" 前缀，所以这里只给相对键
                // ctxmenu/<leaf>；拼出来的位置必须等于壳扩展读的
                // [config] ctxmenu\<leaf>，否则开关写到一个没人读的键上。
                const QList<QPair<QString, QVariant>> vals = {
                    { QString::fromWCharArray(
                          solecfg::CtxSettingsSubKey(leaf).c_str()), on }
                };
                if (writeValues(vals, false, &err))
                    return;
                // 写入失败：显示原因并恢复到实际值（内存已由 writeValues 回滚）
                const bool actual =
                    Config::instance().settings().value(key, true).toBool();
                if (row.toggle) {
                    QSignalBlocker blocker(row.toggle);
                    row.toggle->setChecked(actual);
                }
                QMessageBox::warning(this, tr("上下文菜单"),
                                     tr("写入失败：%1\n已恢复到当前实际值。").arg(err));
            });
        }
        return { row, leaf };
    };

    const CtxToggleRow masterRow = ctxToggle(
        sec, tr("在资源管理器右键菜单中显示 SoleView"),
        tr("关闭后不再插入菜单项；各细项的选择会保留"),
        solecfg::CtxUseShellMenu);
    const CtxToggleRow browseRow = ctxToggle(
        sec, tr("用 SoleView 浏览图片"), QString(),
        solecfg::CtxShowBrowse);
    if (browseRow.row.row)
        browseRow.row.row->setToolTip(tr("命令行：soleview.exe \"文件\""));
    const CtxToggleRow convertRow = ctxToggle(
        sec, tr("用 SoleView 转换图片"), QString(),
        solecfg::CtxShowConvert);
    if (convertRow.row.row)
        convertRow.row.row->setToolTip(tr("命令行：soleview.exe --batch \"文件\""));
    const CtxToggleRow previewRow = ctxToggle(
        sec, tr("菜单内预览"), QString(),
        quikcfg::CtxShowPreview);
    if (previewRow.row.row)
        previewRow.row.row->setToolTip(
            tr("右键菜单顶部显示 ≤256px 缩略图，解码超时自动省略"));
    const CtxToggleRow infoRow = ctxToggle(
        sec, tr("图片信息"), QString(),
        quikcfg::CtxShowInfo);
    const CtxToggleRow iconRow = ctxToggle(
        sec, tr("软件图标"), QString(),
        quikcfg::CtxShowIcon);

    // 联动与整行灰显：注册态不可用 → 整行灰显；总开关关闭 → 细项行灰显
    // （勾选状态保留，恢复后各自生效）
    const auto applyUsable = [menuUsable, masterRow, browseRow, convertRow,
                              previewRow, infoRow, iconRow]() {
        const bool masterOn = masterRow.row.toggle && masterRow.row.toggle->isChecked();
        const bool subUsable = menuUsable && masterOn;
        auto applyRow = [](const CtxToggleRow &r, bool usable) {
            if (!r.row.toggle)
                return;
            r.row.toggle->setEnabled(usable);
            r.row.row->setEnabled(true);   // 命中过滤器自身判 isEnabled，行不禁用
            // QSS 的 rowLabel 颜色会盖掉禁用调色板：灰显必须显式写样式
            const QString grey = QStringLiteral(
                "color:%1;").arg(QLatin1String(UiStyle::fluent::disabled()));
            if (r.row.label)
                r.row.label->setStyleSheet(usable ? QString() : grey);
            if (r.row.desc)
                r.row.desc->setStyleSheet(usable ? QString() : grey);
        };
        applyRow(masterRow, menuUsable);
        applyRow(browseRow, subUsable);
        applyRow(convertRow, subUsable);
        applyRow(previewRow, subUsable);
        applyRow(infoRow, subUsable);
        applyRow(iconRow, subUsable);
    };
    applyUsable();
    if (masterRow.row.toggle) {
        connect(masterRow.row.toggle, &PillToggle::toggled, this,
                [applyUsable]() { applyUsable(); });
    }

    // 不可操作的原因说明（诚实化：灰显必须配原因）
    if (menu.state == ShellOtherInstall) {
        addHint(sec, tr("本机的右键菜单处理器指向另一处安装（%1）。"
                        "运行安装包覆盖安装到该目录，或卸载该安装后重装，"
                        "才能在这里控制右键菜单。")
                    .arg(menu.boundPath));
    } else if (!shellExtDllPresent()) {
        addHint(sec, tr("未检测到壳扩展文件（solethumb-*.dll）。"
                        "运行安装包可修复；便携版不带安装器注册，右键菜单不可用。"));
    } else if (!menuUsable) {
        addHint(sec, tr("壳扩展文件存在，但右键菜单处理器未注册到本安装。"
                        "运行安装包覆盖安装即可完成注册。"));
    }
    addHint(sec, tr("改动即时写入，下次右键时生效，无需重装或管理员权限；"
                    "菜单未变化时重启资源管理器。"));

    // —— 资源管理器缩略图状态（按实际注册探测，不再写死）——
    sec = beginSection(page, tr("资源管理器缩略图"));
    {
        auto view = stateView(thumbWebp.state, false);
        addStatusRow(sec, tr("WebP 缩略图"), QString(), view.first, view.second, QString());
        auto psdView = stateView(thumbPsd.state, false);
        addStatusRow(sec, tr("PSD 缩略图"), QString(), psdView.first, psdView.second,
                     tr("缺少内嵌 JPEG 时回退默认图标"));
        auto psbView = stateView(thumbPsb.state, false);
        addStatusRow(sec, tr("PSB 缩略图"), QString(), psbView.first, psbView.second,
                     tr("缺少内嵌 JPEG 时回退默认图标"));
    }
    addHint(sec, tr("这些入口由壳扩展在资源管理器中提供，安装／卸载安装包时"
                    "自动注册／移除；与文件默认打开方式无关。"));
    addHint(sec, tr("资源管理器独立预览窗格为后续交付项：旧 shell/ 有实现，"
                    "尚未接入当前安装包。"));

    // —— 支持的格式（默认收起；显式按钮展开/收起，不点标题不误收起）——
    sec = beginSection(page, tr("支持的格式"));
    {
        SettingRowParts parts = addSettingRow(
            sec, tr("全部支持格式"),
            tr("按扩展名分组，列表只读；新增格式随程序版本更新"));
        m_formatsToggleBtn = addButton(nullptr, tr("展开"));
        m_formatsToggleBtn->setAccessibleName(tr("展开支持的格式"));
        parts.controls->addWidget(m_formatsToggleBtn, 0, Qt::AlignVCenter);
        connect(m_formatsToggleBtn, &QPushButton::clicked, this, [this]() {
            if (!m_formatsFoldBody)
                return;
            const bool show = !m_formatsFoldBody->isVisible();
            m_formatsFoldBody->setVisible(show);
            m_formatsToggleBtn->setText(show ? tr("收起") : tr("展开"));
        });
    }
    // 折叠体单独一张卡：addSettingRow 需要 section 的 setGroup 卡片，
    // 这里用一个独立 section 承载，整段显示/隐藏，不嵌在上一张卡里。
    m_formatsFoldBody = beginSection(page, QString());
    for (const DirectoryLoader::Group &g : DirectoryLoader::imageGroups()) {
        QStringList exts;
        exts.reserve(g.exts.size());
        for (const QString &e : g.exts)
            exts.append(e.toUpper());
        addSettingRow(m_formatsFoldBody, g.label, exts.join(QStringLiteral(" · ")));
    }
    addHint(m_formatsFoldBody, tr("列表只读；新增格式随程序版本更新。"));
    m_formatsFoldBody->hide();

    applyPageRhythm(page);
}

// ===========================================================================
// 9. 杂项
// ===========================================================================


// ===========================================================================
// 9.1 设置导出 / 导入（需求池 H1-3）
// ===========================================================================

// 当前生效的那份 ini：SOLEVIEW_CONFIG_PATH → 程序目录 config.ini → 系统配置目录，
// 判定顺序与 Config::defaultConfigPath 完全一致，这里只读 QSettings 已解析出的
// 实际文件名，天然跟随便携模式与冒烟隔离路径，绝不写死 %APPDATA%。
QString SettingsDialog::settingsIniPath() const
{
    return QFileInfo(Config::instance().settings().fileName()).absoluteFilePath();
}

void SettingsDialog::showSettingsToast(const QString &text, bool ok)
{
    if (!m_toast)
        return;
    m_toast->showMessage(text, ok ? Chrome::Toast::Tone::Success
                                  : Chrome::Toast::Tone::Warning);
}

bool SettingsDialog::isValidSettingsFile(const QString &path, QString *error) const
{
    const auto fail = [error](const QString &why) {
        if (error)
            *error = why;
        return false;
    };
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return fail(QStringLiteral("无法读取文件"));
    }
    const QString text = QString::fromUtf8(f.readAll());
    f.close();

    // ① QSettings 能解析（手改坏的 ini 会在 status 上暴露）：空文件也拒绝。
    {
        QSettings probe(path, QSettings::IniFormat);
        if (probe.status() != QSettings::NoError)
            return fail(QStringLiteral("QSettings 解析失败"));
        if (probe.allKeys().isEmpty())
            return fail(QStringLiteral("没有可读键"));
    }

    // ② 必须含 [config] 段（SoleView 的业务键全在这一段下）。
    bool hasConfigSection = false;
    for (const QString &line : text.split(QLatin1Char('\n'))) {
        if (line.trimmed().compare(QStringLiteral("[config]"), Qt::CaseInsensitive) == 0) {
            hasConfigSection = true;
            break;
        }
    }
    if (!hasConfigSection)
        return fail(QStringLiteral("缺少 [config] 段"));

    // ③ 至少 5 个本项目已知键：防止把别的软件的 ini 当设置吃进来。
    //    只做「键名出现过」的粗判——这里的目的不是逐键校值，而是来源识别。
    static const char *const kKnownKeys[] = {
        "two_page_cover", "arrow_keys_scroll", "image_editor", "photo_folder_1",
        "photo_folder_2", "click_side_pageturn", "canvas_bg", "interpolation",
        "edge_action", "default_zoom", "show_side_arrow", "fit_window_to_image",
        "disable_screensaver", "pageturn_wav", "raw_thumbnail", "language",
        "theme", "cache_size_mb", "blur_material", "slideshow_interval_ms",
    };
    int hits = 0;
    for (const char *key : kKnownKeys) {
        if (text.contains(QString::fromLatin1(key)))
            ++hits;
    }
    if (hits < 5)
        return fail(QStringLiteral("已知键不足 5 个（命中 %1）").arg(hits));
    return true;
}

bool SettingsDialog::exportSettingsTo(const QString &path, QString *error)
{
    // 导出前先把内存里的即时项落盘，导出的才是「界面上看到的当前配置」。
    Config::instance().settings().sync();
    const QString src = settingsIniPath();
    QFile in(src);
    if (!in.open(QIODevice::ReadOnly))
        return false;
    const QByteArray data = in.readAll();
    in.close();

    // QSaveFile：先写临时文件再原子替换，导出到已存在的旧文件也不会写一半。
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly)) {
        if (error)
            *error = out.errorString();
        return false;
    }
    if (out.write(data) != data.size() || !out.commit()) {
        if (error)
            *error = out.errorString();
        return false;
    }
    return true;
}

bool SettingsDialog::applyImportedSettings(const QString &path, QString *error)
{
    QFile in(path);
    if (!in.open(QIODevice::ReadOnly)) {
        if (error)
            *error = in.errorString();
        return false;
    }
    const QByteArray data = in.readAll();
    in.close();

    const QString dest = settingsIniPath();
    // 备份：导入前的原配置整份留存，导入失败/回滚都有据可查。
    if (QFileInfo::exists(dest)) {
        const QString bak = dest + QStringLiteral(".bak-")
                            + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMddHHmm"));
        QFile::remove(bak);
        if (!QFile::copy(dest, bak)) {
            if (error)
                *error = QStringLiteral("备份原配置失败");
            return false;
        }
    }
    // 覆盖写入同样走 QSaveFile：失败时原文件仍在，不会出现半个 ini。
    QSaveFile out(dest);
    if (!out.open(QIODevice::WriteOnly)) {
        if (error)
            *error = out.errorString();
        return false;
    }
    if (out.write(data) != data.size() || !out.commit()) {
        if (error)
            *error = out.errorString();
        return false;
    }
    // 让运行中的 Config 立刻改为读新文件：不重启也能回读正确；
    // 真正「生效」仍需重启（本单明确不做立即生效）。
    Config::instance().reopenSettings();
    return true;
}

void SettingsDialog::exportSettingsPath(const QString &path)
{
    QString err;
    if (!exportSettingsTo(path, &err)) {
        showSettingsToast(setioTr("导出失败"), false);
        return;
    }
    showSettingsToast(setioTr("设置已导出"), true);
}

bool SettingsDialog::importSettingsPath(const QString &path)
{
    if (m_folderDebounce)
        m_folderDebounce->stop();
    // 先把队列里的即时项写完，再动文件：否则导入后旧内存值会被后续 sync 带回去。
    flushPendingTheme();
    QString err;
    if (!flushPendingWrites(&err)) {
        showSettingsToast(setioTr("导入失败，原配置未改动"), false);
        return false;
    }
    if (!isValidSettingsFile(path, &err)) {
        showSettingsToast(setioTr("不是有效的 SoleView 设置文件"), false);
        return false;
    }
    if (!applyImportedSettings(path, &err)) {
        showSettingsToast(setioTr("导入失败，原配置未改动"), false);
        return false;
    }
    // 界面回填成导入后的值，并把待保存基线重置——避免关闭设置时把旧值又写回去。
    loadFromConfig();
    captureImgProcBaseline();
    capturePendingBaseline(0);
    updatePendingNote();
    showSettingsToast(setioTr("导入成功，重启 SoleView 后生效"), true);
    return true;
}

void SettingsDialog::onExportSettings()
{
    const QString defName = QStringLiteral("soleview-settings-%1.ini")
                                .arg(QDate::currentDate().toString(QStringLiteral("yyyyMMdd")));
    const QString defDir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    QString path = QFileDialog::getSaveFileName(
        this, setioTr("导出设置"), defDir.isEmpty() ? defName : defDir + QLatin1Char('/') + defName,
        setioTr("SoleView 设置 (*.ini)"));
    if (path.isEmpty())
        return;
    if (!path.endsWith(QStringLiteral(".ini"), Qt::CaseInsensitive))
        path += QStringLiteral(".ini");
    exportSettingsPath(path);
}

void SettingsDialog::onImportSettings()
{
    QString path = QFileDialog::getOpenFileName(
        this, setioTr("导入设置"), QFileInfo(settingsIniPath()).absolutePath(),
        setioTr("SoleView 设置 (*.ini);;所有文件 (*)"));
    if (path.isEmpty())
        return;
    importSettingsPath(path);
}

void SettingsDialog::probeSettingsIO(const QString &steps)
{
    QFile log(QStringLiteral("Temp/setio-probe.txt"));
    if (!log.open(QIODevice::Append | QIODevice::Text))
        return;
    QTextStream ts(&log);
    const QStringList parts = steps.split(QLatin1Char('+'), Qt::SkipEmptyParts);
    for (const QString &rawPart : parts) {
        const QString step = rawPart.trimmed();
        QString result;
        if (step == QLatin1String("page")) {
            // 按文案定位「通用」页签再点击：页面索引会随新增页漂移，写死数字不可靠。
            // 九页重组后「设置备份」在「通用」页末尾。
            for (QAbstractButton *b : m_tabs) {
                if (b && b->text().contains(setioTr("通用"))) {
                    b->click();
                    break;
                }
            }
            result = QStringLiteral("ok=1 ini=%1 portable=%2")
                         .arg(settingsIniPath())
                         .arg(Config::instance().isPortable() ? 1 : 0);
        } else if (step == QLatin1String("bottom")) {
            // 滚到当前页底部：通用页末尾才是「设置备份」，不滚下去截图看不全两个按钮。
            // 当前页本身就是一个 QScrollArea（页内容挂在它的 widget() 上）。
            if (m_stack) {
                if (auto *sa = qobject_cast<QScrollArea *>(m_stack->currentWidget()))
                    sa->verticalScrollBar()->setValue(sa->verticalScrollBar()->maximum());
            }
            result = QStringLiteral("ok=1");
        } else if (step.startsWith(QLatin1String("export|"))) {
            const QString path = step.mid(7);
            QString err;
            const bool ok = exportSettingsTo(path, &err);
            showSettingsToast(ok ? setioTr("设置已导出") : setioTr("导出失败"), ok);
            result = QStringLiteral("ok=%1 path=%2 err=%3").arg(ok ? 1 : 0).arg(path, err);
        } else if (step.startsWith(QLatin1String("import|"))) {
            const QString path = step.mid(7);
            const bool ok = importSettingsPath(path);
            result = QStringLiteral("ok=%1 path=%2").arg(ok ? 1 : 0).arg(path);
        } else if (step.startsWith(QLatin1String("grab|"))) {
            const bool ok = grab().save(step.mid(5));
            result = QStringLiteral("ok=%1 out=%2").arg(ok ? 1 : 0).arg(step.mid(5));
        } else {
            result = QStringLiteral("ok=0 err=未知步骤");
        }
        ts << "step=" << step << ' ' << result << '\n';
        ts.flush();
    }
}

// ===========================================================================
// 10. 语言

// ===========================================================================
// 配置读写
// ===========================================================================

void SettingsDialog::loadFromConfig()
{
    loadBindingsFromConfig(0, 0, 0, 0);
    loadPageWidgets(nullptr);
    // 批次03：记住进入设置时的四项状态，取消 / Esc / ✕ 时回到这里。
    captureBrowseLiveBaseline();
    // 批次04：图像处理页四项同一口径（含浏览页 #23 大图对齐）。
    captureImageProcLiveBaseline();
}

void SettingsDialog::loadBindingsFromConfig(int chkFrom, int comboFrom, int keyFrom,
                                            int mouseFrom)
{
    m_loading = true;
    for (int i = qMax(0, chkFrom); i < m_chkBinds.size(); ++i) {
        const ChkBind &b = m_chkBinds.at(i);
        const bool v = bGet(b.key, b.def);
        b.cb->setChecked(b.inverted ? !v : v);
    }
    for (int i = qMax(0, comboFrom); i < m_comboBinds.size(); ++i) {
        const ComboBind &b = m_comboBinds.at(i);
        const int idx = b.combo->findData(sGet(b.key, b.def));
        b.combo->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    // 翻页批次 2（2026-11-20）：「询问」已实现并启用，旧配置 edge_action="ask"
    // 直接按原值显示与生效，不再折算为「停止」（批次 1 的临时折算已移除）。
    for (int i = qMax(0, keyFrom); i < m_keyRows.size(); ++i) {
        const KeyRow &r = m_keyRows.at(i);
        // 出厂无单键的动作（幻灯片）默认不启用，避免「勾着但热键为空」；
        // 已有配置仍以用户落盘值为准（P2 / D4）。
        // 批次13：口径与 MainWindow::applyShortcutConfig 对齐——运行态对
        // config/keyboard/<CMD>_enabled 缺省取 true，所以「已保存过键位」的行
        // 缺省也必须是勾选态，否则会出现「设置页显示未勾、按键却生效」的反向假开关。
        const bool enabledByDefault = !r.defHotkey.isEmpty()
                                      || (!r.cmd.isEmpty() && Config::instance().commandKeysSaved(r.cmd));
        // 命令 ID 化（H1-7）：启用与键位都从命令键读（config/keyboard/<CMD>_*）。
        // 命令键从未保存过时退回行内出厂值，与迁移前的「出厂行」显示一致。
        const Config &cfg = Config::instance();
        r.cb->setChecked(r.cmd.isEmpty()
                             ? bGet(QStringLiteral("keyboard/%1_enabled").arg(r.action)
                                        .toLatin1().constData(),
                                    enabledByDefault)
                             : cfg.commandEnabled(r.cmd, enabledByDefault));
        QString key = r.defHotkey;
        if (!r.cmd.isEmpty() && cfg.commandKeysSaved(r.cmd)) {
            // 键盘页只编辑「主键」；第 2..N 个键在 ini 里保留、保存时原样带回。
            key = cfg.commandKeys(r.cmd).value(0);
        } else if (r.cmd.isEmpty()) {
            key = sGet(QStringLiteral("keyboard/%1_key").arg(r.action).toLatin1().constData(),
                       r.defHotkey);
        }
        r.edit->setKeySequence(QKeySequence::fromString(key, QKeySequence::PortableText));
        // 批次13：回填后按落盘值重算「启用」可用性（空键行灰显并说明原因）。
        refreshKeyRowAvail(i);
        // 「操作」列只读：不再回读 keyboard/<action>_action（历史上被改绑过的配置
        // 会在下次保存时按固定动作覆写回去）。
    }
    for (int i = qMax(0, mouseFrom); i < m_mouseRows.size(); ++i) {
        const MouseRow &r = m_mouseRows.at(i);
        const QString stored = sGet(r.key.toLatin1().constData(), r.def);
        int idx = r.combo->findData(stored);
        // 旧配置里的不可执行档位（灰显项）按运行态安全值「无操作」显示：
        // 右键 / X / Y 的 pan 在 Config 读取时折算回内置行为；滚轮与中键的
        // 旧共用开关语义已由 Config 构造迁移按有效行为折算到独立映射键。
        // 配置原值不回写。
        if (idx >= 0) {
            if (auto *model = qobject_cast<QStandardItemModel *>(r.combo->model())) {
                if (auto *item = model->item(idx); item && !item->isEnabled())
                    idx = r.combo->findData(QStringLiteral("none"));
            }
        }
        r.combo->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    m_loading = false;
}

void SettingsDialog::loadPageWidgets(QWidget *page)
{
    // 页专属控件不进绑定表；page 非空时只回填这一页拥有的那几个。
    const auto owns = [page](QWidget *w) {
        return w && (!page || page == w || page->isAncestorOf(w));
    };
    m_loading = true;
    if (owns(m_cacheSize))
        m_cacheSize->setValue(iGet("imageproc/cache_size_mb", 300));
    if (owns(m_maxBookmarks)) {
        const int idx = m_maxBookmarks->findData(iGet("bookmark/max_bookmarks", 50));
        m_maxBookmarks->setCurrentIndex(idx >= 0 ? idx : 3);
    }
    if (owns(m_photoFolder1))
        m_photoFolder1->setText(sGet("etc/photo_folder_1"));
    if (owns(m_photoFolder2))
        m_photoFolder2->setText(sGet("etc/photo_folder_2"));
    if (owns(m_editorPath))
        m_editorPath->setText(sGet("etc/image_editor"));
    if (owns(m_language)) {
        const int idx = m_language->findData(sGet("language", QStringLiteral("system")));
        m_language->setCurrentIndex(idx >= 0 ? idx : 0);
        // 批次23：回填后把「当前档位 / 生效语言」写进行内状态行，避免只看勾选态。
        refreshLanguageStatus();
    }
    // 外观页两件套不进绑定表，单独回读（历史 theme 三值 → 跟随 + 浅色两开关）。
    if (owns(m_themeCombo))
        syncThemeControls(sGet("theme", QStringLiteral("dark")));
    if (owns(m_blurMaterial))
        m_blurMaterial->setChecked(bGet("ui/blur_material", false));
    if (owns(m_gifColorBtn))
        syncGifColorRow();   // 色样与可点态按回填后的档位/颜色刷新
    // 批次18：回填后立刻把「图片文件夹 1」当前可用性写进行内状态行，
    // 免得刚打开设置页时还停在上一次的旧描述。
    if (m_photoFolder1)
        updatePhotoFolderStatus(m_photoFolder1->text(), true);
    m_loading = false;
}

// GIF 自定义色样（翻页批次 2）：色样恒取 Config 现值；仅「自定义颜色」档
// 可点，其余档灰显并说明原因，不做假按钮。
void SettingsDialog::syncGifColorRow()
{
    if (!m_gifColorBtn || !m_gifBgCombo)
        return;
    const QColor c = Config::instance().gifCustomColor();
    m_gifColorBtn->setStyleSheet(QStringLiteral(
        "QPushButton{background:%1;border:1px solid rgba(128,128,128,0.65);"
        "border-radius:6px;}")
        .arg(c.name()));
    const bool custom = m_gifBgCombo->currentData().toString() == QLatin1String("4");
    m_gifColorBtn->setEnabled(custom);
    m_gifColorBtn->setToolTip(custom
        ? tr("点击选择 GIF 透明区域的铺底颜色")
        : tr("先在上方「GIF 透明背景」选择「自定义颜色」"));
}

// ---------------------------------------------------------------------------
// 即时写盘（普通项默认路径）+ 待保存项（热键 / 语言）
// ---------------------------------------------------------------------------

void SettingsDialog::refreshSettingsInstanceIfError()
{
    QSettings &s = Config::instance().settings();
    if (s.status() == QSettings::NoError)
        return;
    // QSettings::status() 会被首个错误粘住：重建实例并重放当前内存键，
    // 让「留在设置页稍后重试」拿到干净状态；同时不丢主窗口刚写入的键。
    QHash<QString, QVariant> snapshot;
    for (const QString &k : s.allKeys())
        snapshot.insert(k, s.value(k));
    Config::instance().reopenSettings();
    QSettings &retry = Config::instance().settings();
    for (auto it = snapshot.cbegin(); it != snapshot.cend(); ++it)
        retry.setValue(it.key(), it.value());
}

bool SettingsDialog::writeValues(const QList<QPair<QString, QVariant>> &values, bool retryable,
                                 QString *error)
{
    refreshSettingsInstanceIfError();
    QSettings &s = Config::instance().settings();

    // 记录旧值：草稿写失败时要按旧值回滚内存，不能把用户放弃的键留在
    // QSettings 里（否则「不保存」路径的 sync 会把草稿刷到磁盘）。
    QHash<QString, QVariant> previous;
    QSet<QString> previousPresent;
    for (const auto &kv : values) {
        const QString full = QStringLiteral("config/") + kv.first;
        if (s.contains(full))
            previousPresent.insert(full);
        previous.insert(full, s.value(full));
        s.setValue(full, kv.second);
        if (retryable)
            m_pendingWrites.insert(kv.first, kv.second);
    }
    s.sync();
    if (s.status() == QSettings::NoError) {
        if (retryable) {
            for (const auto &kv : values)
                m_pendingWrites.remove(kv.first);
        }
        return true;
    }

    if (!retryable) {
        for (const auto &kv : values) {
            const QString full = QStringLiteral("config/") + kv.first;
            if (previousPresent.contains(full))
                s.setValue(full, previous.value(full));
            else
                s.remove(full);
        }
    }
    if (error)
        *error = tr("配置文件写入失败（%1）")
                     .arg(QString::number(static_cast<int>(s.status())));
    return false;
}

bool SettingsDialog::commitValues(const QList<QPair<QString, QVariant>> &values, QString *error)
{
    // 热键改绑 / 语言草稿：失败即回滚内存，草稿只存在于界面上。
    return writeValues(values, false, error);
}

bool SettingsDialog::flushPendingWrites(QString *error)
{
    if (m_pendingWrites.isEmpty()) {
        if (!m_forceSync)
            return true;
        refreshSettingsInstanceIfError();
        QSettings &s = Config::instance().settings();
        s.sync();
        if (s.status() != QSettings::NoError) {
            if (error)
                *error = tr("配置文件写入失败（%1）")
                             .arg(QString::number(static_cast<int>(s.status())));
            return false;
        }
        m_forceSync = false;
        return true;
    }
    QList<QPair<QString, QVariant>> values;
    for (auto it = m_pendingWrites.cbegin(); it != m_pendingWrites.cend(); ++it)
        values.append({ it.key(), it.value() });
    if (!writeValues(values, true, error))
        return false;
    m_forceSync = false;
    return true;
}

void SettingsDialog::warnSaveFailure(const QString &error)
{
    QMessageBox::warning(this, tr("设置"),
                         tr("保存失败：%1。\n"
                            "改动仍保留在界面上，可稍后重试。")
                             .arg(error));
}

bool SettingsDialog::applyInstantValue(const QString &key, const QVariant &value)
{
    if (m_loading)
        return true;
    // 运行态由设置页在可下发项上即时调用 MainWindow::applyLiveSetting；
    // 本函数只保证「不点保存也落盘」，并与关闭提交共用同一个写盘入口。
    return writeValues({{ key, value }}, true, nullptr);
}

void SettingsDialog::writeBridgeKeys()
{
    // —— 兼容桥：运行逻辑沿用的旧 key 由新设置项推导 ——
    // 三档必须一一对应；Config::interpolation() 会把 fast→bilinear、
    // smooth→bicubic 翻译成画布认识的模式，lanczos 原样透传。
    // 只有推导值与现有配置不同才写，未变更键不重写。
    QSettings &s = Config::instance().settings();
    const auto writeIfChanged = [&s](const QString &key, const QVariant &want) {
        if (!s.value(QStringLiteral("config/") + key).isValid()
            || s.value(QStringLiteral("config/") + key) != want)
            return QPair<QString, QVariant>(key, want);
        return QPair<QString, QVariant>();
    };

    const QString interp = sGet("imageproc/interpolate", QStringLiteral("0"));
    const QPair<QString, QVariant> interpPair = writeIfChanged(
        QStringLiteral("interpolation"),
        interp == QStringLiteral("0") ? QStringLiteral("fast")
            : interp == QStringLiteral("1") ? QStringLiteral("smooth")
                                           : QStringLiteral("lanczos"));
    // 兼容桥（翻页批次 2 更新）：旧开关键仅供降级回退旧版本时读取，运行态
    // 已改读四个独立映射键。wheel_zoom 按「两方向都在缩放位」推导，
    // middle_pan 按「中键拖动=pan」推导，与旧版语义一致。
    const QPair<QString, QVariant> wheelPair = writeIfChanged(
        QStringLiteral("wheel_zoom"),
        sGet("mouse/wheel_up", QStringLiteral("zoom_in")) == QStringLiteral("zoom_in")
            && sGet("mouse/wheel_down", QStringLiteral("zoom_out")) == QStringLiteral("zoom_out"));
    const QPair<QString, QVariant> middlePair = writeIfChanged(
        QStringLiteral("middle_pan"),
        sGet("mouse/btn_middle_drag", QStringLiteral("pan")) == QStringLiteral("pan"));

    QList<QPair<QString, QVariant>> changes;
    for (const QPair<QString, QVariant> &p : { interpPair, wheelPair, middlePair }) {
        if (!p.first.isEmpty())
            changes.append(p);
    }
    if (!changes.isEmpty())
        writeValues(changes, true, nullptr);   // 兼容桥随即时项一起重试，不丢推导值
}

void SettingsDialog::connectInstantSignals(int chkFrom, int comboFrom, int keyFrom,
                                           int mouseFrom)
{
    const auto isLive = [this](QCheckBox *cb) {
        for (const LiveCheck &item : m_liveChecks) {
            if (item.cb == cb)
                return true;
        }
        return false;
    };
    for (int i = qMax(0, chkFrom); i < m_chkBinds.size(); ++i) {
        const ChkBind &b = m_chkBinds.at(i);
        if (isLive(b.cb))
            continue;   // 即时预览项由 applyLiveCheck 统一下发 + 写盘
        connect(b.cb, &QCheckBox::toggled, this, [this, b](bool on) {
            applyInstantValue(QString::fromLatin1(b.key),
                              b.inverted ? !on : on);
            updatePendingNote();
        });
    }
    for (int i = qMax(0, comboFrom); i < m_comboBinds.size(); ++i) {
        const ComboBind &b = m_comboBinds.at(i);
        // 即时预览下拉由 applyLiveCombo 统一下发 + 写盘（失败会退回上次成功值），
        // 这里不能再挂一条「直接写盘」的信号，否则失败时配置已落盘、运行态却没变。
        bool isLive = false;
        for (const LiveCombo &item : m_liveCombos) {
            if (item.combo == b.combo) {
                isLive = true;
                break;
            }
        }
        if (isLive)
            continue;
        connect(b.combo, &QComboBox::currentIndexChanged, this, [this, b]() {
            applyInstantValue(QString::fromLatin1(b.key),
                              b.combo->currentData().toString());
            writeBridgeKeys();
        });
    }
    for (int i = qMax(0, mouseFrom); i < m_mouseRows.size(); ++i) {
        const MouseRow &r = m_mouseRows.at(i);
        auto *combo = r.combo;
        const QString key = r.key;
        connect(combo, &QComboBox::currentIndexChanged, this, [this, key, combo]() {
            applyInstantValue(key, combo->currentData().toString());
            writeBridgeKeys();
        });
    }
    // 热键改绑 / 语言只更新待保存计数，不写盘；「启用」是即时项：
    // 先写配置，再在切换点让 MainWindow 重装热键表（不能等对话框关闭）。
    for (int i = qMax(0, keyFrom); i < m_keyRows.size(); ++i) {
        const KeyRow &r = m_keyRows.at(i);
        const QString action = r.action;
        const QString cmd = r.cmd;
        // 启用列只有裸勾选框（文字在左侧「操作」列），报错文案必须用动作显示名，
        // 否则弹窗会是「「」未能即时生效」，用户看不出是哪一项。
        const QString label = r.label;
        QCheckBox *cb = r.cb;
        connect(cb, &QCheckBox::toggled, this, [this, action, cmd, label, cb](bool on) {
            if (m_loading)
                return;
            // 命令 ID 化（H1-7）：真源是 keyboard/<CMD>_enabled；旧槽位键写同一值
            // 供降级回退（旧版本只认旧键）。
            const QString key = cmd.isEmpty()
                                    ? QStringLiteral("keyboard/%1_enabled").arg(action)
                                    : QStringLiteral("keyboard/%1_enabled").arg(cmd);
            applyInstantValue(key, on);
            if (!cmd.isEmpty() && !action.isEmpty() && cmd != action) {
                applyInstantValue(QStringLiteral("keyboard/%1_enabled").arg(action), on);
            }
            // 运行态即时生效：失败时控件回退，避免「看是关、实际还能按」。
            if (MainWindow *host = qobject_cast<MainWindow *>(parentWidget())) {
                QString error;
                if (!host->applyLiveSetting(key, on, &error)) {
                    {
                        const QSignalBlocker b(cb);
                        cb->setChecked(!on);
                    }
                    applyInstantValue(key, !on);
                    QMessageBox::warning(this, tr("设置"),
                                         tr("「%1」未能即时生效：%2\n已恢复原值。")
                                             .arg(label.isEmpty() ? cb->text() : label, error));
                }
            }
        });
        connect(r.edit, &QKeySequenceEdit::keySequenceChanged, this, [this]() {
            updatePendingNote();
        });
    }
}

// ---------------------------------------------------------------------------
// 批次18：浏览页「图片文件夹 1」行（#72 输入 / #73 浏览… / #74 打开）
// 一条链路：写盘（applyInstantValue，sync 后动作期现读）→ 下发运行态
// （applyLiveSetting，失败回退不留半套）→ 行内状态行立刻说明「现在能不能用」。
// ---------------------------------------------------------------------------
void SettingsDialog::updatePhotoFolderStatus(const QString &path, bool applied)
{
    if (!m_photoFolder1Status)
        return;
    const QString p = path.trimmed();
    QString text;
    if (!applied) {
        text = tr("正在应用：停止输入 0.3 秒后立即生效（无需保存）");
    } else if (p.isEmpty()) {
        text = tr("未设置：复制到 / 移动到「图片文件夹 1」与图片转换默认目录都不会使用空路径。");
    } else {
        const QFileInfo fi(p);
        if (!fi.exists())
            text = tr("路径不存在：%1 —— 动作时不会写入文件。").arg(QDir::toNativeSeparators(p));
        else if (!fi.isDir())
            text = tr("这不是文件夹：%1 —— 请改成文件夹路径。").arg(QDir::toNativeSeparators(p));
        else
            text = tr("已即时生效，无需保存：复制到 / 移动到 1、图片转换默认目录立即使用 %1。")
                       .arg(QDir::toNativeSeparators(p));
    }
    m_photoFolder1Status->setText(text);
}

void SettingsDialog::applyPhotoFolderLive(const QString &path)
{
    if (m_loading || !m_photoFolder1)
        return;
    if (m_folderDebounce)
        m_folderDebounce->stop();
    const QString want = path.trimmed();
    const QString current = Config::instance().settings()
                                .value(QStringLiteral("config/etc/photo_folder_1"))
                                .toString().trimmed();
    if (want == current) {
        updatePhotoFolderStatus(want, true);   // 值没变：不重复写盘，只刷新状态行
        return;
    }
    MainWindow *host = qobject_cast<MainWindow *>(parentWidget());
    QString error;
    if (!host)
        error = tr("未找到主窗口，无法下发运行态。");
    if (!host || !host->applyLiveSetting(QStringLiteral("etc/photo_folder_1"), want, &error)) {
        // 运行态拒绝：输入框与配置一起回到上一次成功的值，不留半套状态。
        {
            const QSignalBlocker b(m_photoFolder1);
            m_photoFolder1->setText(current);
        }
        updatePhotoFolderStatus(current, true);
        QMessageBox::warning(this, tr("设置"),
                             tr("「图片文件夹 1」未能即时生效：%1\n已恢复原值。").arg(error));
        return;
    }
    // 即时生效 + 立刻写盘：关闭窗口（含「不保存」）也保留该值。
    applyInstantValue(QStringLiteral("etc/photo_folder_1"), want);
    updatePhotoFolderStatus(want, true);
}

void SettingsDialog::openPhotoFolderFromRow()
{
    // 1) 先把输入框当前值落定（防抖可能还没到 0.3s），保证同页「打开」立即可用。
    if (m_photoFolder1) {
        if (m_folderDebounce)
            m_folderDebounce->stop();
        applyPhotoFolderLive(m_photoFolder1->text());
    }
    // 2) 读「已生效」的配置值，而不是只拿输入框文本：写盘与运行态是同一份数据。
    const QString d = Config::instance().settings()
                          .value(QStringLiteral("config/etc/photo_folder_1"))
                          .toString().trimmed();
    if (d.isEmpty()) {
        updatePhotoFolderStatus(d, true);
        QMessageBox::warning(this, tr("打开文件夹"),
                             tr("请先填写文件夹路径，或点「浏览…」选择一个文件夹。"));
        return;
    }
    const QFileInfo fi(d);
    if (!fi.exists() || !fi.isDir()) {
        updatePhotoFolderStatus(d, true);
        QMessageBox::warning(this, tr("打开文件夹"),
                             tr("文件夹不存在：\n%1").arg(QDir::toNativeSeparators(d)));
        return;
    }
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(d))) {
        if (m_photoFolder1Status)
            m_photoFolder1Status->setText(
                tr("无法调用系统文件管理器打开：%1").arg(QDir::toNativeSeparators(d)));
        QMessageBox::warning(this, tr("打开文件夹"),
                             tr("无法调用系统文件管理器打开：\n%1")
                                 .arg(QDir::toNativeSeparators(d)));
        return;
    }
    // 成功态也留在页面上：模态提示关掉之后仍能看出「刚才那一下打开了哪个目录」。
    if (m_photoFolder1Status)
        m_photoFolder1Status->setText(
            tr("已在文件管理器中打开：%1").arg(QDir::toNativeSeparators(d)));
}

void SettingsDialog::connectPageWidgets(QWidget *page)
{
    // 页专属控件不进绑定表：在该页首次构建时连一次，只连这一页拥有的。
    const auto owns = [page](QWidget *w) {
        return w && (!page || page == w || page->isAncestorOf(w));
    };
    if (owns(m_cacheSize)) {
        // 批次04 #22：缓存大小走「下发运行态 → 写盘 → 失败回退」同一口径，
        // 不在 connectInstantSignals 之外偷偷只写配置。
        connect(m_cacheSize, &QSpinBox::valueChanged, this, [this](int v) {
            applyCacheSizeLive(v);
        });
    }
    if (owns(m_perfBudget)) {
        // #96：切档只更新「建议上限」——数值框被 setValue 触发 valueChanged 后
        // 仍走 applyCacheSizeLive，与手改同一条下发路径。之后用户再手改则覆盖本建议。
        // m_loading 守卫：回填（开窗 / 导入 / 重置）期间切档信号不能改数值框，
        // 否则「重启后手改值被建议值覆盖」——手改值必须活过任何非用户操作。
        connect(m_perfBudget, &QComboBox::currentIndexChanged, this, [this]() {
            if (m_loading || !m_cacheSize) {
                return;
            }
            const int stored = m_perfBudget->currentData().toInt();
            const PerfBudget::Tier tier = stored < 0
                ? PerfBudget::autoTierFor(DecodeService::instance().ledger().totalPhysBytes())
                : PerfBudget::Tier(qBound(0, stored, int(PerfBudget::Tier::Unlimited)));
            m_cacheSize->setValue(PerfBudget::profileFor(tier).suggestedCacheMb);
        });
    }
    if (owns(m_maxBookmarks)) {
        connect(m_maxBookmarks, &QComboBox::currentIndexChanged, this, [this]() {
            applyInstantValue(QStringLiteral("bookmark/max_bookmarks"),
                              m_maxBookmarks->currentData().toInt());
        });
    }
    if (owns(m_photoFolder1)) {
        // #72 输入即生效：每敲一个字先亮「正在应用」，停止输入 0.3s 落盘 + 下发；
        // 失焦 / 回车再兜一次（与防抖重复时会因值未变而跳过，不重复写盘）。
        if (!m_folderDebounce) {
            m_folderDebounce = new QTimer(this);
            m_folderDebounce->setSingleShot(true);
            m_folderDebounce->setInterval(300);
            connect(m_folderDebounce, &QTimer::timeout, this, [this]() {
                applyPhotoFolderLive(m_folderPendingText);
            });
        }
        connect(m_photoFolder1, &QLineEdit::textChanged, this, [this](const QString &t) {
            if (m_loading || !m_folderDebounce)
                return;
            m_folderPendingText = t;
            updatePhotoFolderStatus(t, false);
            m_folderDebounce->start();
        });
        connect(m_photoFolder1, &QLineEdit::editingFinished, this, [this]() {
            if (m_loading)
                return;
            if (m_folderDebounce)
                m_folderDebounce->stop();
            applyPhotoFolderLive(m_photoFolder1->text());
        });
        updatePhotoFolderStatus(m_photoFolder1->text(), true);
    }
    if (owns(m_photoFolder2)) {
        connect(m_photoFolder2, &QLineEdit::editingFinished, this, [this]() {
            applyInstantValue(QStringLiteral("etc/photo_folder_2"), m_photoFolder2->text());
        });
    }
    if (owns(m_editorPath)) {
        connect(m_editorPath, &QLineEdit::editingFinished, this, [this]() {
            applyInstantValue(QStringLiteral("etc/image_editor"), m_editorPath->text());
        });
    }
    if (owns(m_blurMaterial)) {
        connect(m_blurMaterial, &QCheckBox::toggled, this, [this](bool on) {
            if (m_loading)
                return;
            applyInstantValue(QStringLiteral("ui/blur_material"), on);
            UiStyle::setBlurMaterial(on);
            refreshDialogStyle();
        });
    }
    if (owns(m_language)) {
        // 批次23 #87：语言下拉在「通用」页构建处就地连接（该页不走这条懒加载路径），
        // 这里只在语言组被搬到延后构建的页时才兜底，避免重复连接。
        if (m_langStatus == nullptr) {
            connect(m_language, &QComboBox::currentIndexChanged, this, [this]() {
                applyLanguageSelection();
            });
        }
    }
    if (owns(m_gifColorBtn)) {
        syncGifColorRow();
        connect(m_gifBgCombo, &QComboBox::currentIndexChanged, this, [this]() {
            syncGifColorRow();
        });
        connect(m_gifColorBtn, &QPushButton::clicked, this, [this]() {
            const QColor c = QColorDialog::getColor(Config::instance().gifCustomColor(),
                                                    this, tr("选择 GIF 背景色"));
            if (!c.isValid())
                return;   // 取消保持原色，不写盘
            applyInstantValue(QStringLiteral("imageproc/gif_custom_color"), c.name());
            syncGifColorRow();
        });
    }
}

// ===========================================================================
// 批次23 #87/#88/#89：语言页三项即时化
// ===========================================================================

// 语言行状态行：无操作时报告「当前档位 + 实际生效语言」，有操作时由调用点覆盖。
void SettingsDialog::refreshLanguageStatus()
{
    if (!m_langStatus || m_loading)
        return;
    const QString code = m_language ? m_language->currentData().toString()
                                    : Config::instance().language();
    const QString eff = (code == QLatin1String("system"))
                            ? LangRuntime::systemLanguageCode()
                            : code;
    m_langStatus->setText(tr("当前：%1（生效语言 %2）；选择后立即生效并写入配置。")
                              .arg(LangRuntime::displayName(code),
                                   LangRuntime::displayName(eff)));
}

// #87：选中即装载 .qm → 全窗口重译 → 写 config/language。
// 任一环节失败都回滚选择与语言本身，不留「选了不变但已写盘」的假动作。
void SettingsDialog::applyLanguageSelection()
{
    if (!m_language || m_loading)
        return;
    const QString code = m_language->currentData().toString();
    const QString before = LangRuntime::Manager::instance().code();
    if (code == before) {
        refreshLanguageStatus();
        return;
    }
    const int beforeIndex = m_language->findData(before);
    const auto restoreCombo = [this, beforeIndex]() {
        const QSignalBlocker block(m_language);
        m_language->setCurrentIndex(beforeIndex >= 0 ? beforeIndex : 0);
    };

    QString error;
    if (!LangRuntime::Manager::instance().apply(code, &error)) {
        restoreCombo();
        setLanguageStatus(
            tr("已恢复为 %1：%2").arg(LangRuntime::displayName(before), error));
        return;
    }
    // 运行态先成立再落盘：写盘走唯一入口 writeValues 的非重试分支，
    // 失败时内存回滚，并把刚装上的语言切回去，配置与运行态不分叉。
    if (!writeValues({ { QStringLiteral("language"), code } }, false, &error)) {
        LangRuntime::Manager::instance().apply(before, nullptr);
        restoreCombo();
        setLanguageStatus(
            tr("配置写入失败，已恢复为 %1：%2").arg(LangRuntime::displayName(before), error));
        return;
    }
    m_langBaseline = code;
    // 这句 tr() 在新语言下求值：状态行本身就是「本页文案已即时重译」的证据。
    setLanguageStatus(tr("已切换到 %1：本页与主窗口文案已即时重译，配置已写入。")
                          .arg(LangRuntime::displayName(code)));
    updatePendingNote();
}

// 语言行状态行文案（失败 / 回退 / 成功态都由调用点给完整句子）。
void SettingsDialog::setLanguageStatus(const QString &text)
{
    if (m_langStatus)
        m_langStatus->setText(text);
}

// #89：建目录 → 交给系统文件管理器。三态（新建 / 已存在 / 创建失败）都写在行内。
void SettingsDialog::openLanguageFolderNow(QPushButton *btn)
{
    const QString dir = LangRuntime::translationsDir();
    const QString shown = QDir::toNativeSeparators(dir);
    const bool existed = QFileInfo(dir).isDir();
    if (!existed && !QDir().mkpath(dir)) {
        if (m_langFolderStatus) {
            m_langFolderStatus->setText(
                tr("创建目录失败：%1；请检查上级目录权限，或手动创建后把 .qm 放进去。")
                    .arg(shown));
        }
        if (btn)
            btn->setEnabled(true);
        return;
    }
    const bool opened = openExternalUrl(QUrl::fromLocalFile(dir));
    if (m_langFolderStatus) {
        if (opened && existed)
            m_langFolderStatus->setText(
                tr("目录已存在，已交给系统文件管理器打开：%1").arg(shown));
        else if (opened)
            m_langFolderStatus->setText(
                tr("已创建目录并交给系统文件管理器打开：%1").arg(shown));
        else if (existed)
            m_langFolderStatus->setText(
                tr("目录已存在，但系统未接受打开请求；手动访问：%1").arg(shown));
        else
            m_langFolderStatus->setText(
                tr("已创建目录，但系统未接受打开请求；手动访问：%1").arg(shown));
    }
    if (btn)
        btn->setEnabled(true);
}

// #88：发布页交给系统浏览器，行内报告「进行中 / 已请求 / 未接受」。
void SettingsDialog::openDownloadPageNow(QPushButton *btn)
{
    const QUrl url(QString::fromLatin1(kLanguagePageUrl));
    const bool opened = openExternalUrl(url);
    if (m_langDownloadStatus) {
        m_langDownloadStatus->setText(
            opened ? tr("已请求系统打开 %1，由系统浏览器接管。")
                         .arg(QString::fromLatin1(kLanguagePageUrl))
                   : tr("系统未接受打开请求，请手动访问：%1")
                         .arg(QString::fromLatin1(kLanguagePageUrl)));
    }
    if (btn)
        btn->setEnabled(true);
}

void SettingsDialog::capturePendingBaseline(int keyFrom)
{
    if (keyFrom <= 0)
        m_keyBaseline.clear();
    for (int i = qMax(0, keyFrom); i < m_keyRows.size(); ++i) {
        const KeyRow &r = m_keyRows.at(i);
        m_keyBaseline.insert(r.action,
                             r.edit->keySequence().toString(QKeySequence::PortableText));
    }
    if (m_language)
        m_langBaseline = m_language->currentData().toString();
}

QStringList SettingsDialog::pendingChangeNames() const
{
    QStringList names;
    for (const KeyRow &r : m_keyRows) {
        const QString now = r.edit->keySequence().toString(QKeySequence::PortableText);
        if (now != m_keyBaseline.value(r.action))
            names << tr("热键：%1").arg(r.label);
    }
    // 批次23 #87：界面语言已改成即时项（选中即生效并写盘），不再进待保存计数。
    return names;
}

void SettingsDialog::updatePendingNote()
{
    if (!m_footerNote)
        return;
    const QStringList names = pendingChangeNames();
    if (names.isEmpty()) {
        // 2026-11-17：没有待保存项时页脚保持空，不再常驻「即时生效」提示。
        m_footerNote->clear();
        m_footerNote->hide();
        return;
    }
    m_footerNote->setText(tr("有 %1 项待保存（%2）；关闭时会询问")
                              .arg(names.size())
                              .arg(names.join(QStringLiteral("、"))));
    m_footerNote->show();
}

// ---------------------------------------------------------------------------
// 侧栏搜索：按设置名 / 分组名 / 选项文字匹配，命中页签保留并跳转
// ---------------------------------------------------------------------------

void SettingsDialog::buildSearchIndex()
{
    m_pageSearchIndex.clear();
    m_pageSearchIndex.resize(m_pages.size());
    for (int i = 0; i < m_pages.size(); ++i)
        rebuildPageSearchIndex(i);
}

void SettingsDialog::rebuildPageSearchIndex(int index)
{
    if (index < 0 || index >= m_pages.size())
        return;
    if (m_pageSearchIndex.size() < m_pages.size())
        m_pageSearchIndex.resize(m_pages.size());
    {
        QWidget *page = m_pages.at(index);
        QStringList parts;
        for (QLabel *lab : page->findChildren<QLabel *>()) {
            const QString name = lab->objectName();
            if (name == QLatin1String("rowLabel")
                || name == QLatin1String("rowDesc")
                || name == QLatin1String("sectionTitle")
                || name == QLatin1String("pageTitle")
                || name == QLatin1String("pageDesc")
                || name == QLatin1String("pageHint")) {
                parts << lab->text();
            }
        }
        for (QComboBox *combo : page->findChildren<QComboBox *>()) {
            for (int i = 0; i < combo->count(); ++i)
                parts << combo->itemText(i);
        }
        for (QPushButton *btn : page->findChildren<QPushButton *>())
            parts << btn->text();
        // 2026-11-17 注释精简：说明搬进 tooltip 后关键词仍要被搜到，所以把设置行
        // 及其子控件的 tooltip 一并入索引（页脚 setNote 本就不在索引内）。
        for (QWidget *row : page->findChildren<QWidget *>(QStringLiteral("settingRow"))) {
            parts << row->toolTip();
            for (QWidget *w : row->findChildren<QWidget *>())
                parts << w->toolTip();
        }
        m_pageSearchIndex[index] = parts.join(QStringLiteral(" ")).toLower();
    }
}

void SettingsDialog::selectFirstVisiblePage()
{
    for (int i = 0; i < m_tabs.size(); ++i) {
        if (!m_tabs[i]->isHidden()) {
            selectPage(i);
            return;
        }
    }
}

void SettingsDialog::filterNavigation(const QString &text)
{
    const QString term = text.trimmed().toLower();
    bool any = false;
    for (int i = 0; i < m_tabs.size(); ++i) {
        const bool hit = term.isEmpty() || m_pageSearchIndex.value(i).contains(term);
        m_tabs[i]->setVisible(hit);
        any = any || hit;
    }
    if (m_searchEmpty)
        m_searchEmpty->setVisible(!term.isEmpty() && !any);
    // 当前页被过滤掉时跳到第一个命中页，避免右侧停在「无匹配」的旧页。
    if (!term.isEmpty() && any) {
        const int cur = m_stack ? m_stack->currentIndex() : 0;
        if (cur >= 0 && cur < m_tabs.size() && m_tabs[cur]->isHidden())
            selectFirstVisiblePage();
    }
}

// ---------------------------------------------------------------------------
// SET-02 即时预览会话
// ---------------------------------------------------------------------------

void SettingsDialog::connectLiveChecks(int from)
{
    for (int i = qMax(0, from); i < m_liveChecks.size(); ++i) {
        LiveCheck &item = m_liveChecks[i];
        item.lastValue = item.inverted ? !item.cb->isChecked() : item.cb->isChecked();
        connect(item.cb, &QCheckBox::toggled, this, [this, i](bool on) {
            applyLiveCheck(i, on);
        });
    }
}

void SettingsDialog::applyLiveCheck(int index, bool checked)
{
    if (m_loading || index < 0 || index >= m_liveChecks.size())
        return;
    LiveCheck &item = m_liveChecks[index];
    const bool want = item.inverted ? !checked : checked;
    if (want == item.lastValue)   // 反复切换/程序化回设：幂等，不重复下发或写盘
        return;

    const QString key = QString::fromLatin1(item.key);
    MainWindow *host = qobject_cast<MainWindow *>(parentWidget());
    QString error;
    if (!host)
        error = tr("未找到主窗口，无法下发运行态。");
    if (!host || !host->applyLiveSetting(key, want, &error)) {
        // 运行态没变 → 控件必须退回上一次成功值，避免 UI 与实际状态分叉；
        // 配置未写入，不会留下半套状态。
        const bool previousChecked = item.inverted ? !item.lastValue : item.lastValue;
        {
            const QSignalBlocker b(item.cb);
            item.cb->setChecked(previousChecked);
        }
        if (host)
            host->applyLiveSetting(key, item.lastValue, nullptr);   // 兜底：运行态回到上次成功值
        // PillToggle 的可见文字在内部标签而非 QAbstractButton::text()，用
        // accessibleName（addSwitchRow 里设为同一 label）才拿得到项名。
        const QString itemName = item.cb->accessibleName().isEmpty()
                                     ? item.cb->text() : item.cb->accessibleName();
        QMessageBox::warning(this, tr("设置"),
                             tr("「%1」未能即时生效：%2\n已恢复原值，未写入配置。")
                                 .arg(itemName, error));
        return;
    }

    // 即时生效 + 立刻写盘：关闭窗口（含「不保存」）也保留该值。
    item.lastValue = want;
    applyInstantValue(key, want);
    updateBrowseLiveNote(key, want);
    updateImageProcLiveNote(key, want ? tr("开") : tr("关"));
    // 批次05：图像处理页的开关（快帧策略等）也走页内状态行，说明「已生效 + 怎么看」。
    if (key.startsWith(QLatin1String("imageproc/")))
        updateLiveNote(key, want);
}

// ---------------------------------------------------------------------------
// 批次05 图像处理页五项：下拉即时预览 + 页内状态行 + 进入设置时的档位快照
// ---------------------------------------------------------------------------

void SettingsDialog::connectLiveCombos(int from)
{
    for (int i = qMax(0, from); i < m_liveCombos.size(); ++i) {
        LiveCombo &item = m_liveCombos[i];
        item.lastData = item.combo->currentData().toString();
        connect(item.combo, &QComboBox::currentIndexChanged, this, [this, i]() {
            if (m_loading)
                return;
            applyLiveCombo(i, m_liveCombos[i].combo->currentData().toString());
        });
    }
}

void SettingsDialog::applyLiveCombo(int index, const QString &data)
{
    if (m_loading || index < 0 || index >= m_liveCombos.size())
        return;
    LiveCombo &item = m_liveCombos[index];
    if (data == item.lastData)   // 程序化回设 / 反复选同一项：幂等
        return;

    MainWindow *host = qobject_cast<MainWindow *>(parentWidget());
    QString error;
    if (!host)
        error = tr("未找到主窗口，无法下发运行态。");
    if (!host || !host->applyLiveSetting(item.key, data, &error)) {
        // 运行态没变 → 选中项退回上次成功值；配置未写入，不留半套状态。
        const QSignalBlocker b(item.combo);
        item.combo->setCurrentIndex(item.combo->findData(item.lastData));
        if (host)
            host->applyLiveSetting(item.key, item.lastData, nullptr);
        refreshDockStyleCards();   // 阻断器下信号不触发，卡片高亮手动回刷
        QMessageBox::warning(this, tr("设置"),
                             tr("「%1」未能即时生效：%2\n已恢复原值，未写入配置。")
                                 .arg(item.name, error));
        return;
    }

    item.lastData = data;
    applyInstantValue(item.key, data);
    // 插值档的兼容桥键 config/interpolation 由运行态 setter 写；桥表其它键
    // （滚轮/中键）与本批无关，这里仍走同一入口保持一致性。
    writeBridgeKeys();
    updateLiveNote(item.key, data);
    refreshDockStyleCards();
}

// DOCK-2：按隐藏孪生下拉的当前值刷新三张预览卡的高亮 / 勾选态。
void SettingsDialog::applyDockLayout(const QStringList &keys, bool persist)
{
    if (!m_dockPreview)
        return;
    QStringList clean = keys.isEmpty() ? DockLayout::defaultOrder()
                                       : DockLayout::sanitize(keys);
    const QString joined = DockLayout::serialize(clean);
    MainWindow *host = qobject_cast<MainWindow *>(parentWidget());
    QString error;
    if (host && !host->applyLiveSetting(QStringLiteral("dock/buttons"), joined, &error)) {
        // 运行态没接受：列表退回当前生效顺序，不留半套状态。
        const QString rawBase = Config::instance().settings()
                                    .value(QStringLiteral("config/dock/buttons"), QString())
                                    .toString();
        clean = rawBase.trimmed().isEmpty() ? DockLayout::defaultOrder()
                                            : DockLayout::sanitize(rawBase);
        if (DockLayout::isDefault(clean))
            clean = DockLayout::defaultOrder();
        m_dockKeys = clean;
        static_cast<DockPreviewBar *>(m_dockPreview)->setKeys(clean);
        if (m_rebuildDockPalette)
            m_rebuildDockPalette();
        QMessageBox::warning(this, tr("设置"),
                             tr("底栏按钮布局未能即时生效：%1（已恢复原值）").arg(error));
        return;
    }
    m_dockKeys = clean;
    static_cast<DockPreviewBar *>(m_dockPreview)->setKeys(clean);
    if (m_rebuildDockPalette)
        m_rebuildDockPalette();
    if (!persist)
        return;
    if (DockLayout::isDefault(clean)) {
        // 出厂序 = 未自定义：删键，未编辑过不产生配置。
        QSettings &s = Config::instance().settings();
        s.remove(QStringLiteral("config/dock/buttons"));
        s.sync();
    } else {
        applyInstantValue(QStringLiteral("dock/buttons"), joined);
    }
}

void SettingsDialog::resetDockLayout()
{
    applyDockLayout(DockLayout::defaultOrder(), true);
}

void SettingsDialog::refreshDockStyleCards()
{
    const QString cur = m_dockStyleCombo
                            ? m_dockStyleCombo->currentData().toString()
                            : QStringLiteral("floating");
    for (QWidget *w : m_dockCards) {
        // 列表项全部为本文件内 DockStyleCard，直转即可（该类无 Q_OBJECT，不能 qobject_cast）。
        auto *card = static_cast<DockStyleCard *>(w);
        if (card)
            card->setSelected(card->key == cur);
    }
}

QLabel *SettingsDialog::addLiveNote(QWidget *page)
{
    if (!page || !page->layout())
        return nullptr;
    auto *note = new QLabel(page);
    note->setObjectName(QStringLiteral("noteLabel"));
    note->setWordWrap(true);
    note->hide();
    // 放在页面内容最上方：切换控件时即使滚动到中段，回到页首也能立刻看到结论；
    // 同时不挤压既有分组间距（插到标题之后）。
    if (auto *box = qobject_cast<QVBoxLayout *>(page->layout()))
        box->insertWidget(0, note);
    else
        page->layout()->addWidget(note);
    m_liveNotes.append(note);   // 拆页后按控件归属定位状态行用
    return note;
}

// 状态行跟着控件所在页走：按祖先关系找「这一页确实是该控件祖先」的那条。
QLabel *SettingsDialog::noteForWidget(QWidget *w) const
{
    if (!w)
        return nullptr;
    for (QLabel *note : m_liveNotes) {
        if (note && note->parentWidget() && note->parentWidget()->isAncestorOf(w))
            return note;
    }
    return nullptr;
}

QLabel *SettingsDialog::liveNoteFor(const QString &key) const
{
    // 拆页后同一个 key 的归属页可能变（插值在「渲染与画质」、快帧在「缓存与载入」、
    // GIF / 画布在「画面信息」、底栏样式在「底栏与工具栏」），一律按控件归属定位。
    QWidget *w = nullptr;
    for (const LiveCombo &item : m_liveCombos) {
        if (item.key == key) {
            w = item.combo;
            break;
        }
    }
    if (!w) {
        for (const LiveCheck &item : m_liveChecks) {
            if (key == QString::fromLatin1(item.key)) {
                w = item.cb;
                break;
            }
        }
    }
    if (QLabel *note = noteForWidget(w))
        return note;
    return m_browseLiveNote;   // 兜底：控件还没建出来时沿用旧口径
}

void SettingsDialog::updateLiveNote(const QString &key, const QVariant &value)
{
    QLabel *note = liveNoteFor(key);
    if (!note)
        return;
    // 项名与「观察前提」都取自控件自身：项名用注册时写的 name，前提用行说明
    // （descToRowTip 落在行/控件的 tooltip 上），文案不在这里另抄一份。
    QString name;
    QString premise;
    QWidget *w = nullptr;
    for (const LiveCombo &item : m_liveCombos) {
        if (item.key == key) {
            name = item.name;
            w = item.combo;
            break;
        }
    }
    if (!w) {
        for (const LiveCheck &item : m_liveChecks) {
            if (key == QString::fromLatin1(item.key)) {
                name = item.cb->accessibleName().isEmpty() ? item.cb->text()
                                                          : item.cb->accessibleName();
                w = item.cb;
                break;
            }
        }
    }
    if (!w)
        return;
    premise = w->toolTip();
    if (premise.isEmpty() && w->parentWidget())
        premise = w->parentWidget()->toolTip();
    QString valueText;
    if (value.typeId() == QMetaType::Bool)
        valueText = value.toBool() ? tr("开") : tr("关");
    else if (auto *combo = qobject_cast<QComboBox *>(w)) {
        const int idx = combo->findData(value.toString());
        valueText = idx >= 0 ? combo->itemText(idx) : value.toString();
    } else {
        valueText = value.toString();
    }
    note->setText(tr("「%1」已即时生效：%2 · %3；无需保存，按「取消」/ Esc 会回到进入设置时的状态。")
                      .arg(name, valueText, premise.isEmpty() ? tr("即时可见") : premise));
    note->show();
    // 页内状态行在页面顶部，翻到下面改控件时可能不在视野里；再补一条设置窗内的
    // 轻提示（Chrome::Toast），保证「切换即预览」当场可见。
    showSettingsToast(tr("已即时生效：%1 · %2").arg(name, valueText), true);
}

// 档位快照/比较的统一口径：优先取主窗口运行态（用户可能先按菜单改过插值档，
// 那时运行态与 ini 不同），拿不到才回落 Config getter。
static QString imgProcNormValue(MainWindow *host, const QString &key)
{
    QVariant v = host ? host->liveSettingValue(key) : QVariant();
    if (key == QLatin1String("imageproc/preview_mode")) {
        const bool on = v.isValid() ? v.toBool() : Config::instance().previewMode();
        return on ? QStringLiteral("on") : QStringLiteral("off");
    }
    if (!v.isValid()) {
        if (key == QLatin1String("imageproc/pageturn_fx"))
            return QString::number(Config::instance().pageTurnFx());
        if (key == QLatin1String("imageproc/gif_transparent"))
            return QString::number(Config::instance().gifTransparent());
        if (key == QLatin1String("imageproc/canvas_bg"))
            return Config::instance().canvasBackdrop();
        if (key == QLatin1String("dock/style"))
            return Config::instance().dockStyle();
        return QStringLiteral("1");   // interpolate：运行态默认 bicubic
    }
    if (key == QLatin1String("imageproc/interpolate"))
        return v.toString();          // liveSettingValue 已按 "0"/"1"/"2" 返回
    return v.toString();
}

void SettingsDialog::captureImgProcBaseline()
{
    MainWindow *host = qobject_cast<MainWindow *>(parentWidget());
    m_imgProcBaseline.clear();
    for (const char *key : { "imageproc/preview_mode", "imageproc/interpolate",
                             "imageproc/pageturn_fx", "imageproc/gif_transparent",
                             "imageproc/canvas_bg", "dock/style", "dock/buttons" }) {
        const QString k = QString::fromLatin1(key);
        m_imgProcBaseline.insert(k, imgProcNormValue(host, k));
    }
}

void SettingsDialog::rollbackImgProcBaseline()
{
    if (m_imgProcBaseline.isEmpty())
        return;
    MainWindow *host = qobject_cast<MainWindow *>(parentWidget());
    QList<QPair<QString, QVariant>> revert;
    if (host)
        host->setLivePreviewQuiet(true);   // 回滚不在画布上弹一次性预览
    for (auto it = m_imgProcBaseline.cbegin(); it != m_imgProcBaseline.cend(); ++it) {
        const QString key = it.key();
        const QString base = it.value().toString();
        if (imgProcNormValue(host, key) == base)
            continue;
        // 运行态先回基线（applyLiveSetting 不写盘），随后把配置写回基线值。
        const QVariant want = key == QLatin1String("imageproc/preview_mode")
                                  ? QVariant(base == QLatin1String("on"))
                                  : QVariant(base);
        if (host)
            host->applyLiveSetting(key, want, nullptr);
        revert.append({ key, want });
        // 控件与幂等值同步（页未构建过就不必同步，下次构建按配置回填）。
        for (LiveCombo &item : m_liveCombos) {
            if (item.key != key)
                continue;
            item.lastData = base;
            const QSignalBlocker b(item.combo);
            const int idx = item.combo->findData(base);
            if (idx >= 0)
                item.combo->setCurrentIndex(idx);
            break;
        }
        if (key == QLatin1String("dock/style"))
            refreshDockStyleCards();   // 阻断器下卡片高亮跟随基线回刷
        if (key == QLatin1String("dock/buttons") && m_dockPreview) {
            // 空配置 = 出厂布局：回填出厂序，不能拿 sanitize("") 的骨架当用户布局。
            QStringList baseKeys = base.trimmed().isEmpty() ? DockLayout::defaultOrder()
                                                            : DockLayout::sanitize(base);
            if (DockLayout::isDefault(baseKeys))
                baseKeys = DockLayout::defaultOrder();
            m_dockKeys = baseKeys;
            static_cast<DockPreviewBar *>(m_dockPreview)->setKeys(baseKeys);
            if (m_rebuildDockPalette)
                m_rebuildDockPalette();
        }
        for (LiveCheck &item : m_liveChecks) {
            if (key != QString::fromLatin1(item.key))
                continue;
            const bool baseBool = base == QLatin1String("on");
            item.lastValue = baseBool;
            const QSignalBlocker b(item.cb);
            item.cb->setChecked(item.inverted ? !baseBool : baseBool);
            break;
        }
    }
    if (host)
        host->setLivePreviewQuiet(false);
    if (!revert.isEmpty())
        commitValues(revert);   // 配置回到进入设置时的值（不弹窗、不整表重写）
    // 出厂序 = 未自定义：回滚到出厂序时删键，别留一个「看起来像自定义」的空串。
    if (m_imgProcBaseline.contains(QStringLiteral("dock/buttons"))
        && m_imgProcBaseline.value(QStringLiteral("dock/buttons")).toString().trimmed().isEmpty()) {
        QSettings &s = Config::instance().settings();
        s.remove(QStringLiteral("config/dock/buttons"));
        s.sync();
    }
    // 拆页后这批即时项分居「渲染与画质 / 缓存与载入 / 画面信息 / 底栏与工具栏」：
    // 回滚结论贴到全部相关页的状态行，浏览页那条保持自己的翻页口径。
    for (QLabel *note : m_liveNotes) {
        if (!note || note == m_viewLiveNote)
            continue;
        note->setText(revert.isEmpty()
                          ? tr("已关闭设置，图像处理页未保留即时改动。")
                          : tr("已放弃本次改动：图像处理页的即时项已回到进入设置时的状态。"));
        note->show();
    }
    if (m_viewLiveNote) {
        m_viewLiveNote->setText(
            revert.isEmpty() ? tr("已关闭设置，翻页效果保持进入设置时的档位。")
                             : tr("已放弃本次改动：翻页效果已回到进入设置时的档位。"));
        m_viewLiveNote->show();
    }
}

// ---------------------------------------------------------------------------
// 批次03：浏览页四项（保存缩放状态 / 文件名浮层 / 动画帧号 / 悬浮提示）
// 进入设置时快照，取消（含 Esc、✕）回滚；保存才保留。
// ---------------------------------------------------------------------------

void SettingsDialog::updateBrowseLiveNote(const QString &key, bool value)
{
    // 只在「确实注册过」的即时项上说话：找不到名字（例如程序化回设）就静默。
    QString itemName;
    QLabel *note = nullptr;
    for (const LiveCheck &item : m_liveChecks) {
        if (key != QString::fromLatin1(item.key))
            continue;
        itemName = item.cb->accessibleName().isEmpty() ? item.cb->text()
                                                      : item.cb->accessibleName();
        // 状态行跟着控件所在页走（拆页后每页各有一条），按祖先关系定位。
        note = noteForWidget(item.cb);
        break;
    }
    if (itemName.isEmpty() || !note)
        return;
    // 取消回滚只存在于浏览页四项（m_browseLiveBaseline）；其余即时项（含批次21
    // 三项）关闭即保留，写「会回到进入设置时的状态」会误导用户。
    note->setText(m_browseLiveBaseline.contains(key)
        ? tr("「%1」已即时生效：%2 · 无需保存；按「取消」/ Esc 会回到进入设置时的状态。")
              .arg(itemName, value ? tr("开") : tr("关"))
        : tr("「%1」已即时生效：%2 · 无需保存，关闭设置后保留。")
              .arg(itemName, value ? tr("开") : tr("关")));
    note->show();
}

void SettingsDialog::captureBrowseLiveBaseline()
{
    // 取值一律走 Config getter：默认值（缩放记忆 false / 浮层 false / 动画帧号 true /
    // 悬浮提示 true）只在 getter 里维护一份，不在这里再抄一遍，避免回滚写错口径。
    // 只认配置值，不依赖浏览页是否已构建（该页是延迟构建页）。
    Config &cfg = Config::instance();
    m_browseLiveBaseline.clear();
    m_browseLiveBaseline.insert(QStringLiteral("view/save_zoom_state"), cfg.saveZoomState());
    m_browseLiveBaseline.insert(QStringLiteral("view/overlay_filename"), cfg.overlayFilename());
    m_browseLiveBaseline.insert(QStringLiteral("view/show_anim_control"), cfg.showAnimControl());
    m_browseLiveBaseline.insert(QStringLiteral("view/show_tooltip"), cfg.showTooltip());
}

void SettingsDialog::rollbackBrowseLiveBaseline()
{
    if (m_browseLiveBaseline.isEmpty())
        return;
    MainWindow *host = qobject_cast<MainWindow *>(parentWidget());
    Config &cfg = Config::instance();
    // 「当前值」必须走 getter（带默认值）：ini 里没这个键时 QSettings 返回无效值，
    // 直接 toBool() 会得到 false，把「默认 true 且没写过」误判成改动、反而写一次盘。
    const auto currentOf = [&cfg](const QString &key) {
        if (key == QLatin1String("view/save_zoom_state"))
            return cfg.saveZoomState();
        if (key == QLatin1String("view/overlay_filename"))
            return cfg.overlayFilename();
        if (key == QLatin1String("view/show_anim_control"))
            return cfg.showAnimControl();
        if (key == QLatin1String("view/show_tooltip"))
            return cfg.showTooltip();
        return false;
    };
    QList<QPair<QString, QVariant>> revert;
    bool anyChanged = false;
    if (host)
        host->setLivePreviewQuiet(true);   // 回滚不应在画布上弹预览
    for (auto it = m_browseLiveBaseline.cbegin(); it != m_browseLiveBaseline.cend(); ++it) {
        const QString key = it.key();
        const bool base = it.value();
        if (currentOf(key) == base)
            continue;
        anyChanged = true;
        revert.append({ key, base });
        // 运行态与配置同源：配置先回，运行态跟着回到基线（applyLiveSetting 只读
        // 运行时状态、不写盘，两边不会二次分叉）。
        if (host)
            host->applyLiveSetting(key, base, nullptr);
        // 页已构建过才需要同步控件与幂等值（未构建的页下次构建时按配置读取）。
        for (LiveCheck &item : m_liveChecks) {
            if (key != QString::fromLatin1(item.key))
                continue;
            item.lastValue = base;
            const QSignalBlocker b(item.cb);
            item.cb->setChecked(item.inverted ? !base : base);
            break;
        }
    }
    if (host)
        host->setLivePreviewQuiet(false);
    if (!revert.isEmpty())
        commitValues(revert);   // 配置回到进入设置时的值（不弹窗、不整表重写）
    if (m_browseLiveNote) {
        m_browseLiveNote->setText(
            anyChanged ? tr("已放弃本次改动：浏览页即时项已回到进入设置时的状态。")
                       : tr("已关闭设置，未保留即时改动。"));
        m_browseLiveNote->show();
    }
}

// ---------------------------------------------------------------------------
// 批次04：图像处理页四项（#20 强锐化 / #21 缓存下一张 / #22 缓存大小；
// #23 大图顶部对齐在浏览页但按本批口径一并纳入）进入设置时快照，
// 取消（含 Esc、✕）把配置值与运行态一起回到快照，保存才保留。
// ---------------------------------------------------------------------------

void SettingsDialog::captureImageProcLiveBaseline()
{
    // 取值走 Config getter（默认值只在 getter 里维护一份：锐化 false / 预读 true /
    // 缓存 300MB / 大图对齐 true），不在设置页再抄一套默认值。
    Config &cfg = Config::instance();
    m_imageProcLiveBaseline.clear();
    m_imageProcLiveBaseline.insert(QStringLiteral("imageproc/strong_sharpen"), cfg.strongSharpen());
    m_imageProcLiveBaseline.insert(QStringLiteral("imageproc/cache_image"), cfg.cacheNextImage());
    m_imageProcLiveBaseline.insert(QStringLiteral("imageproc/cache_size_mb"), cfg.cacheSizeMb());
    m_imageProcLiveBaseline.insert(QStringLiteral("imageproc/align_top_when_large"),
                                   cfg.alignTopWhenLarge());
    // #96：性能预算档位也是即时项（切档立即写盘）。不进基线的话，「切档 → 取消」
    // 会留下「档位保留、缓存值回滚」的半状态——档位建议值和数值框必须同进同退。
    m_imageProcLiveBaseline.insert(QStringLiteral("imageproc/perf_budget"), cfg.perfBudgetTier());
    m_cacheSizeApplied = cfg.cacheSizeMb();
}

void SettingsDialog::rollbackImageProcLiveBaseline()
{
    if (m_imageProcLiveBaseline.isEmpty())
        return;
    MainWindow *host = qobject_cast<MainWindow *>(parentWidget());
    Config &cfg = Config::instance();
    const auto currentOf = [&cfg](const QString &key) -> QVariant {
        if (key == QLatin1String("imageproc/strong_sharpen"))
            return cfg.strongSharpen();
        if (key == QLatin1String("imageproc/cache_image"))
            return cfg.cacheNextImage();
        if (key == QLatin1String("imageproc/cache_size_mb"))
            return cfg.cacheSizeMb();
        if (key == QLatin1String("imageproc/align_top_when_large"))
            return cfg.alignTopWhenLarge();
        if (key == QLatin1String("imageproc/perf_budget"))
            return cfg.perfBudgetTier();
        return QVariant();
    };
    QList<QPair<QString, QVariant>> revert;
    bool anyChanged = false;
    for (auto it = m_imageProcLiveBaseline.cbegin(); it != m_imageProcLiveBaseline.cend(); ++it) {
        const QString key = it.key();
        const QVariant base = it.value();
        if (currentOf(key) == base)
            continue;
        anyChanged = true;
        revert.append({ key, base });
        // 配置与运行态同源回滚：先把运行态按基线值下发（不写盘），再统一提交配置。
        if (host)
            host->applyLiveSetting(key, base, nullptr);
        // 页构建过才需要同步控件与幂等值（未构建的页下次按配置回显）。
        if (key == QLatin1String("imageproc/cache_size_mb")) {
            m_cacheSizeApplied = base.toInt();
            if (m_cacheSize) {
                const QSignalBlocker b(m_cacheSize);
                m_cacheSize->setValue(base.toInt());
            }
            continue;
        }
        if (key == QLatin1String("imageproc/perf_budget")) {
            // 档位回滚必须挡掉 currentIndexChanged：否则联动会把数值框再改成建议值，
            // 把刚回滚的缓存大小覆盖掉，半状态依旧。
            if (m_perfBudget) {
                const int idx = m_perfBudget->findData(base.toString());
                if (idx >= 0) {
                    const QSignalBlocker b(m_perfBudget);
                    m_perfBudget->setCurrentIndex(idx);
                }
            }
            continue;
        }
        for (LiveCheck &item : m_liveChecks) {
            if (key != QString::fromLatin1(item.key))
                continue;
            item.lastValue = base.toBool();
            const QSignalBlocker b(item.cb);
            item.cb->setChecked(item.inverted ? !base.toBool() : base.toBool());
            break;
        }
    }
    if (!revert.isEmpty())
        commitValues(revert);
    // 这批四项（强锐化 / 缓存下一张 / 缓存大小 / 性能预算）拆页后分居
    // 「渲染与画质」与「缓存与载入」两页：两页的状态行都要给回滚结论。
    if (anyChanged) {
        for (QLabel *note : { m_imageProcLiveNote, m_cacheLiveNote }) {
            if (!note)
                continue;
            note->setText(
                tr("已放弃本次改动：图像处理页即时项已回到进入设置时的状态。"));
            note->show();
        }
    }
}

void SettingsDialog::updateImageProcLiveNote(const QString &key, const QString &valueText)
{
    // 拆页后这几项分居「渲染与画质」（强锐化）与「缓存与载入」（缓存 / 预读）：
    // 状态行按控件归属定位，不再写死原图像处理页那一条。
    QString itemName;
    QLabel *note = nullptr;
    for (const LiveCheck &item : m_liveChecks) {
        if (key != QString::fromLatin1(item.key))
            continue;
        itemName = item.cb->accessibleName().isEmpty() ? item.cb->text()
                                                      : item.cb->accessibleName();
        note = noteForWidget(item.cb);
        break;
    }
    if (key == QLatin1String("imageproc/cache_size_mb")) {
        itemName = tr("缓存大小");
        note = noteForWidget(m_cacheSize);
    }
    if (itemName.isEmpty() || !note)
        return;
    QString runtime;
    if (MainWindow *host = qobject_cast<MainWindow *>(parentWidget()))
        runtime = host->imageProcLiveStateDump();
    note->setText(
        tr("「%1」已即时生效：%2 · 无需保存；按「取消」/ Esc 会回到进入设置时的状态。\n"
           "运行态：%3")
            .arg(itemName, valueText, runtime));
    note->show();
}

void SettingsDialog::applyCacheSizeLive(int mb)
{
    if (m_loading || !m_cacheSize)
        return;
    const int want = qBound(64, mb, 4096);
    if (want == m_cacheSizeApplied)   // 同值回设（含回滚 setValue）：幂等，不重复下发
        return;
    MainWindow *host = qobject_cast<MainWindow *>(parentWidget());
    QString error;
    if (!host)
        error = tr("未找到主窗口，无法下发运行态。");
    if (!host || !host->applyLiveSetting(QStringLiteral("imageproc/cache_size_mb"), want, &error)) {
        // 运行态没变 → 数值框退回上一次成功值；配置没写，不留半套状态。
        {
            const QSignalBlocker b(m_cacheSize);
            m_cacheSize->setValue(m_cacheSizeApplied);
        }
        if (host)
            host->applyLiveSetting(QStringLiteral("imageproc/cache_size_mb"),
                                   m_cacheSizeApplied, nullptr);
        QMessageBox::warning(this, tr("设置"),
                             tr("「%1」未能即时生效：%2\n已恢复原值，未写入配置。")
                                 .arg(tr("缓存大小"), error));
        return;
    }
    m_cacheSizeApplied = want;
    applyInstantValue(QStringLiteral("imageproc/cache_size_mb"), want);
    updateImageProcLiveNote(QStringLiteral("imageproc/cache_size_mb"),
                            tr("%1 MB").arg(want));
}

bool SettingsDialog::onAccepted()
{
    // —— 键盘冲突检测先于一切写盘：同一键位被两个启用的动作占用（或撞上
    // 固定动作、同一动作被重复指派）→ 高亮冲突行、提示占用者、整次保存拒绝 ——
    clearKeyConflicts();
    const QString conflictMsg = keyboardConflicts();
    if (!conflictMsg.isEmpty()) {
        // 不写盘、不关闭：用户的改动留在界面上，改完可再次保存成功（P0-1）。
        QMessageBox::warning(this, tr("设置"), conflictMsg);
        return false;
    }

    // 排队中的主题切换先落运行态（写盘经 applyInstantValue 同一入口）。
    flushPendingTheme();

    // —— 只提交实际变更的键：普通即时项在变更点已经落盘，这里不再整表重写。
    // 待保存项只有热键改绑；「启用」与「界面语言」都是即时项，不在这里重复写。 ——
    QList<QPair<QString, QVariant>> changes;
    QSettings &s = Config::instance().settings();
    for (const KeyRow &r : m_keyRows) {
        // 命令 ID 化（H1-7）：主键写 config/keyboard/<CMD>_keys（QStringList，
        // 支持多键：界面只编辑第一个，其余原样保留），并置 _keys_set 表示
        // 「用户已确认过绑定」。旧槽位 _key 同步镜像主键，供降级回退旧版本。
        const QString now = r.edit->keySequence().toString(QKeySequence::PortableText);
        if (now != m_keyBaseline.value(r.action) && !r.cmd.isEmpty()) {
            QStringList next;
            if (!now.isEmpty()) {
                next.append(now);
                const QStringList existing = Config::instance().commandKeys(r.cmd);
                for (int i = 1; i < existing.size(); ++i) {
                    next.append(existing.at(i));   // 第 2..N 个键不经界面编辑，保留
                }
            }
            changes.append({ QStringLiteral("keyboard/%1_keys_set").arg(r.cmd), true });
            changes.append({ QStringLiteral("keyboard/%1_keys").arg(r.cmd), next });
            changes.append({ QStringLiteral("keyboard/%1_key").arg(r.action), now });
        } else if (now != m_keyBaseline.value(r.action)) {
            // 命令映射缺失（理论上不会发生）：退回旧键行为，不留半套数据。
            changes.append({ QStringLiteral("keyboard/%1_key").arg(r.action), now });
        }
        // 批次13：保存后热键为空的行不能留下「启用」，否则下次启动是勾着却按不动
        // 的死项（applyShortcutConfig 拿不到键就跳过）。这里按最终键位自动清勾；
        // 命令 ID 化后启用真源是 config/keyboard/<CMD>_enabled，写错槽位等于没写。
        if (now.isEmpty() && r.cb->isChecked()) {
            changes.append({ QStringLiteral("keyboard/%1_enabled")
                                 .arg(r.cmd.isEmpty() ? r.action : r.cmd),
                             false });
        }
        // 动作固定；仅当历史改绑残留的旧值与目标动作不一致时才清理一次。
        const QString actionKey = QStringLiteral("keyboard/%1_action").arg(r.action);
        const QVariant storedAction = s.value(QStringLiteral("config/") + actionKey);
        if (storedAction.isValid() && storedAction.toString() != r.action)
            changes.append({ actionKey, r.action });
    }
    // 批次23 #87：界面语言是即时项（选中即已写盘），这里不再提交语言键。
    QString error;
    // 先重试此前 sync 失败的即时项：失败则不动草稿，避免「草稿已落盘、窗口还开着」。
    if (!flushPendingWrites(&error)) {
        warnSaveFailure(error);
        return false;
    }
    // 只提交实际变更的键：普通即时项在变更点已经落盘，这里不再整表重写。
    if (!changes.isEmpty() && !commitValues(changes, &error)) {
        warnSaveFailure(error);
        return false;
    }
    return true;
}

void SettingsDialog::onReset()
{
    const int r = QMessageBox::question(this, tr("设置"), tr("是否要初始化设置？"),
                                        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (r != QMessageBox::Yes)
        return;
    // 恢复默认要覆盖所有页：延后构建的页尚未建控件，先补齐再回填，
    // 否则「重置后进某个没打开过的页，还是旧值」。
    ensureAllPagesBuilt();
    if (m_folderDebounce)
        m_folderDebounce->stop();
    m_pendingWrites.clear();
    QSettings &s = Config::instance().settings();
    s.beginGroup(QStringLiteral("config"));
    // 保留运行期窗口几何、会话及一次性迁移标记，只重置用户设置项。
    QList<QPair<QString, QVariant>> preserved;
    for (const QString &k : s.allKeys()) {
        if (k.startsWith(QLatin1String("win_"))
            || k.startsWith(QLatin1String("session_"))
            || k == QLatin1String("last_open_dir")
            || k.endsWith(QLatin1String("_migrated"))) {
            preserved.append({ k, s.value(k) });
        }
    }
    s.remove(QStringLiteral(""));
    for (const auto &kv : preserved)
        s.setValue(kv.first, kv.second);
    s.endGroup();
    m_forceSync = true;   // 直接改内存的批量变更，由关闭/后续写盘统一 sync
    loadFromConfig();
    captureImgProcBaseline();
    capturePendingBaseline(0);

    // 恢复默认同样是「即时项立即生效」：配置已清成默认值，运行态按默认值重放；
    // 热键若与进入设置时不同，进入待保存计数（关闭时会询问）；界面语言已即时项，
    // 这里按默认值（跟随系统）真的切回去，不留在重置前的语言上。
    for (int i = 0; i < m_liveChecks.size(); ++i)
        applyLiveCheck(i, m_liveChecks[i].cb->isChecked());
    if (m_language)
        applyLanguageSelection();
    applyThemePreview();
    if (m_blurMaterial) {
        UiStyle::setBlurMaterial(m_blurMaterial->isChecked());
        refreshDialogStyle();
    }
    updatePendingNote();

    // 「背景」段的两个颜色钮已随第 18 期下线；其余直接读写 config 的控件
    // 均为绑定表/专项控件，loadFromConfig() 已覆盖。
}

// ===========================================================================
// 键盘自定义（批次 D1）：冲突检测 + 验收探针
// ===========================================================================

// 高亮以整行为单位（QSS QWidget[conflict="true"]，行 widget 已开 WA_StyledBackground）
void SettingsDialog::setKeyRowConflict(int index, bool on)
{
    if (index < 0 || index >= m_keyRows.size())
        return;
    QWidget *row = m_keyRows[index].row;
    if (row->property("conflict").toBool() == on)
        return;
    row->setProperty("conflict", on);
    row->style()->unpolish(row);
    row->style()->polish(row);
    row->update();
}

void SettingsDialog::clearKeyConflicts()
{
    for (int i = 0; i < m_keyRows.size(); ++i)
        setKeyRowConflict(i, false);
}

// 实时冲突反馈：与保存前的检测同一套判定，但每次键位/勾选变化都重算一次
// （规格 §焦点与键盘状态：冲突态要指出动作与键位、键帽与行内文字标红、
// 保存按钮不可用；修正后自动清除并恢复保存）。
void SettingsDialog::refreshKeyConflictBanner()
{
    if (m_keyRows.isEmpty())
        return;
    const QString msg = keyboardConflicts();   // 内部会逐行设置 conflict 属性
    const bool has = !msg.isEmpty();

    if (m_keyBanner && m_keyBannerText) {
        m_keyBannerText->setText(msg.split(QLatin1Char('\n')).join(QStringLiteral("  ")));
        m_keyBanner->setVisible(has);
        m_keyBanner->setAccessibleName(msg);
        m_keyBanner->setAccessibleDescription(msg);
    }
    // 冲突时用红条顶替页首说明，避免两条提示叠在一起（设计图 06）。
    if (m_keyHint)
        m_keyHint->setVisible(!has);
    if (m_btnOk) {
        // 冲突时保存不可用：enabled=false 负责拦截点击/回车，颜色用控件级声明
        // 覆盖（Qt 的 QStyleSheetStyle 对运行期 :disabled 伪状态不重解析，实测
        // 对话框级 `#btnPrimary:disabled` 不生效；控件级声明优先级最高，稳）。
        m_btnOk->setEnabled(!has);
        if (has) {
            m_btnOk->setStyleSheet(QStringLiteral("color:%1;")
                                       .arg(QLatin1String(UiStyle::fluent::disabled())));
        } else {
            m_btnOk->setStyleSheet(QString());
        }
        m_btnOk->style()->unpolish(m_btnOk);
        m_btnOk->style()->polish(m_btnOk);
        m_btnOk->update();
    }
    if (m_footerNote) {
        if (has)
            m_footerNote->setText(tr("解决键位冲突后可保存。"));
        else
            updatePendingNote();
    }

    for (const KeyRow &r : m_keyRows) {
        if (!r.stateLab)
            continue;
        const bool bad = r.row->property("conflict").toBool();
        if (bad) {
            r.stateLab->setText(tr("冲突"));
            r.stateLab->setProperty("state", QStringLiteral("conflict"));
            r.stateLab->show();
        } else if (!r.stateLab->property("state").toString()
                       .compare(QLatin1String("conflict"))) {
            // 冲突解除后交还给录入态判定
            r.stateLab->setProperty("state", QString());
            r.stateLab->hide();
        }
        r.stateLab->style()->unpolish(r.stateLab);
        r.stateLab->style()->polish(r.stateLab);
    }
    refreshKeyEditingState();
}

// 批次13：该行当前是否真的挂着键。口径与 MainWindow::applyShortcutConfig 一致：
// 保存过 _key 时以保存值为准（空串 = 用户显式清空），从未保存则取出厂键位。
bool SettingsDialog::keyRowHasEffectiveKey(int index) const
{
    if (index < 0 || index >= m_keyRows.size())
        return false;
    const KeyRow &r = m_keyRows.at(index);
    const Config &cfg = Config::instance();
    QString stored = r.defHotkey;
    if (!r.cmd.isEmpty()) {
        // 命令 ID 化（H1-7）：键位真源是 config/keyboard/<CMD>_keys；用户确认过
        // 绑定（_keys_set）才以保存值为准，从未保存则仍看出厂键位。
        if (cfg.commandKeysSaved(r.cmd))
            stored = cfg.commandKeys(r.cmd).value(0);
    } else if (cfg.hasActionKey(r.action)) {
        // 命令映射缺失的降级路径：退回旧槽位键。
        stored = cfg.actionKey(r.action);
    }
    return !QKeySequence::fromString(stored, QKeySequence::PortableText).isEmpty();
}

// 「启用」可用性：行内没有可用热键时灰显并给出原因，不让用户点出一个永远
// 不响应的开关（出厂空键的幻灯片/裁剪行默认就落在这里）。
void SettingsDialog::refreshKeyRowAvail(int index)
{
    if (index < 0 || index >= m_keyRows.size())
        return;
    const KeyRow &r = m_keyRows.at(index);
    const bool hasKey = keyRowHasEffectiveKey(index);
    if (r.cb->isEnabled() != hasKey)
        r.cb->setEnabled(hasKey);
    const QString tip = hasKey
        ? tr("勾选即时生效：在热键栏按所录键即可触发，不必保存或重启")
        : tr("本行还没有热键：先在热键栏录入并保存，再启用；空热键时勾选不会生效");
    r.cb->setToolTip(tip);
    if (r.row)
        r.row->setToolTip(tip);
    refreshKeyEditingState();
}

// 录入态：只有真正持有键盘焦点的热键框显示「正在录入」，页首说明同步切换。
void SettingsDialog::refreshKeyEditingState()
{
    if (m_keyRows.isEmpty())
        return;
    bool anyEditing = false;
    for (int i = 0; i < m_keyRows.size(); ++i) {
        const KeyRow &r = m_keyRows.at(i);
        const bool editing = r.edit
            && (r.edit->hasFocus() || (r.edit->focusProxy() && r.edit->focusProxy()->hasFocus()));
        if (r.row->property("editing").toBool() != editing) {
            r.row->setProperty("editing", editing);
            r.row->style()->unpolish(r.row);
            r.row->style()->polish(r.row);
            r.row->update();
        }
        if (editing)
            anyEditing = true;
        if (!r.stateLab)
            continue;
        if (r.row->property("conflict").toBool())
            continue;   // 冲突优先，红字不被「正在录入」/「无热键」覆盖
        if (editing) {
            r.stateLab->setText(tr("正在录入"));
            r.stateLab->setProperty("state", QStringLiteral("editing"));
            r.stateLab->show();
        } else if (!keyRowHasEffectiveKey(i)) {
            // 批次13：空热键行常驻只读说明（启用已灰显，原因就在这里）。
            r.stateLab->setText(tr("无热键"));
            r.stateLab->setProperty("state", QStringLiteral("empty"));
            r.stateLab->show();
        } else {
            r.stateLab->setText(QString());
            r.stateLab->setProperty("state", QString());
            r.stateLab->hide();
        }
        r.stateLab->style()->unpolish(r.stateLab);
        r.stateLab->style()->polish(r.stateLab);
    }
    setKeyHintMode(anyEditing);
}

void SettingsDialog::setKeyHintMode(bool editing)
{
    if (!m_keyHint)
        return;
    const QString text = editing
        ? tr("按下新的组合键。Esc 清空当前热键。")
        : tr("双击热键录入，Esc 清空。勾选即时生效，改绑需保存。");
    if (m_keyHint->text() != text)
        m_keyHint->setText(text);
}

// 键盘页冲突检测（保存前调用）。生效语义与 MainWindow::applyShortcutConfig
// 一一对应，判定基准是「保存后每个动作实际会装什么键」：
//   出厂态行（启用 + 绑自身 + 键为空或等于出厂主键）= 基线，自身不参与冲突，
//   其动作按出厂完整键位表生效；其余为自定义行（将顶掉出厂键位）。
// 多个启用行指向同一动作是合法用法（第 15 期：open 行可改绑 openfolder，
// 两个槽位的键聚合到同一动作）；同一动作内部重复的键只算一次，不报冲突。
// 两类冲突（只由自定义行触发，且目标动作不同）：
//   1) 两个自定义行键位相同；
//   2) 自定义行键位撞上「仍处于出厂态的其他动作」的任何键（含 PageUp/Backspace
//      等副键）或固定动作（打印 Ctrl+P 等 13 个之外的动作）的任何键。
// 有冲突：高亮全部冲突行并返回提示文案（每条冲突一行，指出键位与冲突的两个动作）；
// 无冲突返回空串。
QString SettingsDialog::keyboardConflicts()
{
    struct RowState {
        bool enabled = false;
        QString target;
        QKeySequence key;
        bool factory = false;
    };
    QList<RowState> st;
    for (const KeyRow &r : m_keyRows) {
        RowState s;
        s.enabled = r.cb->isChecked();
        s.target = r.action;   // 动作只读，目标恒等于行自身动作
        s.key = r.edit->keySequence();
        const QKeySequence defSeq =
            QKeySequence::fromString(r.defHotkey, QKeySequence::PortableText);
        s.factory = s.enabled && s.target == r.action
                    && (s.key.isEmpty() || s.key == defSeq);
        st.append(s);
    }

    // 动作 id → 显示名（「操作」列已改只读标签，直接从行里取）
    QHash<QString, QString> labelOf;
    for (const KeyRow &r : m_keyRows) {
        labelOf.insert(r.action, r.label);
    }
    auto label = [&labelOf](const QString &id) { return labelOf.value(id, id); };
    auto rowIndexOfAction = [this](const QString &action) -> int {
        for (int i = 0; i < m_keyRows.size(); ++i) {
            if (m_keyRows[i].action == action)
                return i;
        }
        return -1;
    };

    // 占用表（显示名 → 键位列表）：仍处于出厂态的可配置动作（含副键）+ 固定动作
    QList<QPair<QString, QList<QKeySequence>>> occupied;
    QList<QString> occupiedIds;   // 与 occupied 平行；空串 = 固定动作
    if (MainWindow *mw = qobject_cast<MainWindow *>(parent())) {
        const auto factory = mw->factoryShortcutLists();
        for (auto it = factory.constBegin(); it != factory.constEnd(); ++it) {
            // 只有当该动作自己的行处于出厂态时，它的出厂键位才仍然在岗
            const int own = rowIndexOfAction(it.key());
            if (own >= 0 && st[own].factory) {
                occupied.append({ label(it.key()), it.value() });
                occupiedIds.append(it.key());
            }
        }
        QHash<QString, QList<QKeySequence>> merged;
        const auto fixedEntries = mw->fixedShortcutActions();
        for (const auto &f : fixedEntries)
            merged[f.first].append(f.second);
        for (auto it = merged.constBegin(); it != merged.constEnd(); ++it) {
            occupied.append({ it.key(), it.value() });
            occupiedIds.append(QString());
        }
    }

    QSet<int> bad;
    QStringList msgs;
    auto markBad = [&bad, &msgs](QList<int> rows, const QString &m) {
        for (int r : rows)
            bad.insert(r);
        if (!msgs.contains(m))
            msgs.append(m);
    };
    auto keyText = [](const QKeySequence &s) {
        return s.toString(QKeySequence::NativeText);
    };

    // 1) 两个已启用且已改绑的行键位相同（同目标动作内部重复由 MainWindow 聚合去重，不算冲突）
    for (int i = 0; i < st.size(); ++i) {
        if (!st[i].enabled || st[i].factory || st[i].key.isEmpty())
            continue;
        for (int j = i + 1; j < st.size(); ++j) {
            if (!st[j].enabled || st[j].factory || st[j].key.isEmpty())
                continue;
            if (st[i].target == st[j].target)
                continue;
            if (st[i].key == st[j].key)
                markBad({ i, j },
                        tr("按键「%1」冲突：『%2』与『%3』被绑到同一组合键。")
                            .arg(keyText(st[i].key), label(st[i].target),
                                 label(st[j].target)));
        }
    }
    // 2) 已启用的改绑行 vs 出厂/固定键位（停用行不占键；目标动作自己的出厂表不参与）
    for (int i = 0; i < st.size(); ++i) {
        if (!st[i].enabled || st[i].factory || st[i].key.isEmpty())
            continue;
        for (int k = 0; k < occupied.size(); ++k) {
            if (!occupiedIds[k].isEmpty() && occupiedIds[k] == st[i].target)
                continue;
            if (occupied[k].second.contains(st[i].key)) {
                // 规格：冲突的两行都要标红（键帽 + 行内文字）。占用的若是
                // 可配置动作，把它对应的行一起标记；固定动作没有行，只标自己。
                QList<int> rows{i};
                if (!occupiedIds[k].isEmpty()) {
                    const int other = rowIndexOfAction(occupiedIds[k]);
                    if (other >= 0 && other != i)
                        rows.append(other);
                }
                markBad(rows,
                        tr("按键「%1」冲突：『%2』与『%3』被绑到同一组合键。")
                            .arg(keyText(st[i].key), label(st[i].target),
                                 occupied[k].first));
            }
        }
    }

    for (int i = 0; i < st.size(); ++i)
        setKeyRowConflict(i, bad.contains(i));
    return msgs.join(QStringLiteral("\n"));
}

// —— 主题切换验收探针（--smoke settheme:<mode>）——
void SettingsDialog::probeTheme(const QString &theme)
{
    // 「主题与材质」页自 2026-11-16 起改为延后构建（首次进入才建），而设置页默认停在
    // 「通用」。探针若直接读 m_themeCombo 会是空指针、静默不执行；这里先按用户真实路径
    // 把该页建出来（下标取构造期登记的 m_themePageIndex，拆页后不再写死序号）。
    if (!m_themeCombo && m_themePageIndex >= 0)
        ensurePageBuilt(m_themePageIndex);
    if (!m_themeCombo)
        return;
    const int idx = m_themeCombo->findData(theme);
    if (idx >= 0 && idx != m_themeCombo->currentIndex())
        m_themeCombo->setCurrentIndex(idx);   // → currentIndexChanged → applyThemePreview
}

// —— 验收探针（--smoke keyconflict）——
void SettingsDialog::probeKeyConflict()
{
    // 切到键盘页，让冲突行高亮进截图（下标取构造期登记值，拆页后不再写死序号）
    selectPage(m_keyboardPageIndex);
    // 把「删除」行热键改成 Ctrl+P（固定动作「打印」的主键），走真实保存链路：
    // 应弹「Ctrl+P 已被『打印』占用」、冲突行高亮、config 不落盘。
    for (const KeyRow &r : m_keyRows) {
        if (r.action == QLatin1String("del")) {
            r.edit->setKeySequence(QKeySequence(QStringLiteral("Ctrl+P")));
            break;
        }
    }
    // 冲突提示框是 exec 阻塞的：先定时在嵌套循环里截提示框证据再关掉它
    QTimer::singleShot(600, this, [this]() {
        if (auto *mb = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
            mb->grab().save(QStringLiteral("Temp/keys-conflict-msg.png"));
            mb->close();   // exec 随之返回，保存已被阻止
        }
    });
    if (!onAccepted()) {
        // 冲突行高亮态：窗口此时未被关闭（P0-1 之前这里已被 accept() 关掉）。
        grab().save(QStringLiteral("Temp/keys-conflict-row.png"));
    }
    close();
}

// —— 验收探针（--smoke saveprompt）：关闭设置时的三选一（第 4 批弹窗验收）——
// 只造一条真实待保存草稿（键盘页「删除」改绑），随后调 reject() 走与 ✕ / Esc
// 完全同一条关闭链路；三选一框的排版顺序、角色、默认钮、初始焦点落盘，供回执取证。
void SettingsDialog::probeSavePrompt(const QString &out)
{
    selectPage(m_keyboardPageIndex);   // 键盘页：背景有真实热键行，待保存草稿可见
    for (const KeyRow &r : m_keyRows) {
        if (r.action == QLatin1String("del")) {
            // 不冲突的键位，避免先弹「占用」框把三选一挡掉
            r.edit->setKeySequence(QKeySequence(QStringLiteral("Ctrl+Alt+F12")));
            break;
        }
    }
    updatePendingNote();

    QTimer::singleShot(500, this, [this, out]() {
        auto *mb = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!mb)
            return;
        // buttons() 是加入顺序，不是视觉顺序；按 x 排序还原实际排版
        QList<QAbstractButton *> bs = mb->buttons();
        std::sort(bs.begin(), bs.end(), [](QAbstractButton *a, QAbstractButton *b) {
            return a->mapToGlobal(QPoint(0, 0)).x() < b->mapToGlobal(QPoint(0, 0)).x();
        });
        QString dump;
        QTextStream ts(&dump);
        ts << "pending=" << pendingChangeNames().join(QLatin1Char('|')) << "\n";
        ts << "msgbox=" << mb->windowTitle() << " | text=" << mb->text()
           << " | size=" << mb->width() << "x" << mb->height() << "\n";
        const QAbstractButton *def = mb->defaultButton();
        ts << "default=" << (def ? def->text() : QStringLiteral("(none)")) << "\n";
        int i = 0;
        for (QAbstractButton *b : bs) {
            auto *pb = qobject_cast<QPushButton *>(b);
            ts << "btn" << i++ << ": text=" << b->text()
               << " role=" << int(mb->buttonRole(b))
               << " default=" << (b == def ? 1 : 0)
               << " focus=" << (b->hasFocus() ? 1 : 0)
               << " enabled=" << (b->isEnabled() ? 1 : 0)
               << " obj=" << b->objectName()
               << " geom=" << b->mapToGlobal(QPoint(0, 0)).x() << ","
               << b->mapToGlobal(QPoint(0, 0)).y() << " " << b->width() << "x"
               << b->height() << "\n";
        }
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text))
            f.write(dump.toUtf8());
    });

    reject();   // 阻塞在 box.exec()：外层的 --screenshot-ui 定时器仍会在嵌套循环里触发
}

// —— 批次13 键盘页即时化验收探针（--smoke kblive:<action>+<step>…）——
// 全部走真实控件链路：点勾选 = QCheckBox::click → toggled → applyInstantValue
// （写盘）+ MainWindow::applyLiveSetting（切换点重装热键表）；录入 = 向
// QKeySequenceEdit 派发真实 QKeyEvent（与用户按键同一路径）；保存 = 保存按钮。
// 每步把「勾选 / 可用 / 行内状态 / 配置原始值 / 运行态键位表 / 待保存提示」
// 追加到 outPath，用于「设置页仍开着」的会话内取证。
void SettingsDialog::probeKeyLive(const QString &spec, const QString &outPath)
{
    const QString out = outPath.isEmpty() ? QStringLiteral("Temp/key-live-probe.txt") : outPath;
    // 失败注入（QUIKVIEW_TEST_LIVE_FAIL）与写盘失败会弹模态提示：挂自动点掉器，
    // 否则 exec 卡住、后续 dump 永远不出。截图留证。
    auto *autoOk = new QTimer(this);
    autoOk->setInterval(120);
    connect(autoOk, &QTimer::timeout, this, [this]() {
        if (auto *mb = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
            mb->grab().save(QStringLiteral("Temp/key-live-msg.png"));
            if (auto *ok = mb->button(QMessageBox::Ok))
                ok->click();
        }
    });
    autoOk->start();
    // 关窗流程要 dump 关窗后的结果，对象留到进程退出（调用方设过 WA_DeleteOnClose）。
    setAttribute(Qt::WA_DeleteOnClose, false);

    QFile::remove(out);

    const auto rowIndex = [this](const QString &action) {
        for (int i = 0; i < m_keyRows.size(); ++i) {
            if (m_keyRows.at(i).action == action)
                return i;
        }
        return -1;
    };
    MainWindow *host = qobject_cast<MainWindow *>(parentWidget());

    const auto dump = [this, out, rowIndex, host](const QString &tag, const QString &action) {
        QString text;
        QTextStream ts(&text);
        ts << "[" << tag << "]\n";
        const int i = rowIndex(action);
        if (i < 0) {
            ts << "action=" << action << " missing=1\n";
        } else {
            const KeyRow &r = m_keyRows.at(i);
            QSettings &s = Config::instance().settings();
            const Config &cfg = Config::instance();
            const QString enabledFull = QStringLiteral("config/keyboard/%1_enabled").arg(action);
            const QString keyFull = QStringLiteral("config/keyboard/%1_key").arg(action);
            const QString state = r.stateLab ? r.stateLab->property("state").toString() : QString();
            ts << "action=" << action << "\n"
               << "checked=" << (r.cb->isChecked() ? 1 : 0)
               << " cb_enabled=" << (r.cb->isEnabled() ? 1 : 0)
               << " edit=\"" << r.edit->keySequence().toString(QKeySequence::PortableText)
               << "\"\n"
               << "row_state=" << (state.isEmpty() ? QStringLiteral("-") : state)
               << " state_text=" << (r.stateLab ? r.stateLab->text() : QString()) << "\n"
               // 命令 ID 化（H1-7）后的真源：<CMD>_enabled / <CMD>_keys(_set)。
               << "cmd=" << (r.cmd.isEmpty() ? QStringLiteral("-") : r.cmd)
               << " cmd_enabled="
               << (cfg.commandEnabled(r.cmd, !r.defHotkey.isEmpty() || cfg.commandKeysSaved(r.cmd))
                       ? 1 : 0)
               << " cmd_keys_saved=" << (cfg.commandKeysSaved(r.cmd) ? 1 : 0)
               << " cmd_keys=\"" << cfg.commandKeys(r.cmd).join(QLatin1Char('|')) << "\"\n"
               // 旧槽位镜像（降级回退用），确认两份数据不打架。
               << "cfg_enabled=" << (s.value(enabledFull).toBool() ? 1 : 0)
               << " cfg_enabled_present=" << (s.contains(enabledFull) ? 1 : 0)
               << " cfg_key=\"" << s.value(keyFull).toString()
               << "\" cfg_key_present=" << (s.contains(keyFull) ? 1 : 0) << "\n"
               << "pending="
               << (m_footerNote && m_footerNote->isVisible() ? m_footerNote->text()
                                                             : QStringLiteral("-"))
               << "\n"
               << "pending_names=" << pendingChangeNames().join(QStringLiteral("|")) << "\n"
               << "runtime_slideshow=" << (host && host->slideshowRunning() ? 1 : 0) << "\n"
               // 冲突时保存按钮由 refreshKeyConflictBanner 置灰：这里把它的可用态
               // 一起记下来，「点保存被拦」既有按钮态证据、也有配置未变的证据。
               << "btn_ok_enabled=" << (m_btnOk ? (m_btnOk->isEnabled() ? 1 : 0) : -1) << "\n";
            if (host)
                ts << "keys=" << host->shortcutsReport() << "\n";
            ts << "dialog_open=" << (isVisible() ? 1 : 0) << "\n";
        }
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
            f.write(text.toUtf8());
    };

    // 三选一确认框：先按目标按钮名挂一次性点击器，再走真实 reject()。
    const auto answerBox = [this](const QString &wanted) {
        QTimer::singleShot(200, this, [this, wanted]() {
            QMessageBox *mb = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!mb)
                return;
            for (QAbstractButton *b : mb->buttons()) {
                if (b->text() == wanted) {
                    b->click();
                    return;
                }
            }
        });
    };

    // 逐步执行（每步之间留一个事件循环，保证写盘/布局/热键重装都跑完）。
    // 步骤链跨多次事件循环存活，用 shared_ptr 持有自身，避免悬空引用。
    auto runner = std::make_shared<std::function<void(int)>>();
    *runner = [this, spec, out, rowIndex, dump, answerBox, host, runner](int stepIndex) {
        const QStringList parts = spec.split(u'+');
        if (stepIndex >= parts.size()) {
            // 结束：设置页自身截图（--screenshot 抓主窗口抓不到它）。
            grab().save(QStringLiteral("Temp/key-live-settings.png"));
            return;
        }
        const QString step = parts.at(stepIndex).trimmed();
        const QString action = parts.value(0).trimmed();
        const int i = rowIndex(action);
        if (step.startsWith(QLatin1String("dump"))) {
            const QString tag = step.mid(5).isEmpty() ? QStringLiteral("dump%1").arg(stepIndex)
                                                      : step.mid(5).trimmed();
            dump(tag, action);
        } else if ((step == QLatin1String("on") || step == QLatin1String("off")) && i >= 0) {
            const bool want = step == QLatin1String("on");
            if (!m_keyRows.at(i).cb->isEnabled()) {
                QFile f(out);
                if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
                    f.write(QStringLiteral("[step%1] click_skipped=1 reason=cb_disabled\n")
                                .arg(stepIndex).toUtf8());
                }
            } else if (m_keyRows.at(i).cb->isChecked() != want) {
                m_keyRows.at(i).cb->click();   // 真实点击链路
            }
        } else if (step.startsWith(QLatin1String("record:")) && i >= 0) {
            QKeySequenceEdit *edit = m_keyRows.at(i).edit;
            const QKeySequence seq(step.mid(7).trimmed());
            if (!seq.isEmpty()) {
                edit->clear();
                edit->setFocus(Qt::OtherFocusReason);
                QApplication::processEvents();
                const int key = seq[0].toCombined();
                const Qt::KeyboardModifiers mods = Qt::KeyboardModifiers(key & Qt::KeyboardModifierMask);
                const int baseKey = (key & ~Qt::KeyboardModifierMask);
                QKeyEvent press(QEvent::KeyPress, baseKey, mods,
                                seq.toString(QKeySequence::NativeText));
                QApplication::sendEvent(edit, &press);
                QKeyEvent release(QEvent::KeyRelease, baseKey, mods);
                QApplication::sendEvent(edit, &release);
                // 结束录制（等价用户按完键后离开输入框）：QKeySequenceEdit 在焦点
                // 离开时才把草稿定稿并发 keySequenceChanged，冲突提示随之刷新。
                edit->clearFocus();
                QApplication::processEvents();
            }
        } else if (step == QLatin1String("clear") && i >= 0) {
            QKeySequenceEdit *edit = m_keyRows.at(i).edit;
            edit->setFocus(Qt::OtherFocusReason);
            QApplication::processEvents();
            QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
            QApplication::sendEvent(edit, &esc);
        } else if (step == QLatin1String("save") && m_btnOk) {
            if (!m_btnOk->isEnabled()) {
                // 冲突态下保存按钮本来就点不动：显式记下来，别让「没反应」被读成链路断。
                QFile f(out);
                if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
                    f.write(QStringLiteral("[step%1] save_skipped=1 reason=btn_disabled\n")
                                .arg(stepIndex).toUtf8());
                }
            } else {
                m_btnOk->click();   // 走 accept() → onAccepted() 唯一保存入口
            }
        } else if (step == QLatin1String("reapply") && host) {
            // 保存后按关窗同一函数重装热键表（真实关窗时由 onSettings / destroyed
            // 触发；探针里设置页对象还在，显式调一次以便同进程取证键位切换）。
            host->reapplyShortcuts();
        } else if (step.startsWith(QLatin1String("shot:"))) {
            grab().save(QStringLiteral("Temp/%1").arg(step.mid(5).trimmed()));
        } else if (step.startsWith(QLatin1String("close:"))) {
            const QString how = step.mid(6).trimmed();
            if (how == QLatin1String("discard"))
                answerBox(tr("不保存"));
            else if (how == QLatin1String("keep"))
                answerBox(tr("继续编辑"));
            else if (how == QLatin1String("save"))
                answerBox(tr("保存并关闭"));
            QMetaObject::invokeMethod(this, [this]() { reject(); }, Qt::QueuedConnection);
        }
        // QKeySequenceEdit 在「松键后 1 秒」才把录入定稿并发 keySequenceChanged，
        // 录入步之后多等一会儿再 dump，否则读到的是「正在录入」而不是定稿结果。
        const int gap = step.startsWith(QLatin1String("record:")) ? 1200 : 320;
        QTimer::singleShot(gap, this, [runner, stepIndex]() { (*runner)(stepIndex + 1); });
    };

    // 先切到键盘页（按导航文案定位，避免写死页序号）；再开始执行。
    QTimer::singleShot(350, this, [this]() {
        for (QAbstractButton *b : m_tabs) {
            if (b->text().contains(tr("键盘"))) {
                b->click();
                break;
            }
        }
    });
    QTimer::singleShot(700, this, [runner]() { (*runner)(1); });
}

// —— 批次22 即时化验收探针（--smoke etcprobe:<spec>）——
// 走真实 PillToggle::click → applyLiveCheck（下发运行态 + 写盘 + 失败回退），
// 不绕过任何链路。dump 同一会话内「控件态 / Config getter / QSettings 原始值」
// 证明写盘即被运行态读到（QSettings 单实例），且页面内控件态随切换即时更新。
void SettingsDialog::probeEtcLive(const QString &spec)
{
    const auto dump = [this](const QString &tag) {
        Config &cfg = Config::instance();
        QSettings &s = cfg.settings();
        const auto b = [&s](const char *full) { return s.value(QString::fromLatin1(full)).toBool(); };
        QString out;
        QTextStream ts(&out);
        ts << "[" << tag << "]\n";
        const struct { const char *key; const char *full; bool getter; bool checked; } rows[] = {
            { "etc/raw_thumbnail",       "config/etc/raw_thumbnail",       cfg.rawThumbnail(),       false },
            { "etc/fit_window_to_image", "config/etc/fit_window_to_image", cfg.fitWindowToImage(),   false },
            { "etc/disable_screensaver", "config/etc/disable_screensaver", cfg.disableScreensaver(), false },
        };
        for (auto &r : rows) {
            bool checked = false;
            for (PillToggle *t : findChildren<PillToggle *>())
                if (t->property("cfgKey").toString() == QLatin1String(r.key)) { checked = t->isChecked(); break; }
            ts << r.key
               << " checked=" << (checked ? "true" : "false")
               << " getter=" << (r.getter ? "true" : "false")
               << " stored=" << (b(r.full) ? "true" : "false")
               << " present=" << (s.contains(QString::fromLatin1(r.full)) ? "1" : "0") << "\n";
        }
        // 联动项 #82 noRawLoad 不被误伤：单独 dump
        ts << "etc/no_raw_load getter=" << (cfg.noRawLoad() ? "true" : "false") << "\n";
        QFile f(QStringLiteral("Temp/etc-live-probe.txt"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
            f.write(out.toUtf8());
        }
    };

    QTimer::singleShot(400, this, [this, spec, dump]() {
        // 十三页拆分后三个探针开关分居两页：先建「通用」（按图调窗 / 禁用屏保），
        // 再进「缓存与载入」（RAW 缩略图）；延后构建页首次进入才建控件。
        const auto navs = findChildren<QPushButton *>(QStringLiteral("navItem"));
        for (QPushButton *b : navs) {
            if (b->text().contains(tr("通用"))) { b->click(); break; }
        }
        QTimer::singleShot(350, this, [this, spec, dump]() {
        const auto navs2 = findChildren<QPushButton *>(QStringLiteral("navItem"));
        for (QPushButton *b : navs2) {
            if (b->text().contains(tr("缓存与载入"))) { b->click(); break; }
        }
        QTimer::singleShot(500, this, [this, spec, dump]() {
            QFile::remove(QStringLiteral("Temp/etc-live-probe.txt"));
            dump(QStringLiteral("before"));
            // spec: "key=on|off+key=on|off"（+ 分隔：--smoke 用逗号拆命令）
            const QStringList items = spec.split(u'+');
            for (const QString &item : items) {
                const int eq = item.indexOf(u'=');
                if (eq < 0) continue;
                const QString key = item.left(eq).trimmed();
                const bool want = item.mid(eq + 1).trimmed() == QLatin1String("on");
                for (PillToggle *t : findChildren<PillToggle *>()) {
                    if (t->property("cfgKey").toString() != key) continue;
                    if (t->isChecked() != want)
                        t->click();   // 真实链路：applyLiveCheck → applyLiveSetting → 写盘
                    break;
                }
            }
            QTimer::singleShot(500, this, [this, dump]() {
                dump(QStringLiteral("after"));
                // 设置页自身 grab（--screenshot 抓的是主窗口，抓不到模态设置页）
                grab().save(QStringLiteral("Temp/etc-live-settings.png"));
            });
        });
        });
    });
}

// —— 批次23 语言页三项（#87/#88/#89）验收探针（--smoke langprobe:<root>）——
// 全部走真实控件：逐档切换界面语言（含缺 .qm 的档位）、打开语言文件夹的新建 /
// 已存在 / 系统拒绝打开 / 建目录失败、下载更多语言的成功 / 失败。
// 外部打开一律走 QUIKVIEW_TEST_OPENURL 注入，不真的拉起浏览器或文件管理器；
// 目录落点由 QUIKVIEW_TEST_LANGDIR 指到 <root>/languages，取证后整目录可删。
void SettingsDialog::probeLanguageLive(const QString &root)
{
    QDir().mkpath(root);
    const QString langDir = root + QStringLiteral("/languages");
    qputenv("SOLEVIEW_TEST_LANGDIR", langDir.toLocal8Bit());
    qputenv("SOLEVIEW_TEST_LANG_EXTRA", "1");
    const QString logPath = root + QStringLiteral("/lang-live-probe.txt");
    QFile::remove(logPath);

    const auto append = [logPath](const QString &line) {
        QFile f(logPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
            f.write(line.toUtf8());
    };
    MainWindow *host = qobject_cast<MainWindow *>(parentWidget());

    // 缺 .qm 的档位必须在构建下拉时就存在（populateLanguageCombo 已跑过），
    // 探针自己补一条只存在于本次取证的下拉项，用来走真实选中链路验证回退。
    if (m_language && m_language->findData(QStringLiteral("it_IT")) < 0)
        m_language->addItem(QStringLiteral("Italiano"), QStringLiteral("it_IT"));

    // 语言页那一段的标题文字与侧栏导航文字，用来证明「本页 / 主窗口已重译」。
    const auto sectionTitle = [this]() -> QString {
        QWidget *w = m_language;
        while (w && w->objectName() != QLatin1String("pageSection"))
            w = w->parentWidget();
        if (!w)
            return QStringLiteral("-");
        for (QLabel *lab : w->findChildren<QLabel *>(QStringLiteral("sectionTitle")))
            return lab->text();
        return QStringLiteral("-");
    };
    const auto navTexts = [this]() -> QString {
        QStringList out;
        for (QPushButton *b : findChildren<QPushButton *>(QStringLiteral("navItem")))
            out << b->text();
        return out.join(QLatin1Char('|'));
    };

    const auto dump = [this, append, host, sectionTitle, navTexts, langDir](const QString &tag) {
        QSettings &s = Config::instance().settings();
        append(QStringLiteral("[%1] request=%2 effective=%3 hasQm=%4 combo=%5 stored=%6 "
                              "present=%7\n")
                   .arg(tag, LangRuntime::Manager::instance().code(),
                        LangRuntime::Manager::instance().effectiveCode(),
                        LangRuntime::Manager::instance().hasQm() ? QStringLiteral("1")
                                                                : QStringLiteral("0"),
                        m_language ? m_language->currentData().toString() : QStringLiteral("-"),
                        s.value(QStringLiteral("config/language")).toString(),
                        s.contains(QStringLiteral("config/language")) ? QStringLiteral("1")
                                                                     : QStringLiteral("0"))
               + QStringLiteral("    section=%1\n    nav=%2\n    status_lang=%3\n"
                                "    status_folder=%4\n    status_download=%5\n"
                                "    win_title=%6\n    dir=%7 exists=%8\n")
                     .arg(sectionTitle(), navTexts(),
                          m_langStatus ? m_langStatus->text() : QStringLiteral("-"),
                          m_langFolderStatus ? m_langFolderStatus->text() : QStringLiteral("-"),
                          m_langDownloadStatus ? m_langDownloadStatus->text()
                                               : QStringLiteral("-"),
                          host ? host->windowTitle() : QStringLiteral("-"),
                          QDir::toNativeSeparators(langDir),
                          QFileInfo(langDir).isDir() ? QStringLiteral("1")
                                                     : QStringLiteral("0")));
    };
    const auto grabPage = [this, root, append](const QString &name) {
        const bool ok = grab().save(root + QLatin1Char('/') + name);
        append(QStringLiteral("[shot] %1 ok=%2\n").arg(name, ok ? QStringLiteral("1")
                                                                : QStringLiteral("0")));
    };
    const auto grabMain = [host, root, append](const QString &name) {
        if (!host)
            return;
        const bool ok = host->grab().save(root + QLatin1Char('/') + name);
        append(QStringLiteral("[shot] %1 ok=%2\n").arg(name, ok ? QStringLiteral("1")
                                                                : QStringLiteral("0")));
    };
    // 语言组在「通用」页尾部，滚到底才能把 #88/#89 两行与三条状态行一起截进画面。
    const auto scrollBottom = [this]() {
        auto *page = qobject_cast<QScrollArea *>(m_stack->currentWidget());
        if (page && page->verticalScrollBar())
            page->verticalScrollBar()->setValue(page->verticalScrollBar()->maximum());
    };
    const auto pick = [this](const QString &code) {
        const int idx = m_language ? m_language->findData(code) : -1;
        if (idx >= 0)
            m_language->setCurrentIndex(idx);
    };
    const auto clickBtn = [this](const QString &objectName) {
        if (auto *b = findChild<QPushButton *>(objectName)) {
            if (b->isEnabled())
                b->click();
        }
    };

    auto *steps = new QList<std::function<void()>>;
    steps->append([this]() {
        for (QPushButton *b : findChildren<QPushButton *>(QStringLiteral("navItem"))) {
            b->click();
            break;   // 第一页就是「通用」，语言组在这一页
        }
    });
    steps->append([dump, grabPage, grabMain]() {
        dump(QStringLiteral("initial"));
        grabPage(QStringLiteral("00-initial.png"));
        grabMain(QStringLiteral("00-main-initial.png"));
    });
    steps->append([pick]() { pick(QStringLiteral("en_US")); });
    steps->append([dump, grabPage, grabMain]() {
        dump(QStringLiteral("en"));
        grabPage(QStringLiteral("01-en.png"));
        grabMain(QStringLiteral("01-main-en.png"));
    });
    steps->append([pick]() { pick(QStringLiteral("ja_JP")); });
    steps->append([dump, grabPage]() {
        dump(QStringLiteral("ja"));
        grabPage(QStringLiteral("02-ja.png"));
    });
    steps->append([pick]() { pick(QStringLiteral("system")); });
    steps->append([dump, grabPage]() {
        dump(QStringLiteral("system"));
        grabPage(QStringLiteral("03-system.png"));
    });
    // 缺 .qm 档（it_IT）→ 应回退到上一档并当场说明原因，不留「选了不变」。
    steps->append([pick]() { pick(QStringLiteral("it_IT")); });
    steps->append([dump, grabPage]() {
        dump(QStringLiteral("missing-qm"));
        grabPage(QStringLiteral("04-missing-qm.png"));
    });
    steps->append([pick]() { pick(QStringLiteral("zh_CN")); });
    steps->append([dump, grabPage]() {
        dump(QStringLiteral("zh"));
        grabPage(QStringLiteral("05-zh.png"));
    });
    // #89 打开语言文件夹：新建 → 已存在 → 系统拒绝打开 → 建目录失败。
    steps->append([scrollBottom]() { scrollBottom(); });
    steps->append([]() { qputenv("SOLEVIEW_TEST_OPENURL", "ok"); });
    steps->append([clickBtn]() { clickBtn(QStringLiteral("langFolderBtn")); });
    steps->append([dump, grabPage]() {
        dump(QStringLiteral("folder-new"));
        grabPage(QStringLiteral("06-folder-new.png"));
    });
    steps->append([clickBtn]() { clickBtn(QStringLiteral("langFolderBtn")); });
    steps->append([dump, grabPage]() {
        dump(QStringLiteral("folder-exists"));
        grabPage(QStringLiteral("07-folder-exists.png"));
    });
    steps->append([]() { qputenv("SOLEVIEW_TEST_OPENURL", "fail"); });
    steps->append([clickBtn]() { clickBtn(QStringLiteral("langFolderBtn")); });
    steps->append([dump, grabPage]() {
        dump(QStringLiteral("folder-open-refused"));
        grabPage(QStringLiteral("08-folder-open-refused.png"));
    });
    steps->append([]() {
        // 不存在的盘符：mkpath 必然失败，验证「创建失败」这一态。
        qputenv("SOLEVIEW_TEST_LANGDIR", "Z:/soleview-probe-no-drive/translations");
    });
    steps->append([clickBtn]() { clickBtn(QStringLiteral("langFolderBtn")); });
    steps->append([dump, grabPage]() {
        dump(QStringLiteral("folder-mkdir-failed"));
        grabPage(QStringLiteral("09-folder-mkdir-failed.png"));
    });
    // #88 下载更多语言：成功 / 失败两态。
    steps->append([langDir]() {
        qputenv("SOLEVIEW_TEST_LANGDIR", langDir.toLocal8Bit());
        qputenv("SOLEVIEW_TEST_OPENURL", "ok");
    });
    steps->append([clickBtn]() { clickBtn(QStringLiteral("langDownloadBtn")); });
    steps->append([dump, grabPage]() {
        dump(QStringLiteral("download-ok"));
        grabPage(QStringLiteral("10-download-ok.png"));
    });
    steps->append([]() { qputenv("SOLEVIEW_TEST_OPENURL", "fail"); });
    steps->append([clickBtn]() { clickBtn(QStringLiteral("langDownloadBtn")); });
    steps->append([dump, grabPage]() {
        dump(QStringLiteral("download-refused"));
        grabPage(QStringLiteral("11-download-refused.png"));
    });
    steps->append([dump, grabMain]() {
        dump(QStringLiteral("final"));
        grabMain(QStringLiteral("12-main-final.png"));
    });
    steps->append([this]() { close(); });

    auto *runner = new QTimer(this);
    auto *idx = new int(0);
    runner->setInterval(700);
    connect(runner, &QTimer::timeout, this, [runner, idx, steps]() {
        if (*idx >= steps->size()) {
            runner->stop();
            runner->deleteLater();
            delete steps;
            delete idx;
            return;
        }
        (*steps)[(*idx)++]();
    });
    runner->start();
}

// —— 批次18 验收探针（--smoke folderprobe:<root>）——
// 全部走真实控件链路：输入框 textChanged → 300ms 防抖 → applyPhotoFolderLive
// （applyLiveSetting 下发 + applyInstantValue 写盘 + 行内状态行）；「浏览…」回填同一条；
// 「打开」读已生效的配置值。root 由调用方给独立临时目录，样本图与落点都在里面。
void SettingsDialog::probeFolderLive(const QString &root)
{
    QDir().mkpath(root);
    const QString dirA = root + QStringLiteral("/valid-a");
    const QString dirB = root + QStringLiteral("/valid-b");
    QDir().mkpath(dirA);
    QDir().mkpath(dirB);
    const QString missing = root + QStringLiteral("/missing");
    const QString logPath = root + QStringLiteral("/folder1-live-probe.txt");
    const QString sample = root + QStringLiteral("/sample.png");
    {
        QImage img(24, 24, QImage::Format_ARGB32);
        img.fill(QColor(198, 120, 48));
        img.save(sample);
    }
    QFile::remove(logPath);

    // 兜底截图位：任何非预期模态（例如失败注入下的「未能即时生效」）都留一张图。
    m_probeModalShot = root + QStringLiteral("/99-modal.png");

    const auto append = [logPath](const QString &line) {
        QFile f(logPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
            f.write(line.toUtf8());
    };

    MainWindow *host = qobject_cast<MainWindow *>(parentWidget());
    if (host)
        host->openFileFitting(sample);   // 真实打开一张图，下面的复制动作才有源文件

    // 模态提示（空 / 不存在两态）：先截图再关掉，避免 exec 把后续步骤卡死。
    auto *autoOk = new QTimer(this);
    autoOk->setInterval(150);
    connect(autoOk, &QTimer::timeout, this, [this]() {
        if (auto *mb = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
            if (!m_probeModalShot.isEmpty())
                mb->grab().save(m_probeModalShot);
            mb->close();
        }
    });
    autoOk->start();

    const auto dump = [this, append](const QString &tag) {
        QSettings &s = Config::instance().settings();
        const QString key = QStringLiteral("config/etc/photo_folder_1");
        const QString line =
            QStringLiteral("[%1] edit=%2 stored=%3 present=%4 status=%5\n")
                .arg(tag,
                     m_photoFolder1 ? m_photoFolder1->text() : QStringLiteral("-"),
                     s.value(key).toString(),
                     s.contains(key) ? QStringLiteral("1") : QStringLiteral("0"),
                     m_photoFolder1Status ? m_photoFolder1Status->text()
                                         : QStringLiteral("-"));
        append(line);
    };
    // 复制动作走菜单同一实现（transferCurrentToFolder 现读 config），落点即运行态证据。
    const auto copyCheck = [host, append](const QString &tag) {
        QString dest;
        QString error;
        const bool ok = host ? host->transferCurrentToFolder(
                                   QStringLiteral("config/etc/photo_folder_1"), false, &dest, &error)
                             : false;
        append(QStringLiteral("[%1] copy_ok=%2 dest=%3 dest_exists=%4 error=%5\n")
                   .arg(tag, ok ? QStringLiteral("1") : QStringLiteral("0"), dest,
                        (!dest.isEmpty() && QFileInfo::exists(dest)) ? QStringLiteral("1")
                                                                     : QStringLiteral("0"),
                        error));
    };
    const auto grabPage = [this, root, append](const QString &name) {
        const bool ok = grab().save(root + QLatin1Char('/') + name);
        append(QStringLiteral("[shot] %1 ok=%2\n")
                   .arg(name, ok ? QStringLiteral("1") : QStringLiteral("0")));
    };
    // 顺序步骤（每 700ms 一步，走真实控件；模态提示由上面的定时器收掉）。
    auto *steps = new QList<std::function<void()>>;
    steps->append([this]() {
        for (QPushButton *b : findChildren<QPushButton *>(QStringLiteral("navItem")))
            if (b->text().contains(tr("浏览"))) { b->click(); break; }
    });
    steps->append([dump, grabPage]() { dump(QStringLiteral("initial")); grabPage(QStringLiteral("00-initial.png")); });
    steps->append([this, missing]() { m_photoFolder1->setText(missing); });
    steps->append([dump, copyCheck, grabPage]() {
        dump(QStringLiteral("invalid-typed"));
        copyCheck(QStringLiteral("invalid"));
        grabPage(QStringLiteral("01-invalid.png"));
    });
    steps->append([this]() { m_photoFolder1->setText(QString()); });
    steps->append([dump, copyCheck, grabPage]() {
        dump(QStringLiteral("empty"));
        copyCheck(QStringLiteral("empty"));
        grabPage(QStringLiteral("02-empty.png"));
    });
    steps->append([this, dirA]() { m_photoFolder1->setText(dirA); });
    steps->append([dump, copyCheck, grabPage]() {
        dump(QStringLiteral("valid-a"));
        copyCheck(QStringLiteral("valid-a"));
        grabPage(QStringLiteral("03-valid-a.png"));
    });
    steps->append([this, dirB]() { m_photoFolder1->setText(dirB); });
    steps->append([dump, copyCheck, grabPage]() {
        dump(QStringLiteral("valid-b"));
        copyCheck(QStringLiteral("valid-b"));
        grabPage(QStringLiteral("04-valid-b.png"));
    });
    steps->append([this, root]() {
        m_photoFolder1->setText(QString());
        m_probeModalShot = root + QStringLiteral("/05-open-empty.png");
        for (QPushButton *b : m_photoFolder1->parentWidget()->findChildren<QPushButton *>())
            if (b->text() == tr("打开")) { b->click(); break; }
    });
    steps->append([dump]() { dump(QStringLiteral("open-empty")); });
    steps->append([this, root, missing]() {
        m_probeModalShot = root + QStringLiteral("/06-open-missing.png");
        m_photoFolder1->setText(missing);
        QTimer::singleShot(250, this, [this]() {
            for (QPushButton *b : m_photoFolder1->parentWidget()->findChildren<QPushButton *>())
                if (b->text() == tr("打开")) { b->click(); break; }
        });
    });
    steps->append([dump]() { dump(QStringLiteral("open-missing")); });
    steps->append([this, root, dirA]() {
        m_probeModalShot = root + QStringLiteral("/07-open-valid.png");
        m_photoFolder1->setText(dirA);
        QTimer::singleShot(250, this, [this]() {
            for (QPushButton *b : m_photoFolder1->parentWidget()->findChildren<QPushButton *>())
                if (b->text() == tr("打开")) { b->click(); break; }
        });
    });
    steps->append([dump, grabPage]() {
        dump(QStringLiteral("open-valid"));
        grabPage(QStringLiteral("08-final.png"));
    });
    steps->append([this]() { close(); });

    auto *runner = new QTimer(this);
    auto *idx = new int(0);
    runner->setInterval(700);
    connect(runner, &QTimer::timeout, this, [runner, idx, steps]() {
        if (*idx >= steps->size()) {
            runner->stop();
            runner->deleteLater();
            delete steps;
            delete idx;
            return;
        }
        (*steps)[(*idx)++]();
    });
    runner->start();
}

// —— 新进程读回探针（--smoke folderrestore:<root>）——
void SettingsDialog::probeFolderRestore(const QString &root)
{
    QDir().mkpath(root);
    auto *timer = new QTimer(this);
    timer->setSingleShot(true);
    timer->setInterval(900);
    connect(timer, &QTimer::timeout, this, [this, root]() {
        for (QPushButton *b : findChildren<QPushButton *>(QStringLiteral("navItem")))
            if (b->text().contains(tr("浏览"))) { b->click(); break; }
        QTimer::singleShot(600, this, [this, root]() {
            QSettings &s = Config::instance().settings();
            const QString key = QStringLiteral("config/etc/photo_folder_1");
            QFile f(root + QStringLiteral("/folder1-restore.txt"));
            if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream ts(&f);
                ts << "edit=" << (m_photoFolder1 ? m_photoFolder1->text() : QStringLiteral("-"))
                   << " stored=" << s.value(key).toString()
                   << " present=" << (s.contains(key) ? 1 : 0)
                   << " status=" << (m_photoFolder1Status ? m_photoFolder1Status->text()
                                                          : QStringLiteral("-"))
                   << "\n";
            }
            grab().save(root + QStringLiteral("/09-restore.png"));
            close();
        });
    });
    timer->start();
}

// —— 批次21 即时化验收探针（--smoke batch21probe:<mode>[:<arg>]）——
// 全部走真实链路：PillToggle::click → applyLiveCheck → MainWindow::applyLiveSetting
// → writeValues 写盘。dump 的是「控件态 / Config getter / QSettings 原始值 / 页面内
// 状态行 / 主窗口目录列表与实际上屏结果」，用来证明切换那一刻就生效，而不是只看 ini。
void SettingsDialog::probeBatch21(const QString &spec)
{
    QString dir = qEnvironmentVariable("SOLEVIEW_B21_PROBE_DIR");
    if (dir.isEmpty())
        dir = qEnvironmentVariable("QUIKVIEW_B21_PROBE_DIR", QStringLiteral("Temp"));
    QDir().mkpath(dir);
    const QString logPath = dir + QStringLiteral("/batch21-probe.txt");
    const QString mode = spec.section(u':', 0, 0).trimmed();
    const QString arg = spec.section(u':', 1).trimmed();

    auto dump = [this, logPath](const QString &tag) {
        Config &cfg = Config::instance();
        QSettings &s = cfg.settings();
        QString out;
        QTextStream ts(&out);
        ts << "[" << tag << "]\n";
        const struct { const char *key; const char *full; bool getter; } rows[] = {
            { "etc/pageturn_wav",      "config/etc/pageturn_wav",      cfg.pageturnWav() },
            { "etc/no_raw_load",       "config/etc/no_raw_load",       cfg.noRawLoad() },
            { "etc/skip_raw_when_jpg", "config/etc/skip_raw_when_jpg", cfg.skipRawWhenJpg() },
        };
        for (auto &r : rows) {
            bool checked = false;
            for (PillToggle *t : findChildren<PillToggle *>())
                if (t->property("cfgKey").toString() == QLatin1String(r.key)) {
                    checked = t->isChecked();
                    break;
                }
            ts << r.key
               << " checked=" << (checked ? "true" : "false")
               << " getter=" << (r.getter ? "true" : "false")
               << " stored=" << (s.value(QString::fromLatin1(r.full)).toBool() ? "true" : "false")
               << " present=" << (s.contains(QString::fromLatin1(r.full)) ? 1 : 0) << "\n";
        }
        const auto noteOf = [](QLabel *l) {
            return l && l->isVisible() ? l->text() : QStringLiteral("(hidden)");
        };
        ts << "note.view=\"" << noteOf(m_viewLiveNote) << "\"\n";
        ts << "note.appearance=\"" << noteOf(m_browseLiveNote) << "\"\n";
        ts << "note.imageproc=\"" << noteOf(m_imageProcLiveNote) << "\"\n";
        ts << "dialogVisible=" << (isVisible() ? 1 : 0) << "\n";
        if (MainWindow *host = qobject_cast<MainWindow *>(parentWidget()))
            ts << "runtime " << host->batch21RuntimeDump();
        QFile f(logPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
            f.write(out.toUtf8());
    };

    const auto navTo = [this](const QString &pageName) {
        for (QPushButton *b : findChildren<QPushButton *>(QStringLiteral("navItem")))
            if (b->text().contains(pageName)) { b->click(); return; }
    };
    const auto clickToggle = [this](const QString &key, bool want) {
        for (PillToggle *t : findChildren<PillToggle *>()) {
            if (t->property("cfgKey").toString() != key)
                continue;
            if (t->isChecked() != want)
                t->click();
            return;
        }
    };
    const auto shot = [this, dir](const QString &name) {
        grab().save(dir + QLatin1Char('/') + name + QStringLiteral(".png"));
    };

    // 失败注入时 applyLiveCheck 会弹模态警告：自动点掉，否则后面的步骤永远不跑。
    auto *autoOk = new QTimer(this);
    autoOk->setInterval(120);
    connect(autoOk, &QTimer::timeout, this, [this, dir]() {
        if (auto *mb = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
            mb->grab().save(dir + QStringLiteral("/batch21-fail.png"));
            if (auto *ok = mb->button(QMessageBox::Ok))
                ok->click();
        }
    });
    autoOk->start();

    struct Step { int delay; std::function<void()> fn; };
    QList<Step> steps;

    if (mode == QLatin1String("g81")) {
        steps << Step{ 500, [navTo]() { navTo(tr("浏览")); } };
        steps << Step{ 600, [dump]() { dump(QStringLiteral("g81-before")); } };
        steps << Step{ 300, [clickToggle, dump]() {
            clickToggle(QStringLiteral("etc/pageturn_wav"), true);
            dump(QStringLiteral("g81-click-on"));
        } };
        steps << Step{ 700, [dump]() { dump(QStringLiteral("g81-on-settled")); } };
        // 真实翻页（主窗口仍可交互，设置页是非模态）：开态两次 next 应各留一条
        // playret=1；关态再 next 一次应留 called=0，正反对照才算证据。
        steps << Step{ 300, [this]() {
            if (MainWindow *host = qobject_cast<MainWindow *>(parentWidget()))
                host->runSmokeCommand(QStringLiteral("next"));
        } };
        steps << Step{ 500, [this]() {
            if (MainWindow *host = qobject_cast<MainWindow *>(parentWidget()))
                host->runSmokeCommand(QStringLiteral("next"));
        } };
        steps << Step{ 700, [dump]() { dump(QStringLiteral("g81-played")); } };
        steps << Step{ 200, [shot]() { shot(QStringLiteral("g81-on")); } };
        steps << Step{ 500, [clickToggle, dump]() {
            clickToggle(QStringLiteral("etc/pageturn_wav"), false);
            dump(QStringLiteral("g81-click-off"));
        } };
        steps << Step{ 700, [dump]() { dump(QStringLiteral("g81-off-settled")); } };
        steps << Step{ 300, [this]() {
            if (MainWindow *host = qobject_cast<MainWindow *>(parentWidget()))
                host->runSmokeCommand(QStringLiteral("next"));
        } };
        steps << Step{ 900, [dump]() { dump(QStringLiteral("g81-muted")); } };
        steps << Step{ 200, [shot]() { shot(QStringLiteral("g81-off")); } };
    } else if (mode == QLatin1String("g82")) {
        steps << Step{ 500, [navTo]() { navTo(tr("缓存与载入")); } };
        steps << Step{ 600, [dump]() { dump(QStringLiteral("g82-before")); } };
        steps << Step{ 300, [clickToggle, dump]() {
            clickToggle(QStringLiteral("etc/no_raw_load"), true);
            dump(QStringLiteral("g82-click-on"));
        } };
        steps << Step{ 600, [shot]() { shot(QStringLiteral("g82-on")); } };
        steps << Step{ 300, [this, arg, dump]() {
            if (MainWindow *host = qobject_cast<MainWindow *>(parentWidget())) {
                host->openFile(arg);
                dump(QStringLiteral("g82-open-raw-blocked-requested"));
            }
        } };
        steps << Step{ 2000, [dump]() { dump(QStringLiteral("g82-open-raw-blocked")); } };
        steps << Step{ 300, [clickToggle, dump]() {
            clickToggle(QStringLiteral("etc/no_raw_load"), false);
            dump(QStringLiteral("g82-click-off"));
        } };
        steps << Step{ 600, [this, arg, dump]() {
            if (MainWindow *host = qobject_cast<MainWindow *>(parentWidget()))
                host->openFile(arg);
            dump(QStringLiteral("g82-open-raw-allowed-requested"));
        } };
        steps << Step{ 2500, [dump]() { dump(QStringLiteral("g82-open-raw-allowed")); } };
        steps << Step{ 300, [shot]() { shot(QStringLiteral("g82-off")); } };
    } else if (mode == QLatin1String("g83")) {
        steps << Step{ 500, [navTo]() { navTo(tr("缓存与载入")); } };
        steps << Step{ 600, [dump]() { dump(QStringLiteral("g83-before")); } };
        steps << Step{ 300, [clickToggle, dump]() {
            clickToggle(QStringLiteral("etc/skip_raw_when_jpg"), false);
            dump(QStringLiteral("g83-click-off-immediate"));
        } };
        steps << Step{ 1600, [dump]() { dump(QStringLiteral("g83-off-settled")); } };
        steps << Step{ 200, [shot]() { shot(QStringLiteral("g83-off")); } };
        steps << Step{ 500, [clickToggle, dump]() {
            clickToggle(QStringLiteral("etc/skip_raw_when_jpg"), true);
            dump(QStringLiteral("g83-click-on-immediate"));
        } };
        steps << Step{ 1600, [dump]() { dump(QStringLiteral("g83-on-settled")); } };
        steps << Step{ 200, [shot]() { shot(QStringLiteral("g83-on")); } };
    } else if (mode == QLatin1String("close")) {
        steps << Step{ 500, [navTo]() { navTo(tr("浏览")); } };
        steps << Step{ 500, [clickToggle]() {
            clickToggle(QStringLiteral("etc/pageturn_wav"), true);
        } };
        steps << Step{ 400, [navTo]() { navTo(tr("缓存与载入")); } };
        steps << Step{ 500, [clickToggle, dump]() {
            clickToggle(QStringLiteral("etc/no_raw_load"), true);
            clickToggle(QStringLiteral("etc/skip_raw_when_jpg"), false);
            dump(QStringLiteral("close-before"));
        } };
        steps << Step{ 700, [this, arg, dump]() {
            if (arg == QLatin1String("cancel")) {
                for (QPushButton *b : findChildren<QPushButton *>())
                    if (b->text() == tr("取消")) { b->click(); break; }
            } else if (arg == QLatin1String("esc")) {
                QKeyEvent ev(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                QApplication::sendEvent(this, &ev);
            } else if (arg == QLatin1String("x")) {
                close();
            } else if (m_btnOk) {
                m_btnOk->click();
            }
            dump(QStringLiteral("close-after-") + arg);
        } };
    }

    if (steps.isEmpty()) {
        autoOk->stop();
        return;
    }
    // reject / accept 会关窗；探针要在关窗之后继续 dump，所以不能随 close 销毁。
    setAttribute(Qt::WA_DeleteOnClose, false);

    auto queue = std::make_shared<QList<Step>>(steps);
    auto cursor = std::make_shared<int>(0);
    auto runner = std::make_shared<std::function<void()>>();
    *runner = [this, queue, cursor, runner, autoOk]() {
        if (*cursor >= queue->size()) {
            autoOk->stop();
            return;
        }
        const Step step = queue->at(*cursor);
        ++*cursor;
        QTimer::singleShot(step.delay, this, [step, runner]() {
            step.fn();
            (*runner)();
        });
    };
    (*runner)();
}

// —— 验收探针（--smoke viewprobe / viewcancel / vievesc / viewclose / viewsave，
//    见 MainWindow::runSmokeCommand）——
// spec: "key=on+key=off"（+ 分隔：--smoke 用逗号拆命令）。每切换一项立刻 dump
// 一次（tag = step:<key>=<on|off>），最后 dump after / 截图 / 按 closeMode 走
// 真实关闭链路，再 dump after-close（用于三链路回滚取证）。
void SettingsDialog::probeViewLive(const QString &spec, int closeMode, bool thenSave)
{
    // 「失败注入」时 applyLiveCheck 会弹模态 warning，探针要先挂一个自动点掉它的
    // 定时器，否则 exec 卡住、后面的 dump 永远不出。
    auto *autoOk = new QTimer(this);
    autoOk->setInterval(120);
    connect(autoOk, &QTimer::timeout, this, [this]() {
        if (auto *mb = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
            // 失败注入的取证：把「未能即时生效」提示原样存一张，再点掉。
            mb->grab().save(QStringLiteral("Temp/view-live-fail.png"));
            if (auto *ok = mb->button(QMessageBox::Ok))
                ok->click();
        }
    });
    autoOk->start();
    // reject / accept 会关窗；探针要在关窗之后继续 dump 回滚结果，所以去掉
    // WA_DeleteOnClose（MainWindow 建这个探针对话框时设的），对象留到进程退出。
    setAttribute(Qt::WA_DeleteOnClose, false);

    const auto dump = [this](const QString &tag) {
        Config &cfg = Config::instance();
        QSettings &s = cfg.settings();
        const auto b = [&s](const char *full) { return s.value(QString::fromLatin1(full)).toBool(); };
        const auto present = [&s](const char *full) { return s.contains(QString::fromLatin1(full)) ? 1 : 0; };
        QString out;
        QTextStream ts(&out);
        ts << "[" << tag << "]\n";
        const struct { const char *key; const char *full; bool getter; } rows[] = {
            { "view/save_zoom_state", "config/view/save_zoom_state", cfg.saveZoomState() },
            { "view/overlay_filename", "config/view/overlay_filename", cfg.overlayFilename() },
            { "view/show_anim_control", "config/view/show_anim_control", cfg.showAnimControl() },
            { "view/show_tooltip", "config/view/show_tooltip", cfg.showTooltip() },
        };
        for (const auto &r : rows) {
            bool checked = false;
            for (PillToggle *t : findChildren<PillToggle *>())
                if (t->property("cfgKey").toString() == QLatin1String(r.key)) {
                    checked = t->isChecked();
                    break;
                }
            ts << r.key
               << " checked=" << (checked ? "true" : "false")
               << " getter=" << (r.getter ? "true" : "false")
               << " stored=" << (b(r.full) ? "true" : "false")
               << " present=" << present(r.full);
            if (MainWindow *host = qobject_cast<MainWindow *>(parentWidget()))
                ts << " runtime=" << host->liveSettingValue(QString::fromLatin1(r.key)).toBool();
            ts << "\n";
        }
        if (MainWindow *host = qobject_cast<MainWindow *>(parentWidget())) {
            ts << "mainwin " << host->viewLiveStateDump() << "\n";
            // 同页回归项 #12/#14/#16：只 dump 落盘值与运行态（getter 在 Config 里
            // 各有实现，这里统一走 liveSettingValue，与设置页显示同一个来源）。
            for (const char *k : { "view/show_side_arrow", "view/show_zoom_control",
                                   "view/exif_small_font" }) {
                const QString key = QString::fromLatin1(k);
                ts << "regress " << key
                   << " stored=" << (b(("config/" + key).toLatin1().constData()) ? "true" : "false")
                   << " present=" << (s.contains(QStringLiteral("config/") + key) ? 1 : 0)
                   << " runtime=" << host->liveSettingValue(key).toBool() << "\n";
            }
        }
        ts << "dialogVisible=" << (isVisible() ? 1 : 0)
           << " note=\""
           << (m_browseLiveNote && m_browseLiveNote->isVisible()
                   ? m_browseLiveNote->text() : QStringLiteral("(hidden)"))
           << "\"\n";
        QFile f(QStringLiteral("Temp/view-live-probe.txt"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
            f.write(out.toUtf8());
    };

    const auto clickToggle = [this](const QString &key, bool want) {
        for (PillToggle *t : findChildren<PillToggle *>()) {
            if (t->property("cfgKey").toString() != key)
                continue;
            if (t->isChecked() != want)
                t->click();   // 真实链路：applyLiveCheck → applyLiveSetting → 写盘
            return true;
        }
        return false;
    };

    QTimer::singleShot(400, this, [this, spec, closeMode, thenSave, dump, clickToggle, autoOk]() {
        // 「画面信息」是延后构建页：先进页把视觉开关建出来（与用户点导航同一路径）。
        const auto navs = findChildren<QPushButton *>(QStringLiteral("navItem"));
        for (QPushButton *b : navs) {
            if (b->text().contains(tr("画面信息"))) { b->click(); break; }
        }
        QTimer::singleShot(500, this, [this, spec, closeMode, thenSave, dump, clickToggle, autoOk]() {
            QFile::remove(QStringLiteral("Temp/view-live-probe.txt"));
            dump(QStringLiteral("before"));
            const QStringList items = spec.split(u'+');
            for (const QString &item : items) {
                const int eq = item.indexOf(u'=');
                if (eq < 0)
                    continue;
                const QString key = item.left(eq).trimmed();
                const bool want = item.mid(eq + 1).trimmed() == QLatin1String("on");
                // 悬浮提示的真实行为取证：切到「关」之前先点亮一个系统工具提示，
                // 切换后 dump 出的 tipvis 应为 0（隐藏发生在 applyLiveSetting 里）。
                if (key == QLatin1String("view/show_tooltip") && !want
                    && !QToolTip::isVisible()) {
                    QToolTip::showText(QCursor::pos(), QStringLiteral("probe-tip"), this);
                    dump(QStringLiteral("tip-primed"));
                }
                if (!clickToggle(key, want))
                    dump(QStringLiteral("step-missing:") + item);
                dump(QStringLiteral("step:") + item);
            }
            QTimer::singleShot(600, this, [this, closeMode, thenSave, dump, autoOk]() {
                dump(QStringLiteral("after"));
                grab().save(QStringLiteral("Temp/view-live-settings.png"));
                // 真实关闭链路：1 = footer「取消」钮；2 = Esc 键；3 = 标题栏 ✕（close()）；
                // 4 = footer「保存设置」（accept → 保留）。都落在同一个 reject() / accept()。
                if (closeMode == 1) {
                    for (QPushButton *b : findChildren<QPushButton *>())
                        if (b->text() == tr("取消")) { b->click(); break; }
                } else if (closeMode == 2) {
                    QKeyEvent ev(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                    QApplication::sendEvent(this, &ev);
                } else if (closeMode == 3) {
                    close();
                } else if (closeMode == 4 || thenSave) {
                    if (m_btnOk)
                        m_btnOk->click();
                }
                if (closeMode != 0 || thenSave) {
                    dump(QStringLiteral("after-close"));
                    autoOk->stop();
                } else {
                    autoOk->stop();
                }
            });
        });
    });
}

// —— 验收探针（--smoke iprobe / ipcancel / ipesc / ipclose / ipsave，
//    见 MainWindow::runSmokeCommand）——
// spec: "strong_sharpen=on+cache_image=off+cache_size=64+align_top_when_large=off"
// （+ 分隔：--smoke 用逗号拆命令）。每项走真实控件链路：
// PillToggle::click → applyLiveCheck → applyLiveSetting → 写盘；数值框 setValue →
// applyCacheSizeLive → applyLiveSetting → 写盘。每切一项 dump 一次，最后按 closeMode
// 走真实关闭链路再 dump after-close，用于三链路回滚取证。
void SettingsDialog::probeImageProcLive(const QString &spec, int closeMode, bool thenSave)
{
    // 失败注入会弹模态 warning：探针先挂自动点掉它的定时器，顺带留一张提示原文。
    auto *autoOk = new QTimer(this);
    autoOk->setInterval(120);
    connect(autoOk, &QTimer::timeout, this, [this]() {
        if (auto *mb = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
            mb->grab().save(QStringLiteral("Temp/ip-live-fail.png"));
            if (auto *ok = mb->button(QMessageBox::Ok))
                ok->click();
        }
    });
    autoOk->start();
    setAttribute(Qt::WA_DeleteOnClose, false);   // 关窗后还要 dump 回滚结果

    const auto dump = [this](const QString &tag) {
        Config &cfg = Config::instance();
        QSettings &s = cfg.settings();
        const auto stored = [&s](const char *full) {
            return s.value(QString::fromLatin1(full)).toBool() ? "true" : "false";
        };
        const auto present = [&s](const char *full) {
            return s.contains(QString::fromLatin1(full)) ? 1 : 0;
        };
        QString out;
        QTextStream ts(&out);
        ts << "[" << tag << "]\n";
        const struct { const char *key; const char *full; QString getter; } rows[] = {
            { "imageproc/strong_sharpen", "config/imageproc/strong_sharpen",
              cfg.strongSharpen() ? QStringLiteral("true") : QStringLiteral("false") },
            { "imageproc/cache_image", "config/imageproc/cache_image",
              cfg.cacheNextImage() ? QStringLiteral("true") : QStringLiteral("false") },
            { "imageproc/cache_size_mb", "config/imageproc/cache_size_mb",
              QString::number(cfg.cacheSizeMb()) },
            { "imageproc/align_top_when_large", "config/imageproc/align_top_when_large",
              cfg.alignTopWhenLarge() ? QStringLiteral("true") : QStringLiteral("false") },
        };
        for (const auto &r : rows) {
            QString checked = QStringLiteral("na");
            for (PillToggle *t : findChildren<PillToggle *>()) {
                if (t->property("cfgKey").toString() == QLatin1String(r.key)) {
                    checked = t->isChecked() ? QStringLiteral("true") : QStringLiteral("false");
                    break;
                }
            }
            if (QLatin1String(r.key) == QLatin1String("imageproc/cache_size_mb") && m_cacheSize)
                checked = QString::number(m_cacheSize->value());
            ts << r.key << " checked=" << checked
               << " getter=" << r.getter
               << " stored=" << stored(r.full)
               << " present=" << present(r.full);
            if (MainWindow *host = qobject_cast<MainWindow *>(parentWidget()))
                ts << " runtime=" << host->liveSettingValue(QString::fromLatin1(r.key)).toString();
            ts << "\n";
        }
        if (MainWindow *host = qobject_cast<MainWindow *>(parentWidget()))
            ts << "mainwin " << host->imageProcLiveStateDump() << "\n";
        ts << "dialogVisible=" << (isVisible() ? 1 : 0) << " note=\""
           << (m_imageProcLiveNote && m_imageProcLiveNote->isVisible()
                   ? m_imageProcLiveNote->text() : QStringLiteral("(hidden)"))
           << "\"\n";
        QFile f(QStringLiteral("Temp/ip-live-probe.txt"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
            f.write(out.toUtf8());
    };

    QTimer::singleShot(400, this, [this, spec, closeMode, thenSave, dump, autoOk]() {
        // 四项分居「渲染与画质」（#20）与「缓存与载入」（#21/#22）、「浏览」（#23）：
        // 先补齐全部页再切到「缓存与载入」，保证 status line 截图与所有控件都已在位。
        ensureAllPagesBuilt();
        int pageIdx = -1;
        for (int i = 0; i < m_pageTitles.size(); ++i) {
            if (m_pageTitles.at(i).contains(tr("缓存与载入"))) {
                pageIdx = i;
                break;
            }
        }
        if (pageIdx >= 0)
            selectPage(pageIdx);
        QTimer::singleShot(500, this, [this, spec, closeMode, thenSave, dump, autoOk]() {
            QFile::remove(QStringLiteral("Temp/ip-live-probe.txt"));
            dump(QStringLiteral("before"));
            const QStringList items = spec.split(u'+');
            for (const QString &item : items) {
                const int eq = item.indexOf(u'=');
                if (eq < 0)
                    continue;
                const QString key0 = item.left(eq).trimmed();
                // 允许简写：cache_size → imageproc/cache_size_mb；其余无页前缀时补 imageproc/。
                QString key = key0;
                if (key == QLatin1String("cache_size"))
                    key = QStringLiteral("imageproc/cache_size_mb");
                else if (!key.contains(u'/'))
                    key = QStringLiteral("imageproc/") + key;
                const QString value = item.mid(eq + 1).trimmed();
                if (key == QLatin1String("imageproc/cache_size_mb")) {
                    // setValue 会同步发 valueChanged → applyCacheSizeLive（真实链路）；
                    // keyboardTracking=false 只影响键入过程，不影响程序化赋值。
                    if (m_cacheSize)
                        m_cacheSize->setValue(value.toInt());
                } else {
                    const bool want = value == QLatin1String("on");
                    for (PillToggle *t : findChildren<PillToggle *>()) {
                        if (t->property("cfgKey").toString() != key)
                            continue;
                        if (t->isChecked() != want)
                            t->click();   // 真实链路
                        break;
                    }
                }
                dump(QStringLiteral("step:") + item);
            }
            // 预读是异步的（单飞解码）：留一段时间让「打开后真的读了相邻图」
            // 在 cache_insert / preload_start 日志里落下来。
            QTimer::singleShot(1500, this, [this, closeMode, thenSave, dump, autoOk]() {
                dump(QStringLiteral("after"));
                grab().save(QStringLiteral("Temp/ip-live-settings.png"));
                if (closeMode == 1) {
                    for (QPushButton *b : findChildren<QPushButton *>())
                        if (b->text() == tr("取消")) { b->click(); break; }
                } else if (closeMode == 2) {
                    QKeyEvent ev(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                    QApplication::sendEvent(this, &ev);
                } else if (closeMode == 3) {
                    close();
                } else if (closeMode == 4 || thenSave) {
                    if (m_btnOk)
                        m_btnOk->click();
                }
                if (closeMode != 0 || thenSave) {
                    dump(QStringLiteral("after-close"));
                }
                autoOk->stop();
            });
        });
    });
}

// —— 验收探针（--smoke iprobe:<k=v+k=v> / ipstep:<k=v+…> / ipclose:<mode>）——
// 全走真实控件链路：下拉 currentIndexChanged → applyLiveCombo → applyLiveSetting
// → 写盘；开关 → applyLiveCheck。不直接改 QSettings，验的是「切一下即时生效」本身。
void SettingsDialog::probeImgProcDump(const QString &tag)
{
    // 一行一档：「控件当前值 / ini 原始值 / 主窗口运行态」，外加主窗运行态串与
    // 三条页内状态行的可见性与文案——验收看的是「画面/运行态真的变了」。
    const QSettings &s = Config::instance().settings();
    MainWindow *host = qobject_cast<MainWindow *>(parentWidget());
    QString outPath = qEnvironmentVariable("SOLEVIEW_PROBE_OUT");
    if (outPath.isEmpty())
        outPath = qEnvironmentVariable("QUIKVIEW_PROBE_OUT",
                                       QStringLiteral("Temp/imgproc-live-probe.txt"));
    QFile f(outPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
        return;
    QTextStream ts(&f);
    ts << "[" << tag << "]\n";
    const struct { const char *key; const char *full; } rows[] = {
        { "imageproc/interpolate", "config/imageproc/interpolate" },
        { "imageproc/preview_mode", "config/imageproc/preview_mode" },
        { "imageproc/pageturn_fx", "config/imageproc/pageturn_fx" },
        { "imageproc/gif_transparent", "config/imageproc/gif_transparent" },
        { "imageproc/canvas_bg", "config/imageproc/canvas_bg" },
    };
    for (const auto &r : rows) {
        const QString key = QString::fromLatin1(r.key);
        QString ui = QStringLiteral("(unbuilt)");
        for (const LiveCombo &item : m_liveCombos)
            if (item.key == key)
                ui = item.combo->currentData().toString();
        for (const LiveCheck &item : m_liveChecks)
            if (key == QString::fromLatin1(item.key))
                ui = item.cb->isChecked() ? QStringLiteral("on") : QStringLiteral("off");
        ts << key << " ui=" << ui
           << " ini=\"" << s.value(QString::fromLatin1(r.full)).toString() << "\""
           << " present=" << (s.contains(QString::fromLatin1(r.full)) ? 1 : 0);
        if (host)
            ts << " runtime=\"" << host->liveSettingValue(key).toString() << "\"";
        ts << "\n";
    }
    if (host)
        ts << "mainwin " << host->imageProcLiveStateDump() << "\n";
    for (const QLabel *n : { m_imageProcLiveNote, m_viewLiveNote, m_browseLiveNote })
        ts << "note[" << (n && n->isVisible() ? "shown" : "hidden") << "]=\""
           << (n ? n->text() : QString()) << "\"\n";
    ts << "dialogVisible=" << (isVisible() ? 1 : 0) << "\n";
}

// #96：四档「性能预算」+ 缓存大小联动的自动化取证探针。
// 每步一行，字段口径：
//   step=<原样 step>  tier=<下拉当前 data>  cache=<数值框当前值>
//   ini_tier / ini_cache = QSettings 原始值（present=0 表示从未落盘）
//   cfg_tier / cfg_cache = Config getter（cfg_tier=-1 即「自动」）
//   ledger_main_mb / ledger_inflight_mb = 账本当前档位（按本机物理内存自动选档）
//   runtime_cache = 主窗口运行态真实值（ImageCache 淘汰水位）
void SettingsDialog::probePerfBudget(const QString &spec)
{
    // 下发失败会弹模态 warning：挂一个自动点掉它的定时器，否则后续 dump 出不来。
    // 「取消关闭」若撞上「保存更改？」确认框（意外出现草稿），点「不保存」继续，
    // 否则 box.exec() 会把整个用例挂到超时。
    auto *autoOk = new QTimer(this);
    autoOk->setInterval(120);
    connect(autoOk, &QTimer::timeout, this, []() {
        if (auto *mb = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
            if (auto *ok = mb->button(QMessageBox::Ok)) {
                ok->click();
                return;
            }
            const auto buttons = mb->buttons();
            for (QAbstractButton *b : buttons) {
                if (mb->buttonRole(b) == QMessageBox::DestructiveRole) {
                    b->click();
                    return;
                }
            }
        }
    });
    autoOk->start();
    // 关窗（取消）后还要 dump 回滚结果：对象留到进程退出。
    setAttribute(Qt::WA_DeleteOnClose, false);

    QTimer::singleShot(400, this, [this, spec]() {
        ensureAllPagesBuilt();
        int pageIdx = -1;
        for (int i = 0; i < m_pageTitles.size(); ++i) {
            if (m_pageTitles.at(i).contains(tr("缓存与载入"))) {
                pageIdx = i;
                break;
            }
        }
        if (pageIdx >= 0)
            selectPage(pageIdx);
        QTimer::singleShot(500, this, [this, spec]() {
            QString outPath = qEnvironmentVariable("SOLEVIEW_PROBE_OUT");
            if (outPath.isEmpty())
                outPath = qEnvironmentVariable("QUIKVIEW_PROBE_OUT",
                                               QStringLiteral("Temp/perfbudget-probe.txt"));
            QFile::remove(outPath);
            const auto dump = [this, outPath](const QString &step) {
                MainWindow *host = qobject_cast<MainWindow *>(parentWidget());
                const QSettings &s = Config::instance().settings();
                const MemoryBudgetLedger::Limits lim =
                    DecodeService::instance().ledger().limits();
                QFile f(outPath);
                if (!f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
                    return;
                QTextStream ts(&f);
                const QString tierKey = QStringLiteral("config/imageproc/perf_budget");
                const QString cacheKey = QStringLiteral("config/imageproc/cache_size_mb");
                ts << "step=" << step
                   << " tier=" << (m_perfBudget ? m_perfBudget->currentData().toString()
                                                : QStringLiteral("(unbuilt)"))
                   << " cache=" << (m_cacheSize ? QString::number(m_cacheSize->value())
                                                : QStringLiteral("(unbuilt)"))
                   << " ini_tier=\"" << s.value(tierKey).toString() << "\""
                   << " ini_tier_present=" << (s.contains(tierKey) ? 1 : 0)
                   << " ini_cache=\"" << s.value(cacheKey).toString() << "\""
                   << " ini_cache_present=" << (s.contains(cacheKey) ? 1 : 0)
                   << " cfg_tier=" << Config::instance().perfBudgetTier()
                   << " cfg_cache=" << Config::instance().cacheSizeMb()
                   << " ledger_main_mb=" << (lim.mainCacheBytes / (1024 * 1024))
                   << " ledger_inflight_mb=" << (lim.inFlightBytes / (1024 * 1024));
                if (host)
                    ts << " runtime_cache="
                       << host->liveSettingValue(QStringLiteral("imageproc/cache_size_mb"))
                              .toString()
                       << " runtime_tier="
                       << host->liveSettingValue(QStringLiteral("imageproc/perf_budget"))
                              .toString();
                ts << "\n";
            };
            dump(QStringLiteral("initial"));
            for (const QString &raw : spec.split(u'+', Qt::SkipEmptyParts)) {
                const QString item = raw.trimmed();
                const int eq = item.indexOf(u'=');
                const QString op = eq < 0 ? item : item.left(eq).trimmed();
                const QString arg = eq < 0 ? QString() : item.mid(eq + 1).trimmed();
                if (op == QLatin1String("tier") && m_perfBudget) {
                    const int idx = m_perfBudget->findData(arg);
                    if (idx >= 0)
                        m_perfBudget->setCurrentIndex(idx);   // 真实链路：currentIndexChanged
                } else if (op == QLatin1String("cache") && m_cacheSize) {
                    bool ok = false;
                    const int mb = arg.toInt(&ok);
                    if (ok)
                        m_cacheSize->setValue(mb);   // 真实链路：valueChanged → applyCacheSizeLive
                } else if (op == QLatin1String("save")) {
                    // 走「保存设置」真实链路（accept）。必须放在最后一步：accept 会关窗并
                    // 因 WA_DeleteOnClose 销毁本对象，之后不能再 dump。
                    if (m_btnOk)
                        m_btnOk->click();
                    return;
                } else if (op == QLatin1String("close")) {
                    // 走「取消」真实链路（reject）：挡位与缓存大小必须一起回到进入设置时
                    // 的基线，不能留「档位保留、缓存回滚」的半状态。切档/改缓存都是
                    // 即时项，无待保存草稿时 reject 不弹确认框；关窗后仍然 dump。
                    reject();
                    dump(QStringLiteral("after-close"));
                    return;
                }
                dump(item);
            }
        });
    });
}

void SettingsDialog::probeImgProcApply(const QString &spec)
{
    const auto pageFor = [this](const QString &key) {
        if (key == QLatin1String("imageproc/pageturn_fx"))
            return tr("浏览");
        if (key == QLatin1String("imageproc/gif_transparent")
            || key == QLatin1String("imageproc/canvas_bg"))
            return tr("画面信息");
        if (key == QLatin1String("dock/style"))
            return tr("底栏与工具栏");
        // 拆页后原「图像处理」分两页：插值 / 强锐化在「渲染与画质」，
        // 预读 / 缓存 / 性能预算在「缓存与载入」。
        if (key == QLatin1String("imageproc/interpolate")
            || key == QLatin1String("imageproc/strong_sharpen"))
            return tr("渲染与画质");
        return tr("缓存与载入");
    };
    // 涉及的页先点开（延后构建页与用户点导航同一条路径）。
    QStringList pages;
    for (const QString &item : spec.split(u'+')) {
        const int eq = item.indexOf(u'=');
        if (eq < 0)
            continue;
        const QString p = pageFor(item.left(eq).trimmed());
        if (!pages.contains(p))
            pages << p;
    }
    for (const QString &p : pages) {
        for (QPushButton *b : findChildren<QPushButton *>(QStringLiteral("navItem"))) {
            if (b->text().contains(p)) {
                b->click();
                break;
            }
        }
    }
    for (const QString &item : spec.split(u'+')) {
        if (item.trimmed().isEmpty())
            continue;
        const int eq = item.indexOf(u'=');
        if (eq < 0)
            continue;
        const QString key = item.left(eq).trimmed();
        const QString want = item.mid(eq + 1).trimmed();
        bool acted = false;
        for (LiveCombo &lc : m_liveCombos) {
            if (lc.key != key)
                continue;
            const int idx = lc.combo->findData(want);
            if (idx >= 0 && lc.combo->currentIndex() != idx)
                lc.combo->setCurrentIndex(idx);   // 真实链路：currentIndexChanged
            acted = true;
            break;
        }
        if (!acted) {
            for (PillToggle *t : findChildren<PillToggle *>()) {
                if (t->property("cfgKey").toString() != key)
                    continue;
                const bool on = want == QLatin1String("on") || want == QLatin1String("1");
                if (t->isChecked() != on)
                    t->click();   // 真实链路：applyLiveCheck
                acted = true;
                break;
            }
        }
        probeImgProcDump(acted ? QStringLiteral("step:") + key + QStringLiteral("=") + want
                               : QStringLiteral("step-missing:") + item);
    }
}

void SettingsDialog::probeImgProcLive(const QString &spec, const QString &closeMode)
{
    // 失败注入会弹模态 warning：挂一个自动点掉它的定时器，否则后面 dump 出不来。
    auto *autoOk = new QTimer(this);
    autoOk->setInterval(120);
    connect(autoOk, &QTimer::timeout, this, [this]() {
        if (auto *mb = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
            mb->grab().save(QStringLiteral("Temp/imgproc-live-fail.png"));
            if (auto *ok = mb->button(QMessageBox::Ok))
                ok->click();
        }
    });
    autoOk->start();

    // 一条命令跑完整链路：切档 → 当屏 dump + 画布像素截图 → 按方式关窗 →
    // 关窗后再 dump（用主窗口指针，避开 WA_DeleteOnClose 把 this 销毁）。
    QObject *keepAlive = new QObject(qApp);   // 关窗后仍存活的上下文
    QPointer<MainWindow> host = qobject_cast<MainWindow *>(parentWidget());
    QPointer<QTimer> autoOkGuard(autoOk);
    QTimer::singleShot(400, this, [this, spec]() {
        QString probeOut = qEnvironmentVariable("SOLEVIEW_PROBE_OUT");
        if (probeOut.isEmpty())
            probeOut = qEnvironmentVariable("QUIKVIEW_PROBE_OUT",
                                            QStringLiteral("Temp/imgproc-live-probe.txt"));
        if (!QFile::exists(probeOut))
            probeImgProcDump(QStringLiteral("before-open"));
        if (!spec.isEmpty())
            probeImgProcApply(spec);
    });
    // 可选动作（翻页 / 旋转这类要看画面的场景）：SOLEVIEW_PROBE_ACTIONS=next,rotateright
    QTimer::singleShot(700, this, [this, host]() {
        QString acts = qEnvironmentVariable("SOLEVIEW_PROBE_ACTIONS");
        if (acts.isEmpty())
            acts = qEnvironmentVariable("QUIKVIEW_PROBE_ACTIONS");
        if (!host || acts.isEmpty())
            return;
        for (const QString &a : acts.split(u','))
            if (!a.trimmed().isEmpty())
                host->runSmokeCommand(a.trimmed());
    });
    QTimer::singleShot(1500, this, [this, closeMode, host, autoOk]() {
        probeImgProcDump(QStringLiteral("before-close"));
        QString shot = qEnvironmentVariable("SOLEVIEW_PROBE_SHOT");
        if (shot.isEmpty())
            shot = qEnvironmentVariable("QUIKVIEW_PROBE_SHOT");
        if (!shot.isEmpty())
            grab().save(shot);
        QString canvasShot = qEnvironmentVariable("SOLEVIEW_PROBE_CANVAS");
        if (canvasShot.isEmpty())
            canvasShot = qEnvironmentVariable("QUIKVIEW_PROBE_CANVAS");
        if (host && !canvasShot.isEmpty())
            host->grabCanvasTo(canvasShot);
        QString jsonOut = qEnvironmentVariable("SOLEVIEW_PROBE_JSON");
        if (jsonOut.isEmpty())
            jsonOut = qEnvironmentVariable("QUIKVIEW_PROBE_JSON");
        if (host && !jsonOut.isEmpty()) {
            QFile jf(jsonOut);
            if (jf.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
                jf.write(QStringLiteral("%1\n").arg(host->imageProcLiveStateDump()).toUtf8());
        }
        if (closeMode == QLatin1String("cancel")) {
            for (QPushButton *b : findChildren<QPushButton *>())
                if (b->text() == tr("取消")) { b->click(); break; }
        } else if (closeMode == QLatin1String("esc")) {
            QKeyEvent ev(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
            QApplication::sendEvent(this, &ev);
        } else if (closeMode == QLatin1String("close")) {
            close();
        } else if (closeMode == QLatin1String("save")) {
            if (m_btnOk)
                m_btnOk->click();
        }
    });
    QTimer::singleShot(2400, keepAlive, [host, autoOkGuard, keepAlive]() {
        if (host) {
            QString outPath = qEnvironmentVariable("SOLEVIEW_PROBE_OUT");
            if (outPath.isEmpty())
                outPath = qEnvironmentVariable(
                    "QUIKVIEW_PROBE_OUT", QStringLiteral("Temp/imgproc-live-probe.txt"));
            QFile f(outPath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
                QTextStream ts(&f);
                ts << "[after-close] " << host->imageProcLiveStateDump() << "\n";
            }
            QString jsonOut = qEnvironmentVariable("SOLEVIEW_PROBE_JSON");
            if (jsonOut.isEmpty())
                jsonOut = qEnvironmentVariable("QUIKVIEW_PROBE_JSON");
            if (!jsonOut.isEmpty()) {
                QFile jf(jsonOut);
                if (jf.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
                    jf.write(QStringLiteral("%1 | after-close\n")
                                 .arg(host->imageProcLiveStateDump()).toUtf8());
            }
            QString afterShot = qEnvironmentVariable("SOLEVIEW_PROBE_CANVAS_AFTER");
            if (afterShot.isEmpty())
                afterShot = qEnvironmentVariable("QUIKVIEW_PROBE_CANVAS_AFTER");
            if (!afterShot.isEmpty())
                host->grabCanvasTo(afterShot);
        }
        if (autoOkGuard)
            autoOkGuard->stop();
        keepAlive->deleteLater();
    });
}

// —— 验收探针（--smoke setcfglive:<cfgKey>=on|off）——
// 只走真实控件点击链路（PillToggle::click → chkBind → applyLiveSetting → 写盘），
// 不直接改 QSettings，确保验的是「改开关即时生效」本身。
void SettingsDialog::probeCfgLive(const QString &spec)
{
    const int eq = spec.indexOf(u'=');
    const QString key = eq < 0 ? spec : spec.left(eq).trimmed();
    const QString want = eq >= 0 ? spec.mid(eq + 1).trimmed() : QString();
    QTimer::singleShot(400, this, [this, key, want]() {
        const auto navs = findChildren<QPushButton *>(QStringLiteral("navItem"));
        for (QPushButton *b : navs) {
            if (b->text().contains(tr("渲染与画质"))) {
                b->click();
                break;
            }
        }
        QTimer::singleShot(700, this, [this, key, want]() {
            const auto dump = [this, key](const char *tag) {
                Config &cfg = Config::instance();
                const QString out = QStringLiteral("[%1] key=%2 mode=%3 stored=%4 present=%5\n")
                    .arg(QString::fromLatin1(tag), key)
                    .arg(cfg.rotateSaveMode())
                    .arg(cfg.settings().value(QStringLiteral("config/rotate_save_mode"), 0).toInt())
                    .arg(cfg.settings().contains(QStringLiteral("config/rotate_save_mode")) ? QStringLiteral("1")
                                                                                            : QStringLiteral("0"));
                QFile f(QStringLiteral("Temp/cfg-live-probe.txt"));
                if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
                    f.write(out.toUtf8());
            };
            QFile::remove(QStringLiteral("Temp/cfg-live-probe.txt"));
            dump("before");
            if (!want.isEmpty()) {
                for (QComboBox *cb : findChildren<QComboBox *>()) {
                    const int idx = cb->findData(want);
                    if (idx >= 0 && cb->currentIndex() != idx) {
                        cb->setCurrentIndex(idx);   // 真实 currentIndexChanged 链路
                        break;
                    }
                }
            }
            QTimer::singleShot(500, this, [this, dump]() {
                dump("after");
                grab().save(QStringLiteral("Temp/cfg-live-settings.png"));
            });
        });
    });
}

// —— 九页逐项即时化取证探针（--smoke cfgclick:<页名>|<key>=<值>+…）——
// 九页台账收口用：逐项按真实控件链路切换，落一行可核的「控件态 / ini 原始值 /
// present / 运行态 / 是否达到目标态」。开关与下拉统一走绑定表定位，不按文案猜。
void SettingsDialog::probeCfgClick(const QString &spec)
{
    const int bar = spec.indexOf(u'|');
    const QString page = bar < 0 ? QString() : spec.left(bar).trimmed();
    const QStringList items = (bar < 0 ? spec : spec.mid(bar + 1))
                                  .split(u'+', Qt::SkipEmptyParts);

    QTimer::singleShot(350, this, [this, page, items]() {
        if (!page.isEmpty()) {
            // 页名可写文案片段，也可写 0 起的页序号（自动化传中文参数在
            // Windows 命令行上容易踩编码，序号是最稳的定位方式）。
            bool isIndex = false;
            const int idx = page.toInt(&isIndex);
            if (isIndex && idx >= 0 && idx < m_pages.size()) {
                selectPage(idx);
            } else {
                const auto navs = findChildren<QPushButton *>(QStringLiteral("navItem"));
                for (QPushButton *b : navs) {
                    if (b->text().contains(page)) { b->click(); break; }
                }
            }
        }
        QTimer::singleShot(500, this, [this, page, items]() {
            MainWindow *host = qobject_cast<MainWindow *>(parentWidget());
            QString out;
            QTextStream ts(&out);
            int okCount = 0;
            int missCount = 0;
            ts << "[page=" << (page.isEmpty() ? QStringLiteral("(current)") : page)
               << "] items=" << items.size() << "\n";
            for (const QString &raw : items) {
                const int eq = raw.indexOf(u'=');
                if (eq <= 0) {
                    ts << "item=" << raw << " ok=0 reason=bad-spec\n";
                    ++missCount;
                    continue;
                }
                const QString key = raw.left(eq).trimmed();
                const QString want = raw.mid(eq + 1).trimmed();
                QSettings &s = Config::instance().settings();
                const QString full = QStringLiteral("config/") + key;

                bool found = false;
                bool ok = false;
                QString uiState;
                for (const ChkBind &b : m_chkBinds) {
                    if (QString::fromLatin1(b.key) != key)
                        continue;
                    found = true;
                    const bool wantOn = want.compare(QLatin1String("on"), Qt::CaseInsensitive) == 0;
                    if (b.cb->isChecked() != wantOn && b.cb->isEnabled())
                        b.cb->click();   // 真实链路：chkBind → applyLiveCheck → 写盘
                    uiState = QStringLiteral("checked=%1")
                                  .arg(b.cb->isChecked() ? QStringLiteral("true")
                                                         : QStringLiteral("false"));
                    ok = b.cb->isChecked() == wantOn;
                    if (!b.cb->isEnabled())
                        uiState += QStringLiteral(" disabled=1");
                    break;
                }
                if (!found) {
                    for (const ComboBind &b : m_comboBinds) {
                        if (QString::fromLatin1(b.key) != key)
                            continue;
                        found = true;
                        int idx = -1;
                        for (int i = 0; i < b.combo->count(); ++i) {
                            if (b.combo->itemData(i, Qt::UserRole).toString() == want) {
                                idx = i;
                                break;
                            }
                        }
                        for (int i = 0; idx < 0 && i < b.combo->count(); ++i) {
                            if (b.combo->itemText(i) == want) {
                                idx = i;
                                break;
                            }
                        }
                        const int asIndex = want.toInt();
                        if (idx < 0 && asIndex >= 0 && asIndex < b.combo->count())
                            idx = asIndex;
                        if (idx >= 0 && b.combo->currentIndex() != idx)
                            b.combo->setCurrentIndex(idx);
                        uiState = QStringLiteral("idx=%1 data=\"%2\"")
                                      .arg(b.combo->currentIndex())
                                      .arg(b.combo->currentData().toString());
                        ok = idx >= 0 && b.combo->currentIndex() == idx;
                        break;
                    }
                }
                // 三类不挂在 m_chkBinds / m_comboBinds 上的行，按各自锚点补上：
                // 主题（独立成员下拉）、查看器右键菜单（appMenuId 属性）、
                // Windows 集成右键开关（accessibleName = "ctxmenu.<leaf>"）。
                if (!found && key == QLatin1String("theme") && m_themeCombo) {
                    found = true;
                    int idx = -1;
                    for (int i = 0; i < m_themeCombo->count(); ++i) {
                        if (m_themeCombo->itemData(i).toString() == want) { idx = i; break; }
                    }
                    if (idx < 0)
                        idx = want.toInt();
                    if (idx >= 0 && idx < m_themeCombo->count()
                        && m_themeCombo->currentIndex() != idx)
                        m_themeCombo->setCurrentIndex(idx);
                    uiState = QStringLiteral("idx=%1 data=\"%2\"")
                                  .arg(m_themeCombo->currentIndex())
                                  .arg(m_themeCombo->currentData().toString());
                    ok = idx >= 0 && m_themeCombo->currentIndex() == idx;
                }
                if (!found && key.startsWith(QLatin1String("appmenu/"))) {
                    const QString id = key.mid(8);
                    const bool wantOn = want.compare(QLatin1String("on"), Qt::CaseInsensitive) == 0;
                    for (PillToggle *t : findChildren<PillToggle *>()) {
                        if (t->property("appMenuId").toString() != id)
                            continue;
                        found = true;
                        if (t->isChecked() != wantOn && t->isEnabled())
                            t->click();   // 真实链路：appMenuId 绑定 → 写盘 + 预览刷新
                        uiState = QStringLiteral("checked=%1")
                                      .arg(t->isChecked() ? QStringLiteral("true")
                                                          : QStringLiteral("false"));
                        ok = t->isChecked() == wantOn;
                        if (!t->isEnabled())
                            uiState += QStringLiteral(" disabled=1");
                        break;
                    }
                }
                if (!found && key.startsWith(QLatin1String("ctxmenu/"))) {
                    const QString acc = QStringLiteral("ctxmenu.") + key.mid(8);
                    const bool wantOn = want.compare(QLatin1String("on"), Qt::CaseInsensitive) == 0;
                    for (PillToggle *t : findChildren<PillToggle *>()) {
                        if (t->accessibleName() != acc)
                            continue;
                        found = true;
                        if (t->isChecked() != wantOn && t->isEnabled())
                            t->click();   // 真实链路：壳扩展同键写入
                        uiState = QStringLiteral("checked=%1")
                                      .arg(t->isChecked() ? QStringLiteral("true")
                                                          : QStringLiteral("false"));
                        ok = t->isChecked() == wantOn;
                        if (!t->isEnabled())
                            uiState += QStringLiteral(" disabled=1");
                        break;
                    }
                }
                if (!found) {
                    ts << "item=" << key << " ok=0 reason=not-built-or-missing\n";
                    ++missCount;
                    continue;
                }
                const QVariant runtime = host ? host->liveSettingValue(key) : QVariant();
                ts << "item=" << key << " " << uiState << " want=" << want
                   << " stored=\"" << s.value(full).toString() << "\""
                   << " present=" << (s.contains(full) ? 1 : 0)
                   << " runtime="
                   << (runtime.isValid() ? QStringLiteral("\"") + runtime.toString()
                                                         + QStringLiteral("\"")
                                         : QStringLiteral("(n/a)"))
                   << " ok=" << (ok ? 1 : 0) << "\n";
                okCount += ok ? 1 : 0;
            }
            ts << "[after] ok=" << okCount << " missing=" << missCount << "\n";
            ts.flush();
            QFile f(QStringLiteral("Temp/cfgclick-probe.txt"));
            if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
                f.write(out.toUtf8());
            grab().save(QStringLiteral("Temp/cfgclick-settings.png"));
        });
    });
}

// —— 验收探针（--smoke switchprobe:<cfgKey>=on|off[:page]）——
// 2026-11-21 启动恢复单新增：与 setcfglive 同一条真实链路（PillToggle::click →
// chkBind → applyLiveSetting → 写盘），但 getter 与配置键由调用方给，不写死键。
// 通用页（page=0）先切页再点，保证量到的是用户看到的那一行。
void SettingsDialog::probeOneSwitch(const QString &key, bool want,
                                    const std::function<bool()> &getter,
                                    const QString &outFile)
{
    QTimer::singleShot(400, this, [this, key, want, getter, outFile]() {
        selectPage(0);   // 启动恢复开关在「通用」页
        QTimer::singleShot(600, this, [this, key, want, getter, outFile]() {
            QFile::remove(outFile);
            // dump 不绑 this：close() 后对话框会被 WA_DeleteOnClose 销毁，
            // 收尾那条「关窗不回滚」还要读配置真值。
            const auto dump = [key, getter, outFile, guard = QPointer<SettingsDialog>(this)]
                              (const char *tag) {
                PillToggle *t = nullptr;
                if (guard) {
                    for (PillToggle *cand : guard->findChildren<PillToggle *>()) {
                        if (cand->property("cfgKey").toString() == key) {
                            t = cand;
                            break;
                        }
                    }
                }
                QSettings &s = Config::instance().settings();
                QFile f(outFile);
                if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
                    QTextStream ts(&f);
                    ts << '[' << tag << "] key=" << key
                       << " found=" << (t ? 1 : 0)
                       << " checked=" << ((t && t->isChecked()) ? "true" : "false")
                       << " getter=" << (getter() ? "true" : "false")
                       << " stored="
                       << (s.contains(key) ? s.value(key).toString() : QStringLiteral("<absent>"))
                       << " present=" << (s.contains(key) ? 1 : 0)
                       << '\n';
                }
            };
            dump("before");
            PillToggle *t = nullptr;
            for (PillToggle *cand : findChildren<PillToggle *>()) {
                if (cand->property("cfgKey").toString() == key) {
                    t = cand;
                    break;
                }
            }
            if (t && t->isChecked() != want) {
                t->click();   // 真实点击链路：PillToggle::click → 写盘
            }
            QTimer::singleShot(500, this, [this, dump]() {
                dump("after-click");
                grab().save(QStringLiteral("Temp/restore-switch-settings.png"));
                // 不点「保存设置」直接关：即时化语义下已写盘的值不应回滚
                close();
                QTimer::singleShot(400, qApp, [dump]() { dump("after-close-no-save"); });
            });
        });
    });
}

// —— 验收探针（--smoke keyreset）——
void SettingsDialog::probeResetDefaults()
{
    // footer「恢复默认」→「是否要初始化设置？」自动答「是」→ 回默认值；
    // 再按真实「确定」链路写盘并 accept（accept 不走快照回滚）。
    QTimer::singleShot(400, this, [this]() {
        if (auto *mb = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
            if (auto *yes = mb->button(QMessageBox::Yes))
                yes->click();
        }
    });
    if (m_btnReset)
        m_btnReset->click();
    onAccepted();
    accept();
}

// —— 验收探针（--smoke settingsgeo:<page>:<W>x<H>[:bottom][:fold]）——
// 最小窗口验收：先把窗口摆到指定尺寸，再切页，保证页面在紧凑档布局下重建/重排；
// 「:bottom」再加一步滚到页底，「:fold」点开「支持的格式」折叠体（Windows 集成页）。
void SettingsDialog::probePageAtSize(int page, int w, int h, bool toBottom,
                                     bool expandFormats)
{
    if (w > 0 && h > 0)
        resize(w, h);
    QTimer::singleShot(300, this, [this, page, toBottom, expandFormats]() {
        selectPage(page);
        if (expandFormats && m_formatsToggleBtn && m_formatsFoldBody
            && !m_formatsFoldBody->isVisible())
            m_formatsToggleBtn->click();
        if (!toBottom || !m_stack)
            return;
        QTimer::singleShot(250, this, [this]() {
            if (auto *sa = qobject_cast<QScrollArea *>(m_stack->currentWidget()))
                sa->verticalScrollBar()->setValue(sa->verticalScrollBar()->maximum());
        });
    });
}

// —— 验收探针（--smoke switchprobe，见 MainWindow::runSmokeCommand）——
// 开关统一规格（2026-11-22，Qlementine Switch 视觉母版）验收：
//   A. 逐页记录每个 PillToggle 的几何（逻辑 / sizeHint / dpr / 物理像素）；
//   B. 一般页：点轨道中心、按空格各只切换一次；
//   C. 浏览页：点整行文字（标题 QLabel）只切换一次（不重复触发）；
//   D. 右键菜单页：父开关关 → 子项禁用，恢复后子项可用；
//   E. 一般页 / 右键菜单页各出一张键盘焦点环截图。
void SettingsDialog::probeSwitchAcceptance(const QString &outDir, int w, int h)
{
    QDir().mkpath(outDir);
    if (w > 0 && h > 0)
        resize(w, h);

    auto settle = [](int ms) {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < ms)
            QApplication::processEvents(QEventLoop::AllEvents, 10);
    };
    settle(300);

    QFile f(outDir + QStringLiteral("/switch-probe.txt"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
        return;
    QTextStream ts(&f);

    const auto pageToggles = [this](int page) -> QList<PillToggle *> {
        selectPage(page);
        QWidget *wgt = m_stack ? m_stack->currentWidget() : nullptr;
        return wgt ? wgt->findChildren<PillToggle *>() : QList<PillToggle *>();
    };
    const auto idOf = [](PillToggle *t) -> QString {
        const QString cfg = t->property("cfgKey").toString();
        return cfg.isEmpty() ? t->property("appMenuId").toString() : cfg;
    };
    // 落地截图前把指针下的控件与祖先链依次喂 Leave，避免残留行悬停底纹
    // 混进验收图（探针自己合成的鼠标事件不会自己散场）。
    const auto clearHover = []() {
        QWidget *w = QApplication::widgetAt(QCursor::pos());
        while (w) {
            QEvent ev(QEvent::Leave);
            QApplication::sendEvent(w, &ev);
            w = w->parentWidget();
        }
    };

    ts << "# window=" << width() << "x" << height()
       << " dpr=" << QString::number(devicePixelRatioF(), 'f', 2) << "\n";

    // —— A. 逐页几何 ——
    int total = 0;
    int badGeometry = 0;
    for (int p = 0; p < 9; ++p) {
        const auto toggles = pageToggles(p);
        settle(250);
        for (PillToggle *t : toggles) {
            const QSize sz = t->size();
            const QSize hint = t->sizeHint();
            const qreal dpr = t->devicePixelRatioF();
            ++total;
            if (sz != QSize(48, 30) || hint != QSize(48, 30))
                ++badGeometry;
            ts << "page=" << p << " id=\"" << idOf(t) << "\""
               << " size=" << sz.width() << "x" << sz.height()
               << " hint=" << hint.width() << "x" << hint.height()
               << " dpr=" << QString::number(dpr, 'f', 2)
               << " phys=" << qRound(sz.width() * dpr) << "x" << qRound(sz.height() * dpr)
               << " track=" << PillToggle::trackWidth() << "x" << PillToggle::trackHeight()
               << " checked=" << (t->isChecked() ? 1 : 0)
               << " enabled=" << (t->isEnabled() ? 1 : 0)
               << " visible=" << (t->isVisible() ? 1 : 0) << "\n";
        }
    }
    ts << "metrics: total=" << total << " offSpec=" << badGeometry << "\n";

    // 整窗截图（一般页 / 右键菜单页），用同一主题下的真实渲染。
    for (int p : {0, 6}) {
        pageToggles(p);
        settle(300);
        const QString name = outDir + QStringLiteral("/switch-page%1.png").arg(p);
        clearHover();
        grab().save(name);
    }

    // —— B. 一般页：点开关一次 / 空格一次 ——
    {
        PillToggle *t0 = nullptr;
        for (PillToggle *t : pageToggles(0)) {
            if (t->isVisible() && t->isEnabled()) {
                t0 = t;
                break;
            }
        }
        settle(250);
        if (t0) {
            int toggles = 0;
            const auto conn = connect(t0, &QCheckBox::toggled, this, [&toggles](bool) { ++toggles; });
            const QPoint center = t0->rect().center();
            const QPointF gp = t0->mapToGlobal(center);
            QMouseEvent press(QEvent::MouseButtonPress, QPointF(center), gp,
                              Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease, QPointF(center), gp,
                                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(t0, &press);
            QApplication::sendEvent(t0, &release);
            QApplication::processEvents();
            ts << "check: click-switch id=\"" << idOf(t0) << "\" toggled=" << toggles
               << " checked=" << (t0->isChecked() ? 1 : 0) << "\n";
            toggles = 0;
            t0->setFocus(Qt::ShortcutFocusReason);
            QKeyEvent kp(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
            QKeyEvent kr(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier);
            QApplication::sendEvent(t0, &kp);
            QApplication::sendEvent(t0, &kr);
            QApplication::processEvents();
            ts << "check: key-space id=\"" << idOf(t0) << "\" toggled=" << toggles
               << " checked=" << (t0->isChecked() ? 1 : 0) << "\n";
            disconnect(conn);
        }
    }

    // —— C. 整行点击（带命中过滤器的行：标题 QLabel 光标为手型）——
    {
        PillToggle *rowToggle = nullptr;
        QLabel *rowLabel = nullptr;
        int rowPage = -1;
        for (int p = 1; p < 9 && !rowToggle; ++p) {
            for (PillToggle *t : pageToggles(p)) {
                // 开关被 addWidget 重挂到行内的控件容器，行本身是它的祖父：
                // 依次看「控件容器」和「行」，取第一个带手型标题标签的。
                QWidget *holders[2] = { t->parentWidget(),
                                        t->parentWidget() ? t->parentWidget()->parentWidget()
                                                          : nullptr };
                for (QWidget *row : holders) {
                    if (!row)
                        continue;
                    for (QLabel *l : row->findChildren<QLabel *>()) {
                        if (l->isVisible() && !l->text().isEmpty()
                            && l->cursor().shape() == Qt::PointingHandCursor) {
                            rowToggle = t;
                            rowLabel = l;
                            rowPage = p;
                            break;
                        }
                    }
                    if (rowToggle)
                        break;
                }
                if (rowToggle)
                    break;
            }
        }
        settle(250);
        if (rowToggle && rowLabel) {
            int toggles = 0;
            const auto conn = connect(rowToggle, &QCheckBox::toggled, this,
                                      [&toggles](bool) { ++toggles; });
            const QPoint center = rowLabel->rect().center();
            const QPointF gp = rowLabel->mapToGlobal(center);
            QMouseEvent press(QEvent::MouseButtonPress, QPointF(center), gp,
                              Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease, QPointF(center), gp,
                                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(rowLabel, &press);
            QApplication::sendEvent(rowLabel, &release);
            QApplication::processEvents();
            ts << "check: click-row page=" << rowPage << " id=\"" << idOf(rowToggle)
               << "\" label=\"" << rowLabel->text() << "\" toggled=" << toggles
               << " checked=" << (rowToggle->isChecked() ? 1 : 0) << "\n";
            disconnect(conn);
        } else {
            ts << "check: click-row SKIPPED (no row with hit filter)\n";
        }
    }

    // —— D. 右键菜单页：父关子灰 ——
    {
        const auto found = [this](const QString &id) -> PillToggle * {
            QWidget *wgt = m_stack ? m_stack->currentWidget() : nullptr;
            if (!wgt)
                return nullptr;
            for (PillToggle *t : wgt->findChildren<PillToggle *>()) {
                if (t->property("appMenuId").toString() == id)
                    return t;
            }
            return nullptr;
        };
        QHash<QString, QString> childToParent;
        for (PillToggle *t : pageToggles(6)) {
            const QString id = t->property("appMenuId").toString();
            const QString parent = AppMenu::parentOf(id);
            if (!id.isEmpty() && !parent.isEmpty())
                childToParent.insert(id, parent);
        }
        settle(250);
        QString parentId;
        QString childId;
        for (auto it = childToParent.cbegin(); it != childToParent.cend(); ++it) {
            if (found(it.value()) && found(it.key())) {
                parentId = it.value();
                childId = it.key();
                break;
            }
        }
        if (!parentId.isEmpty()) {
            PillToggle *parent = found(parentId);
            const bool parentInitial = parent->isChecked();
            if (!parentInitial)
                parent->click();
            settle(350);
            const bool childOnEnabled = found(childId)->isEnabled();
            found(parentId)->click();   // 父关
            settle(350);
            const bool childOffEnabled = found(childId)->isEnabled();
            clearHover();
            grab().save(outDir + QStringLiteral("/switch-appmenu-disabled.png"));
            found(parentId)->click();   // 复原
            settle(350);
            const bool childRestoredEnabled = found(childId)->isEnabled();
            ts << "check: parent-child parent=\"" << parentId << "\" child=\"" << childId
               << "\" parentInitial=" << (parentInitial ? 1 : 0)
               << " childEnabled-parentOn=" << (childOnEnabled ? 1 : 0)
               << " childEnabled-parentOff=" << (childOffEnabled ? 1 : 0)
               << " childEnabled-restored=" << (childRestoredEnabled ? 1 : 0) << "\n";
        } else {
            ts << "check: parent-child SKIPPED\n";
        }
    }

    // —— E. 键盘焦点环截图（先让输入来源切到键盘，再落焦点）——
    const auto focusShot = [this, &ts, &settle, &outDir, &pageToggles, &idOf, &clearHover](int page) {
        PillToggle *target = nullptr;
        for (PillToggle *t : pageToggles(page)) {
            if (t->isVisible() && t->isEnabled()) {
                target = t;
                break;
            }
        }
        settle(250);
        if (!target)
            return;
        QKeyEvent wake(QEvent::KeyPress, Qt::Key_F13, Qt::NoModifier);
        QApplication::sendEvent(this, &wake);
        target->setFocus(Qt::ShortcutFocusReason);
        QApplication::processEvents();
        QKeyEvent refresh(QEvent::KeyPress, Qt::Key_F13, Qt::NoModifier);
        QApplication::sendEvent(this, &refresh);
        QApplication::processEvents();
        settle(200);
        ts << "check: focus page=" << page << " id=\"" << idOf(target)
           << "\" hasFocus=" << (target->hasFocus() ? 1 : 0)
           << " kbFocus=" << (target->property("kbFocus").toBool() ? 1 : 0) << "\n";
        clearHover();
        grab().save(outDir + QStringLiteral("/switch-focus-page%1.png").arg(page));
    };
    focusShot(0);
    focusShot(6);

    ts.flush();
    f.close();
    QTimer::singleShot(0, qApp, &QCoreApplication::quit);
}

// —— 验收探针（--smoke settingscombo，见 MainWindow::runSmokeCommand）——
void SettingsDialog::probeOpenCombo(int page, int index)
{
    selectPage(page);
    QTimer::singleShot(500, this, [this, index]() {
        QList<QComboBox *> combos;
        for (QComboBox *c : findChildren<QComboBox *>()) {
            if (c->isVisible()) {
                combos << c;
            }
        }
        // 清单落盘：索引是「可见下拉」的创建顺序，换顺序时应以这份清单为准
        if (QFile f(QStringLiteral("Temp/settings-combos.txt")); f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            for (int i = 0; i < combos.size(); ++i) {
                ts << i << ": current=\"" << combos.at(i)->currentText()
                   << "\" items=" << combos.at(i)->count() << "\n";
            }
        }
        if (index >= 0 && index < combos.size()) {
            combos.at(index)->showPopup();
        }
    });
}

// ===========================================================================
// 窗口铬件：圆角底 + 边框；标题栏拖拽
// ===========================================================================

void SettingsDialog::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    if (m_centered)
        return;
    probeMark("shown", probeClock().nsecsElapsed() / 1000);
    m_centered = true;
    QWidget *host = parentWidget() ? parentWidget()->window() : nullptr;
    if (!host)
        return;
    const QRect g = host->frameGeometry();
    move(g.center() - QPoint(width() / 2, height() / 2));
}

void SettingsDialog::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    QPainterPath path;
    path.addRoundedRect(r, UiStyle::RadiusDialog, UiStyle::RadiusDialog);
    // 设置框外壳走 Fluent 定稿的「内容背景」，1px 边框也用定稿描边色；
    // 转换对话框有自己的 paintEvent，不受影响。
    p.fillPath(path, UiStyle::color(UiStyle::fluent::contentBg()));
    p.setPen(QPen(UiStyle::color(UiStyle::fluent::cardLine()), 1));
    p.drawPath(path);
}

void SettingsDialog::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && event->position().y() < kTitleBarH) {
        m_dragging = true;
        m_dragOffset = event->globalPosition().toPoint() - frameGeometry().topLeft();
        return;
    }
    QDialog::mousePressEvent(event);
}

void SettingsDialog::mouseMoveEvent(QMouseEvent *event)
{
    if (m_dragging && (event->buttons() & Qt::LeftButton))
        move(event->globalPosition().toPoint() - m_dragOffset);
    QDialog::mouseMoveEvent(event);
}

void SettingsDialog::mouseReleaseEvent(QMouseEvent *event)
{
    m_dragging = false;
    QDialog::mouseReleaseEvent(event);
}

bool SettingsDialog::nativeEvent(const QByteArray &eventType, void *message, qintptr *result)
{
#ifdef Q_OS_WIN
    // 无边框窗口没有系统边框，靠 WM_NCHITTEST 把四边/四角交回系统处理：
    // 光标形状与拖动改大小都由 Windows 原生完成，Qt 只接收 WM_SIZE 重排布局。
    // 6px 以内算边框（含四角），其余仍走客户区，标题栏拖动不受影响。
    if (eventType == QByteArrayLiteral("windows_generic_MSG")) {
        auto *msg = static_cast<MSG *>(message);
        if (msg && msg->message == WM_GETMINMAXINFO) {
            MONITORINFO monitor{};
            monitor.cbSize = sizeof(monitor);
            if (GetMonitorInfo(MonitorFromWindow(msg->hwnd, MONITOR_DEFAULTTONEAREST), &monitor)) {
                auto *bounds = reinterpret_cast<MINMAXINFO *>(msg->lParam);
                const RECT area = monitor.rcWork;
                const qreal scale = devicePixelRatioF();
                const int minW = qRound(minimumWidth() * scale);
                const int minH = qRound(minimumHeight() * scale);
                bounds->ptMinTrackSize = {minW, minH};
                bounds->ptMaxTrackSize = {qMax(minW, int(area.right - area.left)),
                                          qMax(minH, int(area.bottom - area.top))};
                *result = 0;
                return true;
            }
        }
        if (msg && msg->message == WM_NCHITTEST) {
            const int gx = static_cast<short>(msg->lParam & 0xffff);
            const int gy = static_cast<short>((msg->lParam >> 16) & 0xffff);
            POINT point{gx, gy};
            ScreenToClient(msg->hwnd, &point);
            const QPointF local = QPointF(point.x, point.y) / devicePixelRatioF();
            constexpr int kEdge = 6;
            const bool left = local.x() < kEdge;
            const bool right = local.x() >= width() - kEdge;
            const bool top = local.y() < kEdge;
            const bool bottom = local.y() >= height() - kEdge;
            int ht = 0;
            if (top && left)
                ht = HTTOPLEFT;
            else if (top && right)
                ht = HTTOPRIGHT;
            else if (bottom && left)
                ht = HTBOTTOMLEFT;
            else if (bottom && right)
                ht = HTBOTTOMRIGHT;
            else if (left)
                ht = HTLEFT;
            else if (right)
                ht = HTRIGHT;
            else if (top)
                ht = HTTOP;
            else if (bottom)
                ht = HTBOTTOM;
            if (ht != 0) {
                *result = ht;
                return true;
            }
        }
    }
#else
    // 非 Windows：无边框窗口的改大小/拖动由窗口管理器接管，不需要介入原生事件。
    (void) eventType;
    (void) message;
    (void) result;
#endif
    return QDialog::nativeEvent(eventType, message, result);
}

void SettingsDialog::keyPressEvent(QKeyEvent *event)
{
    // 搜索框内 Esc 先清搜索；Enter 不做「保存设置」。
    if (event->key() == Qt::Key_Escape && m_appMenuPage && m_appMenuPage->isVisible()) {
        auto *find = m_appMenuPage->findChild<QLineEdit *>(QStringLiteral("appMenuFind"));
        if (find && !find->text().isEmpty()) {
            find->clear();
            event->accept();
            return;
        }
    }
    if (m_search && m_search->hasFocus()
        && event->key() == Qt::Key_Escape && !m_search->text().isEmpty()) {
        m_search->clear();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        QWidget *f = focusWidget();
        // 输入类控件里回车属于控件自身（选择下拉项 / 结束键位录制 / 编辑框提交），
        // 不能顺带保存并关窗。
        if (qobject_cast<QLineEdit *>(f) || qobject_cast<QAbstractSpinBox *>(f)
            || qobject_cast<QComboBox *>(f) || qobject_cast<QKeySequenceEdit *>(f)
            || (f && qobject_cast<QKeySequenceEdit *>(f->parentWidget()))) {
            return;
        }
        accept();   // 与保存按钮同一条校验路径，冲突时不关闭窗口（P0-1）
        return;
    }
    QDialog::keyPressEvent(event); // ESC -> reject() -> 待保存询问
}

void SettingsDialog::accept()
{
    // 唯一的「保存并关闭」入口：按钮、Enter/Return、默认按钮都汇到这里。
    // 校验（键盘冲突）或写盘未通过时不调基类，窗口保持打开。
    if (!onAccepted())
        return;
    QDialog::accept();
}

void SettingsDialog::reject()
{
    // 同一次退出里，MainWindow::closeEvent 会显式调一次 reject()，Qt 关主窗口时
    // 也可能向非模态子对话框再发一次关闭。没有这层守卫会连弹两次「保存更改？」。
    if (m_prompting)
        return;
    // 关闭语义（2026-11-07，2026-11-20 批次03 修订）：普通设置已即时写盘，关闭即保留；
    // 例外是浏览页四项（缩放记忆 / 文件名浮层 / 动画帧号 / 悬浮提示）——它们按
    // 派单 §2.4 要求取消即回滚，配置与运行态一起回到进入设置时的状态。
    // 只有热键改绑是待保存项（界面语言自批次23 起改为即时项，关闭不再询问）。
    flushPendingTheme();   // 排队中的主题切换先落运行态并写盘，再决定关闭方式
    const QStringList names = pendingChangeNames();
    if (names.isEmpty()) {
        // 直接关闭：同样要确认写盘成功，不能「看着关了、其实没落盘」。
        QString error;
        if (!flushPendingWrites(&error)) {
            warnSaveFailure(error);
            return;   // 留在设置页，允许稍后重试
        }
        rollbackBrowseLiveBaseline();   // 批次03：取消 / Esc / ✕ 三链路同口径回滚
        rollbackImageProcLiveBaseline();   // 批次04：图像处理四项同口径
        rollbackImgProcBaseline();      // 批次05：图像处理/外观五项同口径回滚
        QDialog::reject();
        return;
    }

    QMessageBox box(this);
    box.setWindowTitle(tr("保存更改？"));
    // 2026-11-22 第 4 批（弹窗统一）：这是全项目唯一手工构造的确认框。
    // 图标换成 Warning（「有未保存草稿」是提醒不是提问，也不再出现蓝色问号）；
    // 三个按钮给语义 objectName：主操作中性描边、丢弃草稿用危险色文字、
    // 继续编辑保持中性——顺序沿用 Windows 习惯（保存 / 不保存 / 继续编辑）。
    box.setIcon(QMessageBox::Warning);
    box.setText(tr("有 %1 项更改尚未保存。").arg(names.size()));
    QStringList shown = names.mid(0, 4);
    if (names.size() > shown.size())
        shown << tr("等 %1 项").arg(names.size());
    box.setInformativeText(tr("待保存：%1\n\n"
                             "「不保存」只放弃这些草稿；浏览页与图像处理/外观页的即时项"
                             "（缩放记忆 / 文件名浮层 / 动画帧号 / 悬浮提示 / 强锐化 / "
                             "缓存下一张 / 缓存大小 / 大图顶部对齐 / 插值 / 快帧策略 / "
                             "翻页效果 / GIF 底色 / 画布背景）会回到进入设置时的状态，"
                             "其余即时设置保留。")
                               .arg(shown.join(QStringLiteral("、"))));
    auto *saveBtn = box.addButton(tr("保存并关闭"), QMessageBox::AcceptRole);
    auto *discardBtn = box.addButton(tr("不保存"), QMessageBox::DestructiveRole);
    auto *keepBtn = box.addButton(tr("继续编辑"), QMessageBox::RejectRole);
    saveBtn->setObjectName(QStringLiteral("dlgPrimary"));
    discardBtn->setObjectName(QStringLiteral("dlgDanger"));
    keepBtn->setObjectName(QStringLiteral("dlgNeutral"));
    box.setStyleSheet(QStringLiteral(
        // 设置窗自己是透明外壳（QDialog{background:transparent}），子对话框会继承这条
        // 规则变成全透明；这里给确认框自己补一张不透明底，观感与设置窗正文同色。
        "QMessageBox { background: %1; }"
        "QPushButton#dlgPrimary { border-color: %2; }"
        "QPushButton#dlgDanger { color: %3; border-color: transparent; }"
        "QPushButton#dlgNeutral { border-color: transparent; }")
        .arg(QLatin1String(UiStyle::fluent::contentBg()),
             QLatin1String(UiStyle::fluent::focus()),
             QLatin1String(UiStyle::fluent::error())));
    box.setDefaultButton(saveBtn);
    box.setEscapeButton(keepBtn);
    m_prompting = true;
    box.exec();
    m_prompting = false;

    if (box.clickedButton() == saveBtn) {
        accept();   // 冲突 / 写盘失败时 accept 内部已拦截，窗口保持打开
        return;
    }
    if (box.clickedButton() && box.clickedButton() != keepBtn) {
        // 不保存：丢弃热键草稿，浏览页四项回滚；其余已即时项（含界面语言）保留。
        QString error;
        if (!flushPendingWrites(&error)) {
            warnSaveFailure(error);
            return;   // 留在设置页，允许稍后重试
        }
        rollbackBrowseLiveBaseline();   // 批次03：与 Esc / ✕ 同一口径
        rollbackImageProcLiveBaseline();   // 批次04：与 Esc / ✕ 同一口径
        rollbackImgProcBaseline();      // 批次05：与 Esc / ✕ 同一口径
        QDialog::reject();   // 丢弃待保存草稿
    }
}


