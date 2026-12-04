#pragma once

// K3 T1：瓦片数据源抽象接口 + 共享金字塔类型。
//
// 共享类型（PyramidLevel / PyramidInfo / PyramidMath / PyramidTileCache）从
// PyramidEngine.h 原样迁入本文件；PyramidEngine.h 反向 include 本文件，
// 保证所有 include "PyramidEngine.h" 的下游代码（含 tests）零改动可见这些类型。
//
// 线程契约：所有公开方法只在 GUI 线程调用；信号统一用
// QMetaObject::invokeMethod(..., Qt::QueuedConnection) 回投到 GUI 线程后发出。
// 所有权：只由 std::shared_ptr 持有，禁止 QObject parent 托管（避免二次释放）。

#include <QHash>
#include <QImage>
#include <QList>
#include <QObject>
#include <QRectF>
#include <QSize>
#include <QString>
#include <QVector>

#include <cmath>
#include <limits>

#include "DecodeLimits.h"

// 一层金字塔：level 0 为全分辨率，数字越大越粗。
struct PyramidLevel
{
    int width = 0;
    int height = 0;
    int tileW = 0;
    int tileH = 0;
    quint64 dirOffset = 0;   // TIFF directory / SubIFD 偏移
    bool hasIcc = false;     // 该目录是否带 ICC profile
};

struct PyramidInfo
{
    bool valid = false;
    bool tiled = false;         // level 0 是否原生分块
    bool hasReduced = false;    // 是否存在缩略层
    bool multiPage = false;     // 顶层是否有多个同尺寸「完整页」（多页 TIFF，不接管）
    bool hasIcc = false;        // 带 ICC 的 TIFF 暂不接管瓦片路径
    int width = 0;
    int height = 0;
    int tileW = 0;
    int tileH = 0;
    QVector<PyramidLevel> levels;   // 按面积降序；levels[0] 为全分辨率
    QString error;

    QSize size() const { return QSize(width, height); }
};

namespace PyramidMath {

inline constexpr quint64 kMinPixels = 64000000ULL;

// 选「每个层像素最接近 1 个屏幕像素」的一层：100% 必用 L0。
inline int chooseLevel(const QVector<PyramidLevel> &levels, int sourceWidth, qreal viewScale)
{
    if (levels.isEmpty() || sourceWidth <= 0 || viewScale <= 0.0) {
        return 0;
    }
    int chosen = 0;
    qreal bestScore = std::numeric_limits<qreal>::max();
    for (int i = 0; i < levels.size(); ++i) {
        const qreal ratio = viewScale * qreal(sourceWidth) / qreal(levels.at(i).width);
        if (ratio <= 0.0) {
            continue;
        }
        const qreal score = std::abs(std::log2(ratio));
        if (score < bestScore - 1e-6) {
            bestScore = score;
            chosen = i;
        }
    }
    return chosen;
}

struct TileSpan
{
    int tx0 = 0;
    int ty0 = 0;
    int tx1 = -1;
    int ty1 = -1;
};

// 视口（原图像素坐标）命中的瓦片行列；边界瓦片必须包含，且不越界。
inline TileSpan visibleTileSpan(const PyramidLevel &level, const QRectF &exposed,
                                const QSize &sourceSize)
{
    TileSpan span;
    if (level.width <= 0 || level.height <= 0 || level.tileW <= 0 || level.tileH <= 0
        || sourceSize.isEmpty() || exposed.isEmpty()) {
        return span;
    }
    const qreal sx = qreal(sourceSize.width()) / qreal(level.width);
    const qreal sy = qreal(sourceSize.height()) / qreal(level.height);
    const QRectF levelRect(exposed.left() / sx, exposed.top() / sy,
                           exposed.width() / sx, exposed.height() / sy);
    const int tilesX = (level.width + level.tileW - 1) / level.tileW;
    const int tilesY = (level.height + level.tileH - 1) / level.tileH;
    span.tx0 = qBound(0, int(std::floor(levelRect.left() / level.tileW)), tilesX - 1);
    span.ty0 = qBound(0, int(std::floor(levelRect.top() / level.tileH)), tilesY - 1);
    span.tx1 = qBound(span.tx0, int(std::floor(levelRect.right() / level.tileW)), tilesX - 1);
    span.ty1 = qBound(span.ty0, int(std::floor(levelRect.bottom() / level.tileH)), tilesY - 1);
    return span;
}

inline bool isEligibleInfo(const PyramidInfo &info, bool sampleOk, bool ignoreIcc = false)
{
    if (!info.valid || !info.tiled || info.levels.isEmpty() || !sampleOk
        || info.multiPage || (!ignoreIcc && info.hasIcc)) {
        return false;
    }
    const quint64 pixels = quint64(info.width) * quint64(info.height);
    return DecodeLimits::exceeds(info.size()) || pixels >= kMinPixels;
}

// 总览目标尺寸：宽高同时受限，且绝不放大。
inline QSize overviewTargetSize(const QSize &source, int maxDim)
{
    if (!source.isValid() || source.isEmpty() || maxDim <= 0) {
        return QSize();
    }
    QSize out = source;
    if (out.width() > maxDim || out.height() > maxDim) {
        out.scale(maxDim, maxDim, Qt::KeepAspectRatio);
    }
    return QSize(qMax(1, out.width()), qMax(1, out.height()));
}

} // namespace PyramidMath

