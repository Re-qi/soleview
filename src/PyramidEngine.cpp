#include "PyramidEngine.h"

#include "DecodeLimits.h"
#include "DecodeService.h"
#include "PerfProbe.h"

#include "TiffClientIo.h"

#include <QFile>
#include <QFileInfo>
#include <QPainter>
#include <QScopeGuard>
#include <QThread>
#include <QtConcurrent>
#include <QtGlobal>

#include <algorithm>
#include <cstring>
#include <limits>

namespace {

qint64 areaOf(const PyramidLevel &lv)
{
    return qint64(lv.width) * qint64(lv.height);
}

} // namespace

PyramidEngine::PyramidEngine(QObject *parent)
    : ITileSource(parent)
{
}

PyramidEngine::~PyramidEngine()
{
    if (m_accountedBytes > 0) {
        DecodeService::instance().ledger().subTileBytes(m_accountedBytes);
        m_accountedBytes = 0;
    }
    closeReadHandles();
    if (m_tif) {
        TIFFClose(m_tif);
        m_tif = nullptr;
    }
    delete m_file;
    m_file = nullptr;
}

bool PyramidEngine::isTiffPath(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("tif") || suffix == QLatin1String("tiff");
}

std::shared_ptr<PyramidEngine> PyramidEngine::create(const QString &path, QString *error)
{
    auto engine = std::shared_ptr<PyramidEngine>(new PyramidEngine);
    QString err;
    if (!engine->open(path, &err)) {
        if (error) {
            *error = err;
        }
        return {};
    }
    if (error) {
        error->clear();
    }
    return engine;
}

bool PyramidEngine::open(const QString &path, QString *error)
{
    m_path = path;   // 池化句柄按需打开时用
    m_file = new QFile(path);
    if (!m_file->open(QIODevice::ReadOnly)) {
        *error = QStringLiteral("无法读取文件");
        return false;
    }
    m_name = QFile::encodeName(path);
    m_tif = TIFFClientOpen(m_name.constData(), "r", m_file,
                           TiffIo::fileRead, TiffIo::fileWrite, TiffIo::fileSeek,
                           TiffIo::fileClose, TiffIo::fileSize, TiffIo::fileMap,
                           TiffIo::fileUnmap);
    if (!m_tif) {
        *error = QStringLiteral("不是可读的 TIFF");
        return false;
    }
    if (!scanDirectories()) {
        *error = m_info.error.isEmpty() ? QStringLiteral("TIFF 目录无效") : m_info.error;
        return false;
    }

    const QSize size = m_info.size();
    const quint64 pixels = quint64(size.width()) * quint64(size.height());
    const bool overLimit = DecodeLimits::exceeds(size);
    if (m_info.tiled && (overLimit || pixels >= kMinPixels)) {
        // 首块试读：能解出来才敢承诺「可看」；失败交给调用方走原安全路径。
        const QImage sample = readTile(0, 0, 0);
        m_sampleOk = !sample.isNull();
        if (!m_sampleOk) {
            m_info.error = QStringLiteral("分块 TIFF 首块解码失败");
        }
    }
    return true;
}

