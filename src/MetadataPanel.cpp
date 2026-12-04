#include "MetadataPanel.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QColorSpace>
#include <QDesktopServices>
#include <QEvent>
#include <QGraphicsEffect>
#include <QFileInfo>
#include <QFile>
#include <QTextStream>
#include <QFontMetrics>
#include <QFrame>
#include <QFutureWatcher>
#include <QtConcurrent/QtConcurrentRun>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPushButton>
#include <QResizeEvent>
#include <QStyle>
#include <QStyleOption>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QVariantAnimation>
#include <QtMath>

#include <functional>

#include "AppIcon.h"
#include "NetworkIo.h"
#include "PathNormalize.h"
#include "ExifParser.h"
#include "HudShell.h"
#include "UiStyle.h"

using namespace UiStyle;   // 令牌直取：UiStyle::hud::xxx 以 hud::xxx 书写

namespace {
// 信息｜性能分段控件在面板内的占位（28px 控件 + 6px 与内容间距）。
constexpr int kSegRowH = 28;
constexpr int kSegGap = 6;
}

// ---------------------------------------------------------------------------
// EXIF 标签显示名翻译（多语言派单 2026-11-15）。
// ExifParser 产出的 tags 以中文标签为键，MetadataPanel 分组查找也按中文键匹配
// ——键是数据面标识，保持中文不译；下面仅在「显示」时经 translate 查译文，
// 无译文的键原样返回。NOOP 表只为 lupdate/提取器提供提取点，运行时不查它。
// ---------------------------------------------------------------------------
QString exifDisplayLabel(const QString &key)
{
    return QCoreApplication::translate("MetadataPanel", key.toUtf8().constData());
}

const struct { const char *key; } kExifLabelSources[] = {
    { QT_TRANSLATE_NOOP("MetadataPanel", "相机制造商") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "相机型号") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "镜头") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "软件") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "作者") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "版权") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "拍摄时间") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "ISO") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "曝光时间") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "光圈") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "焦距") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "曝光补偿") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "GPS 纬度") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "GPS 经度") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "宽度") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "高度") },
};

// 性能页里按数组下标取的动态标签：运行期用 translate()，这里给 lupdate
// 提供提取点（tr() 只识别字面量，变量传入会漏译）。
const struct { const char *key; } kPerfLabelSources[] = {
    { QT_TRANSLATE_NOOP("MetadataPanel", "信息") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "性能") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "性能检测") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "清理缓存") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "重新测速") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "概览") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "总耗时") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "加载路径") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "缓存状态") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "链路耗时") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "信息探测") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "首帧预览") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "图像解码") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "色彩转换") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "渲染上屏") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "资源占用") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "像素缓冲") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "加载峰值") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "进程占用") },
    { QT_TRANSLATE_NOOP("MetadataPanel", "CPU 占用") },
};

// 背板（HudBackdrop）/ 投影特效（HudEffect）/ 28×28 标题栏按钮（HudToolButton）
// 与开合动效在 HudShell.h/.cpp：信息浮层与图层浮层共用同一套外壳标准
//（派单 2026-11-14「浮层标准统一」）。

// ---------------------------------------------------------------------------
// 可换行值标签：值列不省略，长文件名/长 GPS 允许 WrapAnywhere 折成多行读全；
// Tooltip 保留全文。宽度由网格按浮层宽分配，不产生横向滚动。
// ---------------------------------------------------------------------------
class WrappingLabel : public QLabel
{
public:
    explicit WrappingLabel(QWidget *parent = nullptr) : QLabel(parent)
    {
        setWordWrap(true);
        // 水平 Ignored：列宽交给 QGridLayout 按浮层宽分配；高度按折行后的
        // heightForWidth 走，避免「占两行的值被压成一行」。
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    }

    void setFullText(const QString &text)
    {
        // QLabel 的 wordWrap 只在词边界断行，连续长词（超长文件名 aaaa…、无空格
        // URL）会一行到底溢出被裁。在每个字符间插零宽空格（宽度为 0，不改变
        // 显示与度量），折行即等价 WrapAnywhere：过长就回车切断，下一行继续。
        QString display;
        display.reserve(text.size() * 2);
        for (int i = 0; i < text.size(); ++i) {
            if (i > 0) {
                display += QChar(0x200B);
            }
            display += text[i];
        }
        QLabel::setText(display);
        setToolTip(text);
    }

    // 高度收紧到设计行框 18：单行 12px 雅黑 fm.height≈16，+2 刚好 18（旧版 +4
    // 是给下划线留的，下划线已随地图链接移出值标签）。未布局时 width()==0：
    // heightForWidth(0) 会把每个字符都当成一行（实测 23 行键值撑出 3060px），
    // 所以 0 宽按浮层上限宽估，真实换行交给布局的 hfw。
    QSize sizeHint() const override
    {
        QSize hint = QLabel::sizeHint();
        const int w = width() > 0 ? width() : 300;
        hint.setHeight(qMax(fontMetrics().height() + 2, heightForWidth(w) + 2));
        return hint;
    }

    QSize minimumSizeHint() const override { return QSize(0, sizeHint().height()); }

    int naturalHeight(int w) const { return heightForWidth(qMax(1, w)) + 2; }

private:
    QString m_full;
};

// ---------------------------------------------------------------------------
// 直方图：深色井底 + 中性灰柱 + 0–255 刻度（设计定稿：不改灰度直方图语义，
// 只换中性配色；10px 刻度 #BDBDBD，图表内圆角 6）。
// ---------------------------------------------------------------------------
class HistogramView : public QWidget
{
public:
    explicit HistogramView(QWidget *parent = nullptr) : QWidget(parent)
    {
        setFixedHeight(90);
    }

    void setBins(const int *bins)
    {
        for (int i = 0; i < 256; ++i) {
            m_bins[i] = bins[i];
        }
        update();
    }

    void clearBins()
    {
        for (int i = 0; i < 256; ++i) {
            m_bins[i] = 0;
        }
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        QPainterPath plate;
        plate.addRoundedRect(box, 6, 6);
        painter.fillPath(plate, hud::chartPlate());
        painter.setPen(QPen(hud::chartLine(), 1));
        painter.drawPath(plate);

        const int padX = 9;
        const int padTop = 9;
        const int labelH = 13;
        QRectF bars(box.left() + padX, box.top() + padTop,
                    box.width() - padX * 2, box.height() - padTop - labelH - 5);

        QFont small = font();
        small.setPixelSize(10);
        painter.setFont(small);
        painter.setPen(hud::tickText());
        const QRectF labelRow(box.left() + padX, bars.bottom() + 2,
                              box.width() - padX * 2, labelH);
        painter.drawText(labelRow, Qt::AlignLeft | Qt::AlignTop, QStringLiteral("0"));
        painter.drawText(labelRow, Qt::AlignRight | Qt::AlignTop, QStringLiteral("255"));

        if (bars.height() <= 0) {
            return;
        }
        // 256 个 bin 在这个宽度下会糊成一片，合并成 64 根（一根根分开的柱体）
        constexpr int kGroups = 64;
        int sums[kGroups] = {};
        int peak = 1;
        for (int g = 0; g < kGroups; ++g) {
            int sum = 0;
            for (int i = 0; i < 4; ++i) {
                sum += m_bins[g * 4 + i];
            }
            sums[g] = sum;
            peak = qMax(peak, sum);
        }

        painter.setRenderHint(QPainter::Antialiasing, false);
        painter.setPen(Qt::NoPen);
        painter.setBrush(hud::chartBar());
        const qreal slot = bars.width() / kGroups;
        for (int g = 0; g < kGroups; ++g) {
            if (sums[g] <= 0) {
                continue;
            }
            const qreal h = bars.height() * sums[g] / peak;
            if (h < 1.0) {
                continue;  // 不足 1px 的低柱画出来只会变成一串虚线点
            }
            painter.drawRect(QRectF(bars.left() + g * slot, bars.bottom() - h,
                                    qMax<qreal>(1.0, slot - 1.0), h));
        }
    }

private:
    int m_bins[256] = {};
};

// 信息 / 性能两段式分段控件：与 HdrPanel 同一轨道与中性高亮做法，
// 只是段数 2。命中区按 segmentRect() 暴露给冒烟探针，不靠硬编码坐标。
class PageSegments : public QWidget
{
public:
    explicit PageSegments(QWidget *parent = nullptr) : QWidget(parent)
    {
        setFixedHeight(28);
        setMouseTracking(true);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
    }

    std::function<void(int)> onPicked;
    void setCurrent(int index)
    {
        if (m_current != index) {
            m_current = index;
            update();
        }
    }
    QRect segmentRect(int index) const
    {
        const int w = width() / 2;
        return QRect(qBound(0, index, 1) * w, 0, w, height());
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF track(0.5, 0.5, width() - 1.0, height() - 1.0);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(QString::fromLatin1(UiStyle::hud::segTrack())));
        p.drawRoundedRect(track, 8, 8);

