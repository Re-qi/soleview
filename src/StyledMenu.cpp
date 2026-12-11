// StyledMenu 自绘实现（#98 / #99 拆类 2026-12-09）。
// 几何（行高 32px/内边距/分隔）沿用全局 QSS 的 QMenu 规则，这里只重画内容；
// 命中区域因此与绘制严格一致（都来自 actionGeometry）。

#include "StyledMenu.h"

#include "MenuIcons.h"
#include "UiStyle.h"

#include <QActionGroup>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QShowEvent>
#include <QToolTip>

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

StyledMenu::StyledMenu(QWidget *parent, Presentation presentation)
    : QMenu(parent), m_presentation(presentation)
{
    // 标签 14px（2026-11-22 统一字号）：菜单尺寸与绘制同源（QSS 字号不作用于本菜单排版）。
    setFont(UiStyle::font(14));
    // QMenu 默认吞掉 action tooltip；显式打开后由基类自管的悬停链路弹出，
    // 不走 popup 激活期间被封的 QHelpEvent 通道。
    setToolTipsVisible(true);
}

void StyledMenu::setActionIcon(const QAction *action, const char *iconId)
{
    m_actionIcons.insert(action, QString::fromLatin1(iconId));
}

bool StyledMenu::isNonBodyAction(const QAction *) const
{
    return false;
}

QString StyledMenu::displayLabel(const QAction *action) const
{
    if (m_presentation == Presentation::ContextMenu) {
        const QString label = propText(action, kLabelProp);
        if (!label.isEmpty())
            return label;
    }
    return action->text().section(QLatin1Char('\t'), 0, 0);
}

QString StyledMenu::displayShortcut(const QAction *action) const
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

bool StyledMenu::hasShortcutColumn(const QList<QAction *> &acts) const
{
    for (const QAction *action : acts) {
        if (!action->isSeparator() && !isNonBodyAction(action)
            && !displayShortcut(action).isEmpty())
            return true;
    }
    return false;
}

bool StyledMenu::hasArrowColumn(const QList<QAction *> &acts) const
{
    for (const QAction *action : acts) {
        if (!action->isSeparator() && !isNonBodyAction(action) && action->menu())
            return true;
    }
    return false;
}

void StyledMenu::setMinWidth(int w)
{
    m_minWidth = w;
    setMinimumWidth(w);
}

