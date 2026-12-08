#pragma once

// #96 轨道一的两个「窗口期」守卫。全部是纯逻辑 / 内联，便于单测（不依赖 QWidget）。
//
// 1) R1 切图出口：上一张 1:1 整图还在屏上（m_sourceImage 与画布 QPixmap 两份引用）
//    时，绝不能先把 WholeImageReserve 还掉——那段时间会变成「像素仍驻留、账本却
//    以为没有」的无账窗口。出口必须「先丢弃残留整图，再归还额度」。
// 2) 补充条款 2 编辑态：后台建盘完成时，如果用户已经对屏上的整图做过像素编辑，
//    不能 installPngTile 强切回原图瓦片（会冲掉用户当前编辑态），缓存静默留给
//    下次热开；整图额度继续挂在账上，既不泄漏也不下溢。

#include "TileBuilder.h"

#include <QSize>
#include <QtGlobal>

#include <cmath>
#include <functional>
#include <memory>

namespace WholeImageGuard {

// 切图出口：先 discard（释放旧整图与画布引用），再 release（归还额度）。
// 顺序写死在这一个函数里，任何调用方都无法「先还额度、后丢图」。
inline void discardThenRelease(const std::function<void()> &discard,
                               const std::shared_ptr<TileBuilder::WholeImageReserve> &reserve)
{
    if (discard) {
        discard();   // 1) 像素真被释放：QImage 与画布 QPixmap 的旧整图引用一起丢
    }
    if (reserve) {
        reserve->release();   // 2) 内存确实不在了，才把额度还回账本
    }
}

// 编辑态快照：只要任一像素编辑仍生效，就不能用原图瓦片覆盖当前画面。
// sourceSize != wholeSize 覆盖「裁剪 / 调整大小」这两条会改变像素几何的路径
// （它们把 m_sourceImage 换成了新图，尺寸与接管时记下的整图尺寸不同）。
struct EditState
{
    int netRotation = 0;    // 0 / 90 / 180 / 270
    bool flipH = false;
    bool flipV = false;
    bool negative = false;
    qreal gamma = 1.0;
    int effect = 0;
    QSize sourceSize;       // 当前 m_sourceImage 尺寸
    QSize wholeSize;        // 接管 1:1 整图时记下的原始尺寸
};

inline bool hasPixelEdits(const EditState &s)
{
    if ((s.netRotation % 360) != 0) {
        return true;
    }
    if (s.flipH || s.flipV || s.negative) {
        return true;
    }
    if (std::fabs(s.gamma - 1.0) > 1e-6) {
        return true;
    }
    if (s.effect != 0) {
        return true;
    }
    if (s.sourceSize.isValid() && s.wholeSize.isValid()
        && s.sourceSize != s.wholeSize) {
        return true;   // 裁剪 / 调整大小：屏上已不是原图整幅
    }
    return false;
}

} // namespace WholeImageGuard
