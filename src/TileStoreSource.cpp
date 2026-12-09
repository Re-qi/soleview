#include "TileStoreSource.h"

#include "DecodeService.h"
#include "MemoryBudgetLedger.h"
#include "PerfProbe.h"

#include <QCoreApplication>
#include <QMetaObject>
#include <QPair>
#include <QThread>
#include <QVector>

#include <atomic>
#include <new>
#include <vector>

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
    // 没有在飞作业的哨兵：空 vector。必须在这里显式清空，否则默认构造的
    // {level 0, ty 0, tx 0..0} 会把「首帧第一块」误判成已在飞而永不排队。
    m_onDemandInflight.clear();
    // 活跃源保护：清缓存/全局 LRU 不得删掉当前正在读的这一代（换图时短暂并存）。
    TileStore::protect(m_key);
    // 按需层每块都是现解现用，内存 LRU 要放得下一屏：96 MiB ≈ 384 块 256² RGBA。
    // 只对巨图的按需模式抬高；全层落盘的普通图仍按 64 MiB（与改造前一致）。
    if (manifest.minDiskLevel > 0) {
        m_cacheLimitBytes = 96LL << 20;
    }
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
    // 磁盘闸门默认等于真源：与改造前逐层判定 100% 一致。
    m_diskFloor.store(qMax(0, manifest.minDiskLevel), std::memory_order_release);
}

void TileStoreSource::holdDiskLevels()
{
    if (m_diskCommitted) {
        return;   // 闸门只降不升：已放行过磁盘读的源绝不能被顶回全按需
    }
    m_diskFloor.store(qMax(0, m_info.levels.size()), std::memory_order_release);
    // 全层按需时每块都是现解现用，内存 LRU 要放得下一屏（与按需模式同口径）。
    m_cacheLimitBytes = qMax(m_cacheLimitBytes, qint64(96) << 20);
}

void TileStoreSource::commitDiskLevels()
{
    if (m_diskCommitted) {
        return;   // 幂等
    }
    m_diskCommitted = true;
    // 只降闸门，不动 manifest / generation / 坏块计数：几何不变，在飞按需结果仍有效。
    m_diskFloor.store(qMax(0, m_manifest.minDiskLevel), std::memory_order_release);
}

bool TileStoreSource::adoptBuiltManifest(const TileStore::Manifest &built)
{
    if (m_diskCommitted) {
        return false;   // 已放行过磁盘读的源绝不能被换清单（闸门只降不升）
    }
    if (built.source != m_info.size() || built.levels.size() != m_info.levels.size()) {
        return false;
    }
    for (int i = 0; i < built.levels.size(); ++i) {
        const TileStore::LevelDesc &d = built.levels.at(i);
        const PyramidLevel &lv = m_info.levels.at(i);
        if (d.width != lv.width || d.height != lv.height) {
            return false;
        }
    }
    {
        QMutexLocker lock(&m_manifestMutex);
        m_manifest = built;
    }
    // 闸门必须在清单换好之后才降：Heavy 线程只有在闸门放行后才会走 readTile 读新清单。
    commitDiskLevels();
    return true;
}

bool TileStoreSource::coveredByOnDemandBand(int level, int tx, int ty) const
{
    for (const OnDemandBandReq &f : m_onDemandInflight) {
        if (f.level == level && f.ty == ty && tx >= f.txMin && tx <= f.txMax) {
            return true;
        }
    }
    return false;
}