QString StyledMenu::actionToolTip(const QAction *a, const QRect &row,
                                  bool shortcutCol, bool arrowCol,
                                  const QFontMetrics &fmL, const QFontMetrics &fmS) const
{
    const QString label = displayLabel(a);
    const QString shortcut = displayShortcut(a);

    // 列几何与 paintEvent 一致：图标 → 标签 → 勾/点列 → 快捷键列 → 箭头。
    // 右边界一律以窗口真实右缘 rect().right() 为准，不用 actionGeometry().right()：
    // 自绘宽度与 Qt 原生布局口径不同，row.right() 会越过窗口右缘，导致快捷键被裁。
    const qreal x = row.left() + kIconPadX + kIconSize + kIconTextGap;
    const qreal menuRight = rect().right();
    qreal arrowRight = 0;
    if (arrowCol && a->menu()) {
        arrowRight = menuRight - kIconPadX;
    }
    qreal shortcutRight = arrowRight > 0 ? arrowRight - kArrowW - 6
                                         : menuRight - kIconPadX;
    // #105：无快捷键行不再让出快捷键列，标签可用到右缘（或箭头左侧）。
    const bool hasShortcut = shortcutCol && !shortcut.isEmpty();
    qreal shortcutLeft = 0;
    if (hasShortcut) {
        const int sw = qMax(kMinShortcutW, fmS.horizontalAdvance(shortcut) + 10);
        shortcutLeft = shortcutRight - sw;
    }
    qreal labelRight = hasShortcut ? shortcutLeft - 6 : shortcutRight - 6;
    if (!hasShortcut && (a->isCheckable() || hasFlag(a, kRadioProp))) {
        labelRight -= 18;   // 勾/点列预留（与 sizeHint 的 18px 同口径）
    }
    const int labelAvail = qMax(0, int(labelRight - x));
    const int scAvail = hasShortcut ? qMax(0, int(shortcutRight - shortcutLeft)) : 0;
    const bool labelTrunc = labelAvail > 0
        && fmL.elidedText(label, Qt::ElideRight, labelAvail) != label;
    const bool scTrunc = hasShortcut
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

int StyledMenu::contentWidth(const QList<QAction *> &acts, bool shortcutCol, bool arrowCol) const
{
    const QFontMetrics fmL(UiStyle::font(14));
    const QFontMetrics fmS(UiStyle::font(12));
    int content = 0;
    for (const QAction *a : acts) {
        if (a->isSeparator() || isNonBodyAction(a)) {
            continue;
        }
        int w = kIconPadX + kIconSize + kIconTextGap + fmL.horizontalAdvance(displayLabel(a));
        if (a->isCheckable() || hasFlag(a, kRadioProp)) {
            w += 18;   // 勾/点列
        }
        // #105：只有真正带快捷键的行才让出快捷键列。旧口径按「整张菜单含快捷键」
        // 给每一行都加 ≥76px，长文本行被白撑宽（实测 420px vs Qt 原生 256px）。
        const QString shortcut = displayShortcut(a);
        if (shortcutCol && !shortcut.isEmpty()) {
            w += qMax(kMinShortcutW, fmS.horizontalAdvance(shortcut) + 10);
        }
        if (arrowCol && a->menu()) {
            w += kArrowW + 6;
        }
        w += kIconPadX;
        content = qMax(content, w);
    }
    // 外框内边距（全局 QSS QMenu padding 4px）+ 1px 描边。
    return content + 8 + 2;
}

int StyledMenu::rowsBottom(const QList<QAction *> &acts) const
{
    int bottom = 0;
    for (QAction *action : acts) {
        if (isNonBodyAction(action)) {
            continue;
        }
        const QRect row = actionGeometry(action);
        if (row.isValid())
            bottom = qMax(bottom, row.bottom() + 1);
    }
    return bottom;
}

QSize StyledMenu::sizeHint() const
{
    const QList<QAction *> acts = actions();
    const bool shortcutCol = hasShortcutColumn(acts);
    const bool arrowCol = hasArrowColumn(acts);
    const int content = contentWidth(acts, shortcutCol, arrowCol);

    QSize sh = QMenu::sizeHint();
    // #98 / #99：宽度无条件以 Qt 原生口径为下限——Qt 内部按 QSS item padding 算出的
    // actionGeometry 右边界可能越过自绘窗口右缘，窄窗口会把右对齐快捷键裁成
    // 「Ctrl+…」（#98），并让子菜单按偏右的 right() 定位、与父菜单之间露出缝隙（#99）。
    sh.setWidth(qMax(qMax(m_minWidth, content), sh.width()));

    // #85 底线：高度**绝不能**压到 QMenu::sizeHint() 以下。Qt 的鼠标命中测试
    // （QMenuPrivate::actionAt 走 d->items 的 rect）是在**自身**尺寸口径下做的：
    // 窗口高度一旦小于 Qt 自己算出的高度，超出部分的动作行就再也命中不到
    // （历史实测：窗口 530px、quit 行 bottom=525 仍在窗口内，但 Qt 从 y=452
    // 起全部返回 NULL）。因此取 Qt 高度与 rowsBottom+3 的较大值，两者正常时相等。
    const int bottom = rowsBottom(acts);
    const int qtHeight = QMenu::sizeHint().height();
    sh.setHeight(bottom > 0 ? qMax(qtHeight, bottom + 3) : qtHeight);
    return sh;
}

void StyledMenu::showEvent(QShowEvent *event)
{
    QMenu::showEvent(event);

    // 菜单原生 tooltip 通道：按当前行布局复算截断，只给真被省略的行挂完整文本；
    // 未截断行清空，避免正常行悬停被提示打扰。列宽口径与 paintEvent / actionToolTip
    // 保持同一份，不另算一套。
    const QList<QAction *> acts = actions();
    const QFontMetrics fmL(UiStyle::font(14));
    const QFontMetrics fmS(UiStyle::font(12));
    const bool shortcutCol = hasShortcutColumn(acts);
    const bool arrowCol = hasArrowColumn(acts);
    for (QAction *a : acts) {
        if (a->isSeparator() || isNonBodyAction(a)) {
            continue;
        }
        const QRect row = actionGeometry(a);
        a->setToolTip(actionToolTip(a, row, shortcutCol, arrowCol, fmL, fmS));
    }
}

void StyledMenu::leaveEvent(QEvent *event)
{
    // 鼠标从菜单边缘直接移出时不会经过 mouseMove，统一清掉自管 Tooltip，
    // 避免提示残留。
    QToolTip::hideText();
    update();
    QMenu::leaveEvent(event);
}

void StyledMenu::mouseMoveEvent(QMouseEvent *event)
{
    m_keyboardNavigation = false;
    update();
    QMenu::mouseMoveEvent(event);
}

void StyledMenu::keyPressEvent(QKeyEvent *event)
{
    m_keyboardNavigation = true;
    update();
    QMenu::keyPressEvent(event);
}

void StyledMenu::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    paintBackground(painter);
    paintRows(painter);
}

