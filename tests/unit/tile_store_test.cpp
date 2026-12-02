// #25 D1：TileStore 纯文件系统语义单测（不依赖解码器、不碰真实缓存目录）。
// 覆盖：块网格/预留估算两个纯函数、键隔离、manifest 往返、瓦片读写与 CRC 篡改、
// 目录字节统计、单图删除、全局 LRU 淘汰、旧版本目录清理。

#include "TileStore.h"

#include <QDir>
#include <QFile>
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

namespace {

constexpr qint64 kMiB = qint64(1) << 20;

TileStore::Key makeKey(const QString &path, qint64 size, qint64 mtime)
{
    TileStore::Key k;
    k.canonicalPath = path;
    k.sizeBytes = size;
    k.mtimeSec = mtime;
    return k;
}

QImage solid(int w, int h, int r, int g, int b)
{
    QImage img(w, h, QImage::Format_RGB888);
    img.fill(QColor(r, g, b));
    return img;
}

} // namespace

int main()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));

    // 1. 块网格：32000×9038 → 125×36；边界 257 → 2；非法尺寸 → 空。
    {
        const QSize g = TileStore::tileGridSize(QSize(32000, 9038));
        CHECK(g.width() == 125);
        CHECK(g.height() == 36);
        CHECK(TileStore::tileGridSize(QSize(256, 256)) == QSize(1, 1));
        CHECK(TileStore::tileGridSize(QSize(257, 1)) == QSize(2, 1));
        CHECK(TileStore::tileGridSize(QSize(0, 10)).isEmpty());
    }

    // 2. 预留估算：32000×9038 的行带级联 + 单块 ≈ 43.7 MB（口径 §1.2(b)）。
    {
        const qint64 bytes = TileStore::buildReserveBytes(QSize(32000, 9038));
        const double mb = bytes / 1e6;   // 口径文档用十进制 MB（43.7 MB）
        CHECK(mb > 42.0 && mb < 45.0);   // 设计值 43.7 MB
        CHECK(TileStore::buildReserveBytes(QSize()) == 0);
    }

    // 3. 键隔离：内容变（mtime/size 任一变化）→ 目录不同，天然不命中旧块。
    {
        const auto a = makeKey(QStringLiteral("D:/x/a.png"), 100, 10);
        const auto b = makeKey(QStringLiteral("D:/x/a.png"), 100, 11);
        const auto c = makeKey(QStringLiteral("D:/x/a.png"), 101, 10);
        CHECK(TileStore::storeDir(a) != TileStore::storeDir(b));
        CHECK(TileStore::storeDir(a) != TileStore::storeDir(c));
        CHECK(TileStore::storeDir(a) == TileStore::storeDir(a));
        CHECK(TileStore::tilePath(a, 0, 3, 7).endsWith(QStringLiteral("/L0/07/003.svt")));
    }

    // 4. manifest 往返（含 complete / rowsDoneL0 / levels）。
    {
        const auto key = makeKey(QStringLiteral("D:/x/m.png"), 200, 20);
        TileStore::Manifest m;
        m.key = key;
        m.source = QSize(1000, 800);
        m.levels.append({1000, 800, 4, 4});
        m.levels.append({500, 400, 2, 2});
        m.complete = true;
        m.l0Complete = true;
        m.rowsDoneL0 = 800;
        m.bytes = 1234;
        CHECK(TileStore::writeManifest(key, m));

        TileStore::Manifest back;
        CHECK(TileStore::load(key, &back));
        CHECK(back.source == QSize(1000, 800));
        CHECK(back.levels.size() == 2);
        CHECK(back.levels.at(0).cols == 4);
        CHECK(back.complete);
        CHECK(back.l0Complete);
        CHECK(back.rowsDoneL0 == 800);
        CHECK(back.bytes == 1234);
    }

    // 5. 瓦片读写 + CRC：正常往返一致；篡改一个字节后读取必须失败而不是出脏像素。
    {
        const auto key = makeKey(QStringLiteral("D:/x/t.png"), 300, 30);
        TileStore::Manifest m;
        m.key = key;
        m.source = QSize(600, 600);
        m.levels.append({600, 600, 3, 3});
        CHECK(TileStore::writeManifest(key, m));

        const QImage tile = solid(200, 150, 12, 34, 56);
        CHECK(TileStore::writeTile(key, 0, 1, 2, tile));

        QString err;
        const QImage back = TileStore::readTile(m, 0, 1, 2, &err);
        CHECK(!back.isNull());
        CHECK(back.size() == QSize(200, 150));
        CHECK(back.pixelColor(10, 10) == QColor(12, 34, 56));
        CHECK(err.isEmpty());

        // 篡改 payload 中部一个字节 → CRC 不符。
        const QString path = TileStore::tilePath(key, 0, 1, 2);
        QFile f(path);
        CHECK(f.open(QIODevice::ReadWrite));
        f.seek(f.size() - 4);
        char c = 0;
        f.getChar(&c);
        f.seek(f.size() - 4);
        f.putChar(char(c ^ 0x5A));
        f.close();

        QString tamperErr;
        const QImage bad = TileStore::readTile(m, 0, 1, 2, &tamperErr);
        CHECK(bad.isNull());
        CHECK(!tamperErr.isEmpty());
    }

    // 6. 目录字节统计 + 单图删除。
    {
        const auto key = makeKey(QStringLiteral("D:/x/s.png"), 400, 40);
        TileStore::Manifest m;
        m.key = key;
        m.source = QSize(300, 300);
        CHECK(TileStore::writeManifest(key, m));
        CHECK(TileStore::writeTile(key, 0, 0, 0, solid(300, 300, 1, 2, 3)));
        const qint64 before = TileStore::dirBytes(key);
        CHECK(before > 0);
        TileStore::remove(key);
        CHECK(TileStore::dirBytes(key) == 0);
    }

    // 7. 全局 LRU：三份缓存，按 lastUsed 淘汰最旧的直到回落到上限内。
    {
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v1"));
        const auto kOld = makeKey(QStringLiteral("D:/x/old.png"), 10, 1);
        const auto kMid = makeKey(QStringLiteral("D:/x/mid.png"), 10, 2);
        const auto kNew = makeKey(QStringLiteral("D:/x/new.png"), 10, 3);
        for (auto *pair : {&kOld, &kMid, &kNew}) {
            TileStore::Manifest m;
            m.key = *pair;
            m.source = QSize(400, 400);
            m.lastUsed = pair->mtimeSec * 1000;   // 明确排序
            CHECK(TileStore::writeManifest(*pair, m));
            CHECK(TileStore::writeTile(*pair, 0, 0, 0, solid(256, 256, 9, 9, 9)));
        }
        const qint64 each = TileStore::dirBytes(kNew);
        CHECK(each > 0);
        const qint64 total = TileStore::totalBytes();
        CHECK(total >= each * 3);

        // 上限只够两份多一点 → 应淘汰最旧的 old。
        TileStore::pruneTo(total - each / 2);
        CHECK(TileStore::dirBytes(kOld) == 0);
        CHECK(TileStore::dirBytes(kNew) > 0);
        CHECK(TileStore::totalBytes() < total);
    }

    // 8. 旧版本目录清理：tiles/v0 与 tiles/v2 必须被删，v1 保留。
    {
        const QString base = tmp.path() + QStringLiteral("/tiles");
        QDir().mkpath(base + QStringLiteral("/v0/L0"));
        QDir().mkpath(base + QStringLiteral("/v2/L0"));
        QDir().mkpath(base + QStringLiteral("/v1"));
        const int removed = TileStore::sweepOldVersions();
        CHECK(removed == 2);
        CHECK(!QDir(base + QStringLiteral("/v0")).exists());
        CHECK(!QDir(base + QStringLiteral("/v2")).exists());
        CHECK(QDir(base + QStringLiteral("/v1")).exists());
    }

    TileStore::setRootOverride(QString());

    if (g_failures == 0) {
        std::printf("tilestore.pure: PASS\n");
        return 0;
    }
    std::printf("tilestore.pure: FAIL (%d)\n", g_failures);
    return 1;
}
