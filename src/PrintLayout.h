#pragma once

#include <QRectF>
#include <QSize>
#include <QSizeF>
#include <QString>

// 打印布局纯计算（Qt Core，无 GUI / PrintSupport 依赖）。
// ---------------------------------------------------------------------------
// 打印预览与真实打印必须共用本模块：所有 mm 口径的几何都在这里算完，
// 绘制层只是把 mm 矩形映射到设备坐标，不再各自推导布局。
// 1:1 口径：物理尺寸(mm) = 像素 ÷ DPI × 25.4。
namespace PrintLayout {

enum class Orientation { Auto, Portrait, Landscape };
enum class Mode { FitPage, ActualSize };

struct MarginsMm {
    double left = 0.0;
    double top = 0.0;
    double right = 0.0;
    double bottom = 0.0;
};

struct Input {
    QSize imagePixels;                  // 图像像素尺寸
    double dpiX = 0.0;                  // EXIF DPI；<=0 视为缺失
    double dpiY = 0.0;
    QSizeF paperSizeMm;                 // 纸张尺寸，纵向口径（A4 = 210×297）
    Orientation orientation = Orientation::Auto;
    MarginsMm margins;                  // 用户页边距（mm）
    MarginsMm hardMargins;              // 打印机硬边距下限（mm）；PDF 全 0
    Mode mode = Mode::FitPage;
};

struct Result {
    QRectF paperRectMm;                 // 纸张矩形（已含方向）
    QRectF printableRectMm;             // 可打印区（已应用页边距与硬边距下限）
    QRectF imageRectMm;                 // 图像绘制矩形；1:1 时是物理原尺寸，可能越出可打印区
    QRectF clipRectMm;                  // 绘制裁切区（= 可打印区）
    QSizeF effectiveDpi;                // 实际生效 DPI（缺失轴已回落）
    bool dpiEstimated = false;          // 任一轴缺失 → @96 估算
    bool hardMarginClamped = false;     // 用户边距被硬边距下限抬高
    bool clipped = false;               // 1:1 超出可打印区，按边距裁切（不静默缩小）
    bool landscape = false;             // 最终纸张方向
};

// 纯计算入口。
Result compute(const Input &in);

// 常用纸张（纵向口径）。
QSizeF a4Mm();
QSizeF letterMm();

// 1:1 物理尺寸。
QSizeF physicalSizeMm(const QSize &pixels, const QSizeF &dpi);

// 预览说明用的纯文本摘要（不涉及翻译）。
QString summarize(const Result &r);

} // namespace PrintLayout
