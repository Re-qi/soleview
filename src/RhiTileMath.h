#pragma once

#include <QRectF>
#include <QSize>
#include <QSizeF>

#include <cmath>

// Batch 3（瓦片金字塔 ↔ D3D11 画布）：CPU 侧纯几何。
//
// 只依赖 QtCore 的矩形/尺寸与 <cmath>，绝不 include QtGuiPrivate —— 因为
// 「逻辑视口坐标 → RT 物理像素 scissor」这件事不需要任何 RHI/图形头，
// 只有这样才能被 rhitile.pure 单测在无 GPU 的环境里直接断言。
//
// 坐标系约定：
//   - 输入 destination / viewport 都是「逻辑像素」（与 RhiCanvas::setFrame 同口径，
//     即 Widget 的 size() 单位；DPR 只在 sx/sy 里折算）。
//   - 输出 ScissorRect 是 RT 物理像素、且是 QRhiScissor 要求的「左下角原点」。

namespace RhiTileMath {

struct ScissorRect
{
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    bool empty() const { return w <= 0 || h <= 0; }
};

// 一块瓦片的逻辑目标框 → 该瓦片在 RT 物理像素上的裁切区间 [px0,px1) × [py0,py1)。
//
// 取「像素中心落在 [left,right) × [top,bottom) 内的首行/末行」：
//   px0 = ceil(left * sx - 0.5)   // 第一个中心 >= left 的像素
//   px1 = ceil(right * sx - 0.5)  // 第一个中心 >= right 的像素（开区间右端）
// 相邻瓦片共享同一浮点边界值，所以 prev.px1 恒等于 next.px0、prev.py1 恒等于
// next.py0 —— 既不会漏出一像素缝隙（露总览/背景），也不会重叠（半透明瓦片叠两次）。
inline ScissorRect computeTileScissor(const QRectF &tileDstLogical, const QSizeF &viewportLogical,
                                      const QSize &rtPixelSize)
{
    if (viewportLogical.width() <= 0.0 || viewportLogical.height() <= 0.0
        || rtPixelSize.width() <= 0 || rtPixelSize.height() <= 0
        || tileDstLogical.width() <= 0.0 || tileDstLogical.height() <= 0.0) {
        return ScissorRect{};
    }
    const double sx = double(rtPixelSize.width()) / viewportLogical.width();
    const double sy = double(rtPixelSize.height()) / viewportLogical.height();
    const int px0 = qBound(0, int(std::ceil(tileDstLogical.left() * sx - 0.5)), rtPixelSize.width());
    const int px1 = qBound(0, int(std::ceil(tileDstLogical.right() * sx - 0.5)), rtPixelSize.width());
    const int py0 = qBound(0, int(std::ceil(tileDstLogical.top() * sy - 0.5)), rtPixelSize.height());
    const int py1 = qBound(0, int(std::ceil(tileDstLogical.bottom() * sy - 0.5)), rtPixelSize.height());
    if (px1 <= px0 || py1 <= py0) {
        return ScissorRect{};
    }
    // QRhiScissor 在所有后端（含 D3D11）均采用「左下角原点」。
    return ScissorRect{px0, rtPixelSize.height() - py1, px1 - px0, py1 - py0};
}

// 着色器侧容差：canvas.frag 按 float32 算 (pos - destination.xy) / destination.zw，
// scissor 裁出来的最边缘像素中心正好压在下边界上时可能因 1-ULP 舍入落成 1.0，
// 那一个像素就会漏成背景色。把 destination 四周各撑 1e-4 逻辑像素即可消除，
// 远小于一个像素，不影响相邻瓦片的互补关系（scissor 仍按原值算）。
inline QRectF expandDestinationForShader(const QRectF &dst)
{
    constexpr double kEps = 1e-4;
    return dst.adjusted(-kEps, -kEps, kEps, kEps);
}

} // namespace RhiTileMath