        const QStringList labels{ QCoreApplication::translate("MetadataPanel", "信息"),
                                  QCoreApplication::translate("MetadataPanel", "性能") };
        for (int i = 0; i < 2; ++i) {
            const QRectF seg = QRectF(segmentRect(i)).adjusted(2, 2, -2, -2);
            const bool on = (m_current == i);
            if (on) {
                p.setPen(QPen(QColor(QString::fromLatin1(UiStyle::hud::segOnEdge())), 1));
                p.setBrush(QColor(QString::fromLatin1(UiStyle::hud::segOn())));
                p.drawRoundedRect(seg.adjusted(0.5, 0.5, -0.5, -0.5), 7, 7);
            } else if (m_hover == i) {
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(QString::fromLatin1(UiStyle::hud::segHover())));
                p.drawRoundedRect(seg, 7, 7);
            }
            QFont f = UiStyle::font(12);
            f.setWeight(on ? QFont::DemiBold : QFont::Normal);
            p.setFont(f);
            p.setPen(on ? UiStyle::hud::valText() : UiStyle::hud::keyText());
            p.drawText(seg, Qt::AlignCenter, labels.at(i));
        }
        if (hasFocus() && property("kbFocus").toBool()) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(UiStyle::hud::focusRing(), 2));
            p.drawRoundedRect(track.adjusted(-1, -1, 1, 1), 9, 9);
        }
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && onPicked) {
            onPicked(segmentRect(0).contains(event->pos()) ? 0 : 1);
        }
        QWidget::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        const int hover = segmentRect(0).contains(event->pos()) ? 0 : 1;
        if (hover != m_hover) {
            m_hover = hover;
            update();
        }
        QWidget::mouseMoveEvent(event);
    }

    void leaveEvent(QEvent *event) override
    {
        if (m_hover != -1) {
            m_hover = -1;
            update();
        }
        QWidget::leaveEvent(event);
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        int next = m_current;
        if (event->key() == Qt::Key_Left) {
            next = 0;
        } else if (event->key() == Qt::Key_Right) {
            next = 1;
        } else {
            QWidget::keyPressEvent(event);
            return;
        }
        if (next != m_current && onPicked) {
            onPicked(next);
        }
        event->accept();
    }

private:
    int m_current = 0;
    int m_hover = -1;
};

// 彩色分段耗时条：只画实测段（信息探测 / 图像解码 / 色彩转换 / 渲染上屏），
// 总耗时里未被四段覆盖的排队/调度时间用中性「等待」补齐，不伪装成任何一段。
class PerfBar : public QWidget
{
public:
    explicit PerfBar(QWidget *parent = nullptr) : QWidget(parent) { setFixedHeight(10); }

    void setValues(double infoMs, double decodeMs, double colorMs, double renderMs,
                   double waitMs)
    {
        m_values = { infoMs, decodeMs, colorMs, renderMs, waitMs };
        update();
    }
    void clearValues() { m_values = {}; update(); }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF box(0.5, 0.5, width() - 1.0, height() - 1.0);
        QPainterPath clip;
        clip.addRoundedRect(box, 5, 5);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(QString::fromLatin1(UiStyle::hud::segTrack())));
        p.drawPath(clip);

        double total = 0.0;
        for (double v : m_values) {
            if (v > 0.0) {
                total += v;
            }
        }
        if (total <= 0.0) {
            return;
        }
        p.setClipPath(clip);
        const QColor colors[5] = { UiStyle::hud::perfInfo(), UiStyle::hud::perfDecode(),
                                   UiStyle::hud::perfColor(), UiStyle::hud::perfRender(),
                                   UiStyle::hud::perfWait() };
        qreal x = box.left();
        for (int i = 0; i < 5; ++i) {
            const double v = qMax(0.0, m_values[i]);
            if (v <= 0.0) {
                continue;
            }
            const qreal w = box.width() * v / total;
            p.fillRect(QRectF(x, box.top(), w, box.height()), colors[i]);
            x += w;
        }
    }

private:
    QList<double> m_values;
};

// 性能检测开关：沿用设置页的 40×22 轨道 / 16 滑块几何，颜色换 HUD 的
// 中性表面 + 项目唯一交互蓝，避免在深色信息浮层里出现设置页的绿色开关。
class HudSwitch : public QCheckBox
{
public:
    explicit HudSwitch(QWidget *parent = nullptr) : QCheckBox(parent)
    {
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
    }
    QSize sizeHint() const override { return QSize(48, 30); }
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF track((width() - 40) / 2.0, (height() - 22) / 2.0, 40, 22);
        const bool on = isChecked();
        p.setPen(Qt::NoPen);
        p.setBrush(on ? UiStyle::interactive()
                      : QColor(QString::fromLatin1(UiStyle::hud::switchOffTrack())));
        p.drawRoundedRect(track, 11, 11);
        const qreal knobX = on ? track.right() - 3 - 16 : track.left() + 3;
        p.setBrush(UiStyle::color(UiStyle::isLight() ? "#ffffff" : "#f8f8f8"));
        p.drawEllipse(QRectF(knobX, track.top() + 3, 16, 16));
        if (hasFocus() && property("kbFocus").toBool()) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(UiStyle::hud::focusRing(), 2));
            p.drawRoundedRect(track.adjusted(-4, -4, 4, 4), 15, 15);
        }
    }

    bool hitButton(const QPoint &) const override { return true; }
};

QString formatPerfMs(double ms)
{
    if (ms < 0.0) {
        return QStringLiteral("—");
    }
    return QStringLiteral("%1 ms").arg(QString::number(ms, 'f', 1));
}

QString formatPerfBytes(qint64 bytes)
{
    if (bytes < 0) {
        return QStringLiteral("—");
    }
    if (bytes >= 1024LL * 1024 * 1024) {
        return QStringLiteral("%1 GB").arg(QString::number(bytes / 1073741824.0, 'f', 2));
    }
    if (bytes >= 1024 * 1024) {
        return QStringLiteral("%1 MB").arg(QString::number(bytes / 1048576.0, 'f', 1));
    }
    if (bytes >= 1024) {
        return QStringLiteral("%1 KB").arg(QString::number(bytes / 1024.0, 'f', 0));
    }
    return QStringLiteral("%1 B").arg(bytes);
}


QString formatDms(double deg, QChar positive, QChar negative)
{
    const QChar hem = deg >= 0 ? positive : negative;
    qreal a = qAbs(deg);
    const int d = int(a);
    a = (a - d) * 60.0;
    const int m = int(a);
    const qreal s = (a - m) * 60.0;
    return QStringLiteral("%1 %2°%3'%4\"")
        .arg(hem).arg(d).arg(m).arg(s, 0, 'f', 2);
}

// ---------------------------------------------------------------------------

MetadataPanel::MetadataPanel(QWidget *parent) : QWidget(parent)
{
}

