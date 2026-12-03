#include "TileBuilder.h"

#include "DecodeService.h"
#include "MemoryBudgetLedger.h"
#include "RegionProvider.h"
#include "TileStore.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QVector>
#include <QtConcurrent>
#include <QMutex>

#include <vector>

namespace TileBuilder {
namespace {

constexpr int kTile = TileStore::kTileSize;   // 256

QImage bandToTile(const QRgb *band, int bandWidth, int rowsInBand, int tx, int ty,
                  int rowOffset, int levelW, int levelH)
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
    QImage img(w, hh, QImage::Format_RGB888);
    if (img.isNull()) {
        return QImage();
    }
    for (int y = 0; y < hh; ++y) {
        const QRgb *src = band + size_t(localStart + y) * size_t(bandWidth) + size_t(x0);
        uchar *dst = img.scanLine(y);
        for (int x = 0; x < w; ++x) {
            dst[x * 3 + 0] = uchar(qRed(src[x]));
            dst[x * 3 + 1] = uchar(qGreen(src[x]));
            dst[x * 3 + 2] = uchar(qBlue(src[x]));
        }
    }
    return img;
}

class Sink : public RegionProvider::TileSink
{
public:
    Sink(const TileStore::Key &key, const QSize &src, int levels,
         const std::atomic<bool> *cancel)
        : m_key(key), m_src(src), m_levels(levels), m_cancel(cancel)
    {
        m_sizes.resize(m_levels);
        m_bands.resize(m_levels);
        m_rows.resize(m_levels, 0);
        m_written.resize(m_levels, 0);
        m_cols.resize(m_levels, 0);
        for (int l = 0; l < m_levels; ++l) {
            m_sizes[l] = levelSize(src, l);
            m_cols[l] = (m_sizes[l].width() + kTile - 1) / kTile;
            if (l > 0) {
                // 降采样层自己攒满 256 行才写盘（与 L0 同块高，便于按行定位）
                m_bands[l].resize(size_t(m_sizes[l].width()) * size_t(kTile));
            }
        }
    }

    void onBandReady(int level, int bandRows, const uchar *argb, int width) override
    {
        if (level != 0 || bandRows <= 0 || m_failed) {
            return;
        }
        const QRgb *band = reinterpret_cast<const QRgb *>(argb);
        // L0：本带就是 256 行，按行偏移写一整排块。
        writeBand(0, band, width, bandRows, m_written[0]);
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
        for (int l = 1; l < m_levels && !m_failed; ++l) {
            if (m_rows[l] <= 0) {
                continue;
            }
            writeBand(l, m_bands[l].data(), m_sizes[l].width(), m_rows[l], m_written[l]);
            m_written[l] += m_rows[l];
            m_rows[l] = 0;
        }
    }

    bool failed() const { return m_failed; }
    QString error() const { return m_err; }
    int writtenRowsL0() const { return m_written.empty() ? 0 : m_written[0]; }

private:
    void fail(const QString &why)
    {
        if (!m_failed) {
            m_failed = true;
            m_err = why;
        }
    }

    void writeBand(int level, const QRgb *band, int bandWidth, int rowsInBand,
                   int rowOffset)
    {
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
                                           rowOffset, m_sizes[level].width(), levelH);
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
    void reduceFrom(const QRgb *band, int bandWidth, int rows)
    {
        for (int l = 1; l < m_levels; ++l) {
            const int lw = m_sizes[l].width();
            const int rowsOut = rows / (1 << l);
            if (rowsOut <= 0) {
                continue;
            }
            QRgb *dst = m_bands[l].data();
            for (int y = 0; y < rowsOut; ++y) {
                QRgb *line = dst + size_t(m_rows[l] + y) * size_t(lw);
                const int sy = y * (1 << l);
                for (int x = 0; x < lw; ++x) {
                    const int sx = x * (1 << l);
                    const QRgb p00 = band[size_t(sy) * size_t(bandWidth) + size_t(sx)];
                    const QRgb p01 = band[size_t(sy) * size_t(bandWidth)
                                          + size_t(qMin(sx + 1, bandWidth - 1))];
                    const QRgb p10 = band[size_t(qMin(sy + 1, rows - 1)) * size_t(bandWidth)
                                          + size_t(sx)];
                    const QRgb p11 = band[size_t(qMin(sy + 1, rows - 1)) * size_t(bandWidth)
                                          + size_t(qMin(sx + 1, bandWidth - 1))];
                    line[x] = qRgb((qRed(p00) + qRed(p01) + qRed(p10) + qRed(p11)) / 4,
                                   (qGreen(p00) + qGreen(p01) + qGreen(p10) + qGreen(p11)) / 4,
                                   (qBlue(p00) + qBlue(p01) + qBlue(p10) + qBlue(p11)) / 4);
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
    QVector<QSize> m_sizes;
    QVector<int> m_cols;
    std::vector<std::vector<QRgb>> m_bands;
    QVector<int> m_rows;      // 当前层已攒的未写行数
    QVector<int> m_written;   // 当前层已写出的行数
    bool m_failed = false;
    QString m_err;
};

} // namespace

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

bool build(const QString &path, const std::atomic<bool> *cancel, QString *err)
{
    if (err) {
        err->clear();
    }
    const auto facts = RegionProvider::probeFacts(path);
    if (!RegionProvider::tileEligible(facts)) {
        if (err) *err = QStringLiteral("not-eligible");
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

    const QSize src(facts.w, facts.h);
    const int levels = levelCountFor(src);

    // 命中：manifest 完整就跳过整个解码（A9 的前提）。
    {
        TileStore::Manifest m;
        if (TileStore::load(key, &m) && m.complete) {
            m.lastUsed = QDateTime::currentSecsSinceEpoch();
            TileStore::writeManifest(key, m);
            return true;
        }
    }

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
    } guard;
    if (reserve > 0) {
        if (!DecodeService::instance().ledger().reserveInFlight(reserve)) {
            if (err) *err = QStringLiteral("budget");
            return false;
        }
        guard.bytes = reserve;
    }

    Sink sink(key, src, levels, cancel);
    QString ovErr;
    const QImage overview = RegionProvider::readOverview(path, QSize(2048, 2048),
                                                         &ovErr, &sink);
    if (overview.isNull() && ovErr == QLatin1String("cancelled")) {
        TileStore::remove(key);   // 取消：不留半成品
        if (err) *err = QStringLiteral("cancelled");
        return false;
    }
    if (sink.failed()) {
        TileStore::remove(key);
        if (err) *err = sink.error();
        return false;
    }
    sink.finish();
    if (sink.failed()) {
        TileStore::remove(key);
        if (err) *err = sink.error();
        return false;
    }
    if (sink.writtenRowsL0() <= 0) {
        TileStore::remove(key);
        if (err) *err = QStringLiteral("no-rows");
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
    m.l0Complete = true;
    m.rowsDoneL0 = sink.writtenRowsL0();
    m.bytes = TileStore::dirBytes(key);
    m.builtAt = QDateTime::currentSecsSinceEpoch();
    m.lastUsed = m.builtAt;
    if (!TileStore::writeManifest(key, m, err)) {
        return false;
    }
    // 全览垫底帧：二次打开首屏直接读它（失败不影响瓦片可用性）。
    if (!overview.isNull()) {
        overview.save(TileStore::storeDir(key) + QStringLiteral("/overview.png"), "PNG");
    }
    return true;
}

} // namespace TileBuilder
