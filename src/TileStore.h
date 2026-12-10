#pragma once

// #25 阶段二 · D1：磁盘瓦片金字塔存储（第一刀只服务 PNG 生产者）。
//
// 设计口径见《SoleView-D3-1第二刀多格式与RGBA瓦片短方案-20261205.md》§0/§7：
//   - 唯一缓存根 %LOCALAPPDATA%/SoleView/SoleView/cache/tiles/v3（A6′）
//   - 键 = canonicalPath + size + mtime（同名替换天然不命中旧块）
//   - 块 = 256×256，像素口径 3 字节 RGB888 或 4 字节 RGBA8888（内存序 R,G,B,A）
//   - manifest version:3 记录 channels；单块头同样带 channels（3 或 4）
//   - #91-c 打包存储：每个 256 行带一个 .svp 包（头 + 块索引 + 压缩块），
//     整带原子写入（tmp+rename）；单块文件从数千个降到每层数十个。
//   - 单块 blob 自带 magic/尺寸/crc32，篡改可检测（A10②）
//
// 线程契约：readTile/writeTile/writeBand 只碰文件系统，可在后台车道调用；
// pruneTo/totalBytes 会遍历目录，**只允许延迟或后台调用**，不得在打开路径上跑。

#include <QImage>
#include <QSize>
#include <QString>
#include <QVector>

#include <functional>

class QJsonObject;

