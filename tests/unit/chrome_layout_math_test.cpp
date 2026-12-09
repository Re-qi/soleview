// #86 / #97 回归单测：底栏显隐时胶片栏锚点与鸟瞰图避让的纯几何口径。
//
// 三处调用点（applyChromeLayout / relocateBrowser / updateStatusBottomInset）现在
// 共用 ChromeLayoutMath，本用例把公式钉死：
//   - 胶片栏：底栏可见避让 8；收起距下缘 16；播放栏可见优先贴播放栏上缘 8。
//   - 鸟瞰图：默认 32；底栏可见且（窄窗 <920 或贴边）立刻抬高；收起回 32；
//     播放栏/胶片栏可见时叠加。
#include "ChromeLayoutMath.h"

#include <cstdio>

static int g_failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

int main()
{
    // —— 胶片栏下缘锚点 ——
    {
        // 底栏可见：避让胶囊 8px（胶囊 y=800）
        CHECK(ChromeLayoutMath::filmstripBottom(true, 800, false, 0, 1, 900 - 2) == 792);
        // 底栏收起：距内容区下缘 16（contentY=1, contentH=898 → bottom=883）
        CHECK(ChromeLayoutMath::filmstripBottom(false, 800, false, 0, 1, 898) == 883);
        // 播放栏优先：忽略底栏状态
        CHECK(ChromeLayoutMath::filmstripBottom(true, 800, true, 700, 1, 898) == 692);
        CHECK(ChromeLayoutMath::filmstripBottom(false, 800, true, 700, 1, 898) == 692);
        // 无底栏控件（-1）时按收起处理
        CHECK(ChromeLayoutMath::filmstripBottom(true, -1, false, 0, 1, 898) == 883);
    }

    // —— 鸟瞰图底部留白 ——
    {
        // 底栏隐藏：默认 32
        CHECK(ChromeLayoutMath::minimapBottomInset(false, true, 1000, 800, 900,
                                                   false, 0, false, 0) == 32);
        // 窄窗 + 底栏可见：立即抬高（900-800+10=110），与相位无关
        CHECK(ChromeLayoutMath::minimapBottomInset(true, false, 800, 800, 900,
                                                   false, 0, false, 0) == 110);
        // 宽窗但贴边：同样抬高
        CHECK(ChromeLayoutMath::minimapBottomInset(true, true, 1600, 800, 900,
                                                   false, 0, false, 0) == 110);
        // 宽窗 + 悬浮底栏：不需要避让，保持 32
        CHECK(ChromeLayoutMath::minimapBottomInset(true, false, 1600, 800, 900,
                                                   false, 0, false, 0) == 32);
        // 播放栏（窄窗）叠加
        CHECK(ChromeLayoutMath::minimapBottomInset(false, false, 700, 800, 900,
                                                   true, 700, false, 0) == 210);
        // 胶片栏可见时叠加取大
        CHECK(ChromeLayoutMath::minimapBottomInset(false, false, 1600, 800, 900,
                                                   false, 0, true, 650) == 260);
        // 底栏由显到隐：inset 从抬高态回落到默认 32
        CHECK(ChromeLayoutMath::minimapBottomInset(false, false, 800, 800, 900,
                                                   false, 0, false, 0) == 32);
    }

    if (g_failures == 0) {
        std::printf("chromelayout.pure: PASS\n");
        return 0;
    }
    std::printf("chromelayout.pure: FAIL (%d)\n", g_failures);
    return 1;
}
