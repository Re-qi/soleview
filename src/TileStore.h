#pragma once

// #25 阶段二 · D1：磁盘瓦片金字塔存储（第一刀只服务 PNG 生产者）。
//
// 设计口径见《SoleView-D3-1第一刀PNG瓦片交接-20261203.md》§1.1：
//   - 唯一缓存根 %LOCALAPPDATA%/SoleView/SoleView/cache/tiles/v1（A6′）
//   - 键 = canonicalPath + size + mtime（同名替换天然不命中旧块）
//   - 块 = 256×256，像素口径 3 字节 RGB（第一刀只接无 alpha 的 PNG）
//   - 单块文件自带 magic/尺寸/crc32，篡改可检测（A10②）
//
// 线程契约：readTile/writeTile 只碰文件系统，可在后台车道调用；
// pruneTo/totalBytes 会遍历目录，**只允许延迟或后台调用**，不得在打开路径上跑。

#include <QImage>
#include <QSize>
#include <QString>
#include <QVector>

class QJsonObject;

namespace TileStore {

constexpr int kTileSize = 256;
constexpr int kMaxLevels = 6;   // L0 + 5 级 2×2 降采样（最小边缩到 ~350px 停）

// A6′② / A11：磁盘瓦片总量上限 2 GiB。只在延迟/后台路径用它 pruneTo()，
// 绝不在打开路径或读块路径上遍历目录。
constexpr qint64 kTileStoreCapBytes = qint64(2) << 30;

struct Key
{
    QString canonicalPath;
    qint64 sizeBytes = 0;
    qint64 mtimeSec = 0;

    bool valid() const { return !canonicalPath.isEmpty(); }
    bool operator==(const Key &o) const
    {
        return canonicalPath == o.canonicalPath && sizeBytes == o.sizeBytes
            && mtimeSec == o.mtimeSec;
    }
};

struct LevelDesc
{
    int width = 0;
    int height = 0;
    int cols = 0;   // ceil(width / 256)
    int rows = 0;   // ceil(height / 256)
};

struct Manifest
{
    Key key;
    QSize source;
    QVector<LevelDesc> levels;   // levels[0] = L0
    bool complete = false;       // 全部层写完（A9 只认 complete=1）
    bool l0Complete = false;     // L0 是否全量落盘（超预算时可能 false）
    int rowsDoneL0 = 0;          // 首建被取消时已写完的 L0 行数
    qint64 bytes = 0;
    qint64 builtAt = 0;
    qint64 lastUsed = 0;
};

// 缓存根；`overrideRoot` 仅测试/探针使用（空串 = 恢复默认）。
QString rootDir();
void setRootOverride(const QString &dir);

// 跨进程建层锁的专属目录：<root>/.locks。不属于任何单图目录，
// pruneTo() 会跳过它，避免锁文件被 LRU 回收误删。
QString locksDir();

QString storeDir(const Key &key);
QString tilePath(const Key &key, int level, int tx, int ty);

bool load(const Key &key, Manifest *out);
bool writeManifest(const Key &key, const Manifest &m, QString *err = nullptr);

// 生产者接口（K2 使用）：写入一块 RGB 像素。块尺寸可小于 256（边缘裁切）。
bool writeTile(const Key &key, int level, int tx, int ty, const QImage &rgb,
               QString *err = nullptr);

// 消费者接口：读一块；失败/损坏/尺寸不符返回空图并填 err。
QImage readTile(const Manifest &m, int level, int tx, int ty, QString *err = nullptr);

qint64 dirBytes(const Key &key);
// 递归删除单图缓存目录；失败时 err 写原因。err 可空，兼容旧的忽略返回值调用。
bool remove(const Key &key, QString *err = nullptr);
qint64 totalBytes();              // 遍历 rootDir()，仅延迟/后台调用
// 删除 rootDir() 下全部单图 store 目录（保留 rootDir() 自身与 .locks），
// 返回成功删除的目录数；失败只跳过，不抛异常。仅用户点「清除缓存」时调用。
int wipeAll();
void pruneTo(qint64 capBytes);    // 全局 LRU（按 lastUsed），仅延迟/后台调用
int sweepOldVersions();           // 删 tiles/* 中目录名 != "v1" 的整目录，返回删除数

// 纯函数（单测覆盖）
QSize tileGridSize(const QSize &src, const QSize &tile = QSize(kTileSize, kTileSize));
qint64 buildReserveBytes(const QSize &src);

} // namespace TileStore
