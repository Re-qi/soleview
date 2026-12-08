// CtxMenu 自绘实现（右键菜单派单 2026-11-14）。
// 几何（行高 32px/内边距/分隔）沿用全局 QSS 的 QMenu 规则，这里只重画内容；
// 命中区域因此与绘制严格一致（都来自 actionGeometry）。

#include "CtxMenu.h"

#include "MenuIcons.h"
#include "UiStyle.h"

#include <QActionGroup>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QShowEvent>
#include <QToolTip>
#include <QWidgetAction>

namespace {

// —— 规格取值（完整设计规格与默认开关表.md §视觉与交互）——
// 行高不在本文件另存常量：由全局 QSS `QMenu::item { height: 32px }`（UiStyle.h
// 深色/浅色两套）给出，行矩形取自 actionGeometry；本类只在其内重画内容。
constexpr int kIconSize    = 16;
constexpr int kIconPadX    = 8;    // 行内左右各 8px
constexpr int kIconTextGap = 8;
constexpr int kMinShortcutW = 76;  // 快捷键列最小宽
constexpr int kArrowW      = 12;   // 级联箭头
constexpr int kMenuRadius  = 10;
constexpr int kRowRadius   = 6;
constexpr int kFocusRing   = 2;    // 键盘焦点内框

// —— 顶部快捷区（#70 2026-12-04：4 图标格 → 6 个「图标 + 短标签」大格；
//    2026-12-06 收成 5 大格：打开 / 复制 / 重命名 / 删除 / 置顶）——
// 横向按正文行宽等分铺满，格内 20px 线性图标 + 12px 短标签；点击区 = 整格。
// 圆角仍用项目已有档位 6px（规范禁 >10px），颜色全部走 UiStyle 令牌。
constexpr int kQuickBtnH      = 50;  // 单格高：图标 20 + 间距 4 + 标签 15 + 上下留白
constexpr int kQuickGap       = 2;   // 格间隔
constexpr int kQuickTopPad    = 4;   // 区域顶部余量
constexpr int kQuickBottomPad = 5;   // 区域底部余量
constexpr int kQuickInsetX    = 6;   // 区域左右内收
constexpr int kQuickMinBtnW   = 58;  // 每格最小宽（5 格仍把正文行宽撑到 312）
constexpr int kQuickIcon      = 20;  // 图标边长
constexpr int kQuickLabelH    = 15;  // 短标签行高
constexpr int kQuickAreaH     = kQuickTopPad + kQuickBtnH + kQuickBottomPad;  // 59
constexpr int kQuickSepBelow  = 1;   // 快捷区下方 1px 分隔（与快捷格左右同锚）
constexpr int kQuickGapBelow  = 4;   // 分隔线距首个正文行
constexpr int kQuickReserve   = kQuickAreaH + kQuickSepBelow + kQuickGapBelow; // 64
constexpr int kQuickBtnRadius = 6;   // 反馈底圆角
// 正文行宽补齐（第 1 轮返工）：带子菜单的 QMenu 会为右侧箭头列预留空间，
// 菜单宽度由快捷区决定时，正文行仍按自身自然宽排布，右侧会留下死边。
// 给顶层快捷菜单的 item 加 min-width，让正文行与快捷区同宽；87 是按当前
// UiStyle QSS（菜单 padding 8 + item 左右 padding 44 + 右侧箭头列等）标定的
// 装饰宽度，QSS 改动后需重跑 ctxmenu-report 复测。
// #88 起 min-width 按**实际格数**计算（5 格 = 225，与旧版一致；更少则收窄），
// 见 setQuickActions()。
constexpr int kQuickItemChromeW = 87;  // 正文行装饰宽（图标/勾选/快捷键/箭头列）
// 按下底：转发全局反馈套系 feedback::press()，不再本地维护色对。
inline QColor quickPressedBg() { return UiStyle::feedback::press(); }

// —— 顶部快捷区占位控件（#92 2026-12-09 治本）——
// 此前用 `QMenu#ctxQuickMenu { padding-top: 72px }` 给快捷区腾高度：Qt 的
// QStyleSheetStyle 对**不对称** padding 有双重计高缺陷——actionGeometry 已含
// 顶部 68px，QMenu::sizeHint().height() 又重复加上一遍（530px → 593px），
// 表现为「退出」行下多出 63px 空黑底；把 sizeHint 压回去又会让 Qt 的
// QMenuPrivate::actionAt 命中测试丢掉最后两行（#85）。
// 改成在菜单顶部插一枚不可激活的 QWidgetAction 占位：高度由本控件 sizeHint
// 精确给出（= kQuickReserve），QMenu 的尺寸/布局/命中测试全部按同一份
// 行矩形计算，既不会有重复计高，也不会矮到丢命中。
//   - 透明 + WA_TransparentForMouseEvents：鼠标事件穿透回 CtxMenu 自己处理；
//   - NoFocus + 动作禁用：键盘导航/回车/Esc 全部自动跳过；
//   - 只占高度，不画任何像素（快捷区由 paintEvent 自绘）。
constexpr int kQuickSpacerW = 8;
class QuickSpacerWidget : public QWidget
{
public:
    explicit QuickSpacerWidget(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        setAttribute(Qt::WA_NoSystemBackground, true);
        setFocusPolicy(Qt::NoFocus);
        setFixedHeight(kQuickReserve);
    }
    QSize sizeHint() const override { return QSize(kQuickSpacerW, kQuickReserve); }
    QSize minimumSizeHint() const override { return sizeHint(); }
};

// 设计指定的菜单专属色（规格 §视觉与交互；UiStyle 现有令牌没有这两个角色，
// 本文件内联登记，不改共享令牌表）。
QColor shortcutColor()   { return UiStyle::color(UiStyle::pick("#a7a9ad", "#606369")); }
QColor dangerIconColor() { return UiStyle::color(UiStyle::pick("#e15a50", "#c4382e")); }
QColor dangerRowBg()     { return UiStyle::fluent::dangerBg(); }       // 复用既有低饱和危险底

QString propText(const QAction *a, const char *key)
{
    const QVariant v = a->property(key);
    return v.isValid() ? v.toString() : QString();
}

bool hasFlag(const QAction *a, const char *key)
{
    const QVariant v = a->property(key);
    return v.isValid() && v.toBool();
}

bool anySubmenu(const QList<QAction *> &acts)
{
    for (const QAction *a : acts) {
        if (a->menu()) {
            return true;
        }
    }
    return false;
}

void drawCheck(QPainter &p, const QPointF &center, const QColor &c, bool radio)
{
    if (radio) {
        p.setPen(Qt::NoPen);
        p.setBrush(c);
        p.drawEllipse(center, 2.6, 2.6);
        return;
    }
    QPen pen(c, 1.6);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    QPainterPath path;
    path.moveTo(center.x() - 3.6, center.y() + 0.2);
    path.lineTo(center.x() - 1.0, center.y() + 2.8);
    path.lineTo(center.x() + 4.0, center.y() - 2.8);
    p.drawPath(path);
}

void drawLock(QPainter &p, const QPointF &center, const QColor &c)
{
    QPen pen(c, 1.2);
    pen.setCapStyle(Qt::RoundCap);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    p.drawRect(QRectF(center.x() - 2.6, center.y() - 1.4, 5.2, 4.4));
    p.drawArc(QRectF(center.x() - 2.0, center.y() - 4.2, 4.0, 4.0), 0, 180 * 16);
}

} // namespace

