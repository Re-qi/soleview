#include "LiveWindow.h"

#include "LiveVideoDecoder.h"

#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QRandomGenerator>
#include <QSlider>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>

namespace {

// 深色外壳：与主程序/全景组件的深色系一致，不新造主题。
const char *kWindowQss =
    "QWidget{background:#111418;color:#e6e8ea;}"
    "QLabel{color:#e6e8ea;}"
    "QLabel#liveDim{color:#8d949c;}"
    "QLabel#liveError{color:#ff9f9f;}"
    "QPushButton{background:#1d2228;border:1px solid #2c333b;border-radius:6px;"
    "padding:6px 12px;color:#e6e8ea;}"
    "QPushButton:hover{background:#252c34;border-color:#3a434d;}"
    "QPushButton:pressed{background:#161a1f;}"
    "QPushButton:disabled{color:#6b727a;border-color:#23282f;}"
    "QCheckBox{color:#c7ccd2;}"
    "QCheckBox::indicator{width:14px;height:14px;border-radius:3px;"
    "border:1px solid #3a434d;background:#1d2228;}"
    "QCheckBox::indicator:checked{background:#3b82f6;border-color:#3b82f6;}"
    "QSlider::groove:horizontal{height:4px;background:#2c333b;border-radius:2px;}"
    "QSlider::sub-page:horizontal{background:#3b82f6;border-radius:2px;}"
    "QSlider::handle:horizontal{width:12px;margin:-5px 0;border-radius:6px;"
    "background:#e6e8ea;}"
    "QSlider::handle:horizontal:hover{background:#ffffff;}";

QString clockText(qint64 ms)
{
    if (ms < 0)
        ms = 0;
    const qint64 sec = ms / 1000;
    const qint64 tenth = (ms % 1000) / 100;
    return QStringLiteral("%1:%2.%3")
        .arg(sec / 60, 1, 10, QLatin1Char('0'))
        .arg(sec % 60, 2, 10, QLatin1Char('0'))
        .arg(tenth);
}

} // namespace

// 画面：居中、等比缩放、黑底（不用 QVideoWidget，不引入任何多媒体模块）。
class LiveVideoCanvas : public QWidget
{
public:
    explicit LiveVideoCanvas(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setMinimumSize(320, 200);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setAttribute(Qt::WA_OpaquePaintEvent, true);
    }

    void setFrame(const QImage &frame)
    {
        m_frame = frame;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), QColor(0, 0, 0));
        if (m_frame.isNull())
            return;
        const QSize target = m_frame.size().scaled(size(), Qt::KeepAspectRatio);
        const QRect box(QPoint((width() - target.width()) / 2, (height() - target.height()) / 2),
                        target);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        p.drawImage(box, m_frame);
    }

private:
    QImage m_frame;
};

LiveWindow::LiveWindow(const LivePhoto::Info &info, QWidget *parent)
    : QWidget(parent)
    , m_info(info)
{
    setWindowTitle(tr("SoleView 实况 · %1").arg(QFileInfo(info.path).fileName()));
    setStyleSheet(QLatin1String(kWindowQss));
    setMinimumSize(560, 480);
    m_decoder = new LiveVideoDecoder;

    buildUi();
    prepareVideo();
    syncControls();
}

LiveWindow::~LiveWindow()
{
    if (m_timer)
        m_timer->stop();
    delete m_decoder;
    m_decoder = nullptr;
    if (!m_tempPath.isEmpty()) {
        QFile::remove(m_tempPath);
        m_tempPath.clear();
    }
}

