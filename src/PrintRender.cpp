#include "PrintRender.h"

#include <QImage>
#include <QPageLayout>
#include <QPageSize>
#include <QPainter>
#include <QRectF>

namespace PrintRender {

PrintLayout::Input makeInput(const QPrinter &printer, const QSize &imagePixels,
                             double dpiX, double dpiY,
                             const PrintLayout::MarginsMm &userMargins,
                             PrintLayout::Mode mode)
{
    PrintLayout::Input in;
    in.imagePixels = imagePixels;
    in.dpiX = dpiX;
    in.dpiY = dpiY;
    in.margins = userMargins;
    in.mode = mode;

    // pageLayout().pageSize() 始终是纵向口径的纸型，方向单独存。
    const QSizeF sizeMm = printer.pageLayout().pageSize().size(QPageSize::Millimeter);
    in.paperSizeMm = sizeMm;
    in.orientation = printer.pageLayout().orientation() == QPageLayout::Landscape
                         ? PrintLayout::Orientation::Landscape
                         : PrintLayout::Orientation::Portrait;

    // 打印机物理不可打印区：整纸 rect 与可打印 rect 的差。PDF 两者相同 → 全 0。
    const QRectF paper = printer.paperRect(QPrinter::Millimeter);
    const QRectF printable = printer.pageRect(QPrinter::Millimeter);
    in.hardMargins.left = qMax(0.0, printable.left() - paper.left());
    in.hardMargins.top = qMax(0.0, printable.top() - paper.top());
    in.hardMargins.right = qMax(0.0, paper.right() - printable.right());
    in.hardMargins.bottom = qMax(0.0, paper.bottom() - printable.bottom());
    return in;
}

void paintPrintPage(QPrinter &printer, const QImage &image,
                    const PrintLayout::Result &layout)
{
    const QRect paperDev = printer.paperRect(QPrinter::DevicePixel).toAlignedRect();
    if (paperDev.isEmpty() || layout.paperRectMm.isEmpty()) {
        return;
    }

    QPainter painter(&printer);
    if (!painter.isActive()) {
        return;
    }
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    // 逻辑坐标 = 整张纸的设备像素；mm → 设备 的映射只依赖这张纸的宽高，
    // 与打印机默认 viewport（有的实现只含 pageRect）无关，避免错位/变形。
    painter.setViewport(paperDev);
    painter.setWindow(paperDev);

    const double sx = double(paperDev.width()) / layout.paperRectMm.width();
    const double sy = double(paperDev.height()) / layout.paperRectMm.height();
    const auto toDevice = [&](const QRectF &mm) -> QRectF {
        return QRectF(paperDev.left() + mm.left() * sx,
                      paperDev.top() + mm.top() * sy,
                      mm.width() * sx,
                      mm.height() * sy);
    };

    painter.save();
    painter.setClipRect(toDevice(layout.clipRectMm), Qt::ReplaceClip);
    painter.drawImage(toDevice(layout.imageRectMm), image);
    painter.restore();
    painter.end();
}

PrintLayout::Result renderPage(QPrinter &printer, const QImage &image,
                               double dpiX, double dpiY,
                               const PrintLayout::MarginsMm &userMargins,
                               PrintLayout::Mode mode)
{
    const PrintLayout::Input in = makeInput(printer, image.size(), dpiX, dpiY,
                                            userMargins, mode);
    const PrintLayout::Result layout = PrintLayout::compute(in);
    paintPrintPage(printer, image, layout);
    return layout;
}

} // namespace PrintRender