TileStoreSource::~TileStoreSource()
{
    TileStore::unprotect(m_key);
    // 按需泵句柄随析构一起关（空闲时通常已关；这里只是兜底，绝不阻塞析构）。
    {
        QMutexLocker lock(&m_pumpMutex);
        m_onDemandPumps.clear();
    }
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
    if (!m_enabled.load(std::memory_order_acquire) || level < 0
        || level >= m_info.levels.size() || tx < 0 || ty < 0) {
        return QImage();
    }
    const PyramidLevel &lv = m_info.levels.at(level);
    const int cols = (lv.width + TileStore::kTileSize - 1) / TileStore::kTileSize;
    const int rows = (lv.height + TileStore::kTileSize - 1) / TileStore::kTileSize;
    if (cols <= 0 || rows <= 0 || tx >= cols || ty >= rows) {
        return QImage();
    }
    const quint64 key = tileKey(level, tx, ty);
    const QImage cached = m_cache.find(key);
    if (!cached.isNull()) {
        return cached;
    }
    // 按需层：磁盘上压根没有这一层的瓦片（首建时按单图预算跳过了）。
    // 绝不能走 readTile —— 那会把「本来就没写」误记成坏块并触发整代失效。
    // 这里只把该行带排进队列，结果由 Heavy 车道从源条带 TIFF 流式解码后回投。
    if (isOnDemandLevel(level)) {
        // 该块是否已被某个在飞 band 覆盖？覆盖了就绝不重复排队。
        if (!coveredByOnDemandBand(level, tx, ty)) {
            enqueueOnDemandBand(level, tx, ty);
            pumpOnDemandQueue();
        }
        return QImage();
    }
    // A10②：已请求失效后只读内存 LRU，不再每帧重读坏块（无重试风暴）。
    if (m_stopDiskReads) {
        return QImage();
    }
    // #92：已落盘层的未命中一律转后台并发队列（读文件 + qUncompress + CRC32），
    // GUI 线程立即返回空图，由 TiledImageItem 用 overview 垫底；
    // 结果 queued 回投后写 LRU 并 emit tileReady 触发重绘。
    enqueueDiskTile(level, tx, ty);
    return QImage();
}

void TileStoreSource::enqueueDiskTile(int level, int tx, int ty)
{
    if (!m_enabled.load(std::memory_order_acquire) || m_stopDiskReads) {
        return;
    }
    // 旧层不再排队：与 PyramidEngine::requestTile 同语义，避免拖动时堆积过期块。
    if (m_activeLevel >= 0 && level != m_activeLevel) {
        return;
    }
    const quint64 key = tileKey(level, tx, ty);
    // 严格去重：已缓存 / 已在飞 / 已排队三种都绝不重复入队。
    if (m_cache.contains(key) || m_diskInflight.contains(key) || m_diskQueued.contains(key)) {
        return;
    }
    // commit 之后同一块可能还有按需条带在飞：让现解结果落地，绝不重复读盘。
    if (coveredByOnDemandBand(level, tx, ty)) {
        return;
    }
    // 待读栈按最新视口优先：新请求前插，满时丢最旧（队尾）。
    while (m_diskPending.size() >= kMaxDiskQueue && !m_diskPending.isEmpty()) {
        const DiskTileReq old = m_diskPending.takeLast();
        m_diskQueued.remove(tileKey(old.level, old.tx, old.ty));
    }
    DiskTileReq req;
    req.level = level;
    req.tx = tx;
    req.ty = ty;
    m_diskPending.prepend(req);
    m_diskQueued.insert(key);
    pumpDiskQueue();
}

void TileStoreSource::pumpDiskQueue()
{
    if (!m_enabled.load(std::memory_order_acquire) || m_stopDiskReads) {
        return;
    }
    // worker 只捕获 shared_ptr：本源在任何时候被释放都不会让回投悬空访问 this。
    auto self = weak_from_this().lock();
    if (!self) {
        return;
    }
    // 并发上限与按需层同口径（物理核一半，1..4）：读盘是 IO+解压混合，
    // 再多只抢带宽与内存预算。
    const int maxInflight = qMax(1, maxOnDemandInflight());
    while (m_diskInflight.size() < maxInflight && !m_diskPending.isEmpty()) {
        const DiskTileReq req = m_diskPending.takeFirst();
        const quint64 key = tileKey(req.level, req.tx, req.ty);
        m_diskQueued.remove(key);
        m_diskInflight.insert(key);
        const quint64 generation = m_generation.load(std::memory_order_acquire);
        // manifest 在建源后不再变；按值捕获，worker 线程不读 GUI 侧成员。
        const TileStore::Manifest manifest = m_manifest;

        DecodeService::instance().submit(DecodeService::Lane::Heavy,
            [self, req, generation, manifest]() {
            QString err;
            const QImage tile = TileStore::readTile(manifest, req.level, req.tx, req.ty, &err);
            QMetaObject::invokeMethod(self.get(),
                [self, generation, req, tile]() {
                self->applyDiskTileResult(generation, req, tile);
            }, Qt::QueuedConnection);
        });
    }
}

