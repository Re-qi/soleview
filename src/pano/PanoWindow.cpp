#include "PanoWindow.h"

#include "PanoGlobe.h"

#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QScreen>
#include <QVBoxLayout>
#include <cmath>

namespace {

// 与主程序一致的石墨底（UiStyle::Bg / Panel），此处独立进程不依赖主题系统，
// 只取同色系常量，避免全景图周围出现浅色边框干扰观感。
const char *kBackdrop = "#101113";

QString hudQss()
{
    return QStringLiteral(
        "#panoHud { background-color: rgba(24, 25, 28, 0.92);"
        " border: 1px solid rgba(255, 255, 255, 0.14); border-radius: 10px; }"
        "#panoHud QPushButton { color: #d5d7da; background: #2a2c30;"
        " border: 1px solid rgba(255,255,255,0.14); border-radius: 6px;"
        " padding: 0 12px; font-size: 12px; min-height: 24px; }"
        "#panoHud QPushButton:hover { background: #35383e; color: #f2f2f2; }"
        "#panoHud QPushButton:pressed { background: #2d2f34; }"
        "#panoHud QPushButton:focus { border: 1px solid #55c0f0; }"
        "#panoHud QLabel { color: #92979e; font-size: 11px; background: transparent; }"
        "#panoFov { color: #d5d7da; }");
}

} // namespace

PanoWindow::PanoWindow(const QString &imagePath, double heading, double pitch, double fov,
                       QWidget *parent, float exposureEv)
    // 必须显式补齐装饰位：只写 Qt::Window 会让 Qt 跳过默认的标题栏/系统菜单/按钮，
    // 窗口变成一块无边框黑屏——左上角没有图标与标题、无法拖动也无法点关闭，
    // 任务栏里也只是一个认不出的空窗口。
    : QWidget(parent, Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint
                        | Qt::WindowMinimizeButtonHint | Qt::WindowMaximizeButtonHint
                        | Qt::WindowCloseButtonHint)
{
    setAttribute(Qt::WA_DeleteOnClose, false);
    // 防止拖成一条缝后渲染区高度为 0（paintEvent 会除零取样子步长）。
    setMinimumSize(640, 480);
    setStyleSheet(QStringLiteral("background:%1;").arg(QLatin1String(kBackdrop)));

    buildUi();
    // 首次加载：窗口首次 openImage 时还未显示，syncWindowForImage 会把它居中。
    m_ok = openImage(imagePath, heading, pitch, fov, exposureEv);
}

void PanoWindow::buildUi()
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);

    m_globe = new PanoGlobe(this);
    lay->addWidget(m_globe);

    // —— 底部操作条（重置视角 / 当前视野 / 用法提示）——
    // 独立浮层而不是参与布局：贴底居中、压在球面上，不挤压渲染区高度。
    m_hud = new QWidget(this);
    m_hud->setObjectName(QStringLiteral("panoHud"));
    m_hud->setAttribute(Qt::WA_StyledBackground, true);
    m_hud->setStyleSheet(hudQss());
    auto *hl = new QHBoxLayout(m_hud);
    hl->setContentsMargins(10, 6, 12, 6);
    hl->setSpacing(10);

    m_resetBtn = new QPushButton(tr("重置视角"), m_hud);
    m_resetBtn->setCursor(Qt::PointingHandCursor);
    m_resetBtn->setFocusPolicy(Qt::StrongFocus);
    m_resetBtn->setToolTip(tr("回到图片标记的初始方向与初始视野（R）"));
    connect(m_resetBtn, &QPushButton::clicked, this, [this]() { m_globe->resetView(); });
    hl->addWidget(m_resetBtn, 0, Qt::AlignVCenter);

    m_fovLabel = new QLabel(m_hud);
    m_fovLabel->setObjectName(QStringLiteral("panoFov"));
    hl->addWidget(m_fovLabel, 0, Qt::AlignVCenter);

    auto *hint = new QLabel(tr("拖动转视角 · 滚轮调整视野 · 双击重置 · Esc 退出"), m_hud);
    hl->addWidget(hint, 0, Qt::AlignVCenter);

    m_hud->adjustSize();
    connect(m_globe, &PanoGlobe::viewChanged, this, [this]() { syncHud(); });
    syncHud();
}

