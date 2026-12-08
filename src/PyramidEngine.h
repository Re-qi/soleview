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
//
// K3 T1：共享金字塔类型（PyramidLevel/Info/Math/TileCache）已迁入 ITileSource.h，
// 本文件反向 include 它；本类改为 ITileSource 的 TIFF 适配器实现，override 五个
// 接口方法，方法体零改。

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
#include <vector>

#include "DecodeLimits.h"
#include "ITileSource.h"

class QFile;
struct tiff;
typedef struct tiff TIFF;

class PyramidEngine : public ITileSource,
                      public std::enable_shared_from_this<PyramidEngine>
{
    Q_OBJECT
public:
    // 进入瓦片模式的像素下限：低于它的分块 TIFF 继续走原有整图路径，
    // 保证普通照片/小图零回归。超门限（单边 >65536 或 >4.5 亿像素）不受此限。
    static constexpr quint64 kMinPixels = PyramidMath::kMinPixels;

    static bool isTiffPath(const QString &path);
    // 打开并扫描目录；失败返回空指针。只读头部 + 首块试读，不整图解码。
    static std::shared_ptr<PyramidEngine> create(const QString &path, QString *error = nullptr);

    ~PyramidEngine() override;

    const PyramidInfo &info() const override { return m_info; }
    bool isEligible() const;
    bool isEligibleIgnoringIcc() const;

    // 阻塞构建总览（≤ maxDim）。由后台线程调用；内部按瓦片读取，不整图解码。
    QImage buildOverview(int maxDim, int seq = 0) const;

    // 读取单块（阻塞）。供后台任务调用，内部串行化 libtiff 句柄。
    QImage readTile(int level, int tx, int ty) const;

    // GUI 线程调用：命中缓存直接返回；未命中则排队并返回空图。
    QImage cachedTile(int level, int tx, int ty) override;
    void requestTile(int level, int tx, int ty);
    // 当前视口使用的层：换层时丢弃未开始的旧请求，旧层结果不再缓存/触发重绘。
    void setActiveLevel(int level) override;
    void setTileRequestsEnabled(bool enabled) override;
    void clearCache();
    qint64 cacheBytes() const override { return m_cache.bytes(); }
    qint64 trimTileCache(qint64 needBytes) override;

    // tileReady/tileFailed 信号已移到基类 ITileSource，本类删除重复声明。

private:
    explicit PyramidEngine(QObject *parent = nullptr);

    bool open(const QString &path, QString *error);
    bool scanDirectories();
    bool readCurrentLevel(PyramidLevel *level) const;
    void insertTile(quint64 key, const QImage &image);
    void pumpTileQueue();
    // K5：m_cache.bytes() 是唯一权威，变更后用 delta 回填账本桶。
    void syncLedgerBytes();

    // 用**指定句柄**读一块（不碰 m_ioMutex / m_currentDir）。多核并发读块共用。
    QImage readTileWith(TIFF *tif, quint64 *currentDir, int level, int tx, int ty) const;
    // 池化只读句柄：从池里借一把（没有就新开，池满则返回空并回落主句柄路径）。
    // 返回的句柄归调用方独占，用完必须调 releaseReadHandle() 归还。
    struct ReadHandle
    {
        TIFF *tif = nullptr;
        quint64 dir = ~quint64(0);
        bool pooled = false;
    };
    bool acquireReadHandle(ReadHandle *out);
    void releaseReadHandle(const ReadHandle &h);
    void closeReadHandles();
    // 测试接缝：并发借还单测直接锤 acquire/release（不经 requestTile 队列）。
    // 借还本身只有微秒级窗口，夹在真实读块之间压不出来，必须空转放大。
    friend struct PyramidEnginePoolAccess;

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

    // —— 只读句柄池（多核并发读块）——
    // 之前只有一把 m_tif + m_ioMutex，视口内多块瓦片的异步请求被串成一条线。
    // 现在每个并发 worker 独占一把**独立**只读 TIFF*（各自 QFile 回调 + 各自的
    // 当前目录缓存），彼此零共享，libtiff 不跨线程共用任何状态。
    // 借还发生在 DecodeService 的 Heavy worker 线程（pumpTileQueue），最多 4 个并发，
    // 因此池本身必须由 m_readPoolMutex 保护：既防止两个 worker 同时看到 !inUse 而
    // 拿到同一把 TIFF*，也防止 push_back 扩容时别的线程正在遍历。
    struct PooledHandle
    {
        QFile *file = nullptr;
        QByteArray name;
        TIFF *tif = nullptr;
        quint64 dir = ~quint64(0);
        bool inUse = false;
    };
    std::vector<PooledHandle> m_readPool;
    // 池锁与 m_ioMutex 分开：池化句柄的借还只锁池本身，绝不把并发读块串行化。
    mutable QMutex m_readPoolMutex;
    QString m_path;   // 池内句柄按需打开时用
    // 并发上限：不超过物理核的一半，且最多 4 把——瓦片请求是 IO+解压混合，
    // 再多只会抢带宽与内存预算（每把句柄都要独立的瓦片 raster 缓冲）。
    int maxReadHandles() const;

    // 瓦片缓存只在 GUI 线程访问（cachedTile / insertTile）。
    PyramidTileCache m_cache;
    qint64 m_accountedBytes = 0;   // 已记入账本的瓦片字节
    QSet<quint64> m_inflight;      // 实际正在读的块
    QList<TileRequest> m_pending;  // 待读栈：最新视口先读，满时丢最旧
    QSet<quint64> m_queued;        // 待读去重
    int m_reading = 0;             // 当前在飞读块数（多核并发）
    bool m_tileRequestsStopped = false;
    int m_activeLevel = -1;
};
