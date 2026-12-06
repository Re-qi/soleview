// ImageCache 行为测试（issue #39：缓存失效、旧结果丢弃、异步交付、淘汰边界）。
//
// 纪律：
//   - 离屏 QApplication，不起真实 MainWindow / 真窗口流程；
//   - 素材运行时用 QImage 生成后 save 到 QTemporaryDir，跑完自动清理，不新增仓库
//     二进制 fixture，不硬编码 E:\ 绝对路径；
//   - 不引入 Qt6::Test / QSignalSpy（仓里没有任何 target 链 Qt6::Test）；信号捕获
//     走 lambda + QEventLoop + QTimer 超时判失败，不许 sleep 死等；
//   - 不往 Config 写值：配置路径重定向到临时 ini，失效断言走磁盘 mtime/size 主路径；
//   - 用例确定性、单进程可重跑。
#include "Config.h"
#include "ImageCanvas.h"
#include "ImageCache.h"
#include "BootPreloader.h"
#include "LoadError.h"
#include "PerfProbe.h"
#include "RawImageLoader.h"
#include "TileRowPump.h"

#include <QApplication>
#include <QColorSpace>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageIOHandler>
#include <QImageReader>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>

#include <cmath>
#include <cstdio>
#include <limits>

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
            std::fprintf(stderr, "FAIL %s:%d: %s (%s)\n", __FILE__, __LINE__, #cond, msg); \
        } \
    } while (0)

namespace {

// 泵事件直到 predicate() 为真或超时（默认 5s）。超时判失败并打印，不靠 sleep。
// 注意：缓存命中/预读入缓存这类状态变化不发信号，所以用 20ms 周期 tick 周期性
// 重查断言；信号到达也会立即重查。不许用 QThread::sleep 死等。
template <class Pred>
bool waitUntil(ImageCache &cache, Pred pred, int timeoutMs = 5000)
{
    if (pred()) {
        return true;
    }
    QEventLoop loop;
    QTimer tick;
    tick.setInterval(20);
    QTimer deadline;
    deadline.setSingleShot(true);
    bool timedOut = false;
    QObject::connect(&deadline, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        loop.quit();
    });
    QObject::connect(&tick, &QTimer::timeout, &loop, [&]() {
        if (pred()) {
            loop.quit();
        }
    });
    QObject::connect(&cache, &ImageCache::fullReady, &loop, [&]() {
        if (pred()) {
            loop.quit();
        }
    });
    QObject::connect(&cache, &ImageCache::thumbnailReady, &loop, [&]() {
        if (pred()) {
            loop.quit();
        }
    });
    tick.start();
    deadline.start(timeoutMs);
    loop.exec();
    tick.stop();
    deadline.stop();
    if (timedOut) {
        std::fprintf(stderr, "FAIL: waitUntil 超时 %dms\n", timeoutMs);
        return false;
    }
    return pred();
}

// 在临时目录生成一张纯色 PNG，返回绝对路径。
QString writePng(const QTemporaryDir &dir, const QString &fileName,
                 const QSize &size, Qt::GlobalColor color)
{
    QImage img(size, QImage::Format_RGB32);
    img.fill(color);
    const QString path = dir.filePath(fileName);
    if (!img.save(path, "PNG")) {
        CHECK_MSG(false, "素材 PNG 保存失败");
    }
    return path;
}

// 一次解码的持久收集器：fullReady / thumbnailReady 落屏记录。
struct Collector {
    QStringList fullPaths;
    QList<QSize> fullSizes;
    QString thumbPath;
    QImage thumbImage;

    void attach(ImageCache &cache)
    {
        QObject::connect(&cache, &ImageCache::fullReady, &cache,
                         [this](const QString &p, const QImage &img, bool) {
                             fullPaths.append(p);
                             fullSizes.append(img.size());
                         });
        QObject::connect(&cache, &ImageCache::thumbnailReady, &cache,
                          [this](const QString &p, const QImage &img) {
                              thumbPath = p;
                              thumbImage = img;
                          });
    }
};

// 泵事件固定一段时间（等待后台 worker 收尾，不阻塞 GUI 线程里的信号投递）。
void pump(int ms)
{
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    timer.start(ms);
    loop.exec();
}

// 反复尝试消费预解码结果，直到命中或超时。
bool waitTake(const QString &path, QImage *out, int timeoutMs = 3000)
{
    bool got = false;
    QEventLoop loop;
    QTimer tick;
    QTimer deadline;
    deadline.setSingleShot(true);
    QObject::connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(&tick, &QTimer::timeout, &loop, [&]() {
        got = BootPreloader::take(path, out);
        if (got) {
            loop.quit();
        }
    });
    tick.start(10);
    deadline.start(timeoutMs);
    loop.exec();
    tick.stop();
    deadline.stop();
    return got;
}

// PerfProbe 打点计数：用来证明预解码命中时没有二次 decode-start/decode-full。
int countPerfMarks(const QString &logPath, const QByteArray &stage)
{
    QFile f(logPath);
    if (!f.open(QIODevice::ReadOnly)) {
        return 0;
    }
    const QByteArray tag = QByteArray(",") + stage + ",";
    int n = 0;
    while (!f.atEnd()) {
        if (f.readLine().contains(tag)) {
            ++n;
        }
    }
    return n;
}

// 手写一张只有头部、像素数据极少的 TIFF：声明 32768×32768（1-bit），
// QImageReader::size() 能读出尺寸，但测试路径不会真的 read() 这张图。
// 用来验证 DecodeLimits 在预解码前就把门限外的图拦下，不申请内存。
QString writeOversizeTiff(const QTemporaryDir &dir, const QString &name)
{
    const QString path = dir.filePath(name);
    QFile f(path);
    CHECK_MSG(f.open(QIODevice::WriteOnly), "超大 TIFF 素材保存失败");
    auto u16 = [&f](quint16 v) {
        const char b[2] = { char(v & 0xFF), char((v >> 8) & 0xFF) };
        f.write(b, 2);
    };
    auto u32 = [&f](quint32 v) {
        const char b[4] = { char(v & 0xFF), char((v >> 8) & 0xFF),
                            char((v >> 16) & 0xFF), char((v >> 24) & 0xFF) };
        f.write(b, 4);
    };
    auto shortTag = [&](quint16 tag, quint16 value) {
        u16(tag); u16(3); u32(1); u16(value); u16(0);
    };
    auto longTag = [&](quint16 tag, quint32 value) {
        u16(tag); u16(4); u32(1); u32(value);
    };

    const quint32 ifdOffset = 8;
    const quint32 dataOffset = ifdOffset + 2 + 9 * 12 + 4;
    f.write("II", 2);
    u16(42);
    u32(ifdOffset);
    u16(9);
    longTag(256, 32768);          // ImageWidth
    longTag(257, 32768);          // ImageLength
    shortTag(258, 1);             // BitsPerSample
    shortTag(259, 1);             // Compression = none
    shortTag(262, 1);             // BlackIsZero
    longTag(273, dataOffset);     // StripOffsets
    shortTag(277, 1);             // SamplesPerPixel
    longTag(278, 1);              // RowsPerStrip
    longTag(279, 4096);           // StripByteCounts
    u32(0);                       // next IFD
    f.write(QByteArray(4096, char(0xFF)));
    f.close();
    return path;
}

