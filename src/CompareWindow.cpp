#include "CompareWindow.h"

#include "ImageCanvas.h"

#include <QCheckBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QImage>
#include <QImageReader>
#include <QKeyEvent>
#include <QLabel>
#include <QLocale>
#include <QPixmap>
#include <QPushButton>
#include <QScrollBar>
#include <QSplitter>
#include <QVBoxLayout>

#include <utility>

CompareWindow::CompareWindow(QWidget *parent)
    : QWidget(parent)
{
    setWindowTitle(tr("双图对比 — SoleView"));
    setMinimumSize(820, 520);

    auto *bar = new QWidget(this);
    auto *hb = new QHBoxLayout(bar);
    hb->setContentsMargins(10, 6, 10, 6);
    hb->setSpacing(8);

    auto makePane = [this, bar, hb](const QString &tag, bool left) {
        auto *tagLabel = new QLabel(tag, bar);
        tagLabel->setStyleSheet(QStringLiteral("font-weight:600;"));
        auto *canvas = new ImageCanvas(this);
        auto *info = new QLabel(tr("未选择"), bar);
        info->setMinimumWidth(200);
        auto *btn = new QPushButton(tr("选择…"), bar);
        connect(btn, &QPushButton::clicked, this, [this, canvas, info]() {
            const QString path = QFileDialog::getOpenFileName(this, tr("选择对比图片"));
            if (path.isEmpty())
                return;
            if (loadInto(canvas, info, path))
                reconcileView();
        });
        hb->addWidget(tagLabel);
        hb->addWidget(btn);
        hb->addWidget(info);
        if (left) {
            m_leftCanvas = canvas;
            m_leftInfo = info;
        } else {
            m_rightCanvas = canvas;
            m_rightInfo = info;
        }
        return canvas;
    };

    ImageCanvas *left = makePane(tr("A"), true);
    hb->addSpacing(12);
    ImageCanvas *right = makePane(tr("B"), false);
    hb->addStretch(1);

    m_syncZoom = new QCheckBox(tr("同步缩放"), bar);
    m_syncZoom->setChecked(true);
    m_syncPan = new QCheckBox(tr("同步平移"), bar);
    m_syncPan->setChecked(true);
    hb->addWidget(m_syncZoom);
    hb->addWidget(m_syncPan);

    auto *fitBtn = new QPushButton(tr("适配窗口"), bar);
    connect(fitBtn, &QPushButton::clicked, this, [this]() {
        m_syncing = true;
        m_leftCanvas->fitToWindow();
        m_rightCanvas->fitToWindow();
        m_syncing = false;
        reconcileView();
    });
    hb->addWidget(fitBtn);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->addWidget(left);
    splitter->addWidget(right);
    splitter->setChildrenCollapsible(false);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 1);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(bar);
    layout->addWidget(splitter, 1);

    wireCanvas(left);
    wireCanvas(right);

    // 打开同步开关的瞬间先把两张图拉到同一倍率 / 同一中心；日常缩放平移再按增量同步。
    m_syncZoom->setToolTip(tr("开启后，手动缩放任一张会同步到另一张；初次打开各自适配"));
    connect(m_syncZoom, &QCheckBox::toggled, this, [this](bool on) {
        if (!on || !m_leftCanvas->imageViewportRect().isValid()
            || !m_rightCanvas->imageViewportRect().isValid()) {
            return;
        }
        m_syncing = true;
        m_rightCanvas->setZoom(m_leftCanvas->zoom());
        m_syncing = false;
    });
    connect(m_syncPan, &QCheckBox::toggled, this, [this](bool on) {
        if (!on || !m_leftCanvas->imageViewportRect().isValid()
            || !m_rightCanvas->imageViewportRect().isValid()) {
            return;
        }
        m_syncing = true;
        m_rightCanvas->centerImageAt(normalizedCenter(m_leftCanvas));
        m_syncing = false;
    });
}

bool CompareWindow::loadImages(const QString &left, const QString &right)
{
    const bool okLeft = loadLeft(left);
    const bool okRight = loadRight(right);
    reconcileView();
    return okLeft && okRight;
}

bool CompareWindow::loadLeft(const QString &path)
{
    return loadInto(m_leftCanvas, m_leftInfo, path);
}

bool CompareWindow::loadRight(const QString &path)
{
    return loadInto(m_rightCanvas, m_rightInfo, path);
}

