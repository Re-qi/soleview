#include "HdrPanel.h"

#include "AppIcon.h"
#include "UiStyle.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QHideEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSlider>
#include <QTimer>
#include <QVarLengthArray>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {

// 尺寸按 2026-11-29 通过稿的比例落：320 宽的卡片，内容左右 16，分段控件 32 高。
// 卡片四周留 6px 落影区（Qt::Popup 无系统阴影，阴影自己画，画在卡片外边距里）。
constexpr int kMargin = 6;
constexpr int kPanelW = 320;
constexpr int kPanelH = 204;
constexpr int kPad = 16;
constexpr int kContentW = kPanelW - 2 * kPad;

constexpr int kTitleY = 14;
constexpr int kTitleH = 18;
constexpr int kSegY = 38;
constexpr int kSegH = 32;
constexpr int kDividerY = 84;
constexpr int kExpY = 93;
constexpr int kExpH = 26;
constexpr int kResetSize = 26;
constexpr int kSliderY = 126;
constexpr int kSliderH = 22;
constexpr int kScaleY = 150;
constexpr int kScaleH = 12;
constexpr int kStatusY = 172;
constexpr int kStatusH = 16;

QFont panelFont(int px, int weight = QFont::Normal)
{
    QFont f = QApplication::font();
    f.setPixelSize(px);
    f.setWeight(QFont::Weight(weight));
    return f;
}

// 一位小数 + 正号：0.0 EV / +1.5 EV / -3.0 EV（设计稿的写法）。
QString evText(double ev)
{
    const double v = qFuzzyIsNull(ev) ? 0.0 : ev;
    return QStringLiteral("%1%2 EV")
        .arg(v > 0 ? QStringLiteral("+") : (v < 0 ? QStringLiteral("-") : QString()))
        .arg(std::abs(v), 0, 'f', 1);
}

// 系统 HDR（Windows「使用 HDR」/ ACM 高级颜色）是否真的开着。
// 只做状态陈述用：本版渲染路径没有原生 HDR 输出，检测到也仍走 SDR 预览。
// 2 秒缓存，避免面板每次重绘都打一遍 DisplayConfig。
bool systemHdrActive()
{
#ifdef DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO
    static QElapsedTimer clock;
    static bool cached = false;
    static bool valid = false;
    if (valid && clock.isValid() && clock.elapsed() < 2000) {
        return cached;
    }
    cached = false;
    UINT32 pathCount = 0;
    UINT32 modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) == ERROR_SUCCESS
        && pathCount > 0 && pathCount < 64) {
        QVarLengthArray<DISPLAYCONFIG_PATH_INFO, 8> paths(int(pathCount));
        QVarLengthArray<DISPLAYCONFIG_MODE_INFO, 8> modes(int(modeCount));
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount,
                               modes.data(), nullptr) == ERROR_SUCCESS) {
            for (UINT32 i = 0; i < pathCount; ++i) {
                DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO info{};
                info.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
                info.header.size = sizeof(info);
                info.header.adapterId = paths[i].targetInfo.adapterId;
                info.header.id = paths[i].targetInfo.id;
                if (DisplayConfigGetDeviceInfo(&info.header) != ERROR_SUCCESS) {
                    continue;
                }
                if (info.advancedColorEnabled) {
                    cached = true;
                    break;
                }
            }
        }
    }
    clock.start();
    valid = true;
    return cached;
#else
    return false;
#endif
}

} // namespace