bool PyramidEngine::scanDirectories()
{
    QVector<PyramidLevel> found;
    int guard = 0;
    int topLevelFullPages = 0;
    bool first = true;
    while (first || TIFFReadDirectory(m_tif) == 1) {
        first = false;
        if (++guard > 64) {
            break;   // 防御：多页 TIFF 的页数不应无限拖住打开
        }
        uint32_t subfileType = 0;
        TIFFGetFieldDefaulted(m_tif, TIFFTAG_SUBFILETYPE, &subfileType);
        if ((subfileType & 0x1u) == 0) {
            ++topLevelFullPages;   // 顶层完整页；>1 说明是多页 TIFF，不当作金字塔
        }
        const quint64 dirOffset = quint64(TIFFCurrentDirOffset(m_tif));
        PyramidLevel level;
        if (readCurrentLevel(&level)) {
            level.dirOffset = dirOffset;
            found.append(level);
        }

        uint32_t subCount = 0;
        uint64_t *subOffsets = nullptr;
        if (TIFFGetField(m_tif, TIFFTAG_SUBIFD, &subCount, &subOffsets)
            && subCount > 0 && subOffsets) {
            // 必须先拷贝：subOffsets 指向 libtiff 当前目录的内部缓冲，
            // 一旦 TIFFSetSubDirectory 切走就会被释放，边切边读会拿到垃圾偏移。
            QVector<quint64> subDirs;
            subDirs.reserve(int(subCount));
            for (uint32_t i = 0; i < subCount; ++i) {
                subDirs.append(quint64(subOffsets[i]));
            }
            for (quint64 subOffset : subDirs) {
                if (!TIFFSetSubDirectory(m_tif, subOffset)) {
                    continue;
                }
                PyramidLevel sub;
                if (readCurrentLevel(&sub)) {
                    sub.dirOffset = subOffset;
                    found.append(sub);
                }
            }
            TIFFSetSubDirectory(m_tif, dirOffset);
        }
    }

    if (found.isEmpty()) {
        m_info.error = QStringLiteral("TIFF 没有可用目录");
        return false;
    }

    // 全分辨率 = 面积最大的目录；缩略层 / 多页同尺寸页按面积与去重过滤。
    int baseIndex = 0;
    for (int i = 1; i < found.size(); ++i) {
        if (areaOf(found.at(i)) > areaOf(found.at(baseIndex))) {
            baseIndex = i;
        }
    }
    const PyramidLevel base = found.at(baseIndex);
    m_info.width = base.width;
    m_info.height = base.height;
    m_info.tileW = base.tileW;
    m_info.tileH = base.tileH;
    m_info.tiled = base.tileW > 0 && base.tileH > 0;

    QVector<PyramidLevel> levels;
    // 只在基准层本身分块时才收集分块层：条带 TIFF（含「基准条带 + 缩略分块」的畸形组合）
    // 一律不当作分块金字塔，交给 M3 的条带流式路径或原有回退。
    if (base.tileW > 0 && base.tileH > 0) {
        for (const PyramidLevel &lv : found) {
            if (lv.tileW <= 0 || lv.tileH <= 0) {
                continue;   // 只用分块层：条带层无法 O(1) 取块
            }
            if (lv.width > base.width || lv.height > base.height) {
                continue;
            }
            bool duplicate = false;
            for (const PyramidLevel &keep : levels) {
                if (keep.width == lv.width && keep.height == lv.height) {
                    duplicate = true;
                    break;
                }
            }
            if (!duplicate) {
                levels.append(lv);
            }
        }
    }
    std::sort(levels.begin(), levels.end(), [](const PyramidLevel &a, const PyramidLevel &b) {
        if (areaOf(a) != areaOf(b)) {
            return areaOf(a) > areaOf(b);
        }
        return a.width > b.width;
    });
    if (!levels.isEmpty()) {
        m_info.width = levels.first().width;
        m_info.height = levels.first().height;
        m_info.tileW = levels.first().tileW;
        m_info.tileH = levels.first().tileH;
        m_info.tiled = true;
        m_info.levels = levels;
    } else {
        // 条带 TIFF：只保留基准层（tileW/tileH=0），让 M3 的 stripTileEligible 能看到
        // levels.size()==1；tiled 仍为 false，PyramidEngine 的 isEligibleInfo 不会接管。
        m_info.tiled = false;
        m_info.levels.clear();
        m_info.levels.append(base);
    }
    m_info.hasReduced = m_info.levels.size() > 1;
    m_info.multiPage = topLevelFullPages > 1;
    // M3：把基准层的只读头字段回填到 PyramidInfo，供 stripTileEligible 纯函数判定。
    m_info.bitsPerSample = base.bitsPerSample;
    m_info.samplesPerPixel = base.samplesPerPixel;
    m_info.compression = base.compression;
    m_info.photometric = base.photometric;
    m_info.planarConfig = base.planarConfig;
    m_info.sampleFormat = base.sampleFormat;
    m_info.extraSamples = base.extraSamples;
    m_info.rowsPerStrip = base.rowsPerStrip;
    m_info.orientation = uint16_t(base.orientation);
    m_info.hasIcc = false;
    for (const PyramidLevel &lv : m_info.levels) {
        if (lv.hasIcc) {
            m_info.hasIcc = true;
            break;
        }
    }
    m_info.valid = m_info.width > 0 && m_info.height > 0;
    return m_info.valid;
}