void LiveWindow::buildUi()
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(10);

    m_canvas = new LiveVideoCanvas(this);
    root->addWidget(m_canvas, 1);

    m_stateLabel = new QLabel(this);
    m_stateLabel->setObjectName(QStringLiteral("liveDim"));
    m_stateLabel->setWordWrap(true);
    root->addWidget(m_stateLabel);

    auto *controls = new QHBoxLayout;
    controls->setSpacing(8);
    m_playBtn = new QPushButton(tr("播放"), this);
    m_playBtn->setToolTip(tr("播放 / 暂停（Space）"));
    m_prevBtn = new QPushButton(tr("上一帧"), this);
    m_prevBtn->setToolTip(tr("上一帧（← 或 ,）"));
    m_nextBtn = new QPushButton(tr("下一帧"), this);
    m_nextBtn->setToolTip(tr("下一帧（→ 或 .）"));
    m_loopBox = new QCheckBox(tr("循环"), this);
    m_loopBox->setChecked(true);
    m_loopBox->setToolTip(tr("播放到末尾后从头再来"));
    m_slider = new QSlider(Qt::Horizontal, this);
    m_slider->setRange(0, 0);
    m_slider->setToolTip(tr("拖动定位到任意时刻"));
    m_timeLabel = new QLabel(QStringLiteral("00:00.0 / 00:00.0"), this);
    controls->addWidget(m_playBtn);
    controls->addWidget(m_prevBtn);
    controls->addWidget(m_nextBtn);
    controls->addWidget(m_loopBox);
    controls->addWidget(m_slider, 1);
    controls->addWidget(m_timeLabel);
    root->addLayout(controls);

    auto *actions = new QHBoxLayout;
    actions->setSpacing(8);
    m_saveBtn = new QPushButton(tr("保存当前帧…"), this);
    m_saveBtn->setToolTip(tr("把当前画面存成 PNG / JPEG，默认文件名带毫秒时间戳"));
    m_exportBtn = new QPushButton(tr("导出动态视频…"), this);
    m_exportBtn->setToolTip(tr("无损导出原始动态片段（不重编码）"));
    auto *hint = new QLabel(tr("默认静音：首版只做画面与逐帧选存。"), this);
    hint->setObjectName(QStringLiteral("liveDim"));
    actions->addWidget(m_saveBtn);
    actions->addWidget(m_exportBtn);
    actions->addWidget(hint, 1);
    root->addLayout(actions);

    connect(m_playBtn, &QPushButton::clicked, this, &LiveWindow::togglePlay);
    connect(m_prevBtn, &QPushButton::clicked, this, [this]() { step(-1); });
    connect(m_nextBtn, &QPushButton::clicked, this, [this]() { step(1); });
    connect(m_saveBtn, &QPushButton::clicked, this, &LiveWindow::saveCurrentFrame);
    connect(m_exportBtn, &QPushButton::clicked, this, &LiveWindow::exportVideo);
    connect(m_loopBox, &QCheckBox::toggled, this, [this](bool on) { m_loop = on; });
    connect(m_slider, &QSlider::sliderPressed, this, [this]() {
        if (m_playing)
            togglePlay();
    });
    connect(m_slider, &QSlider::sliderMoved, this, [this](int value) { seekTo(value); });
    connect(m_slider, &QSlider::sliderReleased, this,
            [this]() { seekTo(m_slider->value()); });

    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, [this]() {
        if (!m_decoder || !m_decoder->isOpen())
            return;
        bool atEnd = false;
        QString error;
        const QImage frame = m_decoder->nextFrame(&atEnd, &error);
        if (!frame.isNull()) {
            ++m_frameNo;
            applyFrame(frame);
            return;
        }
        if (!error.isEmpty()) {
            m_stateLabel->setText(error);
        }
        if (atEnd) {
            if (m_loop) {
                seekTo(0);
                m_frameNo = 1;
            } else {
                togglePlay();
            }
        }
    });
}