CtxMenu::CtxMenu(QWidget *parent, Presentation presentation)
    : QMenu(parent), m_presentation(presentation)
{
    // 标签 14px（2026-11-22 统一字号）：菜单尺寸与绘制同源（QSS 字号不作用于本菜单排版）。
    setFont(UiStyle::font(14));
    // QMenu 默认吞掉 action tooltip；显式打开后由基类自管的悬停链路弹出，
    // 不走 popup 激活期间被封的 QHelpEvent 通道。
    setToolTipsVisible(true);
}

void CtxMenu::setActionIcon(const QAction *action, const char *iconId)
{
    m_actionIcons.insert(action, QString::fromLatin1(iconId));
}

QString CtxMenu::displayLabel(const QAction *action) const
{
    if (m_presentation == Presentation::ContextMenu) {
        const QString label = propText(action, kLabelProp);
        if (!label.isEmpty())
            return label;
    }
    return action->text().section(QLatin1Char('\t'), 0, 0);
}

QString CtxMenu::displayQuickLabel(const QAction *action) const
{
    const QString quick = propText(action, kQuickLabelProp);
    return quick.isEmpty() ? displayLabel(action) : quick;
}

QString CtxMenu::displayShortcut(const QAction *action) const
{
    if (m_presentation == Presentation::ContextMenu) {
        const QString shortcut = propText(action, kShortcutProp);
        if (!shortcut.isEmpty())
            return shortcut;
    }
    const QString text = action->text();
    const qsizetype tab = text.indexOf(QLatin1Char('\t'));
    return tab >= 0 ? text.mid(tab + 1) : action->shortcut().toString(QKeySequence::NativeText);
}

bool CtxMenu::hasShortcutColumn(const QList<QAction *> &acts) const
{
    for (const QAction *action : acts) {
        if (!action->isSeparator() && !displayShortcut(action).isEmpty())
            return true;
    }
    return false;
}

void CtxMenu::setMinWidth(int w)
{
    m_minWidth = w;
    setMinimumWidth(w);
}

