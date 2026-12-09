#pragma once

// #86 / #97：底栏显隐相关浮层的**唯一判定口径**。
//
// 历史上 applyChromeLayout()/relocateBrowser()/updateStatusBottomInset() 三处各自
// 读不同的显隐状态（相位 m_dockPhase / 目标态 m_dockVisible / 实际 isVisible()），
// 在 setDockVisible() 触发瞬间相位还没更新，导致胶片栏锚点与底栏方向相反、
// 鸟瞰图被底栏压住一拍。这里把几何计算收敛成纯函数，三处共用同一份公式，
// 也便于无窗口单测。

#include <QtGlobal>

namespace ChromeLayoutMath {

// 胶片栏下缘锚点（窗口坐标）：
//   底栏可见时避让胶囊 8px；底栏收起时距内容区下缘 16px；
//   GIF 播放栏可见时优先贴播放栏上缘 8px（不破坏叠加场景）。
inline int filmstripBottom(bool dockVisible, int controlY,
                           bool playBarVisible, int playBarY,
                           int contentY, int contentH)
{
    int bottom = dockVisible && controlY >= 0 ? controlY - 8 : contentY + contentH - 16;
    if (playBarVisible) {
        bottom = playBarY - 8;
    }
    return bottom;
}

// 鸟瞰图底部留白：默认 32px；底栏可见且（窄窗 <920 或贴边）时避让底栏；
// 播放栏（<760）与胶片栏可见时再取较大值叠加。
// dockVisible 必须传**实际可见态**（m_control->isVisible()）：setDockVisible()
// 先 show() 再回调本函数，此刻相位仍是旧值，读相位会漏掉「刚显示」那一拍（#97）。
inline int minimapBottomInset(bool dockVisible, bool dockEdge, int width,
                              int controlY, int height,
                              bool playBarVisible, int playBarY,
                              bool browserVisible, int browserY)
{
    int inset = 32;
    if (dockVisible && (width < 920 || dockEdge)) {
        inset = qMax(inset, height - controlY + 10);
    }
    if (playBarVisible && width < 760) {
        inset = qMax(inset, height - playBarY + 10);
    }
    if (browserVisible) {
        inset = qMax(inset, height - browserY + 10);
    }
    return inset;
}

} // namespace ChromeLayoutMath
