#include "TileStoreSource.h"

#include "DecodeService.h"
#include "PerfProbe.h"

#include <QCoreApplication>
#include <QMetaObject>
#include <QPair>
#include <QThread>
#include <QVector>

namespace {

// 线程亲和判定：cachedTile 只在 GUI 线程被调；warm 结果由 Heavy 线程 queued 回来。
bool onGuiThread(const QObject *obj)
{
    return QThread::currentThread() == obj->thread();
}

} // namespace

TileStoreSource::TileStoreSource(const TileStore::Key &key,
                                 const TileStore::Manifest &manifest,
                                 const QImage &overview, int perfSeq, QObject *parent)
    : ITileSource(parent)
    , m_key(key)
    , m_manifest(manifest)
    , m_overview(overview)
    , m_perfSeq(perfSeq)
{
    // 活跃源保护：清缓存/全局 LRU 不得删掉当前正在读的这一代（换图时短暂并存）。
    TileStore::protect(m_key);
    // info().levels：逐层映射 manifest 的 LevelDesc，tileW/tileH 恒为 256。
    m_info.valid = true;
    m_info.tiled = true;
    m_info.hasReduced = !manifest.levels.isEmpty();
    m_info.width = manifest.source.width();
    m_info.height = manifest.source.height();
    m_info.tileW = TileStore::kTileSize;
    m_info.tileH = TileStore::kTileSize;
    for (const TileStore::LevelDesc &d : manifest.levels) {
        PyramidLevel lv;
        lv.width = d.width;
        lv.height = d.height;
        lv.tileW = TileStore::kTileSize;
        lv.tileH = TileStore::kTileSize;
        m_info.levels.append(lv);
    }
}

TileStoreSource::~TileStoreSource()
{
    TileStore::unprotect(m_key);
    // 源销毁：记账归零（换图/退出都不留幽灵字节）。
    if (m_accountedBytes > 0) {
        DecodeService::instance().ledger().subTileBytes(m_accountedBytes);
        m_accountedBytes = 0;
    }
}

qint64 TileStoreSource::trimTileCache(qint64 needBytes)
{
    Q_UNUSED(needBytes);
    const qint64 before = m_cache.bytes();
    if (before <= 0) {
        return 0;
    }
    m_cache.clear();   // 磁盘瓦片可重建；一次性清掉，垫底 overview 仍在
    syncLedgerBytes();
    return before;
}

void TileStoreSource::syncLedgerBytes()
{
    const qint64 now = m_cache.bytes();
    const qint64 delta = now - m_accountedBytes;
    if (delta > 0) {
        DecodeService::instance().ledger().addTileBytes(delta);
    } else if (delta < 0) {
        DecodeService::instance().ledger().subTileBytes(-delta);
    }
    m_accountedBytes = now;
}

quint64 TileStoreSource::tileKey(int level, int tx, int ty)
{
    // 与 PyramidEngine::tileKey 同构：level/tx/ty 打包，不产生第二套键空间。
    return (quint64(quint32(level)) << 40) | (quint64(quint32(tx)) << 20)
           | quint64(quint32(ty));
}

QImage TileStoreSource::cachedTile(int level, int tx, int ty)
{
    if (!m_enabled || level < 0 || level >= m_info.levels.size() || tx < 0 || ty < 0) {
        return QImage();
    }
    const quint64 key = tileKey(level, tx, ty);
    const QImage cached = m_cache.find(key);
    if (!cached.isNull()) {
        return cached;
    }
    // A10②：已请求失效后只读内存 LRU，不再每帧重读坏块（无重试风暴）。
    if (m_stopDiskReads) {
        return QImage();
    }
    QString err;
    const QImage tile = TileStore::readTile(m_manifest, level, tx, ty, &err);
    if (tile.isNull()) {
        const int n = ++m_failCounts[key];
        if (n == 3) {
            emitFailedOnGui(level, tx, ty);
        }
        noteBadTile(level, tx, ty);
        return QImage();
    }
    noteGoodTile();
    m_failCounts.remove(key);
    m_cache.insert(key, tile, m_cacheLimitBytes);
    syncLedgerBytes();
    if (m_perfSeq != 0) {
        PerfProbe::mark(m_perfSeq, "tile-read",
                        QStringLiteral("L%1 %2x%3").arg(level).arg(tx).arg(ty)
                            .toUtf8().constData());
    }
    emitReadyOnGui(level, tx, ty);
    return tile;
}

void TileStoreSource::setActiveLevel(int level)
{
    if (level == m_activeLevel) {
        return;
    }
    m_activeLevel = level;
    // 换层即丢弃旧层未开始的请求；失败计数同 PyramidEngine 语义清零。
    m_failCounts.clear();
    // A10②：坏块「连续」只在当前层内累计；换层不把上一层的观察带过来。
    m_consecutiveBadBlocks = 0;
    m_lastBadTile = 0;
    ++m_generation;
}

