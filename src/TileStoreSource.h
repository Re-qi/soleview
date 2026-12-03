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

    // Heavy 线程调用：按视口 span 预读磁盘块，queued 回投 GUI 线程填 LRU + emit tileReady。
    // self 用 shared_ptr 捕获，保证晚到结果执行时对象仍存活。
    void warmViewport(int level, const PyramidMath::TileSpan &span,
                      const std::shared_ptr<TileStoreSource> &self);

    // 测试辅助（GUI 线程）：指定块的连续失败次数；成功即清零。
    int failureCount(int level, int tx, int ty) const;

private:
    static quint64 tileKey(int level, int tx, int ty);
    void applyWarmResult(int generation, int level,
                         const QVector<QPair<int, int>> &coords,
                         const QVector<QImage> &tiles);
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
    static constexpr qint64 kCacheLimitBytes = 64LL << 20;   // 内存 LRU 上限 64 MiB
};
