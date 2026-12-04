#include "PrintLayout.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace PrintLayout {
namespace {

constexpr double kFallbackDpi = 96.0;
constexpr double kEps = 1e-6;

double positiveOr(double v, double fallback)
{
    return (v > kEps && std::isfinite(v)) ? v : fallback;
}

// 页边距下限同时受硬边距约束，且不能把纸张吃完。
double resolvedMargin(double requested, double hard, double halfPaper)
{
    const double v = std::max(0.0, std::max(requested, hard));
    return std::min(v, std::max(0.0, halfPaper));
}

} // namespace

QSizeF a4Mm()
{
    return QSizeF(210.0, 297.0);
}

QSizeF letterMm()
{
    return QSizeF(215.9, 279.4);
}

QSizeF physicalSizeMm(const QSize &pixels, const QSizeF &dpi)
{
    const double dx = positiveOr(dpi.width(), kFallbackDpi);
    const double dy = positiveOr(dpi.height(), dx);
    return QSizeF(pixels.width() * 25.4 / dx, pixels.height() * 25.4 / dy);
}

Result compute(const Input &in)
{
    Result r;

    // —— DPI：缺失轴回落 96（或跟随另一有效轴），并明确标记估算 ——
    r.dpiEstimated = !(in.dpiX > kEps && in.dpiY > kEps);
    r.effectiveDpi = QSizeF(positiveOr(in.dpiX, kFallbackDpi),
                            positiveOr(in.dpiY, in.dpiX > kEps ? in.dpiX : kFallbackDpi));

    const double iw = double(in.imagePixels.width());
    const double ih = double(in.imagePixels.height());

    // —— 方向：默认按图像长宽比；手动覆盖优先 ——
    switch (in.orientation) {
    case Orientation::Landscape:
        r.landscape = true;
        break;
    case Orientation::Portrait:
        r.landscape = false;
        break;
    case Orientation::Auto:
    default:
        r.landscape = iw > ih + kEps;
        break;
    }

    double paperW = std::max(1.0, in.paperSizeMm.width());
    double paperH = std::max(1.0, in.paperSizeMm.height());
    if (r.landscape) {
        std::swap(paperW, paperH);
    }
    r.paperRectMm = QRectF(0.0, 0.0, paperW, paperH);

    // —— 页边距：用户值与打印机硬边距取大 ——
    const MarginsMm &u = in.margins;
    const MarginsMm &h = in.hardMargins;
    r.hardMarginClamped = (h.left > u.left + kEps) || (h.top > u.top + kEps)
                          || (h.right > u.right + kEps) || (h.bottom > u.bottom + kEps);
    const double left = resolvedMargin(u.left, h.left, paperW / 2.0);
    const double top = resolvedMargin(u.top, h.top, paperH / 2.0);
    const double right = resolvedMargin(u.right, h.right, paperW / 2.0);
    const double bottom = resolvedMargin(u.bottom, h.bottom, paperH / 2.0);
    r.printableRectMm = QRectF(left, top,
                               std::max(0.0, paperW - left - right),
                               std::max(0.0, paperH - top - bottom));
    r.clipRectMm = r.printableRectMm;

    if (r.printableRectMm.isEmpty() || iw <= kEps || ih <= kEps) {
        r.imageRectMm = r.printableRectMm;
        return r;
    }

    const QRectF &pr = r.printableRectMm;
    if (in.mode == Mode::FitPage) {
        // 等比适应可打印区并居中，内容不旋转、不变形。
        const double s = std::min(pr.width() / iw, pr.height() / ih);
        const double w = iw * s;
        const double hgt = ih * s;
        r.imageRectMm = QRectF(pr.center().x() - w / 2.0, pr.center().y() - hgt / 2.0,
                               w, hgt);
    } else {
        // 1:1：按物理原尺寸居中；越出可打印区只裁切，绝不静默缩小。
        const QSizeF phys = physicalSizeMm(in.imagePixels, r.effectiveDpi);
        r.imageRectMm = QRectF(pr.center().x() - phys.width() / 2.0,
                               pr.center().y() - phys.height() / 2.0,
                               phys.width(), phys.height());
        r.clipped = !pr.contains(r.imageRectMm);
    }
    return r;
}

QString summarize(const Result &r)
{
    const QRectF &im = r.imageRectMm;
    QString s = QStringLiteral("%1 %2 · %3×%4 mm · 图像 %5×%6 mm @%7 dpi")
                    .arg(r.landscape ? QStringLiteral("landscape") : QStringLiteral("portrait"))
                    .arg(r.paperRectMm.width())
                    .arg(r.paperRectMm.height())
                    .arg(im.width(), 0, 'f', 1)
                    .arg(im.height(), 0, 'f', 1)
                    .arg(r.effectiveDpi.width(), 0, 'f', 0);
    if (r.dpiEstimated) {
        s += QStringLiteral(" (estimated @96)");
    }
    if (r.hardMarginClamped) {
        s += QStringLiteral(" [hard margins clamped]");
    }
    if (r.clipped) {
        s += QStringLiteral(" [clipped to printable area]");
    }
    return s;
}

} // namespace PrintLayout