bool PyramidEngine::readCurrentLevel(PyramidLevel *level) const
{
    uint32_t w = 0;
    uint32_t h = 0;
    if (!TIFFGetField(m_tif, TIFFTAG_IMAGEWIDTH, &w)
        || !TIFFGetField(m_tif, TIFFTAG_IMAGELENGTH, &h) || w == 0 || h == 0) {
        return false;
    }
    if (w > uint32_t(std::numeric_limits<int>::max())
        || h > uint32_t(std::numeric_limits<int>::max())) {
        return false;
    }
    level->width = int(w);
    level->height = int(h);
    level->tileW = 0;
    level->tileH = 0;
    level->hasIcc = false;
    uint32_t iccCount = 0;
    void *iccData = nullptr;
    if (TIFFGetField(m_tif, TIFFTAG_ICCPROFILE, &iccCount, &iccData)
        && iccCount > 0 && iccData) {
        level->hasIcc = true;
    }
    // M3：条带 TIFF 分流所需的只读头字段（分块 TIFF 也顺手填，便于诊断）。
    uint16_t bitsPerSample = 0;
    uint16_t samplesPerPixel = 0;
    uint16_t compression = 0;
    uint16_t photometric = 0;
    uint16_t planarConfig = 1;
    uint16_t sampleFormat = 1;
    uint32_t rowsPerStrip = 0;
    uint16_t orientation = 1;
    TIFFGetFieldDefaulted(m_tif, TIFFTAG_BITSPERSAMPLE, &bitsPerSample);
    TIFFGetFieldDefaulted(m_tif, TIFFTAG_SAMPLESPERPIXEL, &samplesPerPixel);
    TIFFGetFieldDefaulted(m_tif, TIFFTAG_COMPRESSION, &compression);
    TIFFGetFieldDefaulted(m_tif, TIFFTAG_PHOTOMETRIC, &photometric);
    TIFFGetFieldDefaulted(m_tif, TIFFTAG_PLANARCONFIG, &planarConfig);
    TIFFGetFieldDefaulted(m_tif, TIFFTAG_SAMPLEFORMAT, &sampleFormat);
    TIFFGetFieldDefaulted(m_tif, TIFFTAG_ROWSPERSTRIP, &rowsPerStrip);
    TIFFGetFieldDefaulted(m_tif, TIFFTAG_ORIENTATION, &orientation);
    level->bitsPerSample = int(bitsPerSample);
    level->samplesPerPixel = int(samplesPerPixel);
    level->compression = int(compression);
    level->photometric = int(photometric);
    level->planarConfig = int(planarConfig);
    level->sampleFormat = int(sampleFormat);
    level->rowsPerStrip = int(rowsPerStrip);
    level->orientation = int(orientation);
    uint16_t extraCount = 0;
    uint16_t *extraData = nullptr;
    if (TIFFGetField(m_tif, TIFFTAG_EXTRASAMPLES, &extraCount, &extraData)
        && extraCount > 0 && extraData) {
        level->extraSamples = int(extraData[0]);
    } else {
        level->extraSamples = -1;
    }
    if (TIFFIsTiled(m_tif)) {
        uint32_t tw = 0;
        uint32_t th = 0;
        if (TIFFGetField(m_tif, TIFFTAG_TILEWIDTH, &tw)
            && TIFFGetField(m_tif, TIFFTAG_TILELENGTH, &th)
            && tw > 0 && th > 0) {
            level->tileW = int(tw);
            level->tileH = int(th);
        }
    }
    return true;
}

bool PyramidEngine::isEligible() const
{
    return PyramidMath::isEligibleInfo(m_info, m_sampleOk);
}

bool PyramidEngine::isEligibleIgnoringIcc() const
{
    return PyramidMath::isEligibleInfo(m_info, m_sampleOk, true);
}

quint64 PyramidEngine::tileKey(int level, int tx, int ty)
{
    return (quint64(quint32(level)) << 48)
           | (quint64(quint32(ty) & 0xFFFFFFu) << 24)
           | quint64(quint32(tx) & 0xFFFFFFu);
}

