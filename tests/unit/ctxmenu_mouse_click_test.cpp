// #85 回归单测：右键菜单**真实鼠标点击**必须能触发每一行（含底部「关闭窗口」「退出」）。
//
// 根因（已用探针实测定位）：CtxMenu::sizeHint() 把高度压到 rowsBottom+5，而 Qt 的
// 鼠标命中测试（QMenuPrivate::actionAt → d->items 的 rect）是在**自身**尺寸口径下做的
// ——窗口高度一旦小于 QMenu::sizeHint() 的高度，超出部分的动作行就再也命中不到。
// 实测：窗口 530px、quit 行 bottom=525 仍在窗口内，但 Qt 从 y=452 起全部返回 NULL；
// 换成 Qt 自己的 593px 后同样的真实点击立刻命中。键盘回车走 setActiveAction 不经过
// 命中测试，所以此前只有「鼠标点最后两行」无反应——正是用户报的现象。
//
// 本测试用真实 QMouseEvent（press + release，走 CtxMenu::mousePressEvent /
// mouseReleaseEvent 全链路）逐行点击，断言每一行都**恰好触发一次**：
//   - 底部两行是本单回归的核心（修复前必 FAIL）；
//   - 其余行与分隔线、禁用行、快捷区按钮一并覆盖，防止修一处坏一处；
//   - 快捷区 5 格 + 多层正文行（模拟真实菜单的 68px padding-top 与长列表）。
#include "CtxMenu.h"
#include "UiStyle.h"

#include <QAction>
#include <QApplication>
#include <QMouseEvent>
#include <QTimer>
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

// 构造与真实右键菜单同构的 CtxMenu：12 行正文 + 分隔 + 底部「关闭窗口」「退出」，
// 外加 5 格顶部快捷区（与 MainWindow::buildContextMenu 的默认形态一致）。
CtxMenu *buildMenu(QWidget *host, QHash<QString, int> *hits)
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
    for (int i = 0; i < 5; ++i) {
        QAction *qa = new QAction(QStringLiteral("q%1").arg(i), menu);
        qa->setProperty(CtxMenu::kIconProp, QLatin1String("info"));
        qa->setProperty(CtxMenu::kQuickLabelProp, QStringLiteral("Q%1").arg(i));
        const QString id = QStringLiteral("quick%1").arg(i);
        qa->setProperty(CtxMenu::kIdProp, id);
        QObject::connect(qa, &QAction::triggered, qa, [hits, id]() { ++(*hits)[id]; });
        quick.append(qa);
    }
    menu->setQuickActions(quick);
    UiStyle::polishMenu(menu);
    return menu;
}

// 真实鼠标点击：press + release，落在行的中心点上。
void realClick(CtxMenu *menu, const QPoint &c)
{
    QMouseEvent press(QEvent::MouseButtonPress, c, menu->mapToGlobal(c), Qt::LeftButton,
                      Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(menu, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, c, menu->mapToGlobal(c), Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(menu, &release);
}

} // namespace

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    qApp->setStyleSheet(UiStyle::appQss());

    QWidget host;
    host.resize(1080, 815);
    host.show();

    QHash<QString, int> hits;
    CtxMenu *menu = buildMenu(&host, &hits);
    menu->popup(host.mapToGlobal(QPoint(200, 100)));

    QTimer::singleShot(400, &app, [&]() {
        // —— 1. 几何自洽：每一行都必须落在菜单窗口高度之内 ——
        const QList<QAction *> acts = menu->actions();
        int rowsBottom = 0;
        for (QAction *a : acts) {
            const QRect g = menu->actionGeometry(a);
            if (g.isValid()) {
                rowsBottom = qMax(rowsBottom, g.bottom() + 1);
            }
        }
        std::printf("menu=%dx%d rowsBottom=%d QMenuHintH=%d\n", menu->width(),
                    menu->height(), rowsBottom, menu->QMenu::sizeHint().height());
        check(rowsBottom <= menu->height(), "所有动作行都落在菜单窗口高度之内");
        check(menu->height() >= menu->QMenu::sizeHint().height(),
              "菜单高度不低于 QMenu::sizeHint()（#85 命中测试的前提）");

        // —— 2. 逐行真实鼠标点击：每一行都必须恰好触发一次 ——
        int clicked = 0;
        for (QAction *a : acts) {
            if (a->isSeparator()) {
                continue;
            }
            const QString id = a->property(CtxMenu::kIdProp).toString();
            const QRect g = menu->actionGeometry(a);
            if (!menu->isVisible()) {
                menu->popup(host.mapToGlobal(QPoint(200, 100)));
            }
            realClick(menu, g.center());
            const int n = hits.value(id, 0);
            std::printf("  click %-14s geom=(%d,%d %dx%d) hits=%d\n",
                        id.toUtf8().constData(), g.x(), g.y(), g.width(), g.height(), n);
            check(n == 1, "真实鼠标点击恰好触发一次");
            ++clicked;
            hits.clear();
        }
        check(clicked == 14, "14 行正文全部被真实点击覆盖");

        // —— 3. 本单核心：底部两行必须被真实鼠标点中 ——
        hits.clear();
        if (!menu->isVisible()) {
            menu->popup(host.mapToGlobal(QPoint(200, 100)));
        }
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
            if (!menu->isVisible()) {
                menu->popup(host.mapToGlobal(QPoint(200, 100)));
            }
            realClick(menu, menu->actionGeometry(target).center());
            check(hits.value(QLatin1String(id), 0) == 1,
                  "底部「关闭窗口」/「退出」被真实鼠标点击触发（#85 核心回归）");
            hits.clear();
        }

        // —— 4. 快捷区按钮：真实鼠标点击同样必须触发 ——
        for (int i = 0; i < 5; ++i) {
            if (!menu->isVisible()) {
                menu->popup(host.mapToGlobal(QPoint(200, 100)));
            }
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
            if (!menu->isVisible()) {
                menu->popup(host.mapToGlobal(QPoint(200, 100)));
            }
            realClick(menu, menu->actionGeometry(disabled).center());
            check(hits.value(QStringLiteral("row3"), 0) == 0, "禁用行真实点击不触发");
            disabled->setEnabled(true);
        }

        std::printf("RESULT: %s (%d failures)\n", g_failures ? "FAILED" : "PASSED",
                    g_failures);
        app.quit();
    });
    return app.exec();
}