// ---------------------------------------------------------------------------
// 顶部快捷区（解冻增量 2026-11-14）：与正文共用同一批真实 QAction。
// #92 起顶部 64px 空间改由一枚占位 QWidgetAction 提供（见 QuickSpacerWidget），
// 不再用不对称 QSS padding-top——后者会让 Qt 重复计高、底部多出空黑底。
// 绘制/悬停/按下/键盘/Tooltip 全部由本类自管，不复制行为实现——
// 触发直接走 QAction::trigger()，可用/勾选实时读动作本体。
// ---------------------------------------------------------------------------

void CtxMenu::setQuickActions(const QList<QAction *> &acts)
{
    m_quick = acts;
    m_quickHover = m_quickPressed = m_quickFocus = -1;
    setObjectName(QStringLiteral("ctxQuickMenu"));
    if (acts.isEmpty()) {
        // 用户把快捷区清空（0 格）：占位、整行与下方分隔都不出现，菜单宽回到
        // 正文自身尺寸，不保留 5 格的空位。
        removeQuickSpacer();
        setStyleSheet(QString());
        updateGeometry();
        update();
        return;
    }
    // 占位永远在最顶部（本函数可能在正文 addAction 之后才调用，见
    // MainWindow::buildContextMenu 末尾的 setQuickActions(quick)）。
    ensureQuickSpacer();
    // 正文行最小宽按**实际格数**算（#88）：5 格 = 225px（与旧版 5 格观感一致），
    // 更少则跟着收窄，菜单不再为已经不存在的格子留宽度。格数很少时快捷区一行
    // 本来就比正文行窄，不需要这条规则（宽度由 sizeHint 统一取大值）。
    const int cells = int(acts.size());
    const int minItemW = 2 * kQuickInsetX + cells * kQuickMinBtnW
                         + (cells - 1) * kQuickGap - kQuickItemChromeW;
    QString sheet;
    if (minItemW > 0) {
        sheet = QStringLiteral("QMenu#ctxQuickMenu::item { min-width: %1px; }").arg(minItemW);
    }
    setStyleSheet(sheet);
    updateGeometry();
    update();
}

void CtxMenu::ensureQuickSpacer()
{
    if (!m_quickSpacer) {
        m_quickSpacer = new QWidgetAction(this);
        m_quickSpacer->setProperty(kQuickSpacerProp, true);
        // 禁用：Qt 的键盘导航、回车激活、悬停高亮都会自动跳过它，
        // 不需要在每个导航分支里额外打补丁。
        m_quickSpacer->setEnabled(false);
        m_quickSpacer->setDefaultWidget(new QuickSpacerWidget());
    }
    if (actions().value(0) != m_quickSpacer) {
        if (actions().contains(m_quickSpacer)) {
            removeAction(m_quickSpacer);
        }
        if (QAction *first = actions().value(0)) {
            insertAction(first, m_quickSpacer);
        } else {
            addAction(m_quickSpacer);
        }
    }
}

void CtxMenu::removeQuickSpacer()
{
    if (!m_quickSpacer) {
        return;
    }
    QAction *spacer = m_quickSpacer;
    m_quickSpacer = nullptr;
    // 先摘出菜单再延迟删除：若恰好在弹出期间被调用，Qt 可能仍持有它的
    // widget/rect，下一拍释放最稳。
    removeAction(spacer);
    spacer->deleteLater();
}

int CtxMenu::quickBodyTop() const
{
    for (QAction *a : actions()) {
        if (isQuickSpacer(a) || a->isSeparator()) {
            continue;
        }
        return actionGeometry(a).top();
    }
    return contentsMargins().top();
}

void CtxMenu::quickGeometry(QVector<QRect> *buttons, int *sepBelowY) const
{
    buttons->clear();
    const int bodyTop = quickBodyTop();
    int bodyLeft = 0;
    int bodyRight = width();
    for (QAction *a : actions()) {
        if (isQuickSpacer(a) || a->isSeparator()) {
            continue;
        }
        const QRect g = actionGeometry(a);
        bodyLeft = g.left();
        bodyRight = g.right();
        break;
    }
    // 快捷区在首条正文行上方：59px 区域 + 1px 分隔 + 4px 间距 = 64px 预留
    // （由顶部占位动作提供，见 QuickSpacerWidget）。5 格按正文行宽等分，
    // 余数补给前几格，从而横向铺满、不再留右侧空白；窄菜单由 sizeHint 的最小宽兜底。
    const int areaTop = bodyTop - kQuickReserve;
    const int y = areaTop + kQuickTopPad;
    const int contentLeft = bodyLeft + kQuickInsetX;
    const int contentRight = bodyRight - kQuickInsetX;
    const int count = m_quick.size();
    if (count > 0) {
        const int available = qMax(0, contentRight - contentLeft + 1)
                              - (count - 1) * kQuickGap;
        const int base = qMax(kQuickMinBtnW, available / count);
        const int rem = qMax(0, available - base * count);
        int x = contentLeft;
        for (int i = 0; i < count; ++i) {
            const int w = base + (i < rem ? 1 : 0);
            buttons->append(QRect(x, y, w, kQuickBtnH));
            x += w + kQuickGap;
        }
    }
    if (sepBelowY) {
        *sepBelowY = bodyTop - kQuickGapBelow - 1;
    }
}

