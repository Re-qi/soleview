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
#include "ImageCache.h"

#include <QApplication>
#include <QDir>
#include <QEventLoop>
#include <QImage>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>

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

} // namespace

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen"));

    QTemporaryDir tmp;
    CHECK_MSG(tmp.isValid(), "QTemporaryDir 创建失败");
    // 配置重定向到临时 ini：ImageCache 构造时会读 Config::instance()，不得碰本机真实 config。
    qputenv("SOLEVIEW_CONFIG_PATH", tmp.filePath(QStringLiteral("imagecache-test.ini")).toLocal8Bit());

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

        cache.requestFull(a1, QSize(), false);
        cache.requestFull(a2, QSize(), false);
        CHECK_MSG(waitUntil(cache, [&]() {
                      return col.fullPaths.contains(a1) && col.fullPaths.contains(a2);
                  }), "等待两张图超时");
        CHECK(!cache.cachedFull(a1).isNull());
        CHECK(!cache.cachedFull(a2).isNull());

        cache.evictDirectory(d1);
        CHECK(cache.cachedFull(a1).isNull());
        CHECK(!cache.cachedFull(a2).isNull());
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

    if (g_failures == 0) {
        std::printf("imagecache.pure: PASS\n");
        return 0;
    }
    std::printf("imagecache.pure: FAIL (%d)\n", g_failures);
    return 1;
}
