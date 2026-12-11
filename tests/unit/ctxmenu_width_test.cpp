// #98 / #99 回归单测：拆类后 StyledMenu（纯菜单）与 CtxMenu（右键快捷菜单）的
// 宽度 / 右边界口径。
//
// 根因：自绘宽度与 Qt 原生布局口径不一致——旧代码在 sizeHint() 里一刀切禁用
// QMenu::sizeHint().width()（为了避免 1 格快捷区被 Qt 算成 508px 双倍宽），结果
// 连没有快捷区的汉堡菜单与二级子菜单也被压窄：
//   - paintEvent / actionToolTip 按 actionGeometry().right() 画快捷键列 → 越界被裁
//     成「Ctrl+…」（#98）；
//   - Qt 按 actionGeometry().right() 定位二级子菜单 → 与父菜单之间露出缝隙（#99）。
// 拆类后 StyledMenu 无条件以 Qt 宽度为下限，CtxMenu 只在 1~5 格时维持内容口径。
//
// 覆盖：
//   1) StyledMenu（汉堡菜单 / 二级子菜单，含 Ctrl+Shift+P / Ctrl+S 与子菜单项）：
//      sizeHint().width() >= QMenu::sizeHint().width()；每行 actionGeometry().right()
//      不越过 rect().right()；窗口被外部压窄时超长行挂完整文本 tooltip、未截断行不挂。
//   2) CtxMenu：0 格退回纯菜单口径（无残留占位/QSS），1 格不发生双倍宽膨胀，
//      4 / 5 格按快捷行撑宽且所有快捷格右缘不越过 rect().right()。
#include "CtxMenu.h"
#include "StyledMenu.h"
#include "UiStyle.h"

#include <QAction>
#include <QApplication>
#include <QHelpEvent>
#include <QToolTip>
#include <QWidget>

#include <cstdio>

namespace {

int g_failures = 0;

void check(bool ok, const char *what)
{
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "FAIL: %s\n", what);
    } else {
        std::printf("OK: %s\n", what);
    }
}

QAction *addRow(StyledMenu *menu, const QString &id, const QString &label,
                const QString &shortcut = QString())
{
    QAction *a = menu->addAction(QString());
    a->setProperty(StyledMenu::kIconProp, QLatin1String("info"));
    a->setProperty(StyledMenu::kLabelProp, label);
    a->setProperty(StyledMenu::kIdProp, id);
    if (!shortcut.isEmpty()) {
        a->setProperty(StyledMenu::kShortcutProp, shortcut);
    }
    return a;
}

bool allRowsWithinWindow(StyledMenu *menu, const char *what)
{
    bool ok = true;
    for (QAction *a : menu->actions()) {
        if (a->isSeparator() || CtxMenu::isQuickSpacer(a)) {
            continue;
        }
        const QRect g = menu->actionGeometry(a);
        if (!g.isValid()) {
            continue;
        }
        if (g.right() > menu->rect().right()) {
            std::fprintf(stderr, "  row %s right=%d window.right=%d\n",
                         qPrintable(a->property(StyledMenu::kIdProp).toString()),
                         g.right(), menu->rect().right());
            ok = false;
        }
    }
    check(ok, what);
    return ok;
}

