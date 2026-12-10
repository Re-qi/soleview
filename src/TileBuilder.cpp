#include "TileBuilder.h"

#include "DecodeLimits.h"
#include "DecodeService.h"
#include "MemoryBudgetLedger.h"
#include "RegionProvider.h"
#include "TileRowPump.h"
#include "TileStore.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QLockFile>
#include <QSet>
#include <QThread>
#include <QVector>
#include <QWaitCondition>
#include <QtConcurrent>
#include <QMutex>

#include <atomic>
#include <deque>
#include <exception>
#include <functional>
#include <cstring>
#include <memory>
#include <new>
#include <thread>
#include <utility>
#include <vector>

namespace TileBuilder {
namespace {

constexpr int kTile = TileStore::kTileSize;   // 256

// 进程内去重 + 测试钩子的共享状态。临界区都很短，绝不在持锁时调用钩子。
QMutex g_stateMutex;
QSet<QString> g_inflightKeys;
std::function<void()> g_testHook;
qint64 g_testCapBytes = 0;
QString g_testDecodeError;
QString g_testSinkWriteError;

// #96 冷开进度节流：只增不减 + 至少间隔 50 ms 才回投一次（100% 永远放行）。
// 调用方（GUI）因此可以无条件把每个值都转成 queued 调用，不会打爆事件循环。
class ProgressThrottle
{
public:
    explicit ProgressThrottle(std::function<void(int)> fn) : m_fn(std::move(fn)) {}

    void report(int percent)
    {
        if (!m_fn) {
            return;
        }
        percent = qBound(0, percent, 100);
        if (percent <= m_last) {
            return;   // 单调：取消/回退绝不把进度拉回去
        }
        if (percent < 100 && m_clock.isValid() && m_clock.elapsed() < 50) {
            return;
        }
        m_last = percent;
        if (m_clock.isValid()) {
            m_clock.restart();
        } else {
            m_clock.start();
        }
        m_fn(percent);
    }

private:
    std::function<void(int)> m_fn;
    int m_last = -1;
    QElapsedTimer m_clock;
};

qint64 dirBytesOf(const QString &path)
{
    qint64 sum = 0;
    QDirIterator it(path, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        sum += it.fileInfo().size();
    }
    return sum;
}

// manifest 完整即命中；命中时顺带刷新 lastUsed（与改造前 A9 热路径的 IO 完全一致）。
// requiredChannels 语义见 TileStore::manifestReadyForHit：0=PNG 动态判定，
// 3/4=静态已知通道。
bool tryManifestHit(const TileStore::Key &key, int requiredChannels)
{
    TileStore::Manifest m;
    if (!TileStore::load(key, &m)
        || !TileStore::manifestReadyForHit(m, requiredChannels)) {
        return false;
    }
    m.lastUsed = QDateTime::currentSecsSinceEpoch();
    TileStore::writeManifest(key, m);
    return true;
}

// 与 storeDir 目录 token 同源（sha1Prefix(canonicalPath)-size-mtime），
// 保证同一文件的不同拼写不会绕过去重；纯字符串计算，无 IO。
QString keyToken(const TileStore::Key &key)
{
    return QFileInfo(TileStore::storeDir(key)).fileName();
}

bool tryEnterInflight(const QString &token)
{
    QMutexLocker lock(&g_stateMutex);
    if (g_inflightKeys.contains(token)) {
        return false;
    }
    g_inflightKeys.insert(token);
    return true;
}

void leaveInflight(const QString &token)
{
    QMutexLocker lock(&g_stateMutex);
    g_inflightKeys.remove(token);
}

void invokeTestHook()
{
    std::function<void()> hook;
    {
        QMutexLocker lock(&g_stateMutex);
        hook = g_testHook;
    }
    if (hook) {
        hook();
    }
}

// RAII：析构体内顺序固定——先持锁清半成品目录，再解锁，最后释放 in-flight 名额
// （删除期间仍持跨进程锁，杜绝「先解锁、被别的进程新建、再误删已写带」的微秒窗口；
//  清理期间同进程同键请求仍立即拿到 busy，不会并发写同一目录）。
class BuildGuard
{
public:
    BuildGuard(const TileStore::Key &key, const QString &token, QString *err)
        : m_key(key), m_token(token), m_err(err)
    {
    }

    ~BuildGuard()
    {
        if (m_removeOnExit) {
            // 锁还在手：删除期间其他进程无法对同一 key 取锁重建。
            // .locks 在 storeDir 之外，删 storeDir 不会占用锁文件。
            QString removeErr;
            if (!TileStore::remove(m_key, &removeErr) && m_err) {
                m_err->append(QStringLiteral("+remove-failed"));
            }
        }
        if (m_lock && m_lockHeld) {
            m_lock->unlock();
            m_lockHeld = false;
        }
        if (m_inflightHeld) {
            leaveInflight(m_token);
            m_inflightHeld = false;
        }
    }

    void setLock(QLockFile *lock)
    {
        m_lock = lock;
        m_lockHeld = (lock != nullptr);
    }

    void removeOnExit() { m_removeOnExit = true; }

private:
    TileStore::Key m_key;
    QString m_token;
    QString *m_err = nullptr;
    QLockFile *m_lock = nullptr;
    bool m_lockHeld = false;
    bool m_inflightHeld = true;
    bool m_removeOnExit = false;
};

QImage bandToTile(const uchar *band, int bandWidth, int rowsInBand, int tx, int ty,
                  int rowOffset, int levelW, int levelH, int channels,
                  bool adaptAlpha = false, std::atomic<bool> *anyAlpha = nullptr)
{
    const int x0 = tx * kTile;
    const int y0 = ty * kTile;
    const int w = qMin(kTile, levelW - x0);
    const int h = qMin(kTile, levelH - y0);
    if (w <= 0 || h <= 0) {
        return QImage();
    }
    // band 只覆盖 [rowOffset, rowOffset+rowsInBand)，按带内局部行取像素；
    // 最后一带可能不足 256 行，按实际高度裁切，不补齐。
    const int localStart = y0 - rowOffset;
    if (localStart < 0 || localStart >= rowsInBand) {
        return QImage();
    }
    const int hh = qMin(h, rowsInBand - localStart);
    if (hh <= 0) {
        return QImage();
    }
    const int srcStride = bandWidth * channels;
    // #96 补充条款 3（方案 B）：按块自适应 3ch / 4ch。
    // 4ch 源（PNG colorType 6 / 4 通道 TIFF）在这里顺手扫一遍本块 alpha：
    //   * 全 255 → 落 3ch RGB888（不透明块零膨胀，deflate 不再为全 255 的 alpha 付钱）；
    //   * 出现 <255 → 落 4ch RGBA8888，并原子标记 anyAlphaSeen（决定 manifest/overview）。
    // 逐块判定，同一张图允许混装；TileStore::readTile 按每块头里的 channels 独立读回。
    int outCh = channels;
    if (channels == 4 && adaptAlpha) {
        bool opaque = true;
        for (int y = 0; y < hh && opaque; ++y) {
            const uchar *src = band + size_t(localStart + y) * size_t(srcStride)
                             + size_t(x0) * 4;
            for (int x = 0; x < w; ++x) {
                if (src[size_t(x) * 4 + 3] != 255) {
                    opaque = false;
                    break;
                }
            }
        }
        if (opaque) {
            outCh = 3;
        } else if (anyAlpha) {
            anyAlpha->store(true, std::memory_order_relaxed);
        }
    }
    QImage img(w, hh, outCh == 4 ? QImage::Format_RGBA8888 : QImage::Format_RGB888);
    if (img.isNull()) {
        return QImage();
    }
    if (outCh == channels) {
        // 同通道：带内像素本来就是紧密的 3ch/4ch，整行 memcpy（与逐像素写逐字节一致）。
        const int dstBytes = w * channels;
        for (int y = 0; y < hh; ++y) {
            const uchar *src = band + size_t(localStart + y) * size_t(srcStride)
                             + size_t(x0) * size_t(channels);
            std::memcpy(img.scanLine(y), src, size_t(dstBytes));
        }
        return img;
    }
    // 4ch 源 → 3ch 落盘：alpha 已确认全 255，直接丢弃第 4 字节（R,G,B 顺序不变）。
    for (int y = 0; y < hh; ++y) {
        const uchar *src = band + size_t(localStart + y) * size_t(srcStride)
                         + size_t(x0) * 4;
        uchar *dst = img.scanLine(y);
        for (int x = 0; x < w; ++x) {
            dst[size_t(x) * 3 + 0] = src[size_t(x) * 4 + 0];
            dst[size_t(x) * 3 + 1] = src[size_t(x) * 4 + 1];
            dst[size_t(x) * 3 + 2] = src[size_t(x) * 4 + 2];
        }
    }
    return img;
}

class Sink : public RegionProvider::TileSink
{
public:
    // minDiskLevel > 0 时：L0 与比它更细的层都不落盘（也不分配降采样带），
    // 只有 >= max(1, minDiskLevel) 的层建瓦片；那些不落盘的层由 TileStoreSource
    // 在需要时从源条带 TIFF 流式解码。0 = 全层落盘（与改造前逐字节一致）。
    Sink(const TileStore::Key &key, const QSize &src, int levels,
         const std::atomic<bool> *cancel, int channels, int minDiskLevel = 0,
         bool adaptAlpha = false)
        : m_key(key), m_src(src), m_levels(levels), m_cancel(cancel)
        , m_channels(channels == 4 ? 4 : 3)
        , m_adaptAlpha(adaptAlpha && channels == 4)
        , m_minDiskLevel(qBound(0, minDiskLevel, qMax(0, levels - 1)))
    {
        {
            QMutexLocker lock(&g_stateMutex);
            m_testWriteError = g_testSinkWriteError;
        }
        m_sizes.resize(m_levels);
        m_bands.resize(m_levels);
        m_rows.resize(m_levels, 0);
        m_written.resize(m_levels, 0);
        m_cols.resize(m_levels, 0);
        for (int l = 0; l < m_levels; ++l) {
            m_sizes[l] = levelSize(src, l);
            m_cols[l] = (m_sizes[l].width() + kTile - 1) / kTile;
            if (l > 0 && l >= qMax(1, m_minDiskLevel)) {
                // 降采样层自己攒满 256 行才写盘（与 L0 同块高，便于按行定位）
                m_bands[l].resize(size_t(m_sizes[l].width()) * size_t(kTile)
                                  * size_t(m_channels));
            }
        }
    }