// 手写一张最小可解码的 8bit RGB 单条带 TIFF（未压缩），供 #25 P2-1 的
// 「小图保留预解 / 大图跳过预解」用例使用；不依赖 qtiff 插件或 libtiff 写入。
QString writeStripTiffRgb(const QTemporaryDir &dir, const QString &name, int w, int h)
{
    const QString path = dir.filePath(name);
    QFile f(path);
    CHECK_MSG(f.open(QIODevice::WriteOnly), "TIFF 素材保存失败");
    auto u16 = [&f](quint16 v) {
        const char b[2] = { char(v & 0xFF), char((v >> 8) & 0xFF) };
        f.write(b, 2);
    };
    auto u32 = [&f](quint32 v) {
        const char b[4] = { char(v & 0xFF), char((v >> 8) & 0xFF),
                            char((v >> 16) & 0xFF), char((v >> 24) & 0xFF) };
        f.write(b, 4);
    };
    auto shortTag = [&](quint16 tag, quint16 value) {
        u16(tag); u16(3); u32(1); u16(value); u16(0);
    };
    auto longTag = [&](quint16 tag, quint32 value) {
        u16(tag); u16(4); u32(1); u32(value);
    };

    const quint32 ifdOffset = 8;
    const quint32 bitsOffset = ifdOffset + 2 + 10 * 12 + 4;   // 10 entries
    const quint32 pixelOffset = bitsOffset + 3 * 2;            // BitsPerSample[3]
    const quint32 pixelBytes = quint32(w) * quint32(h) * 3u;

    f.write("II", 2);
    u16(42);
    u32(ifdOffset);
    u16(10);
    longTag(256, quint32(w));         // ImageWidth
    longTag(257, quint32(h));         // ImageLength
    u16(258); u16(3); u32(3); u32(bitsOffset);   // BitsPerSample = {8,8,8}
    shortTag(259, 1);                 // Compression = none
    shortTag(262, 2);                 // Photometric = RGB
    longTag(273, pixelOffset);        // StripOffsets
    shortTag(277, 3);                 // SamplesPerPixel = 3
    longTag(278, quint32(h));         // RowsPerStrip = height（单条带）
    longTag(279, pixelBytes);         // StripByteCounts
    shortTag(284, 1);                 // PlanarConfig = contiguous
    u32(0);                           // next IFD
    u16(8); u16(8); u16(8);           // BitsPerSample 数组
    f.write(QByteArray(int(pixelBytes), char(0x40)));
    f.close();
    return path;
}

// 普通 TIFF：先用 writeStripTiffRgb 生成一张合法的 160×120，再往尾部填 2MB
// 垃圾，模拟「文件 >1MB 但 QImageReader 只解出小图」——旧的短边<200 启发式
// 会误判成 RAW 内嵌预览，新的两阶段守卫必须靠 LibRaw 实证把它挡下。
QString writePaddedSmallTiff(const QTemporaryDir &dir, const QString &name)
{
    const QString path = writeStripTiffRgb(dir, name, 160, 120);
    QFile f(path);
    CHECK_MSG(f.open(QIODevice::Append), "填充普通 TIFF 失败");
    CHECK(f.write(QByteArray(2 * 1024 * 1024, char(0))) == 2 * 1024 * 1024);
    f.close();
    return path;
}

