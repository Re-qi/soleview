#include "TileStore.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QHash>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QMutex>
#include <QMutexLocker>
#include <QSaveFile>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QtConcurrent>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>

namespace TileStore {
namespace {

constexpr char kMagic[4] = {'S', 'V', 'T', '1'};
constexpr int kHeaderBytes = 4 + 2 * 5 + 1 * 2 + 4 + 4;   // 见 writeTile 顺序
// #91-c 行带包：16B 头（magic + level/ty/cols/reserved 四个 u16 + reserved u32）
// + cols×16B 索引 + 块 blob。
constexpr char kBandMagic[4] = {'S', 'V', 'P', '3'};
constexpr int kBandHeaderBytes = 16;
constexpr int kIndexEntryBytes = 16;   // offset(u64) + length(u32) + reserved(u32)

QString g_rootOverride;

// 活跃源保护：key = storeDir 绝对路径，值 = 仍存活的源数量。
QMutex g_protectMutex;
QHash<QString, int> g_protectedDirs;
QMutex g_pruneHookMutex;
std::function<void()> g_pruneHook;

QString normalizedDir(const QString &dir)
{
    // 跨线程/跨 API 的路径分隔符与盘符大小写可能不同，保护键必须同一口径。
    return QDir::cleanPath(dir).toCaseFolded();
}

bool isProtectedDir(const QString &dir)
{
    QMutexLocker lock(&g_protectMutex);
    return g_protectedDirs.value(normalizedDir(dir), 0) > 0;
}

// 与 TileBuilder 的 QLockFile 同源：锁被占用说明正在建层，清理必须跳过。
bool buildLockHeld(const QString &dir)
{
    const QString lockPath = locksDir() + QLatin1Char('/')
                           + QFileInfo(dir).fileName() + QStringLiteral(".lock");
    if (!QFile::exists(lockPath)) {
        return false;
    }
    QLockFile lock(lockPath);
    if (lock.tryLock(0)) {
        lock.unlock();
        return false;
    }
    return true;
}

// CRC-32（IEEE 802.3，与 zlib crc32 同口径）。逐位版每字节 8 次迭代，在 300 MP
// 金字塔的落盘/校验上要跑掉整秒级；这里用编译期生成的 256 项查表，每字节一次
// 查表，结果逐位等价。
struct Crc32Table
{
    quint32 v[256];
    constexpr Crc32Table() : v()
    {
        for (quint32 i = 0; i < 256; ++i) {
            quint32 c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
            }
            v[i] = c;
        }
    }
};

quint32 crc32Of(const uchar *data, int n)
{
    static constexpr Crc32Table table{};
    quint32 c = 0xFFFFFFFFu;
    for (int i = 0; i < n; ++i) {
        c = table.v[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    }
    return ~c;
}

QString sha1Prefix(const QString &text)
{
    const QByteArray h = QCryptographicHash::hash(text.toUtf8(), QCryptographicHash::Sha1);
    return QString::fromLatin1(h.toHex().left(16));
}

bool ensureDir(const QString &path, QString *err)
{
    if (QDir().mkpath(path)) {
        return true;
    }
    if (err) {
        *err = QStringLiteral("无法创建目录: %1").arg(path);
    }
    return false;
}

QJsonObject levelToJson(const LevelDesc &l)
{
    QJsonObject o;
    o.insert(QStringLiteral("w"), l.width);
    o.insert(QStringLiteral("h"), l.height);
    o.insert(QStringLiteral("cols"), l.cols);
    o.insert(QStringLiteral("rows"), l.rows);
    return o;
}

LevelDesc levelFromJson(const QJsonObject &o)
{
    LevelDesc l;
    l.width = o.value(QStringLiteral("w")).toInt();
    l.height = o.value(QStringLiteral("h")).toInt();
    l.cols = o.value(QStringLiteral("cols")).toInt();
    l.rows = o.value(QStringLiteral("rows")).toInt();
    return l;
}

qint64 dirBytesRecursive(const QString &path)
{
    qint64 sum = 0;
    QDirIterator it(path, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        sum += it.fileInfo().size();
    }
    return sum;
}

// A10② 墓碑：与 manifest.json 同目录，原子创建；存在即代表这一代已作废，
// 即使目录暂时删不掉也不会被跨进程重新命中。
QString invalidMarkerPath(const Key &key)
{
    return storeDir(key) + QStringLiteral("/.invalid");
}

// 目录整体改名是原子的：失败时原目录与墓碑都完好，不会出现「删了一半、墓碑也丢了」。
bool renameStoreAside(const Key &key, qint64 builtAt)
{
    const QString dir = storeDir(key);
    const QString stale = dir + QStringLiteral(".stale-%1-%2")
                                    .arg(builtAt)
                                    .arg(QDateTime::currentMSecsSinceEpoch());
    return QDir().rename(dir, stale);
}

qint64 invalidMarkerBuiltAt(const Key &key)
{
    QFile f(invalidMarkerPath(key));
    if (!f.open(QIODevice::ReadOnly)) {
        return 0;
    }
    return f.readAll().toLongLong();
}

qint64 manifestBuiltAtRaw(const Key &key)
{
    QFile f(storeDir(key) + QStringLiteral("/manifest.json"));
    if (!f.open(QIODevice::ReadOnly)) {
        return 0;
    }
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    return qint64(o.value(QStringLiteral("builtAt")).toDouble());
}

} // namespace

QString rootDir()
{
    if (!g_rootOverride.isEmpty()) {
        return g_rootOverride;
    }
    // 进程级隔离钩子：验收/回归用独立缓存根，默认不设时仍落 A6′ 唯一真源。
    // 只在进程启动时读一次环境变量，运行期不受影响。
    if (const QByteArray envRoot = qgetenv("SOLEVIEW_TILE_ROOT"); !envRoot.isEmpty()) {
        return QString::fromLocal8Bit(envRoot);
    }
    QString base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (base.isEmpty()) {
        base = QDir::tempPath() + QStringLiteral("/SoleView-cache");
    }
    return base + QStringLiteral("/tiles/v3");
}

void setRootOverride(const QString &dir)
{
    g_rootOverride = dir;
}

// 当前根是否来自 SOLEVIEW_TILE_ROOT 环境变量（而非默认真源或测试 override）。
// 启动清理只对默认真源生效：env 根常用于验收/回归，指向哪里都不该被清根连坐。
namespace {
bool rootFromEnvironment()
{
    return g_rootOverride.isEmpty() && !qgetenv("SOLEVIEW_TILE_ROOT").isEmpty();
}
} // namespace

QString locksDir()
{
    return rootDir() + QStringLiteral("/.locks");
}

QString storeDir(const Key &key)
{
    return rootDir() + QStringLiteral("/%1-%2-%3")
                           .arg(sha1Prefix(key.canonicalPath))
                           .arg(key.sizeBytes)
                           .arg(key.mtimeSec);
}

QString bandPath(const Key &key, int level, int ty)
{
    return storeDir(key)
         + QStringLiteral("/L%1/%2.svp")
               .arg(level)
               .arg(ty);
}

bool hasInvalidMarker(const Key &key)
{
    return key.valid() && QFile::exists(invalidMarkerPath(key));
}

bool manifestReadyForHit(const Manifest &m, int requiredChannels)
{
    if (!m.complete) {
        return false;
    }
    if (requiredChannels == 3 || requiredChannels == 4) {
        // 通道数静态已知（JPEG/BMP/条带 TIFF）：必须与 manifest 完全一致，
        // 否则 3ch 缓存会被装到透明图上（或反之）。
        return m.channels == requiredChannels;
    }
    // PNG 动态判定：首遍实测过 alpha 且通道数合法才算就绪；旧版本缓存没有
    // alphaChecked 字段，不能当成就绪命中，否则会把不透明旧块装到透明图上。
    return m.alphaChecked && (m.channels == 3 || m.channels == 4);
}

bool markInvalid(const Key &key, qint64 expectedBuiltAt, QString *err)
{
    if (!key.valid() || expectedBuiltAt <= 0
        || manifestBuiltAtRaw(key) != expectedBuiltAt) {
        if (err) {
            *err = QStringLiteral("缓存代次已变化");
        }
        return false;   // 已换成新一代：绝不误伤
    }
    QSaveFile f(invalidMarkerPath(key));
    if (!f.open(QIODevice::WriteOnly)
        || f.write(QByteArray::number(expectedBuiltAt)) < 0
        || !f.commit()) {
        if (err) {
            *err = QStringLiteral("无法写入失效标记: %1").arg(f.errorString());
        }
        return false;
    }
    return true;
}

bool clearInvalid(const Key &key)
{
    const QString path = invalidMarkerPath(key);
    return !QFile::exists(path) || QFile::remove(path);
}

bool quarantineInvalid(const Key &key)
{
    if (!hasInvalidMarker(key)) {
        return true;
    }
    const QString dir = storeDir(key);
    const QString stale = dir + QStringLiteral(".stale-rebuild-%1")
                                    .arg(QDateTime::currentMSecsSinceEpoch());
    return QDir().rename(dir, stale);   // 失败时保留墓碑，本次重建回落整图
}

bool quarantineStore(const Key &key)
{
    const QString dir = storeDir(key);
    if (!QDir(dir).exists()) {
        return true;
    }
    const QString stale = dir + QStringLiteral(".stale-build-%1")
                                    .arg(QDateTime::currentMSecsSinceEpoch());
    if (!QDir().rename(dir, stale)) {
        return false;
    }
    // 改名成功即尝试回收：刚改名的目录没有 manifest，prune 的 LRU 会拿目录 mtime
    // 兜底把它当成「最近使用」，容量压力下反而先挤掉正常缓存。删不掉就忽略，
    // 留给后续 prune / 清空；返回值仍是改名结果，失败语义不变。
    QDir(stale).removeRecursively();
    return true;
}

bool load(const Key &key, Manifest *out)
{
    if (!out || !key.valid() || hasInvalidMarker(key)) {
        return false;   // 墓碑优先于 manifest，带毒代次绝不命中
    }
    QFile f(storeDir(key) + QStringLiteral("/manifest.json"));
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) {
        return false;
    }
    const QJsonObject o = doc.object();
    // 存储格式代次：只有 version:3 的根（tiles/v3）才认。旧代目录虽然根已换，
    // 但如果被手工搬进来或 env 根混用，也绝不能按新包布局去读。
    if (o.value(QStringLiteral("version")).toInt(-1) != 3) {
        return false;
    }
    Manifest m;
    m.key = key;
    const QJsonObject src = o.value(QStringLiteral("source")).toObject();
    m.source = QSize(src.value(QStringLiteral("w")).toInt(),
                     src.value(QStringLiteral("h")).toInt());
    const QJsonArray levels = o.value(QStringLiteral("levels")).toArray();
    for (const QJsonValue &v : levels) {
        m.levels.append(levelFromJson(v.toObject()));
    }
    m.complete = o.value(QStringLiteral("complete")).toBool();
    m.l0Complete = o.value(QStringLiteral("l0Complete")).toBool();
    m.alphaChecked = o.value(QStringLiteral("alphaChecked")).toBool();
    // 缺 channels 一律按 3 兼容（旧字段/第三方工具写的 manifest 不会炸）。
    m.channels = o.value(QStringLiteral("channels")).toInt(3);
    if (m.channels != 3 && m.channels != 4) {
        m.channels = 3;
    }
    m.rowsDoneL0 = o.value(QStringLiteral("rowsDoneL0")).toInt();
    // 按需层边界：旧 v2 manifest 没有该字段 → 0（全层落盘，命中行为零变化）。
    m.minDiskLevel = qMax(0, o.value(QStringLiteral("minDiskLevel")).toInt(0));
    m.bytes = qint64(o.value(QStringLiteral("bytes")).toDouble());
    m.builtAt = qint64(o.value(QStringLiteral("builtAt")).toDouble());
    m.lastUsed = qint64(o.value(QStringLiteral("lastUsed")).toDouble());
    *out = m;
    return true;
}

