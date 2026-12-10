// #92：TileStoreSource 已落盘层（!isOnDemandLevel）的读盘迁到后台异步并发队列。
//
// 覆盖点（确定性断言，全部靠事件循环等 queued 回投，绝不赌时序）：
//   1. 未命中时 cachedTile() 立即返回空图 → 后台回投 tileReady → 再取命中 LRU 且像素准确；
//   2. 多块并发读盘 + 严格去重 + LIFO 最新视口优先 + 待读队列有界（丢最旧）；
//   3. 换层 setActiveLevel / 停用 setTileRequestsEnabled(false) 后过期在飞结果不污染缓存；
//   4. 连续坏块仍触发 generationCorrupted；confirmGenerationInvalidated() 后停读无重试风暴；
//   5. MemoryBudgetLedger 记账逐块对账、淘汰/trim/销毁后归零无下溢。

#include "DecodeService.h"
#include "ITileSource.h"
#include "TileBuilder.h"
#include "TileStore.h"
#include "TileStoreSource.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFuture>
#include <QGuiApplication>
#include <QImage>
#include <QThread>
#include <QTemporaryDir>

#include <atomic>
#include <cstdio>
#include <functional>
#include <memory>
#include <vector>

static int g_failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

namespace {

bool waitUntil(const std::function<bool()> &pred, int timeoutMs = 8000)
{
    QElapsedTimer clock;
    clock.start();
    while (!pred()) {
        if (clock.elapsed() > timeoutMs) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    return true;
}

// 本源的已落盘读盘队列排空（待读 + 在飞都为 0）。
bool waitIdle(const std::shared_ptr<TileStoreSource> &src, int timeoutMs = 8000)
{
    return waitUntil([&]() {
        return src->pendingDiskReads() == 0 && src->inflightDiskReads() == 0;
    }, timeoutMs);
}

// 把 Heavy 车道名额全部占满并挂住：读盘作业只能停在 DecodeService 内部待派队列，
// 本源侧「在飞 / 待读」计数在任何核数下都完全确定（不受机器快慢影响）。
struct HeavyLaneBlock
{
    std::atomic<int> started{0};
    std::atomic<bool> release{false};
    std::vector<QFuture<void>> futures;

    void take(int n)
    {
        for (int i = 0; i < n; ++i) {
            futures.push_back(DecodeService::instance().submit(
                DecodeService::Lane::Heavy, [this]() {
                started.fetch_add(1, std::memory_order_acq_rel);
                while (!release.load(std::memory_order_acquire)) {
                    QThread::msleep(1);
                }
            }));
        }
    }
    // 放行并等所有占位作业真正结束（绝不留下读 released 标志的悬空线程）。
    void drainAll()
    {
        release.store(true, std::memory_order_release);
        for (QFuture<void> &f : futures) {
            f.waitForFinished();
        }
        futures.clear();
    }
    ~HeavyLaneBlock() { drainAll(); }
};

// 一个 1200×900「左红右蓝」PNG 的完整瓦片缓存（3 层：L0 5×4、L1 3×2、L2 2×1）。
struct Fixture
{
    QTemporaryDir dir;
    QString pngPath;
    TileStore::Key key;
    TileStore::Manifest manifest;
    bool ok = false;

    explicit Fixture(const QString &tag)
    {
        if (!dir.isValid()) {
            return;
        }
        TileStore::setRootOverride(dir.path() + QStringLiteral("/tiles/") + tag);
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
        pngPath = dir.path() + QStringLiteral("/src.png");
        if (!src.save(pngPath)) {
            return;
        }
        QString err;
        if (!TileBuilder::build(pngPath, nullptr, &err)) {
            return;
        }
        const QFileInfo fi(pngPath);
        key.canonicalPath = fi.canonicalFilePath();
        key.sizeBytes = fi.size();
        key.mtimeSec = fi.lastModified().toSecsSinceEpoch();
        if (!TileStore::load(key, &manifest)) {
            return;
        }
        ok = manifest.complete && manifest.levels.size() >= 2;
    }
};

void printOk(const char *name)
{
    std::printf("%s: OK\n", name);
}

// ——————————————————————————————————————————————————————————————
// 1. 未命中 → 立即空图 → 异步回投 tileReady → 再取命中 LRU 且像素准确。
// ——————————————————————————————————————————————————————————————
void testMissThenHit(const Fixture &fx)
{
    auto src = std::make_shared<TileStoreSource>(fx.key, fx.manifest, QImage(), 0);
    int ready = 0;
    int readyLevel = -1;
    QObject::connect(src.get(), &ITileSource::tileReady, src.get(),
                     [&](int level, int, int) { ++ready; readyLevel = level; });

    QString err;
    const QImage direct = TileStore::readTile(fx.manifest, 0, 0, 0, &err);
    CHECK(!direct.isNull());

    // GUI 线程零同步读盘：未命中立即返回空图，只把块排进后台队列。
    CHECK(src->cachedTile(0, 0, 0).isNull());
    CHECK(src->pendingDiskReads() + src->inflightDiskReads() == 1);
    CHECK(src->cacheBytes() == 0);
    CHECK(ready == 0);   // 回投还没发生（queued，未跑事件循环）

    // 严格去重：同一块重复请求不会多排一条。
    CHECK(src->cachedTile(0, 0, 0).isNull());
    CHECK(src->pendingDiskReads() + src->inflightDiskReads() == 1);

    CHECK(waitIdle(src));
    CHECK(waitUntil([&]() { return ready == 1; }));
    CHECK(readyLevel == 0);

    const QImage hit = src->cachedTile(0, 0, 0);
    CHECK(!hit.isNull());
    CHECK(hit.size() == direct.size());
    // 逐像素抽样：与直读逐像素一致，证明回投的块没有错位。
    CHECK(hit.pixelColor(0, 0) == direct.pixelColor(0, 0));
    CHECK(hit.pixelColor(7, 7) == direct.pixelColor(7, 7));
    CHECK(hit.pixelColor(255, 255) == direct.pixelColor(255, 255));
    CHECK(hit.pixelColor(7, 7) == QColor(200, 30, 40));   // 源左半红
    CHECK(src->cacheBytes() == qint64(hit.sizeInBytes()));
    // 命中后不再产生新请求。
    CHECK(src->pendingDiskReads() == 0 && src->inflightDiskReads() == 0);

    // 第二块：跨过半宽（源 x≥600）必须回投成蓝，证明列偏移正确。
    CHECK(src->cachedTile(0, 2, 0).isNull());
    CHECK(waitUntil([&]() { return !src->cachedTile(0, 2, 0).isNull(); }));
    const QImage t2 = src->cachedTile(0, 2, 0);
    CHECK(!t2.isNull());
    CHECK(t2.pixelColor(50, 100) == QColor(200, 30, 40));    // 源 x=562 仍是红
    CHECK(t2.pixelColor(200, 100) == QColor(20, 60, 220));   // 源 x=712 已是蓝
    CHECK(t2.pixelColor(50, 100) == direct.pixelColor(50, 100));
    CHECK(src->cacheBytes() == qint64(hit.sizeInBytes()) + qint64(t2.sizeInBytes()));
    printOk("miss-then-hit");
}

// ——————————————————————————————————————————————————————————————
// 2. 多块并发 + 去重 + LIFO 最新视口优先 + 队列有界（丢最旧）。
// ——————————————————————————————————————————————————————————————
void testConcurrentDedupLifo(const Fixture &fx)
{
    auto src = std::make_shared<TileStoreSource>(fx.key, fx.manifest, QImage(), 0);
    const int quota = qMax(1, DecodeService::instance().laneQuota(DecodeService::Lane::Heavy));
    HeavyLaneBlock block;
    block.take(quota);
    CHECK(waitUntil([&]() { return block.started.load() == quota; }));

    int ready = 0;
    QObject::connect(src.get(), &ITileSource::tileReady, src.get(),
                     [&](int, int, int) { ++ready; });

    static constexpr int kCols = 5;
    static constexpr int kRows = 4;   // L0 = ceil(1200/256) × ceil(900/256)
    for (int ty = 0; ty < kRows; ++ty) {
        for (int tx = 0; tx < kCols; ++tx) {
            CHECK(src->cachedTile(0, tx, ty).isNull());
        }
    }
    const int inflight = src->inflightDiskReads();
    CHECK(inflight >= 1 && inflight <= 4);   // 并发上限 = 物理核一半，夹在 1..4
    CHECK(src->pendingDiskReads() == kCols * kRows - inflight);

    // LIFO：队头是最后请求的块 (4,3)，不是最早请求的 (0,0)。
    int dl = -1, hx = -1, hy = -1;
    CHECK(src->diskQueueHead(&dl, &hx, &hy));
    CHECK(dl == 0 && hx == kCols - 1 && hy == kRows - 1);
    CHECK(src->diskTileQueued(0, kCols - 1, kRows - 1));

    // 去重：已在飞的块、已在排队的块都绝不重复入队。
    const int pendingBefore = src->pendingDiskReads();
    CHECK(src->cachedTile(0, 0, 0).isNull());   // 最早派发 → 在飞
    CHECK(src->pendingDiskReads() == pendingBefore);
    CHECK(src->inflightDiskReads() == inflight);
    CHECK(src->cachedTile(0, kCols - 1, kRows - 1).isNull());   // 队头 → 已排队
    CHECK(src->pendingDiskReads() == pendingBefore);
    CHECK(src->inflightDiskReads() == inflight);

    // 放行车道：全部读完且每块恰好一次。
    block.drainAll();
    CHECK(waitIdle(src));
    CHECK(waitUntil([&]() { return ready == kCols * kRows; }));
    CHECK(ready == kCols * kRows);   // 20 块 = 20 次 tileReady，无重复
    CHECK(src->consecutiveBadBlocks() == 0);
    CHECK(!src->invalidationRequested());
    for (int ty = 0; ty < kRows; ++ty) {
        for (int tx = 0; tx < kCols; ++tx) {
            CHECK(!src->cachedTile(0, tx, ty).isNull());   // 20 块全部落地可命中
        }
    }
    printOk("concurrent-dedup-lifo");
}

// 队列上限：用 20×20 = 400 块的合成 manifest，无实际瓦片文件（只测队列簿记，
// 读盘失败不影响有界/丢最旧的断言）。
void testQueueBound()
{
    QTemporaryDir dir;
    CHECK(dir.isValid());
    TileStore::setRootOverride(dir.path() + QStringLiteral("/tiles/bound"));
    TileStore::Manifest fm;
    fm.key.canonicalPath = dir.path() + QStringLiteral("/__bound_.png");
    fm.key.sizeBytes = 1;
    fm.key.mtimeSec = 1;
    fm.source = QSize(5120, 5120);
    TileStore::LevelDesc lv;
    lv.width = 5120;
    lv.height = 5120;
    lv.cols = 20;
    lv.rows = 20;
    fm.levels.append(lv);
    fm.complete = true;
    fm.channels = 3;
    fm.minDiskLevel = 0;

    auto src = std::make_shared<TileStoreSource>(fm.key, fm, QImage(), 0);
    const int quota = qMax(1, DecodeService::instance().laneQuota(DecodeService::Lane::Heavy));
    HeavyLaneBlock block;
    block.take(quota);
    CHECK(waitUntil([&]() { return block.started.load() == quota; }));

    for (int i = 0; i < 300; ++i) {
        const int tx = i % 20;
        const int ty = i / 20;
        CHECK(src->cachedTile(0, tx, ty).isNull());
    }
    const int inflight = src->inflightDiskReads();
    CHECK(inflight >= 1 && inflight <= 4);
    CHECK(src->pendingDiskReads() == 256);      // 上限 256，多余丢最旧
    CHECK(src->pendingDiskReads() + inflight <= 300);
    // 最新的视口块仍在队里，最旧的（已在队里被丢弃的那批）不在。
    CHECK(src->diskTileQueued(0, 19, 14));      // i = 299 → 最后请求
    CHECK(!src->diskTileQueued(0, 10, 0));      // i = 10 → 被丢最旧
    // 队头 = 最后请求的块（LIFO）。
    int dl = -1, hx = -1, hy = -1;
    CHECK(src->diskQueueHead(&dl, &hx, &hy));
    CHECK(dl == 0 && hx == 19 && hy == 14);

    // 停用即清空待读队列（不再为已放弃的块读盘）。
    src->setTileRequestsEnabled(false);
    CHECK(src->pendingDiskReads() == 0);
    CHECK(!src->diskTileQueued(0, 19, 14));

    block.drainAll();
    CHECK(waitUntil([&]() { return src->inflightDiskReads() == 0; }));
    CHECK(src->pendingDiskReads() == 0);
    printOk("queue-bound");
}

// ——————————————————————————————————————————————————————————————
// 3. 换层 / 停用后过期在飞结果不污染缓存。
// ——————————————————————————————————————————————————————————————
void testStaleResultsDiscarded(const Fixture &fx)
{
    auto src = std::make_shared<TileStoreSource>(fx.key, fx.manifest, QImage(), 0);

    // (a) 换层：在飞结果 generation 已过期 → 静默丢弃，缓存保持 0。
    CHECK(src->cachedTile(0, 1, 0).isNull());
    CHECK(src->inflightDiskReads() == 1);
    src->setActiveLevel(1);
    CHECK(src->pendingDiskReads() == 0);
    CHECK(waitUntil([&]() { return src->inflightDiskReads() == 0; }));
    CHECK(src->cacheBytes() == 0);              // 旧层结果没有落进缓存
    CHECK(src->cachedTile(0, 1, 0).isNull());   // 旧层不再入队
    CHECK(src->pendingDiskReads() == 0);

    // (b) 新层照常工作。
    CHECK(src->cachedTile(1, 0, 0).isNull());
    CHECK(waitUntil([&]() { return !src->cachedTile(1, 0, 0).isNull(); }));
    const qint64 cachedAfterNew = src->cacheBytes();
    CHECK(cachedAfterNew > 0);

    // (c) 停用：在飞结果同样作废，缓存不增长。
    src->setActiveLevel(0);
    CHECK(src->cachedTile(0, 2, 0).isNull());
    CHECK(src->inflightDiskReads() == 1);
    src->setTileRequestsEnabled(false);
    CHECK(src->pendingDiskReads() == 0);
    CHECK(waitUntil([&]() { return src->inflightDiskReads() == 0; }));
    CHECK(src->cacheBytes() == cachedAfterNew);   // 停用后的回投被丢弃
    CHECK(src->cachedTile(0, 2, 0).isNull());     // 停用后不再入队
    CHECK(src->pendingDiskReads() == 0);
    printOk("stale-discarded");
}

// ——————————————————————————————————————————————————————————————
// 4. 连续坏块触发 generationCorrupted；confirm 后停读，无重试风暴。
// ——————————————————————————————————————————————————————————————
void testBadBlocksAndConfirm(const Fixture &fx)
{
    // #91-c：两块同处行带包 L0/0.svp，只在各自 blob 末尾两字节写坏（每块独立 CRC）。
    const auto tamper = [](const TileStore::Key &key, int level, int tx, int ty) {
        qint64 off = 0;
        qint32 len = 0;
        if (!TileStore::tileBlobRange(key, level, tx, ty, &off, &len) || len < 2) {
            return false;
        }
        QFile f(TileStore::bandPath(key, level, ty));
        if (!f.open(QIODevice::ReadWrite)) {
            return false;
        }
        char c = 0;
        f.seek(off + len - 2);
        if (f.getChar(&c) != 1) {
            return false;
        }
        f.seek(off + len - 2);
        const bool ok = f.putChar(char(c ^ 0x5A)) == 1;
        f.close();
        return ok;
    };
    CHECK(tamper(fx.key, 0, 1, 0));
    CHECK(tamper(fx.key, 0, 2, 0));
    QString badErr;
    CHECK(TileStore::readTile(fx.manifest, 0, 1, 0, &badErr).isNull());
    CHECK(!badErr.isEmpty());

    auto src = std::make_shared<TileStoreSource>(fx.key, fx.manifest, QImage(), 0);
    int corrupted = 0;
    int failed = 0;
    QObject::connect(src.get(), &TileStoreSource::generationCorrupted, src.get(),
                     [&](const QString &p, qint64 sz, qint64 mt, qint64 builtAt) {
                         ++corrupted;
                         CHECK(p == fx.key.canonicalPath);
                         CHECK(sz == fx.key.sizeBytes);
                         CHECK(mt == fx.key.mtimeSec);
                         CHECK(builtAt == fx.manifest.builtAt);
                     });
    QObject::connect(src.get(), &ITileSource::tileFailed, src.get(),
                     [&](int, int, int) { ++failed; });

    // 先拿一块好块进内存：失效后它必须照常服务（A8 回退语义不变）。
    CHECK(src->cachedTile(0, 0, 0).isNull());
    CHECK(waitIdle(src));
    CHECK(!src->cachedTile(0, 0, 0).isNull());

    // 第 1 个坏块：只记账，不请求失效。
    CHECK(src->cachedTile(0, 1, 0).isNull());
    CHECK(waitIdle(src));
    CHECK(corrupted == 0);
    CHECK(src->consecutiveBadBlocks() == 1);
    CHECK(src->failureCount(0, 1, 0) == 1);

    // 第 2 个不同坏块：阈值到达，只请求一次整代失效。
    CHECK(src->cachedTile(0, 2, 0).isNull());
    CHECK(waitIdle(src));
    CHECK(corrupted == 1);
    CHECK(src->invalidationRequested());
    CHECK(failed >= 1);   // A8 状态栏提示路径仍在

    // 接收方确认墓碑落盘（生产由 MainWindow 调用）：此后停读、清队、作废在飞。
    src->confirmGenerationInvalidated();
    CHECK(src->pendingDiskReads() == 0);
    for (int i = 0; i < 5; ++i) {
        CHECK(src->cachedTile(0, 1, 0).isNull());
        CHECK(src->cachedTile(0, 2, 0).isNull());
        CHECK(src->cachedTile(0, 3, 0).isNull());   // 还没读过的块也不再读盘
        CHECK(src->pendingDiskReads() == 0);
        CHECK(src->inflightDiskReads() == 0);
        QCoreApplication::processEvents();
    }
    CHECK(corrupted == 1);                    // 没有第二次失效请求
    CHECK(src->failureCount(0, 1, 0) == 1);   // 也不再累加失败（无重试风暴）

    // 与坏块无关的好块仍可从内存服务。
    CHECK(!src->cachedTile(0, 0, 0).isNull());
    printOk("bad-blocks-confirm");
}

// ——————————————————————————————————————————————————————————————
// 5. 内存账本逐块对账，trim/销毁后归零无下溢。
// ——————————————————————————————————————————————————————————————
void testLedger(const Fixture &fx)
{
    auto &ledger = DecodeService::instance().ledger();
    const qint64 baseline = ledger.tileBytes();
    {
        auto src = std::make_shared<TileStoreSource>(fx.key, fx.manifest, QImage(), 0);
        const qint64 limit = qint64(2) * 256 * 256 * 3;   // 只放得下 2 块 L0
        src->setCacheLimitBytes(limit);
        // 逐块异步取块：每轮都对账（账本唯一权威是 m_cache.bytes()）。
        for (int i = 0; i < 8; ++i) {
            const int tx = i % 5;
            const int ty = i / 5;
            CHECK(src->cachedTile(0, tx, ty).isNull());
            CHECK(waitIdle(src));
            CHECK(src->cacheBytes() > 0);
            CHECK(src->cacheBytes() <= limit);                       // 淘汰生效
            CHECK(ledger.tileBytes() >= 0);                          // 绝不下溢成负
            CHECK(ledger.tileBytes() == baseline + src->cacheBytes());
        }
        // 显式 trim：返回丢弃字节数，账本同步归零，不留幽灵字节。
        const qint64 beforeTrim = src->cacheBytes();
        CHECK(src->trimTileCache(0) == beforeTrim);
        CHECK(src->cacheBytes() == 0);
        CHECK(ledger.tileBytes() == baseline);
    }
    CHECK(ledger.tileBytes() == baseline);   // 源销毁后不留幽灵字节
    CHECK(ledger.tileBytes() >= 0);
    printOk("ledger");
}

// ——————————————————————————————————————————————————————————————
// 6. #104 阶段二：冷开 provisional（闸门顶到全层按需）→ commit 换清单放行磁盘读。
// ——————————————————————————————————————————————————————————————
void testProvisionalAdopt(const Fixture &fx)
{
    // 临时清单：几何与落盘清单同一套纯函数；minDiskLevel 真值未定，先写 0，
    // 靠 holdDiskLevels() 把闸门顶到「全层按需」。
    TileStore::Manifest provisional;
    provisional.key = fx.key;
    provisional.source = fx.manifest.source;
    const int levels = TileBuilder::levelCountFor(fx.manifest.source);
    for (int l = 0; l < levels; ++l) {
        const QSize ls = TileBuilder::levelSize(fx.manifest.source, l);
        TileStore::LevelDesc d;
        d.width = ls.width();
        d.height = ls.height();
        d.cols = (d.width + TileStore::kTileSize - 1) / TileStore::kTileSize;
        d.rows = (d.height + TileStore::kTileSize - 1) / TileStore::kTileSize;
        provisional.levels.append(d);
    }
    provisional.channels = fx.manifest.channels;
    provisional.complete = false;
    provisional.l0Complete = false;

    auto src = std::make_shared<TileStoreSource>(fx.key, provisional, QImage(), 0);
    src->holdDiskLevels();
    for (int l = 0; l < levels; ++l) {
        CHECK(src->isOnDemandLevel(l));   // 每一层都按需
    }
    // provisional 期取块：一行磁盘都不碰（半写瓦片读不到，也不会把「还没写」记成坏块）。
    CHECK(src->cachedTile(0, 0, 0).isNull());
    CHECK(src->pendingDiskReads() == 0);
    CHECK(src->inflightDiskReads() == 0);
    CHECK(waitUntil([&]() { return src->inflightOnDemandBands() == 0; }));
    CHECK(src->pendingDiskReads() == 0);
    CHECK(src->consecutiveBadBlocks() == 0);
    CHECK(!src->invalidationRequested());

    // commit：换清单 + 放行磁盘读，闸门降到落盘清单的 minDiskLevel。
    CHECK(src->adoptBuiltManifest(fx.manifest));
    CHECK(!src->isOnDemandLevel(0));
    CHECK(src->cachedTile(0, 0, 0).isNull());   // 转后台异步读盘
    CHECK(waitIdle(src));
    CHECK(!src->cachedTile(0, 0, 0).isNull());
    // 闸门只降不升：已放行过的源绝不能再被换清单。
    CHECK(!src->adoptBuiltManifest(fx.manifest));

    // 几何不一致的清单必须被拒绝，闸门保持不动。
    auto mismatched = std::make_shared<TileStoreSource>(fx.key, provisional, QImage(), 0);
    mismatched->holdDiskLevels();
    TileStore::Manifest wrong = fx.manifest;
    wrong.levels[0].width += 1;
    CHECK(!mismatched->adoptBuiltManifest(wrong));
    CHECK(mismatched->isOnDemandLevel(0));

    // 已放行过磁盘读的普通源同样拒绝换清单。
    auto committed = std::make_shared<TileStoreSource>(fx.key, fx.manifest, QImage(), 0);
    committed->commitDiskLevels();
    CHECK(!committed->adoptBuiltManifest(fx.manifest));

    printOk("provisional-adopt");
}

} // namespace

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);

    {
        Fixture fx(QStringLiteral("async"));
        CHECK(fx.ok);
        if (fx.ok) {
            testMissThenHit(fx);
            testConcurrentDedupLifo(fx);
            testStaleResultsDiscarded(fx);
        }
    }
    testQueueBound();
    {
        Fixture fx(QStringLiteral("badblocks"));   // 独立商店：篡改不污染其他用例
        CHECK(fx.ok);
        if (fx.ok) {
            testBadBlocksAndConfirm(fx);
        }
    }
    {
        Fixture fx(QStringLiteral("ledger"));
        CHECK(fx.ok);
        if (fx.ok) {
            testLedger(fx);
        }
    }
    {
        Fixture fx(QStringLiteral("provisional"));
        CHECK(fx.ok);
        if (fx.ok) {
            testProvisionalAdopt(fx);
        }
    }

    TileStore::setRootOverride(QString());

    if (g_failures == 0) {
        std::printf("tilestore-async.pure: PASS\n");
        return 0;
    }
    std::printf("tilestore-async.pure: FAIL (%d)\n", g_failures);
    return 1;
}
