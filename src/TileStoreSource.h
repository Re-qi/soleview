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

    // GUI 线程。命中内存 LRU 直接返回；未命中同步读盘一次并回填。
    // 同块失败计数 ≤2，第 3 次发 tileFailed（GUI 线程）。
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

    // A10② 测试辅助：连续坏块计数 / 是否已请求失效这一代缓存。
    int consecutiveBadBlocks() const { return m_consecutiveBadBlocks; }
    bool invalidationRequested() const { return m_invalidationRequested; }

    // K5 账本测试辅助：收紧内存 LRU 上限验证「淘汰后 tileBytes 跟着降」。
    void setCacheLimitBytes(qint64 limit) { m_cacheLimitBytes = qMax<qint64>(0, limit); }

    // K2③：按需层的瓦片是否也要按当前「使用 ICC」开关做 sRGB 转换。
    // 默认 true（与 TileBuilder 的逐带转换同口径）；关掉 ICC 的视图必须重开一次源。
    void setUseIcc(bool useIcc) { m_useIcc = useIcc; }

    // level < manifest.minDiskLevel：该层没有磁盘瓦片，靠源条带流式解码。
    bool isOnDemandLevel(int level) const
    {
        return level >= 0 && level < m_manifest.minDiskLevel;
    }

    // A10②：接收方确认这一代已持久化失效后调用；此后本源只读内存 LRU，不再碰磁盘。
    void confirmGenerationInvalidated() { m_stopDiskReads = true; }

signals:
    // A10②：连续坏块（不同的块）达到 kConsecutiveBadThreshold 时在 GUI 线程发一次。
    // 参数为该源缓存的完整键 + 建层时间；接收方按此精确失效这一代，不碰新缓存/源图。
    void generationCorrupted(const QString &canonicalPath, qint64 sizeBytes,
                             qint64 mtimeSec, qint64 builtAt);

private:
    static quint64 tileKey(int level, int tx, int ty);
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
    PyramidInfo m_info;
    QImage m_overview;
    PyramidTileCache m_cache;
    int m_perfSeq = 0;
    int m_activeLevel = -1;
    // enabled/generation 会被 Heavy 线程的按需作业读取，必须是原子量。
    std::atomic<bool> m_enabled{true};
    std::atomic<quint64> m_generation{0};
    QHash<quint64, int> m_failCounts;
    int m_consecutiveBadBlocks = 0;
    quint64 m_lastBadTile = 0;
    bool m_invalidationRequested = false;
    bool m_stopDiskReads = false;   // 请求失效后不再反复读坏块，杜绝重试风暴
    qint64 m_accountedBytes = 0;    // 已记入账本的瓦片字节（delta 基准）
    qint64 m_cacheLimitBytes = 64LL << 20;   // 内存 LRU 上限 64 MiB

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
    // 在飞 band 上限：物理核一半，最多 4，最少 1。按需解码是 IO+解压混合，
    // 再多只抢带宽与内存预算（每 band 一把句柄 + 一段行带缓冲）。
    int maxOnDemandInflight() const;
};