bool writeManifest(const Key &key, const Manifest &m, QString *err)
{
    if (!key.valid()) {
        if (err) {
            *err = QStringLiteral("无效缓存键");
        }
        return false;
    }
    const QString dir = storeDir(key);
    if (!ensureDir(dir, err)) {
        return false;
    }
    QJsonObject src;
    src.insert(QStringLiteral("w"), m.source.width());
    src.insert(QStringLiteral("h"), m.source.height());
    QJsonArray levels;
    for (const LevelDesc &l : m.levels) {
        levels.append(levelToJson(l));
    }
    QJsonObject o;
    o.insert(QStringLiteral("version"), 3);
    o.insert(QStringLiteral("source"), src);
    o.insert(QStringLiteral("levels"), levels);
    o.insert(QStringLiteral("complete"), m.complete);
    o.insert(QStringLiteral("l0Complete"), m.l0Complete);
    o.insert(QStringLiteral("alphaChecked"), m.alphaChecked);
    o.insert(QStringLiteral("channels"), m.channels == 4 ? 4 : 3);
    o.insert(QStringLiteral("minDiskLevel"), qMax(0, m.minDiskLevel));
    o.insert(QStringLiteral("rowsDoneL0"), m.rowsDoneL0);
    o.insert(QStringLiteral("bytes"), double(m.bytes));
    o.insert(QStringLiteral("builtAt"), double(m.builtAt > 0 ? m.builtAt
                                                             : QDateTime::currentSecsSinceEpoch()));
    o.insert(QStringLiteral("lastUsed"), double(m.lastUsed > 0 ? m.lastUsed
                                                               : QDateTime::currentSecsSinceEpoch()));

    QSaveFile f(dir + QStringLiteral("/manifest.json"));
    if (!f.open(QIODevice::WriteOnly)) {
        if (err) {
            *err = QStringLiteral("无法写入 manifest: %1").arg(f.errorString());
        }
        return false;
    }
    f.write(QJsonDocument(o).toJson(QJsonDocument::Compact));
    if (!f.commit()) {
        if (err) {
            *err = QStringLiteral("提交 manifest 失败: %1").arg(f.errorString());
        }
        return false;
    }
    return true;
}