void TileStoreSource::setTileRequestsEnabled(bool enabled)
{
    if (m_enabled == enabled) {
        return;   // 幂等
    }
    m_enabled = enabled;
    if (!enabled) {
        ++m_generation;   // 作废已排队/在飞的 warm 结果
    }
}

int TileStoreSource::failureCount(int level, int tx, int ty) const
{
    return m_failCounts.value(tileKey(level, tx, ty), 0);
}

void TileStoreSource::noteBadTile(int level, int tx, int ty)
{
    // A10②：同一块的重试不算新的连续坏块；读到好块清零。达到阈值只请求一次失效，
    // 由接收方在后台按 key+builtAt 精确处理，本源立即停止磁盘重试（垫底总览仍在）。
    if (m_invalidationRequested) {
        return;
    }
    const quint64 key = tileKey(level, tx, ty);
    if (key == m_lastBadTile) {
        return;
    }
    m_lastBadTile = key;
    if (++m_consecutiveBadBlocks < kConsecutiveBadThreshold) {
        return;
    }
    m_invalidationRequested = true;
    // 不在请求时立即停读：失效可能失败/被锁占用，先保留现有 A8 回退行为；
    // 只有接收方确认墓碑落盘后 confirmGenerationInvalidated() 才停磁盘读。
    emit generationCorrupted(m_key.canonicalPath, m_key.sizeBytes, m_key.mtimeSec,
                             m_manifest.builtAt);
    emitFailedOnGui(level, tx, ty);   // 复用 A8 状态栏提示，不新增文案
}

void TileStoreSource::noteGoodTile()
{
    m_lastBadTile = 0;
    m_consecutiveBadBlocks = 0;
}

void TileStoreSource::warmViewport(int level, const PyramidMath::TileSpan &span,
                                   const std::shared_ptr<TileStoreSource> &self)
{
    if (!self || level < 0 || level >= self->m_info.levels.size()) {
        return;
    }
    const quint64 generation = self->m_generation;
    QVector<QPair<int, int>> coords;
    QVector<QImage> tiles;
    QVector<QPair<int, int>> badCoords;
    for (int ty = span.ty0; ty <= span.ty1; ++ty) {
        for (int tx = span.tx0; tx <= span.tx1; ++tx) {
            QString err;
            const QImage tile = TileStore::readTile(self->m_manifest, level, tx, ty, &err);
            if (tile.isNull()) {
                badCoords.append(qMakePair(tx, ty));
                continue;
            }
            coords.append(qMakePair(tx, ty));
            tiles.append(tile);
        }
    }
    if (coords.isEmpty() && badCoords.isEmpty()) {
        return;
    }
    // 复用既有 queued 回投：坏块坐标也带回 GUI 线程再记账，避免在 Heavy 线程写成员。
    QMetaObject::invokeMethod(self.get(),
        [self, generation, level, coords, tiles, badCoords]() {
        self->applyWarmResult(generation, level, coords, tiles, badCoords);
    }, Qt::QueuedConnection);
}

void TileStoreSource::applyWarmResult(int generation, int level,
                                      const QVector<QPair<int, int>> &coords,
                                      const QVector<QImage> &tiles,
                                      const QVector<QPair<int, int>> &badCoords)
{
    // 晚到结果：换层/禁用后 generation 已自增，整批作废。
    if (generation != int(m_generation) || !m_enabled || coords.size() != tiles.size()) {
        return;
    }
    for (const QPair<int, int> &bad : badCoords) {
        noteBadTile(level, bad.first, bad.second);
    }
    for (int i = 0; i < coords.size(); ++i) {
        const int tx = coords.at(i).first;
        const int ty = coords.at(i).second;
        const quint64 key = tileKey(level, tx, ty);
        noteGoodTile();   // warm 回投的好块同样打断「连续坏块」
        m_failCounts.remove(key);
        m_cache.insert(key, tiles.at(i), m_cacheLimitBytes);
        syncLedgerBytes();
        emit tileReady(level, tx, ty);
    }
}

void TileStoreSource::emitReadyOnGui(int level, int tx, int ty)
{
    if (onGuiThread(this)) {
        emit tileReady(level, tx, ty);
    } else {
        QMetaObject::invokeMethod(this, [this, level, tx, ty]() {
            emit tileReady(level, tx, ty);
        }, Qt::QueuedConnection);
    }
}

void TileStoreSource::emitFailedOnGui(int level, int tx, int ty)
{
    if (onGuiThread(this)) {
        emit tileFailed(level, tx, ty);
    } else {
        QMetaObject::invokeMethod(this, [this, level, tx, ty]() {
            emit tileFailed(level, tx, ty);
        }, Qt::QueuedConnection);
    }
}