QRect CtxMenu::quickButtonRect(int idx) const
{
    QVector<QRect> btns;
    quickGeometry(&btns, nullptr);
    return idx >= 0 && idx < btns.size() ? btns.at(idx) : QRect();
}

int CtxMenu::quickIndexAt(const QPoint &pos) const
{
    QVector<QRect> btns;
    quickGeometry(&btns, nullptr);
    for (int i = 0; i < btns.size(); ++i) {
        if (btns.at(i).contains(pos)) {
            return i;
        }
    }
    return -1;
}

void CtxMenu::triggerQuick(int idx)
{
    QAction *a = m_quick.value(idx);
    if (!a || !a->isEnabled()) {
        return;
    }
    // 同一动作对象：触发 = 正文点击/快捷键同一条路径（含删除确认）
    a->trigger();
    close();
}

void CtxMenu::leaveEvent(QEvent *event)
{
    // 鼠标从菜单顶部/左右边缘直接移出时不会经过 mouseMove 的“离开快捷区”分支，
    // 这里统一清掉快捷区悬停与自管 Tooltip，避免高亮和提示残留。
    m_quickHover = -1;
    QToolTip::hideText();
    update();
    QMenu::leaveEvent(event);
}

void CtxMenu::mouseMoveEvent(QMouseEvent *event)
{
    m_keyboardNavigation = false;
    update();
    if (!m_quick.isEmpty()) {
        if (event->pos().y() < quickBodyTop()) {
            const int idx = quickIndexAt(event->pos());
            if (m_quickHover != idx) {
                m_quickHover = idx;
                // 快捷区是自绘区域，QMenu 的 action tooltip 通道不覆盖这里，
                // 悬停时自行弹出「完整名称 (快捷键)」提示。
                if (idx >= 0) {
                    QAction *a = m_quick.at(idx);
                    QString tip = displayLabel(a);
                    const QString sc = displayShortcut(a);
                    if (!sc.isEmpty()) {
                        tip += QStringLiteral(" (%1)").arg(sc);
                    }
                    QToolTip::showText(event->globalPosition().toPoint(), tip, this);
                } else {
                    QToolTip::hideText();
                }
                update();
            }
            setActiveAction(nullptr);   // 悬停快捷区时不亮正文行
            event->accept();
            return;
        }
        if (m_quickHover != -1) {
            m_quickHover = -1;
            QToolTip::hideText();
            update();
        }
    }
    QMenu::mouseMoveEvent(event);
}

void CtxMenu::mousePressEvent(QMouseEvent *event)
{
    if (!m_quick.isEmpty() && event->button() == Qt::LeftButton) {
        const int idx = quickIndexAt(event->pos());
        if (idx >= 0 && m_quick.at(idx)->isEnabled()) {
            m_quickPressed = idx;
            update();
            event->accept();
            return;
        }
    }
    if (m_quickPressed != -1) {
        m_quickPressed = -1;
        update();
    }
    QMenu::mousePressEvent(event);
}

void CtxMenu::mouseReleaseEvent(QMouseEvent *event)
{
    if (m_quickPressed >= 0) {
        const int pressed = m_quickPressed;
        m_quickPressed = -1;
        update();
        if (event->button() == Qt::LeftButton
            && quickButtonRect(pressed).contains(event->pos())) {
            triggerQuick(pressed);
            event->accept();
            return;
        }
    }
    QMenu::mouseReleaseEvent(event);
}