// 汉堡菜单 + 二级子菜单同构（StyledMenu，OriginalActions 之外的 ContextMenu 口径）。
void runStyledMenuCase(QWidget *host)
{
    std::printf("\n=== StyledMenu (pure menu + submenu) ===\n");
    auto *menu = new StyledMenu(host);
    menu->setMinWidth(256);
    addRow(menu, QStringLiteral("saveas"), QStringLiteral("另存为…"), QStringLiteral("Ctrl+Shift+P"));
    addRow(menu, QStringLiteral("print"), QStringLiteral("打印预览…"), QStringLiteral("Ctrl+S"));
    addRow(menu, QStringLiteral("prefs"), QStringLiteral("设置…"), QStringLiteral("Ctrl+,"));
    addRow(menu, QStringLiteral("long"), QStringLiteral("这是一个比较长的菜单项用于验证省略与右边界"));
    QAction *subAction = addRow(menu, QStringLiteral("fileops"), QStringLiteral("文件操作"));
    auto *sub = new StyledMenu(menu);
    sub->setMinWidth(238);
    addRow(sub, QStringLiteral("open"), QStringLiteral("打开"), QStringLiteral("Enter"));
    addRow(sub, QStringLiteral("copy"), QStringLiteral("复制路径"), QStringLiteral("Ctrl+Shift+C"));
    subAction->setMenu(sub);
    UiStyle::polishMenu(menu);
    UiStyle::polishSubmenu(sub, /*rounded=*/true);

    menu->popup(host->mapToGlobal(QPoint(80, 80)));
    QApplication::processEvents();

    const int hintW = menu->sizeHint().width();
    const int qtHintW = menu->QMenu::sizeHint().width();
    std::printf("styled menu: hintW=%d qtHintW=%d windowW=%d\n", hintW, qtHintW, menu->width());
    check(hintW >= qtHintW, "StyledMenu 宽度不低于 Qt 口径（#98/#99 前提）");
    check(menu->width() >= qtHintW, "弹窗实际宽度不低于 Qt 口径");
    allRowsWithinWindow(menu, "StyledMenu 所有行 actionGeometry 不越过窗口右缘（#98）");

    const QRect subGeo = menu->actionGeometry(subAction);
    check(subGeo.right() <= menu->rect().right(),
          "带子菜单的父行右缘在窗口内（子菜单定位不越界，#99）");

    const int subHintW = sub->sizeHint().width();
    const int subQtHintW = sub->QMenu::sizeHint().width();
    std::printf("submenu: hintW=%d qtHintW=%d\n", subHintW, subQtHintW);
    check(subHintW >= subQtHintW, "二级子菜单宽度不低于 Qt 口径（#99）");

    menu->close();
    menu->deleteLater();
    QApplication::processEvents();
}

// 窗口被外部压窄（setMaximumWidth）时：超长行挂完整文本 tooltip，未截断行不挂。
void runTooltipCase(QWidget *host)
{
    std::printf("\n=== StyledMenu tooltip (narrow window) ===\n");
    auto *menu = new StyledMenu(host);
    menu->setMinWidth(120);
    const QString longLabel = QStringLiteral("这是一个非常非常长的菜单项标签用于强制省略号出现");
    QAction *longRow = addRow(menu, QStringLiteral("long"), longLabel);
    QAction *shortRow = addRow(menu, QStringLiteral("short"), QStringLiteral("打开"));
    UiStyle::polishMenu(menu);
    menu->setMaximumWidth(160);

    menu->popup(host->mapToGlobal(QPoint(60, 60)));
    QApplication::processEvents();

    std::printf("tooltip: long=%s short=%s\n",
                qPrintable(longRow->toolTip()), qPrintable(shortRow->toolTip()));
    check(longRow->toolTip() == longLabel, "超长行挂完整文本 tooltip");
    check(shortRow->toolTip().isEmpty(), "未截断行不挂 tooltip");
    allRowsWithinWindow(menu, "压窄窗口下行仍不越过窗口右缘");

    menu->close();
    menu->deleteLater();
    QApplication::processEvents();
}

// #105 回归：菜单里只要有一行带快捷键，旧口径就给每一行都加 ≥76px 快捷键列，
// 长文本行被白撑宽。无快捷键行不再让位后，混合菜单宽度应与「同一张菜单去掉
// 快捷键」一致（差值只允许来自 Qt 原生口径的几像素抖动）。
void runNoShortcutInflationCase(QWidget *host)
{
    std::printf("\n=== #105 no-shortcut row inflation ===\n");
    const QString longLabel = QStringLiteral("这是一个比较长的菜单项用于验证省略与右边界");
    auto build = [&](bool withShortcut) {
        auto *m = new StyledMenu(host);
        addRow(m, QStringLiteral("long"), longLabel);
        addRow(m, QStringLiteral("save"), QStringLiteral("保存"),
               withShortcut ? QStringLiteral("Ctrl+S") : QString());
        UiStyle::polishMenu(m);
        m->popup(host->mapToGlobal(QPoint(40, 40)));
        QApplication::processEvents();
        return m;
    };
    StyledMenu *withSc = build(true);
    StyledMenu *withoutSc = build(false);
    const int wWith = withSc->sizeHint().width();
    const int wWithout = withoutSc->sizeHint().width();
    std::printf("mixed: withShortcut=%d withoutShortcut=%d\n", wWith, wWithout);
    check(qAbs(wWith - wWithout) <= 4, "无快捷键行不再白留快捷键列（#105）");
    allRowsWithinWindow(withSc, "混合菜单所有行仍在窗口内（#98 不回退）");

    withSc->close();
    withoutSc->close();
    withSc->deleteLater();
    withoutSc->deleteLater();
    QApplication::processEvents();
}