void TileStoreSource::applyDiskTileResult(quint64 generation, const DiskTileReq &req,
                                          const QImage &tile)
{
    const quint64 key = tileKey(req.level, req.tx, req.ty);
    m_diskInflight.remove(key);   // 按块键精确摘除，不误删别的在飞块
    // 过期结果（换层 / 停用 / 失效后 generation 自增）静默丢弃，绝不污染缓存。
    const bool current = generation == m_generation.load(std::memory_order_acquire)
                         && m_enabled.load(std::memory_order_acquire)
                         && (m_activeLevel < 0 || req.level == m_activeLevel);
    if (current) {
        if (tile.isNull()) {
            // 坏块语义与同步读盘时代 100% 一致：累加同块失败计数（第 3 次提示），
            // 并保留 A10② 连续坏块触发整代失效的路径。
            const int n = ++m_failCounts[key];
            if (n == 3) {
                emitFailedOnGui(req.level, req.tx, req.ty);
            }
            noteBadTile(req.level, req.tx, req.ty);
        } else {
            noteGoodTile();
            m_failCounts.remove(key);
            m_cache.insert(key, tile, m_cacheLimitBytes);
            syncLedgerBytes();
            if (m_perfSeq != 0) {
                PerfProbe::mark(m_perfSeq, "tile-read",
                                QStringLiteral("L%1 %2x%3").arg(req.level).arg(req.tx)
                                    .arg(req.ty).toUtf8().constData());
            }
            emitReadyOnGui(req.level, req.tx, req.ty);
        }
    }
    pumpDiskQueue();   // 空出的并发名额立刻给队里最新视口的块
}

void TileStoreSource::confirmGenerationInvalidated()
{
    m_stopDiskReads = true;
    m_diskPending.clear();
    m_diskQueued.clear();
    ++m_generation;   // 作废已在飞的读盘回投（它们回来时静默丢弃）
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
    // 换层作废按需队列（旧层条带已无用）与在飞回投。
    m_onDemandPending.clear();
    m_onDemandInflight.clear();
    // #92：已落盘层的待读块同样属于旧层，清空；在飞块靠 generation 自增作废。
    m_diskPending.clear();
    m_diskQueued.clear();
    ++m_generation;
    closeOnDemandPumpIfIdle();
}

void TileStoreSource::setTileRequestsEnabled(bool enabled)
{
    if (m_enabled.load(std::memory_order_acquire) == enabled) {
        return;   // 幂等
    }
    m_enabled.store(enabled, std::memory_order_release);
    if (!enabled) {
        m_onDemandPending.clear();
        m_onDemandInflight.clear();
        // #92：停用即清空待读队列，并作废待读/在飞的 disk 结果。
        m_diskPending.clear();
        m_diskQueued.clear();
        ++m_generation;   // 作废已排队/在飞的 warm / 按需 / 读盘结果
        closeOnDemandPumpIfIdle();
    }
}

void TileStoreSource::closeOnDemandPumpIfIdle()
{
    if (!m_onDemandInflight.isEmpty()) {
        return;   // 在飞作业还在用这些句柄；回投时再关
    }
    QHash<quint64, std::shared_ptr<TileRowPump::TiffStripRowPump>> pumps;
    {
        QMutexLocker lock(&m_pumpMutex);
        pumps = std::move(m_onDemandPumps);
        m_onDemandPumps.clear();
    }
    // pump 在这里析构即 TIFFClose + 关 QFile：空闲时 Windows 上没有任何残留句柄。
}

int TileStoreSource::maxOnDemandInflight() const
{
    const int cores = qMax(1, QThread::idealThreadCount());
    return qBound(1, cores / 2, 4);
}

