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
#include <QObject>
#include <QSet>
#include <QSize>
#include <QString>
#include <QVector>

#include <memory>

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
};

struct PyramidInfo
{
    bool valid = false;
    bool tiled = false;         // level 0 是否原生分块
    bool hasReduced = false;    // 是否存在缩略层
    bool multiPage = false;     // 顶层是否有多个同尺寸「完整页」（多页 TIFF，不接管）
    int width = 0;
    int height = 0;
    int tileW = 0;
    int tileH = 0;
    QVector<PyramidLevel> levels;   // 按面积降序；levels[0] 为全分辨率
    QString error;

    QSize size() const { return QSize(width, height); }
};

class PyramidEngine : public QObject, public std::enable_shared_from_this<PyramidEngine>
{
    Q_OBJECT
public:
    // 进入瓦片模式的像素下限：低于它的分块 TIFF 继续走原有整图路径，
    // 保证普通照片/小图零回归。超门限（单边 >30000 或 >4.5 亿像素）不受此限。
    static constexpr quint64 kMinPixels = 64000000ULL;

    static bool isTiffPath(const QString &path);
    // 打开并扫描目录；失败返回空指针。只读头部 + 首块试读，不整图解码。
    static std::shared_ptr<PyramidEngine> create(const QString &path, QString *error = nullptr);

    ~PyramidEngine() override;

    const PyramidInfo &info() const { return m_info; }
    bool isEligible() const;

    // 阻塞构建总览（≤ maxDim）。由后台线程调用；内部按瓦片读取，不整图解码。
    QImage buildOverview(int maxDim, int seq = 0) const;

    // 读取单块（阻塞）。供后台任务调用，内部串行化 libtiff 句柄。
    QImage readTile(int level, int tx, int ty) const;

    // GUI 线程调用：命中缓存直接返回；未命中则排队并返回空图。
    QImage cachedTile(int level, int tx, int ty);
    void requestTile(int level, int tx, int ty);
    void clearCache();
    qint64 cacheBytes() const { return m_cacheBytes; }

signals:
    void tileReady(int level, int tx, int ty);
    void tileFailed(int level, int tx, int ty);

private:
    explicit PyramidEngine(QObject *parent = nullptr);

    bool open(const QString &path, QString *error);
    bool scanDirectories();
    bool readCurrentLevel(PyramidLevel *level) const;
    void insertTile(quint64 key, const QImage &image);

    static quint64 tileKey(int level, int tx, int ty);

    PyramidInfo m_info;
    QByteArray m_name;   // TIFFClientOpen 会保存 name 指针，必须活到 TIFFClose
    QFile *m_file = nullptr;
    TIFF *m_tif = nullptr;
    mutable QMutex m_ioMutex;
    mutable quint64 m_currentDir = 0;
    bool m_sampleOk = false;

    // 瓦片缓存只在 GUI 线程访问（cachedTile / insertTile）。
    QHash<quint64, QImage> m_cache;
    QVector<quint64> m_lru;
    QSet<quint64> m_inflight;
    qint64 m_cacheBytes = 0;
};