bool touch(const Key &key)
{
    Manifest m;
    if (!load(key, &m)) {
        return false;
    }
    m.lastUsed = QDateTime::currentSecsSinceEpoch();
    return writeManifest(key, m);
}

void protect(const Key &key)
{
    if (!key.valid()) {
        return;
    }
    QMutexLocker lock(&g_protectMutex);
    ++g_protectedDirs[normalizedDir(storeDir(key))];
}

void unprotect(const Key &key)
{
    if (!key.valid()) {
        return;
    }
    QMutexLocker lock(&g_protectMutex);
    const QString dir = normalizedDir(storeDir(key));
    auto it = g_protectedDirs.find(dir);
    if (it == g_protectedDirs.end()) {
        return;
    }
    if (--it.value() <= 0) {
        g_protectedDirs.erase(it);
    }
}

// 把一块归一化为 3ch/4ch、CRC、SVT1 头 + deflate。失败返回空（err 填原因）。
QByteArray encodeTileBlob(int level, int tx, int ty, const QImage &tile, QString *err)
{
    // 只有两种落盘口径：3ch RGB888（不透明图，3 B/px）与 4ch RGBA8888
    // （带 alpha 的图，4 B/px，内存序 R,G,B,A）。其它格式按有无 alpha 归一化。
    QImage src = tile;
    if (src.format() != QImage::Format_RGB888 && src.format() != QImage::Format_RGBA8888) {
        src = src.convertToFormat(src.hasAlphaChannel() ? QImage::Format_RGBA8888
                                                        : QImage::Format_RGB888);
    }
    if (src.isNull()) {
        if (err) {
            *err = QStringLiteral("像素格式转换失败");
        }
        return QByteArray();
    }
    const int channels = (src.format() == QImage::Format_RGBA8888) ? 4 : 3;
    // 头 + 通道紧凑装载：QImage 每行有 4 字节对齐填充，必须逐行拷。
    const int w = src.width();
    const int h = src.height();
    const int rowBytes = w * channels;
    QByteArray raw(rowBytes * h, Qt::Uninitialized);
    for (int y = 0; y < h; ++y) {
        std::memcpy(raw.data() + qsizetype(y) * rowBytes, src.constScanLine(y),
                    size_t(rowBytes));
    }
    // CRC 覆盖解压后的全部 rawBytes（3ch 或 4ch 全量，不只 RGB 三通道）。
    const quint32 crc = crc32Of(reinterpret_cast<const uchar *>(raw.constData()),
                                raw.size());

    QByteArray payload;
    {
        QDataStream ds(&payload, QIODevice::WriteOnly);
        ds.setByteOrder(QDataStream::BigEndian);
        ds.writeRawData(kMagic, 4);
        ds << quint16(level) << quint16(tx) << quint16(ty)
           << quint16(w) << quint16(h);
        ds << quint8(channels) << quint8(1);    // codec=deflate
        ds << quint32(raw.size()) << quint32(crc);
    }
    payload.append(qCompress(raw, 1));   // 1 级：4500 块时 3 级 deflate 是建层主耗时
    return payload;
}

