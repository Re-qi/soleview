#pragma once

#include "LivePhotoMetadata.h"

#include <QImage>
#include <QString>
#include <QWidget>

class LiveVideoDecoder;
class QCheckBox;
class QLabel;
class QPushButton;
class QSlider;
class QTimer;
class LiveVideoCanvas;

// 实况照片播放器窗口（B1 / Issue #12，独立进程 soleview-live）。
// ---------------------------------------------------------------------------
// 只负责「播放 + 逐帧选存 + 导出原始视频」，不读写 SoleView 配置、不修改原图。
// 首版默认静音：不解码音轨，专注画面与逐帧选存，不会突然外放。
// 关闭即退出：解码器句柄与临时视频文件都在 closeEvent 里立刻释放，原图片随后
// 可以立即删除或重命名。
class LiveWindow : public QWidget
{
    Q_OBJECT
public:
    explicit LiveWindow(const LivePhoto::Info &info, QWidget *parent = nullptr);
    ~LiveWindow() override;

    bool ok() const { return m_ok; }
    QString errorText() const { return m_error; }

    // 验收探针：定位到指定毫秒并解出该帧，可顺手存 PNG；report 里写尺寸/时长/帧率。
    bool probeFrame(qint64 ms, const QString &pngPath, QString *report);

protected:
    void keyPressEvent(QKeyEvent *event) override;
    void closeEvent(QCloseEvent *event) override;

private:
    void buildUi();
    void prepareVideo();
    void applyFrame(const QImage &frame);
    void syncControls();
    void togglePlay();
    void seekTo(qint64 ms);
    void step(int delta);
    void saveCurrentFrame();
    void exportVideo();
    QString suggestedName(const QString &suffix) const;

    LivePhoto::Info m_info;
    LiveVideoDecoder *m_decoder = nullptr;
    QString m_tempPath;
    QString m_error;
    QImage m_frame;
    qint64 m_frameNo = 1;
    bool m_ok = false;
    bool m_playing = false;
    bool m_loop = true;

    LiveVideoCanvas *m_canvas = nullptr;
    QPushButton *m_playBtn = nullptr;
    QPushButton *m_prevBtn = nullptr;
    QPushButton *m_nextBtn = nullptr;
    QPushButton *m_saveBtn = nullptr;
    QPushButton *m_exportBtn = nullptr;
    QCheckBox *m_loopBox = nullptr;
    QSlider *m_slider = nullptr;
    QLabel *m_timeLabel = nullptr;
    QLabel *m_stateLabel = nullptr;
    QTimer *m_timer = nullptr;
};
