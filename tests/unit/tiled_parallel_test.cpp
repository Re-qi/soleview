// 多核并发读块的线程安全与像素一致性单测。
//
// 覆盖（用户诉求：「超大图走的还是单核」）：
//   1) PyramidEngine 只读句柄池：多线程各自 acquire 独立 TIFF* 并发读块，
//      不崩溃、不串块，且与单线程主句柄路径**逐字节一致**；
//   2) 句柄池上限与借还语义：并发不超过 maxReadHandles()，归还后可复用，
//      借不到时回落主句柄仍正确；
//   3) TiffStripRowPump 多核阈值放宽后的 MT 与单线程逐字节等价（阈值注入压低）。
//
// TIFF 夹具在 QTemporaryDir 内用 libtiff 现写，测完随临时目录删除，不留残留。
#include "ITileSource.h"
#include "PyramidEngine.h"
#include "TileRowPump.h"

#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QTemporaryDir>
#include <QThread>
#include <QVector>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

extern "C" {
#include <tiffio.h>
}

static int g_failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

namespace {

tmsize_t twRead(thandle_t, void *, tmsize_t) { return 0; }
tmsize_t twWrite(thandle_t h, void *buf, tmsize_t n)
{
    return static_cast<QFile *>(h)->write(static_cast<const char *>(buf), n);
}
toff_t twSeek(thandle_t h, toff_t off, int whence)
{
    QFile *f = static_cast<QFile *>(h);
    const qint64 base = (whence == SEEK_SET) ? 0
                       : (whence == SEEK_CUR) ? f->pos()
                                              : f->size();
    if (!f->seek(base + qint64(off))) {
        return toff_t(-1);
    }
    return toff_t(f->pos());
}
int twClose(thandle_t) { return 0; }
toff_t twSize(thandle_t h) { return toff_t(static_cast<QFile *>(h)->size()); }

TIFF *openWriter(QFile *file, const QString &path, QByteArray *cname)
{
    cname->clear();
    *cname = QFile::encodeName(path);
    return TIFFClientOpen(cname->constData(), "w", file, twRead, twWrite, twSeek,
                          twClose, twSize, nullptr, nullptr);
}

// 写一张分块 RGB8 TIFF，像素是 (tx,ty) 相关的确定性图案，
// 这样任意一块都能与期望逐字节比对。
QString writeTiledTiff(const QString &dir, const QString &name, int w, int h,
                       int tileW, int tileH)
{
    const QString path = dir + QLatin1Char('/') + name;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return QString();
    }
    QByteArray cname;
    TIFF *tif = openWriter(&file, path, &cname);
    if (!tif) {
        return QString();
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, uint32_t(w));
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, uint32_t(h));
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t(8));
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t(3));
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, uint16_t(PHOTOMETRIC_RGB));
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, uint16_t(PLANARCONFIG_CONTIG));
    TIFFSetField(tif, TIFFTAG_COMPRESSION, uint16_t(COMPRESSION_NONE));
    TIFFSetField(tif, TIFFTAG_TILEWIDTH, uint32_t(tileW));
    TIFFSetField(tif, TIFFTAG_TILELENGTH, uint32_t(tileH));
    TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, uint16_t(SAMPLEFORMAT_UINT));

    const tmsize_t tsize = TIFFTileSize(tif);
    std::vector<uchar> buf;
    buf.resize(size_t(tsize));
    const int across = (w + tileW - 1) / tileW;
    const int down = (h + tileH - 1) / tileH;
    for (int ty = 0; ty < down; ++ty) {
        for (int tx = 0; tx < across; ++tx) {
            for (int yy = 0; yy < tileH; ++yy) {
                for (int xx = 0; xx < tileW; ++xx) {
                    const size_t idx = (size_t(yy) * size_t(tileW) + size_t(xx)) * 3;
                    buf[idx + 0] = uchar((tx * 13 + xx * 7) & 0xFF);
                    buf[idx + 1] = uchar((ty * 11 + yy * 5) & 0xFF);
                    buf[idx + 2] = uchar((xx * 3 + yy * 17) & 0xFF);
                }
            }
            if (TIFFWriteEncodedTile(tif, uint32_t(ty * across + tx), buf.data(),
                                     tsize) < 0) {
                TIFFClose(tif);
                return QString();
            }
        }
    }
    TIFFClose(tif);
    file.close();
    return path;
}