// 读出行带包内全部块（按 tx 下标；缺失块为空）。包不存在返回 true + 空表；
// 包损坏返回 false + err，绝不把坏包当空包覆盖掉。
bool loadBandBlobs(const Key &key, int level, int ty, QVector<QByteArray> *blobs,
                   QString *err)
{
    QFile f(bandPath(key, level, ty));
    if (!f.open(QIODevice::ReadOnly)) {
        blobs->clear();
        return true;
    }
    const QByteArray all = f.readAll();
    if (all.size() < kBandHeaderBytes) {
        if (err) *err = QStringLiteral("瓦片包过短");
        return false;
    }
    QDataStream ds(all);
    ds.setByteOrder(QDataStream::BigEndian);
    char magic[4] = {0, 0, 0, 0};
    quint16 lv = 0, hty = 0, cols = 0, reserved = 0;
    quint32 reserved2 = 0;
    ds.readRawData(magic, 4);
    ds >> lv >> hty >> cols >> reserved >> reserved2;
    const qint64 dataStart = kBandHeaderBytes + qint64(cols) * kIndexEntryBytes;
    if (std::memcmp(magic, kBandMagic, 4) != 0 || lv != quint16(level)
        || hty != quint16(ty) || cols == 0 || qint64(all.size()) < dataStart) {
        if (err) *err = QStringLiteral("瓦片包头信息不符");
        return false;
    }
    blobs->clear();
    blobs->resize(cols);
    for (int tx = 0; tx < int(cols); ++tx) {
        quint64 off = 0;
        quint32 len = 0, r2 = 0;
        ds >> off >> len >> r2;
        if (len == 0) {
            continue;
        }
        if (off < quint64(dataStart) || off + quint64(len) > quint64(all.size())) {
            if (err) *err = QStringLiteral("瓦片包索引越界");
            return false;
        }
        (*blobs)[tx] = all.mid(qsizetype(off), qsizetype(len));
    }
    return true;
}

// 组包并整带原子落盘。blobs[tx] 为空 = 该块缺失（索引写 0）。
bool writeBandBlobs(const Key &key, int level, int ty, const QVector<QByteArray> &blobs,
                    QString *err)
{
    if (!key.valid() || level < 0 || level >= kMaxLevels || ty < 0 || blobs.isEmpty()) {
        if (err) *err = QStringLiteral("无效的瓦片参数");
        return false;
    }
    const int cols = blobs.size();
    const qint64 dataStart = kBandHeaderBytes + qint64(cols) * kIndexEntryBytes;
    QVector<quint64> offs(cols, 0);
    QVector<quint32> lens(cols, 0);
    qint64 offset = dataStart;
    for (int tx = 0; tx < cols; ++tx) {
        const QByteArray &b = blobs.at(tx);
        if (b.isEmpty()) {
            continue;
        }
        offs[tx] = quint64(offset);
        lens[tx] = quint32(b.size());
        offset += b.size();
    }
    QByteArray meta;
    {
        QDataStream ds(&meta, QIODevice::WriteOnly);
        ds.setByteOrder(QDataStream::BigEndian);
        ds.writeRawData(kBandMagic, 4);
        ds << quint16(level) << quint16(ty) << quint16(cols) << quint16(0) << quint32(0);
        for (int tx = 0; tx < cols; ++tx) {
            ds << offs.at(tx) << lens.at(tx) << quint32(0);
        }
    }
    QByteArray payload;
    payload.reserve(int(offset));
    payload.append(meta);
    for (const QByteArray &b : blobs) {
        if (!b.isEmpty()) {
            payload.append(b);
        }
    }
    const QString path = bandPath(key, level, ty);
    if (!ensureDir(QFileInfo(path).path(), err)) {
        return false;
    }
    // QSaveFile：同目录 tmp + 原子 rename，覆盖旧包安全（Windows 上裸 rename 覆盖会失败）。
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        if (err) *err = QStringLiteral("无法写入瓦片包: %1").arg(f.errorString());
        return false;
    }
    if (f.write(payload) != payload.size()) {
        if (err) *err = QStringLiteral("瓦片包写入不完整");
        return false;
    }
    if (!f.commit()) {
        if (err) *err = QStringLiteral("提交瓦片包失败: %1").arg(f.errorString());
        return false;
    }
    return true;
}