    // 首遍实测到 alpha<255 → 建 4ch RGBA 瓦片；否则 3ch（不透明图零膨胀）。
    bool wantsAlpha() const override { return m_channels == 4; }
    int channels() const { return m_channels; }

    // #96 补充条款 3：按块自适应后的落盘口径（3 或 4）。
    // 非自适应源（JPEG/BMP/TIFF 静态通道）永远等于 bands 的通道数，命中判据不变。
    bool anyAlphaSeen() const { return m_anyAlpha.load(std::memory_order_acquire); }
    int manifestChannels() const
    {
        if (!m_adaptAlpha) {
            return m_channels;
        }
        return anyAlphaSeen() ? 4 : 3;
    }

    void onBandReady(int level, int bandRows, const uchar *band, int width) override
    {
        if (level != 0 || bandRows <= 0 || m_failed) {
            return;
        }
        // L0：本带就是 256 行，按行偏移写一整排块；按需层模式下 L0 不写盘，
        // 但仍按 bandRows 记账（completeLevels 的 L0 口径不变）。
        if (m_minDiskLevel == 0) {
            writeBand(0, band, width, bandRows, m_written[0]);
        }
        m_written[0] += bandRows;
        reduceFrom(band, width, bandRows);
    }

    bool isCancelled() const override
    {
        return m_cancel && m_cancel->load();
    }

    // 收尾：降采样层最后不足 256 行的残带必须补写，否则每层底部会缺一条。
    void finish()
    {
        for (int l = qMax(1, m_minDiskLevel); l < m_levels && !m_failed; ++l) {
            if (m_rows[l] <= 0) {
                continue;
            }
            writeBand(l, m_bands[l].data(), m_sizes[l].width(), m_rows[l], m_written[l]);
            m_written[l] += m_rows[l];
            m_rows[l] = 0;
        }
    }

    bool failed() const override { return m_failed; }
    QString error() const { return m_err; }
    int writtenRowsL0() const { return m_written.empty() ? 0 : m_written[0]; }
    // 每层写出的行数必须等于该层高度；否则 manifest 不能标记 complete。
    // 按需层模式下只校验真正落盘的层（>= max(1, minDiskLevel)），L0 仍按行记账。
    bool completeLevels() const
    {
        for (int l = 0; l < m_levels; ++l) {
            if (l > 0 && l < qMax(1, m_minDiskLevel)) {
                continue;   // 不落盘的层：无行可校验（由运行时按需解码）
            }
            if (m_written.at(l) != m_sizes.at(l).height()) {
                return false;
            }
        }
        return true;
    }

private:
    void fail(const QString &why)
    {
        if (!m_failed) {
            m_failed = true;
            m_err = why;
        }
    }

    void writeBand(int level, const uchar *band, int bandWidth, int rowsInBand,
                   int rowOffset)
    {
        // 仅供 QA 注入写盘失败的确定性钩子（默认空，生产零影响）。用来钉死
        // 「写盘失败绝不能伪装成用户取消」这条回归。构造时快照，避免 worker 线程
        // 与测试线程并发读写全局钩子。
        if (!m_testWriteError.isEmpty()) {
            fail(m_testWriteError);
            return;
        }
        const int levelH = m_sizes[level].height();
        const int ty = rowOffset / kTile;
        if ((rowOffset % kTile) != 0) {
            fail(QStringLiteral("band-misaligned"));
            return;
        }
        // 并行编码+落盘：4500 块串行时文件创建是主耗时，按块并行后接近 IO 上限。
        // 目录必须在这里先建好：多线程同时 mkpath 同一路径会互相返回失败。
        QDir().mkpath(QStringLiteral("%1/L%2/%3")
                          .arg(TileStore::storeDir(m_key))
                          .arg(level)
                          .arg(ty, 2, 10, QLatin1Char('0')));
        QVector<int> cols(m_cols[level]);
        for (int i = 0; i < cols.size(); ++i) {
            cols[i] = i;
        }
        std::atomic<int> failedCount{0};
        QMutex errMutex;
        QString firstErr;
        QtConcurrent::blockingMap(cols, [&](int &tx) {
            if (failedCount.load(std::memory_order_relaxed) > 0) {
                return;
            }
            const QImage tile = bandToTile(band, bandWidth, rowsInBand, tx, ty,
                                           rowOffset, m_sizes[level].width(), levelH,
                                           m_channels, m_adaptAlpha, &m_anyAlpha);
            if (tile.isNull()) {
                return;
            }
            QString err;
            if (!TileStore::writeTile(m_key, level, tx, ty, tile, &err)) {
                QMutexLocker lock(&errMutex);
                if (firstErr.isEmpty()) {
                    firstErr = err;
                }
                failedCount.fetch_add(1, std::memory_order_relaxed);
            }
        });
        if (failedCount.load() > 0) {
            fail(firstErr);
        }
    }