void MetadataPanel::buildUi()
{
    setObjectName(QStringLiteral("infoPanel"));
    // 背板（材质/圆角/边界）由 HudBackdrop 自绘，本体透明，QSS 只管文字与按钮。
    setStyleSheet(UiStyle::hudQss());

    m_backdrop = new HudBackdrop(this);
    m_backdrop->setSource(m_backdropSource);
    m_backdrop->setGeometry(rect());
    m_backdrop->lower();

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    m_body = new QWidget(this);
    m_bodyLayout = new QVBoxLayout(m_body);
    m_bodyLayout->setContentsMargins(hud::PadH, hud::PadTop, hud::PadH, hud::PadBottom);
    m_bodyLayout->setSpacing(0);
    root->addWidget(m_body);

    // —— 标题栏（30px）：「图片信息」左，复制/关闭 28×28 右 ——
    auto *titleRow = new QWidget(m_body);
    titleRow->setFixedHeight(hud::TitleH);
    auto *titleLayout = new QHBoxLayout(titleRow);
    titleLayout->setContentsMargins(0, 0, 0, 0);
    titleLayout->setSpacing(2);
    auto *title = new QLabel(tr("图片信息"), titleRow);
    title->setObjectName(QStringLiteral("infoTitle"));
    QFont titleFont = UiStyle::font(14);
    titleFont.setWeight(QFont::DemiBold);
    title->setFont(titleFont);
    // 标题前 Info 图标（Fluent；2026-11-19 定稿：图片信息面板用 Info）。
    auto *titleIcon = new QLabel(titleRow);
    titleIcon->setPixmap(AppIcon::pixmap(QStringLiteral("info"), 16, hud::valText(),
                                         AppIcon::Style::Regular, 2.0));
    titleIcon->setFixedSize(20, 16);
    titleIcon->setAlignment(Qt::AlignCenter);
    titleLayout->addWidget(titleIcon);
    titleLayout->addWidget(title);
    titleLayout->addStretch(1);

    m_copyBtn = new HudToolButton(HudToolButton::Copy, tr("复制参数"), titleRow);
    connect(m_copyBtn, &QPushButton::clicked, this, [this]() {
        QApplication::clipboard()->setText(m_copyLines.join(QLatin1Char('\n')));
        emit copied();
    });
    titleLayout->addWidget(m_copyBtn);
    auto *closeBtn = new HudToolButton(HudToolButton::Close, tr("关闭 (Tab)"), titleRow);
    connect(closeBtn, &QPushButton::clicked, this, [this]() { dismiss(); });
    titleLayout->addWidget(closeBtn);
    m_bodyLayout->addWidget(titleRow);

    // —— 信息｜性能 两段式分段控件（Issue #67）——
    // 独立一行放在标题栏下：标题两侧已有 28×28 热区，再塞分段会挤压命中和可读性。
    m_segments = new PageSegments(m_body);
    m_segments->onPicked = [this](int index) { setPage(index); };
    m_segments->installEventFilter(this);
    m_bodyLayout->addWidget(m_segments);
    m_bodyLayout->addSpacing(6);

    rebuildGrid();

    // GPS 入口：中性文字链接（无强调蓝），放进 grid 的 GPS 组内（见 showImage）
    m_mapBtn = new QPushButton(tr("在地图中查看"), m_body);
    m_mapBtn->setObjectName(QStringLiteral("mapLink"));
    m_mapBtn->setCursor(Qt::PointingHandCursor);
    m_mapBtn->setFlat(true);
    m_mapBtn->setFocusPolicy(Qt::NoFocus);
    QFont mapFont = UiStyle::font(12);
    mapFont.setUnderline(true);
    m_mapBtn->setFont(mapFont);
    m_mapBtn->setFixedHeight(hud::RowH + 2);   // 行框 20：按钮 min hint 不超过所在行
    connect(m_mapBtn, &QPushButton::clicked, this, [this]() {
        if (!m_mapUrl.isEmpty()) {
            QDesktopServices::openUrl(QUrl(m_mapUrl));
        }
    });
    m_mapBtn->hide();

    // —— 直方图分隔（上下各 4px 留白 + 1px 细分隔）——
    auto *sepHolder = new QWidget(m_body);
    m_histSepHolder = sepHolder;
    auto *sepLayout = new QVBoxLayout(sepHolder);
    sepLayout->setContentsMargins(0, 4, 0, 4);
    sepLayout->setSpacing(0);
    m_histSep = new QFrame(sepHolder);
    m_histSep->setObjectName(QStringLiteral("hudSep"));
    m_histSep->setFrameShape(QFrame::NoFrame);
    m_histSep->setFixedHeight(1);
    sepLayout->addWidget(m_histSep);
    m_bodyLayout->addWidget(sepHolder);

    // —— 底部可折叠直方图（默认展开，折叠态跨切图保持）——
    m_histToggle = new QPushButton(m_body);
    m_histToggle->setObjectName(QStringLiteral("histToggle"));
    m_histToggle->setCursor(Qt::PointingHandCursor);
    m_histToggle->setFlat(true);
    m_histToggle->setFocusPolicy(Qt::NoFocus);
    QFont histFont = UiStyle::font(12);
    histFont.setWeight(QFont::DemiBold);
    m_histToggle->setFont(histFont);
    // 直方图入口用 Data Histogram（2026-11-19 定稿）；▾/▸ 保留为折叠状态提示。
    m_histToggle->setIcon(QIcon(AppIcon::icon(QStringLiteral("data-histogram"), hud::valText(), 16)));
    m_histToggle->setIconSize(QSize(16, 16));
    m_histToggle->setText(tr("▾ 直方图"));
    connect(m_histToggle, &QPushButton::clicked, this, [this]() {
        m_histExpanded = !m_histExpanded;
        m_histBody->setVisible(m_histExpanded && m_page == 0);
        m_histToggle->setText(m_histExpanded ? tr("▾ 直方图") : tr("▸ 直方图"));
        // 折叠/展开改了内容高度：确定性重算总高（面板固定高随之变化），
        // MainWindow 收到 heightChanged 后重排浮层几何。
        updateHeights();
        emit heightChanged();
    });
    m_bodyLayout->addWidget(m_histToggle, 0, Qt::AlignLeft);

    m_histBody = new QWidget(m_body);
    auto *histLayout = new QVBoxLayout(m_histBody);
    histLayout->setContentsMargins(0, 4, 0, 0);
    m_histogram = new HistogramView(m_histBody);
    histLayout->addWidget(m_histogram);
    m_histBody->show();
    m_bodyLayout->addWidget(m_histBody);

    // 性能页：默认隐藏，内容全部只在切到「性能」时显示（信息页布局零改动）。
    buildPerfPage();
    m_perfPage->hide();

    // 不加 addStretch：面板高度=内容自然高，多余的 stretch 只会在「面板被外部
    // 几何拉高」时把内容推开，形成无意义的空白。

    // 常驻特效：静息只画缓存投影，开/关动效共用 progress（构造即装，阴影常在）
    m_effect = new HudEffect(this);
    setGraphicsEffect(m_effect);

    // 键盘焦点环属性跟随（鼠标点击不产生 Tab 原因焦点，不会残留蓝框）
    m_copyBtn->installEventFilter(this);
    closeBtn->installEventFilter(this);
    m_mapBtn->installEventFilter(this);
    m_histToggle->installEventFilter(this);
}