bool writeBand(const Key &key, int level, int ty, const QVector<QImage> &tiles,
               QString *err)
{
    if (!key.valid() || level < 0 || level >= kMaxLevels || ty < 0 || tiles.isEmpty()) {
        if (err) *err = QStringLiteral("无效的瓦片参数");
        return false;
    }
    // 编码（格式归一化 + 紧凑拷贝 + CRC + deflate）按块并行；落盘按带一次完成。
    QVector<int> order(tiles.size());
    for (int i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    QVector<QByteArray> blobs(tiles.size());
    std::atomic<int> failedCount{0};
    QMutex errMutex;
    QString firstErr;
    QtConcurrent::blockingMap(order, [&](int &tx) {
        if (tiles.at(tx).isNull()) {
            return;
        }
        QString encErr;
        blobs[tx] = encodeTileBlob(level, tx, ty, tiles.at(tx), &encErr);
        if (blobs.at(tx).isEmpty()) {
            QMutexLocker lock(&errMutex);
            if (firstErr.isEmpty()) {
                firstErr = encErr.isEmpty() ? QStringLiteral("瓦片编码失败") : encErr;
            }
            failedCount.fetch_add(1, std::memory_order_relaxed);
        }
    });
    if (failedCount.load() > 0) {
        if (err) *err = firstErr;
        return false;
    }
    return writeBandBlobs(key, level, ty, blobs, err);
}

bool writeTile(const Key &key, int level, int tx, int ty, const QImage &tile,
               QString *err)
{
    if (!key.valid() || tile.isNull() || level < 0 || level >= kMaxLevels
        || tx < 0 || ty < 0) {
        if (err) {
            *err = QStringLiteral("无效的瓦片参数");
        }
        return false;
    }
    QString encErr;
    const QByteArray blob = encodeTileBlob(level, tx, ty, tile, &encErr);
    if (blob.isEmpty()) {
        if (err) *err = encErr;
        return false;
    }
    // 单块写入会读改写所在行带包，仅测试/工具路径使用；生产走 writeBand。
    QVector<QByteArray> blobs;
    QString loadErr;
    if (!loadBandBlobs(key, level, ty, &blobs, &loadErr)) {
        if (err) *err = loadErr;
        return false;
    }
    if (blobs.size() <= tx) {
        blobs.resize(tx + 1);
    }
    blobs[tx] = blob;
    return writeBandBlobs(key, level, ty, blobs, err);
}

QImage readTile(const Manifest &m, int level, int tx, int ty, QString *err)
{
    if (!m.key.valid() || level < 0 || level >= kMaxLevels || tx < 0 || ty < 0) {
        if (err) {
            *err = QStringLiteral("无效的读取参数");
        }
        return QImage();
    }
    // manifest 已知层网格时先做越界判定，再去碰磁盘。
    int expectCols = -1;
    if (level < m.levels.size()) {
        const LevelDesc &d = m.levels.at(level);
        if (tx >= d.cols || ty >= d.rows || d.cols <= 0) {
            if (err) *err = QStringLiteral("瓦片不存在");
            return QImage();
        }
        expectCols = d.cols;
    }
    QFile f(bandPath(m.key, level, ty));
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) {
            *err = QStringLiteral("瓦片不存在");
        }
        return QImage();
    }
    const QByteArray head = f.read(kBandHeaderBytes);
    if (head.size() != kBandHeaderBytes) {
        if (err) {
            *err = QStringLiteral("瓦片包过短");
        }
        return QImage();
    }
    QDataStream hs(head);
    hs.setByteOrder(QDataStream::BigEndian);
    char bmagic[4] = {0, 0, 0, 0};
    quint16 lv = 0, hty = 0, cols = 0, reserved = 0;
    quint32 reserved2 = 0;
    hs.readRawData(bmagic, 4);
    hs >> lv >> hty >> cols >> reserved >> reserved2;
    if (std::memcmp(bmagic, kBandMagic, 4) != 0 || lv != quint16(level)
        || hty != quint16(ty) || cols == 0
        || (expectCols >= 0 && int(cols) != expectCols)) {
        if (err) {
            *err = QStringLiteral("瓦片包头信息不符");
        }
        return QImage();
    }
    if (tx >= int(cols)) {
        if (err) {
            *err = QStringLiteral("瓦片不存在");
        }
        return QImage();
    }
    const qint64 dataStart = kBandHeaderBytes + qint64(cols) * kIndexEntryBytes;
    if (!f.seek(kBandHeaderBytes + qint64(tx) * kIndexEntryBytes)) {
        if (err) {
            *err = QStringLiteral("瓦片包索引越界");
        }
        return QImage();
    }
    const QByteArray ent = f.read(kIndexEntryBytes);
    if (ent.size() != kIndexEntryBytes) {
        if (err) {
            *err = QStringLiteral("瓦片包索引越界");
        }
        return QImage();
    }
    QDataStream es(ent);
    es.setByteOrder(QDataStream::BigEndian);
    quint64 off = 0;
    quint32 len = 0, r2 = 0;
    es >> off >> len >> r2;
    if (len == 0) {
        if (err) {
            *err = QStringLiteral("瓦片不存在");
        }
        return QImage();
    }
    if (off < quint64(dataStart) || off + quint64(len) > quint64(f.size())
        || !f.seek(qint64(off))) {
        if (err) {
            *err = QStringLiteral("瓦片头信息不符");
        }
        return QImage();
    }
    const QByteArray blob = f.read(qsizetype(len));
    if (blob.size() <= kHeaderBytes) {
        if (err) {
            *err = QStringLiteral("瓦片文件过短");
        }
        return QImage();
    }
    QDataStream ds(blob);
    ds.setByteOrder(QDataStream::BigEndian);
    char magic[4] = {0, 0, 0, 0};
    if (ds.readRawData(magic, 4) != 4 || std::memcmp(magic, kMagic, 4) != 0) {
        if (err) {
            *err = QStringLiteral("瓦片 magic 不符");
        }
        return QImage();
    }
    quint16 hx = 0, hy = 0, w = 0, h = 0;
    quint8 channels = 0, codec = 0;
    quint32 rawBytes = 0, crc = 0;
    ds >> lv >> hx >> hy >> w >> h >> channels >> codec >> rawBytes >> crc;
    // 通道只认 3/4；rawBytes 必须与 w×h×channels 严格相等，否则按坏块处理。
    if (lv != quint16(level) || hx != quint16(tx) || hy != quint16(ty)
        || (channels != 3 && channels != 4) || codec != 1 || w == 0 || h == 0) {
        if (err) {
            *err = QStringLiteral("瓦片头信息不符");
        }
        return QImage();
    }
    const qint64 expectBytes = qint64(w) * qint64(h) * qint64(channels);
    if (qint64(rawBytes) != expectBytes) {
        if (err) {
            *err = QStringLiteral("瓦片头信息不符");
        }
        return QImage();
    }
    const QByteArray packed = blob.mid(kHeaderBytes);
    const QByteArray raw = qUncompress(packed);
    if (raw.size() != int(rawBytes)) {
        if (err) {
            *err = QStringLiteral("瓦片解压长度不符");
        }
        return QImage();
    }
    if (crc32Of(reinterpret_cast<const uchar *>(raw.constData()), raw.size()) != crc) {
        if (err) {
            *err = QStringLiteral("瓦片校验失败（内容被篡改）");
        }
        return QImage();
    }
    QImage img(int(w), int(h), channels == 4 ? QImage::Format_RGBA8888
                                             : QImage::Format_RGB888);
    if (img.isNull()) {
        if (err) {
            *err = QStringLiteral("像素缓冲分配失败");
        }
        return QImage();
    }
    const int rowBytes = int(w) * int(channels);
    for (int y = 0; y < int(h); ++y) {
        std::memcpy(img.scanLine(y), raw.constData() + qsizetype(y) * rowBytes,
                    size_t(rowBytes));
    }
    return img;
}