// 多页 TIFF：IFD0=160×120（小页 0），IFD1=200×150，尾部再填 2MB。
// QImageReader 报的 size() 是小页 0，文件却 >1MB；LibRaw 认不出这是相机
// RAW 容器，守卫必须 false，绝不能回落 loadRawImage。
QString writeMultiPageTiff(const QTemporaryDir &dir, const QString &name)
{
    const QString path = dir.filePath(name);
    QFile f(path);
    CHECK_MSG(f.open(QIODevice::WriteOnly), "多页 TIFF 素材保存失败");
    auto u16 = [&f](quint16 v) {
        const char b[2] = { char(v & 0xFF), char((v >> 8) & 0xFF) };
        f.write(b, 2);
    };
    auto u32 = [&f](quint32 v) {
        const char b[4] = { char(v & 0xFF), char((v >> 8) & 0xFF),
                            char((v >> 16) & 0xFF), char((v >> 24) & 0xFF) };
        f.write(b, 4);
    };
    auto shortTag = [&](quint16 tag, quint16 value) {
        u16(tag); u16(3); u32(1); u16(value); u16(0);
    };
    auto longTag = [&](quint16 tag, quint32 value) {
        u16(tag); u16(4); u32(1); u32(value);
    };

    const int w0 = 160, h0 = 120, w1 = 200, h1 = 150;
    const quint32 ifd0 = 8;
    const quint32 ifd1 = ifd0 + 2 + 10 * 12 + 4;
    const quint32 bits0 = ifd1 + 2 + 10 * 12 + 4;
    const quint32 bits1 = bits0 + 6;
    const quint32 px0 = bits1 + 6;
    const quint32 px0Bytes = quint32(w0 * h0 * 3);
    const quint32 px1 = px0 + px0Bytes;
    const quint32 px1Bytes = quint32(w1 * h1 * 3);

    auto writeIfd = [&](int w, int h, quint32 bitsOff, quint32 pxOff,
                        quint32 pxBytes, quint32 next) {
        u16(10);
        longTag(256, quint32(w));
        longTag(257, quint32(h));
        u16(258); u16(3); u32(3); u32(bitsOff);   // BitsPerSample[3]
        shortTag(259, 1);                        // 未压缩
        shortTag(262, 2);                        // RGB
        longTag(273, pxOff);
        shortTag(277, 3);
        longTag(278, quint32(h));
        longTag(279, pxBytes);
        shortTag(284, 1);                        // contiguous
        u32(next);
    };

    f.write("II", 2);
    u16(42);
    u32(ifd0);
    writeIfd(w0, h0, bits0, px0, px0Bytes, ifd1);
    writeIfd(w1, h1, bits1, px1, px1Bytes, 0);
    u16(8); u16(8); u16(8);
    u16(8); u16(8); u16(8);
    f.write(QByteArray(int(px0Bytes), char(0x40)));
    f.write(QByteArray(int(px1Bytes), char(0x80)));
    f.write(QByteArray(2 * 1024 * 1024, char(0)));
    f.close();
    return path;
}

} // namespace

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen"));

    QTemporaryDir tmp;
    CHECK_MSG(tmp.isValid(), "QTemporaryDir 创建失败");
    // 配置重定向到临时 ini：ImageCache 构造时会读 Config::instance()，不得碰本机真实 config。
    qputenv("SOLEVIEW_CONFIG_PATH", tmp.filePath(QStringLiteral("imagecache-test.ini")).toLocal8Bit());
    // #40：PerfProbe 打点落到临时文件，用于断言预解码命中时没有二次全量解码。
    const QString perfLog = tmp.filePath(QStringLiteral("imagecache-perf.csv"));
    qputenv("SOLEVIEW_PERF_LOG", perfLog.toLocal8Bit());

    QApplication app(argc, argv);

    // —— 用例 1：异步交付（路径/尺寸正确）+ 命中/未命中计数 + pending/idle 读数 ——
    {
        ImageCache cache;
        Collector col;
        col.attach(cache);

        const QString a = writePng(tmp, QStringLiteral("a.png"), QSize(32, 20), Qt::red);
        CHECK(!cache.isFullPending(a));
        CHECK(cache.isIdle());

        const int missesBefore = cache.cacheMisses();
        const int hitsBefore = cache.cacheHits();
        cache.requestFull(a, QSize(), false);
        // 请求已入队/在飞：pending 为真、非空闲。
        CHECK(cache.isFullPending(a));
        CHECK(!cache.isIdle());

        const bool arrived = waitUntil(cache, [&]() { return col.fullPaths.contains(a); });
        CHECK_MSG(arrived, "等待 a 的 fullReady 超时");
        CHECK(col.fullPaths.last() == a);
        CHECK(col.fullSizes.last() == QSize(32, 20));
        CHECK(!cache.cachedFull(a).isNull());
        CHECK(cache.cacheFresh(a));
        CHECK(cache.cacheMisses() == missesBefore + 1);
        CHECK(cache.cacheHits() == hitsBefore);
        CHECK(!cache.isFullPending(a));
        CHECK(cache.isIdle());

        // 二次请求空闲命中：直接同步上屏，命中计数 +1。
        cache.requestFull(a, QSize(), false);
        CHECK(cache.cacheHits() == hitsBefore + 1);
        CHECK(col.fullPaths.last() == a);
    }

    // —— 用例 2：磁盘覆盖（size/mtime 变化）缓存失效；removeFullEntry 后条目清空 ——
    {
        ImageCache cache;
        Collector col;
        col.attach(cache);

        const QString a = writePng(tmp, QStringLiteral("a.png"), QSize(32, 20), Qt::red);
        cache.requestFull(a, QSize(), false);
        CHECK_MSG(waitUntil(cache, [&]() { return col.fullPaths.contains(a); }), "等待 a 超时");
        CHECK(cache.cacheFresh(a));

        // 同名覆盖成另一尺寸/内容：字节数与修改时间都变。
        writePng(tmp, QStringLiteral("a.png"), QSize(40, 25), Qt::blue);
        CHECK(!cache.cacheFresh(a));
        CHECK(cache.cachedFull(a).isNull());

        // 重新请求取到的必须是新内容（新尺寸），旧帧不得沿用。
        col.fullPaths.clear();
        col.fullSizes.clear();
        cache.requestFull(a, QSize(), false);
        CHECK_MSG(waitUntil(cache, [&]() { return col.fullPaths.contains(a); }), "覆盖后等待 a 超时");
        CHECK(col.fullSizes.last() == QSize(40, 25));
        CHECK(cache.cacheFresh(a));
        CHECK(!cache.cachedFull(a).isNull());

        cache.removeFullEntry(a);
        CHECK(cache.cachedFull(a).isNull());
        CHECK(!cache.cacheFresh(a));
    }

    // —— 用例 3：旧结果丢弃——preempt A 后立刻 preempt B，最终上屏必须是 B ——
    {
        ImageCache cache;
        Collector col;
        col.attach(cache);

        const QString a = writePng(tmp, QStringLiteral("c3-a.png"), QSize(32, 20), Qt::red);
        const QString b = writePng(tmp, QStringLiteral("c3-b.png"), QSize(28, 16), Qt::green);

        // 两次显式跳转背靠背提交，中间不泵事件：A 进入旧代次，B 是当前代次。
        cache.requestFull(a, QSize(), true);
        cache.requestFull(b, QSize(), true);

        CHECK_MSG(waitUntil(cache, [&]() { return col.fullPaths.contains(b); }), "等待 b 超时");
        // 再泵到空闲：确保 A 的迟到结果无论是否回来都已走完回调。
        waitUntil(cache, [&]() { return cache.isIdle(); });

        CHECK(col.fullPaths.last() == b);
        CHECK(col.fullSizes.last() == QSize(28, 16));
        // B 一旦上屏，其后不得再出现 A（旧代次结果不许以当前代次身份上屏）。
        const int bIndex = col.fullPaths.indexOf(b);
        for (int i = bIndex + 1; i < col.fullPaths.size(); ++i) {
            CHECK(col.fullPaths.at(i) != a);
        }
    }

    // —— 用例 4：forgetPath 作废后，旧内容不再进缓存；改文件再请求取到新内容 ——
    {
        ImageCache cache;
        Collector col;
        col.attach(cache);

        const QString c = writePng(tmp, QStringLiteral("c4.png"), QSize(24, 18), Qt::yellow);
        cache.requestFull(c, QSize(), false);
        CHECK_MSG(waitUntil(cache, [&]() { return col.fullPaths.contains(c); }), "等待 c 超时");
        CHECK(cache.cacheFresh(c));

        cache.forgetPath(c);
        CHECK(cache.cachedFull(c).isNull());
        CHECK(!cache.cacheFresh(c));

        // 覆盖成新尺寸后再请求：门限之后回来的新结果允许入缓存，旧文件内容不得回填。
        writePng(tmp, QStringLiteral("c4.png"), QSize(36, 22), Qt::cyan);
        col.fullPaths.clear();
        col.fullSizes.clear();
        cache.requestFull(c, QSize(), false);
        CHECK_MSG(waitUntil(cache, [&]() { return col.fullPaths.contains(c); }), "作废后等待 c 超时");
        CHECK(col.fullSizes.last() == QSize(36, 22));
        CHECK(cache.cacheFresh(c));
        CHECK(!cache.cachedFull(c).isNull());
    }

    // —— 用例 5：evictDirectory 按目录前缀淘汰全图条目，其他目录保留 ——
    {
        ImageCache cache;
        Collector col;
        col.attach(cache);

        const QString d1 = QDir(tmp.path()).filePath(QStringLiteral("dir1"));
        const QString d2 = QDir(tmp.path()).filePath(QStringLiteral("dir2"));
        QDir().mkpath(d1);
        QDir().mkpath(d2);
        const QString a1 = QDir(d1).filePath(QStringLiteral("a1.png"));
        const QString a2 = QDir(d2).filePath(QStringLiteral("a2.png"));
        {
            QImage img1(QSize(30, 20), QImage::Format_RGB32);
            img1.fill(Qt::red);
            img1.save(a1, "PNG");
            QImage img2(QSize(30, 20), QImage::Format_RGB32);
            img2.fill(Qt::green);
            img2.save(a2, "PNG");
        }

        // S2.5 起两次背靠背 requestFull 会被判为「高频连按」进入 Latest-Wins（§4.3），
        // 先请求的那张会被取消；本用例只验 evictDirectory，与翻页节奏无关，故改为
        // 逐张请求、逐张等入缓存，避免把「目录淘汰」的断言搅进连按语义里。
        cache.requestFull(a1, QSize(), false);
        CHECK_MSG(waitUntil(cache, [&]() { return !cache.cachedFull(a1).isNull(); }),
                  "等待 a1 超时");
        cache.requestFull(a2, QSize(), false);
        CHECK_MSG(waitUntil(cache, [&]() { return !cache.cachedFull(a2).isNull(); }),
                  "等待 a2 超时");
        CHECK(!cache.cachedFull(a1).isNull());
        CHECK(!cache.cachedFull(a2).isNull());

        cache.evictDirectory(d1);
        CHECK(cache.cachedFull(a1).isNull());
        CHECK(!cache.cachedFull(a2).isNull());
    }

    // —— 用例 5.5（#53）：invalidateDirectory 只作废缓存，绝不取消在飞解码 ——
    // 目录监视事件用它：无关文件变化不能把当前图在飞的解码掐掉（清单未变时重扫
    // 会早退，掐掉就再也没人补请求，画面永远停住）。
    {
        ImageCache cache;
        Collector col;
        col.attach(cache);

        const QString d53 = QDir(tmp.path()).filePath(QStringLiteral("dir53"));
        CHECK(QDir().mkpath(d53));
        const QString big53 = QDir(d53).filePath(QStringLiteral("big53.png"));
        {
            QImage img(1600, 1600, QImage::Format_RGB32);
            img.fill(Qt::darkCyan);
            CHECK(img.save(big53, "PNG"));
        }
        cache.requestFull(big53, QSize(), false);
        CHECK_MSG(cache.isFullPending(big53), "requestFull 后应处于待解/在飞");
        // 只清缓存：在飞任务必须照常完成并上屏（evictDirectory 会把它取消）。
        cache.invalidateDirectory(d53);
        CHECK_MSG(waitUntil(cache, [&]() { return col.fullPaths.contains(big53); }),
                  "invalidateDirectory 不应取消在飞解码");
        CHECK(!cache.cachedFull(big53).isNull());
        // 缓存已就绪后再作废：条目被清掉，下次请求重新解码。
        cache.invalidateDirectory(d53);
        CHECK(cache.cachedFull(big53).isNull());
    }

    // —— 用例 6：clearFull 只清全图，缩略图缓存保留 ——
    {
        ImageCache cache;
        Collector col;
        col.attach(cache);

        const QString e = writePng(tmp, QStringLiteral("c6.png"), QSize(26, 18), Qt::magenta);
        cache.requestFull(e, QSize(), false);
        CHECK_MSG(waitUntil(cache, [&]() { return col.fullPaths.contains(e); }), "等待 e 超时");
        CHECK(!cache.cachedFull(e).isNull());

        cache.requestThumbnail(e, QSize(16, 16), ImageCache::ThumbPriority::Prefetch);
        CHECK_MSG(waitUntil(cache, [&]() { return !col.thumbImage.isNull(); }), "等待缩略图超时");

        cache.clearFull();
        CHECK(cache.cachedFull(e).isNull());
        CHECK(!cache.cacheFresh(e));

        // 缩略图 L2 仍在：再次请求在调用栈内同步回发（不再走解码线程）。
        col.thumbImage = QImage();
        cache.requestThumbnail(e, QSize(16, 16), ImageCache::ThumbPriority::Prefetch);
        CHECK(!col.thumbImage.isNull());
        CHECK(col.thumbPath == e);
    }

    // —— 用例 7：setFullCacheLimit 立即生效，边界钳制 64..4096 ——
    {
        ImageCache cache;
        cache.setFullCacheLimit(1);
        CHECK(cache.fullCacheLimitMb() == 64);      // 下限钳制
        cache.setFullCacheLimit(4096);
        CHECK(cache.fullCacheLimitMb() == 4096);    // 上限钳制
        cache.setFullCacheLimit(128);
        CHECK(cache.fullCacheLimitMb() == 128);     // 运行态立即改水位
    }

    // —— 用例 8：preload 只填缓存不上屏；preloadStarts 读数在启动后 +1 ——
    {
        ImageCache cache;
        Collector col;
        col.attach(cache);

        const QString p = writePng(tmp, QStringLiteral("c8.png"), QSize(22, 16), Qt::darkGray);
        const int startsBefore = cache.preloadStarts();
        cache.preload(p);
        CHECK(cache.preloadStarts() == startsBefore + 1);

        const bool preloaded = waitUntil(cache, [&]() { return !cache.cachedFull(p).isNull(); });
        CHECK_MSG(preloaded, "等待预读入缓存超时");
        CHECK(cache.cacheFresh(p));
        CHECK(cache.isIdle());
        // 预读不发 fullReady。
        CHECK(col.fullPaths.isEmpty());
    }

    // —— 用例 9：#40 take() 命中一次且只消费一次 ——
    {
        BootPreloader::reset();
        const QString p = writePng(tmp, QStringLiteral("boot-take.png"),
                                   QSize(28, 18), Qt::green);
        BootPreloader::start(p);
        QImage img;
        CHECK_MSG(waitTake(p, &img), "等待预解码 take 超时");
        CHECK(!img.isNull());
        CHECK(img.size() == QSize(28, 18));
        CHECK(!BootPreloader::take(p, &img));   // 结果只消费一次
    }

    // —— 用例 10：#40 选项不符作废（主线程快照 EV，worker 不读 QSettings）——
    {
        BootPreloader::reset();
        const QString p = writePng(tmp, QStringLiteral("boot-options.png"),
                                   QSize(20, 14), Qt::blue);
        BootPreloader::start(p);
        BootPreloader::Options wrong = BootPreloader::optionsFromConfig();
        wrong.hdrEv += 1.0f;
        QImage img;
        CHECK(!BootPreloader::takeBlocking(p, &img, 3000, wrong));
        // 作废后即便选项恢复，也不能再拿到这张旧帧。
        CHECK(!BootPreloader::takeBlocking(p, &img, 100, BootPreloader::optionsFromConfig()));
    }

    // —— 用例 11：#40 reset() 立即作废未消费结果 ——
    {
        BootPreloader::reset();
        const QString p = writePng(tmp, QStringLiteral("boot-reset.png"),
                                   QSize(18, 12), Qt::yellow);
        BootPreloader::start(p);
        BootPreloader::reset();
        QImage img;
        CHECK(!BootPreloader::takeBlocking(p, &img, 100, BootPreloader::optionsFromConfig()));
    }

    // —— 用例 12：#40 takeBlocking 超时 + 晚到结果丢弃 ——
    {
        BootPreloader::reset();
        const QString p = writePng(tmp, QStringLiteral("boot-timeout.png"),
                                   QSize(36, 24), Qt::cyan);
        qputenv("SOLEVIEW_BOOT_PRELOAD_DELAY_MS", "500");
        BootPreloader::start(p);
        QImage img;
        QElapsedTimer timer;
        timer.start();
        CHECK(!BootPreloader::takeBlocking(p, &img, 60, BootPreloader::optionsFromConfig()));
        CHECK(timer.elapsed() >= 40 && timer.elapsed() < 2000);
        pump(700);   // 让慢 worker 真正落地
        CHECK(!BootPreloader::takeBlocking(p, &img, 50, BootPreloader::optionsFromConfig()));
        qputenv("SOLEVIEW_BOOT_PRELOAD_DELAY_MS", "");
    }

    // —— 用例 13：#40 预解码命中后 ImageCache 不重复全量解码 ——
    {
        BootPreloader::reset();
        const QString p = writePng(tmp, QStringLiteral("boot-hit.png"),
                                   QSize(30, 20), Qt::magenta);
        const int startsBefore = countPerfMarks(perfLog, "decode-start");
        const int fullBefore = countPerfMarks(perfLog, "decode-full");
        BootPreloader::start(p);
        ImageCache cache;
        Collector col;
        col.attach(cache);
        cache.requestFull(p, QSize(30, 20), false);
        CHECK_MSG(waitUntil(cache, [&]() { return col.fullPaths.contains(p); }),
                  "等待预解码命中上屏超时");
        CHECK(cache.cacheFresh(p));
        CHECK(!cache.cachedFull(p).isNull());
        CHECK(countPerfMarks(perfLog, "decode-start") == startsBefore);
        CHECK(countPerfMarks(perfLog, "decode-full") == fullBefore);
    }

    // —— 用例 14：#40 超 DecodeLimits 门限不走预解码，前台仍按 TooLarge 拒绝 ——
    {
        BootPreloader::reset();
        const QString huge = writeOversizeTiff(tmp, QStringLiteral("boot-huge.tif"));
        CHECK(QImageReader(huge).size() == QSize(32768, 32768));
        BootPreloader::start(huge);
        QImage img;
        CHECK(!BootPreloader::takeBlocking(huge, &img, 200,
                                          BootPreloader::optionsFromConfig()));

        ImageCache cache;
        bool failed = false;
        LoadErrorCategory failedCat = LoadErrorCategory::None;
        QObject::connect(&cache, &ImageCache::loadFailed, &cache,
                         [&](const QString &path, const QString &, LoadErrorCategory cat) {
                             if (path == huge) {
                                 failed = true;
                                 failedCat = cat;
                             }
                         });
        cache.requestFull(huge, QSize(), false);   // 不生成预览，只验全量拒绝路径
        CHECK_MSG(waitUntil(cache, [&]() { return failed; }), "等待 TooLarge 拒绝超时");
        CHECK(failedCat == LoadErrorCategory::TooLarge);
    }

    // —— 用例 16：命令行反斜杠启动，前台正斜杠 take 命中且只消费一次 ——
    {
        BootPreloader::reset();
        const QString p = writePng(tmp, QStringLiteral("boot-native-take.png"),
                                   QSize(26, 17), Qt::green);
        const QString native = QDir::toNativeSeparators(p);
#ifdef Q_OS_WIN
        CHECK_MSG(native != p, "Windows 下 toNativeSeparators 应产生反斜杠路径");
#endif
        BootPreloader::start(native);
        QImage img;
        CHECK_MSG(waitTake(p, &img), "反斜杠启动后正斜杠路径 take 应命中");
        CHECK(!img.isNull());
        CHECK(img.size() == QSize(26, 17));
        CHECK(!BootPreloader::take(p, &img));   // 结果只消费一次
    }

    // —— 用例 17：反斜杠预解码被 requestFull 正斜杠路径直接命中，零二次全量解码 ——
    {
        BootPreloader::reset();
        const QString p = writePng(tmp, QStringLiteral("boot-native-hit.png"),
                                   QSize(30, 20), Qt::magenta);
        const int startsBefore = countPerfMarks(perfLog, "decode-start");
        const int fullBefore = countPerfMarks(perfLog, "decode-full");
        BootPreloader::start(QDir::toNativeSeparators(p));
        ImageCache cache;
        Collector col;
        col.attach(cache);
        cache.requestFull(p, QSize(30, 20), false);
        CHECK_MSG(waitUntil(cache, [&]() { return col.fullPaths.contains(p); }),
                  "等待反斜杠预解码命中上屏超时");
        CHECK(cache.cacheFresh(p));
        CHECK(!cache.cachedFull(p).isNull());
        CHECK(countPerfMarks(perfLog, "decode-start") == startsBefore);
        CHECK(countPerfMarks(perfLog, "decode-full") == fullBefore);
    }

    // —— 用例 18：takeBlocking / forget 在反斜杠、正斜杠、盘符大小写混用时命中与取消 ——
    {
        BootPreloader::reset();
        const QString p = writePng(tmp, QStringLiteral("boot-mixed-take.png"),
                                   QSize(24, 16), Qt::cyan);
        QString mixed = QDir::toNativeSeparators(p);
#ifdef Q_OS_WIN
        if (!mixed.isEmpty()) {
            mixed[0] = mixed.at(0).toLower();   // C:\... → c:\...
        }
#endif
        BootPreloader::start(mixed);
        QImage img;
        CHECK_MSG(BootPreloader::takeBlocking(p, &img, 3000,
                                              BootPreloader::optionsFromConfig()),
                  "盘符大小写 + 分隔符混用时 takeBlocking 应命中");
        CHECK(!img.isNull());
        CHECK(img.size() == QSize(24, 16));
    }
    {
        BootPreloader::reset();
        const QString p = writePng(tmp, QStringLiteral("boot-mixed-forget.png"),
                                   QSize(22, 14), Qt::darkYellow);
        BootPreloader::start(QDir::toNativeSeparators(p));
        BootPreloader::forget(p);   // 反斜杠启动、正斜杠取消
        QImage img;
        CHECK(!BootPreloader::take(p, &img));
        CHECK(!BootPreloader::takeBlocking(p, &img, 100,
                                           BootPreloader::optionsFromConfig()));
    }
    {
        BootPreloader::reset();
        const QString p = writePng(tmp, QStringLiteral("boot-mixed-forget2.png"),
                                   QSize(20, 12), Qt::darkMagenta);
        QString lower = p;
#ifdef Q_OS_WIN
        if (!lower.isEmpty()) {
            lower[0] = lower.at(0).toLower();   // C:/... → c:/...
        }
#endif
        BootPreloader::start(p);
        BootPreloader::forget(lower);   // 正斜杠启动、盘符小写取消
        QImage img;
        CHECK(!BootPreloader::take(p, &img));
    }

    // —— 用例 15：S1.5 连翻（deferFull=true）停手不补播中间旧图，最终仅交付末张 ——
    {
        ImageCache cache;
        Collector col;
        col.attach(cache);
        QStringList previewPaths;
        QObject::connect(&cache, &ImageCache::previewReady, &cache,
                         [&](const QString &p, const QImage &) { previewPaths.append(p); });

        QStringList imgs;
        for (int i = 0; i < 5; ++i) {
            QImage im(QSize(160, 120), QImage::Format_RGB32);
            im.fill(i % 2 == 0 ? Qt::red : Qt::blue);
            const QString p = tmp.filePath(QStringLiteral("rapid-%1.jpg").arg(i));
            CHECK_MSG(im.save(p, "JPEG"), "连翻测试 JPEG 保存失败");
            imgs.append(p);
        }

        // 先发起一张非延后的全量解码让全图车道进入忙碌，再连续快速发起 4 次 deferFull=true。
        cache.requestFull(imgs.at(0), QSize(80, 60), false, false);
        for (int i = 1; i < imgs.size(); ++i) {
            cache.requestFull(imgs.at(i), QSize(80, 60), false, true);
        }

        const QString &last = imgs.last();
        CHECK_MSG(waitUntil(cache, [&]() {
                      return (previewPaths.contains(last) || col.fullPaths.contains(last))
                             && cache.isIdle();
                  }), "等待连翻末张上屏或空闲超时");
        // 中间页（1, 2, 3）不得在停手后被当作最终画面补播出来。
        for (int i = 1; i < imgs.size() - 1; ++i) {
            CHECK(!col.fullPaths.contains(imgs.at(i)));
            CHECK(!previewPaths.contains(imgs.at(i)));
        }
    }

    // —— 用例 16：loadRawImage 传入已取消回调时立刻中止且不写损坏错误 ——
    {
        const QString fakeRaw = writePng(tmp, QStringLiteral("cancel-dummy.raf"),
                                         QSize(16, 16), Qt::white);
        QString err;
        const QImage out = loadRawImage(fakeRaw, &err, false, []() { return true; });
        CHECK(out.isNull());
        CHECK(err.isEmpty());
    }

    // —— 用例 17：#61 跨线程 reserve 失败 → GUI 淘汰 → 重派后首次成功出图 ——
    // 复现根因：reserveInFlight 在解码 worker 线程调用，其内部 evictor 跨线程时异步
    // 投递淘汰并立即返回 0，导致「淘汰尚未生效就复查」误报预算不足。修复后：首次失败
    // 且主缓存有可淘汰条目时，投递回 GUI 线程 evictForBudget 后单次重派，最终成功出图。
    {
        constexpr qint64 kGiB = qint64(1) << 30;
        constexpr qint64 kMiB = qint64(1) << 20;
        auto &ledger = DecodeService::instance().ledger();
        ledger.configure(4 * kGiB);   // 低档：总水位 192+32+192 = 416 MiB

        ImageCache cache;
        Collector col;
        col.attach(cache);

        // 图 A（2500×2500×4 ≈ 23.8 MiB > 16 MiB 预留门限）先入缓存，作为可淘汰的旧条目。
        const QString a = writePng(tmp, QStringLiteral("evict-a.png"), QSize(2500, 2500), Qt::red);
        cache.requestFull(a, QSize(), false);
        CHECK_MSG(waitUntil(cache, [&]() { return col.fullPaths.contains(a); }),
                  "等待图 A 入缓存超时");

        // 模拟主缓存已被旧图占满：账本主缓存水位推近总水位（400 MiB < 416 MiB）。
        ledger.setMainCacheBytes(400 * kMiB);

        // 图 B：请求时 reserve(23.8 MiB) 使 400+23.8 > 416 越水位 → 应淘汰图 A + 重派，
        // 最终成功出图，而不是误报「内存预算不足」。
        const QString b = writePng(tmp, QStringLiteral("evict-b.png"), QSize(2500, 2500), Qt::blue);
        bool failedB = false;
        QObject::connect(&cache, &ImageCache::loadFailed, &cache,
                         [&](const QString &path, const QString &, LoadErrorCategory) {
                             if (path == b) {
                                 failedB = true;
                             }
                         });
        cache.requestFull(b, QSize(), false);
        CHECK_MSG(waitUntil(cache, [&]() { return col.fullPaths.contains(b) || failedB; }),
                  "等待图 B 出图或失败超时");
        CHECK_MSG(col.fullPaths.contains(b),
                  "图 B 应成功出图（淘汰+重派），不应误报内存预算不足");
        CHECK_MSG(!failedB, "图 B 不应走 budget-short 失败路径");

        ledger.configure();   // 恢复真实内存选档，避免影响后续用例
    }

    // —— 用例 18：#61 缩略图 L1 缓存字节回填账本 ——
    {
        auto &ledger = DecodeService::instance().ledger();
        const qint64 before = ledger.thumbCacheBytes();
        ImageCache cache;
        const QString p = writePng(tmp, QStringLiteral("thumb-ledger.png"),
                                   QSize(80, 60), Qt::green);
        cache.requestThumbnail(p, QSize(40, 30), ImageCache::ThumbPriority::Visible);
        bool gotThumb = false;
        QObject::connect(&cache, &ImageCache::thumbnailReady, &cache,
                         [&](const QString &path, const QImage &img) {
                             if (path == p && !img.isNull()) {
                                 gotThumb = true;
                             }
                         });
        CHECK_MSG(waitUntil(cache, [&]() { return gotThumb; }), "等待缩略图就绪超时");
        CHECK_MSG(ledger.thumbCacheBytes() > before,
                  "缩略图 L1 缓存字节应回填账本（插入后增大）");
    }

    // —— 用例 18b：#78 clear()/clearFull() 必须把主帧缓存水位归零 ——
    // 根因：两条清空路径都只清 QCache、不回填 setMainCacheBytes，账本停在旧高位；
    // 之后 reserveInFlight 按「看着已满」误判预算不足（改 EV / 切 ICC 走 clearFull，
    // 属高频路径）。修复后主帧缓存字节只有一个回填点 syncLedgerCacheBytes()。
    {
        auto &ledger = DecodeService::instance().ledger();
        ledger.configure(qint64(1) << 30);   // 4 GiB → 低档，避免影响真实选档

        ImageCache cache;
        Collector col;
        col.attach(cache);

        const QString p = writePng(tmp, QStringLiteral("clear-ledger.png"),
                                   QSize(2500, 2500), Qt::magenta);
        cache.requestFull(p, QSize(), false);
        CHECK_MSG(waitUntil(cache, [&]() { return col.fullPaths.contains(p); }),
                  "等待图入缓存超时（clear 账本用例）");
        CHECK_MSG(ledger.mainCacheBytes() > 0, "入缓存后主帧水位应大于 0");

        cache.clearFull();
        CHECK_MSG(ledger.mainCacheBytes() == 0,
                  "clearFull() 之后主帧缓存水位必须归零（#78）");

        // clear() 同样要归零：换一张图重新入缓存一次再走 clear()。
        // （同一路径第二次请求会命中 m_fullEmitted 而不重新解码，换文件才能验证插入。）
        const QString p2 = writePng(tmp, QStringLiteral("clear-ledger-2.png"),
                                    QSize(2500, 2500), Qt::cyan);
        cache.requestFull(p2, QSize(), false);
        CHECK_MSG(waitUntil(cache, [&]() { return col.fullPaths.contains(p2); }),
                  "等待图二次入缓存超时");
        CHECK_MSG(ledger.mainCacheBytes() > 0, "二次入缓存后主帧水位应大于 0");
        cache.clear();
        CHECK_MSG(ledger.mainCacheBytes() == 0,
                  "clear() 之后主帧缓存水位必须归零（#78）");

        ledger.configure();   // 恢复真实内存选档
    }

    // —— 用例 19：无压缩 classic TIFF 的 stride 快帧 ——
    // 实测 top100 的 comp=1 TIFF（6200²、18281×10283）Qt 插件对 ScaledSize
    // 返回 false，旧路径根本不出快帧，翻页只能等全量。这里拼一个最小 II 8bit
    // RGB 单条带 TIFF（整幅常量色），验证新 stride 路径能在全量之前交付预览。
    {
        const int w = 2400, h = 1600;
        QByteArray bytes;
        auto w16 = [&](quint16 v) {
            bytes.append(char(v & 0xff));
            bytes.append(char((v >> 8) & 0xff));
        };
        auto w32 = [&](quint32 v) {
            for (int k = 0; k < 4; ++k) bytes.append(char((v >> (8 * k)) & 0xff));
        };
        bytes.append("II", 2);
        w16(42);
        w32(8);
        constexpr int kEntries = 10;
        w16(kEntries);
        const quint32 bitsOff = 8 + 2 + kEntries * 12 + 4;
        const quint32 dataOff = bitsOff + 6;
        const quint32 pixelBytes = quint32(w * h * 3);
        struct Tag { quint16 tag, type; quint32 count, value; };
        const Tag tags[kEntries] = {
            { 256, 3, 1, quint32(w) }, { 257, 3, 1, quint32(h) },
            { 258, 3, 3, bitsOff },    { 259, 3, 1, 1 },           // compression=RAW
            { 262, 3, 1, 2 },          { 273, 4, 1, dataOff },     // photometric=RGB
            { 277, 3, 1, 3 },          { 278, 4, 1, quint32(h) },
            { 279, 4, 1, pixelBytes }, { 284, 3, 1, 1 }
        };
        for (const Tag &tag : tags) {
            w16(tag.tag); w16(tag.type); w32(tag.count); w32(tag.value);
        }
        w32(0);                       // 没有下一个 IFD
        w16(8); w16(8); w16(8);       // BitsPerSample[] = 8,8,8
        bytes.append(QByteArray(int(pixelBytes), char(0)));
        for (quint32 i = 0; i < pixelBytes; i += 3) {
            bytes[int(dataOff) + int(i) + 0] = char(200);
            bytes[int(dataOff) + int(i) + 1] = char(100);
            bytes[int(dataOff) + int(i) + 2] = char(50);
        }
        const QString p = tmp.filePath(QStringLiteral("stride.tif"));
        QFile out(p);
        CHECK_MSG(out.open(QIODevice::WriteOnly), "无法写入合成 TIFF");
        CHECK(out.write(bytes) == bytes.size());
        out.close();

        // 前置条件：Qt 插件确实不支持 ScaledSize —— 有预览就只能来自 stride 路径。
        QImageReader probe(p);
        CHECK(!probe.supportsOption(QImageIOHandler::ScaledSize));

        ImageCache cache;
        cache.setPreviewModeLive(true, true);
        QImage preview;
        QObject::connect(&cache, &ImageCache::previewReady, &cache,
                         [&](const QString &path, const QImage &img) {
                             if (path == p) preview = img;
                         });
        cache.requestFull(p, QSize(80, 60), true, true);
        CHECK_MSG(waitUntil(cache, [&]() { return !preview.isNull(); }),
                  "等待无压缩 TIFF stride 快帧超时");
        if (!preview.isNull()) {
            CHECK(preview.width() > 0 && preview.height() > 0);
            const QRgb px = preview.pixel(preview.width() / 2, preview.height() / 2);
            CHECK(qRed(px) == 200);
            CHECK(qGreen(px) == 100);
            CHECK(qBlue(px) == 50);
        }
    }

    // —— 用例 20：畸形 TIFF（photometric=RGB 但 spp=1）不得走 stride 采样 ——
    // QA2 复核发现的非阻断健壮性缺口：旧 parse 只验 spp∈1..8 与 photo∈{1,2}，
    // photo=2+spp=1 会让 sampleAt(0/1/2) 越过单样本缓冲读出垃圾像素。
    // 这里拼一个最小畸形文件，守卫应把它交回 QImageReader，快帧车道不出图。
    {
        const int w = 64, h = 32;
        QByteArray bytes;
        auto w16 = [&](quint16 v) {
            bytes.append(char(v & 0xff));
            bytes.append(char((v >> 8) & 0xff));
        };
        auto w32 = [&](quint32 v) {
            for (int k = 0; k < 4; ++k) bytes.append(char((v >> (8 * k)) & 0xff));
        };
        bytes.append("II", 2);
        w16(42);
        w32(8);
        constexpr int kEntries = 10;
        w16(kEntries);
        const quint32 dataOff = 8 + 2 + kEntries * 12 + 4;
        const quint32 pixelBytes = quint32(w * h);
        struct Tag { quint16 tag, type; quint32 count, value; };
        const Tag tags[kEntries] = {
            { 256, 3, 1, quint32(w) }, { 257, 3, 1, quint32(h) },
            { 258, 3, 1, 8 },          { 259, 3, 1, 1 },           // compression=RAW
            { 262, 3, 1, 2 },          { 273, 4, 1, dataOff },     // photometric=RGB
            { 277, 3, 1, 1 },          { 278, 4, 1, quint32(h) },  // 畸形：spp=1
            { 279, 4, 1, pixelBytes }, { 284, 3, 1, 1 }
        };
        for (const Tag &tag : tags) {
            w16(tag.tag); w16(tag.type); w32(tag.count); w32(tag.value);
        }
        w32(0);
        bytes.append(QByteArray(int(pixelBytes), char(0x80)));

        const QString p = tmp.filePath(QStringLiteral("malformed_rgb_spp1.tif"));
        QFile out(p);
        CHECK_MSG(out.open(QIODevice::WriteOnly), "无法写入畸形 TIFF");
        CHECK(out.write(bytes) == bytes.size());
        out.close();

        ImageCache cache;
        cache.setPreviewModeLive(true, true);
        QImage preview;
        bool settled = false;
        QObject::connect(&cache, &ImageCache::previewReady, &cache,
                         [&](const QString &path, const QImage &img) {
                             if (path == p) preview = img;
                         });
        auto markSettled = [&](const QString &path) {
            if (path == p) settled = true;
        };
        QObject::connect(&cache, &ImageCache::fullReady, &cache,
                         [&](const QString &path, const QImage &, bool) { markSettled(path); });
        QObject::connect(&cache, &ImageCache::loadFailed, &cache,
                         [&](const QString &path, const QString &, LoadErrorCategory) { markSettled(path); });
        cache.requestFull(p, QSize(80, 60), true, true);
        CHECK_MSG(waitUntil(cache, [&]() { return settled && cache.isIdle(); }),
                  "等待畸形 TIFF 解码结束超时");
        CHECK(preview.isNull());   // 守卫拦下后没有 stride 快帧，更没有垃圾像素
    }

    // K3 §12.2：切源视觉尺度连续（scale × geomWidth 前后 1% 内一致）。
    {
        const qreal oldScale = 1.5;
        const qreal oldW = 2048.0;
        const qreal newW = 32000.0;
        const qreal after = ImageCanvas::visualScaleAfterRestore(oldScale, oldW, newW, oldScale);
        const qreal beforeVisual = oldScale * oldW;
        const qreal afterVisual = after * newW;
        CHECK(qAbs(afterVisual - beforeVisual) / beforeVisual < 0.01);
        CHECK(after < oldScale);   // 几何放大 15.6×，scale 必须相应缩小
        CHECK(qAbs(after - oldScale * oldW / newW) < 1e-9);
        // 降级：几何非法时保持当前 transform，不放大/缩小。
        CHECK(ImageCanvas::visualScaleAfterRestore(oldScale, 0.0, newW, 0.7) == 0.7);
        CHECK(ImageCanvas::visualScaleAfterRestore(oldScale, oldW, 0.0, 0.7) == 0.7);
    }

    // K3 T4：瓦片管理路径登记 + 两个运行期 env 开关（#73 判据隔离）。
    {
        qputenv("SOLEVIEW_TILE_STORE", "0");
        CHECK(!Config::instance().tileStore());
        qunsetenv("SOLEVIEW_TILE_STORE");
        CHECK(Config::instance().tileStore());
        // K5：持久键默认开，重读配置后生效；env=1/0 覆盖持久键。
        {
            Config &cfg = Config::instance();
            cfg.settings().setValue(QStringLiteral("config/imageproc/tile_store"), false);
            cfg.settings().sync();
            cfg.reopenSettings();
            CHECK(!cfg.tileStore());
            qputenv("SOLEVIEW_TILE_STORE", "1");
            CHECK(cfg.tileStore());   // 显式打开覆盖持久关闭
            qputenv("SOLEVIEW_TILE_STORE", "0");
            CHECK(!cfg.tileStore());
            qunsetenv("SOLEVIEW_TILE_STORE");
            cfg.settings().setValue(QStringLiteral("config/imageproc/tile_store"), true);
            cfg.settings().sync();
            cfg.reopenSettings();
            CHECK(cfg.tileStore());   // 持久打开恢复默认
        }
        qputenv("SOLEVIEW_TILE_RETIRE_LEGACY", "1");
        CHECK(Config::instance().tileRetireLegacy());
        qputenv("SOLEVIEW_TILE_RETIRE_LEGACY", "0");
        CHECK(!Config::instance().tileRetireLegacy());
        qunsetenv("SOLEVIEW_TILE_RETIRE_LEGACY");
        CHECK(Config::instance().tileRetireLegacy());   // T5 默认 true

        ImageCache cache;
        const QString p = QStringLiteral("C:/tmp/soleview-tile-managed-probe.png");
        CHECK(!cache.isTileManaged(p));
        cache.setTileManaged(p, true);
        CHECK(cache.isTileManaged(p));
        cache.setTileManaged(p, false);
        CHECK(!cache.isTileManaged(p));
    }

    // —— 用例 21：#25 O-1/O-2 瓦片资格大图不再走 BootPreloader 整图预解码 ——
    // 8000×2 PNG 已过大图门限（单边 ≥8000），tileStore 开启时前台由瓦片路径接管，
    // start() 必须在提交解码前就返回：否则预解码会整图解码/占车道，而前台从不 take。
    {
        qputenv("SOLEVIEW_TILE_STORE", "1");
        BootPreloader::reset();
        const QString p = writePng(tmp, QStringLiteral("boot-tile-large.png"),
                                   QSize(8000, 2), Qt::darkGreen);
        qputenv("SOLEVIEW_BOOT_PRELOAD_DELAY_MS", "300");
        BootPreloader::start(p);
        QImage img;
        // 若真的提交了预解码：300ms 延迟 + 极小的全览解码会在 1200ms 内返回 true。
        CHECK(!BootPreloader::takeBlocking(p, &img, 1200,
                                           BootPreloader::optionsFromConfig()));
        CHECK(img.isNull());
        qputenv("SOLEVIEW_BOOT_PRELOAD_DELAY_MS", "");
        qunsetenv("SOLEVIEW_TILE_STORE");
    }

    // —— 用例 22：tileStore 关闭时同一张大图仍照常预解码并可被 takeBlocking 复用 ——
    {
        qputenv("SOLEVIEW_TILE_STORE", "0");
        BootPreloader::reset();
        const QString p = writePng(tmp, QStringLiteral("boot-tile-off-large.png"),
                                   QSize(8000, 2), Qt::darkMagenta);
        BootPreloader::start(p);
        QImage img;
        CHECK_MSG(BootPreloader::takeBlocking(p, &img, 3000,
                                              BootPreloader::optionsFromConfig()),
                  "tileStore=0 大图应保留预解码");
        CHECK(!img.isNull());
        CHECK(img.width() <= 8000);   // 全览降采样路径，不是整图驻留
        qunsetenv("SOLEVIEW_TILE_STORE");
    }

    // —— 用例 23：tileStore 开启但普通小图（未过门限）仍走原预解码快路径 ——
    {
        qputenv("SOLEVIEW_TILE_STORE", "1");
        BootPreloader::reset();
        const QString p = writePng(tmp, QStringLiteral("boot-small-still.png"),
                                   QSize(64, 48), Qt::darkYellow);
        BootPreloader::start(p);
        QImage img;
        CHECK_MSG(BootPreloader::takeBlocking(p, &img, 3000,
                                              BootPreloader::optionsFromConfig()),
                  "小图应保留原有预解码（零退步）");
        CHECK(img.size() == QSize(64, 48));
        qunsetenv("SOLEVIEW_TILE_STORE");
    }

    // —— 用例 24：tileStore 开启时小尺寸 TIFF 仍保留预解码（P2-1 收窄后）——
    // 64×48 未达全览/瓦片门限，前台走 requestFull 会消费预解；start() 必须提交。
    {
        qputenv("SOLEVIEW_TILE_STORE", "1");
        BootPreloader::reset();
        const QString p = writeStripTiffRgb(tmp, QStringLiteral("boot-small.tif"), 64, 48);
        const TileRowPump::SourceInfo info = TileRowPump::probe(p, true);
        CHECK_MSG(info.valid && info.eligible, "TIFF 夹具应可被头/IFD 探测");
        CHECK(info.size() == QSize(64, 48));
        BootPreloader::start(p);
        QImage img;
        CHECK_MSG(BootPreloader::takeBlocking(p, &img, 3000,
                                              BootPreloader::optionsFromConfig()),
                  "tileStore=1 的小 TIFF 应保留预解码");
        CHECK(!img.isNull());
        CHECK(img.size() == QSize(64, 48));
        qunsetenv("SOLEVIEW_TILE_STORE");
    }

    // —— 用例 25：tileStore 开启时达到门限的条带 TIFF 跳过整图预解码 ——
    // 8000×2 单边过 8000 门限且 stripTileEligible，前台由流式瓦片接管，不应预解。
    {
        qputenv("SOLEVIEW_TILE_STORE", "1");
        BootPreloader::reset();
        const QString p = writeStripTiffRgb(tmp, QStringLiteral("boot-huge.tif"), 8000, 2);
        const TileRowPump::SourceInfo info = TileRowPump::probe(p, true);
        CHECK_MSG(info.valid && info.eligible, "大 TIFF 夹具应可被头/IFD 探测");
        CHECK(info.size() == QSize(8000, 2));
        qputenv("SOLEVIEW_BOOT_PRELOAD_DELAY_MS", "300");
        BootPreloader::start(p);
        QImage img;
        CHECK(!BootPreloader::takeBlocking(p, &img, 600,
                                           BootPreloader::optionsFromConfig()));
        CHECK(img.isNull());
        qputenv("SOLEVIEW_BOOT_PRELOAD_DELAY_MS", "");
        qunsetenv("SOLEVIEW_BOOT_PRELOAD_DELAY_MS");
        qunsetenv("SOLEVIEW_TILE_STORE");
    }

    BootPreloader::reset();

    // —— PR-1 A：cam_mul 安全回退判定（valid / 零 / 负 / NaN / Inf） ——
    {
        const float fujiXt1[] = { 0.541f, 0.302f, 0.540f, 0.0f }; // 第4通道0不算无效
        const float zero[] = { 0.0f, 1.0f, 1.0f, 1.0f };
        const float negative[] = { 1.0f, -1.0f, 1.0f, 1.0f };
        const float nan[] = { 1.0f, std::numeric_limits<float>::quiet_NaN(), 1.0f, 1.0f };
        const float inf[] = { 1.0f, 1.0f, std::numeric_limits<float>::infinity(), 1.0f };
        const float kodakDcs460d[] = { 0.0f, 1.0f, 0.0f, 0.0f }; // 实测 DCS460D
        CHECK(hasValidCameraWb(fujiXt1));
        CHECK(!hasValidCameraWb(zero));
        CHECK(!hasValidCameraWb(negative));
        CHECK(!hasValidCameraWb(nan));
        CHECK(!hasValidCameraWb(inf));
        CHECK(!hasValidCameraWb(kodakDcs460d));
        CHECK(!hasValidCameraWb(nullptr));
    }

    // —— PR-1 B：TIFF 容器 RAW 兜底守卫负例（普通 / 多页 / 大图 / 非 tif） ——
    // 守卫返回 false 即证明 ImageCache 的调用点绝不会进 loadRawImage。
    {
        const QString padded = writePaddedSmallTiff(tmp, QStringLiteral("pr1-padded-small.tif"));
        const QSize paddedSize = QImageReader(padded).size();
        CHECK(paddedSize == QSize(160, 120));
        CHECK(QFileInfo(padded).size() > 1024 * 1024);
        CHECK(!isTiffContainerRawPreview(padded, paddedSize));

        const QString multi = writeMultiPageTiff(tmp, QStringLiteral("pr1-multipage.tif"));
        const QSize multiSize = QImageReader(multi).size();
        CHECK(multiSize == QSize(160, 120));   // 小页 0
        CHECK(QFileInfo(multi).size() > 1024 * 1024);
        CHECK(!isTiffContainerRawPreview(multi, multiSize));

        const QString small = writeStripTiffRgb(tmp, QStringLiteral("pr1-small.tif"), 64, 48);
        CHECK(!isTiffContainerRawPreview(small, QImageReader(small).size()));
        const QString png = writePng(tmp, QStringLiteral("pr1-not-tiff.png"),
                                     QSize(64, 48), Qt::red);
        CHECK(!isTiffContainerRawPreview(png, QSize(64, 48)));

        // 短边 >512：模拟 9000×8000 平铺 TIFF / 巨幅 TIFF，Stage 1 直接挡下。
        const QString big = writeStripTiffRgb(tmp, QStringLiteral("pr1-big.tif"), 600, 600);
        CHECK(!isTiffContainerRawPreview(big, QSize(600, 600)));

        CHECK(!isTiffContainerRawPreview(padded, QSize()));
        CHECK(!isTiffContainerRawPreview(padded, QSize(-1, 100)));
    }

    // —— PR-1 C：RAW 内嵌缩略图 AdobeRGB → sRGB 归一（worker 线程内完成） ——
    {
        QImage adobe(8, 8, QImage::Format_RGB888);
        adobe.fill(QColor(200, 60, 40));
        adobe.setColorSpace(QColorSpace(QColorSpace::AdobeRgb));
        CHECK(adobe.colorSpace().isValid());
        CHECK(adobe.colorSpace() == QColorSpace(QColorSpace::AdobeRgb));

        const QImage normalized = normalizeRawThumbnailColorSpace(adobe);
        CHECK(!normalized.isNull());
        CHECK(normalized.colorSpace() == QColorSpace::SRgb);
        CHECK(normalized.pixel(4, 4) != adobe.pixel(4, 4));   // 像素确实被转换

        QImage srgb(8, 8, QImage::Format_RGB888);
        srgb.fill(QColor(200, 60, 40));
        srgb.setColorSpace(QColorSpace::SRgb);
        const QImage same = normalizeRawThumbnailColorSpace(srgb);
        CHECK(same.colorSpace() == QColorSpace::SRgb);
        CHECK(same.pixel(4, 4) == srgb.pixel(4, 4));

        QImage noCs(8, 8, QImage::Format_RGB888);
        noCs.fill(Qt::green);
        CHECK(normalizeRawThumbnailColorSpace(noCs).pixel(4, 4) == noCs.pixel(4, 4));
        CHECK(normalizeRawThumbnailColorSpace(QImage()).isNull());
    }

    if (g_failures == 0) {
        std::printf("imagecache.pure: PASS\n");
        return 0;
    }
    std::printf("imagecache.pure: FAIL (%d)\n", g_failures);
    return 1;
}
