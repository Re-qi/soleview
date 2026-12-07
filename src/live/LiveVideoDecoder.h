#pragma once

#include <QImage>
#include <QSize>
#include <QString>
#include <QTemporaryDir>

// 实况视频只读解码器（B1 / Issue #12，soleview-live 专属）。
// ---------------------------------------------------------------------------
// 优先 Windows Media Foundation（系统自带导入库 mfplat / mfreadwrite / mfuuid，
// 零新增 DLL）：把视频解成 RGB32 的 QImage，读出分辨率 / 时长 / 帧率，支持按
// 时间戳 seek 与逐帧步进。
//
// 兜底：MF 打不开（最常见原因是系统未安装 HEVC 视频扩展，.mov/HEVC 直接报错）
// 时探测 PATH 里的 ffmpeg.exe 做逐帧抽取；两者都不可用就返回清晰的中文原因，
// 由窗口提示改用「导出动态视频…」，绝不崩溃、不黑屏卡死。
//
// 句柄纪律：close() 与析构必须立刻释放 IMFSourceReader、配对 MFShutdown /
// CoUninitialize，并删除自己创建的临时视频文件——关闭窗口后原图片要能被立即
// 删除或重命名（Windows 上文件还被占着就会失败）。
class LiveVideoDecoder
{
public:
    enum class Backend {
        None = 0,
        MediaFoundation,
        Ffmpeg,
    };

    LiveVideoDecoder();
    ~LiveVideoDecoder();
    LiveVideoDecoder(const LiveVideoDecoder &) = delete;
    LiveVideoDecoder &operator=(const LiveVideoDecoder &) = delete;

    bool open(const QString &videoPath, QString *error = nullptr);
    void close();
    bool isOpen() const { return m_backend != Backend::None; }
    Backend backend() const { return m_backend; }

    QSize frameSize() const { return m_frameSize; }
    qint64 durationMs() const { return m_durationMs; }
    double fps() const { return m_fps; }
    qint64 frameDurationMs() const;

    // 顺序读下一帧（播放）。到尾部返回空图并置 atEnd。
    QImage nextFrame(bool *atEnd = nullptr, QString *error = nullptr);
    // 定位到指定时间戳并读出该帧。
    QImage frameAtMs(qint64 ms, QString *error = nullptr);
    // 按帧步进（delta=+1 下一帧 / -1 上一帧），返回目标帧。
    QImage stepFrame(int delta, QString *error = nullptr);

    qint64 currentTimeMs() const { return m_currentMs; }

    // 登记「本解码器自己产生的临时视频文件」：close / 析构时删除。
    void setTempFileToDelete(const QString &path);

private:
    struct MfState;
    bool openMf(const QString &path, QString *error);
    bool openFfmpeg(const QString &path, QString *error);
    QImage readMf(qint64 seekMs, bool doSeek, QString *error, bool *atEnd);
    // 只读一帧（不移动、不 seek）：供 frameAt / stepFrame 的顺序挑选使用。
    QImage readMfSample(qint64 *tsOut, bool *atEnd, QString *error);
    QImage seekByReopen(qint64 targetMs, QString *error);
    QImage readFfmpeg(qint64 ms, QString *error);
    void releaseMf();

    Backend m_backend = Backend::None;
    MfState *m_mf = nullptr;
    QString m_path;
    QString m_tempVideo;
    QString m_ffmpeg;
    QTemporaryDir m_ffTemp;
    QSize m_frameSize;
    qint64 m_durationMs = 0;
    double m_fps = 25.0;
    qint64 m_currentMs = 0;
};
