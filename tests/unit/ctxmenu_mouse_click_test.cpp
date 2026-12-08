// #85 + #92 回归单测：右键菜单**真实鼠标点击**必须能触发每一行（含底部
// 「关闭窗口」「退出」），同时底部不得多出空黑底。
//
// 历史根因：
//   1) #85：CtxMenu::sizeHint() 曾把高度压到 rowsBottom+5，而 Qt 的鼠标命中测试
//      （QMenuPrivate::actionAt → d->items 的 rect）在**自身**尺寸口径下做——
//      窗口一旦矮于 QMenu::sizeHint()，超出部分的动作行再也命中不到
//      （实测窗口 530px、quit 行 bottom=525 仍在窗口内，Qt 从 y=452 起全返回
//      NULL）。键盘回车走 setActiveAction 不经过命中测试，所以此前只有「鼠标
//      点最后两行」无反应，正是用户报的现象。
//   2) #92：为顶部快捷区留高度的 `QMenu#ctxQuickMenu { padding-top: 72px }` 是
//      不对称内边距，Qt 会重复计高（530px → 593px），「退出」行下多出 63px 空
//      黑底；修 #85 时把高度抬回 Qt 口径，这块空黑底就原样露了出来。治本改成
//      顶部插入占位 QWidgetAction，QMenu 的行几何 / sizeHint / 命中测试回到
//      同一份口径。
//
// 本测试对「5 格 / 2 格 / 0 格」三套快捷区分别：
//   - 断言底部留白 bottomGap = height - rowsBottom 落在 3..12px（封死 60px+ 回归）；
//   - 断言 height >= QMenu::sizeHint().height()（永不触发 Qt 裁切丢命中）；
//   - 逐行（含「关闭窗口」「退出」）+ 每个快捷格真实 QMouseEvent 点击恰好触发一次。
#include "CtxMenu.h"
#include "UiStyle.h"

#include <QAction>
#include <QApplication>
#include <QMouseEvent>
#include <QTimer>
#include <QWidget>
#include <QWidgetAction>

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

constexpr int kBodyRows = 14;   // 12 行正文 + 关闭窗口 + 退出

// 构造与真实右键菜单同构的 CtxMenu：12 行正文 + 分隔 + 底部「关闭窗口」「退出」，
// 外加 cells 格顶部快捷区（5 格 = 默认形态；2 格 = 自定义；0 格 = 清空）。
CtxMenu *buildMenu(QWidget *host, QHash<QString, int> *hits, int cells)
{
    auto *menu = new CtxMenu(host);
    menu->setMinWidth(256);

    const auto addRow = [&](const QString &id, const QString &label) {
        QAction *a = menu->addAction(QString());
        a->setProperty(CtxMenu::kIconProp, QLatin1String("info"));
        a->setProperty(CtxMenu::kLabelProp, label);
        a->setProperty(CtxMenu::kIdProp, id);
        QObject::connect(a, &QAction::triggered, a, [hits, id]() { ++(*hits)[id]; });
        return a;
    };

    for (int i = 0; i < 12; ++i) {
        addRow(QStringLiteral("row%1").arg(i), QStringLiteral("Row %1").arg(i));
    }
    menu->addSeparator();
    addRow(QStringLiteral("close_window"), QStringLiteral("关闭窗口"));
    addRow(QStringLiteral("quit"), QStringLiteral("退出"));

    QList<QAction *> quick;
    for (int i = 0; i < cells; ++i) {
        QAction *qa = new QAction(QStringLiteral("q%1").arg(i), menu);
        qa->setProperty(CtxMenu::kIconProp, QLatin1String("info"));
        qa->setProperty(CtxMenu::kQuickLabelProp, QStringLiteral("Q%1").arg(i));
        const QString id = QStringLiteral("quick%1").arg(i);
        qa->setProperty(CtxMenu::kIdProp, id);
        QObject::connect(qa, &QAction::triggered, qa, [hits, id]() { ++(*hits)[id]; });
        quick.append(qa);
    }
    // 真实构建顺序：正文先 addAction，快捷区最后设置（MainWindow 就是这样）。
    menu->setQuickActions(quick);
    UiStyle::polishMenu(menu);
    return menu;
}