bool PanoWindow::openImage(const QString &imagePath, double heading, double pitch, double fov,
                           float exposureEv)
{
    if (!m_globe)
        return false;

    QString error;
    if (!m_globe->load(imagePath, &error, exposureEv)) {
        // PanoGlobe::load 的所有失败分支都在改写 m_src 之前返回，当前画面保持原样。
        setProperty("panoError", error);
        return false;
    }

    m_imagePath = imagePath;
    setProperty("panoError", QString());
    m_globe->setInitialView(heading, pitch, std::fabs(fov) > 0.0 ? fov : 75.0);
    syncHud();
    // 首次（窗口尚未显示）居中到屏幕；换图时以原窗口中心为锚，避免窗口在屏幕上跳。
    syncWindowForImage(!isVisible());
    return true;
}

void PanoWindow::syncWindowForImage(bool recenter)
{
    setWindowTitle(tr("360° 全景 — %1").arg(QFileInfo(m_imagePath).fileName()));

    // 目标尺寸：优先按图片宽高比推到 1280 宽，高度夹在 520~900，再收进屏幕可用区。
    QSize target(1280, 800);
    const QSize src = m_globe ? m_globe->sourceSize() : QSize();
    if (src.isValid() && src.height() > 0) {
        const double aspect = static_cast<double>(src.width()) / src.height();
        target = QSize(1280, qRound(1280.0 / qMax(1.0, aspect)));
        target.setHeight(qBound(520, target.height(), 900));
    }

    QScreen *scr = this->screen();
    if (!scr)
        scr = QGuiApplication::primaryScreen();
    if (scr) {
        const QRect avail = scr->availableGeometry();
        target.setWidth(qMin(target.width(), qMax(320, avail.width() - 80)));
        target.setHeight(qMin(target.height(), qMax(240, avail.height() - 80)));
    }
    resize(target);

    if (!scr)
        return;
    const QRect avail = scr->availableGeometry();
    QPoint topLeft;
    if (recenter) {
        topLeft = avail.center() - QRect(QPoint(0, 0), target).center();
    } else {
        // 换图时窗口中心保持不动：用户可能已经把窗口摆到了副屏或某个角落。
        topLeft = frameGeometry().center() - QRect(QPoint(0, 0), target).center();
    }
    const int maxX = qMax(avail.left(), avail.right() - target.width() + 1);
    const int maxY = qMax(avail.top(), avail.bottom() - target.height() + 1);
    topLeft.setX(qBound(avail.left(), topLeft.x(), maxX));
    topLeft.setY(qBound(avail.top(), topLeft.y(), maxY));
    move(topLeft);
}

void PanoWindow::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), QColor(QLatin1String(kBackdrop)));
}

void PanoWindow::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    placeHud();
}

void PanoWindow::placeHud()
{
    if (!m_hud) {
        return;
    }
    m_hud->adjustSize();
    const int w = m_hud->width();
    const int h = m_hud->height();
    m_hud->setGeometry((width() - w) / 2, height() - h - 18, w, h);
    m_hud->raise();
}

void PanoWindow::syncHud()
{
    if (!m_globe || !m_fovLabel) {
        return;
    }
    // 视野按垂直角度展示：与滚轮档位一一对应，用户能看出是否已到 20°/110° 边界。
    m_fovLabel->setText(tr("视野 %1°").arg(QString::number(m_globe->fov(), 'f', 0)));
    placeHud();
}

void PanoWindow::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Escape) {
        close();
        return;
    }
    if (event->key() == Qt::Key_R) {
        m_globe->resetView();
        return;
    }
    QWidget::keyPressEvent(event);
}