void LiveWindow::prepareVideo()
{
    // 先把动态片段原样落到临时文件（不解码、不转码），再交给解码器。
    const QString ext = (m_info.flavor == QLatin1String("livp")
                         || m_info.flavor == QLatin1String("apple-sidecar"))
                            ? QStringLiteral("mov")
                            : QStringLiteral("mp4");
    m_tempPath = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
                     .filePath(QStringLiteral("soleview-live-%1.%2")
                                   .arg(QRandomGenerator::global()->generate())
                                   .arg(ext));
    QString error;
    if (!LivePhoto::extractVideoToFile(m_info, m_tempPath, &error)) {
        m_error = error;
        m_tempPath.clear();
        m_stateLabel->setObjectName(QStringLiteral("liveError"));
        m_stateLabel->setText(error);
        m_stateLabel->setStyleSheet(QStringLiteral("color:#ff9f9f;"));
        m_playBtn->setEnabled(false);
        m_prevBtn->setEnabled(false);
        m_nextBtn->setEnabled(false);
        m_saveBtn->setEnabled(false);
        m_slider->setEnabled(false);
        m_exportBtn->setEnabled(false);
        return;
    }
    // 注意顺序：open() 开头的 close() 会把「已登记的临时文件」删掉，所以登记必须
    // 放在解码器成功打开之后；打开失败时由本窗口析构/closeEvent 兜底清理。
    if (!m_decoder->open(m_tempPath, &error)) {
        m_error = error;
        m_stateLabel->setText(error);
        m_stateLabel->setStyleSheet(QStringLiteral("color:#ff9f9f;"));
        m_playBtn->setEnabled(false);
        m_prevBtn->setEnabled(false);
        m_nextBtn->setEnabled(false);
        m_saveBtn->setEnabled(false);
        m_slider->setEnabled(false);
        // 原始视频导出与解码器无关：解码失败也仍然允许用户无损导出。
        m_exportBtn->setEnabled(true);
        return;
    }

    m_ok = true;
    m_decoder->setTempFileToDelete(m_tempPath);
    m_slider->setRange(0, int(qMax<qint64>(1, m_decoder->durationMs())));
    const QString backend = m_decoder->backend() == LiveVideoDecoder::Backend::MediaFoundation
                                ? tr("系统解码（Media Foundation）")
                                : tr("ffmpeg 逐帧兜底");
    m_stateLabel->setText(tr("%1 × %2 · %3 帧 / 秒 · %4 · %5")
                              .arg(m_decoder->frameSize().width())
                              .arg(m_decoder->frameSize().height())
                              .arg(QString::number(m_decoder->fps(), 'f', 1))
                              .arg(clockText(m_decoder->durationMs()), backend));
    m_timer->setInterval(int(qBound<qint64>(qint64(20), m_decoder->frameDurationMs(),
                                             qint64(100))));

    const QImage first = m_decoder->frameAtMs(0, &error);
    if (!first.isNull())
        applyFrame(first);
    else if (!error.isEmpty())
        m_stateLabel->setText(error);
    syncControls();
}

void LiveWindow::applyFrame(const QImage &frame)
{
    m_frame = frame;
    m_canvas->setFrame(frame);
    if (m_decoder) {
        const qint64 duration = qMax<qint64>(1, m_decoder->durationMs());
        m_slider->blockSignals(true);
        m_slider->setValue(int(qBound<qint64>(0, m_decoder->currentTimeMs(), duration)));
        m_slider->blockSignals(false);
        m_timeLabel->setText(QStringLiteral("%1 / %2")
                                 .arg(clockText(m_decoder->currentTimeMs()),
                                      clockText(m_decoder->durationMs())));
    }
}

void LiveWindow::syncControls()
{
    m_playBtn->setText(m_playing ? tr("暂停") : tr("播放"));
    const bool usable = m_ok && m_decoder && m_decoder->isOpen();
    m_prevBtn->setEnabled(usable);
    m_nextBtn->setEnabled(usable);
    m_playBtn->setEnabled(usable);
    m_saveBtn->setEnabled(usable && !m_frame.isNull());
}

void LiveWindow::togglePlay()
{
    if (!m_ok || !m_decoder || !m_decoder->isOpen())
        return;
    m_playing = !m_playing;
    if (m_playing) {
        m_timer->start();
    } else {
        m_timer->stop();
    }
    syncControls();
}

void LiveWindow::seekTo(qint64 ms)
{
    if (!m_ok || !m_decoder || !m_decoder->isOpen())
        return;
    QString error;
    const QImage frame = m_decoder->frameAtMs(ms, &error);
    if (!frame.isNull()) {
        applyFrame(frame);
    } else if (!error.isEmpty()) {
        m_stateLabel->setText(error);
    }
}

void LiveWindow::step(int delta)
{
    if (!m_ok || !m_decoder || !m_decoder->isOpen())
        return;
    if (m_playing)
        togglePlay();
    QString error;
    const QImage frame = m_decoder->stepFrame(delta, &error);
    if (!frame.isNull()) {
        m_frameNo = qMax<qint64>(1, m_frameNo + delta);
        applyFrame(frame);
    } else if (!error.isEmpty()) {
        m_stateLabel->setText(error);
    }
}

QString LiveWindow::suggestedName(const QString &suffix) const
{
    const QFileInfo fi(m_info.path);
    const qint64 ms = m_decoder ? m_decoder->currentTimeMs() : 0;
    return QDir(fi.absolutePath())
        .filePath(QStringLiteral("%1_frame_%2.%3").arg(fi.completeBaseName()).arg(ms).arg(suffix));
}