QList<QAction *> makeQuick(CtxMenu *menu, int cells)
{
    QList<QAction *> quick;
    for (int i = 0; i < cells; ++i) {
        QAction *qa = new QAction(QStringLiteral("q%1").arg(i), menu);
        qa->setProperty(CtxMenu::kIconProp, QLatin1String("info"));
        qa->setProperty(CtxMenu::kQuickLabelProp, QStringLiteral("Q%1").arg(i));
        qa->setProperty(CtxMenu::kIdProp, QStringLiteral("quick%1").arg(i));
        quick.append(qa);
    }
    return quick;
}

// 顶层右键菜单：0 / 1 / 4 / 5 格快捷区的宽度口径与按钮右缘。
void runCtxMenuCase(QWidget *host, int cells)
{
    std::printf("\n=== CtxMenu quick cells: %d ===\n", cells);
    auto *menu = new CtxMenu(host);
    menu->setMinWidth(256);
    addRow(menu, QStringLiteral("open"), QStringLiteral("打开"), QStringLiteral("Ctrl+O"));
    addRow(menu, QStringLiteral("copy"), QStringLiteral("复制"), QStringLiteral("Ctrl+C"));
    menu->setQuickActions(makeQuick(menu, cells));
    UiStyle::polishMenu(menu);

    menu->popup(host->mapToGlobal(QPoint(120, 120)));
    QApplication::processEvents();

    const int w = menu->width();
    const int qtHintW = menu->QMenu::sizeHint().width();
    std::printf("ctx menu cells=%d windowW=%d qtHintW=%d\n", cells, w, qtHintW);
    check(w >= 256, "右键菜单宽度不小于最小宽");

    int spacerCount = 0;
    for (QAction *a : menu->actions()) {
        if (CtxMenu::isQuickSpacer(a)) {
            ++spacerCount;
        }
    }
    check(spacerCount == (cells > 0 ? 1 : 0), "快捷区占位数量正确（0 格不留占位）");

    for (int i = 0; i < cells; ++i) {
        const QRect r = menu->quickButtonRect(i);
        std::printf("  quick[%d] rect=(%d,%d %dx%d) windowW=%d\n", i, r.x(), r.y(),
                    r.width(), r.height(), w);
        check(!r.isNull() && r.left() >= 0 && r.right() <= menu->rect().right(),
              "快捷格右缘不越过窗口右缘");
    }
    allRowsWithinWindow(menu, "正文行不越过窗口右缘");

    // help 事件（tooltip 通道）不得因宽度口径改动崩溃。
    QAction *first = menu->actions().first();
    const QRect g = menu->actionGeometry(first);
    QHelpEvent help(QEvent::ToolTip, g.center(), menu->mapToGlobal(g.center()));
    QApplication::sendEvent(menu, &help);
    check(true, "悬停 help 事件正常处理");

    if (cells == 0) {
        // 0 格：完全退回纯菜单口径，宽度以 Qt 原生宽度为下限。
        check(menu->sizeHint().width() >= qtHintW, "0 格退回 StyledMenu 宽度口径");
    } else {
        // 清空快捷区后同一菜单回到纯正文口径：1 格不得改变宽度（历史回归：无条件
        // 并入 Qt 宽度会把 1 格菜单撑到 508px / 双倍宽）；4/5 格只按快捷行撑宽。
        menu->close();
        menu->setQuickActions({});
        menu->popup(host->mapToGlobal(QPoint(120, 120)));
        QApplication::processEvents();
        const int clearedW = menu->width();
        std::printf("  cleared quick area -> windowW=%d\n", clearedW);
        if (cells == 1) {
            check(w == clearedW, "1 格快捷区不改变菜单宽度（双倍宽膨胀回归）");
        } else {
            check(w >= clearedW && w < 2 * clearedW, "多格快捷区仅按快捷行撑宽，不发生双倍膨胀");
        }
    }

    menu->close();
    menu->deleteLater();
    QApplication::processEvents();
}

} // namespace

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    qApp->setStyleSheet(UiStyle::appQss());
    QWidget host;
    host.resize(600, 400);
    host.show();

    runStyledMenuCase(&host);
    runTooltipCase(&host);
    runNoShortcutInflationCase(&host);
    runCtxMenuCase(&host, 0);
    runCtxMenuCase(&host, 1);
    runCtxMenuCase(&host, 4);
    runCtxMenuCase(&host, 5);

    if (g_failures == 0) {
        std::printf("\nctxmenu-width.pure: PASS\n");
        return 0;
    }
    std::printf("\nctxmenu-width.pure: FAIL (%d)\n", g_failures);
    return 1;
}