    // L0 带 → 各降采样层：2×2 盒式平均；每层攒满 256 行写一排块。
    // 3ch 路径逐字节保持原样；4ch 用「预乘平均后再反预乘」，避免透明像素的
    // RGB 把不透明邻居染色（全透明 4 像素输出 (0,0,0,0)，不除零）。
    // 按需层模式从 max(1, m_minDiskLevel) 起（每层都从 L0 带直接降采样，与更细层无关）。
    void reduceFrom(const uchar *band, int bandWidth, int rows)
    {
        for (int l = qMax(1, m_minDiskLevel); l < m_levels; ++l) {
            const int lw = m_sizes[l].width();
            // 带内取整会让奇数高度在每层丢尾行；按 ceil 计入本带，跨带总和才等于层高
            //（256 行带对所有层都可整除，只有最后一条残带需要向上取整）。
            const int rowsOut = (rows + (1 << l) - 1) / (1 << l);
            if (rowsOut <= 0) {
                continue;
            }
            uchar *dst = m_bands[l].data();
            const int ch = m_channels;
            for (int y = 0; y < rowsOut; ++y) {
                uchar *line = dst + size_t(m_rows[l] + y) * size_t(lw) * size_t(ch);
                const int sy = y * (1 << l);
                const int sy2 = qMin(sy + 1, rows - 1);
                for (int x = 0; x < lw; ++x) {
                    const int sx = x * (1 << l);
                    const int sx2 = qMin(sx + 1, bandWidth - 1);
                    const uchar *p00 = band + (size_t(sy) * size_t(bandWidth)
                                               + size_t(sx)) * size_t(ch);
                    const uchar *p01 = band + (size_t(sy) * size_t(bandWidth)
                                               + size_t(sx2)) * size_t(ch);
                    const uchar *p10 = band + (size_t(sy2) * size_t(bandWidth)
                                               + size_t(sx)) * size_t(ch);
                    const uchar *p11 = band + (size_t(sy2) * size_t(bandWidth)
                                               + size_t(sx2)) * size_t(ch);
                    if (ch == 4) {
                        const quint32 a00 = p00[3], a01 = p01[3];
                        const quint32 a10 = p10[3], a11 = p11[3];
                        const quint32 asum = a00 + a01 + a10 + a11;
                        if (asum == 0) {
                            line[size_t(x) * 4 + 0] = 0;
                            line[size_t(x) * 4 + 1] = 0;
                            line[size_t(x) * 4 + 2] = 0;
                            line[size_t(x) * 4 + 3] = 0;
                            continue;
                        }
                        const quint32 rsum = quint32(p00[0]) * a00 + quint32(p01[0]) * a01
                                           + quint32(p10[0]) * a10 + quint32(p11[0]) * a11;
                        const quint32 gsum = quint32(p00[1]) * a00 + quint32(p01[1]) * a01
                                           + quint32(p10[1]) * a10 + quint32(p11[1]) * a11;
                        const quint32 bsum = quint32(p00[2]) * a00 + quint32(p01[2]) * a01
                                           + quint32(p10[2]) * a10 + quint32(p11[2]) * a11;
                        line[size_t(x) * 4 + 0] = uchar((rsum + asum / 2) / asum);
                        line[size_t(x) * 4 + 1] = uchar((gsum + asum / 2) / asum);
                        line[size_t(x) * 4 + 2] = uchar((bsum + asum / 2) / asum);
                        line[size_t(x) * 4 + 3] = uchar((asum + 2) / 4);
                    } else {
                        line[size_t(x) * 3 + 0] = uchar((p00[0] + p01[0] + p10[0] + p11[0]) / 4);
                        line[size_t(x) * 3 + 1] = uchar((p00[1] + p01[1] + p10[1] + p11[1]) / 4);
                        line[size_t(x) * 3 + 2] = uchar((p00[2] + p01[2] + p10[2] + p11[2]) / 4);
                    }
                }
            }
            m_rows[l] += rowsOut;
            if (m_rows[l] >= kTile) {
                writeBand(l, m_bands[l].data(), lw, kTile, m_written[l]);
                m_written[l] += kTile;
                m_rows[l] = 0;
            }
        }
    }

    TileStore::Key m_key;
    QSize m_src;
    int m_levels = 1;
    const std::atomic<bool> *m_cancel = nullptr;
    int m_channels = 3;
    QVector<QSize> m_sizes;
    QVector<int> m_cols;
    std::vector<std::vector<uchar>> m_bands;
    QVector<int> m_rows;      // 当前层已攒的未写行数
    QVector<int> m_written;   // 当前层已写出的行数
    int m_minDiskLevel = 0;   // < 该层不落盘（按需流式解码）
    // #96 补充条款 3：按块自适应 3ch/4ch（仅 PNG colorType 6 这类动态通道源开启）。
    bool m_adaptAlpha = false;
    std::atomic<bool> m_anyAlpha{false};
    QString m_testWriteError;
    bool m_failed = false;
    QString m_err;
};

// #90 / #96 轨道二：把「inflate 主循环」和「切块 + 编码 + 落盘」解耦。
//
// 单遍化之后，readPngOverview 的主循环既要 inflate 又要同步抽 2048 全览，而
// Sink::writeBand 里的编码落盘是阻塞的 —— 不解耦的话，单遍的总时长 = inflate +
// 落盘，首帧反而比原来「首遍只 inflate」更慢。有界队列让主循环全速 inflate、
// 后台线程按序喂 Sink，主循环只在队列满时背压。
//
// 队列必须有界：一个行带是 width×256×channels 字节，32000 宽 RGBA 单带就 32.8 MB，
// 深度 2 + 在飞 1 + 读侧 1 ≈ 4 带，峰值与源图总像素无关。
//
// 只用一个 worker：Sink 的降采样层靠 m_rows/m_written 顺序累积，多 worker 会让
// 行带乱序到达并踩坏各层带缓冲。单线程已足够解耦（切块内部仍按列并行）。
class AsyncBandSink : public RegionProvider::TileSink
{
public:
    AsyncBandSink(Sink *inner, int depth)
        : m_inner(inner), m_depth(qMax(1, depth))
    {
        m_worker = std::thread([this]() { run(); });
    }

    ~AsyncBandSink() override
    {
        // 析构必须先让 worker 退出并 join：否则后台线程会继续访问已释放的 inner。
        abort();
    }

    AsyncBandSink(const AsyncBandSink &) = delete;
    AsyncBandSink &operator=(const AsyncBandSink &) = delete;

    bool wantsAlpha() const override { return m_inner->wantsAlpha(); }

    void onBandReady(int level, int bandRows, const uchar *argb, int width) override
    {
        if (level != 0 || bandRows <= 0 || m_abort.load(std::memory_order_acquire)) {
            return;
        }
        const size_t bytes = size_t(width) * size_t(bandRows) * size_t(m_inner->channels());
        Band band;
        band.level = level;
        band.rows = bandRows;
        band.width = width;
        try {
            band.data.resize(bytes);
        } catch (const std::bad_alloc &) {
            // 生产侧同样不能让异常逃进解码线程：发布失败，主循环按写盘失败停手。
            publishFailure(QStringLiteral("band-out-of-memory"));
            return;
        }
        std::memcpy(band.data.data(), argb, bytes);
        {
            QMutexLocker lock(&m_mutex);
            // 背压：队列满就等 worker 腾位置，绝不让 inflate 无界跑在前面。
            // worker 因异常退出后队列再也不会被消费，这里必须一并放行，否则
            // 解码线程会永久卡在背压上（死锁）。
            while (m_queue.size() >= size_t(m_depth) && !m_abort.load(std::memory_order_acquire)
                   && !m_innerFailed.load(std::memory_order_acquire)) {
                m_notFull.wait(&m_mutex);
            }
            if (m_abort.load(std::memory_order_acquire)
                || m_innerFailed.load(std::memory_order_acquire)) {
                return;
            }
            m_queue.push_back(std::move(band));
        }
        m_notEmpty.wakeOne();
    }

    bool isCancelled() const override
    {
        // 只反映「用户取消 / 调用方主动中止」。内层写盘失败绝不能折进来：
        // 那会让 build() 返回 "cancelled"，上层静默不回落、删掉缓存目录，
        // 还把 m_tilePreviewPath 永久锁在像素动作上。写盘失败走 failed()。
        return m_abort.load(std::memory_order_acquire) || m_inner->isCancelled();
    }