namespace TileStore {

constexpr int kTileSize = 256;
// L0 + 7 级 2×2 降采样：32000×9038 仍在第 6 层（最小边 282px）停下，
// 40000×30131 这类巨图则能一路缩到 ~235px，全览不再靠超高倍下采样硬凑。
constexpr int kMaxLevels = 8;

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
    // 建层时已确认源 PNG 无透明像素（alpha 全 255）。旧 manifest 无此字段=false，
    // RGBA 图不得命中旧 RGB 缓存，必须重验。
    bool alphaChecked = false;
    // 瓦片像素通道数：3=RGB888（不透明图，3 B/px），4=RGBA8888（带透明像素，4 B/px）。
    int channels = 3;
    // 首建时**不落盘**的最细层边界：level < minDiskLevel 的层没有瓦片包，
    // 由 TileStoreSource 按需从源条带 TIFF 流式解码。0 = 全层落盘（普通图行为）。
    int minDiskLevel = 0;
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
// 行带包路径：storeDir/L{level}/{ty}.svp。一个包装该行带全部块（cols 个）。
QString bandPath(const Key &key, int level, int ty);

bool load(const Key &key, Manifest *out);
bool writeManifest(const Key &key, const Manifest &m, QString *err = nullptr);

// 命中判据（busy 轮询与命中分支共用同一口径，避免把旧版本未验 alpha 的 RGBA
// 缓存当成就绪）：
//   requiredChannels == 0：源图通道数未知（PNG 由首遍实测决定），要求
//                          complete && alphaChecked && channels ∈ {3,4}；
//   requiredChannels == 3/4：源图通道数静态已知（JPEG/BMP/条带 TIFF），要求
//                          complete && channels == requiredChannels。
bool manifestReadyForHit(const Manifest &m, int requiredChannels);

// A10②：给某一代打持久墓碑（原子写 .invalid）。墓碑存在时 load() 一律 miss，
// 跨进程可见；即使随后删目录失败或建层锁占用，也不会再命中带毒 manifest。
bool markInvalid(const Key &key, qint64 expectedBuiltAt, QString *err = nullptr);
bool clearInvalid(const Key &key);
bool hasInvalidMarker(const Key &key);
// 重建前把带墓碑的旧目录整体改名让位（原子）；无墓碑直接成功；改名失败返回 false。
bool quarantineInvalid(const Key &key);
// 旧代/RGBA 未验缓存重建前让位：目录存在则整体改名，成功后立即尝试回收改名的垃圾目录
// （删不掉则忽略，留给后续 prune）。返回改名结果。
bool quarantineStore(const Key &key);

// 命中刷新 LRU：只更新 manifest.lastUsed，不动像素/字节/代次。后台调用。
bool touch(const Key &key);

// 活跃源保护：正在使用的单图目录不参与 wipeAll / pruneTo（换图、清缓存都不打断画面）。
// 按 storeDir 引用计数，支持同一图短暂并存两个源；unprotect 永远配对。
void protect(const Key &key);
void unprotect(const Key &key);

// 生产者接口（K2 使用）：写入一块 3ch RGB888 或 4ch RGBA8888 像素。
// 块尺寸可小于 256（边缘裁切）；其它格式按有无 alpha 归一化到上述两者。
// 注意：单块写会读改写所在行带包（仅测试/工具用）；生产建层走 writeBand。
bool writeTile(const Key &key, int level, int tx, int ty, const QImage &tile,
               QString *err = nullptr);

// #91-c 整带原子写：tiles[tx] 为该行带各列块（null/空 = 该块缺失），
// 编码并行、组包后一次落盘（tmp+rename），失败不会留下半带。
bool writeBand(const Key &key, int level, int ty, const QVector<QImage> &tiles,
               QString *err = nullptr);

// 消费者接口：读一块；失败/损坏/尺寸不符返回空图并填 err。
QImage readTile(const Manifest &m, int level, int tx, int ty, QString *err = nullptr);

// 仅供测试：返回某块 blob 在行带包内的绝对偏移与长度（用于篡改/校验测试）。
// 块缺失或包损坏返回 false。
bool tileBlobRange(const Key &key, int level, int tx, int ty,
                   qint64 *offset, qint32 *length);

qint64 dirBytes(const Key &key);
// 递归删除单图缓存目录；失败时 err 写原因。err 可空，兼容旧的忽略返回值调用。
bool remove(const Key &key, QString *err = nullptr);

// A10②：CRC 连续坏块达到阈值后，在后台先按 key+builtAt 打持久墓碑，再尝试删目录。
// 锁占用/活跃源/IO 失败只保留墓碑（下次打开必 miss），物理删除交给 prune；
// 墓碑返回值 true 即算失效成功，调用方无需重试；代次不符（已重建）直接跳过。
bool invalidateGeneration(const Key &key, qint64 expectedBuiltAt, QString *err = nullptr);

qint64 totalBytes();              // 遍历 rootDir()，仅延迟/后台调用
// 删除 rootDir() 下全部单图 store 目录（保留 rootDir() 自身与 .locks），
// 返回成功删除的目录数；失败只跳过，不抛异常。仅用户点「清除缓存」时调用。
int wipeAll(int *failedDirs = nullptr);
void pruneTo(qint64 capBytes);    // 全局 LRU（按 lastUsed），仅延迟/后台调用
// 删 tiles/* 中目录名 != 当前根目录名（v2）的整目录，返回删除数。
// 升级首启即回收 v1/v0；回滚到旧版本时旧版同样会把 v2 当旧版整棵删掉。
int sweepOldVersions();
int sweepLegacyOverview();        // 删 #74 遗留的 cache/overview 目录（启动后延迟调用）
// 两项 sweep 只在默认真源 / setRootOverride 测试根上执行；SOLEVIEW_TILE_ROOT
// 指向 env 根时一律跳过，避免启动清理误删 env 根的上级 overview 或兄弟目录。

// 磁盘总量上限：2 GiB；可用盘 <10 GiB 时降为「可用空间 × 5%」（下限 200 MB）。
// 纯函数，单测覆盖；pruneTo 在后台自行取磁盘可用空间后调用。
qint64 effectiveCapBytes(qint64 availableBytes);

// 仅供测试：在 pruneTo 枚举完成、真正删除之前注入状态变化（验证枚举→删除竞态）。
void setPruneTestHook(std::function<void()> hook);

// 纯函数（单测覆盖）
QSize tileGridSize(const QSize &src, const QSize &tile = QSize(kTileSize, kTileSize));
qint64 buildReserveBytes(const QSize &src);

} // namespace TileStore
