// Issue #74：全览层磁盘缓存的纯逻辑单测。
// 不建窗口、不依赖真实大图：用合成图验证「写入 / 命中 / 失效 / 预算淘汰」四条契约。
#include "OverviewCache.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QTemporaryDir>
#include <QString>

#include <cstdio>

static int g_failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

namespace {

// 造一张有梯度、带纹理的图，缩放后仍能区分内容（纯色会让「读到别的图」也通过）。
QImage makeImage(int w, int h, int seed)
{
    QImage img(w, h, QImage::Format_RGB32);
    for (int y = 0; y < h; ++y) {
        QRgb *line = reinterpret_cast<QRgb *>(img.scanLine(y));
        for (int x = 0; x < w; ++x) {
            line[x] = qRgb((x * 3 + seed) & 0xff, (y * 5 + seed) & 0xff, ((x ^ y) + seed) & 0xff);
        }
    }
    return img;
}

QString writeSource(const QString &dir, const QString &name, const QImage &img)
{
    const QString path = dir + QLatin1Char('/') + name;
    img.save(path, "PNG");
    return path;
}

}   // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    QTemporaryDir cacheRoot;
    QTemporaryDir srcRoot;
    CHECK(cacheRoot.isValid());
    CHECK(srcRoot.isValid());
    qputenv("SOLEVIEW_CACHE_DIR", cacheRoot.path().toLocal8Bit());

    const QString srcPath = writeSource(srcRoot.path(), QStringLiteral("big.png"),
                                        makeImage(1200, 800, 7));
    CHECK(!srcPath.isEmpty());
    CHECK(QFileInfo::exists(srcPath));

    // 1. 未写过缓存时：读不到，且不产生文件。
    {
        QSize srcOut;
        const QImage miss = OverviewCache::load(srcPath, QSize(400, 300), &srcOut);
        CHECK(miss.isNull());
        CHECK(!srcOut.isValid());
        CHECK(OverviewCache::levelFile(srcPath).isEmpty() == false);
        CHECK(!QFileInfo::exists(OverviewCache::levelFile(srcPath)));
    }

    // 2. 写入后能命中，层尺寸被 kMaxLevelDim 约束，源尺寸原样带出。
    {
        const QImage level = makeImage(600, 400, 7);   // 模拟全览
        CHECK(OverviewCache::store(srcPath, level, QSize(1200, 800)));
        CHECK(QFileInfo::exists(OverviewCache::levelFile(srcPath)));

        QSize srcOut;
        const QImage hit = OverviewCache::load(srcPath, QSize(400, 300), &srcOut);
        CHECK(!hit.isNull());
        CHECK(hit.size() == QSize(600, 400));
        CHECK(srcOut == QSize(1200, 800));
        // 内容必须和写进去的一致（不是别的图的层）
        CHECK(hit.pixel(10, 10) == level.pixel(10, 10));
    }

    // 3. 全分辨率不该进缓存：源尺寸等于层尺寸时直接拒绝。
    {
        const QString smallPath = writeSource(srcRoot.path(), QStringLiteral("small.png"),
                                              makeImage(64, 48, 3));
        const QImage full = makeImage(64, 48, 3);
        CHECK(!OverviewCache::store(smallPath, full, QSize(64, 48)));
        CHECK(!QFileInfo::exists(OverviewCache::levelFile(smallPath)));
    }

    // 4. 文件被改写（mtime 变）后键失效：不读旧层。
    {
        QSize srcOut;
        const QImage hit = OverviewCache::load(srcPath, QSize(400, 300), &srcOut);
        CHECK(!hit.isNull());
        const QString oldFile = OverviewCache::levelFile(srcPath);

        // 覆盖源文件，并把 mtime 推到过去，确保键里的时间戳变化
        QImage changed = makeImage(1200, 800, 99);
        changed.save(srcPath, "PNG");
        QFile f(srcPath);
        CHECK(f.open(QIODevice::ReadWrite));
        f.setFileTime(QDateTime::currentDateTime().addSecs(-120), QFileDevice::FileModificationTime);
        f.close();

        const QString newFile = OverviewCache::levelFile(srcPath);
        CHECK(newFile != oldFile);
        QSize staleSrc;
        const QImage stale = OverviewCache::load(srcPath, QSize(400, 300), &staleSrc);
        CHECK(stale.isNull());
        CHECK(!staleSrc.isValid());
    }

    // 5. 预算淘汰：写入多个层后 trimBudget(0) 应把文件清空。
    {
        for (int i = 0; i < 3; ++i) {
            const QString p = writeSource(srcRoot.path(),
                                          QStringLiteral("bulk%1.png").arg(i),
                                          makeImage(900 + i, 600, i));
            QFile f(p);
            f.open(QIODevice::ReadWrite);
            f.setFileTime(QDateTime::currentDateTime().addSecs(-60 * (i + 1)),
                          QFileDevice::FileModificationTime);
            f.close();
            CHECK(OverviewCache::store(p, makeImage(300, 200, i), QSize(900 + i, 600)));
        }
        OverviewCache::trimBudget(0);
        const QDir dir(OverviewCache::cacheDir());
        const QFileInfoList left = dir.entryInfoList(QStringList{QStringLiteral("*.ovl")}, QDir::Files);
        CHECK(left.isEmpty());
    }

    // 6. clear() 幂等，空目录也不报错。
    OverviewCache::clear();
    OverviewCache::clear();
    CHECK(QDir(OverviewCache::cacheDir())
              .entryInfoList(QStringList{QStringLiteral("*.ovl")}, QDir::Files).isEmpty());

    if (g_failures == 0) {
        std::printf("overview-cache: all checks passed\n");
        return 0;
    }
    std::fprintf(stderr, "overview-cache: %d check(s) failed\n", g_failures);
    return 1;
}
