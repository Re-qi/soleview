#pragma once

#include "PrintLayout.h"

#include <QDialog>
#include <QString>

class QComboBox;
class QDoubleSpinBox;
class QImage;
class QLabel;
class QPrintPreviewWidget;
class QPrinter;

// X-1 / #13：打印预览对话框。基于 QPrintPreviewWidget（PrintSupport），
// 预览绘制与「打印」按钮都走 PrintRender::renderPage 同一条管线。
class PrintPreviewDialog : public QDialog
{
    Q_OBJECT
public:
    PrintPreviewDialog(const QImage &image, double dpiX, double dpiY,
                       QWidget *parent = nullptr);
    ~PrintPreviewDialog() override;

    // 探针用：当前控件状态下的布局摘要（不绘制、不弹打印机）。
    QString stateReport() const;

private slots:
    void onPaintRequested(QPrinter *printer);
    void onOrientationChanged();
    void onModeChanged();
    void onPrintClicked();

private:
    PrintLayout::Result layoutFor(QPrinter *printer) const;
    PrintLayout::MarginsMm margins() const;
    void refreshInfo(const PrintLayout::Result &layout);

    QImage m_image;
    double m_dpiX = 0.0;
    double m_dpiY = 0.0;
    QPrinter *m_printer = nullptr;
    QPrintPreviewWidget *m_preview = nullptr;
    QComboBox *m_orientation = nullptr;
    QComboBox *m_mode = nullptr;
    QDoubleSpinBox *m_left = nullptr;
    QDoubleSpinBox *m_top = nullptr;
    QDoubleSpinBox *m_right = nullptr;
    QDoubleSpinBox *m_bottom = nullptr;
    QLabel *m_info = nullptr;
    QLabel *m_note = nullptr;
    QLabel *m_warning = nullptr;
};