bool CompareWindow::loadInto(ImageCanvas *canvas, QLabel *info, const QString &path)
{
    QImageReader reader(path);
    reader.setAutoTransform(true);
    const QImage image = reader.read();
    if (image.isNull()) {
        info->setText(tr("打不开：%1").arg(reader.errorString()));
        return false;
    }
    // 装图自带的 fit 不向外传播：两张图各自适配，手动缩放时才同步。
    const bool wasSyncing = m_syncing;
    m_syncing = true;
    canvas->setPixmap(QPixmap::fromImage(image), /*fitAfter=*/true);
    m_syncing = wasSyncing;
    const QFileInfo fi(path);
    info->setText(tr("%1 · %2×%3 · %4")
                      .arg(fi.fileName())
                      .arg(image.width())
                      .arg(image.height())
                      .arg(QLocale().formattedDataSize(fi.size())));
    return true;
}

void CompareWindow::wireCanvas(ImageCanvas *canvas)
{
    connect(canvas, &ImageCanvas::zoomChanged, this, [this, canvas](qreal zoom) {
        if (m_syncing || !m_syncZoom->isChecked())
            return;
        ImageCanvas *peer = other(canvas);
        if (!peer)
            return;
        m_syncing = true;
        peer->setZoom(zoom);
        m_syncing = false;
    });

    auto wireBar = [this, canvas](QScrollBar *bar) {
        connect(bar, &QScrollBar::valueChanged, this, [this, canvas](int) {
            if (m_syncing || !m_syncPan->isChecked())
                return;
            ImageCanvas *peer = other(canvas);
            if (!peer)
                return;
            const QPointF center = normalizedCenter(canvas);
            m_syncing = true;
            peer->centerImageAt(center);
            m_syncing = false;
        });
    };
    wireBar(canvas->horizontalScrollBar());
    wireBar(canvas->verticalScrollBar());
}

ImageCanvas *CompareWindow::other(ImageCanvas *canvas) const
{
    if (canvas == m_leftCanvas)
        return m_rightCanvas;
    if (canvas == m_rightCanvas)
        return m_leftCanvas;
    return nullptr;
}

QPointF CompareWindow::normalizedCenter(ImageCanvas *canvas)
{
    const QRect rect = canvas->imageViewportRect();
    if (rect.width() <= 0 || rect.height() <= 0)
        return QPointF(0.5, 0.5);
    const QPoint viewCenter = canvas->viewport()->rect().center();
    const qreal x = qBound<qreal>(0.0, qreal(viewCenter.x() - rect.left()) / rect.width(), 1.0);
    const qreal y = qBound<qreal>(0.0, qreal(viewCenter.y() - rect.top()) / rect.height(), 1.0);
    return QPointF(x, y);
}

void CompareWindow::reconcileView()
{
    if (!m_leftCanvas || !m_rightCanvas)
        return;
    if (!m_leftCanvas->imageViewportRect().isValid()
        || !m_rightCanvas->imageViewportRect().isValid()) {
        return;
    }
    m_syncing = true;
    // 初始各自适配（尺寸差很大时不把小的压成邮票），只按 A 的归一化中心对齐；
    // 手动缩放后由 zoomChanged 同步成同一倍率。
    m_rightCanvas->centerImageAt(normalizedCenter(m_leftCanvas));
    m_syncing = false;
}

QString CompareWindow::smokeReport() const
{
    auto one = [](const ImageCanvas *canvas) {
        const QRect r = canvas->imageViewportRect();
        return QStringLiteral("zoom=%1 rect=%2,%3 %4x%5")
            .arg(canvas->zoom(), 0, 'f', 3)
            .arg(r.x())
            .arg(r.y())
            .arg(r.width())
            .arg(r.height());
    };
    return QStringLiteral("A: %1 | %2\nB: %3 | %4\nsyncZoom=%5 syncPan=%6\n")
        .arg(one(m_leftCanvas), m_leftInfo->text(), one(m_rightCanvas), m_rightInfo->text())
        .arg(m_syncZoom->isChecked() ? 1 : 0)
        .arg(m_syncPan->isChecked() ? 1 : 0);
}

QString CompareWindow::syncSelfCheck()
{
    if (!m_leftCanvas || !m_rightCanvas
        || !m_leftCanvas->imageViewportRect().isValid()
        || !m_rightCanvas->imageViewportRect().isValid()) {
        return QStringLiteral("syncSelfCheck: no image\n");
    }
    // 放大到两张图都产生滚动行程，平移同步才有可观测位移。
    m_leftCanvas->setZoom(4.0);
    const qreal zoomB = m_rightCanvas->zoom();
    m_rightCanvas->centerImageAt(QPointF(0.3, 0.7));
    const QPointF centerA = normalizedCenter(m_leftCanvas);
    return QStringLiteral("syncSelfCheck: zoomA=4.000 -> zoomB=%1; "
                          "centerB=(0.300,0.700) -> centerA=(%2,%3)\n")
        .arg(zoomB, 0, 'f', 3)
        .arg(centerA.x(), 0, 'f', 3)
        .arg(centerA.y(), 0, 'f', 3);
}

void CompareWindow::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Escape) {
        close();
        return;
    }
    QWidget::keyPressEvent(event);
}