void TileStoreSource::enqueueOnDemandBand(int level, int tx, int ty)
{
    const PyramidLevel &lv = m_info.levels.at(level);
    const int cols = (lv.width + TileStore::kTileSize - 1) / TileStore::kTileSize;
    OnDemandBandReq req;
    req.level = level;
    req.ty = ty;
    // 横向多带一格：滚动时同一条带的左右邻块基本都是下一帧要的，一次解完更省。
    req.txMin = qMax(0, tx - 1);
    req.txMax = qMin(qMax(0, cols - 1), tx + 1);
    for (int i = 0; i < m_onDemandPending.size(); ++i) {
        const OnDemandBandReq &old = m_onDemandPending.at(i);
        if (old.level != level || old.ty != ty) {
            continue;
        }
        req.txMin = qMin(req.txMin, old.txMin);
        req.txMax = qMax(req.txMax, old.txMax);
        m_onDemandPending.removeAt(i);
        break;
    }
    m_onDemandPending.prepend(req);   // 最新视口优先
    while (m_onDemandPending.size() > kMaxOnDemandBands) {
        m_onDemandPending.removeLast();   // 丢最旧
    }
}

void TileStoreSource::pumpOnDemandQueue()
{
    if (!m_enabled.load(std::memory_order_acquire)) {
        return;
    }
    auto self = weak_from_this().lock();
    if (!self) {
        return;
    }
    const int maxInflight = qMax(1, maxOnDemandInflight());
    // 多 band 并发：只要在飞数没到上限且还有排队，就继续派。
    // 同一 (level, ty) 绝不并发两次（去重）；不同 band 各占一把独立只读句柄。
    while (m_onDemandInflight.size() < maxInflight && !m_onDemandPending.isEmpty()) {
        // 找队里第一个「与在飞 band 不重叠」的请求；重叠的留在队里等回投后再派。
        int pick = -1;
        for (int i = 0; i < m_onDemandPending.size(); ++i) {
            const OnDemandBandReq &cand = m_onDemandPending.at(i);
            bool overlaps = false;
            for (const OnDemandBandReq &f : m_onDemandInflight) {
                if (f.level == cand.level && f.ty == cand.ty) {
                    overlaps = true;
                    break;
                }
            }
            if (!overlaps) {
                pick = i;
                break;
            }
        }
        if (pick < 0) {
            break;   // 队列里剩下的都与在飞 band 重叠，等回投
        }
        const OnDemandBandReq req = m_onDemandPending.takeAt(pick);
        m_onDemandInflight.append(req);
        const quint64 generation = m_generation.load(std::memory_order_acquire);
        const QString sourcePath = m_key.canonicalPath;
        const bool useIcc = m_useIcc;
        const int channels = (m_manifest.channels == 4) ? 4 : 3;
        const QSize sourceSize = m_info.size();
        const quint64 bandKey = onDemandBandKey(req);

        DecodeService::instance().submit(DecodeService::Lane::Heavy,
            [self, req, generation, sourcePath, useIcc, channels, sourceSize, bandKey]() {
            QVector<QPair<int, int>> coords;
            QVector<QImage> tiles;
            QString err;
            bool ok = true;
            std::shared_ptr<TileRowPump::TiffStripRowPump> pump;
            {
                // 泵池按 band 键取用：每个在飞 band 一把独立只读句柄，
                // 绝不与别的 band 共用同一把 TIFF*（条带之间彼此独立，零冲突）。
                QMutexLocker lock(&self->m_pumpMutex);
                pump = self->m_onDemandPumps.value(bandKey);
                if (!pump) {
                    auto fresh = std::make_shared<TileRowPump::TiffStripRowPump>(sourcePath);
                    QString openErr;
                    if (!fresh->open(&openErr)) {
                        ok = false;
                        err = openErr.isEmpty() ? QStringLiteral("ondemand-open-failed")
                                                : openErr;
                    } else {
                        self->m_onDemandPumps.insert(bandKey, fresh);
                        pump = fresh;
                    }
                }
            }
            if (ok && pump) {
                try {
                    ok = decodeBandTiles(pump.get(), req.level, req.ty, req.txMin,
                                         req.txMax, channels, sourceSize, useIcc,
                                         &coords, &tiles, &err);
                } catch (const std::bad_alloc &) {
                    ok = false;
                    err = QStringLiteral("ondemand-oom");
                    coords.clear();
                    tiles.clear();
                } catch (...) {
                    ok = false;
                    coords.clear();
                    tiles.clear();
                }
            }
            QMetaObject::invokeMethod(self.get(),
                [self, generation, req, coords, tiles, ok]() {
                self->applyOnDemandResult(generation, req, coords, tiles, ok);
            }, Qt::QueuedConnection);
        });
    }
}