void MetadataPanel::buildPerfPage()
{
    m_perfPage = new QWidget(m_body);
    auto *root = new QVBoxLayout(m_perfPage);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto styleLabel = [](QLabel *label, int px, bool strong, const char *role, int height) {
        QFont f = UiStyle::font(px);
        if (strong) {
            f.setWeight(QFont::DemiBold);
        }
        label->setFont(f);
        label->setObjectName(QString::fromLatin1(role));   // 颜色由 hudQss 按主题出
        if (height > 0) {
            label->setFixedHeight(height);
        }
    };
    auto makeLabel = [this, &styleLabel](const QString &text, int px, bool strong,
                                         const char *role, int height = 0) {
        auto *label = new QLabel(text, m_perfPage);
        styleLabel(label, px, strong, role, height);
        return label;
    };

    // 性能检测开关（默认开）：只控制时间戳采样，不做任何解码/转换工作。
    auto *switchRow = new QWidget(m_perfPage);
    switchRow->setFixedHeight(30);
    auto *switchLayout = new QHBoxLayout(switchRow);
    switchLayout->setContentsMargins(0, 0, 0, 0);
    switchLayout->setSpacing(0);
    switchLayout->addWidget(makeLabel(tr("性能检测"), 12, false, "perfVal"));
    switchLayout->addStretch(1);
    m_perfSwitch = new HudSwitch(switchRow);
    m_perfSwitch->setChecked(m_perfOn);
    m_perfSwitch->setAccessibleName(tr("性能检测"));
    switchLayout->addWidget(m_perfSwitch);
    connect(m_perfSwitch, &QCheckBox::toggled, this, [this](bool on) {
        m_perfOn = on;
        renderPerformance();
        emit perfSamplingChanged(on);
    });
    root->addWidget(switchRow);

    // 两个真实动作：清理主帧缓存 / 绕过缓存重新测速。
    auto *actionRow = new QWidget(m_perfPage);
    actionRow->setFixedHeight(32);
    auto *actionLayout = new QHBoxLayout(actionRow);
    actionLayout->setContentsMargins(0, 2, 0, 4);
    actionLayout->setSpacing(8);
    m_perfClearBtn = new QPushButton(tr("清理缓存"), actionRow);
    m_perfClearBtn->setFixedHeight(26);
    m_perfClearBtn->setCursor(Qt::PointingHandCursor);
    m_perfClearBtn->setToolTip(tr("清空主帧缓存（当前画面保留，可重新解码恢复）"));
    m_perfRetestBtn = new QPushButton(tr("重新测速"), actionRow);
    m_perfRetestBtn->setFixedHeight(26);
    m_perfRetestBtn->setCursor(Qt::PointingHandCursor);
    m_perfRetestBtn->setToolTip(tr("绕过缓存重新解码本图并刷新耗时明细"));
    actionLayout->addWidget(m_perfClearBtn);
    actionLayout->addStretch(1);
    actionLayout->addWidget(m_perfRetestBtn);
    connect(m_perfClearBtn, &QPushButton::clicked, this, &MetadataPanel::clearCacheRequested);
    connect(m_perfRetestBtn, &QPushButton::clicked, this, &MetadataPanel::retestRequested);
    root->addWidget(actionRow);

    // 分段耗时条 + 四项图例（实测段之外用中性「等待」补齐总耗时）。
    m_perfBar = new PerfBar(m_perfPage);
    root->addWidget(m_perfBar);
    root->addSpacing(4);
    // 图例 2×2：长语种（en/de/ru）单行会截断，两列固定比按语言缩字号更稳。
    auto *legend = new QWidget(m_perfPage);
    legend->setFixedHeight(36);
    auto *legendLayout = new QGridLayout(legend);
    legendLayout->setContentsMargins(0, 0, 0, 0);
    legendLayout->setHorizontalSpacing(10);
    legendLayout->setVerticalSpacing(0);
    legendLayout->setColumnStretch(0, 1);
    legendLayout->setColumnStretch(1, 1);
    const struct { const char *text; QColor color; } legendItems[] = {
        { "信息探测", UiStyle::hud::perfInfo() },
        { "图像解码", UiStyle::hud::perfDecode() },
        { "色彩转换", UiStyle::hud::perfColor() },
        { "渲染上屏", UiStyle::hud::perfRender() },
    };
    for (int i = 0; i < 4; ++i) {
        auto *cell = new QWidget(legend);
        auto *cellLayout = new QHBoxLayout(cell);
        cellLayout->setContentsMargins(0, 0, 0, 0);
        cellLayout->setSpacing(5);
        auto *dot = new QLabel(cell);
        dot->setFixedSize(6, 6);
        m_perfDots.append(dot);
        cellLayout->addWidget(dot);
        cellLayout->addWidget(makeLabel(
            QCoreApplication::translate("MetadataPanel", legendItems[i].text), 10, false,
            "perfLegend"));
        cellLayout->addStretch(1);
        legendLayout->addWidget(cell, i / 2, i % 2);
    }
    root->addWidget(legend);

    auto addSection = [this, root, &makeLabel](const QString &title) {
        root->addSpacing(8);
        auto *label = makeLabel(title, 12, true, "perfSection", 18);
        root->addWidget(label);
    };
    auto addGrid = [this, root]() {
        auto *grid = new QGridLayout();
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(UiStyle::hud::KeyValGap);
        grid->setVerticalSpacing(UiStyle::hud::RowGap);
        grid->setColumnMinimumWidth(0, UiStyle::hud::KeyCol);
        grid->setColumnStretch(1, 1);
        auto *holder = new QWidget(m_perfPage);
        holder->setLayout(grid);
        root->addWidget(holder);
        return grid;
    };
    auto addRow = [this, &makeLabel](QGridLayout *grid, int row,
                                     const QString &key) -> QLabel * {
        auto *keyLabel = makeLabel(key, 12, false, "perfKey", UiStyle::hud::RowH);
        auto *valueLabel = makeLabel(QStringLiteral("—"), 12, false, "perfVal",
                                     UiStyle::hud::RowH);
        grid->addWidget(keyLabel, row, 0, Qt::AlignLeft | Qt::AlignVCenter);
        grid->addWidget(valueLabel, row, 1, Qt::AlignLeft | Qt::AlignVCenter);
        return valueLabel;
    };

    addSection(tr("概览"));
    QGridLayout *overview = addGrid();
    m_perfTotalVal = addRow(overview, 0, tr("总耗时"));
    m_perfRouteVal = addRow(overview, 1, tr("加载路径"));
    m_perfCacheVal = addRow(overview, 2, tr("缓存状态"));

    addSection(tr("链路耗时"));
    QGridLayout *chain = addGrid();
    const char *chainKeys[] = { "信息探测", "首帧预览", "图像解码", "色彩转换", "渲染上屏" };
    for (int i = 0; i < 5; ++i) {
        m_perfLinkVal[i] = addRow(chain, i,
                                  QCoreApplication::translate("MetadataPanel", chainKeys[i]));
    }

    addSection(tr("资源占用"));
    QGridLayout *resource = addGrid();
    const char *resKeys[] = { "像素缓冲", "加载峰值", "进程占用", "CPU 占用" };
    for (int i = 0; i < 4; ++i) {
        m_perfResVal[i] = addRow(resource, i,
                                 QCoreApplication::translate("MetadataPanel", resKeys[i]));
    }

    root->addSpacing(6);
    m_perfStatus = new QLabel(m_perfPage);
    m_perfStatus->setWordWrap(true);
    m_perfStatus->setFont(UiStyle::font(10));
    m_perfStatus->setObjectName(QStringLiteral("perfStatus"));
    m_perfStatus->setMinimumHeight(28);
    root->addWidget(m_perfStatus);

    m_bodyLayout->addWidget(m_perfPage);
    applyPerfTheme();
    renderPerformance();
}

void MetadataPanel::applyPerfTheme()
{
    if (!m_perfClearBtn || !m_perfRetestBtn) {
        return;
    }
    // 按钮与图例点随主题重着色；正文/键名/状态行走 hudQss 的对象名选择器。
    const QString buttonQss =
        QStringLiteral("QPushButton { background: transparent; color: %1; border: 1px solid %2;"
                       " border-radius: 6px; padding: 0 10px; min-height: 24px; font-size: 12px; }"
                       "QPushButton:hover { background: %3; }"
                       "QPushButton:pressed { background: %4; }"
                       "QPushButton:disabled { color: %5; border-color: %2; }")
            .arg(UiStyle::hud::valText().name(),
                 QString::fromLatin1(UiStyle::hud::segOnEdge()),
                 UiStyle::feedback::hover().name(), UiStyle::feedback::press().name(),
                 UiStyle::hud::keyText().name());
    m_perfClearBtn->setStyleSheet(buttonQss);
    m_perfRetestBtn->setStyleSheet(buttonQss);

    const QColor dots[4] = { UiStyle::hud::perfInfo(), UiStyle::hud::perfDecode(),
                             UiStyle::hud::perfColor(), UiStyle::hud::perfRender() };
    for (int i = 0; i < m_perfDots.size() && i < 4; ++i) {
        m_perfDots[i]->setStyleSheet(QStringLiteral("background: %1; border-radius: 3px;")
                                         .arg(dots[i].name()));
    }
    if (m_perfBar) {
        m_perfBar->update();
    }
    if (m_perfSwitch) {
        m_perfSwitch->update();
    }
    if (m_segments) {
        m_segments->update();
    }
}

void MetadataPanel::syncPageVisibility()
{
    const bool perf = (m_page == 1);
    if (m_gridHolder) {
        m_gridHolder->setVisible(!perf);
    }
    if (m_mapBtn) {
        m_mapBtn->setVisible(!perf && !m_mapUrl.isEmpty());
    }
    if (m_histSepHolder) {
        m_histSepHolder->setVisible(!perf);
    }
    if (m_histToggle) {
        m_histToggle->setVisible(!perf);
    }
    if (m_histBody) {
        m_histBody->setVisible(!perf && m_histExpanded);
    }
    if (m_perfPage) {
        m_perfPage->setVisible(perf);
    }
}

void MetadataPanel::setPage(int index)
{
    index = qBound(0, index, 1);
    if (m_page == index) {
        return;
    }
    m_page = index;
    if (m_segments) {
        m_segments->setCurrent(index);
    }
    syncPageVisibility();
    updateHeights();
    emit heightChanged();
}

QRect MetadataPanel::segmentGeometry(int index) const
{
    if (!m_segments) {
        return QRect();
    }
    const QRect local = m_segments->segmentRect(index);
    return QRect(m_segments->mapTo(this, local.topLeft()), local.size());
}

void MetadataPanel::clickSegment(int index)
{
    if (!m_segments) {
        return;
    }
    const QPoint pos = m_segments->segmentRect(index).center();
    const QPoint global = m_segments->mapToGlobal(pos);
    QMouseEvent press(QEvent::MouseButtonPress, pos, global, Qt::LeftButton, Qt::LeftButton,
                      Qt::NoModifier);
    QApplication::sendEvent(m_segments, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, pos, global, Qt::LeftButton, Qt::NoButton,
                        Qt::NoModifier);
    QApplication::sendEvent(m_segments, &release);
}