HdrPanel::HdrPanel(QWidget *parent)
    : QWidget(parent, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint)
{
    setAttribute(Qt::WA_TranslucentBackground);
    setFixedSize(kPanelW + 2 * kMargin, kPanelH + 2 * kMargin);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setAccessibleName(tr("HDR 显示与曝光"));

    m_slider = new QSlider(Qt::Horizontal, this);
    m_slider->setRange(-6, 6);          // 半档步进：-3.0 ~ +3.0 EV
    m_slider->setSingleStep(1);
    m_slider->setPageStep(2);
    m_slider->setGeometry(kMargin + kPad, kMargin + kSliderY, kContentW, kSliderH);
    m_slider->setFocusPolicy(Qt::StrongFocus);
    m_slider->installEventFilter(this);   // 双击归零
    connect(m_slider, &QSlider::valueChanged, this, [this](int v) {
        m_ev = v / 2.0;
        update();
        emit evPicked(m_ev);
    });

    m_resetButton = new QPushButton(this);
    m_resetButton->setGeometry(kMargin + kPanelW - kPad - kResetSize, kMargin + kExpY,
                               kResetSize, kResetSize);
    m_resetButton->setCursor(Qt::PointingHandCursor);
    m_resetButton->setToolTip(tr("重置曝光（也可双击滑条）"));
    m_resetButton->setAccessibleName(tr("重置曝光"));
    connect(m_resetButton, &QPushButton::clicked, this, &HdrPanel::resetExposure);

    // 自动检测档要看「系统 HDR 状态」：面板开着时每 2 秒重判一次，改系统开关不用重开面板。
    m_stateTimer = new QTimer(this);
    m_stateTimer->setInterval(2000);
    connect(m_stateTimer, &QTimer::timeout, this, [this]() {
        if (isVisible()) {
            update();
        }
    });
    m_stateTimer->start();

    syncControlStyle();
}

void HdrPanel::setState(int mode, double ev, bool hdrImage)
{
    m_mode = qBound(0, mode, 2);
    m_ev = qBound(-3.0, ev, 3.0);
    m_hdrImage = hdrImage;
    if (m_slider) {
        const QSignalBlocker block(m_slider);
        m_slider->setValue(int(qRound(m_ev * 2.0)));
        m_slider->setEnabled(m_hdrImage);
    }
    syncControlStyle();
    update();
}

void HdrPanel::syncControlStyle()
{
    if (!m_slider || !m_resetButton) {
        return;
    }
    // 注意 UiStyle::pick 的形参顺序是 (dark, light)。
    m_slider->setStyleSheet(QStringLiteral(
        "QSlider { background: transparent; }"
        "QSlider::groove:horizontal { height: 3px; border-radius: 1px; background: %1; }"
        "QSlider::sub-page:horizontal { background: %1; border-radius: 1px; }"
        "QSlider::handle:horizontal { width: 12px; margin: -5px 0; border-radius: 6px;"
        " background: %2; }")
                                    .arg(QString::fromLatin1(UiStyle::pick("#3a3e44", "#d3d5d9")),
                                         QString::fromLatin1(UiStyle::pick("#ffffff", "#1e2024"))));
    m_resetButton->setIcon(AppIcon::icon(QStringLiteral("arrow-rotate-counterclockwise"),
                                         QColor(QString::fromLatin1(
                                             UiStyle::pick("#c9ced4", "#4a5055"))),
                                         15));
    m_resetButton->setIconSize(QSize(15, 15));
    m_resetButton->setStyleSheet(QStringLiteral(
        "QPushButton { background: %1; border: 1px solid transparent;"
        " border-radius: 6px; padding: 0; }"
        "QPushButton:hover { background: %2; border-color: %3; }"
        "QPushButton:pressed { background: %4; }"
        "QPushButton:disabled { background: transparent; }"
        "QPushButton:focus { border-color: %5; }")
                                     .arg(QString::fromLatin1(UiStyle::pick("#2b2f34", "#e9ebee")),
                                          QString::fromLatin1(UiStyle::pick("#35393f", "#e1e4e8")),
                                          QString::fromLatin1(UiStyle::pick("#43484f", "#d6d9dd")),
                                          QString::fromLatin1(UiStyle::pick("#3d4249", "#dfe2e6")),
                                          UiStyle::accent().name()));
    m_resetButton->setEnabled(m_hdrImage);
}

QRect HdrPanel::segmentRect(int index) const
{
    const int w = kContentW / 3;
    return QRect(kPad + index * w, kSegY, w, kSegH);
}

