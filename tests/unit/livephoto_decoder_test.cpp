// 实况视频解码器单测（B1 / Issue #12，soleview-live 专属组件）。
// ---------------------------------------------------------------------------
// 在 QTemporaryDir 里用系统 ffmpeg 生成一段 0.5 秒、64x64、10fps 的 H.264 MP4，
// 验证 LiveVideoDecoder 能打开、读出尺寸/时长/帧率、解出首帧与 seek 帧、保存 PNG，
// 以及**关闭后能立刻删除源文件**（零句柄泄漏；Windows 上文件被占用就会删不掉）。
// 系统没有 ffmpeg 时跳过编码素材，仅打印 skip 并返回成功。
#include "LiveVideoDecoder.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <cstdio>

static int g_failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

#define CHECK_MSG(cond, msg) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s (%s)\n", __FILE__, __LINE__, #cond, \
                         qPrintable(QString(msg))); \
        } \
    } while (0)

namespace {

bool runFfmpeg(const QString &exe, const QStringList &args, int timeoutMs = 30000)
{
    QProcess p;
    p.start(exe, args);
    if (!p.waitForFinished(timeoutMs)) {
        p.kill();
        p.waitForFinished(3000);
        return false;
    }
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        const QString err = QString::fromUtf8(p.readAllStandardError());
        std::fprintf(stderr, "ffmpeg failed: %s\n", qPrintable(err.left(400)));
        return false;
    }
    return true;
}

QString makeSampleMp4(const QString &path)
{
    const QString exe = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (exe.isEmpty())
        return {};

    const QStringList base = { QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"),
                               QStringLiteral("error"), QStringLiteral("-y"),
                               QStringLiteral("-f"), QStringLiteral("lavfi"),
                               QStringLiteral("-i"),
                               QStringLiteral("testsrc2=size=64x64:rate=10:duration=0.5"),
                               QStringLiteral("-frames:v"), QStringLiteral("5"),
                               QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p") };
    // 优先 H.264；本机 ffmpeg 不带 libx264 时退 MPEG-4 Part 2（MF 亦能解）。
    QStringList h264 = base;
    h264 << QStringLiteral("-c:v") << QStringLiteral("libx264") << path;
    if (runFfmpeg(exe, h264))
        return exe;

    QStringList mpeg4 = base;
    mpeg4 << QStringLiteral("-c:v") << QStringLiteral("mpeg4") << path;
    if (runFfmpeg(exe, mpeg4))
        return exe;
    return {};
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    CHECK(dir.isValid());
    if (!dir.isValid())
        return 1;

    const QString mp4 = dir.filePath(QStringLiteral("sample.mp4"));
    if (makeSampleMp4(mp4).isEmpty()) {
        std::printf("livephoto-decoder.pure: SKIP（本机无 ffmpeg，未生成样本）\n");
        return 0;
    }
    CHECK(QFileInfo(mp4).size() > 0);

    LiveVideoDecoder decoder;
    QString error;
    const bool opened = decoder.open(mp4, &error);
    CHECK_MSG(opened, error);
    if (!opened) {
        std::printf("livephoto-decoder.pure: FAIL (%d)\n", g_failures);
        return 1;
    }

    CHECK(decoder.isOpen());
    CHECK(decoder.frameSize() == QSize(64, 64));
    // 0.5 秒样本：允许编码器/容器把时长写在 400..700ms 之间。
    CHECK(decoder.durationMs() >= 400);
    CHECK(decoder.durationMs() <= 700);
    CHECK(decoder.fps() > 5.0 && decoder.fps() < 20.0);

    // 首帧：尺寸必须与声明的帧尺寸一致。
    bool atEnd = false;
    const QImage first = decoder.nextFrame(&atEnd, &error);
    CHECK_MSG(!first.isNull(), error);
    CHECK(first.size() == QSize(64, 64));
    CHECK(!atEnd);

    // seek 到 300ms 再解一帧：时间戳应落在附近（同一帧的 keyframe 精度）。
    const QImage seeked = decoder.frameAtMs(300, &error);
    CHECK_MSG(!seeked.isNull(), error);
    CHECK(seeked.size() == QSize(64, 64));
    CHECK(decoder.currentTimeMs() >= 200 && decoder.currentTimeMs() <= 420);

    // 逐帧步进：上一帧应回到更早的时间戳。
    const qint64 before = decoder.currentTimeMs();
    const QImage prev = decoder.stepFrame(-1, &error);
    CHECK(!prev.isNull());
    CHECK(decoder.currentTimeMs() < before);

    // 保存当前帧 PNG（组件「保存当前帧…」同一条 QImage::save 路径）。
    const QString png = dir.filePath(QStringLiteral("frame.png"));
    CHECK(prev.save(png, "PNG"));
    CHECK(QFileInfo(png).size() > 0);

    // 关键红线：close() 之后解码器不得再持有源文件句柄，文件必须立刻可删。
    decoder.close();
    CHECK(!decoder.isOpen());
    const bool removed = QFile::remove(mp4);
    CHECK_MSG(removed, QStringLiteral("close() 后源文件仍被占用，QFile::remove 失败"));

    if (g_failures == 0) {
        std::printf("livephoto-decoder.pure: PASS\n");
        return 0;
    }
    std::printf("livephoto-decoder.pure: FAIL (%d)\n", g_failures);
    return 1;
}