// 真实鼠标点击：press + release，落在给定坐标。
void realClick(CtxMenu *menu, const QPoint &c)
{
    QMouseEvent press(QEvent::MouseButtonPress, c, menu->mapToGlobal(c), Qt::LeftButton,
                      Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(menu, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, c, menu->mapToGlobal(c), Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(menu, &release);
}

void ensureShown(CtxMenu *menu, QWidget *host)
{
    if (!menu->isVisible()) {
        menu->popup(host->mapToGlobal(QPoint(200, 100)));
    }
}

// 一套快捷区配置的完整回归：底部留白 + 高度口径 + 逐行/逐格真实点击。
void runScenario(QWidget *host, int cells)
{
    std::printf("\n=== scenario: %d quick cell(s) ===\n", cells);

    QHash<QString, int> hits;
    CtxMenu *menu = buildMenu(host, &hits, cells);
    menu->popup(host->mapToGlobal(QPoint(200, 100)));

    // —— 1. 几何：占位不参与正文行统计，末行下沿到菜单底边只留内边距 ——
    const QList<QAction *> acts = menu->actions();
    int spacerCount = 0;
    for (QAction *a : acts) {
        if (CtxMenu::isQuickSpacer(a)) {
            ++spacerCount;
        }
    }
    check(spacerCount == (cells > 0 ? 1 : 0), "快捷区占位动作数量正确（0 格时不留占位）");

    int rowsBottom = 0;
    int firstRowTop = -1;
    int bodyRows = 0;
    for (QAction *a : acts) {
        if (a->isSeparator() || CtxMenu::isQuickSpacer(a)) {
            continue;
        }
        const QRect g = menu->actionGeometry(a);
        if (!g.isValid()) {
            continue;
        }
        ++bodyRows;
        if (firstRowTop < 0) {
            firstRowTop = g.top();
        }
        rowsBottom = qMax(rowsBottom, g.bottom() + 1);
    }

    const int bottomGap = menu->height() - rowsBottom;
    const int qtHintH = menu->QMenu::sizeHint().height();
    std::printf("SCENARIO cells=%d menu=%dx%d rowsBottom=%d qtHintH=%d bottomGap=%d "
                "firstRowTop=%d bodyRows=%d\n",
                cells, menu->width(), menu->height(), rowsBottom, qtHintH, bottomGap,
                firstRowTop, bodyRows);

    check(bodyRows == kBodyRows, "正文行数完整（12 + 关闭窗口 + 退出）");
    check(rowsBottom <= menu->height(), "所有动作行都落在菜单窗口高度之内");
    // #92 核心：底部留白必须只有内边距那一档，60px+ 空黑底一律判失败。
    check(bottomGap >= 3 && bottomGap <= 12, "底部留白在 3..12px（无空黑底，#92 核心回归）");
    // #85 底线：高度不得低于 Qt 自己的 sizeHint，否则命中测试会裁掉底部行。
    check(menu->height() >= qtHintH, "菜单高度不低于 QMenu::sizeHint()（#85 命中前提）");
    if (cells > 0) {
        const QRect q0 = menu->quickButtonRect(0);
        check(!q0.isNull() && q0.top() >= 0 && q0.bottom() < firstRowTop,
              "快捷区完整落在首条正文行上方（占位高度足够）");
        check(firstRowTop >= 64, "有快捷区时正文行整体下移，不被占位压住");
    } else {
        check(firstRowTop >= 3 && firstRowTop <= 8,
              "0 格时首条正文行贴顶（不留快捷区空位）");
    }

    // —— 2. 逐行真实鼠标点击：每一行都必须恰好触发一次 ——
    int clicked = 0;
    for (QAction *a : acts) {
        if (a->isSeparator() || CtxMenu::isQuickSpacer(a)) {
            continue;
        }
        const QString id = a->property(CtxMenu::kIdProp).toString();
        const QRect g = menu->actionGeometry(a);
        ensureShown(menu, host);
        realClick(menu, g.center());
        const int n = hits.value(id, 0);
        std::printf("  click %-14s geom=(%d,%d %dx%d) hits=%d\n",
                    id.toUtf8().constData(), g.x(), g.y(), g.width(), g.height(), n);
        check(n == 1, "真实鼠标点击恰好触发一次");
        ++clicked;
        hits.clear();
    }
    check(clicked == kBodyRows, "全部正文行被真实点击覆盖");

    // —— 3. 底部两行是 #85/#92 的核心 ——
    for (const char *id : { "close_window", "quit" }) {
        QAction *target = nullptr;
        for (QAction *a : menu->actions()) {
            if (a->property(CtxMenu::kIdProp).toString() == QLatin1String(id)) {
                target = a;
                break;
            }
        }
        check(target != nullptr, "底部应用组动作存在");
        if (!target) {
            continue;
        }
        ensureShown(menu, host);
        realClick(menu, menu->actionGeometry(target).center());
        check(hits.value(QLatin1String(id), 0) == 1,
              "底部「关闭窗口」/「退出」被真实鼠标点击触发（#85 核心回归）");
        hits.clear();
    }

    // —— 4. 快捷格：真实鼠标点击同样必须触发 ——
    for (int i = 0; i < cells; ++i) {
        ensureShown(menu, host);
        realClick(menu, menu->quickButtonRect(i).center());
        const QString id = QStringLiteral("quick%1").arg(i);
        check(hits.value(id, 0) == 1, "快捷区按钮被真实鼠标点击触发");
        hits.clear();
    }

    // —— 5. 禁用行：真实点击不得触发 ——
    QAction *disabled = nullptr;
    for (QAction *a : menu->actions()) {
        if (a->property(CtxMenu::kIdProp).toString() == QLatin1String("row3")) {
            disabled = a;
            break;
        }
    }
    check(disabled != nullptr, "找到用于禁用验证的行");
    if (disabled) {
        disabled->setEnabled(false);
        ensureShown(menu, host);
        realClick(menu, menu->actionGeometry(disabled).center());
        check(hits.value(QStringLiteral("row3"), 0) == 0, "禁用行真实点击不触发");
        disabled->setEnabled(true);
    }

    menu->close();
    menu->deleteLater();
    QApplication::processEvents();
}

// 同一菜单从「5 格」清空到「0 格」：占位必须被摘干净，不能留下 64px 空档，
// 也不能重复插入第二枚占位。真实使用中配置改完再弹菜单就是这条路径。
void checkQuickAreaCleared(QWidget *host)
{
    std::printf("\n=== scenario: clear 5 -> 0 on the same menu ===\n");

    QHash<QString, int> hits;
    CtxMenu *menu = buildMenu(host, &hits, 5);
    menu->popup(host->mapToGlobal(QPoint(200, 100)));

    QAction *firstBody = nullptr;
    for (QAction *a : menu->actions()) {
        if (!a->isSeparator() && !CtxMenu::isQuickSpacer(a)) {
            firstBody = a;
            break;
        }
    }
    check(firstBody != nullptr && menu->actionGeometry(firstBody).top() >= 64,
          "清空前：正文行位于 64px 快捷区之下");

    // 清空并重新弹出（真实流程：改配置 → 下次右键重新 build/popup）。
    menu->close();
    menu->setQuickActions({});
    menu->popup(host->mapToGlobal(QPoint(200, 100)));

    int spacerCount = 0;
    for (QAction *a : menu->actions()) {
        if (CtxMenu::isQuickSpacer(a)) {
            ++spacerCount;
        }
    }
    check(spacerCount == 0, "清空后占位动作被摘除（且未残留第二枚）");

    int rowsBottom = 0;
    int firstTop = -1;
    for (QAction *a : menu->actions()) {
        if (a->isSeparator() || CtxMenu::isQuickSpacer(a)) {
            continue;
        }
        const QRect g = menu->actionGeometry(a);
        if (!g.isValid()) {
            continue;
        }
        if (firstTop < 0) {
            firstTop = g.top();
        }
        rowsBottom = qMax(rowsBottom, g.bottom() + 1);
    }
    const int bottomGap = menu->height() - rowsBottom;
    std::printf("CLEARED menu=%dx%d rowsBottom=%d qtHintH=%d bottomGap=%d firstTop=%d\n",
                menu->width(), menu->height(), rowsBottom, menu->QMenu::sizeHint().height(),
                bottomGap, firstTop);
    check(firstTop >= 3 && firstTop <= 8, "清空后正文贴顶，不留快捷区空位");
    check(bottomGap >= 3 && bottomGap <= 12, "清空后底部仍无空黑底");
    check(menu->height() >= menu->QMenu::sizeHint().height(), "清空后高度仍不低于 Qt 口径");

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
    host.resize(1080, 815);
    host.show();

    QTimer::singleShot(400, &app, [&]() {
        runScenario(&host, 5);
        runScenario(&host, 2);
        runScenario(&host, 0);
        checkQuickAreaCleared(&host);

        std::printf("\nRESULT: %s (%d failures)\n", g_failures ? "FAILED" : "PASSED",
                    g_failures);
        app.quit();
    });
    return app.exec();
}