QImage PyramidEngine::readTileWith(TIFF *tif, quint64 *currentDir, int level, int tx,
                                   int ty) const
{
    if (!tif || level < 0 || level >= m_info.levels.size()) {
        return {};
    }
    const PyramidLevel &lv = m_info.levels.at(level);
    if (tx < 0 || ty < 0 || tx >= (lv.width + lv.tileW - 1) / lv.tileW
        || ty >= (lv.height + lv.tileH - 1) / lv.tileH) {
        return {};
    }
    if (*currentDir != lv.dirOffset) {
        if (!TIFFSetSubDirectory(tif, lv.dirOffset)) {
            return {};
        }
        *currentDir = lv.dirOffset;
    }

    // TIFFReadRGBATile 的 raster 固定是 TileWidth×TileLength 个 32 位像素，
    // 与 TIFFTileSize()（编码后字节数）不是一回事，不能拿后者分配。
    const quint64 rasterBytes = quint64(lv.tileW) * quint64(lv.tileH) * 4;
    if (rasterBytes > quint64(256) << 20) {
        return {};   // 防御异常 tile 尺寸，不让单块吃掉几百 MB
    }
    QByteArray raster;
    raster.resize(qsizetype(rasterBytes));
    const uint32_t x = uint32_t(tx) * uint32_t(lv.tileW);
    const uint32_t y = uint32_t(ty) * uint32_t(lv.tileH);
    if (!TIFFReadRGBATile(tif, x, y, reinterpret_cast<uint32_t *>(raster.data()))) {
        return {};
    }

    const int w = qMin(lv.tileW, lv.width - tx * lv.tileW);
    const int h = qMin(lv.tileH, lv.height - ty * lv.tileH);
    if (w <= 0 || h <= 0) {
        return {};
    }
    // libtiff 的 RGBA raster 第 0 行是图像底部，按行反拷成顶行在上的 QImage。
    QImage image(w, h, QImage::Format_RGBA8888);
    const int srcStride = lv.tileW * 4;
    for (int row = 0; row < h; ++row) {
        std::memcpy(image.scanLine(row),
                    raster.constData() + qsizetype(lv.tileH - 1 - row) * srcStride,
                    size_t(w) * 4);
    }
    return image;
}

QImage PyramidEngine::readTile(int level, int tx, int ty) const
{
    if (!m_tif || level < 0 || level >= m_info.levels.size()) {
        return {};
    }
    // main handle path: fallback when no pooled handle is available (buildOverview
    // batch reads, cachedTile synchronous reads, unit tests). Concurrent tile reads
    // go through readTileWith + pooled handles and never contend on this lock.
    QMutexLocker lock(&m_ioMutex);
    return readTileWith(m_tif, &m_currentDir, level, tx, ty);
}

int PyramidEngine::maxReadHandles() const
{
    // 物理核的一半（IO+解压混合，再多只抢带宽），上限 4，下限 1。
    const int cores = qMax(1, QThread::idealThreadCount());
    return qBound(1, cores / 2, 4);
}

bool PyramidEngine::acquireReadHandle(ReadHandle *out)
{
    if (!out) {
        return false;
    }
    *out = ReadHandle{};
    if (m_path.isEmpty()) {
        return false;
    }
    // 整个借还过程持池锁：多个 Heavy worker 会并发进来，遍历 + inUse 判定 +
    // push_back 扩容必须是一个原子步骤，否则两个 worker 会拿到同一把 TIFF*。
    // 开新句柄（QFile + TIFFClientOpen）也放在锁内，保证不会突破 maxReadHandles() 上限。
    QMutexLocker lock(&m_readPoolMutex);
    // 先借池里已打开且空闲的句柄；没有就在上限内新开一把。
    for (PooledHandle &h : m_readPool) {
        if (!h.inUse && h.tif) {
            h.inUse = true;
            out->tif = h.tif;
            out->dir = h.dir;
            out->pooled = true;
            return true;
        }
    }
    if (int(m_readPool.size()) >= maxReadHandles()) {
        return false;   // 池已满：调用方回落主句柄（串行但正确）
    }
    PooledHandle h;
    h.file = new QFile(m_path);
    if (!h.file->open(QIODevice::ReadOnly)) {
        delete h.file;
        return false;
    }
    h.name = QFile::encodeName(m_path);
    h.tif = TIFFClientOpen(h.name.constData(), "r", h.file, TiffIo::fileRead,
                           TiffIo::fileWrite, TiffIo::fileSeek, TiffIo::fileClose,
                           TiffIo::fileSize, TiffIo::fileMap, TiffIo::fileUnmap);
    if (!h.tif) {
        delete h.file;
        return false;
    }
    h.inUse = true;
    m_readPool.push_back(std::move(h));
    out->tif = m_readPool.back().tif;
    out->dir = m_readPool.back().dir;
    out->pooled = true;
    return true;
}

