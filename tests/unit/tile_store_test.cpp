// #25 D1：TileStore 纯文件系统语义单测（不依赖解码器、不碰真实缓存目录）。
// 覆盖：块网格/预留估算两个纯函数、键隔离、manifest 往返、瓦片读写与 CRC 篡改、
// 目录字节统计、单图删除、全局 LRU 淘汰、旧版本目录清理。

#include "TileStore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QTemporaryDir>

#include <cstdio>
#include <cstring>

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
    TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v3"));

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
        // A6′② / A11：总量上限集中一处，必须是 2 GiB（延迟 prune 用）。
        CHECK(TileStore::kTileStoreCapBytes == (qint64(2) << 30));
    }

    // 3. 键隔离：内容变（mtime/size 任一变化）→ 目录不同，天然不命中旧块。
    {
        const auto a = makeKey(QStringLiteral("D:/x/a.png"), 100, 10);
        const auto b = makeKey(QStringLiteral("D:/x/a.png"), 100, 11);
        const auto c = makeKey(QStringLiteral("D:/x/a.png"), 101, 10);
        CHECK(TileStore::storeDir(a) != TileStore::storeDir(b));
        CHECK(TileStore::storeDir(a) != TileStore::storeDir(c));
        CHECK(TileStore::storeDir(a) == TileStore::storeDir(a));
        // #91-c：行带打包后一个 .svp 装整带，路径 L{level}/{ty}.svp（ty 不补零）。
        CHECK(TileStore::bandPath(a, 0, 7).endsWith(QStringLiteral("/L0/7.svp")));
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
        CHECK(back.channels == 3);   // 未显式设置 channels → 默认 3（不膨胀）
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
        // #91-c：行带包整带写（cols 与 manifest 一致，只填 tx=1，其余块缺失）。
        QVector<QImage> rowBand(3);
        rowBand[1] = tile;
        CHECK(TileStore::writeBand(key, 0, 2, rowBand));

        QString err;
        const QImage back = TileStore::readTile(m, 0, 1, 2, &err);
        CHECK(!back.isNull());
        CHECK(back.size() == QSize(200, 150));
        CHECK(back.pixelColor(10, 10) == QColor(12, 34, 56));
        CHECK(err.isEmpty());

        // 篡改该块 blob 尾字节 → 解压/CRC 必失败（每块独立校验，坏一块不影响同带其他块）。
        qint64 blobOff = 0;
        qint32 blobLen = 0;
        CHECK(TileStore::tileBlobRange(key, 0, 1, 2, &blobOff, &blobLen));
        CHECK(blobLen > 24);
        QFile f(TileStore::bandPath(key, 0, 2));
        CHECK(f.open(QIODevice::ReadWrite));
        f.seek(blobOff + blobLen - 1);
        char c = 0;
        f.getChar(&c);
        f.seek(blobOff + blobLen - 1);
        f.putChar(char(c ^ 0x5A));
        f.close();

        QString tamperErr;
        const QImage bad = TileStore::readTile(m, 0, 1, 2, &tamperErr);
        CHECK(bad.isNull());
        CHECK(!tamperErr.isEmpty());
    }

    // 5b. M1：4 通道 RGBA8888 块 roundtrip 逐字节一致（含半透明/全透明），
    //     CRC 覆盖全部 4 通道；channels=5 与 rawBytes 不符必须判坏。
    {
        const auto key = makeKey(QStringLiteral("D:/x/rgba.png"), 350, 35);
        TileStore::Manifest m;
        m.key = key;
        m.source = QSize(320, 320);
        m.channels = 4;
        m.levels.append({320, 320, 2, 2});
        CHECK(TileStore::writeManifest(key, m));

        QImage tile(200, 150, QImage::Format_RGBA8888);
        for (int y = 0; y < 150; ++y) {
            uchar *line = tile.scanLine(y);
            for (int x = 0; x < 200; ++x) {
                line[x * 4 + 0] = uchar(x * 3 + y);
                line[x * 4 + 1] = uchar(y * 5);
                line[x * 4 + 2] = uchar(255 - x);
                // 覆盖三种 alpha：全透明、半透明、不透明
                line[x * 4 + 3] = (x % 3 == 0) ? 0 : (x % 3 == 1 ? 128 : 255);
            }
        }
        CHECK(TileStore::writeTile(key, 0, 1, 0, tile));

        QString err;
        const QImage back = TileStore::readTile(m, 0, 1, 0, &err);
        CHECK(!back.isNull());
        CHECK(err.isEmpty());
        CHECK(back.format() == QImage::Format_RGBA8888);
        CHECK(back.size() == QSize(200, 150));
        CHECK(back.pixelColor(0, 0).alpha() == 0);
        CHECK(back.pixelColor(1, 0).alpha() == 128);
        CHECK(back.pixelColor(2, 0).alpha() == 255);
        bool bytesEqual = true;
        for (int y = 0; y < 150 && bytesEqual; ++y) {
            if (std::memcmp(back.constScanLine(y), tile.constScanLine(y), size_t(200) * 4) != 0) {
                bytesEqual = false;
            }
        }
        CHECK(bytesEqual);

        // CRC 必须覆盖 alpha：同一行带内 RGB 完全相同、只改 alpha 的两块，存储的 crc 必须不同。
        QImage tile2 = tile;
        for (int y = 0; y < 150; ++y) {
            uchar *line = tile2.scanLine(y);
            for (int x = 0; x < 200; ++x) {
                line[x * 4 + 3] = uchar((x % 3 == 0) ? 255 : 0);   // alpha 全反过来
            }
        }
        CHECK(TileStore::writeTile(key, 0, 0, 0, tile2));
        // #91-c：crc 在块 blob 头偏移 20..23，先经包索引取 blob 起点，再 seek 读 24B。
        const auto storedCrc = [](const TileStore::Key &k, int level, int tx, int ty,
                                  quint32 *out) {
            qint64 off = 0;
            qint32 len = 0;
            if (!TileStore::tileBlobRange(k, level, tx, ty, &off, &len) || len < 24) {
                return false;
            }
            QFile f(TileStore::bandPath(k, level, ty));
            if (!f.open(QIODevice::ReadOnly) || !f.seek(off)) {
                return false;
            }
            const QByteArray head = f.read(24);
            if (head.size() != 24) {
                return false;
            }
            const uchar *b = reinterpret_cast<const uchar *>(head.constData());
            *out = (quint32(b[20]) << 24) | (quint32(b[21]) << 16)
                 | (quint32(b[22]) << 8) | quint32(b[23]);
            return true;
        };
        quint32 crc1 = 0;
        quint32 crc2 = 0;
        CHECK(storedCrc(key, 0, 1, 0, &crc1));
        CHECK(storedCrc(key, 0, 0, 0, &crc2));
        CHECK(crc1 != crc2);
        const QImage back2 = TileStore::readTile(m, 0, 0, 0, &err);
        CHECK(!back2.isNull());
        CHECK(back2.pixelColor(0, 0).alpha() == 255);
        CHECK(back2.pixelColor(1, 0).alpha() == 0);

        // channels=5：块头偏移 4 + 5×u16 = 14（包内 blob 起点 + 14）。
        {
            qint64 off = 0;
            qint32 len = 0;
            CHECK(TileStore::tileBlobRange(key, 0, 1, 0, &off, &len));
            QFile f(TileStore::bandPath(key, 0, 0));
            CHECK(f.open(QIODevice::ReadWrite));
            CHECK(f.seek(off + 14));
            CHECK(f.putChar(char(5)) == 1);
        }
        QString badChErr;
        CHECK(TileStore::readTile(m, 0, 1, 0, &badChErr).isNull());
        CHECK(!badChErr.isEmpty());
        CHECK(badChErr.contains(QStringLiteral("头信息不符")));
        // 坏块只影响自己：同带另一块仍可正常读出。
        CHECK(!TileStore::readTile(m, 0, 0, 0, nullptr).isNull());

        // rawBytes 不符（块头偏移 16 起的 u32，大端）：重新写回后再改。
        CHECK(TileStore::writeTile(key, 0, 1, 0, tile));
        {
            qint64 off = 0;
            qint32 len = 0;
            CHECK(TileStore::tileBlobRange(key, 0, 1, 0, &off, &len));
            QFile f(TileStore::bandPath(key, 0, 0));
            CHECK(f.open(QIODevice::ReadWrite));
            CHECK(f.seek(off + 16));
            const char wrong[4] = {0, 0, 0, 9};
            CHECK(f.write(wrong, 4) == 4);
        }
        QString badBytesErr;
        CHECK(TileStore::readTile(m, 0, 1, 0, &badBytesErr).isNull());
        CHECK(!badBytesErr.isEmpty());
        CHECK(badBytesErr.contains(QStringLiteral("头信息不符")));
    }

    // 5c. manifest version:3 + channels 序列化；version:1/2 一律拒绝（只认 3）。
    {
        const auto key = makeKey(QStringLiteral("D:/x/mv.png"), 360, 36);
        TileStore::Manifest m;
        m.key = key;
        m.source = QSize(300, 300);
        m.complete = true;
        m.channels = 4;
        CHECK(TileStore::writeManifest(key, m));

        const QString path = TileStore::storeDir(key) + QStringLiteral("/manifest.json");
        QFile f(path);
        CHECK(f.open(QIODevice::ReadOnly));
        QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
        f.close();
        CHECK(o.value(QStringLiteral("version")).toInt() == 3);
        CHECK(o.value(QStringLiteral("channels")).toInt() == 4);

        TileStore::Manifest back;
        CHECK(TileStore::load(key, &back));
        CHECK(back.channels == 4);

        // 旧 version:1 manifest 必须被 load() 拒绝（根已换，也不许按新块头误读）。
        o.insert(QStringLiteral("version"), 1);
        {
            QFile w(path);
            CHECK(w.open(QIODevice::WriteOnly | QIODevice::Truncate));
            w.write(QJsonDocument(o).toJson(QJsonDocument::Compact));
        }
        TileStore::Manifest old;
        CHECK(!TileStore::load(key, &old));

        // version:2（旧布局）整体拒绝：不再有「缺 channels 按 3 兼容」。
        o.insert(QStringLiteral("version"), 2);
        o.remove(QStringLiteral("channels"));
        {
            QFile w(path);
            CHECK(w.open(QIODevice::WriteOnly | QIODevice::Truncate));
            w.write(QJsonDocument(o).toJson(QJsonDocument::Compact));
        }
        TileStore::Manifest legacyV2;
        CHECK(!TileStore::load(key, &legacyV2));
    }

    // 5d. K2③：manifest.minDiskLevel 往返；version:2 的旧 manifest 整体拒绝。
    {
        const auto key = makeKey(QStringLiteral("D:/x/md.png"), 370, 37);
        TileStore::Manifest m;
        m.key = key;
        m.source = QSize(40000, 30131);
        m.channels = 3;
        m.complete = true;
        m.l0Complete = false;
        m.minDiskLevel = 2;
        CHECK(TileStore::writeManifest(key, m));

        const QString path = TileStore::storeDir(key) + QStringLiteral("/manifest.json");
        QFile f(path);
        CHECK(f.open(QIODevice::ReadOnly));
        QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
        f.close();
        CHECK(o.value(QStringLiteral("minDiskLevel")).toInt() == 2);
        CHECK(o.value(QStringLiteral("l0Complete")).toBool() == false);

        TileStore::Manifest back;
        CHECK(TileStore::load(key, &back));
        CHECK(back.minDiskLevel == 2);

        // 负数写不出手（writeManifest 夹到 >= 0）。
        m.minDiskLevel = -5;
        CHECK(TileStore::writeManifest(key, m));
        CHECK(TileStore::load(key, &back));
        CHECK(back.minDiskLevel == 0);

        // 旧 v2 manifest（没有 minDiskLevel 字段）不再兼容：version 不是 3 一律拒绝。
        o.remove(QStringLiteral("minDiskLevel"));
        o.insert(QStringLiteral("version"), 2);
        {
            QFile w(path);
            CHECK(w.open(QIODevice::WriteOnly | QIODevice::Truncate));
            w.write(QJsonDocument(o).toJson(QJsonDocument::Compact));
        }
        TileStore::Manifest legacy;
        CHECK(!TileStore::load(key, &legacy));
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
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v3"));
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

    // 8. 旧版本目录清理：当前根 v3 必须保留，v1 与 v2 必须被删。
    {
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/v3"));
        const QString base = tmp.path() + QStringLiteral("/tiles");
        QDir().mkpath(base + QStringLiteral("/v1/L0"));
        QDir().mkpath(base + QStringLiteral("/v2/L0"));
        QDir().mkpath(base + QStringLiteral("/v3/L0"));
        const int removed = TileStore::sweepOldVersions();
        CHECK(removed == 2);
        CHECK(!QDir(base + QStringLiteral("/v1")).exists());
        CHECK(!QDir(base + QStringLiteral("/v2")).exists());
        CHECK(QDir(base + QStringLiteral("/v3")).exists());
    }

    // 9. wipeAll：删掉全部 store 目录，rootDir 自身和 .locks 保留（A11）。
    {
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/wipeall"));
        const QString root = TileStore::rootDir();
        const auto w1 = makeKey(QStringLiteral("D:/x/wipe-a.png"), 700, 70);
        const auto w2 = makeKey(QStringLiteral("D:/x/wipe-b.png"), 701, 71);
        for (auto *pair : {&w1, &w2}) {
            TileStore::Manifest m;
            m.key = *pair;
            m.source = QSize(256, 256);
            CHECK(TileStore::writeManifest(*pair, m));
            CHECK(TileStore::writeTile(*pair, 0, 0, 0, solid(256, 256, 1, 2, 3)));
        }
        CHECK(QDir().mkpath(TileStore::locksDir()));   // 空锁目录，字节统计为 0
        CHECK(TileStore::totalBytes() > 0);

        const int removed = TileStore::wipeAll();
        CHECK(removed == 2);
        CHECK(TileStore::totalBytes() == 0);
        CHECK(QDir(root).exists());
        CHECK(QDir(TileStore::locksDir()).exists());
    }

    // K5：命中刷新 lastUsed、活跃源保护、低盘上限、遗留 overview 清理（全在隔离根）。
    {
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/lifecycle"));
        const auto active = makeKey(QStringLiteral("D:/x/active.png"), 800, 80);
        const auto victim = makeKey(QStringLiteral("D:/x/victim.png"), 801, 81);
        for (auto *pair : {&active, &victim}) {
            TileStore::Manifest m;
            m.key = *pair;
            m.source = QSize(300, 300);
            m.complete = true;
            m.builtAt = 1000;
            m.lastUsed = 100;
            CHECK(TileStore::writeManifest(*pair, m));
            CHECK(TileStore::writeTile(*pair, 0, 0, 0, solid(256, 256, 4, 5, 6)));
        }
        // touch 只改 lastUsed，不碰 builtAt / 像素。
        CHECK(TileStore::touch(victim));
        TileStore::Manifest touched;
        CHECK(TileStore::load(victim, &touched));
        CHECK(touched.lastUsed > 100);
        CHECK(touched.builtAt == 1000);
        CHECK(TileStore::dirBytes(victim) > 0);

        // 低盘口径：可用空间不可知 → 2 GiB；<10 GiB → max(200 MB, 5%)；≥10 GiB → 2 GiB。
        CHECK(TileStore::effectiveCapBytes(0) == TileStore::kTileStoreCapBytes);
        CHECK(TileStore::effectiveCapBytes(2LL << 30) == (200LL << 20));   // 5% 不足下限
        CHECK(TileStore::effectiveCapBytes(8LL << 30) == (8LL << 30) / 20);
        CHECK(TileStore::effectiveCapBytes(10LL << 30) == TileStore::kTileStoreCapBytes);

        // 活跃源保护：wipeAll / pruneTo 都不删它，但别的缓存照常回收。
        TileStore::protect(active);
        CHECK(TileStore::wipeAll() == 1);
        CHECK(TileStore::dirBytes(active) > 0);
        CHECK(TileStore::dirBytes(victim) == 0);
        TileStore::Manifest victimAgain;
        victimAgain.key = victim;
        victimAgain.source = QSize(300, 300);
        victimAgain.complete = true;
        victimAgain.lastUsed = 1;
        CHECK(TileStore::writeManifest(victim, victimAgain));
        CHECK(TileStore::writeTile(victim, 0, 0, 0, solid(256, 256, 7, 8, 9)));
        TileStore::pruneTo(1);   // 极小上限：只允许删非活跃目录
        CHECK(TileStore::dirBytes(active) > 0);
        CHECK(TileStore::dirBytes(victim) == 0);
        TileStore::unprotect(active);
        CHECK(TileStore::wipeAll() == 1);
        CHECK(TileStore::dirBytes(active) == 0);

        // #74 遗留 cache/overview 只在本隔离根内被删。
        const QString tilesDir = QFileInfo(TileStore::rootDir()).absolutePath();
        const QString base = QFileInfo(tilesDir).absolutePath();
        CHECK(QDir().mkpath(base + QStringLiteral("/overview/legacy")));
        CHECK(TileStore::sweepLegacyOverview() == 1);
        CHECK(!QDir(base + QStringLiteral("/overview")).exists());
    }

    // K5 修复：持久墓碑保证锁占用/IO 失败也不再命中带毒 manifest；prune 删除前复核状态。
    {
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/tombstone"));
        const auto key = makeKey(QStringLiteral("D:/x/tomb.png"), 900, 90);
        TileStore::Manifest m;
        m.key = key;
        m.source = QSize(300, 300);
        m.complete = true;
        m.builtAt = 123;
        CHECK(TileStore::writeManifest(key, m));
        CHECK(TileStore::writeTile(key, 0, 0, 0, solid(256, 256, 1, 2, 3)));
        CHECK(TileStore::load(key, &m));

        // protect（模拟另一源仍在读）：只打墓碑，不删目录；load 立即 miss。
        TileStore::protect(key);
        CHECK(TileStore::invalidateGeneration(key, 123));
        CHECK(TileStore::hasInvalidMarker(key));
        CHECK(TileStore::dirBytes(key) > 0);
        CHECK(!TileStore::load(key, &m));
        TileStore::unprotect(key);
        CHECK(TileStore::invalidateGeneration(key, 123));   // 幂等
        CHECK(TileStore::dirBytes(key) == 0);

        // 已重建的新代不得被旧 builtAt 误伤。
        m.builtAt = 200;
        CHECK(TileStore::writeManifest(key, m));
        CHECK(TileStore::writeTile(key, 0, 0, 0, solid(256, 256, 4, 5, 6)));
        CHECK(!TileStore::invalidateGeneration(key, 123));
        CHECK(TileStore::load(key, &m));

        // 删除失败（文件被占用）：墓碑仍持久化，下次打开必 miss；清理后 prune 回收。
        QFile hold(TileStore::bandPath(key, 0, 0));
        CHECK(hold.open(QIODevice::ReadOnly));
        CHECK(TileStore::invalidateGeneration(key, 200));
        CHECK(TileStore::hasInvalidMarker(key));
        CHECK(TileStore::dirBytes(key) > 0);
        CHECK(!TileStore::load(key, &m));
        hold.close();
        TileStore::pruneTo(1);
        CHECK(!QDir(TileStore::storeDir(key)).exists());

        // 重建撤掉墓碑后 complete=1 重新命中。
        m.builtAt = 300;
        CHECK(TileStore::writeManifest(key, m));
        CHECK(!TileStore::hasInvalidMarker(key));
        CHECK(TileStore::load(key, &m));
    }

    // K5 修复：建层锁占用时先落墓碑、目录留到锁释放；再次调用才回收。
    {
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/lockcase"));
        const auto key = makeKey(QStringLiteral("D:/x/lockcase.png"), 930, 94);
        TileStore::Manifest m;
        m.key = key;
        m.source = QSize(300, 300);
        m.complete = true;
        m.builtAt = 400;
        CHECK(TileStore::writeManifest(key, m));
        CHECK(TileStore::writeTile(key, 0, 0, 0, solid(256, 256, 2, 3, 4)));
        CHECK(QDir().mkpath(TileStore::locksDir()));
        const QString token = QFileInfo(TileStore::storeDir(key)).fileName();
        QLockFile lock(TileStore::locksDir() + QLatin1Char('/') + token
                       + QStringLiteral(".lock"));
        CHECK(lock.tryLock());
        CHECK(TileStore::invalidateGeneration(key, 400));
        CHECK(TileStore::hasInvalidMarker(key));
        CHECK(TileStore::dirBytes(key) > 0);   // 锁占用：只打墓碑，不删目录
        CHECK(!TileStore::load(key, &m));
        lock.unlock();
        CHECK(TileStore::invalidateGeneration(key, 400));
        CHECK(TileStore::dirBytes(key) == 0);
    }

    // K5 修复：枚举 → 删除之间被 touch 的目录不得再被当成最旧删除。
    {
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/prunerace"));
        const auto victim = makeKey(QStringLiteral("D:/x/race-old.png"), 910, 91);
        const auto other = makeKey(QStringLiteral("D:/x/race-new.png"), 911, 92);
        for (auto *pair : {&victim, &other}) {
            TileStore::Manifest m;
            m.key = *pair;
            m.source = QSize(300, 300);
            m.complete = true;
            m.lastUsed = (pair == &victim) ? 100 : 200;
            CHECK(TileStore::writeManifest(*pair, m));
            CHECK(TileStore::writeTile(*pair, 0, 0, 0, solid(256, 256, 7, 8, 9)));
        }
        struct HookReset
        {
            ~HookReset() { TileStore::setPruneTestHook({}); }
        } hookReset;
        TileStore::setPruneTestHook([&]() {
            TileStore::Manifest m;
            if (TileStore::load(victim, &m)) {
                m.lastUsed = 999999;   // 枚举后被命中刷新
                TileStore::writeManifest(victim, m);
            }
        });
        TileStore::pruneTo(1);
        CHECK(TileStore::dirBytes(victim) > 0);   // 已变「最近使用」，跳过
        CHECK(TileStore::dirBytes(other) == 0);
    }

    // K5 alpha：manifest 记录建层时是否已验 alpha；旧 manifest 缺字段必须读回 false。
    {
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/alphafield"));
        const auto key = makeKey(QStringLiteral("D:/x/alpha.png"), 950, 96);
        TileStore::Manifest m;
        m.key = key;
        m.source = QSize(300, 300);
        m.complete = true;
        m.builtAt = 500;
        m.alphaChecked = false;
        CHECK(TileStore::writeManifest(key, m));
        TileStore::Manifest r;
        CHECK(TileStore::load(key, &r));
        CHECK(!r.alphaChecked);
        m.alphaChecked = true;
        CHECK(TileStore::writeManifest(key, m));
        CHECK(TileStore::load(key, &r));
        CHECK(r.alphaChecked);
    }

    // P2-2 / M1：命中判据统一——requiredChannels=0（PNG 动态）要求 complete &&
    // alphaChecked && channels∈{3,4}；3/4 要求 complete && channels 精确匹配。
    {
        TileStore::Manifest ready;
        ready.complete = true;
        ready.alphaChecked = true;
        ready.channels = 3;
        CHECK(TileStore::manifestReadyForHit(ready, 0));
        CHECK(TileStore::manifestReadyForHit(ready, 3));
        CHECK(!TileStore::manifestReadyForHit(ready, 4));
        ready.alphaChecked = false;
        CHECK(!TileStore::manifestReadyForHit(ready, 0));   // 未验 alpha → 未就绪
        CHECK(TileStore::manifestReadyForHit(ready, 3));    // 静态 3ch 不看 alphaChecked
        ready.channels = 4;
        ready.alphaChecked = true;
        CHECK(TileStore::manifestReadyForHit(ready, 0));
        CHECK(TileStore::manifestReadyForHit(ready, 4));
        CHECK(!TileStore::manifestReadyForHit(ready, 3));
        ready.complete = false;
        CHECK(!TileStore::manifestReadyForHit(ready, 0));   // 未完成一律未就绪
        CHECK(!TileStore::manifestReadyForHit(ready, 4));
    }

    // P2-1：quarantineStore 改名成功后立即回收，不留 .stale-build-* 垃圾目录；
    // 目录本就不存在时仍是幂等成功。
    {
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/quarantine"));
        const auto key = makeKey(QStringLiteral("D:/x/quarantine.png"), 960, 97);
        TileStore::Manifest m;
        m.key = key;
        m.source = QSize(300, 300);
        m.complete = true;
        CHECK(TileStore::writeManifest(key, m));
        CHECK(TileStore::writeTile(key, 0, 0, 0, solid(256, 256, 5, 6, 7)));
        const QString store = TileStore::storeDir(key);
        CHECK(QDir(store).exists());
        CHECK(TileStore::quarantineStore(key));
        CHECK(!QDir(store).exists());
        const QString prefix = QFileInfo(store).fileName() + QStringLiteral(".stale-build-");
        bool residue = false;
        const QFileInfoList subs = QDir(TileStore::rootDir())
                                       .entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
        for (const QFileInfo &fi : subs) {
            if (fi.fileName().startsWith(prefix)) {
                residue = true;
            }
        }
        CHECK(!residue);
        CHECK(TileStore::quarantineStore(key));   // 已不存在：幂等 true
    }

    // K5 修复：prune 删除时持跨进程建层锁；锁占用只能跳过，释放后才回收。
    {
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/prunelock"));
        const auto key = makeKey(QStringLiteral("D:/x/prunelock.png"), 940, 95);
        TileStore::Manifest m;
        m.key = key;
        m.source = QSize(300, 300);
        m.complete = true;
        m.lastUsed = 1;
        CHECK(TileStore::writeManifest(key, m));
        CHECK(TileStore::writeTile(key, 0, 0, 0, solid(256, 256, 3, 4, 5)));
        CHECK(QDir().mkpath(TileStore::locksDir()));
        QLockFile lock(TileStore::locksDir() + QLatin1Char('/')
                       + QFileInfo(TileStore::storeDir(key)).fileName()
                       + QStringLiteral(".lock"));
        CHECK(lock.tryLock());
        TileStore::pruneTo(1);
        CHECK(TileStore::dirBytes(key) > 0);
        lock.unlock();
        TileStore::pruneTo(1);
        CHECK(TileStore::dirBytes(key) == 0);
    }

    // P1-5：remove() 返回真实删除结果，失败时带原因。
    {
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/p1-remove"));

        // 正常目录：true，目录消失。
        const auto okKey = makeKey(QStringLiteral("D:/x/rem-ok.png"), 500, 50);
        TileStore::Manifest okManifest;
        okManifest.key = okKey;
        okManifest.source = QSize(300, 300);
        CHECK(TileStore::writeManifest(okKey, okManifest));
        CHECK(TileStore::writeTile(okKey, 0, 0, 0, solid(256, 256, 7, 8, 9)));
        QString okErr;
        CHECK(TileStore::remove(okKey, &okErr));
        CHECK(okErr.isEmpty());
        CHECK(!QDir(TileStore::storeDir(okKey)).exists());

        // 文件被未关闭的 QFile 句柄占用（Windows 上 DeleteFile 失败）→ false + err。
        const auto heldKey = makeKey(QStringLiteral("D:/x/rem-held.png"), 501, 51);
        TileStore::Manifest heldManifest;
        heldManifest.key = heldKey;
        heldManifest.source = QSize(300, 300);
        CHECK(TileStore::writeManifest(heldKey, heldManifest));
        CHECK(TileStore::writeTile(heldKey, 0, 0, 0, solid(256, 256, 10, 11, 12)));
        QFile hold(TileStore::bandPath(heldKey, 0, 0));
        const bool opened = hold.open(QIODevice::ReadOnly);
        CHECK(opened);
        QString heldErr;
        const bool removed = TileStore::remove(heldKey, &heldErr);
        CHECK(!removed);
        CHECK(!heldErr.isEmpty());
        CHECK(QDir(TileStore::storeDir(heldKey)).exists());
        hold.close();
        QDir(TileStore::storeDir(heldKey)).removeRecursively();   // 清理，保持用例独立
    }

    // P1-6：pruneTo 跳过 .locks，锁文件在极小 cap 下依然存活。
    {
        TileStore::setRootOverride(tmp.path() + QStringLiteral("/tiles/p1-prune"));
        const QString root = TileStore::rootDir();
        CHECK(TileStore::locksDir() == root + QStringLiteral("/.locks"));
        CHECK(QDir().mkpath(TileStore::locksDir()));
        const QString sentinel = TileStore::locksDir() + QStringLiteral("/sentinel.lock");
        QFile lockFile(sentinel);
        CHECK(lockFile.open(QIODevice::WriteOnly));
        lockFile.write("lock-marker");
        lockFile.close();
        CHECK(QFile::exists(sentinel));

        const auto victim = makeKey(QStringLiteral("D:/x/lru-victim.png"), 600, 60);
        TileStore::Manifest victimManifest;
        victimManifest.key = victim;
        victimManifest.source = QSize(256, 256);
        victimManifest.lastUsed = 1;   // 最旧，必被淘汰
        CHECK(TileStore::writeManifest(victim, victimManifest));
        CHECK(TileStore::writeTile(victim, 0, 0, 0, solid(256, 256, 3, 4, 5)));
        const QString victimDir = TileStore::storeDir(victim);
        CHECK(QDir(victimDir).exists());
        CHECK(TileStore::dirBytes(victim) > 0);

        TileStore::pruneTo(1);   // 极小上限，强制进入 LRU 删除
        CHECK(QFile::exists(sentinel));
        CHECK(QDir(TileStore::locksDir()).exists());
        CHECK(!QDir(victimDir).exists());
        CHECK(TileStore::dirBytes(victim) == 0);
    }

    // P2-5：SOLEVIEW_TILE_ROOT 指向自定义/测试根时，启动清理不得误删 env 根的
    // 上级 overview 或兄弟目录；setRootOverride 的测试根仍照常清理（用例 8/生命周期）。
    {
        TileStore::setRootOverride(QString());
        QTemporaryDir envDir;
        CHECK(envDir.isValid());
        const QString envRoot = envDir.path() + QStringLiteral("/tiles/v3");
        CHECK(QDir().mkpath(envRoot));
        const QString legacy = envDir.path() + QStringLiteral("/overview");
        const QString sibling = envDir.path() + QStringLiteral("/v2");
        const QString tilesSibling = envDir.path() + QStringLiteral("/tiles/v1");
        CHECK(QDir().mkpath(legacy + QStringLiteral("/legacy")));
        CHECK(QDir().mkpath(sibling));
        CHECK(QDir().mkpath(tilesSibling));

        qputenv("SOLEVIEW_TILE_ROOT", envRoot.toLocal8Bit());
        CHECK(TileStore::rootDir() == envRoot);
        CHECK(TileStore::sweepLegacyOverview() == 0);   // env 根：跳过
        CHECK(TileStore::sweepOldVersions() == 0);      // env 根：跳过
        CHECK(QDir(legacy).exists());
        CHECK(QDir(sibling).exists());
        CHECK(QDir(tilesSibling).exists());
        qunsetenv("SOLEVIEW_TILE_ROOT");

        // env 根撤掉后 override 仍为空，rootDir 回到默认真源（此处只验证不等于 env 根，
        // 绝不触发真正的启动 sweep）。
        CHECK(TileStore::rootDir() != envRoot);
    }

    TileStore::setRootOverride(QString());

    if (g_failures == 0) {
        std::printf("tilestore.pure: PASS\n");
        return 0;
    }
    std::printf("tilestore.pure: FAIL (%d)\n", g_failures);
    return 1;
}
