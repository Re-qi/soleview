#include "PrintPreviewDialog.h"

#include "PrintRender.h"
#include "UiStyle.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QPageLayout>
#include <QPrintDialog>
#include <QPrintPreviewWidget>
#include <QPrinter>
#include <QPushButton>
#include <QStringList>
#include <QVBoxLayout>

static QPageLayout::Orientation desiredOrientation(const QImage &image, int choice);

PrintPreviewDialog::PrintPreviewDialog(const QImage &image, double dpiX, double dpiY,
                                       QWidget *parent)
    : QDialog(parent), m_image(image), m_dpiX(dpiX), m_dpiY(dpiY)
{
    setWindowTitle(tr("打印预览"));
    setWindowFlags(windowFlags() & ~Qt::WindowContextHelpButtonHint);
    setStyleSheet(UiStyle::dialogQss());
    resize(1020, 740);

    // 预览默认按图像长宽比选纸张方向；用户可手动覆盖（见 onOrientationChanged）。
    m_printer = new QPrinter(QPrinter::HighResolution);   // QPrinter 不是 QObject，手动释放
    m_printer->setPageOrientation(image.width() > image.height()
                                      ? QPageLayout::Landscape
                                      : QPageLayout::Portrait);
    m_preview = new QPrintPreviewWidget(m_printer, this);
    connect(m_preview, &QPrintPreviewWidget::paintRequested,
            this, &PrintPreviewDialog::onPaintRequested);

    m_orientation = new QComboBox(this);
    m_orientation->setObjectName(QStringLiteral("previewOrientation"));
    m_orientation->addItem(tr("自动（按图像）"));
    m_orientation->addItem(tr("纵向"));
    m_orientation->addItem(tr("横向"));
    connect(m_orientation, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &PrintPreviewDialog::onOrientationChanged);

    m_mode = new QComboBox(this);
    m_mode->setObjectName(QStringLiteral("previewMode"));
    m_mode->addItem(tr("适应页面"));
    m_mode->addItem(tr("1:1 实际尺寸"));
    connect(m_mode, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &PrintPreviewDialog::onModeChanged);

    auto marginSpin = [this](const char *objectName) {
        auto *s = new QDoubleSpinBox(this);
        s->setObjectName(QString::fromLatin1(objectName));
        s->setRange(0.0, 50.0);
        s->setSingleStep(1.0);
        s->setDecimals(1);
        s->setSuffix(QStringLiteral(" mm"));
        return s;
    };
    m_left = marginSpin("previewLeft");
    m_top = marginSpin("previewTop");
    m_right = marginSpin("previewRight");
    m_bottom = marginSpin("previewBottom");
    for (QDoubleSpinBox *s : {m_left, m_top, m_right, m_bottom}) {
        connect(s, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
                this, [this]() { m_preview->updatePreview(); });
    }

    m_info = new QLabel(this);
    m_note = new QLabel(this);
    m_warning = new QLabel(this);
    m_warning->setWordWrap(true);

    auto *ctrl = new QWidget(this);
    ctrl->setObjectName(QStringLiteral("printCtrl"));
    auto *grid = new QGridLayout(ctrl);
    grid->setContentsMargins(12, 10, 12, 8);
    grid->setHorizontalSpacing(12);
    grid->setVerticalSpacing(6);
    grid->addWidget(new QLabel(tr("纸张方向"), this), 0, 0);
    grid->addWidget(m_orientation, 0, 1);
    grid->addWidget(new QLabel(tr("打印模式"), this), 0, 2);
    grid->addWidget(m_mode, 0, 3);
    grid->addWidget(new QLabel(tr("页边距"), this), 1, 0);
    auto *marginsRow = new QHBoxLayout();
    marginsRow->setSpacing(6);
    marginsRow->addWidget(new QLabel(tr("左"), this));
    marginsRow->addWidget(m_left);
    marginsRow->addWidget(new QLabel(tr("上"), this));
    marginsRow->addWidget(m_top);
    marginsRow->addWidget(new QLabel(tr("右"), this));
    marginsRow->addWidget(m_right);
    marginsRow->addWidget(new QLabel(tr("下"), this));
    marginsRow->addWidget(m_bottom);
    marginsRow->addStretch(1);
    grid->addLayout(marginsRow, 1, 1, 1, 3);
    grid->addWidget(m_info, 2, 0, 1, 4);
    grid->addWidget(m_note, 3, 0, 1, 4);
    grid->addWidget(m_warning, 4, 0, 1, 4);

    auto *printBtn = new QPushButton(tr("打印…"), this);
    printBtn->setObjectName(QStringLiteral("btnPrimary"));
    auto *closeBtn = new QPushButton(tr("关闭"), this);
    closeBtn->setObjectName(QStringLiteral("btnSubtle"));
    connect(printBtn, &QPushButton::clicked, this, &PrintPreviewDialog::onPrintClicked);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::reject);
    auto *buttons = new QHBoxLayout();
    buttons->addStretch(1);
    buttons->addWidget(printBtn);
    buttons->addWidget(closeBtn);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    root->addWidget(m_preview, 1);
    root->addWidget(ctrl);
    root->addLayout(buttons);

    m_preview->updatePreview();
}

PrintPreviewDialog::~PrintPreviewDialog()
{
    delete m_printer;
}