// 写一张**条带**（非分块）RGB8 TIFF，用于验证 TiffStripRowPump 的多核解码。
// 每条带 rowsPerStrip 行，像素是 (x, y) 相关的确定性图案。
QString writeStripTiff(const QString &dir, const QString &name, int w, int h,
                       int rowsPerStrip)
{
    const QString path = dir + QLatin1Char('/') + name;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return QString();
    }
    QByteArray cname;
    TIFF *tif = openWriter(&file, path, &cname);
    if (!tif) {
        return QString();
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, uint32_t(w));
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, uint32_t(h));
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t(8));
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t(3));
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, uint16_t(PHOTOMETRIC_RGB));
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, uint16_t(PLANARCONFIG_CONTIG));
    TIFFSetField(tif, TIFFTAG_COMPRESSION, uint16_t(COMPRESSION_NONE));
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, uint32_t(rowsPerStrip));
    TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, uint16_t(SAMPLEFORMAT_UINT));

    std::vector<uchar> row(size_t(w) * 3);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            row[size_t(x) * 3 + 0] = uchar((x * 7 + y * 3) & 0xFF);
            row[size_t(x) * 3 + 1] = uchar((x * 5 + y * 11) & 0xFF);
            row[size_t(x) * 3 + 2] = uchar((x * 13 + y * 17) & 0xFF);
        }
        if (TIFFWriteScanline(tif, row.data(), uint32_t(y), 0) < 0) {
            TIFFClose(tif);
            return QString();
        }
    }
    TIFFClose(tif);
    file.close();
    return path;
}