void StyledMenu::paintBackground(QPainter &p) const
{
    // 菜单与图片信息浮层共用底色。嵌套窗口使用实底，避免半透明区域混黑。
    QPainterPath bgPath;
    bgPath.addRoundedRect(QRectF(rect()), kMenuRadius, kMenuRadius);
    const bool translucent = UiStyle::blurMaterial() && !property("appmenu.opaque").toBool();
    p.fillPath(bgPath, translucent ? UiStyle::hud::plateTint() : UiStyle::hud::plateSolid());
}

void StyledMenu::paintRows(QPainter &p)
{
    const QList<QAction *> acts = actions();
    const QFont fLabel = UiStyle::font(14);
    const QFont fShort = UiStyle::font(12);
    const QFontMetrics fmL(fLabel);
    const QFontMetrics fmS(fShort);
    const bool shortcutCol = hasShortcutColumn(acts);
    const bool arrowCol = hasArrowColumn(acts);
    const QColor colText = UiStyle::hud::valText();
    const QColor colDisabled = QColor(UiStyle::menuDisabled());
    const QColor colHover = UiStyle::feedback::hover();
    const QPoint cursor = mapFromGlobal(QCursor::pos());

    for (QAction *a : acts) {
        if (isNonBodyAction(a)) {
            continue;   // 子类自管的非正文行（如快捷区占位）不参与正文自绘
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

        // 右边界用窗口真实右缘而非 actionGeometry().right()：后者按 Qt 原生口径
        // 可能越过自绘窗口右缘，把快捷键画到界外被裁成「Ctrl+…」（#98）。
        const qreal menuRight = rect().right();
        qreal arrowRight = 0;
        if (arrowCol && a->menu()) {
            arrowRight = menuRight - kIconPadX;
        }
        qreal shortcutRight = arrowRight > 0 ? arrowRight - kArrowW - 6 : menuRight - kIconPadX;
        // #105：快捷键列只属于带快捷键的行；无快捷键行把这段宽度还给标签。
        const bool hasShortcut = shortcutCol && !shortcut.isEmpty();
        qreal shortcutLeft = 0;
        if (hasShortcut) {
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
        qreal labelRight = hasShortcut ? shortcutLeft - 6 : shortcutRight - 6;
        if (!hasShortcut && (a->isCheckable() || hasFlag(a, kRadioProp))) {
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
            const qreal markX = hasShortcut && shortcutLeft > 0 ? shortcutLeft - 6 : shortcutRight - 10;
            const bool radio = context ? hasFlag(a, kRadioProp)
                                       : a->actionGroup() && a->actionGroup()->isExclusive();
            drawCheck(p, QPointF(markX, row.center().y()), enabled ? colText : colDisabled, radio);
        }

        // 快捷键（12px 右对齐；超长按列宽右省略，完整文本走 tooltip）
        if (hasShortcut) {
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
