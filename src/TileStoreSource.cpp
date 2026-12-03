#include "TileStoreSource.h"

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

TileStoreSource::~TileStoreSource() = default;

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
    QString err;
    const QImage tile = TileStore::readTile(m_manifest, level, tx, ty, &err);
    if (tile.isNull()) {
        const int n = ++m_failCounts[key];
        if (n == 3) {
            emitFailedOnGui(level, tx, ty);
        }
        return QImage();
    }
    m_failCounts.remove(key);
    m_cache.insert(key, tile, kCacheLimitBytes);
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

void TileStoreSource::warmViewport(int level, const PyramidMath::TileSpan &span,
                                   const std::shared_ptr<TileStoreSource> &self)
{
    if (!self || level < 0 || level >= self->m_info.levels.size()) {
        return;
    }
    const quint64 generation = self->m_generation;
    QVector<QPair<int, int>> coords;
    QVector<QImage> tiles;
    for (int ty = span.ty0; ty <= span.ty1; ++ty) {
        for (int tx = span.tx0; tx <= span.tx1; ++tx) {
            QString err;
            const QImage tile = TileStore::readTile(self->m_manifest, level, tx, ty, &err);
            if (tile.isNull()) {
                continue;
            }
            coords.append(qMakePair(tx, ty));
            tiles.append(tile);
        }
    }
    if (coords.isEmpty()) {
        return;
    }
    QMetaObject::invokeMethod(self.get(), [self, generation, level, coords, tiles]() {
        self->applyWarmResult(generation, level, coords, tiles);
    }, Qt::QueuedConnection);
}

void TileStoreSource::applyWarmResult(int generation, int level,
                                      const QVector<QPair<int, int>> &coords,
                                      const QVector<QImage> &tiles)
{
    // 晚到结果：换层/禁用后 generation 已自增，整批作废。
    if (generation != int(m_generation) || !m_enabled || coords.size() != tiles.size()) {
        return;
    }
    for (int i = 0; i < coords.size(); ++i) {
        const int tx = coords.at(i).first;
        const int ty = coords.at(i).second;
        const quint64 key = tileKey(level, tx, ty);
        m_failCounts.remove(key);
        m_cache.insert(key, tiles.at(i), kCacheLimitBytes);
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