bool tileBlobRange(const Key &key, int level, int tx, int ty,
                   qint64 *offset, qint32 *length)
{
    if (!key.valid() || level < 0 || level >= kMaxLevels || tx < 0 || ty < 0) {
        return false;
    }
    QFile f(bandPath(key, level, ty));
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray head = f.read(kBandHeaderBytes);
    if (head.size() != kBandHeaderBytes) {
        return false;
    }
    QDataStream hs(head);
    hs.setByteOrder(QDataStream::BigEndian);
    char bmagic[4] = {0, 0, 0, 0};
    quint16 lv = 0, hty = 0, cols = 0, reserved = 0;
    quint32 reserved2 = 0;
    hs.readRawData(bmagic, 4);
    hs >> lv >> hty >> cols >> reserved >> reserved2;
    if (std::memcmp(bmagic, kBandMagic, 4) != 0 || lv != quint16(level)
        || hty != quint16(ty) || tx >= int(cols)) {
        return false;
    }
    if (!f.seek(kBandHeaderBytes + qint64(tx) * kIndexEntryBytes)) {
        return false;
    }
    const QByteArray ent = f.read(kIndexEntryBytes);
    if (ent.size() != kIndexEntryBytes) {
        return false;
    }
    QDataStream es(ent);
    es.setByteOrder(QDataStream::BigEndian);
    quint64 off = 0;
    quint32 len = 0, r2 = 0;
    es >> off >> len >> r2;
    if (len == 0) {
        return false;
    }
    if (offset) *offset = qint64(off);
    if (length) *length = qint32(len);
    return true;
}

qint64 dirBytes(const Key &key)
{
    return dirBytesRecursive(storeDir(key));
}

