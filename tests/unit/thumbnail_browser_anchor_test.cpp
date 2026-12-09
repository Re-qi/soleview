// #86 回归单测：胶片栏锚点（ThumbnailBrowser::m_bottom）必须跟随外部重排，
// 之后的 updateGeometryAndScroll() 不得把它拽回旧锚点。
//
// 历史根因：MainWindow::relocateBrowser() 只用位移动画改控件 pos，从不同步
// m_bottom；一旦后续触发 updateGeometryAndScroll()（异步缩略图补齐、翻页、
// 滚动、重排），setGeometry(left, m_bottom - trayHeight, ...) 就用过期锚点把
// 胶片栏硬拽回旧位置——表现为「动画后突然跳回」。
//
// 覆盖：
//   1) place() 之后底边 = 传入 bottom；
//   2) setBottomAnchor() + relayout()（= updateGeometryAndScroll()）之后底边
//      仍是新锚点，不回弹到旧值；
//   3) 连续多次改锚点 + 重排，底边始终跟随最后一次锚点。
#include "ThumbnailBrowser.h"

#include <QApplication>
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

int bottomOf(ThumbnailBrowser *browser)
{
    return browser->y() + browser->height();
}

} // namespace

int main(int argc, char **argv)
{
    QApplication app(argc, argv);

    // 缓存指针为空：本用例只验证几何，不触发缩略图解码（缩略图请求路径已被
    // 构造函数里的空指针守卫挡住）。
    ThumbnailBrowser browser(nullptr);
    browser.setFiles({ QStringLiteral("a.png"), QStringLiteral("b.png"),
                       QStringLiteral("c.png") }, 1);

    // place() 只在控件可见/已展开时立刻重排（未展开时不产生几何），因此显式
    // relayout() 一次，等价于真实流程里「动画落点 / 异步重排」触发的那一拍。
    browser.place(1200, 800);
    browser.relayout();
    std::printf("place(1200, 800)+relayout -> y=%d h=%d bottom=%d anchor=%d\n",
                browser.y(), browser.height(), bottomOf(&browser), browser.bottomAnchor());
    check(bottomOf(&browser) == 800, "place() 后底边等于传入锚点");
    check(browser.bottomAnchor() == 800, "place() 同步 m_bottom");

    // 底栏显示：锚点抬高（relocateBrowser 的最终落点由动画给到，这里直接同步）。
    browser.setBottomAnchor(700);
    browser.relayout();
    std::printf("after setBottomAnchor(700)+relayout -> bottom=%d anchor=%d\n",
                bottomOf(&browser), browser.bottomAnchor());
    check(bottomOf(&browser) == 700, "重排后底边跟随新锚点，不回弹旧锚点（#86 核心）");
    check(browser.bottomAnchor() == 700, "m_bottom 已同步");

    // 异步路径再触发一次重排（缩略图尺寸补齐 / 翻页都会走这里），锚点不得漂移。
    browser.relayout();
    browser.setCurrent(2);
    browser.relayout();
    std::printf("after relayout + setCurrent -> bottom=%d\n", bottomOf(&browser));
    check(bottomOf(&browser) == 700, "异步重排与切图后锚点仍稳定");

    // 底栏收起：锚点回落，连续切换不残留旧值。
    browser.setBottomAnchor(883);
    browser.relayout();
    browser.setBottomAnchor(692);
    browser.relayout();
    std::printf("after 883 -> 692 -> bottom=%d\n", bottomOf(&browser));
    check(bottomOf(&browser) == 692, "连续改锚点后底边跟随最后一次");

    if (g_failures == 0) {
        std::printf("\nthumbbrowser-anchor.pure: PASS\n");
        return 0;
    }
    std::printf("\nthumbbrowser-anchor.pure: FAIL (%d)\n", g_failures);
    return 1;
}
