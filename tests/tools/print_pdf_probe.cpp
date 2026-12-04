// X-1 / #13：PDF 几何验收耗材生成器。
// 只用 QPrinter::PdfFormat 落临时 PDF，不接实体打印机、不弹 GUI。
// 同时写 expected.txt，供 verify_print_pdf.py 解析 MediaBox / cm 矩阵核对。
#include "PrintLayout.h"
#include "PrintRender.h"

#include <QColor>
#include <QFile>
#include <QFont>
#include <QGuiApplication>
#include <QImage>
#include <QPageLayout>
#include <QPageSize>
#include <QPrinter>
#include <QTextStream>

#include <cmath>

namespace {

struct Case {
    const char *name;
    QSize pixels;
    double dpi;
    PrintLayout::Orientation orientation;
    PrintLayout::Mode mode;
    QSizeF paperMm;
    PrintLayout::MarginsMm margins;
    QImage image;
};

// 模拟「预览 paintRequested」路径：显式 compute + paintPrintPage。
PrintLayout::Result previewPath(QPrinter &printer, const QImage &image,
                                const Case &c)
{
    const PrintLayout::Input in = PrintRender::makeInput(
        printer, image.size(), c.dpi, c.dpi, c.margins, c.mode);
    const PrintLayout::Result layout = PrintLayout::compute(in);
    PrintRender::paintPrintPage(printer, image, layout);
    return layout;
}

// 模拟「直接打印 / 预览打印按钮」路径：renderPage 一步到位。
PrintLayout::Result directPath(QPrinter &printer, const QImage &image,
                               const Case &c)
{
    return PrintRender::renderPage(printer, image, c.dpi, c.dpi, c.margins, c.mode);
}

void makePrinter(QPrinter &printer, const QString &path, const QSizeF &paperMm,
                 PrintLayout::Orientation orientation)
{
    printer.setOutputFormat(QPrinter::PdfFormat);
    printer.setOutputFileName(path);
    printer.setPageSize(QPageSize(paperMm, QPageSize::Millimeter, QString(),
                                  QPageSize::ExactMatch));
    printer.setPageOrientation(orientation == PrintLayout::Orientation::Landscape
                                   ? QPageLayout::Landscape
                                   : QPageLayout::Portrait);
    // PDF 允许 0 边距：可打印区 = 整张纸。
    printer.setPageMargins(QMarginsF(0, 0, 0, 0), QPageLayout::Millimeter);
}

} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    if (argc < 2) {
        return 2;
    }
    const QString outDir = QString::fromLocal8Bit(argv[1]);

    QImage portrait(1200, 1800, QImage::Format_RGB32);
    portrait.fill(QColor(0x30, 0x90, 0xd0));
    QImage landscape(1800, 1200, QImage::Format_RGB32);
    landscape.fill(QColor(0xd0, 0x70, 0x30));
    QImage actual(3000, 2000, QImage::Format_RGB32);
    actual.fill(QColor(0x40, 0xb0, 0x70));
    QImage marginImg(1200, 1800, QImage::Format_RGB32);
    marginImg.fill(QColor(0x80, 0x50, 0xc0));
    QImage clipped(6000, 4000, QImage::Format_RGB32);
    clipped.fill(QColor(0xc0, 0x40, 0x50));

    const Case cases[] = {
        {"portrait", QSize(1200, 1800), 300.0, PrintLayout::Orientation::Portrait,
         PrintLayout::Mode::FitPage, PrintLayout::a4Mm(), {}, portrait},
        {"landscape", QSize(1800, 1200), 300.0, PrintLayout::Orientation::Landscape,
         PrintLayout::Mode::FitPage, PrintLayout::a4Mm(), {}, landscape},
        {"actual300", QSize(3000, 2000), 300.0, PrintLayout::Orientation::Landscape,
         PrintLayout::Mode::ActualSize, PrintLayout::a4Mm(), {}, actual},
        {"margins", QSize(1200, 1800), 300.0, PrintLayout::Orientation::Portrait,
         PrintLayout::Mode::FitPage, PrintLayout::a4Mm(),
         {10.0, 12.0, 14.0, 16.0}, marginImg},
        {"clipped", QSize(6000, 4000), 300.0, PrintLayout::Orientation::Landscape,
         PrintLayout::Mode::ActualSize, PrintLayout::a4Mm(),
         {10.0, 10.0, 10.0, 10.0}, clipped},
    };

    QFile expected(outDir + QStringLiteral("/expected.txt"));
    if (!expected.open(QIODevice::WriteOnly | QIODevice::Text)) {
        return 3;
    }
    QTextStream ts(&expected);

    for (const Case &c : cases) {
        const QString path = outDir + QStringLiteral("/") + QString::fromLatin1(c.name)
                             + QStringLiteral(".pdf");
        QPrinter printer(QPrinter::HighResolution);
        makePrinter(printer, path, c.paperMm, c.orientation);
        const PrintLayout::Result r = previewPath(printer, c.image, c);
        // name|paperW|paperH|imgX|imgY|imgW|imgH|printL|printT|printR|printB|clipped
        ts << c.name << '|'
           << r.paperRectMm.width() << '|' << r.paperRectMm.height() << '|'
           << r.imageRectMm.left() << '|' << r.imageRectMm.top() << '|'
           << r.imageRectMm.width() << '|' << r.imageRectMm.height() << '|'
           << r.printableRectMm.left() << '|' << r.printableRectMm.top() << '|'
           << r.printableRectMm.right() << '|' << r.printableRectMm.bottom() << '|'
           << (r.clipped ? 1 : 0) << '\n';
    }

    // 预览触发打印 vs 直接打印：同一组输入，两条入口，几何应完全一致。
    {
        const Case c = {"same", QSize(3000, 2000), 300.0,
                        PrintLayout::Orientation::Landscape,
                        PrintLayout::Mode::ActualSize, PrintLayout::a4Mm(),
                        {5.0, 5.0, 5.0, 5.0}, actual};
        QPrinter p1(QPrinter::HighResolution);
        makePrinter(p1, outDir + QStringLiteral("/preview-path.pdf"),
                    c.paperMm, c.orientation);
        const PrintLayout::Result r1 = previewPath(p1, c.image, c);
        QPrinter p2(QPrinter::HighResolution);
        makePrinter(p2, outDir + QStringLiteral("/direct-path.pdf"),
                    c.paperMm, c.orientation);
        const PrintLayout::Result r2 = directPath(p2, c.image, c);
        ts << "same|"
           << r1.imageRectMm.left() << '|' << r1.imageRectMm.top() << '|'
           << r1.imageRectMm.width() << '|' << r1.imageRectMm.height() << '|'
           << r2.imageRectMm.left() << '|' << r2.imageRectMm.top() << '|'
           << r2.imageRectMm.width() << '|' << r2.imageRectMm.height() << '\n';
    }
    expected.flush();
    return 0;
}