bool remove(const Key &key, QString *err)
{
    if (!key.valid()) {
        if (err) {
            *err = QStringLiteral("无效缓存键");
        }
        return false;
    }
    const QString dir = storeDir(key);
    if (QDir(dir).removeRecursively()) {
        return true;
    }
    if (err) {
        *err = QStringLiteral("删除缓存目录失败: %1").arg(dir);
    }
    return false;
}

bool invalidateGeneration(const Key &key, qint64 expectedBuiltAt, QString *err)
{
    // ① 先落持久墓碑：这是失效的提交点，跨进程立即可见，且不受删目录失败影响。
    //    代次不符直接跳过（已重建的新一代不受影响）。
    if (hasInvalidMarker(key)) {
        // 幂等重入：若磁盘已换成新一代，墓碑只是旧代遗留，绝不删除新缓存。
        if (manifestBuiltAtRaw(key) != invalidMarkerBuiltAt(key)) {
            return true;
        }
        if (isProtectedDir(storeDir(key))) {
            return true;
        }
        // 与 TileBuilder 同一把跨进程锁：拿不到说明正在建层，墓碑已生效，等下一轮。
        QDir().mkpath(locksDir());
        QLockFile buildLock(locksDir() + QLatin1Char('/')
                            + QFileInfo(storeDir(key)).fileName()
                            + QStringLiteral(".lock"));
        if (!buildLock.tryLock(0)) {
            return true;
        }
        renameStoreAside(key, invalidMarkerBuiltAt(key));   // 失败则墓碑仍在，等 prune
        buildLock.unlock();
        return true;
    }
    QString markerErr;
    if (!markInvalid(key, expectedBuiltAt, &markerErr)) {
        if (err) {
            *err = markerErr;
        }
        return false;
    }
    // ② 物理删除只是回收：锁占用/活跃源保护时保留墓碑，后续 prune 再删。
    //    墓碑已生效，所以此处失败不需要上层重试，更不会继续命中带毒 manifest。
    if (isProtectedDir(storeDir(key))) {
        return true;
    }
    QDir().mkpath(locksDir());
    QLockFile buildLock(locksDir() + QLatin1Char('/')
                        + QFileInfo(storeDir(key)).fileName()
                        + QStringLiteral(".lock"));
    if (!buildLock.tryLock(0)) {
        return true;   // 建层中：墓碑已提交，等锁释放后的下一轮
    }
    if (!renameStoreAside(key, expectedBuiltAt) && err) {
        *err = QStringLiteral("目录改名被占用，墓碑已生效，待 prune 回收");
    }
    buildLock.unlock();
    return true;
}

qint64 totalBytes()
{
    return dirBytesRecursive(rootDir());
}

qint64 effectiveCapBytes(qint64 availableBytes)
{
    constexpr qint64 kLowDiskBytes = qint64(10) << 30;
    constexpr qint64 kMinLowDiskCap = qint64(200) << 20;
    // 盘空间不可知时保持 2 GiB，不擅自收紧（隔离根/网络盘取不到 QStorageInfo 时）。
    if (availableBytes <= 0 || availableBytes >= kLowDiskBytes) {
        return kTileStoreCapBytes;
    }
    return qBound(kMinLowDiskCap, availableBytes / 20, kTileStoreCapBytes);
}

int wipeAll(int *failedDirs)
{
    if (failedDirs) {
        *failedDirs = 0;
    }
    const QDir root(rootDir());
    if (!root.exists()) {
        return 0;
    }
    int removed = 0;
    const QFileInfoList subs = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QFileInfo &fi : subs) {
        // 锁目录不是单图缓存；活跃源跳过，清缓存不打断当前画面。
        if (fi.fileName() == QLatin1String(".locks")
            || isProtectedDir(fi.absoluteFilePath())) {
            continue;
        }
        // 删除期间持同一把跨进程建层锁：避免「检查时空闲、删除时正在建」。
        QDir().mkpath(locksDir());
        QLockFile buildLock(locksDir() + QLatin1Char('/') + fi.fileName()
                            + QStringLiteral(".lock"));
        if (!buildLock.tryLock(0)) {
            continue;
        }
        if (QDir(fi.absoluteFilePath()).removeRecursively()) {
            ++removed;
        } else if (failedDirs) {
            ++*failedDirs;
        }
        buildLock.unlock();
    }
    return removed;
}

void setPruneTestHook(std::function<void()> hook)
{
    QMutexLocker lock(&g_pruneHookMutex);
    g_pruneHook = std::move(hook);
}