void CtxMenu::keyPressEvent(QKeyEvent *event)
{
    m_keyboardNavigation = true;
    update();
    // —— 焦点在快捷区：左右切换、下进正文、回车/空格触发 ——
    if (m_quickFocus >= 0 && !m_quick.isEmpty()) {
        switch (event->key()) {
        case Qt::Key_Left:
        case Qt::Key_Right: {
            const int dir = event->key() == Qt::Key_Left ? -1 : 1;
            int i = m_quickFocus;
            for (int step = 0; step < m_quick.size(); ++step) {
                i = (i + dir + m_quick.size()) % m_quick.size();
                if (m_quick.at(i)->isEnabled()) {
                    break;
                }
            }
            if (i != m_quickFocus && m_quick.at(i)->isEnabled()) {
                m_quickFocus = i;
                update();
            }
            event->accept();
            return;
        }
        case Qt::Key_Down: {
            m_quickFocus = -1;
            for (QAction *a : actions()) {
                if (!isQuickSpacer(a) && !a->isSeparator() && a->isEnabled()) {
                    setActiveAction(a);
                    break;
                }
            }
            update();
            event->accept();
            return;
        }
        case Qt::Key_Return:
        case Qt::Key_Enter:
        case Qt::Key_Space:
            triggerQuick(m_quickFocus);
            event->accept();
            return;
        case Qt::Key_Up:
            event->accept();   // 快捷区之上无内容
            return;
        default:
            break;
        }
        QMenu::keyPressEvent(event);   // Esc 等交回基类
        return;
    }
    // —— 正文首行向上：返回快捷区（优先同命令按钮，否则首个可用按钮）——
    if (event->key() == Qt::Key_Up && !m_quick.isEmpty()) {
        QAction *firstBody = nullptr;
        for (QAction *a : actions()) {
            if (!isQuickSpacer(a) && !a->isSeparator() && a->isEnabled()) {
                firstBody = a;
                break;
            }
        }
        if (firstBody && activeAction() == firstBody) {
            int idx = -1;
            for (int i = 0; i < m_quick.size(); ++i) {
                if (m_quick.at(i) == firstBody && m_quick.at(i)->isEnabled()) {
                    idx = i;
                    break;
                }
            }
            if (idx < 0) {
                for (int i = 0; i < m_quick.size(); ++i) {
                    if (m_quick.at(i)->isEnabled()) {
                        idx = i;
                        break;
                    }
                }
            }
            if (idx >= 0) {
                m_quickFocus = idx;
                setActiveAction(nullptr);
                update();
                event->accept();
                return;
            }
        }
    }
    QMenu::keyPressEvent(event);
}

QString CtxMenu::actionToolTip(const QAction *a, const QRect &row,
                               bool shortcutCol, bool arrowCol,
                               const QFontMetrics &fmL, const QFontMetrics &fmS) const
{
    const QString label = displayLabel(a);
    const QString shortcut = displayShortcut(a);

    // 列几何与 paintEvent 一致：图标 → 标签 → 勾/点列 → 快捷键列 → 箭头。
    const qreal x = row.left() + kIconPadX + kIconSize + kIconTextGap;
    qreal arrowRight = 0;
    if (arrowCol && a->menu()) {
        arrowRight = row.right() - kIconPadX;
    }
    qreal shortcutRight = arrowRight > 0 ? arrowRight - kArrowW - 6
                                         : row.right() - kIconPadX;
    qreal shortcutLeft = 0;
    if (shortcutCol) {
        const int sw = qMax(kMinShortcutW, fmS.horizontalAdvance(shortcut) + 10);
        shortcutLeft = shortcutRight - sw;
    }
    qreal labelRight = shortcutCol ? shortcutLeft - 6 : shortcutRight - 6;
    if (!shortcutCol && (a->isCheckable() || hasFlag(a, kRadioProp))) {
        labelRight -= 18;   // 勾/点列预留（与 sizeHint 的 18px 同口径）
    }
    const int labelAvail = qMax(0, int(labelRight - x));
    const int scAvail = qMax(0, int(shortcutRight - shortcutLeft));
    const bool labelTrunc = labelAvail > 0
        && fmL.elidedText(label, Qt::ElideRight, labelAvail) != label;
    const bool scTrunc = shortcutCol && !shortcut.isEmpty()
        && fmS.elidedText(shortcut, Qt::ElideRight, scAvail) != shortcut;

    QString tip;
    if (labelTrunc) {
        tip = label;
    }
    if (scTrunc) {
        tip = tip.isEmpty() ? shortcut : tip + QStringLiteral("\n") + shortcut;
    }
    return tip;
}

void CtxMenu::showEvent(QShowEvent *event)
{
    QMenu::showEvent(event);

    // 菜单原生 tooltip 通道：按当前行布局复算截断，只给真被省略的行挂完整文本；
    // 未截断行清空，避免正常行悬停被提示打扰。列宽口径与 paintEvent / actionToolTip
    // 保持同一份，不另算一套。
    const QList<QAction *> acts = actions();
    const QFont fLabel = UiStyle::font(14);
    const QFont fShort = UiStyle::font(12);
    const QFontMetrics fmL(fLabel);
    const QFontMetrics fmS(fShort);
    const bool shortcutCol = hasShortcutColumn(acts);
    const bool arrowCol = anySubmenu(acts);
    for (QAction *a : acts) {
        if (a->isSeparator() || isQuickSpacer(a)) {
            continue;
        }
        const QRect row = actionGeometry(a);
        a->setToolTip(actionToolTip(a, row, shortcutCol, arrowCol, fmL, fmS));
    }
}