    // 下游建层已失败：解码主循环据此尽早停手，原因由 build() 单独回报。
    bool failed() const override
    {
        return m_innerFailed.load(std::memory_order_acquire);
    }

    // worker 抛异常时的原因（join 之后读）。内层 Sink 自己失败时为空。
    QString workerError() const { return m_workerError; }

    // 正常收尾：等队列排空，保证每个行带都喂进了 Sink。
    void drain()
    {
        {
            QMutexLocker lock(&m_mutex);
            m_finishing = true;
        }
        m_notEmpty.wakeAll();
        joinWorker();
    }

    // 异常收尾：丢弃未处理的行带尽快释放内存，不再喂 Sink。
    void abort()
    {
        {
            QMutexLocker lock(&m_mutex);
            m_abort.store(true, std::memory_order_release);
            m_queue.clear();
        }
        m_notFull.wakeAll();
        m_notEmpty.wakeAll();
        joinWorker();
    }

private:
    // 生产侧（解码线程）与消费侧（worker）都可能发布失败，统一在锁内写，
    // 只在 join 之后读。
    void publishFailure(const QString &why)
    {
        QMutexLocker lock(&m_mutex);
        if (m_workerError.isEmpty()) {
            m_workerError = why;
        }
        m_innerFailed.store(true, std::memory_order_release);
        // 生产侧可能正卡在背压上等 worker 腾位置：worker 已经不消费了，必须叫醒它。
        m_notFull.wakeAll();
    }

    struct Band
    {
        int level = 0;
        int rows = 0;
        int width = 0;
        std::vector<uchar> data;
    };

    void joinWorker()
    {
        if (m_worker.joinable()) {
            m_worker.join();
        }
    }

    void run()
    {
        for (;;) {
            Band band;
            {
                QMutexLocker lock(&m_mutex);
                while (m_queue.empty() && !m_finishing
                       && !m_abort.load(std::memory_order_acquire)
                       && !m_innerFailed.load(std::memory_order_acquire)) {
                    m_notEmpty.wait(&m_mutex);
                }
                if (m_abort.load(std::memory_order_acquire)
                    || m_innerFailed.load(std::memory_order_acquire)) {
                    return;   // 已中止或已失败：不再消费剩余行带
                }
                if (m_queue.empty()) {
                    return;   // m_finishing 且队列已空
                }
                band = std::move(m_queue.front());
                m_queue.pop_front();
            }
            m_notFull.wakeOne();
            // 后台线程里任何异常都不能逃出去：std::thread 的入口一旦抛，运行时直接
            // std::terminate，整进程崩在「建层失败」这种可恢复的场景上。捕获后把失败
            // 状态发布出去，主循环与 build() 走既有的「写盘失败」分支安全回落。
            try {
                m_inner->onBandReady(band.level, band.rows, band.data.data(), band.width);
            } catch (const std::bad_alloc &) {
                publishFailure(QStringLiteral("sink-out-of-memory"));
                return;
            } catch (const std::exception &e) {
                publishFailure(QString::fromLatin1(e.what()));
                return;
            } catch (...) {
                publishFailure(QStringLiteral("sink-unknown-exception"));
                return;
            }
            // m_failed 只在 worker 与 join 之后的主线程读，这里由 worker 原子发布给
            // inflate 主循环做提前停止，避免跨线程读非原子标志。
            if (m_inner->failed()) {
                m_innerFailed.store(true, std::memory_order_release);
            }
        }
    }

