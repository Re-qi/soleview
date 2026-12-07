#include "LivePhotoChip.h"

#include "UiStyle.h"

#include <QFontMetrics>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

namespace {

constexpr int kHeight = 30;
constexpr int kPadX = 14;
constexpr int kIcon = 9;       // 播放三角的边长（像素）
constexpr int kIconGap = 7;
const char *kLabel = "实况播放";

} // namespace

LivePhotoChip::LivePhotoChip(QWidget *parent)
    : QWidget(parent)
{
    // 不抢焦点：画布保持键盘焦点，←/→、+/-、Tab 等快捷键不受影响。
    setFocusPolicy(Qt::NoFocus);
    setCursor(Qt::PointingHandCursor);
    setAttribute(Qt::WA_Hover, true);
    setToolTip(tr("播放这张实况照片的动态片段，并可逐帧选存（可选组件）"));
    setAccessibleName(tr("实况播放"));
    hide();
}

QSize LivePhotoChip::sizeHint() const
{
    QFont f = font();
    f.setPixelSize(12);
    f.setWeight(QFont::DemiBold);
    const QFontMetrics fm(f);
    const int textW = fm.horizontalAdvance(QString::fromUtf8(kLabel));
    return QSize(kPadX * 2 + kIcon + kIconGap + textW, kHeight);
}

void LivePhotoChip::setActive(bool active)
{
    if (m_active == active) {
        return;
    }
    m_active = active;
    if (active) {
        setFixedSize(sizeHint());
        show();
        raise();
    } else {
        m_hover = false;
        m_pressed = false;
        hide();
    }
}

void LivePhotoChip::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const qreal r = height() / 2.0;
    const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);

    // 与底岛同一族表面色：常态 0.9 黑、悬停提亮、按下回落，不发光不加阴影。
    QColor bg(QLatin1String(UiStyle::Panel));
    bg.setAlpha(m_pressed ? 240 : (m_hover ? 235 : 216));
    p.setBrush(bg);
    p.setPen(QPen(QColor(255, 255, 255, m_hover ? 60 : 40), 1));
    p.drawRoundedRect(box, r, r);

    QColor ink(QLatin1String(m_pressed ? UiStyle::Body : UiStyle::Text));
    // 播放三角：左侧 9px，视觉上与「实况播放」区分于「360° 查看」。
    const qreal iconH = kIcon;
    const QRectF tri(kPadX - 1, (height() - iconH) / 2.0, iconH - 1.0, iconH);
    QPainterPath path;
    path.moveTo(tri.left(), tri.top());
    path.lineTo(tri.right(), tri.center().y());
    path.lineTo(tri.left(), tri.bottom());
    path.closeSubpath();
    p.setBrush(ink);
    p.setPen(Qt::NoPen);
    p.drawPath(path);

    QFont f = font();
    f.setPixelSize(12);
    f.setWeight(QFont::DemiBold);
    p.setFont(f);
    p.setPen(ink);
    const QRect textRect = rect().adjusted(kPadX + kIcon + kIconGap - 2, 0, -kPadX, 0);
    p.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, QString::fromUtf8(kLabel));
}

void LivePhotoChip::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }
    m_pressed = true;
    update();
    event->accept();
}

void LivePhotoChip::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton) {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    const bool wasPressed = m_pressed;
    m_pressed = false;
    update();
    // 按下后移出再松开按取消处理，与胶囊/按钮的口径一致。
    if (wasPressed && rect().contains(event->position().toPoint())) {
        emit clicked();
    }
    event->accept();
}

void LivePhotoChip::enterEvent(QEnterEvent *event)
{
    m_hover = true;
    update();
    QWidget::enterEvent(event);
}

void LivePhotoChip::leaveEvent(QEvent *event)
{
    m_hover = false;
    m_pressed = false;
    update();
    QWidget::leaveEvent(event);
}