void pruneTo(qint64 capBytes)
{
    if (capBytes <= 0) {
        return;
    }
    const QDir root(rootDir());
    QStorageInfo storage(QFileInfo(root.absolutePath()).absolutePath());
    const qint64 cap = qMin(capBytes, effectiveCapBytes(
        storage.isValid() ? storage.bytesAvailable() : 0));
    struct Entry
    {
        QString dir;
        qint64 bytes = 0;
        qint64 lastUsed = 0;
        bool evictable = true;
    };
    QVector<Entry> entries;
    qint64 total = 0;
    const auto readLastUsed = [](const QString &dir, qint64 fallback) -> qint64 {
        QFile mf(dir + QStringLiteral("/manifest.json"));
        if (!mf.open(QIODevice::ReadOnly)) {
            return fallback;
        }
        const qint64 lu = qint64(QJsonDocument::fromJson(mf.readAll())
                                     .object().value(QStringLiteral("lastUsed")).toDouble());
        return lu > 0 ? lu : fallback;
    };
    const QFileInfoList subs = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QFileInfo &fi : subs) {
        // 锁目录不是单图缓存：既不参与字节统计，也不参与 LRU 淘汰。
        if (fi.fileName() == QLatin1String(".locks")) {
            continue;
        }
        Entry e;
        e.dir = fi.absoluteFilePath();
        e.bytes = dirBytesRecursive(e.dir);
        e.evictable = !isProtectedDir(e.dir) && !buildLockHeld(e.dir);
        total += e.bytes;
        e.lastUsed = readLastUsed(e.dir, fi.lastModified().toSecsSinceEpoch());
        entries.append(e);
    }
    if (total <= cap) {
        return;
    }
    std::sort(entries.begin(), entries.end(),
              [](const Entry &a, const Entry &b) { return a.lastUsed < b.lastUsed; });
    std::function<void()> hook;
    {
        QMutexLocker lock(&g_pruneHookMutex);
        hook = g_pruneHook;
    }
    if (hook) {
        hook();   // 测试注入：枚举后、删除前改变 lastUsed/锁状态
    }
    for (const Entry &e : entries) {
        if (total <= cap) {
            break;
        }
        if (!e.evictable) {
            continue;   // 活跃/在建目录只能等下一次，不误删
        }
        // 枚举快照 → 真实删除之间状态可能变：被 touch 成最近使用或重新被锁住的目录跳过。
        if (isProtectedDir(e.dir)) {
            continue;
        }
        QDir().mkpath(locksDir());
        QLockFile buildLock(locksDir() + QLatin1Char('/')
                            + QFileInfo(e.dir).fileName()
                            + QStringLiteral(".lock"));
        if (!buildLock.tryLock(0)) {
            continue;
        }
        const qint64 nowLastUsed = readLastUsed(e.dir, e.lastUsed);
        if (nowLastUsed > e.lastUsed) {
            buildLock.unlock();
            continue;
        }
        // 按删除瞬间的真实字节扣账，不用枚举时的旧值。
        const qint64 freed = dirBytesRecursive(e.dir);
        // 删除失败不扣账：账面必须始终反映真实占用，否则下一轮仍会漏清理。
        if (QDir(e.dir).removeRecursively()) {
            total -= freed;
        }
        buildLock.unlock();
    }
}

int sweepLegacyOverview()
{
    // SOLEVIEW_TILE_ROOT 指到自定义/测试目录时，根的上级可能是用户真实目录，
    // 启动清理绝不能顺着 env 根去删别人的 overview。setRootOverride 的测试根不受影响。
    if (rootFromEnvironment()) {
        return 0;
    }
    const QString tilesDir = QFileInfo(rootDir()).absolutePath();
    const QString baseDir = QFileInfo(tilesDir).absolutePath();
    const QString legacy = baseDir + QStringLiteral("/overview");
    if (QDir(legacy).exists() && QDir(legacy).removeRecursively()) {
        return 1;
    }
    return 0;
}

int sweepOldVersions()
{
    // 同上：env 根的兄弟目录不属于本应用，禁止在启动清理里误删。
    if (rootFromEnvironment()) {
        return 0;
    }
    const QDir root(rootDir());
    const QString parentPath = QFileInfo(root.absolutePath()).absolutePath();
    const QDir parent(parentPath);
    // 只保留当前根目录名（默认 v3）：升级首启回收 v2/v1/v0；回滚到旧版本时
    // 旧版同样只留自己的旧根，把 v3 整棵删掉，用户看到的是「缓存重建」。
    const QString keepName = QFileInfo(rootDir()).fileName();
    int removed = 0;
    const QFileInfoList subs = parent.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QFileInfo &fi : subs) {
        if (fi.fileName() == keepName) {
            continue;
        }
        if (QDir(fi.absoluteFilePath()).removeRecursively()) {
            ++removed;
        }
    }
    return removed;
}

QSize tileGridSize(const QSize &src, const QSize &tile)
{
    if (src.width() <= 0 || src.height() <= 0 || tile.width() <= 0 || tile.height() <= 0) {
        return QSize();
    }
    return QSize((src.width() + tile.width() - 1) / tile.width(),
                 (src.height() + tile.height() - 1) / tile.height());
}

qint64 buildReserveBytes(const QSize &src)
{
    if (src.width() <= 0 || src.height() <= 0) {
        return 0;
    }
    qint64 sum = 0;
    for (int level = 0; level < kMaxLevels; ++level) {
        const int lw = (src.width() + (1 << level) - 1) >> level;
        const int lh = (src.height() + (1 << level) - 1) >> level;
        const int bandRows = qMin(kTileSize >> level, lh);
        sum += qint64(lw) * bandRows * 4;   // 行带按 RGBA 备（源是 libpng 展开态）
    }
    sum += qint64(kTileSize) * kTileSize * 4;   // 单块装配缓冲
    return sum;
}

} // namespace TileStore
