#pragma once

// S3a：原生分块 TIFF 的瓦片读取引擎（Refs #60）。
//
// 目标与边界：
//   * 只服务「TIFF + 原生分块」且尺寸达到阈值的图；其余格式/条带 TIFF 一律
//     不进入本模块，由调用方走原有安全路径（TooLarge 或正常解码）。
//   * 不整图解码：总览来自金字塔缩略层（无缩略层时按瓦片抽样拼一张粗总览），
//     细节在放大/平移时按 256×256 瓦片按需读取。
//   * 使用 TIFFClientOpen 挂 QFile 回调，避开 libtiff 在 Windows 上对中文路径
//     的 ANSI fopen 限制，也不依赖 qtiff 插件的单层 QImageReader 限制。
//   * 不解 EXIF 方向、不做 ICC / HDR：瓦片是原始存储方向像素，显示层只做
//     视口命中的轻量缩放；S3a 的职责是「能看、能对细节」，不是最终成像链路。

#include <QByteArray>
#include <QHash>
#include <QImage>
#include <QMutex>
#include <QList>
#include <QRectF>
#include <QObject>
#include <QSet>
#include <QSize>
#include <QString>
#include <QVector>

#include <cmath>
#include <limits>
#include <memory>

#include "DecodeLimits.h"

class QFile;
struct tiff;
typedef struct tiff TIFF;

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

class PyramidEngine : public QObject, public std::enable_shared_from_this<PyramidEngine>
{
    Q_OBJECT
public:
    // 进入瓦片模式的像素下限：低于它的分块 TIFF 继续走原有整图路径，
    // 保证普通照片/小图零回归。超门限（单边 >30000 或 >4.5 亿像素）不受此限。
    static constexpr quint64 kMinPixels = PyramidMath::kMinPixels;

    static bool isTiffPath(const QString &path);
    // 打开并扫描目录；失败返回空指针。只读头部 + 首块试读，不整图解码。
    static std::shared_ptr<PyramidEngine> create(const QString &path, QString *error = nullptr);

    ~PyramidEngine() override;

    const PyramidInfo &info() const { return m_info; }
    bool isEligible() const;
    bool isEligibleIgnoringIcc() const;

    // 阻塞构建总览（≤ maxDim）。由后台线程调用；内部按瓦片读取，不整图解码。
    QImage buildOverview(int maxDim, int seq = 0) const;

    // 读取单块（阻塞）。供后台任务调用，内部串行化 libtiff 句柄。
    QImage readTile(int level, int tx, int ty) const;

    // GUI 线程调用：命中缓存直接返回；未命中则排队并返回空图。
    QImage cachedTile(int level, int tx, int ty);
    void requestTile(int level, int tx, int ty);
    // 当前视口使用的层：换层时丢弃未开始的旧请求，旧层结果不再缓存/触发重绘。
    void setActiveLevel(int level);
    void setTileRequestsEnabled(bool enabled);
    void clearCache();
    qint64 cacheBytes() const { return m_cache.bytes(); }

signals:
    void tileReady(int level, int tx, int ty);
    void tileFailed(int level, int tx, int ty);

private:
    explicit PyramidEngine(QObject *parent = nullptr);

    bool open(const QString &path, QString *error);
    bool scanDirectories();
    bool readCurrentLevel(PyramidLevel *level) const;
    void insertTile(quint64 key, const QImage &image);
    void pumpTileQueue();

    static quint64 tileKey(int level, int tx, int ty);

    struct TileRequest {
        int level = 0;
        int tx = 0;
        int ty = 0;
    };

    PyramidInfo m_info;
    QByteArray m_name;   // TIFFClientOpen 会保存 name 指针，必须活到 TIFFClose
    QFile *m_file = nullptr;
    TIFF *m_tif = nullptr;
    mutable QMutex m_ioMutex;
    mutable quint64 m_currentDir = 0;
    bool m_sampleOk = false;

    // 瓦片缓存只在 GUI 线程访问（cachedTile / insertTile）。
    PyramidTileCache m_cache;
    QSet<quint64> m_inflight;      // 实际正在读的块（每引擎最多 1 个）
    QList<TileRequest> m_pending;  // 待读栈：最新视口先读，满时丢最旧
    QSet<quint64> m_queued;        // 待读去重
    bool m_reading = false;
    bool m_tileRequestsStopped = false;
    int m_activeLevel = -1;
};