QString MetadataPanel::routeText(ImagePerf::Route route) const
{
    QString base;
    switch (route) {
    case ImagePerf::Route::CacheHit: base = tr("主缓存命中"); break;
    case ImagePerf::Route::Normal: base = tr("常规解码"); break;
    case ImagePerf::Route::Raw: base = tr("RAW 解码"); break;
    case ImagePerf::Route::Heif: base = tr("HEIF 解码"); break;
    case ImagePerf::Route::Psd: base = tr("PSD 合成预览"); break;
    case ImagePerf::Route::Svg: base = tr("SVG 栅格化"); break;
    case ImagePerf::Route::Archive: base = tr("压缩包解码"); break;
    case ImagePerf::Route::Extra: base = tr("扩展格式解码"); break;
    case ImagePerf::Route::BootReuse: base = tr("启动预解码复用"); break;
    case ImagePerf::Route::Overview: base = tr("大图总览降采样"); break;
    case ImagePerf::Route::Pyramid: base = tr("TIFF 快帧"); break;
    case ImagePerf::Route::None: return QStringLiteral("—");
    }
    if (m_perf.previewMs >= 0.0 && route != ImagePerf::Route::CacheHit) {
        return tr("快帧预览 → %1").arg(base);
    }
    return base;
}

void MetadataPanel::setPerformance(const ImagePerf::Snapshot &snapshot)
{
    m_perf = snapshot;
    renderPerformance();
}

void MetadataPanel::renderPerformance()
{
    if (!m_perfPage) {
        return;
    }
    const bool on = m_perfOn;
    // 关闭采样后仍可显示「重新测速」的一次性结果；新图会先清空快照，不串数据。
    const bool sampled = m_perf.sampled;

    m_perfTotalVal->setText(sampled ? formatPerfMs(m_perf.totalMs) : QStringLiteral("—"));
    // 值列宽固定（面板宽 - 内边距 - 键列 - 列间）：长语种用省略号，Tooltip 读全。
    const int valW = qMax(24, m_contentWidth - hud::PadH * 2 - hud::KeyCol
                                  - hud::KeyValGap - 4);
    const QString routeTextValue = sampled ? routeText(m_perf.route) : QStringLiteral("—");
    m_perfRouteVal->setText(m_perfRouteVal->fontMetrics().elidedText(
        routeTextValue, Qt::ElideRight, valW));
    m_perfRouteVal->setToolTip(routeTextValue);

    QString cacheText;
    if (m_perf.cacheCleared) {
        // 清理是即时真实动作，即使采样关着也要给回执。
        cacheText = tr("已清理（主缓存 %1）")
                        .arg(formatPerfBytes(qMax<qint64>(0, m_perf.cacheUsedBytes)));
    } else if (!sampled) {
        cacheText = QStringLiteral("—");
    } else if (m_perf.cacheHit) {
        cacheText = tr("命中（主缓存）");
    } else if (m_perf.cacheMarked) {
        cacheText = tr("未命中（本次解码）");
    } else {
        cacheText = tr("未采样");
    }
    m_perfCacheVal->setText(m_perfCacheVal->fontMetrics().elidedText(
        cacheText, Qt::ElideRight, valW));
    m_perfCacheVal->setToolTip(cacheText);

    const double link[5] = { sampled ? m_perf.infoMs : -1.0, sampled ? m_perf.previewMs : -1.0,
                             sampled ? m_perf.decodeMs : -1.0, sampled ? m_perf.colorMs : -1.0,
                             sampled ? m_perf.renderMs : -1.0 };
    for (int i = 0; i < 5; ++i) {
        m_perfLinkVal[i]->setText(formatPerfMs(link[i]));
    }

    // 资源占用读的是真实进程/图像读数：采样关闭时仍显示，不伪造；没有数据才「—」。
    m_perfResVal[0]->setText(formatPerfBytes(m_perf.pixelBytes));
    m_perfResVal[1]->setText(formatPerfBytes(m_perf.peakRssBytes));
    m_perfResVal[2]->setText(formatPerfBytes(m_perf.rssBytes));
    if (m_perf.cpuPercent < 0.0) {
        m_perfResVal[3]->setText(QStringLiteral("—"));
    } else if (m_perf.coresUsed <= 1.05) {
        m_perfResVal[3]->setText(tr("%1% (单核)").arg(QString::number(m_perf.cpuPercent, 'f', 1)));
    } else {
        m_perfResVal[3]->setText(tr("%1% (%2 核)")
                                     .arg(QString::number(m_perf.cpuPercent, 'f', 1),
                                          QString::number(m_perf.coresUsed, 'f', 1)));
    }

    if (sampled) {
        double sum = 0.0;
        for (int i = 0; i < 4; ++i) {
            sum += qMax(0.0, link[i]);
        }
        const double wait = qMax(0.0, m_perf.totalMs - sum);
        m_perfBar->setValues(link[0], link[2], link[3], link[4], wait);
    } else {
        m_perfBar->clearValues();
    }

    if (!on && sampled) {
        m_perfStatus->setText(tr("性能检测已关闭（当前为单次测速数据）"));
    } else if (!on) {
        m_perfStatus->setText(tr("性能检测已关闭：耗时未采样"));
    } else if (!m_perf.sampled) {
        m_perfStatus->setText(tr("尚未采集：打开图片或点「重新测速」"));
    } else {
        m_perfStatus->setText(tr("主缓存 %1 / %2")
                                  .arg(formatPerfBytes(qMax<qint64>(0, m_perf.cacheUsedBytes)),
                                       formatPerfBytes(qMax<qint64>(0, m_perf.cacheLimitBytes))));
    }

    // 加载路径折行会改内容高度：只在本页可见时重排，并让宿主重定位浮层。
    if (m_page == 1 && isVisible()) {
        const int before = height();
        updateHeights();
        if (height() != before) {
            emit heightChanged();
        }
    }
}