    Sink *m_inner = nullptr;
    int m_depth = 2;
    mutable QMutex m_mutex;
    QWaitCondition m_notEmpty;
    QWaitCondition m_notFull;
    std::deque<Band> m_queue;
    std::atomic<bool> m_abort{false};
    std::atomic<bool> m_innerFailed{false};
    QString m_workerError;   // 只在 join 之后读
    bool m_finishing = false;
    std::thread m_worker;
};

// 全览目标尺寸：与 RegionProvider::clampTarget 同口径（2048 框、等比、不放大）。
QSize overviewTarget(const QSize &src, const QSize &maxSize)
{
    QSize box = maxSize;
    if (!box.isValid() || box.width() <= 0 || box.height() <= 0) {
        box = QSize(2048, qMax(1, int(qint64(src.height()) * 2048 / qMax(1, src.width()))));
    }
    if (src.width() <= box.width() && src.height() <= box.height()) {
        return src;
    }
    QSize target = src;
    target.scale(box, Qt::KeepAspectRatio);
    return (target.width() > 0 && target.height() > 0) ? target : src;
}

// 提交一次建层：校验每层行数 → overview 落盘（可选）→ 单图上限 → complete manifest。
// 调用方负责失败时持锁清理（guard.removeOnExit）。sink 内部的 finish() 也在这里做，
// PNG/JPEG/BMP 三条路径共用同一提交口径。
bool commitBuild(const TileStore::Key &key, const QSize &src, int levels, Sink *sink,
                 const QImage &overview, qint64 imageCap, QString *err,
                 int minDiskLevel = 0)
{
    if (sink->failed()) {
        if (err) *err = sink->error();
        return false;
    }
    sink->finish();
    if (sink->failed()) {
        if (err) *err = sink->error();
        return false;
    }
    const int rowsL0 = sink->writtenRowsL0();
    if (rowsL0 <= 0) {
        if (err) *err = QStringLiteral("no-rows");
        return false;
    }
    // 奇数高度/残带必须在每层补齐；缺行时宁可回落整图，也不写 complete=1 的残缺金字塔。
    if (rowsL0 != src.height() || !sink->completeLevels()) {
        if (err) *err = QStringLiteral("incomplete-levels");
        return false;
    }

    TileStore::Manifest m;
    m.key = key;
    m.source = src;
    for (int l = 0; l < levels; ++l) {
        TileStore::LevelDesc d;
        d.width = levelSize(src, l).width();
        d.height = levelSize(src, l).height();
        d.cols = (d.width + kTile - 1) / kTile;
        d.rows = (d.height + kTile - 1) / kTile;
        m.levels.append(d);
    }
    m.complete = true;
    m.l0Complete = (minDiskLevel == 0);
    m.alphaChecked = true;   // 通道口径由头部事实决定（PNG colorType / JPEG·BMP 静态），可信
    // #96 补充条款 3：manifest 的 channels 以「实际落盘结果」为准（PNG colorType 6
    // 全不透明时是 3，出现透明像素时是 4），与逐块头里的 channels 口径一致。
    const int outChannels = sink->manifestChannels();
    m.channels = outChannels;
    m.minDiskLevel = qBound(0, minDiskLevel, qMax(0, levels - 1));
    m.rowsDoneL0 = (m.minDiskLevel == 0) ? rowsL0 : 0;
    m.builtAt = QDateTime::currentSecsSinceEpoch();
    m.lastUsed = m.builtAt;

    // 全览垫底帧：先落盘并验证，最后才写 complete manifest。
    // complete=1 是唯一的提交点，绝不出现「宣告完整却没有 overview.png」的目录。
    if (!overview.isNull()) {
        // #96 补充条款 3：整图完全不透明时 overview 也去 alpha（3ch PNG），
        // 与 manifest.channels==3 同一事实来源；有透明像素则原样保留 alpha。
        QImage overviewOut = overview;
        if (outChannels == 3 && overviewOut.hasAlphaChannel()) {
            overviewOut = overviewOut.convertToFormat(QImage::Format_RGB32);
        }
        const QString dir = TileStore::storeDir(key);
        const QString tmp = dir + QStringLiteral("/overview.png.tmp");
        const QString finalPath = dir + QStringLiteral("/overview.png");
        if (!overviewOut.save(tmp, "PNG")) {
            if (err) *err = QStringLiteral("overview-save-failed");
            return false;
        }
        if (!QFile::rename(tmp, finalPath)) {
            if (err) *err = QStringLiteral("overview-rename-failed");
            return false;
        }
        const QFileInfo oi(finalPath);
        if (!oi.isFile() || oi.size() <= 0) {
            if (err) *err = QStringLiteral("overview-empty");
            return false;
        }
        QImageReader reader(finalPath);
        if (!reader.canRead() || reader.read().isNull()) {
            if (err) *err = QStringLiteral("overview-unreadable");
            return false;
        }
    }
    // overview 为空时保持原有降级：跳过保存、仍写 complete manifest；
    // 首屏可由瓦片补齐，这不算失败（QA 勿按失败用例判定）。

    // rename 之后再统计，避免漏算 overview.png 体积。
    m.bytes = TileStore::dirBytes(key);

    // Q2 单图上限：只丢 L0 行目录（降采样层与 overview 保留，fit 仍清晰）。
    // 按需层模式（minDiskLevel > 0）压根没写 L0：巨图的内存/磁盘口径已由
    // chooseMinDiskLevel 事先压在上限内，这里不再做无意义的递归删行，
    // 也不再承诺「100% 时回退整图」——那些层改由源条带 TIFF 流式解码。
    if (m.minDiskLevel == 0) {
        if (!enforceImageCap(key, imageCap, &m, src)) {
            if (err) *err = QStringLiteral("cap-manifest-failed");
            return false;
        }
    }

    TileStore::clearInvalid(key);   // 重建成功：撤掉旧代墓碑，让 complete=1 重新可命中
    if (!TileStore::writeManifest(key, m, err)) {
        return false;
    }
    return true;
}

} // namespace

void WholeImageReserve::release()
{
    // 原子交换：并发/重复调用只有第一次拿到非零额度，绝不会二次 releaseInFlight
    // （二次释放会把别的任务的预留吃掉，并让 underflowCount() 变成非 0）。
    const qint64 bytes = m_bytes.exchange(0, std::memory_order_acq_rel);
    if (bytes > 0) {
        DecodeService::instance().ledger().releaseInFlight(bytes);
    }
}

std::shared_ptr<WholeImageReserve> makeWholeImageReserve(qint64 bytes)
{
    // 删除器 = 兜底释放：最后一个持有者析构时（build() 已返回、queued lambda 被丢弃、
    // 窗口关闭等）额度必须归还，且与显式 release() 互斥（都走同一个原子交换）。
    return std::shared_ptr<WholeImageReserve>(new WholeImageReserve(bytes),
                                              [](WholeImageReserve *p) {
        if (p) {
            p->release();
            delete p;
        }
    });
}

int levelCountFor(const QSize &source)
{
    if (!source.isValid() || source.width() <= 0 || source.height() <= 0) {
        return 0;
    }
    int n = 1;
    while (n < kMaxLevels) {
        const int minSide = qMin(source.width(), source.height()) >> n;
        ++n;                 // 含当前层
        if (minSide <= 350) {
            break;           // 最小边第一次缩到 ~350px 即停
        }
    }
    return n;
}

QSize levelSize(const QSize &source, int level)
{
    const int d = 1 << level;
    return QSize((source.width() + d - 1) / d, (source.height() + d - 1) / d);
}

int chooseMinDiskLevel(const QSize &src, int levels, int channels,
                       qint64 imageCap, bool supportsOnDemand)
{
    // 不支持按需流式的源（PNG/JPEG/BMP）或预算未知：全层落盘，行为零回退。
    if (!supportsOnDemand || levels <= 1 || imageCap <= 0) {
        return 0;
    }
    const int ch = (channels == 4) ? 4 : 3;
    // 层尺寸都是 ceil(w/2^l)，int64 求和最多到 ~9e18，20 亿像素级也远未触顶。
    auto rawBytesFrom = [&](int start) -> qint64 {
        qint64 sum = 0;
        for (int l = qMax(0, start); l < levels; ++l) {
            const QSize ls = levelSize(src, l);
            sum += qint64(ls.width()) * qint64(ls.height()) * qint64(ch);
        }
        return sum;
    };
    // 普通尺寸、且整座金字塔原始字节装得进预算：仍然全层落盘（老图命中口径不变）。
    if (!DecodeLimits::exceeds(src) && rawBytesFrom(0) <= imageCap) {
        return 0;
    }
    // 预留 10 MiB（或预算的 10%）给 overview 与目录元数据，别让瓦片把上限吃满。
    const qint64 headroom = qMin<qint64>(qint64(10) << 20, imageCap / 10);
    const qint64 budget = qMax<qint64>(0, imageCap - headroom);
    for (int start = 1; start < levels; ++start) {
        const qint64 raw = rawBytesFrom(start);
        if (raw + raw / 10 <= budget) {
            return start;
        }
    }
    return levels - 1;
}

qint64 perImageCapBytes(qint64 sourceBytes, const QSize &sourceSize)
{
    constexpr qint64 kMaxCap = qint64(1) << 30;   // 拍板 A：硬顶 500 MiB → 1 GiB
    constexpr qint64 kMinCappedSource = qint64(8) << 20;
    // 小图不设单图上限：3×源文件太小会误截断瓦片（8 MiB 以下本来也进不了瓦片路径）。
    if (sourceBytes < kMinCappedSource) {
        return 0;
    }
    // 4×像素 = 「3 B/px 全金字塔不压缩」的原始上界：允许整座金字塔无压缩放下。
    // 高压缩源（15 MB JPEG）不再被 3× 截断，未压缩源（BMP/TIFF）仍按 3×源。
    qint64 pixelCap = 0;
    if (sourceSize.isValid() && sourceSize.width() > 0 && sourceSize.height() > 0) {
        pixelCap = qint64(4) * qint64(sourceSize.width()) * qint64(sourceSize.height());
    }
    return qMin(kMaxCap, qMax(sourceBytes * 3, pixelCap));
}

void setTestPerImageCapBytes(qint64 capBytes)
{
    QMutexLocker lock(&g_stateMutex);
    g_testCapBytes = qMax<qint64>(0, capBytes);
}

void setTestDecodeError(const QString &error)
{
    QMutexLocker lock(&g_stateMutex);
    g_testDecodeError = error;
}

void setTestSinkWriteError(const QString &error)
{
    QMutexLocker lock(&g_stateMutex);
    g_testSinkWriteError = error;
}

bool enforceImageCap(const TileStore::Key &key, qint64 capBytes,
                     TileStore::Manifest *m, const QSize &source)
{
    if (capBytes <= 0 || !m) {
        return true;
    }
    qint64 bytes = TileStore::dirBytes(key);
    if (bytes <= capBytes) {
        return true;
    }
    const QString l0Dir = TileStore::storeDir(key) + QStringLiteral("/L0");
    // >100 行时目录名不再等宽（"100" 字典序排在 "11" 前），必须按数值排。
    QVector<int> rows;
    for (const QString &name : QDir(l0Dir).entryList(
             QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        bool ok = false;
        const int n = name.toInt(&ok);
        if (ok) {
            rows.append(n);
        }
    }
    std::sort(rows.begin(), rows.end());
    int keptRows = rows.size();
    for (int i = rows.size() - 1; i >= 0 && bytes > capBytes; --i) {
        const QString rowDir = l0Dir + QLatin1Char('/')
                             + QStringLiteral("%1").arg(rows.at(i), 2, 10, QLatin1Char('0'));
        const qint64 rowBytes = dirBytesOf(rowDir);
        if (QDir(rowDir).removeRecursively()) {
            bytes -= rowBytes;
            keptRows = i;
        }
    }
    m->bytes = qMax<qint64>(0, bytes);
    if (keptRows < rows.size()) {
        m->l0Complete = false;
        const int highestKeptRow = keptRows > 0 ? rows.at(keptRows - 1) + 1 : 0;
        m->rowsDoneL0 = qMin(source.height(), highestKeptRow * kTile);
    }
    return TileStore::writeManifest(key, *m);
}

bool build(const QString &path, const std::atomic<bool> *cancel, QString *err,
           OverviewHandler onOverview, bool useIcc, const QSize &previewSize,
           WholeImageHandler onWholeImage, qint64 wholeImageBudgetBytes,
           ProgressHandler onProgress)
{
    if (err) {
        err->clear();
    }
    ProgressThrottle progress(std::move(onProgress));
    // 统一探测：PNG 第一刀规则不变；JPEG/BMP 按 M2 白名单与 ICC 开关判定。
    const TileRowPump::SourceInfo info = TileRowPump::probe(path, useIcc);
    if (!info.eligible) {
        if (err) {
            *err = info.reason.isEmpty() ? QStringLiteral("not-eligible")
                                         : QStringLiteral("not-eligible: %1").arg(info.reason);
        }
        return false;
    }
    const QFileInfo fi(path);
    TileStore::Key key;
    key.canonicalPath = fi.canonicalFilePath();
    key.sizeBytes = fi.size();
    key.mtimeSec = fi.lastModified().toSecsSinceEpoch();
    if (!key.valid()) {
        if (err) *err = QStringLiteral("bad-key");
        return false;
    }

    const QSize src = info.size();
    // 分派层已用 DecodeLimits 拦截过；这里再兜一层，保证任何调用方都不会把
    // 32768×32768 1-bit BMP（10.7 亿像素）送进建层。
    // 条带 TIFF 走瓦片管线：任一时刻只持有一条带缓冲，内存与源图总像素无关，
    // 因此按 exceedsTilePipeline() 放行巨图；PNG/JPEG/BMP 仍是整图口径。
    const bool tilePipeline = (info.format == TileRowPump::Format::Tiff);
    if (tilePipeline ? DecodeLimits::exceedsTilePipeline(src) : DecodeLimits::exceeds(src)) {
        if (err) *err = QStringLiteral("too-large");
        return false;
    }
    const int levels = levelCountFor(src);

    qint64 imageCap = 0;
    QString testDecodeError;
    {
        QMutexLocker lock(&g_stateMutex);
        imageCap = g_testCapBytes;
        testDecodeError = g_testDecodeError;
    }
    if (imageCap <= 0) {
        imageCap = perImageCapBytes(fi.size(), src);
    }

    // PNG 动态判定（0）：首遍实测 alpha 后 channels∈{3,4}；JPEG/BMP 静态 3ch。
    const int requiredChannels = info.requiredChannels;

    // ① 无锁命中快路径：manifest 完整直接跳过整个解码。
    //    绝不在命中前取锁，避免给 A9「跨进程重开 <300 ms」热路径新增锁文件 IO。
    if (tryManifestHit(key, requiredChannels)) {
        return true;
    }

    // ② 进程内 in-flight 去重（零 IO 快速路径）：直接复用 storeDir 的目录 token，
    //    同一文件的不同拼写也落到同一把锁。重复请求立即返回 busy。
    const QString token = keyToken(key);
    if (!tryEnterInflight(token)) {
        if (err) {
            *err = QStringLiteral("busy");
        }
        return false;
    }
    // QLockFile 先于 guard 构造： guard 析构时持锁删除瓦片、再解锁，锁对象随后析构。
    QLockFile lock(TileStore::locksDir() + QLatin1Char('/') + token
                   + QStringLiteral(".lock"));
    BuildGuard guard(key, token, err);

    // ③ 跨进程兜底：锁文件放 <root>/.locks/，绝不进 storeDir，
    //    这样 TileStore::remove() / pruneTo() 不会误删锁文件。
    const QString lockDir = QFileInfo(lock.fileName()).path();
    if (!QDir().mkpath(lockDir)) {
        if (err) {
            *err = QStringLiteral("lock-dir");
        }
        return false;
    }
    if (!lock.tryLock()) {
        if (err) {
            *err = QStringLiteral("busy");
        }
        return false;
    }
    guard.setLock(&lock);

    // ④ 双重检查：取锁后再查一次 manifest，避免给已经建好的图重复解码。
    if (tryManifestHit(key, requiredChannels)) {
        return true;
    }
    // 带墓碑/旧 RGBA 未验缓存先整体让位；否则旧 overview.png 会让这次重建的 rename 失败。
    if (!TileStore::quarantineInvalid(key)
        || (info.pngColorType == 6 && !TileStore::quarantineStore(key))) {
        if (err) *err = QStringLiteral("invalid-quarantine");
        return false;
    }

    // ⑤ 仅供 QA 的确定性屏障钩子（默认空实现，零开销）。
    invokeTestHook();

    // 预算：行带 + 各级降采样带，按 buildReserveBytes 的两倍预留（安全侧）。
    const qint64 reserve = TileStore::buildReserveBytes(src) * 2;
    struct ReserveGuard
    {
        qint64 bytes = 0;
        ~ReserveGuard()
        {
            if (bytes > 0) {
                DecodeService::instance().ledger().releaseInFlight(bytes);
            }
        }
    } budgetGuard;
    if (reserve > 0) {
        if (!DecodeService::instance().ledger().reserveInFlight(reserve)) {
            if (err) *err = QStringLiteral("budget");
            return false;
        }
        budgetGuard.bytes = reserve;
    }

    // —— PNG：单遍（一次 inflate 同时出全览与全部瓦片）——
    if (info.format == TileRowPump::Format::Png) {
        // #90：原先是「首遍无 sink 出全览 + 实测 alpha，第二遍带 sink 建层」，
        // 同一张 PNG 完整 inflate 两遍。inflate 只能单核顺序走，第二遍纯属白烧。
        // 通道口径改按 PNG 头判定：tileEligible 只放行 colorType 0/2/6 且拒绝 tRNS，
        // 所以「有没有 alpha 通道」是头部事实，不需要花一遍解码去实测。
        // 全不透明的 RGBA 也按 4ch 落盘：deflate 对全 255 的 alpha 压缩率极高，
        // 几乎零膨胀，换来彻底砍掉第二遍。
        if (!testDecodeError.isEmpty()) {
            // 仅供 QA 注入解码失败的确定性钩子（默认空，生产零影响）。
            guard.removeOnExit();
            if (err) {
                *err = QStringLiteral("png-decode-failed: %1").arg(testDecodeError);
            }
            return false;
        }
        const int channels = (info.pngColorType == 6) ? 4 : 3;
        const int minDiskLevel = chooseMinDiskLevel(src, levels, channels, imageCap,
                                                    /*supportsOnDemand=*/false);
        // #96 补充条款 3：只有 PNG colorType 6（带 alpha 通道）才按块自适应 3ch/4ch。
        // 命中判据对 PNG 是动态的（requiredChannels==0），manifest 写成 3 也能正常命中；
        // JPEG/BMP/TIFF 的通道数静态已知，绝不能自适应（否则 manifestReadyForHit 永远不匹配）。
        const bool adaptAlpha = info.pngColorType == 6;
        Sink sink(key, src, levels, cancel, channels, minDiskLevel, adaptAlpha);
        // #96 轨道一：预算内整图直出。整图与瓦片共用同一遍 inflate，只是多写一张
        // 全分辨率位图；超预算就不传指针，行为与单遍流式完全一致。
        //
        // 额度生命周期：预留成功后额度由「令牌」持有，绝不在 build() 返回时就地归还
        // ——那一刻整图只被 onWholeImage 的 queued lambda 持有，账本上还没有任何一笔
        // 接管账，先还额度就会留下一段无账窗口。令牌随整图一起交给接管方，由接管方
        // 完成接管后显式 release()；任何提前 return / 回调未发生 / 回调被丢弃的出口
        // 都由令牌的删除器兜底释放，原子交换保证恰好一次。
        QImage whole;
        QImage *wholePtr = nullptr;
        std::shared_ptr<WholeImageReserve> wholeReserve;
        if (onWholeImage && wholeImageBudgetBytes > 0) {
            const qint64 est = qint64(src.width()) * qint64(src.height()) * 4;
            if (est > 0 && est <= wholeImageBudgetBytes) {
                // 令牌先于预留构造（bytes=0），预留成功后只做 adopt（无分配、不抛），
                // 预留失败时令牌持 0 额度、析构不释放。
                wholeReserve = makeWholeImageReserve(0);
                if (DecodeService::instance().ledger().reserveInFlight(est)) {
                    wholeReserve->adopt(est);
                    wholePtr = &whole;
                }
            }
        }
        // 行带深度 2：见 AsyncBandSink 的峰值说明（32000 宽 RGBA 约 4 带 ≈ 131 MB，
        // 与源图总像素无关）。
        AsyncBandSink asyncSink(&sink, 2);
        QString ovErr;
        // 进度：PNG 的 inflate 是整个冷开的绝对大头（16–18 s），先报到 95%，
        // 余下的切块落盘在 commitBuild 之后补 100%，避免进度条提前「满格」。
        const QImage overview = RegionProvider::readOverview(
            path, QSize(2048, 2048), &ovErr, &asyncSink, nullptr, wholePtr,
            [&progress](int pct) { progress.report(pct * 95 / 100); }, useIcc);
        if (overview.isNull()) {
            // 全览为空 = 这一遍没走完。停手原因必须按「写盘失败 → 取消 → 其他」的
            // 顺序判：写盘失败一旦被当成取消，上层会静默不回落、删掉缓存目录，
            // 并把 m_tilePreviewPath 永久锁在像素动作上（旋转/导出再也点不动）。
            asyncSink.abort();
            guard.removeOnExit();
            if (sink.failed()) {
                if (err) *err = sink.error();
                return false;
            }
            if (!asyncSink.workerError().isEmpty()) {
                if (err) *err = asyncSink.workerError();
                return false;
            }
            if (ovErr == QLatin1String("cancelled") || (cancel && cancel->load())) {
                if (err) *err = QStringLiteral("cancelled");
                return false;
            }
            if (err) *err = ovErr.isEmpty() ? QStringLiteral("overview-null") : ovErr;
            return false;   // 令牌随作用域析构释放：所有失败出口同样恰好一次
        }
        // inflate 一结束就回投首帧：不等后台把剩余行带切块落盘。
        // 轨道一命中时首帧直接是 1:1 整图；否则是 2048 全览。
        if (!(cancel && cancel->load())) {
            if (wholePtr && !whole.isNull()) {
                // 交接：令牌的所有权交给接管方（本地立刻 reset，避免 build() 返回时
                // 把它当成最后一个持有者而提前释放）。接管方未保留令牌时引用计数归零，
                // 删除器照样释放一次。
                onWholeImage(whole, wholeReserve);
                wholeReserve.reset();
            } else if (onOverview && !overview.isNull()) {
                onOverview(overview);
            }
        }
        asyncSink.drain();
        // commitBuild 会先查 sink->failed() 回报真实写盘错误，再校验每层行数；
        // 全览为空时降级为「行数不齐」，绝不会写出 complete=1 的残缺金字塔。
        if (!commitBuild(key, src, levels, &sink, overview, imageCap, err,
                         minDiskLevel)) {
            guard.removeOnExit();
            return false;
        }
        progress.report(100);
        return true;
    }

    // —— JPEG / BMP / 条带 TIFF：一遍流式建层（不读两遍文件，不产生整图分配）——
    std::unique_ptr<TileRowPump::RowPump> pumpOwner;
    if (info.format == TileRowPump::Format::Jpeg) {
        pumpOwner = std::make_unique<TileRowPump::JpegRowPump>(path);
    } else if (info.format == TileRowPump::Format::Tiff) {
        pumpOwner = std::make_unique<TileRowPump::TiffStripRowPump>(path);
    } else {
        pumpOwner = std::make_unique<TileRowPump::BmpRowPump>(path);
    }
    TileRowPump::RowPump *pump = pumpOwner.get();
    QString pumpOpenErr;
    if (!pump->open(&pumpOpenErr)) {
        guard.removeOnExit();
        if (err) *err = pumpOpenErr.isEmpty() ? QStringLiteral("pump-open-failed") : pumpOpenErr;
        return false;
    }
    // 通道口径：TIFF 4 通道（未预乘 RGBA）走 RGBA8888；其余静态 3 通道。
    // requiredChannels>0 时（JPEG/BMP/TIFF）必须与行源一致，否则回落。
    const int channels = pump->channels();
    if (pump->size() != src || (channels != 3 && channels != 4)
        || (requiredChannels > 0 && channels != requiredChannels)) {
        guard.removeOnExit();
        if (err) *err = QStringLiteral("pump-size-mismatch");
        return false;
    }

    const int width = src.width();
    const int height = src.height();
    const QColorSpace cs = pump->colorSpace();
    const bool convertBands = useIcc && cs.isValid() && cs != QColorSpace::SRgb;

    // 冷 miss 首帧（#89）：在正式全量遍之前先回投一张全图预览——条带 TIFF 只解有限
    // 条带，JPEG 用独立句柄按 1/8 尺度缩解，BMP 按有界行 seek 抽样。失败/取消一律
    // 跳过，继续原路径；ICC 由预览自身用同一 profile 转 sRGB，最终全量遍仍按每带
    // 转换。预览不落盘、不标 complete，也不改随后的全量遍。
    bool previewEmitted = false;
    if (onOverview && info.format != TileRowPump::Format::Png) {
        const int viewLong = (previewSize.isValid() && previewSize.width() > 0
                              && previewSize.height() > 0)
                                 ? qMax(previewSize.width(), previewSize.height())
                                 : 1024;
        const int maxDim = qBound(512, viewLong, 1280);
        constexpr int kPreviewMaxStrips = 320;
        // 缓存 52 MiB + 单条带解码 8 MiB + 预览图（<1 MiB）：预览阶段总增量压在
        // 64 MiB 以内；超限就少采样/不采样，绝不提前申请整条带或整图。
        constexpr qint64 kPreviewCacheCap = qint64(52) << 20;
        constexpr qint64 kPreviewStripCap = qint64(8) << 20;
        // 预留失败就放弃预览，绝不把原本能开的图变成 budget 失败。TIFF 要缓存条带给
        // 全量遍复用；JPEG 只占预览图 + 一个缩放行窗口；BMP 只占一行原始像素。
        const qint64 previewReserve = info.format == TileRowPump::Format::Tiff
                                          ? kPreviewCacheCap + kPreviewStripCap
                                          : (info.format == TileRowPump::Format::Jpeg
                                                 ? (qint64(16) << 20)
                                                 : (qint64(4) << 20));
        if (DecodeService::instance().ledger().reserveInFlight(previewReserve)) {
            budgetGuard.bytes += previewReserve;
            QImage preview;
            QString previewErr;
            bool previewOk = false;
            if (info.format == TileRowPump::Format::Tiff) {
                int previewStrips = 0;
                qint64 previewCache = 0;
                auto *tiffPump = static_cast<TileRowPump::TiffStripRowPump *>(pump);
                previewOk = tiffPump->buildSparsePreview(maxDim, kPreviewMaxStrips,
                                                        kPreviewCacheCap, cancel, &preview,
                                                        &previewStrips, &previewCache,
                                                        &previewErr);
                if (previewOk) {
                    preview.setText(QStringLiteral("soleview/previewStrips"),
                                    QString::number(previewStrips));
                    preview.setText(QStringLiteral("soleview/previewCacheMiB"),
                                    QString::number(double(previewCache) / (1024.0 * 1024.0),
                                                    'f', 1));
                }
            } else if (info.format == TileRowPump::Format::Jpeg) {
                // 缩解整图后盒式降采样：预览本身就够大，不必再受条带数限制。
                previewOk = static_cast<TileRowPump::JpegRowPump *>(pump)
                                ->buildEarlyFrame(maxDim, maxDim, cancel, &preview,
                                                  &previewErr);
            } else {
                previewOk = static_cast<TileRowPump::BmpRowPump *>(pump)
                                ->buildEarlyFrame(maxDim, kPreviewMaxStrips, cancel, &preview,
                                                  &previewErr);
            }
            if (previewOk && !preview.isNull() && !(cancel && cancel->load())) {
                onOverview(preview);
                previewEmitted = true;
            }
        }
    }
    // QA 定点回归用：早帧回投后把全量遍按住一段时间，给 GUI 侧留出确定窗口
    // 检查「预览只显示、不写源图」。正式运行不设该环境变量，零开销。
    if (previewEmitted) {
        const int holdMs = qEnvironmentVariableIntValue(
            "SOLEVIEW_TILE_TEST_HOLD_AFTER_PREVIEW_MS");
        if (holdMs > 0) {
            QThread::msleep(static_cast<unsigned long>(holdMs));
        }
    }

    const QSize target = overviewTarget(src, QSize(2048, 2048));
    QImage overview(target, channels == 4 ? QImage::Format_ARGB32 : QImage::Format_RGB32);
    const int outW = target.width();
    const int outH = target.height();
    int outRow = 0;

    // 巨图按需层：L0 与比 minDiskLevel 更细的层不落盘，只建 >= minDiskLevel 的层，
    // 其余层由 TileStoreSource 在需要时从源条带流式解码（磁盘/预算双重受控）。
    const int minDiskLevel = chooseMinDiskLevel(src, levels, channels, imageCap, tilePipeline);
    Sink sink(key, src, levels, cancel, channels, minDiskLevel);
    std::vector<uchar> band(size_t(width) * size_t(TileRowPump::kBandRows) * size_t(channels));
    int rowsRead = 0;
    bool cancelled = false;
    QString readErr;
    while (rowsRead < height) {
        if (cancel && cancel->load()) {
            cancelled = true;
            break;
        }
        const int n = pump->readRows(TileRowPump::kBandRows, band.data(), &readErr);
        if (n < 0) {
            guard.removeOnExit();
            if (err) *err = readErr.isEmpty() ? QStringLiteral("pump-read-failed") : readErr;
            return false;
        }
        if (n == 0) {
            break;   // EOF：由下面的行数校验决定是否回落
        }
        // 逐带 ICC→sRGB：与 DisplayFrame::convertToSrgb 同一个 Qt 调用，
        // 保证瓦片像素与普通显示路径一致。QImage 只是行带包装，转换后拷回。
        // 大带按行段并行：每段构造**独立** QImage（不共享原 buffer），转换后写回
        // 各自互不重叠的行段；小带仍走单线程，避免调度开销盖过转换本身。
        if (convertBands) {
            const QImage::Format fmt = channels == 4 ? QImage::Format_RGBA8888
                                                     : QImage::Format_RGB888;
            const int rowBytes = width * channels;
            const int workers = qBound(1, QThread::idealThreadCount() - 2, 6);
            if (workers > 1 && n >= 8 && qint64(width) * qint64(n) >= 2000000) {
                std::atomic<int> chunkFailed{0};
                const int slices = qMin(workers, n);
                QVector<int> ids(slices);
                for (int i = 0; i < slices; ++i) {
                    ids[i] = i;
                }
                QtConcurrent::blockingMap(ids, [&](int &k) {
                    if (chunkFailed.load(std::memory_order_relaxed) > 0) {
                        return;
                    }
                    const int y0 = n * k / slices;
                    const int y1 = n * (k + 1) / slices;
                    if (y1 <= y0) {
                        return;
                    }
                    QImage chunk(width, y1 - y0, fmt);
                    if (chunk.isNull()) {
                        chunkFailed.fetch_add(1, std::memory_order_relaxed);
                        return;
                    }
                    for (int y = y0; y < y1; ++y) {
                        std::memcpy(chunk.scanLine(y - y0),
                                    band.data() + size_t(y) * size_t(rowBytes),
                                    size_t(rowBytes));
                    }
                    chunk.setColorSpace(cs);
                    chunk.convertToColorSpace(QColorSpace::SRgb);
                    if (chunk.isNull()) {
                        chunkFailed.fetch_add(1, std::memory_order_relaxed);
                        return;
                    }
                    // Qt 保证转换后仍是 8bit 三/四通道；防御性兜底一次格式归一。
                    if (chunk.format() != fmt) {
                        chunk = chunk.convertToFormat(fmt);
                        if (chunk.isNull()) {
                            chunkFailed.fetch_add(1, std::memory_order_relaxed);
                            return;
                        }
                    }
                    for (int y = y0; y < y1; ++y) {
                        std::memcpy(band.data() + size_t(y) * size_t(rowBytes),
                                    chunk.constScanLine(y - y0), size_t(rowBytes));
                    }
                });
                if (chunkFailed.load(std::memory_order_relaxed) > 0) {
                    // 段内缓冲分配失败：此行带可能有半转换像素，宁可整次建层失败，
                    // 也绝不写出色彩错误的瓦片（行带里没有原像素可回滚）。
                    guard.removeOnExit();
                    if (err) *err = QStringLiteral("icc-convert-failed");
                    return false;
                }
            } else {
                // 小带单线程：与改造前逐字节一致。
                QImage view(band.data(), width, n, width * channels, fmt);
                view.setColorSpace(cs);
                QImage converted = view;
                converted.convertToColorSpace(QColorSpace::SRgb);
                if (converted.format() != fmt) {
                    converted = converted.convertToFormat(fmt);   // 格式归一，行距才等于 rowBytes
                }
                for (int y = 0; y < n; ++y) {
                    std::memcpy(band.data() + size_t(y) * size_t(rowBytes),
                                converted.constScanLine(y), size_t(rowBytes));
                }
            }
        }
        // 同一遍里抽样 overview（判据与 RegionProvider 的 PNG 路径一致）。
        if (!overview.isNull()) {
            for (int y = 0; y < n && outRow < outH; ++y) {
                const qint64 gy = qint64(rowsRead + y);
                if (gy != qint64(outRow) * qint64(height) / qint64(outH)) {
                    continue;
                }
                QRgb *line = reinterpret_cast<QRgb *>(overview.scanLine(outRow));
                const uchar *rowp = band.data() + size_t(y) * size_t(width) * size_t(channels);
                for (int x = 0; x < outW; ++x) {
                    const qint64 sx = qint64(x) * qint64(width) / qint64(outW);
                    const uchar *p = rowp + size_t(sx) * size_t(channels);
                    line[x] = channels == 4 ? qRgba(p[0], p[1], p[2], p[3])
                                            : qRgb(p[0], p[1], p[2]);
                }
                ++outRow;
            }
        }
        sink.onBandReady(0, n, band.data(), width);
        rowsRead += n;
        // #96 冷开进度：JPEG/BMP/条带 TIFF 的流式遍同样报到 95%，收尾补 100%。
        progress.report(int(qint64(rowsRead) * 95 / qMax(1, height)));
        if (sink.isCancelled()) {
            cancelled = true;
            break;
        }
    }
    if (cancelled) {
        guard.removeOnExit();
        if (err) *err = QStringLiteral("cancelled");
        return false;
    }
    if (rowsRead != height) {
        guard.removeOnExit();
        if (err) *err = QStringLiteral("incomplete-levels");
        return false;
    }
    if (!overview.isNull() && outRow == outH) {
        overview.setText(QStringLiteral("soleview/sourceWidth"), QString::number(width));
        overview.setText(QStringLiteral("soleview/sourceHeight"), QString::number(height));
        if (onOverview && !(cancel && cancel->load())) {
            onOverview(overview);
        }
    } else {
        // 采样判据被破坏/分配失败：按 A8 降级跳过 overview 落盘，仍可写 complete 瓦片。
        overview = QImage();
    }
    if (!commitBuild(key, src, levels, &sink, overview, imageCap, err,
                     minDiskLevel)) {
        guard.removeOnExit();
        return false;
    }
    progress.report(100);
    return true;
}

void setTestHook(std::function<void()> hook)
{
    QMutexLocker lock(&g_stateMutex);
    g_testHook = std::move(hook);
}

} // namespace TileBuilder