QSize CtxMenu::sizeHint() const
{
    const QList<QAction *> acts = actions();
    const QFont fLabel = UiStyle::font(14);
    const QFont fShort = UiStyle::font(12);
    const QFontMetrics fmL(fLabel);
    const QFontMetrics fmS(fShort);

    const bool shortcutCol = hasShortcutColumn(acts);
    const bool arrowCol = anySubmenu(acts);
    int content = 0;
    for (const QAction *a : acts) {
        if (a->isSeparator() || isQuickSpacer(a)) {
            continue;
        }
        int w = kIconPadX + kIconSize + kIconTextGap + fmL.horizontalAdvance(displayLabel(a));
        if (a->isCheckable() || hasFlag(a, kRadioProp)) {
            w += 18;   // 勾/点列
        }
        if (shortcutCol) {
            w += qMax(kMinShortcutW, fmS.horizontalAdvance(displayShortcut(a)) + 10);
        }
        if (arrowCol && a->menu()) {
            w += kArrowW + 6;
        }
        w += kIconPadX;
        content = qMax(content, w);
    }
    // 外框内边距（全局 QSS QMenu padding 4px）+ 1px 描边。
    content += 8 + 2;
    // 快捷区一行所需宽度（按实际格数，窄窗下不被正文行宽挤压）。
    const int quickRowW = m_quick.isEmpty()
                              ? 0
                              : 2 * kQuickInsetX + int(m_quick.size()) * kQuickMinBtnW
                                    + (int(m_quick.size()) - 1) * kQuickGap + 8 + 2;

    // 宽度直接按内容定：正文最宽行 / m_minWidth / 快捷区一行宽，三者取大。
    // 不再用 QMenu::sizeHint() 的宽度 —— 带 QSS 单侧 padding 且只剩 1 个快捷格时
    // Qt 会把宽度算成两倍（实测 1 格 508px vs 正文 256px）。高度则**必须**用
    // Qt 自己的口径，见下。
    QSize sh = QMenu::sizeHint();
    sh.setWidth(qMax(qMax(m_minWidth, content), quickRowW));

    // #92 治本：顶部空间改由占位 QWidgetAction 提供后，Qt 不再重复计高，
    // QMenu::sizeHint().height() 与「末行下沿 + 底部内边距」几乎精确重合
    // （实测差 4px = 全局 QSS padding 底部 4px），底部不会再冒出 60px+ 空黑底。
    //
    // #85 底线：高度**绝不能**压到 QMenu::sizeHint() 以下。Qt 的鼠标命中测试
    // （QMenuPrivate::actionAt 走 d->items 的 rect）是在**自身**尺寸口径下做的：
    // 窗口高度一旦小于 Qt 自己算出的高度，超出部分的动作行就再也命中不到
    // （历史实测：窗口 530px、quit 行 bottom=525 仍在窗口内，但 Qt 从 y=452
    // 起全部返回 NULL）。因此取 Qt 高度与 rowsBottom+3 的较大值，两者正常时相等。
    int rowsBottom = 0;
    for (QAction *action : acts) {
        if (isQuickSpacer(action)) {
            continue;
        }
        const QRect row = actionGeometry(action);
        if (row.isValid())
            rowsBottom = qMax(rowsBottom, row.bottom() + 1);
    }
    const int qtHeight = QMenu::sizeHint().height();
    sh.setHeight(rowsBottom > 0 ? qMax(qtHeight, rowsBottom + 3) : qtHeight);
    return sh;
}

