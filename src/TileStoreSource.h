#pragma once

// K3 T2：把磁盘瓦片金字塔包装成 ITileSource 的 PNG 数据源实现。
//
// 与 PyramidEngine（TIFF 适配器）并列，二者共用 ITileSource.h 的金字塔数学与
// 内存 LRU。所有公开方法只在 GUI 线程调用；后台读块结果一律 queued 回投。
// 所有权：只由 std::shared_ptr 持有，禁止 QObject parent 托管。

#include "ITileSource.h"
#include "TileStore.h"

#include <QHash>
#include <QImage>
#include <QVector>

#include <memory>

class TileStoreSource : public ITileSource
{
    Q_OBJECT
public:
    // overview 仅作垫底帧载体保留；几何口径由 sourceSize（manifest.source）决定。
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
    void applyWarmResult(int generation, int level,
                         const QVector<QPair<int, int>> &coords,
                         const QVector<QImage> &tiles,
                         const QVector<QPair<int, int>> &badCoords);
    void emitReadyOnGui(int level, int tx, int ty);
    void emitFailedOnGui(int level, int tx, int ty);

    TileStore::Key m_key;
    TileStore::Manifest m_manifest;
    PyramidInfo m_info;
    QImage m_overview;
    PyramidTileCache m_cache;
    int m_perfSeq = 0;
    int m_activeLevel = -1;
    bool m_enabled = true;
    quint64 m_generation = 0;
    QHash<quint64, int> m_failCounts;
    int m_consecutiveBadBlocks = 0;
    quint64 m_lastBadTile = 0;
    bool m_invalidationRequested = false;
    bool m_stopDiskReads = false;   // 请求失效后不再反复读坏块，杜绝重试风暴
    qint64 m_accountedBytes = 0;    // 已记入账本的瓦片字节（delta 基准）
    qint64 m_cacheLimitBytes = 64LL << 20;   // 内存 LRU 上限 64 MiB
    static constexpr int kConsecutiveBadThreshold = 2;   // 交接单 §4 A10②
};