void PyramidEngine::releaseReadHandle(const ReadHandle &h)
{
    if (!h.pooled) {
        return;
    }
    QMutexLocker lock(&m_readPoolMutex);
    // 归还时把目录缓存写回，保留「上次读到哪一层」的状态供下次复用。
    for (PooledHandle &p : m_readPool) {
        if (p.tif == h.tif) {
            p.dir = h.dir;
            p.inUse = false;
            return;
        }
    }
}

void PyramidEngine::closeReadHandles()
{
    QMutexLocker lock(&m_readPoolMutex);
    for (PooledHandle &h : m_readPool) {
        if (h.tif) {
            TIFFClose(h.tif);
            h.tif = nullptr;
        }
        delete h.file;
        h.file = nullptr;
    }
    m_readPool.clear();
}

QImage PyramidEngine::buildOverview(int maxDim, int seq) const
{
    if (!m_info.valid || m_info.levels.isEmpty()) {
        return {};
    }
    const int clampDim = qBound(64, maxDim, 4096);
    PerfProbe::mark(seq, "pyramid-overview-begin",
                    QStringLiteral("%1x%2 levels=%3")
                        .arg(m_info.width).arg(m_info.height).arg(m_info.levels.size())
                        .toUtf8().constData());

    QImage overview;
    // 同一层的一组瓦片并行读：每个 worker 借一把池化只读句柄（互不共享 TIFF*），
    // 结果按下标回填；借不满两把就退回主句柄串行（仍正确，只是慢）。
    // buildOverview 是 const：句柄池只是读缓存状态，逻辑上不改变引擎内容。
    auto readTiles = [this](int level, const QVector<QPoint> &cells) {
        QVector<QImage> tiles(cells.size());
        if (cells.isEmpty()) {
            return tiles;
        }
        auto *self = const_cast<PyramidEngine *>(this);
        const int want = qMin(qBound(2, QThread::idealThreadCount() - 1, 6),
                              int(cells.size()));
        QVector<ReadHandle> handles;
        handles.reserve(want);
        for (int i = 0; i < want; ++i) {
            ReadHandle h;
            if (!self->acquireReadHandle(&h)) {
                break;
            }
            handles.append(h);
        }
        const auto returnAll = qScopeGuard([self, &handles]() {
            for (const ReadHandle &h : handles) {
                self->releaseReadHandle(h);
            }
        });
        if (handles.size() >= 2) {
            // 每把句柄负责一段连续区间；区间互不重叠，tiles 元素互不共享。
            QVector<int> ids(handles.size());
            for (int i = 0; i < ids.size(); ++i) {
                ids[i] = i;
            }
            const int n = int(cells.size());
            const int parts = int(handles.size());
            QtConcurrent::blockingMap(ids, [&](int &k) {
                const int begin = n * k / parts;
                const int end = n * (k + 1) / parts;
                ReadHandle &h = handles[k];
                for (int i = begin; i < end; ++i) {
                    tiles[i] = self->readTileWith(h.tif, &h.dir, level,
                                                  cells.at(i).x(), cells.at(i).y());
                }
            });
        } else {
            for (int i = 0; i < cells.size(); ++i) {
                tiles[i] = self->readTile(level, cells.at(i).x(), cells.at(i).y());
            }
        }
        return tiles;
    };

    // 无缩略层（或缩略层仍大于目标尺寸）时，按网格抽样 L0 瓦片拼一张粗总览：
    // 只读 ~10×10 块，不展开整图。总览会略呈马赛克，这是「无缩略层」样本
    // 的已知边界（细节靠放大后的 L0 瓦片补齐）。
    auto composeSampled = [&]() {
        const PyramidLevel &lv = m_info.levels.first();
        const int tilesX = (lv.width + lv.tileW - 1) / lv.tileW;
        const int tilesY = (lv.height + lv.tileH - 1) / lv.tileH;
        constexpr int kMaxSampleTiles = 100;
        const int gridX = qMin(tilesX, 10);
        const int gridY = qMin(tilesY, qMax(1, kMaxSampleTiles / gridX));
        const QSize outSize = PyramidMath::overviewTargetSize(QSize(lv.width, lv.height),
                                                              qMin(clampDim, 1200));
        const int outW = outSize.width();
        const int outH = outSize.height();
        QImage composed(outW, outH, QImage::Format_RGBA8888);
        if (composed.isNull()) {
            return QImage();
        }
        composed.fill(Qt::black);
        QVector<QPoint> cells;
        cells.reserve(gridX * gridY);
        for (int gy = 0; gy < gridY; ++gy) {
            for (int gx = 0; gx < gridX; ++gx) {
                cells.append(QPoint(qMin(tilesX - 1, (gx * tilesX) / gridX),
                                    qMin(tilesY - 1, (gy * tilesY) / gridY)));
            }
        }
        const QVector<QImage> tiles = readTiles(0, cells);
        QPainter painter(&composed);
        int ok = 0;
        int fail = 0;
        for (int i = 0; i < cells.size(); ++i) {
            const QImage &tile = tiles.at(i);
            if (tile.isNull()) {
                ++fail;
                continue;
            }
            ++ok;
            const int gx = i % gridX;
            const int gy = i / gridX;
            const QRectF target(gx * double(outW) / gridX,
                                gy * double(outH) / gridY,
                                double(outW) / gridX + 0.5,
                                double(outH) / gridY + 0.5);
            painter.drawImage(target, tile, tile.rect());
        }
        painter.end();
        // 过半抽样块解不出来 = 该 TIFF 的编码/光度学不受支持，不能假装能开。
        return (ok == 0 || fail > ok) ? QImage() : composed;
    };

    int best = -1;
    for (int i = 0; i < m_info.levels.size(); ++i) {
        const PyramidLevel &lv = m_info.levels.at(i);
        if (qMax(lv.width, lv.height) <= clampDim) {
            if (best < 0 || areaOf(lv) > areaOf(m_info.levels.at(best))) {
                best = i;
            }
        }
    }
    if (best < 0) {
        // 没有可用于垫底的缩略层：抽样拼总览，绝不整层展开。
        overview = composeSampled();
    } else {
        const PyramidLevel &lv = m_info.levels.at(best);
        QImage composed(lv.width, lv.height, QImage::Format_RGBA8888);
        if (composed.isNull()) {
            return {};
        }
        composed.fill(Qt::black);
        const int tilesX = (lv.width + lv.tileW - 1) / lv.tileW;
        const int tilesY = (lv.height + lv.tileH - 1) / lv.tileH;
        QVector<QPoint> cells;
        cells.reserve(tilesX * tilesY);
        for (int ty = 0; ty < tilesY; ++ty) {
            for (int tx = 0; tx < tilesX; ++tx) {
                cells.append(QPoint(tx, ty));
            }
        }
        const QVector<QImage> tiles = readTiles(best, cells);
        QPainter painter(&composed);
        int ok = 0;
        int fail = 0;
        for (int i = 0; i < cells.size(); ++i) {
            const QImage &tile = tiles.at(i);
            if (tile.isNull()) {
                ++fail;
                continue;
            }
            ++ok;
            painter.drawImage(cells.at(i).x() * lv.tileW, cells.at(i).y() * lv.tileH, tile);
        }
        painter.end();
        if (ok == 0 || fail > ok) {
            return {};   // 缩略层也解不动：交给调用方回退安全路径
        }
        overview = (qMax(composed.width(), composed.height()) > clampDim)
                       ? composed.scaled(clampDim, clampDim, Qt::KeepAspectRatio,
                                         Qt::SmoothTransformation)
                       : composed;
    }

    PerfProbe::mark(seq, "pyramid-overview-done",
                    QStringLiteral("%1x%2").arg(overview.width()).arg(overview.height())
                        .toUtf8().constData());
    return overview;
}