QString MetadataPanel::perfProbeText() const
{
    auto ms = [](double v) { return v < 0.0 ? QStringLiteral("-1") : QString::number(v, 'f', 1); };
    // 未采样时不要落盘历史数值，探针口径与界面一致（界面显示「—」）。
    auto sampledMs = [this, &ms](double v) {
        return m_perf.sampled ? ms(v) : QStringLiteral("-1");
    };
    QStringList parts;
    parts << QStringLiteral("page=%1").arg(m_page)
          << QStringLiteral("sampling=%1").arg(m_perfOn ? 1 : 0)
          << QStringLiteral("sampled=%1").arg(m_perf.sampled ? 1 : 0)
          << QStringLiteral("total=%1").arg(sampledMs(m_perf.totalMs))
          << QStringLiteral("info=%1").arg(sampledMs(m_perf.infoMs))
          << QStringLiteral("preview=%1").arg(sampledMs(m_perf.previewMs))
          << QStringLiteral("decode=%1").arg(sampledMs(m_perf.decodeMs))
          << QStringLiteral("color=%1").arg(sampledMs(m_perf.colorMs))
          << QStringLiteral("render=%1").arg(sampledMs(m_perf.renderMs))
          << QStringLiteral("route=%1").arg(m_perfRouteVal
                                                ? m_perfRouteVal->toolTip()
                                                : QStringLiteral("-"))
          << QStringLiteral("cache=%1").arg(m_perfCacheVal
                                                ? m_perfCacheVal->toolTip()
                                                : QStringLiteral("-"))
          << QStringLiteral("pixelBytes=%1").arg(m_perf.pixelBytes)
          << QStringLiteral("rssBytes=%1").arg(m_perf.rssBytes)
          << QStringLiteral("peakRssBytes=%1").arg(m_perf.peakRssBytes)
          << QStringLiteral("cpuPercent=%1").arg(ms(m_perf.cpuPercent))
          << QStringLiteral("cacheUsed=%1").arg(m_perf.cacheUsedBytes)
          << QStringLiteral("cacheLimit=%1").arg(m_perf.cacheLimitBytes)
          << QStringLiteral("status=%1").arg(m_perfStatus ? m_perfStatus->text()
                                                          : QStringLiteral("-"));
    for (int i = 0; i < 2; ++i) {
        const QRect geo = segmentGeometry(i);
        parts << QStringLiteral("seg%1=%2,%3,%4,%5")
                     .arg(i).arg(geo.x()).arg(geo.y()).arg(geo.width()).arg(geo.height());
    }
    return parts.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

// 键值 grid 每次换图整个重建：QGridLayout 移除 item 后行数/行高不会缩回去，
// 复用会踩到上一张图留下的空行与旧行高。
void MetadataPanel::rebuildGrid(){
    if (m_gridHolder) {
        // 地图链接此前可能被 addWidget 复 parent 进旧 holder——不摘出来就会
        // 跟着旧 holder 一起被销毁，成员指针悬空。
        if (m_mapBtn && m_mapBtn->parentWidget() == m_gridHolder) {
            m_mapBtn->setParent(m_body);
        }
        // 先从布局摘除再延迟销毁：只 deleteLater 的话，旧 holder 要到下一轮
        // 事件循环才析构，期间仍留在 bodyLayout 里参与 sizeHint。
        m_bodyLayout->removeWidget(m_gridHolder);
        m_gridHolder->deleteLater();
        m_gridHolder = nullptr;
        m_grid = nullptr;
    }
    m_valueRows.clear();
    m_fixedRows.clear();
    // 自管行号：Qt6 空 QGridLayout::rowCount() 返回 1（实测），不能拿它当行游标，
    // 否则整个 grid 从第 1 行起排，留出一行幽灵空行。
    m_gridRow = 0;
    m_gridHolder = new QWidget(m_body);
    m_grid = new QGridLayout(m_gridHolder);
    m_grid->setContentsMargins(0, 0, 0, 0);
    m_grid->setHorizontalSpacing(hud::KeyValGap);   // 列间 8
    m_grid->setVerticalSpacing(hud::RowGap);        // 行间 2
    m_grid->setColumnMinimumWidth(0, hud::KeyCol);  // 键列 76
    m_grid->setColumnStretch(0, 0);
    m_grid->setColumnStretch(1, 1);
    m_bodyLayout->insertWidget(2, m_gridHolder);    // 标题栏 + 分段控件之后
}

void MetadataPanel::clear()
{
    m_copyLines.clear();
    m_maxValW = 0;
    m_mapUrl.clear();
    if (m_mapBtn) {
        m_mapBtn->hide();
    }
    if (m_histogram) {
        m_histogram->clearBins();
    }
    rebuildGrid();
}

void MetadataPanel::addGroup(const QList<Row> &rows)
{
    // 没有的数据不占位——空串 / 仅 '-' / 「未知」整行不生成；
    // 组内过滤后没有任何行就整组跳过（连组间距一起省掉）。
    QList<Row> live;
    for (const Row &r : rows) {
        const QString v = r.value.trimmed();
        if (v.isEmpty() || v == QLatin1String("-") || v == tr("未知")
            || v.compare(QLatin1String("unknown"), Qt::CaseInsensitive) == 0) {
            continue;
        }
        live.append(r);
    }
    if (live.isEmpty()) {
        return;
    }

    int row = m_gridRow;
    const int rowPx = m_smallFont ? 10 : 12;   // 「用小字体显示 EXIF / 文件信息」
    for (const Row &r : live) {
        auto *key = new QLabel(r.key + QStringLiteral(":"), m_gridHolder);
        key->setObjectName(QStringLiteral("infoKey"));
        key->setProperty("smallFont", m_smallFont);   // QSS 10px 档位（见 UiStyle.h）
        key->setFont(UiStyle::font(rowPx));
        key->setFixedHeight(hud::RowH);               // 行框 18

        // 值列不省略：超长值换行读全，Tooltip 保留全文，复制走 m_copyLines 全文
        auto *value = new WrappingLabel(m_gridHolder);
        value->setObjectName(QStringLiteral("infoVal"));
        value->setProperty("smallFont", m_smallFont);
        value->setFont(UiStyle::font(rowPx));
        if (r.strong) {
            QFont f = value->font();
            f.setWeight(QFont::DemiBold);             // 文件名 600
            value->setFont(f);
            value->setProperty("strong", true);
        }
        value->setFullText(r.value);

        // 自然宽度按值列最长单行计（超出上限的值在浮层内换行，不把卡片顶到 440；
        // 330 = 440 - 水平内边距 - 键列 - 列间）
        const int singleLine = value->fontMetrics().horizontalAdvance(r.value);
        m_maxValW = qMax(m_maxValW, qMin(singleLine,
                        hud::WidthMax - hud::PadH * 2 - hud::KeyCol - hud::KeyValGap));

        m_grid->addWidget(key, row, 0, Qt::AlignLeft | Qt::AlignVCenter);
        m_grid->addWidget(value, row, 1);
        m_valueRows.append({ value, row });
        m_copyLines.append(r.key + QStringLiteral(": ") + r.value);
        ++row;
    }
    m_gridRow = row;
}

void MetadataPanel::addGroupGap()
{
    // 组间：上下 4px 留白 + 1px 细分隔（行框压 9px，分隔线垂直居中）
    const int row = m_gridRow++;
    auto *sep = new QFrame(m_gridHolder);
    sep->setObjectName(QStringLiteral("hudSep"));
    sep->setFrameShape(QFrame::NoFrame);
    sep->setFixedHeight(1);
    m_grid->addWidget(sep, row, 0, 1, 2, Qt::AlignVCenter);
    m_grid->setRowMinimumHeight(row, hud::SepH);
    m_fixedRows.insert(row, hud::SepH);
    if (!m_copyLines.isEmpty() && !m_copyLines.last().isEmpty()) {
        m_copyLines.append(QString());
    }
}

void MetadataPanel::showImage(const QString &path, const QImage &image,
                              qint64 knownBytes, const QDateTime &knownModified,
                              const QSize &declaredSize)
{
    m_lastPath = path;
    m_lastImage = image;
    m_lastDeclaredSize = declaredSize;
    m_lastKnownBytes = knownBytes;
    m_lastKnownModified = knownModified;
    m_contentPending = true;
    // #53：每次换图都是新的内容代次——同路径被外部替换后再次显示必须重取，
    // 旧代次的在飞结果回来也一律丢弃。
    m_metaGen->fetch_add(1, std::memory_order_acq_rel);
    if (isVisible() && !m_closing)
        ensureContent();
}

QString MetadataPanel::copyText()
{
    ensureContent();
    return m_copyLines.join(QLatin1Char('\n'));
}

void MetadataPanel::ensureContent()
{
    if (!m_body)
        buildUi();
    else if (!m_contentPending)
        return;
    m_contentPending = false;
    clear();

    const QString &path = m_lastPath;
    if (path.isEmpty()) {
        finishLayout();
        return;
    }
    const QImage &image = m_lastImage;
    const QSize declaredSize = m_lastDeclaredSize;
    const qint64 knownBytes = m_lastKnownBytes;
    const QDateTime &knownModified = m_lastKnownModified;
    const QFileInfo info(path);

    // #53：网络路径的大小/时间/DPI/EXIF 一律不在 GUI 线程取（掉线时每次读都会卡
    // SMB 超时）。首次构建先用「未知」占位并投递后台读取，结果回来再重建；
    // 本地路径仍同步读，字段与顺序与原来逐字一致。
    FileMeta meta;
    if (PathNormalize::isUncPath(path)) {
        // 只有「同路径 + 同代次」的缓存才可用；代次一变（换图/目录事件）就重取。
        if (m_metaPath == path && m_meta.valid
            && m_metaGenAtFetch == m_metaGen->load(std::memory_order_acquire)) {
            meta = m_meta;
        } else {
            requestFileMeta(path);
        }
    } else {
        meta = FileMetaProbe::read(path);
    }

    // —— 组 1：文件（文件名 / 图片大小 / 修改日期 / 图片信息 / 位深）——
    QList<MetadataPanel::Row> fileRows;
    fileRows.append({ tr("文件名"), info.fileName(), true });   // 文件名 600 字重
    const qint64 bytes = knownBytes >= 0 ? knownBytes : meta.bytes;
    if (bytes < 0) {
        fileRows.append({ tr("图片大小"), QStringLiteral("—") });   // UNC 首帧：后台还没回
    } else if (bytes >= 1024 * 1024) {
        fileRows.append({ tr("图片大小"), tr("%1 MB").arg(QString::number(bytes / 1048576.0, 'f', 1)) });
    } else if (bytes >= 1024) {
        fileRows.append({ tr("图片大小"), tr("%1 KB").arg(QString::number(bytes / 1024.0, 'f', 0)) });
    } else {
        fileRows.append({ tr("图片大小"), tr("%1 B").arg(bytes) });
    }
    const QDateTime modified = knownModified.isValid() ? knownModified : meta.modified;
    fileRows.append({ tr("修改日期"),
                      modified.isValid() ? modified.toString(QStringLiteral("yyyy/MM/dd HH:mm:ss"))
                                         : QStringLiteral("—") });

    const QColorSpace space = image.colorSpace();
    QString colorSpaceText;
    if (space.isValid()) {
        colorSpaceText = space.description();
        // QColorSpace 的全名带规范号（"sRGB IEC61966-2.1"），只留色域短名
        if (int cut = colorSpaceText.indexOf(QLatin1Char(' ')); cut > 0) {
            colorSpaceText.truncate(cut);
        }
        if (colorSpaceText.isEmpty()) {
            colorSpaceText = tr("未知");
        }
    } else {
        colorSpaceText = QStringLiteral("sRGB");  // 无 ICC 时按 sRGB 解释
    }
    const QSize imageSize = declaredSize.isValid() ? declaredSize : image.size();
    QString imageInfo = image.isNull()
        ? tr("未知")
        : tr("%1 × %2 (%3, %4)").arg(imageSize.width()).arg(imageSize.height())
              .arg(info.suffix().toUpper(), colorSpaceText);
    fileRows.append({ tr("图片信息"), imageInfo });

    // RGB32 只是内部对齐，真实色深仍是 24 位（多出来的字节是填充）
    int depth = image.depth();
    if (depth == 32 && !image.hasAlphaChannel()) {
        depth = 24;
    }
    fileRows.append({ tr("位深"), tr("%1 bit").arg(depth) });

    // 打印尺寸（派单「视图与信息两小件·打印尺寸」2026-11-18）：像素 ÷ DPI × 2.54
    // = 厘米，保留一位小数。
    // DPI 取 EXIF 的 XResolution/YResolution（ResolutionUnit=3 已在解析层折算）；
    // 无分辨率记录时按 96 dpi 假设，并在值尾标 @96 明示这是估算值 —— 不新增设置项。
    // 单位固定 cm：超大图换算成米或给 in 备选属后续议题，本单不做。
    if (!image.isNull() && meta.valid) {
        const ExifParser::Dpi dpi = meta.dpi;
        const bool assumed = dpi.x <= 0.0 || dpi.y <= 0.0;
        const double dpiX = assumed ? 96.0 : dpi.x;
        const double dpiY = assumed ? 96.0 : (dpi.y > 0.0 ? dpi.y : dpiX);
        QString printSize = tr("%1 × %2 cm").arg(
            QString::number(image.width() * 2.54 / dpiX, 'f', 1),
            QString::number(image.height() * 2.54 / dpiY, 'f', 1));
        if (assumed) {
            printSize += QStringLiteral(" @96");
        }
        fileRows.append({ tr("打印尺寸"), printSize });
    }
    addGroup(fileRows);

    // —— 组 2 起：EXIF（按相机/拍摄参数归类，组间细分隔）——
    addGroupGap();
    const ExifParser::Result exif = meta.exif;
    if (exif.hasGps) {
        // 对照 Honeyview：Google Maps 模板（真实地图入口不变）
        m_mapUrl = QStringLiteral("https://maps.google.com/maps?q=%1,%2&z=15")
                       .arg(QString::number(exif.lat, 'f', 6), QString::number(exif.lng, 'f', 6));
    }

    const QList<QPair<QString, QStringList>> groups = {
        {tr("相机"),
         {QStringLiteral("相机制造商"), QStringLiteral("相机型号"), QStringLiteral("镜头"),
          QStringLiteral("软件"), QStringLiteral("作者"), QStringLiteral("版权")}},
        {tr("拍摄参数"),
         {QStringLiteral("拍摄时间"), QStringLiteral("ISO"), QStringLiteral("曝光时间"),
          QStringLiteral("光圈"), QStringLiteral("焦距"), QStringLiteral("曝光补偿")}},
    };

    QMap<QString, QString> rest = exif.tags;
    bool exifRows = false;
    for (const auto &group : groups) {
        QList<MetadataPanel::Row> rows;
        for (const QString &key : group.second) {
            if (rest.contains(key)) {
                rows.append({ exifDisplayLabel(key), rest.take(key) });
            }
        }
        if (!rows.isEmpty()) {
            if (exifRows) {
                addGroupGap();
            }
            addGroup(rows);
            exifRows = true;
        }
    }

    // 位置：GPS 折成一行「GPS 信息」（度分秒），地图链接跟在该组下方。
    // ExifParser 会同时往 tags 里塞「GPS 纬度/经度」十进制行，与 DMS 行重复，去掉。
    if (exif.hasGps) {
        if (exifRows) {
            addGroupGap();
        }
        QList<MetadataPanel::Row> gps;
        gps.append({ tr("GPS 信息"),
                     formatDms(exif.lat, 'N', 'S') + QStringLiteral(", ")
                         + formatDms(exif.lng, 'E', 'W') });
        addGroup(gps);
        exifRows = true;
        rest.remove(QStringLiteral("GPS 纬度"));
        rest.remove(QStringLiteral("GPS 经度"));

        // 「在地图中查看」对齐值列，紧贴 GPS 行（对照设计稿 04）
        const int mapRow = m_gridRow++;
        m_grid->addWidget(m_mapBtn, mapRow, 1, Qt::AlignLeft | Qt::AlignVCenter);
        m_grid->setRowMinimumHeight(mapRow, hud::RowH + 2);
        m_fixedRows.insert(mapRow, hud::RowH + 2);
        m_mapBtn->show();
    }

    if (!rest.isEmpty()) {
        if (exifRows) {
            addGroupGap();
        }
        QList<MetadataPanel::Row> other;
        for (auto it = rest.constBegin(); it != rest.constEnd(); ++it) {
            other.append({ exifDisplayLabel(it.key()), it.value() });
        }
        addGroup(other);
        exifRows = true;
    }

    // 没有 EXIF 就什么都不显示——不生成占位行，面板只剩文件基础信息 + 直方图。

    // —— 直方图（同一份数据，折叠块；折叠态不在此处改动）——
    renderHistogram(image);

    finishLayout();
}

// #53：面板要的四个文件字段一次读齐——本地同步路径与 UNC 后台路径共用同一口径，
// 避免两处分别 stat/解析导致显示漂移。
void MetadataPanel::requestFileMeta(const QString &path)
{
    if (path.isEmpty()) {
        return;
    }
    if (m_metaFetchPath == path
        && m_metaFetchGen == m_metaGen->load(std::memory_order_acquire)) {
        return;   // 同路径、同代次已在飞：不重复投递
    }
    m_metaFetchPath = path;
    const quint64 token = m_metaGen->fetch_add(1, std::memory_order_acq_rel) + 1;
    m_metaFetchGen = token;
    auto *watcher = new QFutureWatcher<FileMeta>(this);
    connect(watcher, &QFutureWatcher<FileMeta>::finished, this,
            [this, watcher, token, path]() {
        const FileMeta meta = watcher->result();
        watcher->deleteLater();
        // #53：关窗后到达的回投直接丢弃（watcher 是 this 的子对象，正常也收不到，
        // 这里再兜一层，保证绝不碰已进入销毁流程的面板）。
        if (m_closing || token != m_metaGen->load(std::memory_order_acquire)) {
            return;   // 代次已变：这一份属于旧图/旧内容，丢弃
        }
        m_metaFetchPath.clear();
        applyFileMeta(path, token, meta);
    });
    // 独立网络池：不与本地开图/翻页抢前台解码名额；排队任务开头先比代次。
    watcher->setFuture(QtConcurrent::run(NetworkIo::pool(),
        [gen = m_metaGen, token, path]() -> FileMeta {
        if (gen->load(std::memory_order_acquire) != token) {
            return FileMeta{};   // 已过期：不碰网络
        }
        return FileMetaProbe::read(path);
    }));
}

void MetadataPanel::applyFileMeta(const QString &path, quint64 gen, const FileMeta &meta)
{
    if (path != m_lastPath || gen != m_metaGen->load(std::memory_order_acquire)) {
        return;   // 面板已经换图或内容代次已变：旧结果不覆盖当前内容
    }
    m_metaPath = path;
    m_meta = meta;
    m_metaGenAtFetch = gen;
    m_contentPending = true;
    if (isVisible() && !m_closing) {
        ensureContent();   // 用真实大小/日期/EXIF 重建一次
    }
}

void MetadataPanel::invalidateFileMeta()
{
    // #53：目录里发生了外部变化（覆盖/改写/新增），浮层缓存的元数据不再可信。
    // 推进代次即可：可见就立刻按新代次重建（后台重取），在飞旧结果回来被丢弃。
    m_metaGen->fetch_add(1, std::memory_order_acq_rel);
    m_meta = FileMeta{};
    m_metaPath.clear();
    m_contentPending = true;
    if (isVisible() && !m_closing) {
        ensureContent();
    }
}

void MetadataPanel::setSmallFont(bool small)
{
    if (m_smallFont == small) {
        return;
    }
    m_smallFont = small;
    // 已有内容按最近一次的入参重建：字号变了，值列的自然宽度也要重算。
    m_contentPending = true;
    if (isVisible() && !m_closing)
        ensureContent();
}

void MetadataPanel::refreshThemeStyle()
{
    // HUD 材质不随主题翻面，但局部 QSS 表要按当前令牌重装；磨砂设置可能改了，
    // 背板采样一并重算（关磨砂会回 #242424 实底）。
    if (!m_body)
        return;
    setStyleSheet(UiStyle::hudQss());
    applyPerfTheme();
    if (m_backdrop) {
        m_backdrop->invalidate();
    }
    update();
}

void MetadataPanel::setBackdropSource(QWidget *canvasViewport)
{
    m_backdropSource = canvasViewport;
    if (m_backdrop) {
        m_backdrop->setSource(canvasViewport);
    }
}

void MetadataPanel::setAvailableWidth(int w)
{
    if (m_availW == w) {
        return;
    }
    m_availW = w;
    finishLayout();   // 宽度变了折行/行高随之重排，sizeHint 才是新鲜的
}

void MetadataPanel::finishLayout()
{
    // 宽度自适应：基准 314；常规内容 ≤340；确需扩宽 ≤440；再钳到窗口可用宽。
    const int natural = hud::PadH * 2 + hud::KeyCol + hud::KeyValGap + m_maxValW;
    int w = qBound(hud::WidthBase, natural, hud::WidthNormal);
    if (natural > hud::WidthNormal) {
        w = qMin(natural, hud::WidthMax);
    }
    if (m_availW > 0) {
        // 极窄窗口不把 HUD 画出可用区域；下限保住标题 + 两个 28×28 热区
        w = qMin(w, qMax(hud::ToolBtn * 2 + 120, m_availW));
    }
    m_contentWidth = w;
    setFixedWidth(w);
    syncPageVisibility();
    updateHeights();
}

// 确定性总高：标题栏 30 + 键值 grid（自管行号逐行求和）+ 分隔 9 + 折叠标题 24
// + 直方图 94 + 上下内边距。不依赖 Qt 布局缓存的 sizeHint 链——换图/折叠后
// applyChromeLayout 读到的 hint 恒等于设计行框求和（旧链路实测会残留 617/687）。
void MetadataPanel::updateHeights()
{
    if (!m_gridHolder) {
        return;
    }
    const int gridW = width() - hud::PadH * 2;
    const int valColW = qMax(40, gridW - hud::KeyCol - hud::KeyValGap);
    QHash<int, int> rowH;
    for (const auto &vr : m_valueRows) {
        // 行框 18/行：按折行数抬到 18 的倍数（≥ 标签自然高，不裁字）
        const QFontMetrics fm(vr.first->fontMetrics());
        const int naturalH = vr.first->naturalHeight(valColW);
        const int ls = qMax(1, fm.lineSpacing());
        const int lines = qMax(1, (naturalH + ls / 2) / ls);
        const int h = qMax(hud::RowH, lines * hud::RowH + (lines - 1) * hud::RowGap);
        rowH.insert(vr.second, h);
        m_grid->setRowMinimumHeight(vr.second, h);
    }
    for (auto it = m_fixedRows.constBegin(); it != m_fixedRows.constEnd(); ++it) {
        rowH.insert(it.key(), it.value());
    }
    int gridH = 0;
    for (int r = 0; r < m_gridRow; ++r) {
        gridH += rowH.value(r, hud::RowH);
        if (r > 0) {
            gridH += hud::RowGap;   // 行间 2
        }
    }
    m_gridHolder->setFixedSize(gridW, gridH);
    m_histToggle->setFixedHeight(24);

    // 性能页高度由自身布局给出；信息页仍按设计行框求和（不依赖布局缓存）。
    if (m_page == 1 && m_perfPage) {
        m_perfPage->setFixedWidth(gridW);
        if (m_perfPage->layout()) {
            m_perfPage->layout()->activate();
        }
        const int perfH = m_perfPage->sizeHint().height();
        const int total = hud::PadTop + hud::TitleH + kSegRowH + kSegGap + perfH
                          + hud::PadBottom;
        setFixedHeight(total);
        if (layout()) {
            layout()->invalidate();
        }
        updateGeometry();
        return;
    }
    const int histH = (m_histBody && m_histExpanded && m_page == 0) ? 94 : 0;
    const int total = hud::PadTop + hud::TitleH + kSegRowH + kSegGap + gridH + hud::SepH
                      + 24 + histH + hud::PadBottom;
    setFixedHeight(total);
    if (layout()) {
        layout()->invalidate();
    }
    updateGeometry();
}

void MetadataPanel::dumpHeights(const QString &path, const QString &tag) const
{
    QFile f(path);
    if (!f.open(QIODevice::Append | QIODevice::Text)) {
        return;
    }
    QTextStream ts(&f);
    ts << (tag.isEmpty() ? QStringLiteral("DUMP") : tag) << " hint=" << sizeHint().height() << " actual=" << height()
       << " width=" << width()
       << " bodyHint=" << (m_body ? m_body->sizeHint().height() : -1)
       << " bodyActual=" << (m_body ? m_body->height() : -1)
       << " gridHolderHint=" << (m_gridHolder ? m_gridHolder->sizeHint().height() : -1)
       << " gridHolderActual=" << (m_gridHolder ? m_gridHolder->height() : -1)
       << " zombie=" << (m_body ? m_body->findChildren<QWidget *>().count() : -1)
       << " rowMins=";
    if (m_grid) {
        for (int r = 0; r < m_grid->rowCount(); ++r) {
            ts << m_grid->rowMinimumHeight(r) << ',';
        }
    } else {
        ts << '-';
    }
    ts << " labels=";
    for (const auto &vr : m_valueRows) {
        ts << vr.first->sizeHint().height() << '@' << vr.first->width() << ',';
    }
    ts
       << " rows=" << (m_grid ? m_grid->rowCount() : -1)
       << " rootHint=" << (layout() ? layout()->sizeHint().height() : -1)
       << " histVis=" << (m_histBody ? m_histBody->isVisibleTo(this) : -1)
       << " histH=" << (m_histBody ? m_histBody->sizeHint().height() : -1)
       << " mapBtn=" << (m_mapBtn && m_mapBtn->isVisibleTo(this) ? 1 : 0)
       << " mapUrl=" << (m_mapUrl.isEmpty() ? QStringLiteral("-") : m_mapUrl)
       << " copyLines=" << m_copyLines.size()
       << " closing=" << (m_closing ? 1 : 0)
       << "\n";
}

void MetadataPanel::renderHistogram(const QImage &image)
{
    if (image.isNull() || image.width() * image.height() > 24 * 1000 * 1000) {
        m_histogram->clearBins();
        return;
    }

    const QImage gray = image.convertToFormat(QImage::Format_Grayscale8);
    int bins[256] = {};
    const int step = qMax(1, gray.width() * gray.height() / 400000);  // 抽样，控制耗时
    for (int y = 0; y < gray.height(); y += step) {
        const uchar *line = gray.constScanLine(y);
        for (int x = 0; x < gray.width(); x += step) {
            ++bins[line[x]];
        }
    }
    m_histogram->setBins(bins);
}

// ---------------------------------------------------------------------------
// 显隐语义与动效（开/关动画与图层浮层共用 HudShell 同一套）
// ---------------------------------------------------------------------------

void MetadataPanel::showHud()
{
    ensureContent();
    setVisible(true);
    raise();
}

void MetadataPanel::dismiss()
{
    if (m_closing || !isVisible()) {
        return;
    }
    m_closing = true;   // 先立旗：closed() 连锁的 setChecked(false) 再进 dismiss 会早退
    emit closed();
    // 关 85ms：仅淡出，无位移；完成（含减少动效直切）时复位 closing 旗
    hudAnimateDismiss(this, m_effect, [this]() { m_closing = false; });
}

void MetadataPanel::hideNow()
{
    const bool wasVisible = isVisible();
    m_closing = false;
    hudStopAnimations(this);
    if (m_effect) {
        m_effect->setScaleOn(false);
        m_effect->setProgress(1.0);
    }
    setVisible(false);
    if (wasVisible) {
        emit closed();   // 失焦隐藏也同步菜单勾选态（「清理可见状态」）
    }
}

bool MetadataPanel::histFolded() const
{
    return !m_histExpanded;
}

void MetadataPanel::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (m_backdrop) {
        m_backdrop->invalidate();   // 面板位置/画布内容都可能变了
    }
    hudAnimateShow(this, m_effect);
}

void MetadataPanel::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    if (m_backdrop) {
        m_backdrop->setGeometry(rect());
        m_backdrop->invalidate();
    }
}

bool MetadataPanel::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::FocusIn || event->type() == QEvent::FocusOut) {
        updateFocusProperty(watched, event);
    }
    return QWidget::eventFilter(watched, event);
}

void MetadataPanel::updateFocusProperty(QObject *watched, QEvent *event)
{
    auto *w = qobject_cast<QWidget *>(watched);
    if (!w) {
        return;
    }
    bool kbd = false;
    if (event->type() == QEvent::FocusIn) {
        const Qt::FocusReason reason = static_cast<QFocusEvent *>(event)->reason();
        kbd = reason == Qt::TabFocusReason || reason == Qt::BacktabFocusReason
              || reason == Qt::ShortcutFocusReason;
    }
    if (w->property("kbdFocus").toBool() != kbd) {
        w->setProperty("kbdFocus", kbd);
        w->style()->unpolish(w);
        w->style()->polish(w);
        w->update();
    }
}
