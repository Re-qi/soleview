// 更新提示条几何回归（离屏，不需要网络、不弹窗口）。
// 覆盖 2026-12-06 的「提示条被顶栏遮挡」修正：几何唯一真源
// UpdateToastGeometry::rectFor / topFor 必须把胶囊放在顶栏 0..38 之下，
// 水平居中且不出界；无顶栏的弹窗回到常规顶部内边距。
#include "UpdateChecker.h"

#include <QApplication>
#include <QRect>
#include <QSize>

#include <cstdio>

static int g_failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen"));
    QApplication app(argc, argv);

    namespace G = UpdateToastGeometry;

    // —— 1. 主窗口：顶栏占 0..38（applyChromeLayout: y=1、高 38），提示条必须在其下 ——
    {
        CHECK(G::topFor(true) == 48);
        const QRect r = G::rectFor(QSize(1280, 800), 240, true);
        CHECK(r.height() == G::kPlateHeight);
        CHECK(r.top() == 48);
        CHECK(r.top() > 38);
        // 与顶栏矩形（含 1px 外框的 0..38）不相交。
        CHECK(!r.intersects(QRect(0, 0, 1280, 39)));
        // 也不压住顶部居中 Toast 槽（Toast::reposition 顶部居中时 y=76 起 30px 胶囊）。
        CHECK(r.bottom() <= 75);
        // 水平居中（±1 像素的整除余数），且不出窗口左右边界。
        CHECK(qAbs(r.center().x() - 640) <= 1);
        CHECK(r.left() >= 0);
        CHECK(r.right() < 1280);
        // 宽度按内容算，不被撑满整条顶部热区（旧实现是整窗宽 44 高）。
        CHECK(r.width() == 240);
    }

    // —— 2. 无顶栏的弹窗（设置对话框等）：落在常规顶部内边距 ——
    {
        CHECK(G::topFor(false) == 12);
        const QRect r = G::rectFor(QSize(900, 600), 240, false);
        CHECK(r.top() == 12);
        CHECK(r.height() == G::kPlateHeight);
        CHECK(qAbs(r.center().x() - 450) <= 1);
        CHECK(r.right() < 900);
    }

    // —— 3. 超长文本：宽度钳到「锚点宽 - 24」，仍然居中、不出界 ——
    {
        const QRect r = G::rectFor(QSize(400, 300), 500, true);
        CHECK(r.width() == 400 - 24);
        CHECK(r.left() >= 0);
        CHECK(r.right() < 400);
        CHECK(r.top() == 48);
    }

    // —— 4. 极小锚点：宽度至少 1px，不出负坐标 ——
    {
        const QRect r = G::rectFor(QSize(20, 20), 500, true);
        CHECK(r.width() == 1);
        CHECK(r.left() >= 0);
        CHECK(r.top() == 48);
    }

    // —— 5. 锚点尺寸变化（最大化 / 拖宽）后重算仍居中：同一份真源反复调用 ——
    {
        const int plate = 260;
        const QRect small = G::rectFor(QSize(800, 600), plate, true);
        const QRect wide = G::rectFor(QSize(1600, 900), plate, true);
        CHECK(qAbs(small.center().x() - 400) <= 1);
        CHECK(qAbs(wide.center().x() - 800) <= 1);
        CHECK(small.top() == wide.top());
        CHECK(small.width() == wide.width());
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "update-toast.pure: %d 项断言失败\n", g_failures);
        return 1;
    }
    std::printf("update-toast.pure: OK\n");
    return 0;
}