QImage PyramidEngine::cachedTile(int level, int tx, int ty)
{
    if (!m_tif || level < 0 || level >= m_info.levels.size()) {
        return {};
    }
    if (m_activeLevel >= 0 && level != m_activeLevel) {
        return {};   // 旧层不再排队，避免拖动时堆积过期块
    }
    const quint64 key = tileKey(level, tx, ty);
    const QImage cached = m_cache.find(key);
    if (!cached.isNull()) {
        return cached;
    }
    requestTile(level, tx, ty);
    return {};
}

void PyramidEngine::setActiveLevel(int level)
{
    if (level == m_activeLevel) {
        return;
    }
    m_activeLevel = level;
    m_pending.clear();
    m_queued.clear();
}

void PyramidEngine::requestTile(int level, int tx, int ty)
{
    if (m_tileRequestsStopped || !m_tif || level < 0 || level >= m_info.levels.size()) {
        return;
    }
    if (m_activeLevel >= 0 && level != m_activeLevel) {
        return;
    }
    const quint64 key = tileKey(level, tx, ty);
    if (m_inflight.contains(key) || m_queued.contains(key) || m_cache.contains(key)) {
        return;
    }
    // 待读栈按最新视口优先：新请求前插，满时丢最旧（队尾）。
    // 这样快速平移时当前屏幕的块先读，旧视口只在空闲后补。
    constexpr int kMaxQueued = 256;
    while (m_pending.size() >= kMaxQueued && !m_pending.isEmpty()) {
        const TileRequest old = m_pending.takeLast();
        m_queued.remove(tileKey(old.level, old.tx, old.ty));
    }
    m_pending.prepend(TileRequest{level, tx, ty});
    m_queued.insert(key);
    pumpTileQueue();
}