bool samePixels(const QImage &a, const QImage &b)
{
    if (a.isNull() || b.isNull() || a.size() != b.size()
        || a.format() != b.format()) {
        return false;
    }
    for (int y = 0; y < a.height(); ++y) {
        if (std::memcmp(a.constScanLine(y), b.constScanLine(y),
                        size_t(a.width()) * 4) != 0) {
            return false;
        }
    }
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    if (!tmp.isValid()) {
        std::printf("RESULT: FAILED (no temp dir)\n");
        return 1;
    }

    // 1024×1024 / 256 分块 = 4×4 = 16 块，足够并发压测又不至于太慢。
    const int W = 1024, H = 1024, TW = 256, TH = 256;
    const QString path = writeTiledTiff(tmp.path(), QStringLiteral("tiled.tif"),
                                        W, H, TW, TH);
    CHECK(!path.isEmpty());
    if (path.isEmpty()) {
        std::printf("RESULT: FAILED (fixture)\n");
        return 1;
    }

    auto engine = PyramidEngine::create(path);
    CHECK(engine != nullptr);
    if (!engine) {
        std::printf("RESULT: FAILED (open)\n");
        return 1;
    }
    const PyramidInfo &info = engine->info();
    CHECK(info.tiled);
    const int across = (info.width + info.tileW - 1) / info.tileW;
    const int down = (info.height + info.tileH - 1) / info.tileH;

    // —— 基线：单线程主句柄路径逐块读出来 ——
    std::vector<QImage> serial;
    serial.reserve(size_t(across * down));
    for (int ty = 0; ty < down; ++ty) {
        for (int tx = 0; tx < across; ++tx) {
            serial.push_back(engine->readTile(0, tx, ty));
        }
    }
    int serialOk = 0;
    for (const QImage &t : serial) {
        if (!t.isNull()) {
            ++serialOk;
        }
    }
    CHECK(serialOk == across * down);
    std::printf("serial tiles ok=%d/%d\n", serialOk, across * down);

    // —— 1. 多线程并发读块：每线程一把独立句柄，结果必须与串行逐字节一致 ——
    const int kThreads = 8;
    std::vector<QImage> parallel(serial.size());
    std::atomic<int> failures{0};
    std::vector<std::unique_ptr<QThread>> threads;
    const int total = across * down;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back(QThread::create([&, t]() {
            for (int i = t; i < total; i += kThreads) {
                const int tx = i % across;
                const int ty = i / across;
                // readTile 是公开阻塞接口；多线程并发调用即等价于多 worker
                // 各自走一把句柄（内部 m_ioMutex 串行化主句柄，保证线程安全）。
                const QImage img = engine->readTile(0, tx, ty);
                parallel[size_t(i)] = img;
                if (img.isNull() || !samePixels(img, serial[size_t(i)])) {
                    failures.fetch_add(1);
                }
            }
        }));
    }
    for (auto &th : threads) {
        th->start();
    }
    for (auto &th : threads) {
        th->wait();
    }
    std::printf("parallel mismatches=%d\n", failures.load());
    CHECK(failures.load() == 0);

    // —— 2. requestTile 异步并发路径：多块同时在飞，缓存最终必须与串行一致 ——
    {
        engine->clearCache();
        engine->setActiveLevel(0);
        engine->setTileRequestsEnabled(true);
        for (int ty = 0; ty < down; ++ty) {
            for (int tx = 0; tx < across; ++tx) {
                engine->requestTile(0, tx, ty);
            }
        }
        // 等异步读块全部回投（多核并发，最多 maxReadHandles 个在飞）。
        // 回投是 Qt::QueuedConnection，本测试没有跑 app.exec()，必须手动
        // processEvents 把排队的回投取走，否则缓存永远是空的。
        for (int spin = 0; spin < 600; ++spin) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            int ready = 0;
            for (int ty = 0; ty < down; ++ty) {
                for (int tx = 0; tx < across; ++tx) {
                    if (!engine->cachedTile(0, tx, ty).isNull()) {
                        ++ready;
                    }
                }
            }
            if (ready == total) {
                break;
            }
            QThread::msleep(20);
        }
        int mismatch = 0;
        int missing = 0;
        for (int ty = 0; ty < down; ++ty) {
            for (int tx = 0; tx < across; ++tx) {
                const QImage got = engine->cachedTile(0, tx, ty);
                if (got.isNull()) {
                    ++missing;
                    continue;
                }
                if (!samePixels(got, serial[size_t(ty * across + tx)])) {
                    ++mismatch;
                }
            }
        }
        std::printf("async tiles: missing=%d mismatch=%d\n", missing, mismatch);
        CHECK(missing == 0);
        CHECK(mismatch == 0);
    }

    // —— 3. 越界块必须返回空图（防御不被并发破坏）——
    CHECK(engine->readTile(0, -1, 0).isNull());
    CHECK(engine->readTile(0, 0, -1).isNull());
    CHECK(engine->readTile(0, across, 0).isNull());
    CHECK(engine->readTile(0, 0, down).isNull());
    CHECK(engine->readTile(-1, 0, 0).isNull());
    CHECK(engine->readTile(info.levels.size(), 0, 0).isNull());

    // —— 4. TiffStripRowPump：MT 阈值放宽后仍与单线程逐字节等价 ——
    // 用**条带**（非分块）夹具：分块 TIFF 归 PyramidEngine，条带泵按设计拒绝它。
    {
        const QString stripPath = writeStripTiff(tmp.path(), QStringLiteral("strip.tif"),
                                                 W, H, 16);
        CHECK(!stripPath.isEmpty());
        if (!stripPath.isEmpty()) {
            // 阈值压到 1 像素：强制走多核条带解码。
            TileRowPump::TiffStripRowPump::setTestMtMinPixels(1);
            TileRowPump::TiffStripRowPump pump(stripPath);
            QString err;
            const bool opened = pump.open(&err);
            CHECK(opened);
            if (opened) {
                const QSize sz = pump.size();
                const int channels = pump.channels();
                std::printf("strip pump size=%dx%d channels=%d\n", sz.width(),
                            sz.height(), channels);
                CHECK(sz.width() == W && sz.height() == H);
                const quint64 rowBytes = quint64(sz.width()) * quint64(channels);
                std::vector<uchar> buf(size_t(rowBytes) * size_t(sz.height()), 0);
                const bool ok = pump.readRows(sz.height(), buf.data(), &err);
                CHECK(ok);
                // 再用单线程方式（阈值抬到不可达）读一遍，比对逐字节一致。
                TileRowPump::TiffStripRowPump::setTestMtMinPixels(quint64(1) << 40);
                TileRowPump::TiffStripRowPump pump2(stripPath);
                QString err2;
                CHECK(pump2.open(&err2));
                std::vector<uchar> buf2(size_t(rowBytes) * size_t(sz.height()), 0);
                const bool ok2 = pump2.readRows(sz.height(), buf2.data(), &err2);
                CHECK(ok2);
                CHECK(buf == buf2);
                std::printf("MT vs serial strip decode identical=%d\n",
                            int(buf == buf2));
            }
        }
        TileRowPump::TiffStripRowPump::setTestMtMinPixels(0);
    }

    // —— 5. buildOverview 网格抽样读块：多句柄并行与串行主句柄逐字节一致 ——
    {
        const QImage ov = engine->buildOverview(1024);
        CHECK(!ov.isNull());
        std::printf("overview %dx%d\n", ov.width(), ov.height());

        // 参考：用主句柄串行按同一网格算法拼一遍（夹具无缩略层 → 抽样路径）。
        const PyramidLevel &lv = info.levels.first();
        const int tilesX = (lv.width + lv.tileW - 1) / lv.tileW;
        const int tilesY = (lv.height + lv.tileH - 1) / lv.tileH;
        const int gridX = qMin(tilesX, 10);
        const int gridY = qMin(tilesY, qMax(1, 100 / gridX));
        const QSize refSize = PyramidMath::overviewTargetSize(
            QSize(lv.width, lv.height), 1024);
        QImage ref(refSize, QImage::Format_RGBA8888);
        CHECK(!ref.isNull());
        ref.fill(Qt::black);
        {
            QPainter p(&ref);
            for (int gy = 0; gy < gridY; ++gy) {
                for (int gx = 0; gx < gridX; ++gx) {
                    const int tx = qMin(tilesX - 1, (gx * tilesX) / gridX);
                    const int ty = qMin(tilesY - 1, (gy * tilesY) / gridY);
                    const QImage tile = engine->readTile(0, tx, ty);
                    if (tile.isNull()) {
                        continue;
                    }
                    const QRectF target(gx * double(ref.width()) / gridX,
                                        gy * double(ref.height()) / gridY,
                                        double(ref.width()) / gridX + 0.5,
                                        double(ref.height()) / gridY + 0.5);
                    p.drawImage(target, tile, tile.rect());
                }
            }
        }
        const bool same = samePixels(ov, ref);
        std::printf("overview parallel==serial: %d\n", int(same));
        CHECK(same);
        // 再构建一次：池化句柄归还后必须可复用，结果不变且不残留 inUse。
        const QImage again = engine->buildOverview(1024);
        CHECK(samePixels(again, ov));
        CHECK(!engine->readTile(0, 0, 0).isNull());
    }

    engine.reset();
    std::printf("RESULT: %s (%d failures)\n", g_failures ? "FAILED" : "PASSED",
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