void CtxMenu::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    // 菜单与图片信息浮层共用底色。嵌套窗口使用实底，避免半透明区域混黑。
    QPainterPath bgPath;
    bgPath.addRoundedRect(QRectF(rect()), kMenuRadius, kMenuRadius);
    const bool translucent = UiStyle::blurMaterial() && !property("appmenu.opaque").toBool();
    p.fillPath(bgPath, translucent ? UiStyle::hud::plateTint() : UiStyle::hud::plateSolid());

    const QList<QAction *> acts = actions();
    const QFont fLabel = UiStyle::font(14);
    const QFont fShort = UiStyle::font(12);
    const QFontMetrics fmL(fLabel);
    const QFontMetrics fmS(fShort);
    const bool shortcutCol = hasShortcutColumn(acts);
    const bool arrowCol = anySubmenu(acts);
    const QColor colText = UiStyle::hud::valText();
    const QColor colDisabled = QColor(UiStyle::menuDisabled());
    const QColor colHover = UiStyle::feedback::hover();
    const QPoint cursor = mapFromGlobal(QCursor::pos());

    // —— 顶部快捷区（#70）：5 格「20px 图标 + 12px 短标签」等分铺满，悬停/
    //    按下/焦点/危险四态；格内不再塞短分隔，分隔线只在快捷区下方与正文原位。
    if (!m_quick.isEmpty()) {
        QVector<QRect> btns;
        int sepBelowY = -1;
        quickGeometry(&btns, &sepBelowY);
        // 悬停优先用鼠标移动记录的格（探针可直接指定），没有时再按真实光标现算；
        // 键盘导航时让位给焦点环。
        const int hoverIdx = m_keyboardNavigation ? -1
                            : (m_quickHover >= 0 ? m_quickHover
                                                 : quickIndexAt(cursor));
        for (int i = 0; i < m_quick.size(); ++i) {
            QAction *qa = m_quick.at(i);
            const QRect r = btns.at(i);
            const bool enabled = qa->isEnabled();
            const bool danger = hasFlag(qa, kDangerProp);
            // 反馈底：按下 > 悬停（删除用危险底）；默认透明
            QColor bg;
            if (i == m_quickPressed && enabled) {
                bg = quickPressedBg();
            } else if (i == hoverIdx && enabled) {
                bg = danger ? dangerRowBg() : colHover;
            }
            if (bg.isValid()) {
                QPainterPath bgPath;
                bgPath.addRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5),
                                      kQuickBtnRadius, kQuickBtnRadius);
                p.fillPath(bgPath, bg);
            }
            // 键盘焦点：2px 蓝色内框，独立于悬停/勾选
            if (m_keyboardNavigation && i == m_quickFocus && enabled) {
                QPainterPath ring;
                ring.addRoundedRect(QRectF(r).adjusted(1.0, 1.0, -1.0, -1.0),
                                    kQuickBtnRadius, kQuickBtnRadius);
                QPen ringPen(UiStyle::interactive(), kFocusRing);
                ringPen.setJoinStyle(Qt::RoundJoin);
                p.setPen(ringPen);
                p.setBrush(Qt::NoBrush);
                p.drawPath(ring);
            }
            // 图标在上、短标签在下；禁用降对比度；删除固定危险色。
            const QString iconId = propText(qa, kIconProp);
            const QRectF iconRect(r.center().x() - kQuickIcon / 2.0,
                                  r.top() + kQuickTopPad + 2.0,
                                  kQuickIcon, kQuickIcon);
            if (!iconId.isEmpty()) {
                const QColor ic = !enabled ? colDisabled
                                : danger   ? dangerIconColor()
                                           : colText;
                MenuIcons::paint(p, iconId, iconRect, ic);
            }
            // 短标签字号自适应：12px 起，遇到 en Rename / de Umbenennen /
            // fr Renommer 等长词时逐级降到 9px，再超宽才省略，避免严重截断。
            const QString labelText = displayQuickLabel(qa);
            const QRect labelRect(r.left() + 1, r.bottom() - kQuickLabelH - 3,
                                  r.width() - 2, kQuickLabelH);
            QFont fQ = UiStyle::font(12);
            for (int px = 12; px >= 9; --px) {
                fQ.setPixelSize(px);
                if (QFontMetrics(fQ).horizontalAdvance(labelText) <= labelRect.width()) {
                    break;
                }
            }
            const QFontMetrics fmQ(fQ);
            p.setFont(fQ);
            p.setPen(enabled ? colText : colDisabled);
            const QString label = fmQ.elidedText(labelText, Qt::ElideRight,
                                                 labelRect.width());
            p.drawText(labelRect, Qt::AlignHCenter | Qt::AlignVCenter, label);
            // 勾选反映：可勾动作勾选中时图标右上角中性小圆点（与文字项勾选同步）
            if (qa->isCheckable() && qa->isChecked()) {
                p.setPen(Qt::NoPen);
                p.setBrush(enabled ? colText : colDisabled);
                p.drawEllipse(QPointF(iconRect.right(), iconRect.top()), 2.4, 2.4);
            }
        }
        // 快捷区下方 1px 分隔：与快捷格左右边缘同锚（比正文行宽更直观），
        // 距首个正文行 4px；正文内部的分隔线仍在各自原位不动。
        if (sepBelowY >= 0 && !btns.isEmpty()) {
            p.setPen(QPen(UiStyle::hud::chartLine(), 1.0));
            p.drawLine(QPoint(btns.first().left(), sepBelowY),
                       QPoint(btns.last().right(), sepBelowY));
        }
    }

    for (QAction *a : acts) {
        if (isQuickSpacer(a)) {
            continue;   // 顶部占位不参与自绘（快捷区在下一段单独画）
        }
        const QRect row = actionGeometry(a);
        if (a->isSeparator()) {
            // 分隔线 1px，左右缩进 7px，上下各留 4px（QSS 已给条目高度，这里只画线）。
            const int y = row.center().y();
            p.setPen(QPen(UiStyle::hud::chartLine(), 1.0));
            p.drawLine(QPoint(row.left() + 7, y), QPoint(row.right() - 7, y));
            continue;
        }
        if (!row.isValid() || row.width() <= 0) {
            continue;
        }

        const bool enabled = a->isEnabled();
        const bool context = m_presentation == Presentation::ContextMenu;
        const QString iconId = context ? propText(a, kIconProp) : m_actionIcons.value(a);
        const bool danger = context ? hasFlag(a, kDangerProp) : iconId == QLatin1String("trash");
        const bool hovered = !m_keyboardNavigation && row.contains(cursor);
        const bool focused = m_keyboardNavigation && (a == activeAction());
        const bool dangerHover = danger && enabled && hovered;

        // —— 行底 ——
        QColor rowBg;
        if (dangerHover) {
            rowBg = dangerRowBg();
        } else if ((hovered || focused) && enabled) {
            rowBg = colHover;
        }
        if (rowBg.isValid()) {
            QPainterPath rowPath;
            rowPath.addRoundedRect(QRectF(row).adjusted(1, 1, -1, -1), kRowRadius, kRowRadius);
            p.fillPath(rowPath, rowBg);
        }
        // —— 列布局（规格：图标 16 → 8px → 标签 14px → 勾/点列 → 快捷键列(≥76) → 箭头）——
        const qreal iconX = row.left() + kIconPadX;
        const qreal iconY = row.center().y() - kIconSize / 2.0;
        qreal x = iconX + kIconSize + kIconTextGap;
        const QString label = displayLabel(a);
        const QString shortcut = displayShortcut(a);

        qreal arrowRight = 0;
        if (arrowCol && a->menu()) {
            arrowRight = row.right() - kIconPadX;
        }
        qreal shortcutRight = arrowRight > 0 ? arrowRight - kArrowW - 6 : row.right() - kIconPadX;
        qreal shortcutLeft = 0;
        if (shortcutCol) {
            const int sw = qMax(kMinShortcutW, fmS.horizontalAdvance(shortcut) + 10);
            shortcutLeft = shortcutRight - sw;
        }

        // 图标（危险行固定危险色；禁用灰；正常主文色）
        if (!iconId.isEmpty()) {
            const QColor ic = !enabled ? colDisabled
                            : danger   ? dangerIconColor()
                                       : colText;
            MenuIcons::paint(p, iconId, QRectF(iconX, iconY, kIconSize, kIconSize), ic);
        }

        // 标签（危险行文字保持中性主文色，规格 §视觉与交互）
        p.setFont(fLabel);
        p.setPen(enabled ? colText : colDisabled);
        // 列宽预算：先扣快捷键列实占宽度；无快捷键列时给勾/点列预留。超长按右省略，
        // 完整文本由菜单原生 tooltip 通道给出（showEvent 按同口径判定后挂到 action）。
        qreal labelRight = shortcutCol ? shortcutLeft - 6 : shortcutRight - 6;
        if (!shortcutCol && (a->isCheckable() || hasFlag(a, kRadioProp))) {
            labelRight -= 18;
        }
        const int labelAvail = qMax(0, int(labelRight - x));
        const QString labelShown = fmL.elidedText(label, Qt::ElideRight, labelAvail);
        p.drawText(QRectF(x, row.top(), labelAvail, row.height()),
                   Qt::AlignVCenter | Qt::AlignLeft | (context ? 0 : Qt::TextShowMnemonic), labelShown);
        x += fmL.horizontalAdvance(labelShown);
        if (context && hasFlag(a, kLockProp)) {
            drawLock(p, QPointF(x + 8, row.center().y()), shortcutColor());
        }

        // 勾 / 单选点：仅勾选中的行绘制，位置在快捷键列左侧独立列
        //（无快捷键列时贴右缘）
        if (a->isCheckable() && a->isChecked()) {
            const qreal markX = shortcutCol && shortcutLeft > 0 ? shortcutLeft - 6 : shortcutRight - 10;
            const bool radio = context ? hasFlag(a, kRadioProp)
                                       : a->actionGroup() && a->actionGroup()->isExclusive();
            drawCheck(p, QPointF(markX, row.center().y()), enabled ? colText : colDisabled, radio);
        }

        // 快捷键（12px 右对齐；超长按列宽右省略，完整文本走 tooltip）
        if (shortcutCol && !shortcut.isEmpty()) {
            p.setFont(fShort);
            p.setPen(enabled ? shortcutColor() : colDisabled);
            const int scAvail = qMax(0, int(shortcutRight - shortcutLeft));
            const QString shortcutShown = fmS.elidedText(shortcut, Qt::ElideRight, scAvail);
            p.drawText(QRectF(shortcutLeft, row.top(), scAvail, row.height()),
                       Qt::AlignVCenter | Qt::AlignRight, shortcutShown);
        }

        // 级联箭头 12px
        if (arrowRight > 0) {
            const QPointF tip(arrowRight - kArrowW + 3.0, row.center().y());
            QPen pen(enabled ? shortcutColor() : colDisabled, 1.5);
            pen.setCapStyle(Qt::RoundCap);
            pen.setJoinStyle(Qt::RoundJoin);
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
            QPainterPath path;
            path.moveTo(tip.x() - 3.6, tip.y() - 4.2);
            path.lineTo(tip.x() + 1.2, tip.y());
            path.lineTo(tip.x() - 3.6, tip.y() + 4.2);
            p.drawPath(path);
        }
    }
}
