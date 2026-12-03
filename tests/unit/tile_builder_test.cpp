// #25 K2b：流式建层端到端（小图）——一行一行解出瓦片，不再整图驻留。
// 用 1200×900 的 RGB PNG 走完整链路：probeFacts → readOverview(sink) → TileStore。
// 断言：manifest 完整、层数正确、L0 首块像素与源色一致、二次调用直接命中。

#include "DecodeService.h"
#include "ITileSource.h"
#include "RegionProvider.h"
#include "TileBuilder.h"
#include "TileStore.h"
#include "TileStoreSource.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QImageReader>
#include <QTemporaryDir>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <future>
#include <memory>
#include <thread>

static int g_failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

namespace {

// 1200×900 RGB PNG：与主线用例同源，保证走完整建层链路（3 层）。
QString makeSourcePng(const QString &dir, const QString &name)
{
    QImage src(1200, 900, QImage::Format_RGB888);
    src.fill(QColor(200, 30, 40));
    for (int y = 0; y < 900; ++y) {
        uchar *line = src.scanLine(y);
        for (int x = 600; x < 1200; ++x) {
            line[x * 3 + 0] = 20;
            line[x * 3 + 1] = 60;
            line[x * 3 + 2] = 220;
        }
    }
    const QString path = dir + QLatin1Char('/') + name;
    return src.save(path, "PNG") ? path : QString();
}

TileStore::Key keyFor(const QString &path)
{
    const QFileInfo fi(path);
    TileStore::Key k;
    k.canonicalPath = fi.canonicalFilePath();
    k.sizeBytes = fi.size();
    k.mtimeSec = fi.lastModified().toSecsSinceEpoch();
    return k;
}

// 钩子复位 RAII：任何 CHECK 失败都不会污染后续用例的屏障状态。
struct HookReset
{
    ~HookReset() { TileBuilder::setTestHook({}); }
};

} // namespace

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);

    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));

    // 源图：左半红、右半蓝，便于按块校验像素没有错位。
    const int W = 1200, H = 900;
    QImage src(W, H, QImage::Format_RGB888);
    src.fill(QColor(200, 30, 40));
    for (int y = 0; y < H; ++y) {
        uchar *line = src.scanLine(y);
        for (int x = W / 2; x < W; ++x) {
            line[x * 3 + 0] = 20;
            line[x * 3 + 1] = 60;
            line[x * 3 + 2] = 220;
        }
    }
    const QString path = tmp.path() + QStringLiteral("/src.png");
    CHECK(src.save(path));

    // 1. 层数：1200×900 最小边 900 → 900/2=450>350 再降 → 225≤350 停 → 3 层。
    CHECK(TileBuilder::levelCountFor(QSize(1200, 900)) == 3);
    CHECK(TileBuilder::levelCountFor(QSize(32000, 9038)) == 6);
    CHECK(TileBuilder::levelSize(QSize(1200, 900), 1) == QSize(600, 450));

    // 2. 建层。
    QString err;
    CHECK(TileBuilder::build(path, nullptr, &err));
    CHECK(err.isEmpty());

    const QFileInfo fi(path);
    TileStore::Key key;
    key.canonicalPath = fi.canonicalFilePath();
    key.sizeBytes = fi.size();
    key.mtimeSec = fi.lastModified().toSecsSinceEpoch();

    TileStore::Manifest m;
    CHECK(TileStore::load(key, &m));
    CHECK(m.complete);
    CHECK(m.l0Complete);
    CHECK(m.levels.size() == 3);
    CHECK(m.levels.at(0).cols == 5);   // ceil(1200/256)
    CHECK(m.levels.at(0).rows == 4);   // ceil(900/256)
    CHECK(m.rowsDoneL0 == 900);
    CHECK(m.bytes > 0);

    // 3. L0 首块左上角是红、第 315 列起是蓝（跨过半宽 600）。
    QString terr;
    const QImage t00 = TileStore::readTile(m, 0, 0, 0, &terr);
    CHECK(!t00.isNull());
    CHECK(t00.pixelColor(0, 0) == QColor(200, 30, 40));
    const QImage t02 = TileStore::readTile(m, 0, 2, 0, &terr);   // 覆盖 x=512..767
    CHECK(!t02.isNull());
    CHECK(t02.pixelColor(100, 0) == QColor(20, 60, 220));        // x=612 → 蓝

    // 4. 降采样层存在且尺寸正确（L1 = 600×450 → 3×2 块）。
    CHECK(m.levels.at(1).cols == 3);
    CHECK(m.levels.at(1).rows == 2);
    const QImage l1 = TileStore::readTile(m, 1, 0, 0, &terr);
    CHECK(!l1.isNull());

    // 5. 二次调用命中：不再解码（返回 true 且不新增目录字节）。
    const qint64 bytesBefore = TileStore::dirBytes(key);
    CHECK(TileBuilder::build(path, nullptr, &err));
    CHECK(TileStore::dirBytes(key) == bytesBefore);

    // K3 T2-a：TileStoreSource::info().levels 映射 + cachedTile 像素 == readTile + 失败计数。
    {
        auto source = std::make_shared<TileStoreSource>(key, m, QImage(), 0);
        CHECK(source->info().levels.size() == m.levels.size());
        CHECK(source->sourceSize() == m.source);
        for (int l = 0; l < m.levels.size(); ++l) {
            CHECK(source->info().levels.at(l).width == m.levels.at(l).width);
            CHECK(source->info().levels.at(l).height == m.levels.at(l).height);
            CHECK(source->info().levels.at(l).tileW == TileStore::kTileSize);
            CHECK(source->info().levels.at(l).tileH == TileStore::kTileSize);
        }
        QString terr;
        const QImage direct = TileStore::readTile(m, 0, 0, 0, &terr);
        const QImage viaSource = source->cachedTile(0, 0, 0);
        CHECK(!direct.isNull() && !viaSource.isNull());
        CHECK(direct.size() == viaSource.size());
        CHECK(direct.pixelColor(7, 7) == viaSource.pixelColor(7, 7));
        CHECK(source->cacheBytes() > 0);

        // T3：两种取块路径都能触发 tileReady（同步读盘 + Heavy warm queued 回投）。
        int readySignals = 0;
        QObject::connect(source.get(), &ITileSource::tileReady, source.get(),
                         [&](int, int, int) { ++readySignals; });
        source->cachedTile(0, 1, 0);   // 新块：同步读盘命中
        CHECK(readySignals == 1);
        source->setActiveLevel(1);
        PyramidMath::TileSpan span;
        span.tx0 = 0; span.ty0 = 0; span.tx1 = 0; span.ty1 = 0;
        source->warmViewport(1, span, source);
        QCoreApplication::processEvents();   // 投递 queued 回投
        CHECK(readySignals == 2);
        source->setActiveLevel(1);   // 同层不重置

        // 同块 3 次失败只发 1 次 tileFailed；用一个不存在 store 的 key 注入失败。
        TileStore::Manifest missing;
        missing.key = key;
        missing.key.canonicalPath = tmp.path() + QStringLiteral("/__missing__.png");
        missing.source = m.source;
        missing.levels = m.levels;
        auto bad = std::make_shared<TileStoreSource>(missing.key, missing, QImage(), 0);
        int failedSignals = 0;
        QObject::connect(bad.get(), &ITileSource::tileFailed, bad.get(),
                         [&](int, int, int) { ++failedSignals; });
        CHECK(bad->cachedTile(0, 0, 0).isNull());
        CHECK(bad->cachedTile(0, 0, 0).isNull());
        CHECK(failedSignals == 0);   // 前 2 次只计数
        CHECK(bad->cachedTile(0, 0, 0).isNull());
        CHECK(failedSignals == 1);   // 第 3 次恰好发一次
        CHECK(bad->failureCount(0, 0, 0) == 3);
        CHECK(bad->cachedTile(0, 0, 0).isNull());
        CHECK(failedSignals == 1);   // 第 4 次不再发
    }

    // K3 T2-b / §12.3：onOverview 恰好回调 1 次，且早于任何 writeTile、
    // 早于 complete=1 落盘。
    {
        QTemporaryDir ovHookDir;
        CHECK(ovHookDir.isValid());
        TileStore::setRootOverride(ovHookDir.path() + QStringLiteral("/tiles/ovhook"));
        const QString src = makeSourcePng(ovHookDir.path(), QStringLiteral("ovhook.png"));
        CHECK(!src.isEmpty());
        if (!src.isEmpty()) {
            const TileStore::Key k = keyFor(src);
            int calls = 0;
            bool overviewValid = false;
            bool manifestCompleteAtCallback = false;
            bool tileWrittenAtCallback = false;
            QString cbErr;
            const bool ok = TileBuilder::build(src, nullptr, &cbErr,
                [&](const QImage &ov) {
                    ++calls;
                    overviewValid = !ov.isNull() && !ov.size().isEmpty();
                    TileStore::Manifest during;
                    manifestCompleteAtCallback =
                        TileStore::load(k, &during) && during.complete;
                    // L0 目录由 writeBand 在首块写盘前 mkpath；存在即说明回投已晚。
                    tileWrittenAtCallback =
                        QDir(TileStore::storeDir(k) + QStringLiteral("/L0")).exists();
                });
            CHECK(ok);
            CHECK(calls == 1);
            CHECK(overviewValid);
            CHECK(!tileWrittenAtCallback);        // 回投早于任何 writeTile
            CHECK(!manifestCompleteAtCallback);   // 回投早于 complete manifest 落盘
            QString againErr;
            CHECK(TileBuilder::build(src, nullptr, &againErr,
                [&](const QImage &) { ++calls; }));
            CHECK(calls == 1);   // 二次命中不再回调
        }
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));
    }

    // 6. 不合格输入：非 PNG 直接拒绝。
    const QString junk = tmp.path() + QStringLiteral("/junk.png");
    QImage(10, 10, QImage::Format_RGB888).save(junk);
    // 10×10 仍是合法 PNG，应可建（最小 1 层）；用不存在的文件验证拒绝路径。
    CHECK(!TileBuilder::build(tmp.path() + QStringLiteral("/nope.png"), nullptr, &err));

    // P1-1：确定性并发屏障。线程 A 在「已取跨进程锁 + 双重检查未命中、预算预留之前」
    // 阻塞；主线程此时发同 key 请求，必须立即 busy，且钩子只被调用一次。
    // P1-2：同一文件的 /./ 拼写走同一 token，同样必须 busy。
    {
        HookReset hookReset;
        QTemporaryDir raceDir;
        CHECK(raceDir.isValid());
        TileStore::setRootOverride(raceDir.path() + QStringLiteral("/tiles/p1"));

        const QString src = makeSourcePng(raceDir.path(), QStringLiteral("race.png"));
        CHECK(!src.isEmpty());
        if (!src.isEmpty()) {
            const TileStore::Key key = keyFor(src);
            std::promise<void> entered;
            std::promise<void> release;
            std::future<void> enteredFuture = entered.get_future();
            std::future<void> releaseFuture = release.get_future();
            std::atomic<int> hookCalls{0};

            TileBuilder::setTestHook([&]() {
                // 只放行第一次；若实现重复调用钩子，计数会暴露，且不会抛 future_error。
                if (hookCalls.fetch_add(1) == 0) {
                    entered.set_value();
                    releaseFuture.wait();
                }
            });

            QString aErr;
            bool aOk = false;
            std::thread worker([&]() { aOk = TileBuilder::build(src, nullptr, &aErr); });

            // 有界等待：实现缺陷导致钩子不被调用时也不会挂死测试。
            const auto reached = enteredFuture.wait_for(std::chrono::seconds(30));
            CHECK(reached == std::future_status::ready);

            QString bErr;
            const bool bOk = TileBuilder::build(src, nullptr, &bErr);
            CHECK(!bOk);
            CHECK(bErr == QLatin1String("busy"));
            CHECK(hookCalls.load() == 1);   // B 没走到钩子（进程内去重先生效）

            const QString alt = raceDir.path() + QStringLiteral("/./race.png");
            if (QFileInfo(alt).canonicalFilePath() == key.canonicalPath
                && QFile::exists(alt)) {
                QString altErr;
                const bool altOk = TileBuilder::build(alt, nullptr, &altErr);
                CHECK(!altOk);
                CHECK(altErr == QLatin1String("busy"));
                CHECK(hookCalls.load() == 1);
            } else {
                std::printf("SKIP alt-path dedup: platform normalized /./ spelling\n");
            }

            release.set_value();
            worker.join();
            CHECK(aOk);
            CHECK(aErr.isEmpty());
            CHECK(hookCalls.load() == 1);

            TileStore::Manifest m;
            CHECK(TileStore::load(key, &m));
            CHECK(int(m.complete) == 1);

            // 只有一个单图目录；.locks 是共享锁目录，不计入 storeDir。
            int storeDirs = 0;
            const QFileInfoList subs = QDir(TileStore::rootDir())
                                           .entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
            for (const QFileInfo &fi : subs) {
                if (fi.fileName() != QLatin1String(".locks")) {
                    ++storeDirs;
                }
            }
            CHECK(storeDirs == 1);

            // P1-3：overview 成功提交——可读、非空，且 bytes 统计发生在 rename 之后。
            const QString store = TileStore::storeDir(key);
            const QString ov = store + QStringLiteral("/overview.png");
            const QFileInfo oi(ov);
            CHECK(oi.isFile());
            CHECK(oi.size() > 0);
            QImageReader reader(ov);
            CHECK(reader.canRead());
            CHECK(!reader.read().isNull());
            CHECK(m.bytes >= oi.size());
            const qint64 onDisk = TileStore::dirBytes(key);
            const QFileInfo mf(store + QStringLiteral("/manifest.json"));
            CHECK(m.bytes <= onDisk);
            // manifest 在 bytes 统计之后才写入，故落盘总量只多出 manifest.json。
            CHECK(m.bytes >= onDisk - mf.size());
        }
    }

    // P1-4：overview 失败注入——commit 前失败必须清理目录且不写 complete manifest。
    {
        QTemporaryDir ovDir;
        CHECK(ovDir.isValid());
        TileStore::setRootOverride(ovDir.path() + QStringLiteral("/tiles/p1"));
        const QString src = makeSourcePng(ovDir.path(), QStringLiteral("ov.png"));
        CHECK(!src.isEmpty());
        if (!src.isEmpty()) {
            const TileStore::Key key = keyFor(src);
            const QString store = TileStore::storeDir(key);

            // (a) tmp 路径被目录占据 → overview.save(tmp) 失败。
            CHECK(QDir().mkpath(store + QStringLiteral("/overview.png.tmp")));
            QString saveErr;
            CHECK(!TileBuilder::build(src, nullptr, &saveErr));
            CHECK(saveErr.contains(QLatin1String("overview-save-failed")));
            TileStore::Manifest badSave;
            CHECK(!TileStore::load(key, &badSave) || !badSave.complete);
            CHECK(!QDir(store).exists());
            CHECK(!QFile::exists(store + QStringLiteral("/overview.png")));

            // (b) 最终路径被目录占据 → QFile::rename(tmp, final) 失败。
            CHECK(QDir().mkpath(store + QStringLiteral("/overview.png")));
            QString renameErr;
            CHECK(!TileBuilder::build(src, nullptr, &renameErr));
            CHECK(renameErr.contains(QLatin1String("overview-rename-failed")));
            TileStore::Manifest badRename;
            CHECK(!TileStore::load(key, &badRename) || !badRename.complete);
            CHECK(!QDir(store).exists());
        }
    }

    TileStore::setRootOverride(QString());

    // 探针模式（不进 ctest 常规路径）：SOLEVIEW_TILEBUILD_PROBE=<png> 时对真实大图
    // 跑一遍建层，打印耗时/层数/落盘字节/首块可读性，用于 K2b 实测。
    if (const QByteArray probe = qgetenv("SOLEVIEW_TILEBUILD_PROBE"); !probe.isEmpty()) {
        const QString root = qEnvironmentVariable("SOLEVIEW_TILE_ROOT",
                                                  tmp.path() + QStringLiteral("/real"));
        TileStore::setRootOverride(root);
        DecodeService::instance().ledger().configure(32LL << 30);
        const QString target = QString::fromLocal8Bit(probe);
        QElapsedTimer t;
        t.start();
        QString perr;
        const bool ok = TileBuilder::build(target, nullptr, &perr);
        const qint64 ms = t.elapsed();
        const QFileInfo tfi(target);
        TileStore::Key tk;
        tk.canonicalPath = tfi.canonicalFilePath();
        tk.sizeBytes = tfi.size();
        tk.mtimeSec = tfi.lastModified().toSecsSinceEpoch();
        TileStore::Manifest tm;
        const bool loaded = TileStore::load(tk, &tm);
        std::printf("probe ok=%d err=%s ms=%lld levels=%d bytes=%lld complete=%d\n",
                    ok ? 1 : 0, perr.toUtf8().constData(), (long long)ms,
                    loaded ? int(tm.levels.size()) : -1,
                    (long long)TileStore::dirBytes(tk),
                    loaded && tm.complete ? 1 : 0);
        if (loaded) {
            QString terr;
            const QImage t0 = TileStore::readTile(tm, 0, 0, 0, &terr);
            std::printf("probe tile0=%dx%d pixel=%s\n", t0.width(), t0.height(),
                        t0.isNull() ? "null"
                                    : qPrintable(t0.pixelColor(8, 8).name()));
        }
        TileStore::setRootOverride(QString());
    }

    if (g_failures == 0) {
        std::printf("tilebuild.pure: PASS\n");
        return 0;
    }
    std::printf("tilebuild.pure: FAIL (%d)\n", g_failures);
    return 1;
}
