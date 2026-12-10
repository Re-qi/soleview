// #25 K2b：流式建层端到端（小图）——一行一行解出瓦片，不再整图驻留。
// 用 1200×900 的 RGB PNG 走完整链路：probeFacts → readOverview(sink) → TileStore。
// 断言：manifest 完整、层数正确、L0 首块像素与源色一致、二次调用直接命中。

#include "DecodeService.h"
#include "ITileSource.h"
#include "RegionProvider.h"
#include "TileBuilder.h"
#include "TileStore.h"
#include "TileStoreSource.h"
#include "WholeImageGuard.h"

#include <QColorSpace>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QImageReader>
#include <QLockFile>
#include <QTemporaryDir>
#include <QThread>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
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

QString makeSplitPng(const QString &dir, const QString &name, int w, int h, int splitY)
{
    QImage src(w, h, QImage::Format_RGB888);
    src.fill(QColor(200, 30, 40));
    for (int y = splitY; y < h; ++y) {
        uchar *line = src.scanLine(y);
        for (int x = 0; x < w; ++x) {
            line[x * 3 + 0] = 20;
            line[x * 3 + 1] = 60;
            line[x * 3 + 2] = 220;
        }
    }
    const QString path = dir + QLatin1Char('/') + name;
    return src.save(path, "PNG") ? path : QString();
}

// 不透明 RGBA（colorType=6，alpha 全 255）：仍是瓦片候选，且不得因 alpha 回落。
QString makeOpaqueRgbaPng(const QString &dir, const QString &name, int w, int h)
{
    QImage src(w, h, QImage::Format_ARGB32);
    src.fill(QColor(180, 40, 30, 255));
    const QString path = dir + QLatin1Char('/') + name;
    return src.save(path, "PNG") ? path : QString();
}