void TileStoreSource::applyOnDemandResult(quint64 generation, const OnDemandBandReq &req,
                                          const QVector<QPair<int, int>> &coords,
                                          const QVector<QImage> &tiles, bool ok)
{
    // 从在飞表里摘掉本 band（按 level+ty 精确匹配，不误删别的在飞作业）。
    for (int i = 0; i < m_onDemandInflight.size(); ++i) {
        const OnDemandBandReq &f = m_onDemandInflight.at(i);
        if (f.level == req.level && f.ty == req.ty) {
            m_onDemandInflight.removeAt(i);
            break;
        }
    }
    if (generation == m_generation.load(std::memory_order_acquire)
        && m_enabled.load(std::memory_order_acquire)) {
        if (ok && coords.size() == tiles.size()) {
            for (int i = 0; i < coords.size(); ++i) {
                const int tx = coords.at(i).first;
                const int ty = coords.at(i).second;
                const quint64 key = tileKey(req.level, tx, ty);
                m_failCounts.remove(key);
                m_cache.insert(key, tiles.at(i), m_cacheLimitBytes);
            }
            syncLedgerBytes();
            for (int i = 0; i < coords.size(); ++i) {
                emit tileReady(req.level, coords.at(i).first, coords.at(i).second);
            }
        } else if (m_perfSeq != 0) {
            PerfProbe::mark(m_perfSeq, "tile-ondemand-failed",
                            QStringLiteral("L%1 ty=%2").arg(req.level).arg(req.ty)
                                .toUtf8().constData());
        }
    }
    // 还有排队条带就继续复用已打开的句柄；否则立即关闭，空闲不留任何文件句柄。
    if (!m_onDemandPending.isEmpty() && m_enabled.load(std::memory_order_acquire)) {
        pumpOnDemandQueue();
    }
    if (m_onDemandInflight.isEmpty() && m_onDemandPending.isEmpty()) {
        closeOnDemandPumpIfIdle();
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
    const quint64 generation = self->m_generation.load(std::memory_order_acquire);
    // 清单可能被 GUI 线程的 adoptBuiltManifest() 换掉：Heavy 线程必须持锁取快照。
    TileStore::Manifest manifest;
    {
        QMutexLocker lock(&self->m_manifestMutex);
        manifest = self->m_manifest;
    }
    QVector<QPair<int, int>> coords;
    QVector<QImage> tiles;
    QVector<QPair<int, int>> badCoords;
    // 按需层没有磁盘瓦片：在本次 Heavy 调用里用**函数局部**的条带泵现解现投。
    // 泵随函数返回析构 → 句柄立刻关闭，不占用源文件、不留任何跨请求状态。
    if (self->isOnDemandLevel(level)) {
        const int channels = (manifest.channels == 4) ? 4 : 3;
        const QSize sourceSize = self->m_info.size();
        const bool useIcc = self->m_useIcc;
        bool opened = false;
        bool ok = true;
        try {
            TileRowPump::TiffStripRowPump pump(self->m_key.canonicalPath);
            QString openErr;
            opened = pump.open(&openErr);
            for (int ty = span.ty0; ty <= span.ty1 && opened && ok; ++ty) {
                if (self->m_generation.load(std::memory_order_acquire) != generation
                    || !self->m_enabled.load(std::memory_order_acquire)) {
                    return;   // 已切图/关图：提前退出，不再解无用的条带
                }
                QString err;
                ok = decodeBandTiles(&pump, level, ty, span.tx0, span.tx1, channels,
                                     sourceSize, useIcc, &coords, &tiles, &err);
            }
        } catch (const std::bad_alloc &) {
            ok = false;
        } catch (...) {
            ok = false;
        }
        if (!opened || !ok) {
            coords.clear();
            tiles.clear();
        }
        if (coords.isEmpty() && badCoords.isEmpty()) {
            return;
        }
        QMetaObject::invokeMethod(self.get(),
            [self, generation, level, coords, tiles, badCoords]() {
            self->applyWarmResult(generation, level, coords, tiles, badCoords);
        }, Qt::QueuedConnection);
        return;
    }
    for (int ty = span.ty0; ty <= span.ty1; ++ty) {
        for (int tx = span.tx0; tx <= span.tx1; ++tx) {
            QString err;
            const QImage tile = TileStore::readTile(manifest, level, tx, ty, &err);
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

void TileStoreSource::applyWarmResult(quint64 generation, int level,
                                      const QVector<QPair<int, int>> &coords,
                                      const QVector<QImage> &tiles,
                                      const QVector<QPair<int, int>> &badCoords)
{
    // 晚到结果：换层/禁用后 generation 已自增，整批作废。
    if (generation != m_generation.load(std::memory_order_acquire)
        || !m_enabled.load(std::memory_order_acquire) || coords.size() != tiles.size()) {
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

// 源行段 → 该层一段行带 → 逐块瓦片。只在 Heavy 线程调用（绝不碰 GUI 状态）。
//
// 几何口径与 TileBuilder::Sink 完全一致：
//   * 层列 x 的 2×2 盒式窗口从源列 x*2^level 取，右/下邻列按源图整宽/整段行数夹取；
//   * 层行带 = 瓦片行 ty 覆盖的 256 层行，源行段 = 该带 × 2^level；
//   * 分块流式：每次最多读 256 源行（256 对所有 level<=7 的 2^level 都能整除，
//     只有图像底边残块需要 ceil），只保留一块源行缓冲 + 一块目标行带。
bool TileStoreSource::decodeBandTiles(TileRowPump::TiffStripRowPump *pump, int level, int ty,
                                      int txMin, int txMax, int channels,
                                      const QSize &sourceSize, bool useIcc,
                                      QVector<QPair<int, int>> *coords,
                                      QVector<QImage> *tiles, QString *err)
{
    if (!pump || !coords || !tiles || level < 0 || level > 30 || ty < 0 || txMin < 0
        || txMax < txMin) {
        return false;
    }
    const int kTile = TileStore::kTileSize;
    const int ch = (channels == 4) ? 4 : 3;
    const QImage::Format fmt = (ch == 4) ? QImage::Format_RGBA8888 : QImage::Format_RGB888;
    const int scale = 1 << level;
    const int srcW = sourceSize.width();
    const int srcH = sourceSize.height();
    const int levelW = (srcW + scale - 1) / scale;
    const int levelH = (srcH + scale - 1) / scale;
    const int y0Level = ty * kTile;
    if (srcW <= 0 || srcH <= 0 || y0Level >= levelH) {
        return false;
    }
    const int bandRowsLevel = qMin(kTile, levelH - y0Level);
    const int x0Level = txMin * kTile;
    if (x0Level >= levelW) {
        return false;
    }
    const int x1Level = qMin(levelW, (txMax + 1) * kTile);
    const int bandW = x1Level - x0Level;
    if (bandW <= 0) {
        return false;
    }
    const int srcY0 = y0Level * scale;
    const qint64 srcRowsWant = qint64(bandRowsLevel) * qint64(scale);
    const int srcRows = int(qMin<qint64>(srcH - srcY0, srcRowsWant));
    if (srcRows <= 0) {
        return false;
    }

    struct ReserveGuard
    {
        qint64 bytes = 0;
        explicit ReserveGuard(qint64 b) : bytes(b) {}
        ~ReserveGuard()
        {
            if (bytes > 0) {
                DecodeService::instance().ledger().releaseInFlight(bytes);
            }
        }
    };

    const QColorSpace cs = useIcc ? pump->colorSpace() : QColorSpace();
    const bool convert = useIcc && cs.isValid() && cs != QColorSpace::SRgb;

    auto appendTile = [&](int tx, const uchar *srcPlane, int srcStride, int srcX0, int tileW) {
        const int th = bandRowsLevel;
        QImage tile(tileW, th, fmt);
        if (tile.isNull()) {
            return false;
        }
        for (int r = 0; r < th; ++r) {
            std::memcpy(tile.scanLine(r),
                        srcPlane + (size_t(r) * size_t(srcStride) + size_t(srcX0)) * size_t(ch),
                        size_t(tileW) * size_t(ch));
        }
        // ICC 只作用在最终这块小瓦片上（最大 256×256），绝不整带转换。
        if (convert) {
            tile.setColorSpace(cs);
            tile.convertToColorSpace(QColorSpace::SRgb);
            if (tile.isNull()) {
                return false;
            }
            if (tile.format() != fmt) {
                tile = tile.convertToFormat(fmt);
                if (tile.isNull()) {
                    return false;
                }
            }
        }
        coords->append(qMakePair(tx, ty));
        tiles->append(tile);
        return true;
    };

    if (level == 0) {
        // 层 = 源分辨率：一块缓冲覆盖整个行带，直接按列切瓦片（不分配多余 levelBand）。
        const qint64 chunkBytes = qint64(srcW) * qint64(srcRows) * qint64(ch);
        if (!DecodeService::instance().ledger().reserveInFlight(chunkBytes)) {
            if (err) *err = QStringLiteral("ondemand-budget");
            return false;
        }
        ReserveGuard reserveGuard(chunkBytes);
        std::vector<uchar> chunkBuf(size_t(srcRows) * size_t(srcW) * size_t(ch));
        const bool readOk = pump->readRowRange(srcY0, srcRows, chunkBuf.data(), err);
        if (!readOk) {
            return false;
        }
        bool ok = true;
        for (int tx = txMin; tx <= txMax; ++tx) {
            const int tileX = tx * kTile;
            if (tileX >= levelW) {
                break;
            }
            const int tw = qMin(kTile, levelW - tileX);
            // chunkBuf 是整宽行缓冲，列偏移直接用源图列号 tileX（不是相对行带左边界的偏移）。
            ok = appendTile(tx, chunkBuf.data(), srcW, tileX, tw);
            if (!ok) {
                break;
            }
        }
        if (!ok && err && err->isEmpty()) {
            *err = QStringLiteral("ondemand-tile-alloc");
        }
        return ok;
    }

    // 降采样层：目标行带（层分辨率）：列范围 [x0Level, x1Level)，行范围 [y0Level, +bandRowsLevel)。
    std::vector<uchar> levelBand(size_t(bandW) * size_t(bandRowsLevel) * size_t(ch));
    // 分块读源行段，逐块 2×2 盒式降采样进目标行带（与 Sink::reduceFrom 同口径）。
    const int chunkMaxRows = 256;
    const int srcX0 = x0Level * scale;   // 本行带左边界在源图里的列
    int produced = 0;
    for (int curSrcY = srcY0; curSrcY < srcY0 + srcRows; ) {
        const int remain = srcY0 + srcRows - curSrcY;
        const int chunkRows = qMin(chunkMaxRows, remain);
        const qint64 chunkBytes = qint64(srcW) * qint64(chunkRows) * qint64(ch);
        if (!DecodeService::instance().ledger().reserveInFlight(chunkBytes)) {
            if (err) *err = QStringLiteral("ondemand-budget");
            return false;
        }
        ReserveGuard reserveGuard(chunkBytes);
        std::vector<uchar> chunkBuf(size_t(chunkRows) * size_t(srcW) * size_t(ch));
        const bool readOk = pump->readRowRange(curSrcY, chunkRows, chunkBuf.data(), err);
        if (!readOk) {
            return false;
        }
        const int rowsOut = (chunkRows + scale - 1) / scale;
        for (int oy = 0; oy < rowsOut; ++oy) {
            const int gy = produced + oy;
            if (gy >= bandRowsLevel) {
                break;
            }
            const int sy = oy * scale;
            const int sy2 = qMin(sy + 1, chunkRows - 1);
            uchar *line = levelBand.data() + size_t(gy) * size_t(bandW) * size_t(ch);
            for (int ox = 0; ox < bandW; ++ox) {
                // chunkBuf 从源图第 0 列开始存放，因此源列下标必须加上 srcX0。
                const int sx = srcX0 + ox * scale;
                const int sx2 = qMin(sx + 1, srcW - 1);
                const uchar *p00 = chunkBuf.data()
                    + (size_t(sy) * size_t(srcW) + size_t(sx)) * size_t(ch);
                const uchar *p01 = chunkBuf.data()
                    + (size_t(sy) * size_t(srcW) + size_t(sx2)) * size_t(ch);
                const uchar *p10 = chunkBuf.data()
                    + (size_t(sy2) * size_t(srcW) + size_t(sx)) * size_t(ch);
                const uchar *p11 = chunkBuf.data()
                    + (size_t(sy2) * size_t(srcW) + size_t(sx2)) * size_t(ch);
                if (ch == 4) {
                    const quint32 a00 = p00[3], a01 = p01[3];
                    const quint32 a10 = p10[3], a11 = p11[3];
                    const quint32 asum = a00 + a01 + a10 + a11;
                    if (asum == 0) {
                        line[size_t(ox) * 4 + 0] = 0;
                        line[size_t(ox) * 4 + 1] = 0;
                        line[size_t(ox) * 4 + 2] = 0;
                        line[size_t(ox) * 4 + 3] = 0;
                        continue;
                    }
                    const quint32 rsum = quint32(p00[0]) * a00 + quint32(p01[0]) * a01
                                         + quint32(p10[0]) * a10 + quint32(p11[0]) * a11;
                    const quint32 gsum = quint32(p00[1]) * a00 + quint32(p01[1]) * a01
                                         + quint32(p10[1]) * a10 + quint32(p11[1]) * a11;
                    const quint32 bsum = quint32(p00[2]) * a00 + quint32(p01[2]) * a01
                                         + quint32(p10[2]) * a10 + quint32(p11[2]) * a11;
                    line[size_t(ox) * 4 + 0] = uchar((rsum + asum / 2) / asum);
                    line[size_t(ox) * 4 + 1] = uchar((gsum + asum / 2) / asum);
                    line[size_t(ox) * 4 + 2] = uchar((bsum + asum / 2) / asum);
                    line[size_t(ox) * 4 + 3] = uchar((asum + 2) / 4);
                } else {
                    line[size_t(ox) * 3 + 0] =
                        uchar((p00[0] + p01[0] + p10[0] + p11[0]) / 4);
                    line[size_t(ox) * 3 + 1] =
                        uchar((p00[1] + p01[1] + p10[1] + p11[1]) / 4);
                    line[size_t(ox) * 3 + 2] =
                        uchar((p00[2] + p01[2] + p10[2] + p11[2]) / 4);
                }
            }
        }
        produced += rowsOut;
        curSrcY += chunkRows;
    }
    if (produced < bandRowsLevel) {
        if (err) *err = QStringLiteral("ondemand-band-short");
        return false;
    }
    bool ok = true;
    for (int tx = txMin; tx <= txMax; ++tx) {
        const int tileX = tx * kTile;
        if (tileX >= levelW) {
            break;
        }
        const int tw = qMin(kTile, levelW - tileX);
        ok = appendTile(tx, levelBand.data(), bandW, tileX - x0Level, tw);
        if (!ok) {
            break;
        }
    }
    if (!ok && err && err->isEmpty()) {
        *err = QStringLiteral("ondemand-tile-alloc");
    }
    return ok;
}