QRect HdrPanel::segmentGeometry(int index) const
{
    return segmentRect(qBound(0, index, 2)).translated(kMargin, kMargin);
}

int HdrPanel::segmentAt(const QPoint &pos) const
{
    for (int i = 0; i < 3; ++i) {
        if (segmentRect(i).contains(pos)) {
            return i;
        }
    }
    return -1;
}

QString HdrPanel::statusText() const
{
    if (!m_hdrImage) {
        return tr("当前图片不是 HDR／EXR，曝光不可用");
    }
    switch (m_mode) {
    case 1:
        return tr("已回退 SDR 预览：本版渲染路径没有原生 HDR 输出");
    case 2:
        return tr("已固定使用 SDR 预览");
    default:
        return systemHdrActive() ? tr("系统 HDR 已开启，本版仍输出 SDR 预览")
                                 : tr("未检测到 HDR 显示环境，使用 SDR 预览");
    }
}

void HdrPanel::resetExposure()
{
    if (!m_slider) {
        return;
    }
    if (m_slider->value() == 0) {
        update();
        return;
    }
    m_slider->setValue(0);   // valueChanged → evPicked(0)：与拖动同一条链路
}

void HdrPanel::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    p.translate(kMargin, kMargin);   // 之后全部用卡片内坐标

    const QRectF card(0.5, 0.5, kPanelW - 1.0, kPanelH - 1.0);
    const bool light = UiStyle::isLight();

    // 柔和投影：Popup 是无边框窗口、又关掉了系统阴影，只能自己在卡片外 6px 里画。
    p.setPen(Qt::NoPen);
    for (int i = 5; i >= 1; --i) {
        QColor shadow(0, 0, 0, (light ? 9 : 26) * (6 - i) / 10);
        p.setBrush(shadow);
        p.drawRoundedRect(card.adjusted(-i, -i + 1.5, i, i + 1.5), 10 + i, 10 + i);
    }
    p.setPen(QPen(QColor(QString::fromLatin1(UiStyle::pick("#1fffffff", "#12000000"))), 1));
    p.setBrush(QColor(QString::fromLatin1(UiStyle::pick("#1f2023", "#fafafb"))));
    p.drawRoundedRect(card, 10, 10);

    const QColor ink(QString::fromLatin1(UiStyle::pick("#e7e9ec", "#1f2226")));
    const QColor muted(QString::fromLatin1(UiStyle::pick("#9aa0a6", "#6b7075")));

    // 标题：显示模式
    p.setFont(panelFont(13, QFont::DemiBold));
    p.setPen(ink);
    p.drawText(QRect(kPad, kTitleY, kContentW, kTitleH),
               Qt::AlignLeft | Qt::AlignVCenter, tr("显示模式"));

    // 三段式分段控件：一条轨道 + 选中段中性高亮（不抢画布注意力）
    const QRectF track(kPad, kSegY, kContentW, kSegH);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(QString::fromLatin1(UiStyle::pick("#26282c", "#eceef1"))));
    p.drawRoundedRect(track, 8, 8);

    const QStringList labels{tr("自动检测"), tr("开启"), tr("关闭")};
    for (int i = 0; i < 3; ++i) {
        const QRectF seg = QRectF(segmentRect(i)).adjusted(2, 2, -2, -2);
        const bool on = (m_mode == i);
        if (on) {
            // 深色：与轨道同族的浅一档，不加描边（设计稿是中性与低对比）；
            // 浅色：白胶囊压在灰轨道上，给一圈极淡的边防止糊在一起。
            p.setPen(QPen(QColor(QString::fromLatin1(UiStyle::pick("#3c4046", "#14000000"))), 1));
            p.setBrush(QColor(QString::fromLatin1(UiStyle::pick("#3c4046", "#ffffff"))));
            p.drawRoundedRect(seg.adjusted(0.5, 0.5, -0.5, -0.5), 7, 7);
        } else if (m_hoverSegment == i) {
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(QString::fromLatin1(UiStyle::pick("#2e3237", "#e3e6ea"))));
            p.drawRoundedRect(seg, 7, 7);
        }
        p.setFont(panelFont(12, on ? QFont::DemiBold : QFont::Normal));
        p.setPen(on ? ink : muted);
        p.drawText(seg, Qt::AlignCenter, labels.at(i));
    }

    // 分隔线
    p.setPen(QPen(QColor(QString::fromLatin1(UiStyle::pick("#26ffffff", "#14000000"))), 1));
    p.drawLine(QPointF(kPad, kDividerY + 0.5), QPointF(kPanelW - kPad, kDividerY + 0.5));

    // 曝光行：标签 + 当前 EV（右对齐到重置按钮左边）
    p.setFont(panelFont(12));
    p.setPen(m_hdrImage ? ink : muted);
    p.drawText(QRect(kPad, kExpY, 60, kExpH), Qt::AlignLeft | Qt::AlignVCenter, tr("曝光"));

    const QString ev = evText(m_ev);
    QFont evFont = panelFont(13, QFont::DemiBold);
    evFont.setStyleHint(QFont::SansSerif);
    p.setFont(evFont);
    p.setPen(m_hdrImage ? ink : muted);
    p.drawText(QRect(kPad + 60, kExpY, kContentW - 60 - kResetSize - 8, kExpH),
               Qt::AlignRight | Qt::AlignVCenter, ev);

    // 滑条标尺：-3 / 0 / +3 与 0 刻度
    p.setFont(panelFont(10));
    p.setPen(muted);
    const int grooveL = kPad + 6;
    const int grooveR = kPanelW - kPad - 6;
    p.drawText(QRect(grooveL, kScaleY, 40, kScaleH), Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("-3"));
    p.drawText(QRect(grooveR - 40, kScaleY, 40, kScaleH), Qt::AlignRight | Qt::AlignVCenter,
               QStringLiteral("+3"));
    const int centerX = (grooveL + grooveR) / 2;
    p.drawText(QRect(centerX - 20, kScaleY, 40, kScaleH), Qt::AlignCenter, QStringLiteral("0"));
    p.setPen(QPen(QColor(QString::fromLatin1(UiStyle::pick("#6b7075", "#9aa0a6"))), 1));
    p.drawLine(QPointF(centerX, kScaleY - 3.5), QPointF(centerX, kScaleY - 0.5));

    // 实际输出状态：一行次要文字
    p.setFont(panelFont(10));
    p.setPen(muted);
    const QFontMetrics fm(p.font());
    p.drawText(QRect(kPad, kStatusY, kContentW, kStatusH), Qt::AlignLeft | Qt::AlignVCenter,
               fm.elidedText(statusText(), Qt::ElideRight, kContentW));

}