// 真透明 RGBA PNG（colorType=6）：左下 1/4 全透明（alpha=0），其余不透明。
QString makeTransparentRgbaPng(const QString &dir, const QString &name, int w, int h,
                               int transparentTop, int transparentRight)
{
    QImage src(w, h, QImage::Format_ARGB32);
    src.fill(QColor(30, 120, 200, 255));
    for (int y = transparentTop; y < h; ++y) {
        QRgb *line = reinterpret_cast<QRgb *>(src.scanLine(y));
        for (int x = 0; x < qMin(transparentRight, w); ++x) {
            line[x] = qRgba(0, 0, 0, 0);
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

// #92：已落盘层改为后台异步读盘，测试统一用事件循环等回投，绝不赌时序。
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

// 等本源的已落盘读盘队列排空（待读 + 在飞都为 0）。
bool drainDiskReads(const std::shared_ptr<TileStoreSource> &src, int timeoutMs = 8000)
{
    return waitUntil([&]() {
        return src->pendingDiskReads() == 0 && src->inflightDiskReads() == 0;
    }, timeoutMs);
}

// 取一块好块：未命中入队 → 等异步回投落进 LRU → 再取。
// 只用于「读盘必然成功」的块；坏块必须用 drainDiskReads 逐轮显式计数。
QImage fetchTile(const std::shared_ptr<TileStoreSource> &src, int level, int tx, int ty,
                 int timeoutMs = 8000)
{
    QImage hit = src->cachedTile(level, tx, ty);
    if (!hit.isNull()) {
        return hit;
    }
    waitUntil([&]() { return !src->cachedTile(level, tx, ty).isNull(); }, timeoutMs);
    return src->cachedTile(level, tx, ty);
}

// 解码失败注入复位 RAII：空串即恢复默认（零影响）。
struct DecodeErrorReset
{
    ~DecodeErrorReset() { TileBuilder::setTestDecodeError(QString()); }
};

// 写盘失败注入复位 RAII。
struct SinkWriteErrorReset
{
    ~SinkWriteErrorReset() { TileBuilder::setTestSinkWriteError(QString()); }
};

// 整图分配失败注入复位 RAII。
struct WholeAllocFailReset
{
    ~WholeAllocFailReset() { RegionProvider::setTestWholeImageAllocFail(false); }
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
        // #92：GUI 线程零同步读盘——未命中立即返回空图，只把块排进后台队列。
        CHECK(source->cachedTile(0, 0, 0).isNull());
        CHECK(source->pendingDiskReads() + source->inflightDiskReads() == 1);
        CHECK(source->cacheBytes() == 0);
        // 同一块重复请求严格去重（不会多排一条）。
        CHECK(source->cachedTile(0, 0, 0).isNull());
        CHECK(source->pendingDiskReads() + source->inflightDiskReads() == 1);
        CHECK(drainDiskReads(source));
        const QImage viaSource = source->cachedTile(0, 0, 0);
        CHECK(!direct.isNull() && !viaSource.isNull());
        CHECK(direct.size() == viaSource.size());
        CHECK(direct.pixelColor(7, 7) == viaSource.pixelColor(7, 7));
        CHECK(source->cacheBytes() > 0);

        // T3：已落盘层（异步回投）与 Heavy warm（queued 回投）都能触发 tileReady。
        int readySignals = 0;
        QObject::connect(source.get(), &ITileSource::tileReady, source.get(),
                         [&](int, int, int) { ++readySignals; });
        CHECK(source->cachedTile(0, 1, 0).isNull());   // 新块：入队后异步回投
        CHECK(drainDiskReads(source));
        CHECK(readySignals == 1);
        source->setActiveLevel(1);
        PyramidMath::TileSpan span;
        span.tx0 = 0; span.ty0 = 0; span.tx1 = 0; span.ty1 = 0;
        source->warmViewport(1, span, source);
        CHECK(waitUntil([&]() { return readySignals == 2; }));   // 投递 queued 回投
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
        for (int round = 1; round <= 2; ++round) {
            CHECK(bad->cachedTile(0, 0, 0).isNull());
            CHECK(drainDiskReads(bad));
            CHECK(failedSignals == 0);   // 前 2 轮只计数
            CHECK(bad->failureCount(0, 0, 0) == round);
        }
        CHECK(bad->cachedTile(0, 0, 0).isNull());
        CHECK(drainDiskReads(bad));
        CHECK(failedSignals == 1);   // 第 3 轮恰好发一次
        CHECK(bad->failureCount(0, 0, 0) == 3);
        CHECK(bad->cachedTile(0, 0, 0).isNull());
        CHECK(drainDiskReads(bad));
        CHECK(failedSignals == 1);   // 第 4 轮不再发
        CHECK(bad->failureCount(0, 0, 0) == 4);
    }

    // K3 T2-b / §12.3：onOverview 恰好回调 1 次，且早于 complete=1 落盘。
    // #90 单遍 + 异步队列后，「早于任何 writeTile」不再是设计目标：inflate 一结束
    // 就回投首帧，此时后台可能已经落了一部分块（这正是解耦的目的）。仍然必须成立
    // 的是「回投早于 complete manifest」——首帧不能等整座金字塔提交完。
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
            QString cbErr;
            const bool ok = TileBuilder::build(src, nullptr, &cbErr,
                [&](const QImage &ov) {
                    ++calls;
                    overviewValid = !ov.isNull() && !ov.size().isEmpty();
                    TileStore::Manifest during;
                    manifestCompleteAtCallback =
                        TileStore::load(k, &during) && during.complete;
                });
            CHECK(ok);
            CHECK(calls == 1);
            CHECK(overviewValid);
            CHECK(!manifestCompleteAtCallback);   // 回投早于 complete manifest 落盘
            QString againErr;
            CHECK(TileBuilder::build(src, nullptr, &againErr,
                [&](const QImage &) { ++calls; }));
            CHECK(calls == 1);   // 二次命中不再回调
        }
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));
    }

    // #96 轨道一：预算内整图直出（1:1），超预算 / 不给预算时一律回落单遍流式。
    // 同时覆盖账本交接：整图交出去之后额度必须继续在账（令牌持有），直到接管方
    // 显式 release()；任何出口（回调未保留令牌 / 取消 / 失败）都恰好释放一次。
    {
        QTemporaryDir wholeDir;
        CHECK(wholeDir.isValid());
        TileStore::setRootOverride(wholeDir.path() + QStringLiteral("/tiles/whole"));
        const QString src = makeSourcePng(wholeDir.path(), QStringLiteral("whole.png"));
        CHECK(!src.isEmpty());
        if (!src.isEmpty()) {
            MemoryBudgetLedger &ledger = DecodeService::instance().ledger();
            const qint64 baseInFlight = ledger.inFlightBytes();
            const qint64 baseUnderflow = ledger.underflowCount();
            const qint64 wholeEst = qint64(1200) * 900 * 4;

            // 1200×900 × 4 B/px ≈ 4.3 MB：8 MB 预算足够。
            int wholeCalls = 0;
            QSize wholeSize;
            QColor wholePixel;
            qint64 inFlightInCallback = 0;
            std::shared_ptr<TileBuilder::WholeImageReserve> held;
            QString err;
            CHECK(TileBuilder::build(src, nullptr, &err, {}, true, QSize(),
                [&](const QImage &w,
                    const std::shared_ptr<TileBuilder::WholeImageReserve> &reserve) {
                    ++wholeCalls;
                    wholeSize = w.size();
                    wholePixel = w.pixelColor(900, 450);   // 右半区
                    inFlightInCallback = ledger.inFlightBytes();
                    held = reserve;   // 模拟 queued 接管方：令牌先攥在手里
                },
                8LL * 1024 * 1024));
            CHECK(err.isEmpty());
            CHECK(wholeCalls == 1);
            CHECK(wholeSize == QSize(1200, 900));          // 原始分辨率，不是 2048 全览
            CHECK(wholePixel == QColor(20, 60, 220));
            CHECK(held);
            // 回调里额度必须在账（整图已分配、尚未被任何缓存口径接管）。
            CHECK(inFlightInCallback >= baseInFlight + wholeEst);
            // build() 已返回、接管方还没 release：额度仍然在账——无账窗口已消除。
            CHECK(ledger.inFlightBytes() >= baseInFlight + wholeEst);
            CHECK(held->bytes() == wholeEst);
            // 接管完成，显式释放一次。
            held->release();
            CHECK(held->bytes() == 0);
            CHECK(ledger.inFlightBytes() == baseInFlight);
            // 重复 release 幂等：不得二次释放（underflowCount 不能动）。
            held->release();
            held.reset();
            CHECK(ledger.inFlightBytes() == baseInFlight);
            CHECK(ledger.underflowCount() == baseUnderflow);

            // 回调不保留令牌：删除器兜底释放，同样恰好一次。
            const QString srcDrop =
                makeSourcePng(wholeDir.path(), QStringLiteral("whole-drop.png"));
            CHECK(!srcDrop.isEmpty());
            if (!srcDrop.isEmpty()) {
                int dropCalls = 0;
                QString dropErr;
                CHECK(TileBuilder::build(srcDrop, nullptr, &dropErr, {}, true, QSize(),
                    [&](const QImage &,
                        const std::shared_ptr<TileBuilder::WholeImageReserve> &) {
                        ++dropCalls;   // 故意不保留令牌
                    },
                    8LL * 1024 * 1024));
                CHECK(dropErr.isEmpty());
                CHECK(dropCalls == 1);
                CHECK(ledger.inFlightBytes() == baseInFlight);
                CHECK(ledger.underflowCount() == baseUnderflow);
            }

            // 预算为 0：不得回调整图，瓦片照样建成（单遍流式路径不受影响）。
            const QString src2 = makeSourcePng(wholeDir.path(), QStringLiteral("whole0.png"));
            CHECK(!src2.isEmpty());
            if (!src2.isEmpty()) {
                int zeroCalls = 0;
                QString err2;
                CHECK(TileBuilder::build(src2, nullptr, &err2, {}, true, QSize(),
                    [&](const QImage &,
                        const std::shared_ptr<TileBuilder::WholeImageReserve> &) {
                        ++zeroCalls;
                    }, 0));
                CHECK(err2.isEmpty());
                CHECK(zeroCalls == 0);
                TileStore::Manifest m2;
                CHECK(TileStore::load(keyFor(src2), &m2));
                CHECK(m2.complete);
                CHECK(ledger.inFlightBytes() == baseInFlight);
                CHECK(ledger.underflowCount() == baseUnderflow);
            }

            // 取消出口：整图预留已成立、回调永不发生，令牌必须由作用域析构释放一次。
            {
                HookReset hookReset;
                const QString srcCancel =
                    makeSourcePng(wholeDir.path(), QStringLiteral("whole-cancel.png"));
                CHECK(!srcCancel.isEmpty());
                if (!srcCancel.isEmpty()) {
                    std::atomic<bool> cancel{false};
                    TileBuilder::setTestHook([&]() { cancel.store(true); });
                    int cancelCalls = 0;
                    QString cancelErr;
                    CHECK(!TileBuilder::build(srcCancel, &cancel, &cancelErr, {}, true,
                        QSize(),
                        [&](const QImage &,
                            const std::shared_ptr<TileBuilder::WholeImageReserve> &) {
                            ++cancelCalls;
                        },
                        8LL * 1024 * 1024));
                    CHECK(cancelErr == QLatin1String("cancelled"));
                    CHECK(cancelCalls == 0);
                    CHECK(ledger.inFlightBytes() == baseInFlight);
                    CHECK(ledger.underflowCount() == baseUnderflow);
                    TileBuilder::setTestHook({});
                }
            }
        }
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));
    }

    // #90：单遍 + 有界异步队列后的取消路径。inflate 主循环与后台切块线程解耦后，
    // 取消必须能停下主循环、让后台线程退出并 join、且不留半成品目录。
    {
        HookReset hookReset;
        QTemporaryDir cancelDir;
        CHECK(cancelDir.isValid());
        TileStore::setRootOverride(cancelDir.path() + QStringLiteral("/tiles/cancel"));
        const QString src = makeSourcePng(cancelDir.path(), QStringLiteral("cancel.png"));
        CHECK(!src.isEmpty());
        if (!src.isEmpty()) {
            const TileStore::Key key = keyFor(src);
            std::atomic<bool> cancel{false};
            // 钩子在「已取锁 + 双重检查未命中」之后、解码之前跑一次：在这里置位
            // 取消，首个 256 行带交出去后主循环就会看到，路径完全确定。
            TileBuilder::setTestHook([&]() { cancel.store(true); });

            QString err;
            const bool ok = TileBuilder::build(src, &cancel, &err);
            CHECK(!ok);
            CHECK(err == QLatin1String("cancelled"));
            TileStore::Manifest notBuilt;
            CHECK(!TileStore::load(key, &notBuilt) || !notBuilt.complete);
            CHECK(!QDir(TileStore::storeDir(key)).exists());   // 半成品已清

            // 取消后跨进程锁必须已释放，否则同一张图再也建不了。
            CHECK(QDir().mkpath(TileStore::locksDir()));
            QLockFile lock(TileStore::locksDir() + QLatin1Char('/')
                           + QFileInfo(TileStore::storeDir(key)).fileName()
                           + QStringLiteral(".lock"));
            CHECK(lock.tryLock());
            lock.unlock();

            // 撤掉钩子与取消后，同一张图可以正常建成（队列/线程没有残留状态）。
            TileBuilder::setTestHook({});
            cancel.store(false);
            QString okErr;
            CHECK(TileBuilder::build(src, nullptr, &okErr));
            TileStore::Manifest built;
            CHECK(TileStore::load(key, &built));
            CHECK(built.complete);
        }
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));
    }

    // K5 / A10②：正常块 → 受损块不显示 → 连续坏块达到阈值 → 旧代缓存不再命中
    // → 重开自动重建并读到正确像素；同时验证源图、其他缓存、新代缓存都没被误伤。
    {
        QTemporaryDir recDir;
        CHECK(recDir.isValid());
        TileStore::setRootOverride(recDir.path() + QStringLiteral("/tiles/recover"));
        const QString src = makeSourcePng(recDir.path(), QStringLiteral("recover.png"));
        CHECK(!src.isEmpty());
        if (!src.isEmpty()) {
            QFile sf(src);
            CHECK(sf.open(QIODevice::ReadOnly));
            const QByteArray sourceHashBefore =
                QCryptographicHash::hash(sf.readAll(), QCryptographicHash::Sha256);
            sf.close();

            QString err;
            CHECK(TileBuilder::build(src, nullptr, &err));
            const TileStore::Key key = keyFor(src);
            TileStore::Manifest m;
            CHECK(TileStore::load(key, &m));
            CHECK(m.complete);

            // 另一份缓存：精准失效不得碰它。
            const QString other = makeSourcePng(recDir.path(), QStringLiteral("other.png"));
            CHECK(!other.isEmpty());
            QString otherErr;
            CHECK(TileBuilder::build(other, nullptr, &otherErr));
            const TileStore::Key otherKey = keyFor(other);
            CHECK(TileStore::dirBytes(otherKey) > 0);

            auto source = std::make_shared<TileStoreSource>(key, m, QImage(), 0);
            int corruptSignals = 0;
            int failedSignals = 0;
            QObject::connect(source.get(), &TileStoreSource::generationCorrupted, source.get(),
                [&](const QString &p, qint64 sz, qint64 mt, qint64 builtAt) {
                    ++corruptSignals;
                    CHECK(p == key.canonicalPath);
                    CHECK(sz == key.sizeBytes);
                    CHECK(mt == key.mtimeSec);
                    CHECK(builtAt == m.builtAt);
                    // 模拟接收方在后台车道执行的精确失效（生产接线在 MainWindow）。
                    TileStore::Key k;
                    k.canonicalPath = p;
                    k.sizeBytes = sz;
                    k.mtimeSec = mt;
                    CHECK(TileStore::invalidateGeneration(k, builtAt));
                    source->confirmGenerationInvalidated();   // 生产由 MainWindow 确认后调用
                });
            QObject::connect(source.get(), &ITileSource::tileFailed, source.get(),
                             [&](int, int, int) { ++failedSignals; });

            // 正常块可读、像素与源一致（#92：异步回投后取到）。
            const QImage normal = fetchTile(source, 0, 0, 0);
            CHECK(!normal.isNull());
            CHECK(normal.pixelColor(7, 7) == QColor(200, 30, 40));

            // 篡改两个不同块的 payload：坏块按 miss 处理，绝不显示脏像素。
            // #91-c：两块同处行带包 L0/0.svp，只改各自 blob 末尾两字节，互不影响（每块独立 CRC）。
            const auto tamper = [](const TileStore::Key &k, int level, int tx, int ty) {
                qint64 off = 0;
                qint32 len = 0;
                if (!TileStore::tileBlobRange(k, level, tx, ty, &off, &len) || len < 2) {
                    return false;
                }
                QFile f(TileStore::bandPath(k, level, ty));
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
            CHECK(tamper(key, 0, 1, 0));
            CHECK(tamper(key, 0, 2, 0));
            QString badErr;
            CHECK(TileStore::readTile(m, 0, 1, 0, &badErr).isNull());
            CHECK(!badErr.isEmpty());
            // #92：坏块同样先返回空图，失败记账在异步回投里进行。
            CHECK(source->cachedTile(0, 1, 0).isNull());
            CHECK(drainDiskReads(source));
            CHECK(corruptSignals == 0);   // 第 1 块：仍保留原有重试/状态栏路径
            CHECK(source->failureCount(0, 1, 0) == 1);
            CHECK(source->cachedTile(0, 2, 0).isNull());
            CHECK(drainDiskReads(source));
            CHECK(corruptSignals == 1);   // 第 2 个不同坏块：阈值到达，只请求一次
            CHECK(source->invalidationRequested());
            CHECK(failedSignals >= 1);    // A8 状态栏提示仍在
            CHECK(!source->cachedTile(0, 0, 0).isNull());   // 内存好块照常服务
            CHECK(source->cachedTile(0, 1, 0).isNull());    // 请求失效后不再读盘
            CHECK(source->pendingDiskReads() == 0);         // #92：也不再入队

            // 旧 manifest 不再命中：墓碑已持久化；活跃源保护下目录暂留，解除保护后回收。
            TileStore::Manifest after;
            CHECK(!TileStore::load(key, &after) || !after.complete);
            CHECK(TileStore::hasInvalidMarker(key));
            TileStore::unprotect(key);
            CHECK(TileStore::invalidateGeneration(key, m.builtAt));
            CHECK(TileStore::dirBytes(key) == 0);
            CHECK(TileStore::dirBytes(otherKey) > 0);
            QFile sf2(src);
            CHECK(sf2.open(QIODevice::ReadOnly));
            CHECK(QCryptographicHash::hash(sf2.readAll(), QCryptographicHash::Sha256)
                  == sourceHashBefore);
            sf2.close();

            // 重开 = 再 build：必须经过一次解码重建，并读到正确像素。
            int rebuildCalls = 0;
            QString rebuildErr;
            CHECK(TileBuilder::build(src, nullptr, &rebuildErr,
                [&](const QImage &) { ++rebuildCalls; }));
            CHECK(rebuildCalls == 1);
            TileStore::Manifest rebuilt;
            CHECK(TileStore::load(key, &rebuilt));
            CHECK(rebuilt.complete);
            auto fresh = std::make_shared<TileStoreSource>(key, rebuilt, QImage(), 0);
            const QImage t0 = fetchTile(fresh, 0, 0, 0);
            const QImage t2 = fetchTile(fresh, 0, 2, 0);
            CHECK(!t0.isNull() && !t2.isNull());
            CHECK(t0.pixelColor(7, 7) == QColor(200, 30, 40));
            CHECK(t2.pixelColor(100, 0) == QColor(20, 60, 220));

            // 新代缓存的 builtAt 不匹配旧值 → 二次请求不得误删。
            CHECK(!TileStore::invalidateGeneration(key, m.builtAt + 100000));
            CHECK(TileStore::dirBytes(key) > 0);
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

    // K5 修复：>100 个 L0 行按数值截断，rowsDoneL0 与真实保留行数一致。
    {
        QTemporaryDir manyDir;
        CHECK(manyDir.isValid());
        TileStore::setRootOverride(manyDir.path() + QStringLiteral("/tiles/manyrows"));
        TileStore::Key key;
        key.canonicalPath = QStringLiteral("D:/x/manyrows.png");
        key.sizeBytes = 920;
        key.mtimeSec = 93;
        TileStore::Manifest m;
        m.key = key;
        m.source = QSize(1000, 28000);
        m.complete = true;
        m.l0Complete = true;
        m.rowsDoneL0 = 110 * 256;
        CHECK(TileStore::writeManifest(key, m));
        const QString l0 = TileStore::storeDir(key) + QStringLiteral("/L0");
        // #91-c：L0 改成按行带打包（L0/{ty}.svp，ty 不补零），一包 100B 直接写字节。
        CHECK(QDir().mkpath(l0));
        for (int n = 0; n < 110; ++n) {
            QFile f(l0 + QLatin1Char('/') + QString::number(n) + QStringLiteral(".svp"));
            CHECK(f.open(QIODevice::WriteOnly));
            CHECK(f.write(QByteArray(100, 'x')) == 100);
        }
        CHECK(TileBuilder::enforceImageCap(key, 3000, &m, m.source));
        CHECK(!m.l0Complete);
        CHECK(QFileInfo(l0 + QStringLiteral("/0.svp")).isFile());     // 低 ty 保留
        CHECK(!QFileInfo(l0 + QStringLiteral("/109.svp")).isFile());  // 最高 ty 先删
        int highestKept = -1;
        bool seenMissing = false;
        bool prefix = true;
        for (int n = 0; n < 110; ++n) {
            const bool exists = QFileInfo(l0 + QLatin1Char('/')
                                          + QString::number(n) + QStringLiteral(".svp")).isFile();
            if (!exists) {
                seenMissing = true;   // 数值顺序删除：先缺后全缺
            } else {
                if (seenMissing) {
                    prefix = false;
                }
                highestKept = n;
            }
        }
        CHECK(prefix);
        CHECK(m.rowsDoneL0 == qMin(m.source.height(), (highestKept + 1) * 256));
        // 每包 100B + manifest/overview 等元数据；上限口径同原公式（cap + 4 KiB 余量）。
        CHECK(TileStore::dirBytes(key) <= 3000 + 4096);
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));
    }

    // K5 修复：跨层坏块语义——连续只在同一层内累计，换层清零；好块打断连续。
    {
        QTemporaryDir levelDir;
        CHECK(levelDir.isValid());
        TileStore::setRootOverride(levelDir.path() + QStringLiteral("/tiles/levels"));
        const QString src = makeSourcePng(levelDir.path(), QStringLiteral("levels.png"));
        CHECK(!src.isEmpty());
        if (!src.isEmpty()) {
            QString err;
            CHECK(TileBuilder::build(src, nullptr, &err));
            const TileStore::Key k = keyFor(src);
            TileStore::Manifest lm;
            CHECK(TileStore::load(k, &lm));
            auto srcObj = std::make_shared<TileStoreSource>(k, lm, QImage(), 0);
            int corrupted = 0;
            QObject::connect(srcObj.get(), &TileStoreSource::generationCorrupted,
                             srcObj.get(), [&](const QString &, qint64, qint64, qint64) {
                                 ++corrupted;
                             });
            // #91-c：跨层两块各在自己的行带包内写坏（只动该块 blob 末尾两字节）。
            const auto corrupt = [](const TileStore::Key &key, int level, int tx, int ty) {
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
            CHECK(corrupt(k, 0, 0, 0));
            CHECK(corrupt(k, 1, 0, 0));
            CHECK(srcObj->cachedTile(0, 0, 0).isNull());
            CHECK(drainDiskReads(srcObj));
            CHECK(corrupted == 0);
            CHECK(!fetchTile(srcObj, 0, 1, 0).isNull());   // 好块打断连续
            CHECK(srcObj->cachedTile(1, 0, 0).isNull());
            CHECK(drainDiskReads(srcObj));
            CHECK(corrupted == 0);   // 上一层观察已被好块清零，这里只算第 1 块
            CHECK(srcObj->consecutiveBadBlocks() == 1);
            srcObj->setActiveLevel(1);   // 换层再清零（同层不重置）
            CHECK(srcObj->consecutiveBadBlocks() == 0);
            srcObj->setActiveLevel(1);
            CHECK(srcObj->consecutiveBadBlocks() == 0);
        }
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));
    }

    // M1：单图上限 = min(1 GiB, max(3×源字节, 4×像素))；<8 MiB 源不设限。
    {
        struct CapReset
        {
            ~CapReset() { TileBuilder::setTestPerImageCapBytes(0); }
        } capReset;
        // 3×源（300 MiB）> 4×像素（48 MB）→ 按 3×源。
        CHECK(TileBuilder::perImageCapBytes(100LL << 20, QSize(4000, 3000)) == 300LL << 20);
        // 4×像素（384,000,000 B）> 3×源（300 MiB）→ 按 4×像素，高压缩源不被截断。
        CHECK(TileBuilder::perImageCapBytes(100LL << 20, QSize(12000, 8000))
              == qint64(4) * 12000 * 8000);
        // max 超硬顶 → 收到 1 GiB。
        CHECK(TileBuilder::perImageCapBytes(600LL << 20, QSize(20000, 12000))
              == (1LL << 30));
        // 小图（<8 MiB）不设限。
        CHECK(TileBuilder::perImageCapBytes(1LL << 20, QSize(12000, 8000)) == 0);
        CHECK(TileBuilder::perImageCapBytes(0, QSize()) == 0);

        QTemporaryDir capDir;
        CHECK(capDir.isValid());
        TileStore::setRootOverride(capDir.path() + QStringLiteral("/tiles/cap"));
        const QString src = makeSourcePng(capDir.path(), QStringLiteral("cap.png"));
        CHECK(!src.isEmpty());
        if (!src.isEmpty()) {
            const qint64 forcedCap = 16000;   // 合成图压缩后极小，强制压到阈值以下
            TileBuilder::setTestPerImageCapBytes(forcedCap);
            QString err;
            CHECK(TileBuilder::build(src, nullptr, &err));
            const TileStore::Key capKey = keyFor(src);
            TileStore::Manifest capped;
            CHECK(TileStore::load(capKey, &capped));
            CHECK(capped.complete);
            CHECK(!capped.l0Complete);   // L0 被截断，100% 走设计允许的一次整图回退
            CHECK(capped.rowsDoneL0 < 900);
            CHECK(TileStore::dirBytes(capKey) <= forcedCap + 4096);   // manifest 少量余量
            // 垫底帧与降采样层保留，fit 仍清晰。
            CHECK(QFile::exists(TileStore::storeDir(capKey) + QStringLiteral("/overview.png")));
            CHECK(!TileStore::readTile(capped, 1, 0, 0, nullptr).isNull());
        }
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));
    }

    // K5：瓦片内存按差值入账——换图求和、LRU 淘汰后下降、源销毁归零。
    {
        TileStore::Manifest lm;
        CHECK(TileStore::load(key, &lm));
        auto &ledger = DecodeService::instance().ledger();
        const qint64 baseline = ledger.tileBytes();
        CHECK(baseline == 0);
        auto a = std::make_shared<TileStoreSource>(key, lm, QImage(), 0);
        auto b = std::make_shared<TileStoreSource>(key, lm, QImage(), 0);
        a->setCacheLimitBytes(2 * 256 * 1024);
        b->setCacheLimitBytes(2 * 256 * 1024);
        // #92：6 块×2 实例全部走后台读盘，等回投落地后再对账。
        for (int tx = 0; tx < 6; ++tx) {
            CHECK(a->cachedTile(0, tx, 0).isNull());
            CHECK(b->cachedTile(0, tx, 0).isNull());
        }
        CHECK(drainDiskReads(a));
        CHECK(drainDiskReads(b));
        CHECK(a->cacheBytes() > 0);
        CHECK(b->cacheBytes() > 0);
        CHECK(ledger.tileBytes() == a->cacheBytes() + b->cacheBytes());   // 多实例不抹账
        a.reset();   // 换图：旧源销毁只减自己的份额
        CHECK(ledger.tileBytes() == b->cacheBytes());
        b.reset();   // 退出：归零
        CHECK(ledger.tileBytes() == baseline);
    }

    // K5 修复：奇数高度 600×513 的每层尾块必须写出且像素正确。
    {
        QTemporaryDir oddDir;
        CHECK(oddDir.isValid());
        TileStore::setRootOverride(oddDir.path() + QStringLiteral("/tiles/odd"));
        const QString src = makeSplitPng(oddDir.path(), QStringLiteral("odd.png"), 600, 513, 450);
        CHECK(!src.isEmpty());
        if (!src.isEmpty()) {
            QString err;
            CHECK(TileBuilder::build(src, nullptr, &err));
            const TileStore::Key k = keyFor(src);
            TileStore::Manifest m;
            CHECK(TileStore::load(k, &m));
            CHECK(m.complete);
            CHECK(m.l0Complete);
            CHECK(m.rowsDoneL0 == 513);
            const QSize s(600, 513);
            for (int l = 0; l < m.levels.size(); ++l) {
                const QSize ls = TileBuilder::levelSize(s, l);
                const int lastTy = (ls.height() + 255) / 256 - 1;
                const QImage tail = TileStore::readTile(m, l, 0, lastTy, nullptr);
                CHECK(!tail.isNull());
                CHECK(tail.height() == ls.height() - lastTy * 256);
            }
            const QImage l0tail = TileStore::readTile(m, 0, 0, 2, nullptr);
            CHECK(!l0tail.isNull());
            CHECK(l0tail.pixelColor(0, 0) == QColor(20, 60, 220));
            const QImage l1tail = TileStore::readTile(m, 1, 0, 1, nullptr);
            CHECK(!l1tail.isNull());
            CHECK(l1tail.pixelColor(0, 0) == QColor(20, 60, 220));
        }
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));
    }

    // K5 修复：跨带多层 1000×2000，每层最后一块可读且 complete 不为残缺。
    {
        QTemporaryDir tallDir;
        CHECK(tallDir.isValid());
        TileStore::setRootOverride(tallDir.path() + QStringLiteral("/tiles/tall"));
        const QString src = makeSplitPng(tallDir.path(), QStringLiteral("tall.png"), 1000, 2000, 1100);
        CHECK(!src.isEmpty());
        if (!src.isEmpty()) {
            QString err;
            CHECK(TileBuilder::build(src, nullptr, &err));
            const TileStore::Key k = keyFor(src);
            TileStore::Manifest m;
            CHECK(TileStore::load(k, &m));
            CHECK(m.complete);
            CHECK(m.l0Complete);
            CHECK(m.rowsDoneL0 == 2000);
            CHECK(m.levels.size() >= 3);
            for (int l = 0; l < m.levels.size(); ++l) {
                const TileStore::LevelDesc &d = m.levels.at(l);
                const int lastTy = d.rows - 1;
                const int lastTx = d.cols - 1;
                CHECK(!TileStore::readTile(m, l, lastTx, lastTy, nullptr).isNull());
            }
            const QImage l0tail = TileStore::readTile(m, 0, 0, 7, nullptr);
            CHECK(!l0tail.isNull());
            CHECK(l0tail.pixelColor(0, 0) == QColor(20, 60, 220));
        }
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));
    }

    // P2-3/P2-4：解码失败必须安全回落（不留半成品目录），且 BuildGuard 持锁删除后
    // 锁已释放，同一 key 可立即重新取锁。
    {
        DecodeErrorReset decodeErrorReset;
        QTemporaryDir gapDir;
        CHECK(gapDir.isValid());
        TileStore::setRootOverride(gapDir.path() + QStringLiteral("/tiles/firstpass"));
        const QString src = makeOpaqueRgbaPng(gapDir.path(), QStringLiteral("rgba.png"), 600, 400);
        CHECK(!src.isEmpty());
        if (!src.isEmpty()) {
            const RegionProvider::PngFacts facts = RegionProvider::probeFacts(src);
            CHECK(facts.valid);
            CHECK(facts.colorType == 6);   // 走 RGBA 分支

            const TileStore::Key k = keyFor(src);
            const QString store = TileStore::storeDir(k);

            TileBuilder::setTestDecodeError(QStringLiteral("alloc failed"));
            QString gapErr;
            CHECK(!TileBuilder::build(src, nullptr, &gapErr));
            CHECK(gapErr.startsWith(QStringLiteral("png-decode-failed")));
            TileStore::Manifest notBuilt;
            CHECK(!TileStore::load(k, &notBuilt) || !notBuilt.complete);
            CHECK(!QDir(store).exists());   // 半成品已清，绝不留下不透明瓦片

            // P2-4：失败清理完成后跨进程锁已释放，可立即重新取同一把锁。
            CHECK(QDir().mkpath(TileStore::locksDir()));
            QLockFile lock(TileStore::locksDir() + QLatin1Char('/')
                           + QFileInfo(store).fileName() + QStringLiteral(".lock"));
            CHECK(lock.tryLock());
            lock.unlock();

            // 撤掉注入后正常建成，alphaChecked 必须为 true（通道口径由头部决定，可信）。
            TileBuilder::setTestDecodeError(QString());
            QString okErr;
            CHECK(TileBuilder::build(src, nullptr, &okErr));
            TileStore::Manifest built;
            CHECK(TileStore::load(k, &built));
            CHECK(built.complete);
            CHECK(built.alphaChecked);
        }
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));
    }

    // M1-A：900×600 透明 RGBA PNG（左下 1/4 alpha=0）→ 4 B/px RGBA 瓦片。
    {
        QTemporaryDir alphaDir;
        CHECK(alphaDir.isValid());
        TileStore::setRootOverride(alphaDir.path() + QStringLiteral("/tiles/v2"));
        const QString src = makeTransparentRgbaPng(alphaDir.path(),
                                                   QStringLiteral("rgba-transparent.png"),
                                                   900, 600, 300, 450);
        CHECK(!src.isEmpty());
        if (!src.isEmpty()) {
            const RegionProvider::PngFacts facts = RegionProvider::probeFacts(src);
            CHECK(facts.valid);
            CHECK(facts.colorType == 6);

            QString err;
            CHECK(TileBuilder::build(src, nullptr, &err));
            CHECK(err.isEmpty());
            const TileStore::Key k = keyFor(src);
            TileStore::Manifest m;
            CHECK(TileStore::load(k, &m));
            CHECK(m.complete);
            CHECK(m.alphaChecked);
            CHECK(m.channels == 4);          // 真透明：4 B/px，不再回落整图
            CHECK(m.levels.size() == 2);     // 900×600 → 最小边 600 → 2 层

            // L0 块 (0,2) 覆盖 y=512..599，整块在透明区。
            const QImage t02 = TileStore::readTile(m, 0, 0, 2, &err);
            CHECK(!t02.isNull());
            CHECK(t02.format() == QImage::Format_RGBA8888);
            CHECK(t02.height() == 88);
            CHECK(t02.pixelColor(0, 0).alpha() == 0);
            CHECK(t02.pixelColor(200, 40).alpha() == 0);

            // L0 块 (0,1)：y=256..511，上 44 行不透明、其余透明。
            const QImage t01 = TileStore::readTile(m, 0, 0, 1, &err);
            CHECK(!t01.isNull());
            CHECK(t01.pixelColor(0, 0) == QColor(30, 120, 200, 255));
            CHECK(t01.pixelColor(0, 44).alpha() == 0);

            // 不透明区像素准确（右上）：#96 补充条款 3 起按块自适应 → 不透明块落 3ch。
            const QImage t20 = TileStore::readTile(m, 0, 2, 0, &err);
            CHECK(!t20.isNull());
            CHECK(t20.format() == QImage::Format_RGB888);
            CHECK(t20.pixelColor(100, 100) == QColor(30, 120, 200, 255));

            // L1（450×300）：透明区 alpha=0，不透明区 alpha=255。
            const QImage l1 = TileStore::readTile(m, 1, 0, 0, &err);
            CHECK(!l1.isNull());
            CHECK(l1.format() == QImage::Format_RGBA8888);
            CHECK(l1.pixelColor(0, 0).alpha() == 255);
            CHECK(l1.pixelColor(0, 200).alpha() == 0);

            // 逐像素回读一致：不透明块（3ch）与透明块（4ch）都与源图同值。
            const QImage source = QImage(src);
            bool roundTripOk = !source.isNull();
            for (int ty = 0; ty < 3 && roundTripOk; ++ty) {
                for (int tx = 0; tx < 4 && roundTripOk; ++tx) {
                    const QImage t = TileStore::readTile(m, 0, tx, ty, &err);
                    if (t.isNull()) {
                        roundTripOk = false;
                        break;
                    }
                    for (int y = 0; y < t.height() && roundTripOk; y += 11) {
                        for (int x = 0; x < t.width() && roundTripOk; x += 13) {
                            if (t.pixelColor(x, y) != source.pixelColor(tx * 256 + x,
                                                                        ty * 256 + y)) {
                                roundTripOk = false;
                            }
                        }
                    }
                }
            }
            CHECK(roundTripOk);
        }
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));
    }

    // M1-B（#96 补充条款 3 修订）：同尺寸 alpha 全 255 的 colorType 6 PNG →
    // 逐块扫 alpha 后全部落 3ch，manifest.channels 精确写 3。这样不透明 RGBA 源
    // 不再为「全 255 的 alpha」付 4 B/px 的磁盘/带宽成本，且仍能正常命中缓存
    // （PNG 的命中判据是动态的：alphaChecked && channels ∈ {3,4}）。
    {
        QTemporaryDir opaqueDir;
        CHECK(opaqueDir.isValid());
        TileStore::setRootOverride(opaqueDir.path() + QStringLiteral("/tiles/v2"));
        const QString src = makeOpaqueRgbaPng(opaqueDir.path(),
                                              QStringLiteral("rgba-opaque.png"), 900, 600);
        CHECK(!src.isEmpty());
        if (!src.isEmpty()) {
            const RegionProvider::PngFacts facts = RegionProvider::probeFacts(src);
            CHECK(facts.colorType == 6);
            QString err;
            CHECK(TileBuilder::build(src, nullptr, &err));
            CHECK(err.isEmpty());
            const TileStore::Key k = keyFor(src);
            TileStore::Manifest m;
            CHECK(TileStore::load(k, &m));
            CHECK(m.complete);
            CHECK(m.alphaChecked);
            CHECK(m.channels == 3);   // 全不透明：manifest 精确写 3
            int tileCount = 0;
            bool allRgb = true;
            bool allEqual = true;
            for (int l = 0; l < m.levels.size(); ++l) {
                const TileStore::LevelDesc ld = m.levels.at(l);
                for (int ty = 0; ty < ld.rows; ++ty) {
                    for (int tx = 0; tx < ld.cols; ++tx) {
                        const QImage t = TileStore::readTile(m, l, tx, ty, &err);
                        if (t.isNull()) {
                            allRgb = false;
                            continue;
                        }
                        ++tileCount;
                        if (t.format() != QImage::Format_RGB888) {
                            allRgb = false;
                        }
                        // 逐像素与源色一致（alpha 全 255 → RGB 与源相同）。
                        if (t.pixelColor(0, 0) != QColor(180, 40, 30, 255)) {
                            allEqual = false;
                        }
                    }
                }
            }
            CHECK(tileCount > 0);
            CHECK(allRgb);    // 所有块均 3ch
            CHECK(allEqual);
            const QImage t00 = TileStore::readTile(m, 0, 0, 0, &err);
            CHECK(!t00.isNull());
            CHECK(t00.format() == QImage::Format_RGB888);
            // overview.png 同步去 alpha（QImageReader 读回验证无 alpha 通道）。
            QImageReader ovReader(TileStore::storeDir(k) + QStringLiteral("/overview.png"));
            const QImage ovImg = ovReader.read();
            CHECK(!ovImg.isNull());
            CHECK(!ovImg.hasAlphaChannel());
        }
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));
    }

    // M1-C：奇数高度透明 PNG（600×513，下 213 行全透明）→ 每层尾块写出且 alpha=0。
    {
        QTemporaryDir oddAlphaDir;
        CHECK(oddAlphaDir.isValid());
        TileStore::setRootOverride(oddAlphaDir.path() + QStringLiteral("/tiles/v2"));
        const QString src = makeTransparentRgbaPng(oddAlphaDir.path(),
                                                   QStringLiteral("rgba-odd.png"),
                                                   600, 513, 300, 600);
        CHECK(!src.isEmpty());
        if (!src.isEmpty()) {
            QString err;
            CHECK(TileBuilder::build(src, nullptr, &err));
            CHECK(err.isEmpty());
            const TileStore::Key k = keyFor(src);
            TileStore::Manifest m;
            CHECK(TileStore::load(k, &m));
            CHECK(m.complete);
            CHECK(m.l0Complete);
            CHECK(m.channels == 4);
            CHECK(m.rowsDoneL0 == 513);
            // L0 尾块 y=512 单行全透明。
            const QImage l0tail = TileStore::readTile(m, 0, 0, 2, &err);
            CHECK(!l0tail.isNull());
            CHECK(l0tail.height() == 1);
            CHECK(l0tail.format() == QImage::Format_RGBA8888);
            CHECK(l0tail.pixelColor(0, 0).alpha() == 0);
            // L1（300×257）尾块 y=256 单行全透明。
            const QImage l1tail = TileStore::readTile(m, 1, 0, 1, &err);
            CHECK(!l1tail.isNull());
            CHECK(l1tail.height() == 1);
            CHECK(l1tail.pixelColor(0, 0).alpha() == 0);
        }
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));
    }

    // —— 终审 R1：切图出口必须「先丢弃残留整图，再归还额度」 ——
    // 旧写法（openTiledStore 一进来就 release）会让旧图 ~2.3 GB 在账本上「消失」
    // 到新图首帧为止；这里用真实账本 + 真令牌验证顺序固定且账目归零、零下溢。
    {
        auto &ledger = DecodeService::instance().ledger();
        const qint64 underflowBefore = ledger.underflowCount();
        const qint64 inFlightBefore = ledger.inFlightBytes();
        const qint64 bytes = qint64(64) << 20;
        CHECK(ledger.reserveInFlight(bytes));
        auto reserve = TileBuilder::makeWholeImageReserve(bytes);   // 接管：令牌持额度
        CHECK(reserve->bytes() == bytes);
        QImage residual(512, 256, QImage::Format_ARGB32);           // 屏上 1:1 整图
        residual.fill(Qt::red);

        bool discarded = false;
        bool accountedDuringDiscard = false;
        WholeImageGuard::discardThenRelease(
            [&]() {
                // discard 期间额度必须仍在账（否则就是无账窗口）。
                accountedDuringDiscard = reserve->bytes() == bytes;
                residual = QImage();   // 释放像素（等价于 MainWindow 的降采样换下）
                discarded = true;
            },
            reserve);

        CHECK(discarded);
        CHECK(accountedDuringDiscard);
        CHECK(residual.isNull());                     // 像素真的没了
        CHECK(reserve->bytes() == 0);                 // 之后才还额度
        CHECK(ledger.inFlightBytes() == inFlightBefore);   // 账本回到起点
        CHECK(ledger.underflowCount() == underflowBefore); // 恰好一次释放，零下溢

        // 幂等：重复 release 不会二次扣账、不会下溢。
        reserve->release();
        CHECK(ledger.inFlightBytes() == inFlightBefore);
        CHECK(ledger.underflowCount() == underflowBefore);
    }

    // —— #96 补充条款 2：编辑态拦截（纯逻辑） ——
    {
        WholeImageGuard::EditState state;   // 默认：无编辑
        state.sourceSize = QSize(32000, 9038);
        state.wholeSize = QSize(32000, 9038);
        CHECK(!WholeImageGuard::hasPixelEdits(state));

        state.netRotation = 90;
        CHECK(WholeImageGuard::hasPixelEdits(state));
        state.netRotation = 360;            // 转满一圈视为归位（rotateImage 会取模）
        CHECK(!WholeImageGuard::hasPixelEdits(state));

        state = WholeImageGuard::EditState();
        state.flipH = true;
        CHECK(WholeImageGuard::hasPixelEdits(state));
        state = WholeImageGuard::EditState();
        state.flipV = true;
        CHECK(WholeImageGuard::hasPixelEdits(state));
        state = WholeImageGuard::EditState();
        state.negative = true;
        CHECK(WholeImageGuard::hasPixelEdits(state));
        state = WholeImageGuard::EditState();
        state.gamma = 1.6;
        CHECK(WholeImageGuard::hasPixelEdits(state));
        state.gamma = 1.0;
        CHECK(!WholeImageGuard::hasPixelEdits(state));
        state.effect = 2;
        CHECK(WholeImageGuard::hasPixelEdits(state));

        // 裁剪 / 调整大小：m_sourceImage 尺寸与接管时记下的整图尺寸不同。
        state = WholeImageGuard::EditState();
        state.sourceSize = QSize(16000, 9038);
        state.wholeSize = QSize(32000, 9038);
        CHECK(WholeImageGuard::hasPixelEdits(state));
    }

    // —— #96 实测需求：冷开进度回调单调递增、收尾到 100 ——
    {
        QTemporaryDir progressDir;
        CHECK(progressDir.isValid());
        TileStore::setRootOverride(progressDir.path() + QStringLiteral("/tiles/progress"));
        const QString src = makeSplitPng(progressDir.path(), QStringLiteral("progress.png"),
                                         1200, 1600, 800);
        CHECK(!src.isEmpty());
        if (!src.isEmpty()) {
            QVector<int> percents;
            QString err;
            const bool ok = TileBuilder::build(src, nullptr, &err, {}, true, QSize(), {}, 0,
                [&percents](int p) { percents.append(p); });
            CHECK(ok);
            CHECK(err.isEmpty());
            CHECK(percents.size() >= 2);   // 至少「起点 + 100%」
            bool monotonic = true;
            for (int i = 1; i < percents.size(); ++i) {
                if (percents.at(i) < percents.at(i - 1)) {
                    monotonic = false;
                }
            }
            CHECK(monotonic);
            CHECK(percents.first() >= 0);
            CHECK(percents.first() <= 100);
            CHECK(percents.last() == 100);
        }
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));
    }

    // —— #96：取消即停（取消后不再有任何进度回投） ——
    {
        QTemporaryDir cancelDir;
        CHECK(cancelDir.isValid());
        TileStore::setRootOverride(cancelDir.path() + QStringLiteral("/tiles/cancel"));
        const QString src = makeSplitPng(cancelDir.path(), QStringLiteral("cancel.png"),
                                         1200, 1600, 800);
        CHECK(!src.isEmpty());
        if (!src.isEmpty()) {
            std::atomic<bool> cancel{false};
            QVector<int> percents;
            int sizeAtCancel = -1;
            QString err;
            const bool ok = TileBuilder::build(src, &cancel, &err, {}, true, QSize(), {}, 0,
                [&](int p) {
                    percents.append(p);
                    // 第一次进度就取消：验证「取消后不再回调」而不是「回调后再判」。
                    cancel.store(true);
                    sizeAtCancel = percents.size();
                });
            CHECK(!ok);
            CHECK(err == QLatin1String("cancelled"));
            CHECK(sizeAtCancel >= 1);
            CHECK(percents.size() == sizeAtCancel);   // 取消之后没有新增进度
        }
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));
    }

    TileStore::setRootOverride(QString());

    // —— P1-1：写盘失败绝不能被伪装成「用户取消」 ——
    // 旧实现把内层 Sink 的 m_innerFailed 折进 isCancelled()，导致写盘失败时 build()
    // 返回 "cancelled"：MainWindow 静默不回落、删掉缓存目录，还把 m_tilePreviewPath
    // 永久锁在像素动作上（旋转/导出再也点不动）。这里钉死「返回真实写盘错误」。
    {
        SinkWriteErrorReset reset;
        QTemporaryDir wfDir;
        CHECK(wfDir.isValid());
        TileStore::setRootOverride(wfDir.path() + QStringLiteral("/tiles/wf"));
        const QString src = makeSourcePng(wfDir.path(), QStringLiteral("wf.png"));
        CHECK(!src.isEmpty());
        if (!src.isEmpty()) {
            const TileStore::Key key = keyFor(src);
            TileBuilder::setTestSinkWriteError(QStringLiteral("simulated-write-failure"));
            QString err;
            const bool ok = TileBuilder::build(src, nullptr, &err);
            TileBuilder::setTestSinkWriteError(QString());
            CHECK(!ok);
            CHECK(err != QLatin1String("cancelled"));   // 关键：不能伪装成取消
            CHECK(err.contains(QStringLiteral("simulated-write-failure")));
            // 失败必须留下干净现场：无半成品、锁已释放。
            TileStore::Manifest notBuilt;
            CHECK(!TileStore::load(key, &notBuilt) || !notBuilt.complete);
            CHECK(!QDir(TileStore::storeDir(key)).exists());
            CHECK(QDir().mkpath(TileStore::locksDir()));
            QLockFile lock(TileStore::locksDir() + QLatin1Char('/')
                           + QFileInfo(TileStore::storeDir(key)).fileName()
                           + QStringLiteral(".lock"));
            CHECK(lock.tryLock());
            lock.unlock();
            // 撤掉注入后同一张图可以正常建成（队列/线程没有残留失败态）。
            QString okErr;
            CHECK(TileBuilder::build(src, nullptr, &okErr));
            TileStore::Manifest built;
            CHECK(TileStore::load(key, &built));
            CHECK(built.complete);
        }
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));
    }

    // —— P1-2：整图直出的分配失败绝不能连累单遍流式建层 ——
    // 整图只是首帧 1:1 的「锦上添花」；它分不出来时，瓦片 + 2048 全览必须照旧建成。
    {
        WholeAllocFailReset reset;
        QTemporaryDir waDir;
        CHECK(waDir.isValid());
        TileStore::setRootOverride(waDir.path() + QStringLiteral("/tiles/wholefail"));
        const QString src = makeSourcePng(waDir.path(), QStringLiteral("wholefail.png"));
        CHECK(!src.isEmpty());
        if (!src.isEmpty()) {
            RegionProvider::setTestWholeImageAllocFail(true);
            int wholeCalls = 0;
            int overviewCalls = 0;
            QString err;
            const bool ok = TileBuilder::build(src, nullptr, &err,
                [&](const QImage &ov) {
                    ++overviewCalls;
                    CHECK(!ov.isNull());
                },
                true, QSize(),
                [&](const QImage &,
                    const std::shared_ptr<TileBuilder::WholeImageReserve> &) {
                    ++wholeCalls;
                },
                8LL * 1024 * 1024);
            RegionProvider::setTestWholeImageAllocFail(false);
            CHECK(ok);                          // 单遍流式照旧成功
            CHECK(err.isEmpty());
            CHECK(wholeCalls == 0);             // 整图分不出来 → 不回调整图
            CHECK(overviewCalls == 1);          // 回落到 2048 全览首帧
            TileStore::Manifest m;
            CHECK(TileStore::load(keyFor(src), &m));
            CHECK(m.complete);
        }
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));
    }

    // —— P1-3：整图直出的「失败出口」账本必须回到零（underflow 不变、在飞归零） ——
    // 整图预留成立后解码失败：回调永不发生，令牌由作用域析构兜底释放一次。
    {
        DecodeErrorReset decodeReset;
        QTemporaryDir wfDir;
        CHECK(wfDir.isValid());
        TileStore::setRootOverride(wfDir.path() + QStringLiteral("/tiles/wholefail2"));
        const QString src = makeSourcePng(wfDir.path(), QStringLiteral("wholefail2.png"));
        CHECK(!src.isEmpty());
        if (!src.isEmpty()) {
            MemoryBudgetLedger &ledger = DecodeService::instance().ledger();
            const qint64 baseInFlight = ledger.inFlightBytes();
            const qint64 baseUnderflow = ledger.underflowCount();
            TileBuilder::setTestDecodeError(QStringLiteral("simulated-decode-failure"));
            int wholeCalls = 0;
            QString err;
            const bool ok = TileBuilder::build(src, nullptr, &err, {}, true, QSize(),
                [&](const QImage &,
                    const std::shared_ptr<TileBuilder::WholeImageReserve> &) {
                    ++wholeCalls;
                },
                8LL * 1024 * 1024);
            TileBuilder::setTestDecodeError(QString());
            CHECK(!ok);
            CHECK(err.startsWith(QStringLiteral("png-decode-failed")));
            CHECK(wholeCalls == 0);
            CHECK(ledger.inFlightBytes() == baseInFlight);
            CHECK(ledger.underflowCount() == baseUnderflow);
        }
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));
    }

    // —— P1-3：4ch RGBA（colorType 6）整图直出：像素与 alpha 必须原样 ——
    {
        QTemporaryDir rgbaDir;
        CHECK(rgbaDir.isValid());
        TileStore::setRootOverride(rgbaDir.path() + QStringLiteral("/tiles/whoorgba"));
        const QString src = makeTransparentRgbaPng(rgbaDir.path(),
                                                   QStringLiteral("whole-rgba.png"),
                                                   1200, 900, 450, 600);
        CHECK(!src.isEmpty());
        if (!src.isEmpty()) {
            MemoryBudgetLedger &ledger = DecodeService::instance().ledger();
            const qint64 baseInFlight = ledger.inFlightBytes();
            const qint64 baseUnderflow = ledger.underflowCount();
            QImage got;
            std::shared_ptr<TileBuilder::WholeImageReserve> held;
            QString err;
            const bool ok = TileBuilder::build(src, nullptr, &err, {}, true, QSize(),
                [&](const QImage &w,
                    const std::shared_ptr<TileBuilder::WholeImageReserve> &reserve) {
                    got = w;
                    held = reserve;
                },
                8LL * 1024 * 1024);
            CHECK(ok);
            CHECK(err.isEmpty());
            CHECK(!got.isNull());
            CHECK(got.size() == QSize(1200, 900));
            // 左下 1/4 全透明：保留 alpha；右上不透明区颜色原样。
            CHECK(got.pixelColor(10, 800).alpha() == 0);
            CHECK(got.pixelColor(1000, 100) == QColor(30, 120, 200, 255));
            if (held) {
                held->release();
            }
            CHECK(ledger.inFlightBytes() == baseInFlight);
            CHECK(ledger.underflowCount() == baseUnderflow);
        }
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));
    }

    // #93-b：带 iCCP 的 PNG 只在 useIcc=true 时走瓦片，且 L0 像素按行转成 sRGB。
    {
        QTemporaryDir iccDir;
        CHECK(iccDir.isValid());
        TileStore::setRootOverride(iccDir.path() + QStringLiteral("/tiles/icc"));
        QImage iccSrc(600, 400, QImage::Format_RGB888);
        iccSrc.fill(QColor(200, 30, 40));
        iccSrc.setColorSpace(QColorSpace(QColorSpace::AdobeRgb));
        const QString iccPath = iccDir.path() + QStringLiteral("/icc.png");
        CHECK(iccSrc.save(iccPath));
        QImage iccExpected = iccSrc;
        iccExpected.convertToColorSpace(QColorSpace::SRgb);
        const QColor iccWant = iccExpected.pixelColor(100, 100);
        CHECK(iccWant != QColor(200, 30, 40));   // 样本必须真的发生过颜色转换

        QString iccErr;
        CHECK(!TileBuilder::build(iccPath, nullptr, &iccErr, {}, false, QSize()));
        CHECK(iccErr.startsWith(QStringLiteral("not-eligible")));

        CHECK(TileBuilder::build(iccPath, nullptr, &iccErr, {}, true, QSize()));
        CHECK(iccErr.isEmpty());
        const QFileInfo iccFi(iccPath);
        TileStore::Key iccKey;
        iccKey.canonicalPath = iccFi.canonicalFilePath();
        iccKey.sizeBytes = iccFi.size();
        iccKey.mtimeSec = iccFi.lastModified().toSecsSinceEpoch();
        TileStore::Manifest iccM;
        CHECK(TileStore::load(iccKey, &iccM));
        CHECK(iccM.complete);
        QString iccTerr;
        const QImage iccTile = TileStore::readTile(iccM, 0, 0, 0, &iccTerr);
        CHECK(!iccTile.isNull());
        const QColor iccGot = iccTile.pixelColor(100, 100);
        CHECK(qAbs(iccGot.red() - iccWant.red()) <= 2);
        CHECK(qAbs(iccGot.green() - iccWant.green()) <= 2);
        CHECK(qAbs(iccGot.blue() - iccWant.blue()) <= 2);
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));
    }

    TileStore::setRootOverride(QString());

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