QString PrintPreviewDialog::stateReport() const
{
    QPrinter probe(QPrinter::HighResolution);
    probe.setOutputFormat(QPrinter::PdfFormat);   // 探针不接触实体打印机
    probe.setPageLayout(m_printer->pageLayout());
    probe.setPageOrientation(desiredOrientation(m_image, m_orientation->currentIndex()));
    const PrintLayout::Result r = layoutFor(&probe);
    const PrintLayout::MarginsMm m = margins();
    return QStringLiteral("orientation=%1 mode=%2 margins=%3,%4,%5,%6 "
                          "paper=%7x%8 draw=%9,%10,%11,%12 dpi=%13 estimated=%14 "
                          "clamped=%15 clipped=%16")
        .arg(m_orientation->currentIndex())
        .arg(m_mode->currentIndex())
        .arg(m.left).arg(m.top).arg(m.right).arg(m.bottom)
        .arg(r.paperRectMm.width()).arg(r.paperRectMm.height())
        .arg(r.imageRectMm.left()).arg(r.imageRectMm.top())
        .arg(r.imageRectMm.width()).arg(r.imageRectMm.height())
        .arg(r.effectiveDpi.width())
        .arg(r.dpiEstimated ? 1 : 0)
        .arg(r.hardMarginClamped ? 1 : 0)
        .arg(r.clipped ? 1 : 0);
}

static QPageLayout::Orientation desiredOrientation(const QImage &image, int choice)
{
    if (choice == 1) {
        return QPageLayout::Portrait;
    }
    if (choice == 2) {
        return QPageLayout::Landscape;
    }
    return image.width() > image.height() ? QPageLayout::Landscape : QPageLayout::Portrait;
}

PrintLayout::MarginsMm PrintPreviewDialog::margins() const
{
    return PrintLayout::MarginsMm{m_left->value(), m_top->value(),
                                  m_right->value(), m_bottom->value()};
}

PrintLayout::Result PrintPreviewDialog::layoutFor(QPrinter *printer) const
{
    const PrintLayout::Mode mode = m_mode->currentIndex() == 1
                                       ? PrintLayout::Mode::ActualSize
                                       : PrintLayout::Mode::FitPage;
    const PrintLayout::Input in = PrintRender::makeInput(
        *printer, m_image.size(), m_dpiX, m_dpiY, margins(), mode);
    return PrintLayout::compute(in);
}

void PrintPreviewDialog::refreshInfo(const PrintLayout::Result &layout)
{
    // 说明里的「实际尺寸」必须是像素 ÷ DPI 的物理尺寸，不是适应页面后的绘制矩形。
    const QSizeF phys = PrintLayout::physicalSizeMm(m_image.size(), layout.effectiveDpi);
    m_info->setText(tr("图像 %1 × %2 像素 · 实际尺寸 %3 × %4 mm · %5 dpi")
                        .arg(m_image.width())
                        .arg(m_image.height())
                        .arg(phys.width(), 0, 'f', 1)
                        .arg(phys.height(), 0, 'f', 1)
                        .arg(layout.effectiveDpi.width(), 0, 'f', 0));
    m_note->setText(layout.dpiEstimated
                        ? tr("未找到 EXIF DPI，按 96 dpi 估算（@96）")
                        : tr("DPI 来自 EXIF"));

    QStringList warnings;
    if (layout.hardMarginClamped) {
        warnings << tr("页边距已按打印机硬边距下限钳制");
    }
    if (layout.clipped) {
        warnings << tr("1:1 超出可打印区，已按页边距裁切（未缩小）");
    }
    m_warning->setText(warnings.join(QStringLiteral(" · ")));
}

void PrintPreviewDialog::onPaintRequested(QPrinter *printer)
{
    // 方向由本对话框控制，不依赖预览控件内部的页面设置状态。
    const QPageLayout::Orientation want = desiredOrientation(m_image, m_orientation->currentIndex());
    if (printer->pageLayout().orientation() != want) {
        printer->setPageOrientation(want);
        QMetaObject::invokeMethod(m_preview, "updatePreview", Qt::QueuedConnection);
    }
    const PrintLayout::Result layout = layoutFor(printer);
    // 唯一绘制入口：预览与真实打印共用。
    PrintRender::paintPrintPage(*printer, m_image, layout);
    refreshInfo(layout);
}

void PrintPreviewDialog::onOrientationChanged()
{
    const QPageLayout::Orientation want = desiredOrientation(m_image, m_orientation->currentIndex());
    m_printer->setPageOrientation(want);
    m_preview->updatePreview();
}

void PrintPreviewDialog::onModeChanged()
{
    m_preview->updatePreview();
}

void PrintPreviewDialog::onPrintClicked()
{
    // 打印用一份干净的 QPrinter：预览控件可能把它切到 PDF 输出模式。
    // 页面设置从预览打印机继承，方向与模式仍取同一组控件，保证几何一致。
    QPrinter out(QPrinter::HighResolution);
    out.setPageLayout(m_printer->pageLayout());
    out.setPageOrientation(desiredOrientation(m_image, m_orientation->currentIndex()));
    QPrintDialog dlg(&out, this);
    if (dlg.exec() != QDialog::Accepted) {
        return;
    }
    out.setPageOrientation(desiredOrientation(m_image, m_orientation->currentIndex()));
    const PrintLayout::Mode mode = m_mode->currentIndex() == 1
                                       ? PrintLayout::Mode::ActualSize
                                       : PrintLayout::Mode::FitPage;
    PrintRender::renderPage(out, m_image, m_dpiX, m_dpiY, margins(), mode);
}