void HdrPanel::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        const int seg = segmentAt(event->pos());
        if (seg >= 0 && seg != m_mode) {
            m_mode = seg;
            update();
            emit modePicked(m_mode);
        }
    }
    QWidget::mousePressEvent(event);
}

void HdrPanel::mouseMoveEvent(QMouseEvent *event)
{
    const int seg = segmentAt(event->pos());
    if (seg != m_hoverSegment) {
        m_hoverSegment = seg;
        update();
    }
    QWidget::mouseMoveEvent(event);
}

void HdrPanel::leaveEvent(QEvent *event)
{
    if (m_hoverSegment != -1) {
        m_hoverSegment = -1;
        update();
    }
    QWidget::leaveEvent(event);
}

bool HdrPanel::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_slider && event->type() == QEvent::MouseButtonDblClick) {
        resetExposure();
        return true;   // 吃掉双击，别让 QSlider 再跳一次位置
    }
    return QWidget::eventFilter(watched, event);
}

void HdrPanel::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Escape) {
        hide();
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void HdrPanel::hideEvent(QHideEvent *event)
{
    QWidget::hideEvent(event);
    // Qt::Popup 收起后焦点留在这个已隐藏的窗口上，键盘就会「打空」；
    // 统一在这里发 closed()，由宿主把焦点交回画布（总览等既有浮层同款做法）。
    emit closed();
}
