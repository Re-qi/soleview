#pragma once

// K3 T2：把磁盘瓦片金字塔包装成 ITileSource 的 PNG 数据源实现。
//
// 与 PyramidEngine（TIFF 适配器）并列，二者共用 ITileSource.h 的金字塔数学与
// 内存 LRU。所有公开方法只在 GUI 线程调用；后台读块结果一律 queued 回投。
// 所有权：只由 std::shared_ptr 持有，禁止 QObject parent 托管。

#include "ITileSource.h"
#include "TileRowPump.h"
#include "TileStore.h"

#include <QHash>
#include <QImage>
#include <QMutex>
#include <QSet>
#include <QVector>

#include <atomic>
#include <memory>

class TileStoreSource : public ITileSource,
                        public std::enable_shared_from_this<TileStoreSource>
{
    Q_OBJECT
public:
    // overview 仅作垫底帧载体保留；几何口径由 sourceSize（manifest.source）决定。
    // manifest.minDiskLevel > 0 时，level < minDiskLevel 的层没有磁盘瓦片，
    // cachedTile 会改为向 Heavy 车道派「源条带按需流式解码」，结果 queued 回投。
    TileStoreSource(const TileStore::Key &key, const TileStore::Manifest &manifest,
                    const QImage &overview, int perfSeq, QObject *parent = nullptr);
    ~TileStoreSource() override;

    // 只读元数据：由 manifest.levels 映射，tileW/tileH 恒为 256。
    const PyramidInfo &info() const override { return m_info; }

    // GUI 线程。命中内存 LRU 直接返回；已落盘层未命中只入后台队列，
    // 立即返回空图（overview 垫底），绝不在此同步读盘（#92）。
    // 同块失败计数 ≤2，第 3 次发 tileFailed（GUI 线程，异步回投时判定）。
    QImage cachedTile(int level, int tx, int ty) override;

    // GUI 线程。换层重置失败计数并作废在飞 warm 结果。
    void setActiveLevel(int level) override;

    // GUI 线程。false = 停止新读 + 作废已排队/在飞回投；幂等。
    void setTileRequestsEnabled(bool enabled) override;

    qint64 cacheBytes() const override { return m_cache.bytes(); }
    qint64 trimTileCache(qint64 needBytes) override;

    // Heavy 线程调用：按视口 span 预读磁盘块，queued 回投 GUI 线程填 LRU + emit tileReady。
    // self 用 shared_ptr 捕获，保证晚到结果执行时对象仍存活。
    void warmViewport(int level, const PyramidMath::TileSpan &span,
                      const std::shared_ptr<TileStoreSource> &self);

    // 测试辅助（GUI 线程）：指定块的连续失败次数；成功即清零。
    int failureCount(int level, int tx, int ty) const;

    // #92 测试/诊断辅助（GUI 线程）：已落盘层的待读队列深度与在飞读块数。
    int pendingDiskReads() const { return m_diskPending.size(); }
    int inflightDiskReads() const { return m_diskInflight.size(); }
    // #92 测试辅助：该块是否还在待读队列（不含在飞），用于断言 LIFO 有界丢最旧。
    bool diskTileQueued(int level, int tx, int ty) const
    {
        return m_diskQueued.contains(tileKey(level, tx, ty));
    }
    // #92 测试辅助：待读队列队头（下一个派发的块，即最新视口）；空队列返回 false。
    bool diskQueueHead(int *level, int *tx, int *ty) const
    {
        if (m_diskPending.isEmpty()) {
            return false;
        }
        const DiskTileReq &head = m_diskPending.first();
        if (level) *level = head.level;
        if (tx) *tx = head.tx;
        if (ty) *ty = head.ty;
        return true;
    }
    // provisional 测试辅助（GUI 线程）：按需条带在飞数，用于断言 commit 前后的切换点。
    int inflightOnDemandBands() const { return m_onDemandInflight.size(); }

    // A10② 测试辅助：连续坏块计数 / 是否已请求失效这一代缓存。
    int consecutiveBadBlocks() const { return m_consecutiveBadBlocks; }
    bool invalidationRequested() const { return m_invalidationRequested; }

    // K5 账本测试辅助：收紧内存 LRU 上限验证「淘汰后 tileBytes 跟着降」。
    void setCacheLimitBytes(qint64 limit) { m_cacheLimitBytes = qMax<qint64>(0, limit); }

    // K2③：按需层的瓦片是否也要按当前「使用 ICC」开关做 sRGB 转换。
    // 默认 true（与 TileBuilder 的逐带转换同口径）；关掉 ICC 的视图必须重开一次源。
    void setUseIcc(bool useIcc) { m_useIcc = useIcc; }

    // level < 磁盘闸门：该层此刻不允许读盘，靠源条带流式解码。
    // 闸门默认 = manifest.minDiskLevel；冷开 provisional 期被 holdDiskLevels() 顶到
    // 全层按需，commitDiskLevels() 之后才降回 manifest.minDiskLevel。
    // Heavy 线程（warmViewport）也会读它，所以闸门是原子量。
    bool isOnDemandLevel(int level) const
    {
        return level >= 0 && level < m_diskFloor.load(std::memory_order_acquire);
    }

    // A10②：接收方确认这一代已持久化失效后调用；此后本源只读内存 LRU，不再碰磁盘。
    // #92：同时清空待读队列并自增 generation，作废已在飞的读盘回投。
    void confirmGenerationInvalidated();

    // 冷开 provisional（GUI 线程）：建层尚未完成时把磁盘闸门顶到「全层按需」，
    // 一行磁盘都不碰——既不会读到半写瓦片，也不会把「还没写」误记成坏块（A10②）。
    // 必须在启用瓦片请求前调用；commitDiskLevels() 之后调用无效（闸门只降不升）。
    void holdDiskLevels();

    // 建层完成（TileBuilder::commitBuild 之后，GUI 线程）一次性放行磁盘读：
    // 闸门降到 manifest.minDiskLevel。不 bump generation（几何不变，在飞按需结果仍有效），
    // 不碰坏块计数；provisional 期没有任何磁盘任务在飞，故无陈旧在飞任务。
    void commitDiskLevels();

    // #104 阶段二（GUI 线程）：把冷开时那份「临时清单」换成真正落盘的清单，并放行磁盘读。
    // 几何（source / 逐层尺寸）必须与建源时的临时清单完全一致——临时清单本来就是按
    // TileBuilder 的同一套纯函数算出来的，一致才是常态；不一致说明建层走了别的口径，
    // 此时返回 false，调用方退回「整源重建」，绝不原地换几何。
    // 成功返回 true：此后 builtAt / channels / minDiskLevel 都以落盘清单为准
    // （A10② 的失效代次必须用真实 builtAt，否则 invalidateGeneration 会因代次不符跳过）。
    bool adoptBuiltManifest(const TileStore::Manifest &built);

signals:
    // A10②：连续坏块（不同的块）达到 kConsecutiveBadThreshold 时在 GUI 线程发一次。
    // 参数为该源缓存的完整键 + 建层时间；接收方按此精确失效这一代，不碰新缓存/源图。
    void generationCorrupted(const QString &canonicalPath, qint64 sizeBytes,
                             qint64 mtimeSec, qint64 builtAt);

private:
    static quint64 tileKey(int level, int tx, int ty);
    // 该块是否已被某个在飞按需条带覆盖；覆盖了就绝不重复排队 / 重复读盘。
    bool coveredByOnDemandBand(int level, int tx, int ty) const;
    // 连续坏块记账：同一块重试不重复计数，读到好块即清零；达到阈值只请求一次。
    void noteBadTile(int level, int tx, int ty);
    void noteGoodTile();
    // 唯一权威是 m_cache.bytes()：每次缓存变更后用差值回填账本，漏回填下次自动纠正。
    void syncLedgerBytes();
    void applyWarmResult(quint64 generation, int level,
                         const QVector<QPair<int, int>> &coords,
                         const QVector<QImage> &tiles,
                         const QVector<QPair<int, int>> &badCoords);
    void emitReadyOnGui(int level, int tx, int ty);
    void emitFailedOnGui(int level, int tx, int ty);

    // —— 已落盘层的后台并发读盘队列（#92）——
    // GUI 线程只负责入队/回投落地；worker 独占 readTile（读文件 + qUncompress
    // + CRC32），结果 queued 回投。待读按最新视口优先（前插），满时丢最旧；
    // 已缓存 / 已排队 / 已在飞三种键严格去重，杜绝同一块重复读盘。
    struct DiskTileReq
    {
        int level = 0;
        int tx = 0;
        int ty = 0;
    };
    void enqueueDiskTile(int level, int tx, int ty);
    void pumpDiskQueue();
    void applyDiskTileResult(quint64 generation, const DiskTileReq &req, const QImage &tile);

    // —— 按需层（level < manifest.minDiskLevel）的 GUI 线程队列 ——
    // 一次只跑一条带作业（Heavy 车道串行），视图滚动时按 LIFO 抢最新视口。
    struct OnDemandBandReq
    {
        int level = 0;
        int ty = 0;
        int txMin = 0;
        int txMax = 0;
    };
    void enqueueOnDemandBand(int level, int tx, int ty);
    void pumpOnDemandQueue();
    void applyOnDemandResult(quint64 generation, const OnDemandBandReq &req,
                             const QVector<QPair<int, int>> &coords,
                             const QVector<QImage> &tiles, bool ok);
    // 空闲（无在飞作业）时立即关掉源文件句柄：Windows 上删图/改名不留占用。
    void closeOnDemandPumpIfIdle();
    static bool decodeBandTiles(TileRowPump::TiffStripRowPump *pump, int level, int ty,
                                int txMin, int txMax, int channels, const QSize &sourceSize,
                                bool useIcc, QVector<QPair<int, int>> *coords,
                                QVector<QImage> *tiles, QString *err);

    TileStore::Key m_key;
    TileStore::Manifest m_manifest;
    // m_manifest 会被 adoptBuiltManifest() 在 GUI 线程整体换掉，而 warmViewport 在 Heavy
    // 线程读它（channels / readTile 的 key），所以换与读都必须持锁。GUI 线程内部的
    // 读写（pumpDiskQueue / pumpOnDemandQueue / noteBadTile）不需要锁。
    mutable QMutex m_manifestMutex;
    PyramidInfo m_info;
    QImage m_overview;
    PyramidTileCache m_cache;
    int m_perfSeq = 0;
    int m_activeLevel = -1;
    // enabled/generation 会被 Heavy 线程的按需作业读取，必须是原子量。
    std::atomic<bool> m_enabled{true};
    std::atomic<quint64> m_generation{0};
    // 磁盘闸门：manifest.minDiskLevel 是「磁盘上写了哪些层」的真源且建源后永不变；
    // m_diskFloor 是「此刻允许读哪些层」的运行时闸门（warmViewport 在 Heavy 线程也读），
    // 只允许在 commitDiskLevels() 里下降一次。
    std::atomic<int> m_diskFloor{0};
    bool m_diskCommitted = false;   // 仅 GUI 线程
    QHash<quint64, int> m_failCounts;
    int m_consecutiveBadBlocks = 0;
    quint64 m_lastBadTile = 0;
    bool m_invalidationRequested = false;
    bool m_stopDiskReads = false;   // 请求失效后不再反复读坏块，杜绝重试风暴
    qint64 m_accountedBytes = 0;    // 已记入账本的瓦片字节（delta 基准）
    qint64 m_cacheLimitBytes = 64LL << 20;   // 内存 LRU 上限 64 MiB

    // —— 已落盘层读盘队列（仅 GUI 线程访问）——
    QVector<DiskTileReq> m_diskPending;   // 队头 = 最新视口（LIFO）
    QSet<quint64> m_diskQueued;           // 待读去重
    QSet<quint64> m_diskInflight;         // 在飞去重（回投时按块键精确摘除）

    // —— 按需层状态（除 m_pumpMutex 保护的泵池外，其余仅 GUI 线程访问）——
    // 多 band 并发（用户反馈「拖拽/缩放时按需层单飞阻塞」）：
    // 之前 m_onDemandRunning 是 bool，一次只跑 1 个 band；现在最多
    // kMaxOnDemandInflight 个**互不重叠**的 band 并发，各自独占一把只读源句柄
    //（条带之间在 TIFF 文件里彼此独立，零冲突）。最新视口仍 LIFO 优先，
    // 去重 / 取消 / MemoryBudgetLedger 记账口径不变。
    QVector<OnDemandBandReq> m_onDemandPending;   // 队头 = 最新视口（LIFO）
    QVector<OnDemandBandReq> m_onDemandInflight;  // 在飞作业（空 = 没有）
    QMutex m_pumpMutex;
    // 泵池：每个在飞 band 一把独立只读句柄，按 band 键复用；空闲即关，
    // Windows 上删图/改名不留占用。
    QHash<quint64, std::shared_ptr<TileRowPump::TiffStripRowPump>> m_onDemandPumps;
    bool m_useIcc = true;

    static quint64 onDemandBandKey(const OnDemandBandReq &req)
    {
        return (quint64(quint32(req.level)) << 32) | quint64(quint32(req.ty));
    }

    static constexpr int kConsecutiveBadThreshold = 2;   // 交接单 §4 A10②
    static constexpr int kMaxOnDemandBands = 16;         // 待读条带上限（最旧即弃）
    // #92 待读块上限：与 PyramidEngine 待读栈同口径（256）。单屏最多 160 块，
    // 快速平移只会让旧视口的块排队后被丢弃，不堆积。
    static constexpr int kMaxDiskQueue = 256;
    // 在飞 band 上限：物理核一半，最多 4，最少 1。按需解码是 IO+解压混合，
    // 再多只抢带宽与内存预算（每 band 一把句柄 + 一段行带缓冲）。
    int maxOnDemandInflight() const;
};