// GUI 线程使用的瓦片 LRU；抽成纯类便于单测，不依赖 libtiff。
class PyramidTileCache
{
public:
    void insert(quint64 key, const QImage &image, qint64 limit)
    {
        if (image.isNull() || m_cache.contains(key)) {
            return;
        }
        m_cache.insert(key, image);
        m_lru.append(key);
        m_bytes += qint64(image.sizeInBytes());
        while (m_bytes > limit && !m_lru.isEmpty()) {
            const quint64 old = m_lru.takeFirst();
            const auto it = m_cache.find(old);
            if (it == m_cache.end()) {
                continue;
            }
            m_bytes -= qint64(it.value().sizeInBytes());
            m_cache.erase(it);
        }
    }

    QImage find(quint64 key)
    {
        const auto it = m_cache.find(key);
        if (it == m_cache.end()) {
            return QImage();
        }
        m_lru.removeOne(key);
        m_lru.append(key);
        return it.value();
    }

    bool contains(quint64 key) const { return m_cache.contains(key); }

    void clear()
    {
        m_cache.clear();
        m_lru.clear();
        m_bytes = 0;
    }

    int count() const { return m_cache.size(); }
    qint64 bytes() const { return m_bytes; }

private:
    QHash<quint64, QImage> m_cache;
    QVector<quint64> m_lru;
    qint64 m_bytes = 0;
};

// 瓦片数据源抽象基类（QObject）。所有公开方法只在 GUI 线程调用。
class ITileSource : public QObject
{
    Q_OBJECT
public:
    explicit ITileSource(QObject *parent = nullptr) : QObject(parent) {}
    ~ITileSource() override = default;   // shared_ptr 唯一所有权；禁止 QObject parent 托管

    // 只读金字塔元数据；返回引用的有效期 = 本对象存活期。GUI 线程调用。
    virtual const PyramidInfo &info() const = 0;

    // 便利方法（非虚，草案保留）：等价于 info().size()。
    QSize sourceSize() const { return info().size(); }

    // GUI 线程调用。命中即返回图像；未命中返回空图。
    // PyramidEngine：未命中会顺带 requestTile 入队（既有行为，方法体零改）；
    // TileStoreSource：未命中即读盘失败/损坏，按取消与回退契约处理。
    virtual QImage cachedTile(int level, int tx, int ty) = 0;

    // GUI 线程。换层即丢弃旧层未开始的请求（PyramidEngine 既有语义）。
    virtual void setActiveLevel(int level) = 0;

    // GUI 线程。false = 停止新请求 + 作废已排队/在飞回投；幂等。
    virtual void setTileRequestsEnabled(bool enabled) = 0;

    // GUI 线程。仅统计当前内存瓦片字节。
    virtual qint64 cacheBytes() const = 0;

    // K5：内存压力下由账本瓦片淘汰器调用，丢弃本源的瓦片 LRU（可从磁盘/TIFF 重建）。
    // 默认空实现，供不缓存瓦片的源使用。
    virtual qint64 trimTileCache(qint64) { return 0; }

signals:
    // 二者保证在 GUI 线程发出：后台结果统一用 QMetaObject::invokeMethod(..., QueuedConnection) 回投。
    void tileReady(int level, int tx, int ty);
    void tileFailed(int level, int tx, int ty);
};