void PyramidEngine::setTileRequestsEnabled(bool enabled)
{
    m_tileRequestsStopped = !enabled;
    if (!enabled) {
        m_pending.clear();
        m_queued.clear();
    }
}

void PyramidEngine::pumpTileQueue()
{
    // 多核并发读块：只要在飞数没到上限且还有排队，就继续派。
    // 之前 m_reading 是 bool（一次只飞 1 块），视口内多块瓦片被串成一条线。
    const int maxInflight = qMax(1, maxReadHandles());
    while (m_reading < maxInflight && !m_pending.isEmpty()) {
        const TileRequest req = m_pending.takeFirst();
        const quint64 key = tileKey(req.level, req.tx, req.ty);
        m_queued.remove(key);
        m_inflight.insert(key);
        ++m_reading;

        auto self = shared_from_this();
        DecodeService::instance().submit(DecodeService::Lane::Heavy,
            [self, req, key]() {
                // 每个 worker 独占一把只读句柄（池化）；借不到就回落主句柄路径
                // （仍正确，只是那一块串行）。绝不跨线程共用同一把 TIFF*。
                PyramidEngine::ReadHandle h;
                QImage image;
                const bool pooled = self->acquireReadHandle(&h);
                // readTileWith 分配 raster 缓冲可能抛 std::bad_alloc：漏掉归还会让
                // 这把句柄永久停在 inUse，池很快被占满并永久退化成串行主句柄路径。
                const auto returnHandle = qScopeGuard([self, &h, pooled]() {
                    if (pooled) {
                        self->releaseReadHandle(h);
                    }
                });
                if (pooled) {
                    image = self->readTileWith(h.tif, &h.dir, req.level, req.tx, req.ty);
                } else {
                    image = self->readTile(req.level, req.tx, req.ty);
                }
                QMetaObject::invokeMethod(self.get(),
                                          [self, req, key, image]() {
                    --self->m_reading;
                    self->m_inflight.remove(key);
                    if (self->m_tileRequestsStopped) {
                        return;
                    }
                    const bool stillActive = self->m_activeLevel < 0
                                             || req.level == self->m_activeLevel;
                    if (image.isNull()) {
                        if (stillActive) {
                            emit self->tileFailed(req.level, req.tx, req.ty);
                        }
                    } else if (stillActive) {
                        self->insertTile(key, image);
                        emit self->tileReady(req.level, req.tx, req.ty);
                    }
                    self->pumpTileQueue();
                },
                                          Qt::QueuedConnection);
            });
    }
}

qint64 PyramidEngine::trimTileCache(qint64 needBytes)
{
    Q_UNUSED(needBytes);
    const qint64 before = m_cache.bytes();
    if (before <= 0) {
        return 0;
    }
    m_cache.clear();
    syncLedgerBytes();
    return before;
}

void PyramidEngine::syncLedgerBytes()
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

void PyramidEngine::insertTile(quint64 key, const QImage &image)
{
    constexpr qint64 kCacheLimit = 96LL << 20;   // 96 MB，约 384 块 256² RGBA
    m_cache.insert(key, image, kCacheLimit);
    syncLedgerBytes();
}

void PyramidEngine::clearCache()
{
    m_cache.clear();
    syncLedgerBytes();
    m_pending.clear();
    m_queued.clear();
}
