#include "OverviewCache.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QMutex>
#include <QMutexLocker>
#include <QStandardPaths>

#include <algorithm>

namespace {

constexpr const char *kSuffix = ".ovl";
constexpr const char *kSourceW = "soleview/sourceWidth";
constexpr const char *kSourceH = "soleview/sourceHeight";

// trimBudget 会被多个后台任务并发调用（一次打开可能同时写两层），串行化。
QMutex g_trimMutex;

QString baseDir()
{
    const QByteArray override = qgetenv("SOLEVIEW_CACHE_DIR");
    QString base = override.isEmpty()
                       ? QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
                       : QString::fromLocal8Bit(override);
    if (base.isEmpty()) {
        // 极少数环境（无 HOME / 受限容器）拿不到缓存目录，退到临时目录，
        // 至少不把「打开图片」本身拖失败。
        base = QDir::tempPath() + QStringLiteral("/soleview-cache");
    }
    return base + QStringLiteral("/overview");
}

// 键必须包含文件身份，否则「同名不同内容」会读到旧层。
// 用 size + mtime 而不是内容哈希：算内容哈希要读 145 MB，省下的时间比缓存还贵。
QByteArray cacheKey(const QString &path)
{
    const QFileInfo info(path);
    if (!info.exists() || !info.isFile()) {
        return QByteArray();
    }
    const QByteArray raw = path.toUtf8() + '|' + QByteArray::number(info.size()) + '|'
        + QByteArray::number(info.lastModified().toMSecsSinceEpoch());
    return QCryptographicHash::hash(raw, QCryptographicHash::Md5).toHex();
}

}   // namespace

namespace OverviewCache {

QString cacheDir()
{
    return baseDir();
}

QString levelFile(const QString &path)
{
    const QByteArray key = cacheKey(path);
    if (key.isEmpty()) {
        return QString();
    }
    return baseDir() + QLatin1Char('/') + QString::fromLatin1(key) + QLatin1String(kSuffix);
}

QImage load(const QString &path, const QSize &viewport, QSize *srcOut)
{
    Q_UNUSED(viewport)   // 层只有一个尺寸，缩放交给画布，避免这里再拷一份
    const QString file = levelFile(path);
    if (file.isEmpty() || !QFileInfo::exists(file)) {
        return QImage();
    }
    QImageReader reader(file);
    reader.setAutoTransform(false);
    QImage img = reader.read();
    if (img.isNull()) {
        // 坏缓存（写到一半 / 磁盘错误）：删掉自愈，本次走原路径。
        QFile::remove(file);
        return QImage();
    }
    const int srcW = img.text(QString::fromLatin1(kSourceW)).toInt();
    const int srcH = img.text(QString::fromLatin1(kSourceH)).toInt();
    if (srcW <= 0 || srcH <= 0 || img.width() >= srcW) {
        // 没有源尺寸标记 = 不是我们写的层；尺寸不小于源图 = 缓存没意义。
        QFile::remove(file);
        return QImage();
    }
    if (srcOut) {
        *srcOut = QSize(srcW, srcH);
    }
    // LRU 依据：读一次就更新访问时间（写 mtime 会破坏键里的身份，所以只动 atime）。
    QFile touched(file);
    if (touched.open(QIODevice::ReadOnly)) {
        touched.setFileTime(QDateTime::currentDateTime(), QFileDevice::FileAccessTime);
        touched.close();
    }
    return img;
}

bool store(const QString &path, const QImage &levelIn, const QSize &sourceSize)
{
    if (levelIn.isNull() || levelIn.width() <= 0 || levelIn.height() <= 0) {
        return false;
    }
    const QSize src = sourceSize.isValid() && sourceSize.width() > 0 ? sourceSize : levelIn.size();
    if (src.width() <= levelIn.width() && src.height() <= levelIn.height()) {
        return false;   // 本身就是全分辨率：缓存没有意义，只会占磁盘
    }
    const QString file = levelFile(path);
    if (file.isEmpty()) {
        return false;
    }
    const QDir dir = QFileInfo(file).absoluteDir();
    if (!dir.exists() && !QDir().mkpath(dir.absolutePath())) {
        return false;
    }

    QImage level = levelIn;
    const int maxDim = qMax(levelIn.width(), levelIn.height());
    if (maxDim > kMaxLevelDim) {
        level = levelIn.scaled(kMaxLevelDim, kMaxLevelDim, Qt::KeepAspectRatio,
                               Qt::SmoothTransformation);
        if (level.isNull()) {
            return false;
        }
    }
    level.setText(QString::fromLatin1(kSourceW), QString::number(src.width()));
    level.setText(QString::fromLatin1(kSourceH), QString::number(src.height()));

    // 先写临时文件再改名：中途失败或进程被杀，也不会留下能被 load 读到的半截文件。
    const QString tmp = file + QStringLiteral(".tmp");
    if (!level.save(tmp, "PNG")) {
        QFile::remove(tmp);
        return false;
    }
    QFile::remove(file);
    if (!QFile::rename(tmp, file)) {
        QFile::remove(tmp);
        return false;
    }
    trimBudget();
    return true;
}

void trimBudget(qint64 budgetBytes)
{
    QMutexLocker lock(&g_trimMutex);
    QDir dir(baseDir());
    if (!dir.exists()) {
        return;
    }
    QFileInfoList entries = dir.entryInfoList(QStringList{QStringLiteral("*") + QLatin1String(kSuffix)},
                                              QDir::Files, QDir::Time);
    qint64 total = 0;
    for (const QFileInfo &fi : entries) {
        total += fi.size();
    }
    // QDir::Time 是「最近修改优先」，从尾部删 = 淘汰最久未写的。
    // 但 LRU 依据是 atime，这里用 lastModified 排序会有偏差，故显式按 atime 重排。
    std::sort(entries.begin(), entries.end(), [](const QFileInfo &a, const QFileInfo &b) {
        return a.lastRead() > b.lastRead();
    });
    while (total > budgetBytes && !entries.isEmpty()) {
        const QFileInfo fi = entries.takeLast();
        const qint64 size = fi.size();
        if (QFile::remove(fi.absoluteFilePath())) {
            total -= size;
        }
    }
}

qint64 totalBytes()
{
    QDir dir(baseDir());
    if (!dir.exists()) {
        return 0;
    }
    qint64 total = 0;
    const QFileInfoList entries = dir.entryInfoList(
        QStringList{QStringLiteral("*") + QLatin1String(kSuffix), QStringLiteral("*.tmp")},
        QDir::Files);
    for (const QFileInfo &fi : entries) {
        total += fi.size();
    }
    return total;
}

void clear()
{    QMutexLocker lock(&g_trimMutex);
    QDir dir(baseDir());
    if (!dir.exists()) {
        return;
    }
    const QFileInfoList entries = dir.entryInfoList(
        QStringList{QStringLiteral("*") + QLatin1String(kSuffix), QStringLiteral("*.tmp")},
        QDir::Files);
    for (const QFileInfo &fi : entries) {
        QFile::remove(fi.absoluteFilePath());
    }
}

}   // namespace OverviewCache