void LiveWindow::saveCurrentFrame()
{
    if (m_frame.isNull()) {
        QMessageBox::warning(this, tr("没有可保存的画面"), tr("当前还没有解出任何一帧。"));
        return;
    }
    QString path = QFileDialog::getSaveFileName(
        this, tr("保存当前帧"), suggestedName(QStringLiteral("png")),
        tr("PNG 图片 (*.png);;JPEG 图片 (*.jpg *.jpeg)"));
    if (path.isEmpty())
        return;
    QFileInfo fi(path);
    if (fi.suffix().isEmpty())
        path += QStringLiteral(".png");
    const QString suffix = QFileInfo(path).suffix().toLower();
    const char *format = (suffix == QLatin1String("jpg") || suffix == QLatin1String("jpeg"))
                             ? "JPEG" : "PNG";
    if (!m_frame.save(path, format)) {
        QMessageBox::warning(this, tr("保存失败"),
                             tr("无法写入 %1（磁盘空间或权限不足）。")
                                 .arg(QDir::toNativeSeparators(path)));
        return;
    }
    m_stateLabel->setText(tr("已保存当前帧：%1").arg(QDir::toNativeSeparators(path)));
}

void LiveWindow::exportVideo()
{
    if (!m_info.live) {
        QMessageBox::warning(this, tr("无法导出"), tr("当前文件里没有可导出的动态视频。"));
        return;
    }
    const QString ext = (m_info.flavor == QLatin1String("livp")
                         || m_info.flavor == QLatin1String("apple-sidecar"))
                            ? QStringLiteral("mov")
                            : QStringLiteral("mp4");
    const QFileInfo fi(m_info.path);
    QString path = QFileDialog::getSaveFileName(
        this, tr("导出动态视频"),
        QDir(fi.absolutePath()).filePath(fi.completeBaseName() + QLatin1Char('.') + ext),
        tr("视频 (*.mp4);;QuickTime (*.mov)"));
    if (path.isEmpty())
        return;
    if (QFileInfo(path).suffix().isEmpty())
        path += QLatin1Char('.') + ext;

    QApplication::setOverrideCursor(Qt::WaitCursor);
    QString error;
    const bool ok = LivePhoto::extractVideoToFile(m_info, path, &error);
    QApplication::restoreOverrideCursor();
    if (!ok) {
        QMessageBox::warning(this, tr("导出失败"), error);
        return;
    }
    m_stateLabel->setText(tr("已导出原始视频：%1").arg(QDir::toNativeSeparators(path)));
    QMessageBox::information(this, tr("已导出"),
                             tr("原始动态视频已无损导出到：\n%1")
                                 .arg(QDir::toNativeSeparators(path)));
}

bool LiveWindow::probeFrame(qint64 ms, const QString &pngPath, QString *report)
{
    if (!m_ok || !m_decoder || !m_decoder->isOpen())
        return false;
    QString error;
    const QImage frame = m_decoder->frameAtMs(ms, &error);
    if (frame.isNull())
        return false;
    if (!pngPath.isEmpty() && !frame.save(pngPath, "PNG"))
        return false;
    if (report) {
        *report = QStringLiteral("size=%1x%2 duration=%3 fps=%4 frame_ms=%5 backend=%6")
                      .arg(m_decoder->frameSize().width())
                      .arg(m_decoder->frameSize().height())
                      .arg(m_decoder->durationMs())
                      .arg(m_decoder->fps(), 0, 'f', 2)
                      .arg(m_decoder->currentTimeMs())
                      .arg(m_decoder->backend() == LiveVideoDecoder::Backend::MediaFoundation
                               ? QStringLiteral("mf") : QStringLiteral("ffmpeg"));
    }
    return true;
}

void LiveWindow::keyPressEvent(QKeyEvent *event)
{
    switch (event->key()) {
    case Qt::Key_Space:
        togglePlay();
        event->accept();
        return;
    case Qt::Key_Left:
        step(-1);
        event->accept();
        return;
    case Qt::Key_Right:
        step(1);
        event->accept();
        return;
    default:
        break;
    }
    if (event->text() == QLatin1String(",")) {
        step(-1);
        event->accept();
        return;
    }
    if (event->text() == QLatin1String(".")) {
        step(1);
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void LiveWindow::closeEvent(QCloseEvent *event)
{
    if (m_timer)
        m_timer->stop();
    m_playing = false;
    // 句柄与临时文件必须在这里立刻释放：原图片随后要能被删除 / 重命名。
    if (m_decoder)
        m_decoder->close();
    if (!m_tempPath.isEmpty()) {
        QFile::remove(m_tempPath);
        m_tempPath.clear();
    }
    QWidget::closeEvent(event);
}
