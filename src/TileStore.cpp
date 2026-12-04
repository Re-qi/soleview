#include "TileStore.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>
#include <cstring>

namespace TileStore {
namespace {

constexpr char kMagic[4] = {'S', 'V', 'T', '1'};
constexpr int kHeaderBytes = 4 + 2 * 5 + 1 * 2 + 4 + 4;   // 见 writeTile 顺序

QString g_rootOverride;

quint32 crc32Of(const uchar *data, int n)
{
    quint32 c = 0xFFFFFFFFu;
    for (int i = 0; i < n; ++i) {
        c ^= data[i];
        for (int k = 0; k < 8; ++k) {
            c = (c >> 1) ^ (0xEDB88320u & quint32(0) - (c & 1u));
        }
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

} // namespace

QString rootDir()
{
    if (!g_rootOverride.isEmpty()) {
        return g_rootOverride;
    }
    QString base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (base.isEmpty()) {
        base = QDir::tempPath() + QStringLiteral("/SoleView-cache");
    }
    return base + QStringLiteral("/tiles/v1");
}

void setRootOverride(const QString &dir)
{
    g_rootOverride = dir;
}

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

QString tilePath(const Key &key, int level, int tx, int ty)
{
    return storeDir(key)
         + QStringLiteral("/L%1/%2/%3.svt")
               .arg(level)
               .arg(ty, 2, 10, QLatin1Char('0'))
               .arg(tx, 3, 10, QLatin1Char('0'));
}

bool load(const Key &key, Manifest *out)
{
    if (!out || !key.valid()) {
        return false;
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
    m.rowsDoneL0 = o.value(QStringLiteral("rowsDoneL0")).toInt();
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
    o.insert(QStringLiteral("version"), 1);
    o.insert(QStringLiteral("source"), src);
    o.insert(QStringLiteral("levels"), levels);
    o.insert(QStringLiteral("complete"), m.complete);
    o.insert(QStringLiteral("l0Complete"), m.l0Complete);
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

bool writeTile(const Key &key, int level, int tx, int ty, const QImage &rgb,
               QString *err)
{
    if (!key.valid() || rgb.isNull() || level < 0 || level >= kMaxLevels) {
        if (err) {
            *err = QStringLiteral("无效的瓦片参数");
        }
        return false;
    }
    const QImage src = (rgb.format() == QImage::Format_RGB888)
                           ? rgb
                           : rgb.convertToFormat(QImage::Format_RGB888);
    if (src.isNull()) {
        if (err) {
            *err = QStringLiteral("像素格式转换失败");
        }
        return false;
    }
    // 头 + 3 字节/像素紧凑装载：QImage 每行有 4 字节对齐填充，必须逐行拷。
    const int w = src.width();
    const int h = src.height();
    const int rowBytes = w * 3;
    QByteArray raw(rowBytes * h, Qt::Uninitialized);
    for (int y = 0; y < h; ++y) {
        std::memcpy(raw.data() + qsizetype(y) * rowBytes, src.constScanLine(y),
                    size_t(rowBytes));
    }
    const quint32 crc = crc32Of(reinterpret_cast<const uchar *>(raw.constData()),
                                raw.size());

    QByteArray payload;
    {
        QDataStream ds(&payload, QIODevice::WriteOnly);
        ds.setByteOrder(QDataStream::BigEndian);
        ds.writeRawData(kMagic, 4);
        ds << quint16(level) << quint16(tx) << quint16(ty)
           << quint16(w) << quint16(h);
        ds << quint8(3) << quint8(1);           // channels=RGB, codec=deflate
        ds << quint32(raw.size()) << quint32(crc);
    }
    payload.append(qCompress(raw, 1));   // 1 级：4500 块时 3 级 deflate 是建层主耗时

    const QString path = tilePath(key, level, tx, ty);
    if (!ensureDir(QFileInfo(path).path(), err)) {
        return false;
    }
    // 瓦片不走 QSaveFile：半成品目录由 manifest.complete 兜底，逐块 rename 只会
    // 让 4500 次写盘翻倍（实测是建层主耗时之一）。
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        if (err) {
            *err = QStringLiteral("无法写入瓦片: %1").arg(f.errorString());
        }
        return false;
    }
    if (f.write(payload) != payload.size()) {
        if (err) {
            *err = QStringLiteral("瓦片写入不完整");
        }
        return false;
    }
    f.close();
    return true;
}

QImage readTile(const Manifest &m, int level, int tx, int ty, QString *err)
{
    if (!m.key.valid() || level < 0 || level >= kMaxLevels) {
        if (err) {
            *err = QStringLiteral("无效的读取参数");
        }
        return QImage();
    }
    QFile f(tilePath(m.key, level, tx, ty));
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) {
            *err = QStringLiteral("瓦片不存在");
        }
        return QImage();
    }
    const QByteArray blob = f.readAll();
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
    quint16 lv = 0, hx = 0, hy = 0, w = 0, h = 0;
    quint8 channels = 0, codec = 0;
    quint32 rawBytes = 0, crc = 0;
    ds >> lv >> hx >> hy >> w >> h >> channels >> codec >> rawBytes >> crc;
    if (lv != quint16(level) || hx != quint16(tx) || hy != quint16(ty)
        || channels != 3 || codec != 1 || w == 0 || h == 0) {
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
    QImage img(int(w), int(h), QImage::Format_RGB888);
    if (img.isNull()) {
        if (err) {
            *err = QStringLiteral("像素缓冲分配失败");
        }
        return QImage();
    }
    const int rowBytes = int(w) * 3;
    for (int y = 0; y < int(h); ++y) {
        std::memcpy(img.scanLine(y), raw.constData() + qsizetype(y) * rowBytes,
                    size_t(rowBytes));
    }
    return img;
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

qint64 totalBytes()
{
    return dirBytesRecursive(rootDir());
}

int wipeAll()
{
    const QDir root(rootDir());
    if (!root.exists()) {
        return 0;
    }
    int removed = 0;
    const QFileInfoList subs = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QFileInfo &fi : subs) {
        // 锁目录不是单图缓存：保留，避免正在建层的跨进程锁失效（A11 只清瓦片）。
        if (fi.fileName() == QLatin1String(".locks")) {
            continue;
        }
        // removeRecursively 失败只跳过，不抛异常；其余目录继续清。
        if (QDir(fi.absoluteFilePath()).removeRecursively()) {
            ++removed;
        }
    }
    return removed;
}

void pruneTo(qint64 capBytes)
{
    if (capBytes <= 0) {
        return;
    }
    struct Entry
    {
        QString dir;
        qint64 bytes = 0;
        qint64 lastUsed = 0;
    };
    QVector<Entry> entries;
    qint64 total = 0;
    const QDir root(rootDir());
    const QFileInfoList subs = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QFileInfo &fi : subs) {
        // 锁目录不是单图缓存：既不参与字节统计，也不参与 LRU 淘汰。
        if (fi.fileName() == QLatin1String(".locks")) {
            continue;
        }
        Entry e;
        e.dir = fi.absoluteFilePath();
        e.bytes = dirBytesRecursive(e.dir);
        total += e.bytes;
        e.lastUsed = fi.lastModified().toSecsSinceEpoch();
        QFile mf(e.dir + QStringLiteral("/manifest.json"));
        if (mf.open(QIODevice::ReadOnly)) {
            const QJsonObject o = QJsonDocument::fromJson(mf.readAll()).object();
            const qint64 lu = qint64(o.value(QStringLiteral("lastUsed")).toDouble());
            if (lu > 0) {
                e.lastUsed = lu;
            }
        }
        entries.append(e);
    }
    if (total <= capBytes) {
        return;
    }
    std::sort(entries.begin(), entries.end(),
              [](const Entry &a, const Entry &b) { return a.lastUsed < b.lastUsed; });
    for (const Entry &e : entries) {
        if (total <= capBytes) {
            break;
        }
        QDir(e.dir).removeRecursively();
        total -= e.bytes;
    }
}

int sweepOldVersions()
{
    const QDir root(rootDir());
    const QString parentPath = QFileInfo(root.absolutePath()).absolutePath();
    const QDir parent(parentPath);
    int removed = 0;
    const QFileInfoList subs = parent.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QFileInfo &fi : subs) {
        if (fi.fileName() == QLatin1String("v1")) {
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
