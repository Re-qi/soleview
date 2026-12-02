// #25 K2b：流式建层端到端（小图）——一行一行解出瓦片，不再整图驻留。
// 用 1200×900 的 RGB PNG 走完整链路：probeFacts → readOverview(sink) → TileStore。
// 断言：manifest 完整、层数正确、L0 首块像素与源色一致、二次调用直接命中。

#include "DecodeService.h"
#include "RegionProvider.h"
#include "TileBuilder.h"
#include "TileStore.h"

#include <QGuiApplication>
#include <QImage>
#include <QTemporaryDir>

#include <cstdio>

static int g_failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);

    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));

    // 源图：左半红、右半蓝，便于按块校验像素没有错位。
    const int W = 1200, H = 900;
    QImage src(W, H, QImage::Format_RGB888);
    src.fill(QColor(200, 30, 40));
    for (int y = 0; y < H; ++y) {
        uchar *line = src.scanLine(y);
        for (int x = W / 2; x < W; ++x) {
            line[x * 3 + 0] = 20;
            line[x * 3 + 1] = 60;
            line[x * 3 + 2] = 220;
        }
    }
    const QString path = tmp.path() + QStringLiteral("/src.png");
    CHECK(src.save(path));

    // 1. 层数：1200×900 最小边 900 → 900/2=450>350 再降 → 225≤350 停 → 3 层。
    CHECK(TileBuilder::levelCountFor(QSize(1200, 900)) == 3);
    CHECK(TileBuilder::levelCountFor(QSize(32000, 9038)) == 6);
    CHECK(TileBuilder::levelSize(QSize(1200, 900), 1) == QSize(600, 450));

    // 2. 建层。
    QString err;
    CHECK(TileBuilder::build(path, nullptr, &err));
    CHECK(err.isEmpty());

    const QFileInfo fi(path);
    TileStore::Key key;
    key.canonicalPath = fi.canonicalFilePath();
    key.sizeBytes = fi.size();
    key.mtimeSec = fi.lastModified().toSecsSinceEpoch();

    TileStore::Manifest m;
    CHECK(TileStore::load(key, &m));
    CHECK(m.complete);
    CHECK(m.l0Complete);
    CHECK(m.levels.size() == 3);
    CHECK(m.levels.at(0).cols == 5);   // ceil(1200/256)
    CHECK(m.levels.at(0).rows == 4);   // ceil(900/256)
    CHECK(m.rowsDoneL0 == 900);
    CHECK(m.bytes > 0);

    // 3. L0 首块左上角是红、第 315 列起是蓝（跨过半宽 600）。
    QString terr;
    const QImage t00 = TileStore::readTile(m, 0, 0, 0, &terr);
    CHECK(!t00.isNull());
    CHECK(t00.pixelColor(0, 0) == QColor(200, 30, 40));
    const QImage t02 = TileStore::readTile(m, 0, 2, 0, &terr);   // 覆盖 x=512..767
    CHECK(!t02.isNull());
    CHECK(t02.pixelColor(100, 0) == QColor(20, 60, 220));        // x=612 → 蓝

    // 4. 降采样层存在且尺寸正确（L1 = 600×450 → 3×2 块）。
    CHECK(m.levels.at(1).cols == 3);
    CHECK(m.levels.at(1).rows == 2);
    const QImage l1 = TileStore::readTile(m, 1, 0, 0, &terr);
    CHECK(!l1.isNull());

    // 5. 二次调用命中：不再解码（返回 true 且不新增目录字节）。
    const qint64 bytesBefore = TileStore::dirBytes(key);
    CHECK(TileBuilder::build(path, nullptr, &err));
    CHECK(TileStore::dirBytes(key) == bytesBefore);

    // 6. 不合格输入：非 PNG 直接拒绝。
    const QString junk = tmp.path() + QStringLiteral("/junk.png");
    QImage(10, 10, QImage::Format_RGB888).save(junk);
    // 10×10 仍是合法 PNG，应可建（最小 1 层）；用不存在的文件验证拒绝路径。
    CHECK(!TileBuilder::build(tmp.path() + QStringLiteral("/nope.png"), nullptr, &err));

    TileStore::setRootOverride(QString());

    // 探针模式（不进 ctest 常规路径）：SOLEVIEW_TILEBUILD_PROBE=<png> 时对真实大图
    // 跑一遍建层，打印耗时/层数/落盘字节/首块可读性，用于 K2b 实测。
    if (const QByteArray probe = qgetenv("SOLEVIEW_TILEBUILD_PROBE"); !probe.isEmpty()) {
        const QString root = qEnvironmentVariable("SOLEVIEW_TILE_ROOT",
                                                  tmp.path() + QStringLiteral("/real"));
        TileStore::setRootOverride(root);
        DecodeService::instance().ledger().configure(32LL << 30);
        const QString target = QString::fromLocal8Bit(probe);
        QElapsedTimer t;
        t.start();
        QString perr;
        const bool ok = TileBuilder::build(target, nullptr, &perr);
        const qint64 ms = t.elapsed();
        const QFileInfo tfi(target);
        TileStore::Key tk;
        tk.canonicalPath = tfi.canonicalFilePath();
        tk.sizeBytes = tfi.size();
        tk.mtimeSec = tfi.lastModified().toSecsSinceEpoch();
        TileStore::Manifest tm;
        const bool loaded = TileStore::load(tk, &tm);
        std::printf("probe ok=%d err=%s ms=%lld levels=%d bytes=%lld complete=%d\n",
                    ok ? 1 : 0, perr.toUtf8().constData(), (long long)ms,
                    loaded ? int(tm.levels.size()) : -1,
                    (long long)TileStore::dirBytes(tk),
                    loaded && tm.complete ? 1 : 0);
        if (loaded) {
            QString terr;
            const QImage t0 = TileStore::readTile(tm, 0, 0, 0, &terr);
            std::printf("probe tile0=%dx%d pixel=%s\n", t0.width(), t0.height(),
                        t0.isNull() ? "null"
                                    : qPrintable(t0.pixelColor(8, 8).name()));
        }
        TileStore::setRootOverride(QString());
    }

    if (g_failures == 0) {
        std::printf("tilebuild.pure: PASS\n");
        return 0;
    }
    std::printf("tilebuild.pure: FAIL (%d)\n", g_failures);
    return 1;
}
