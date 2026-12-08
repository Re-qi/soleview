#pragma once

#include <QMutex>
#include <QtGlobal>

#include <functional>

// 统一内存预算账本（S2.5 调度大脑，Refs #60 第 3 项）。
//
// 替代现网 ImageCache 里写死的 300 MB 主帧缓存与各 64 MB 的缩略图/拖动缓存，
// 按本机物理内存分三档（§4.4）：
//
//   | 实际报值物理内存（GiB）| 主帧缓存上限 | 缩略图 L1/L2 | 在飞预留水位 | 预读前瞻 |
//   | < 7 GiB（≈6GB 级）   | 192 MB       | 32 MB        | ≤ 192 MB     | 前后各 1  |
//   | 7 ~ < 28 GiB（中档） | 512 MB       | 64 MB        | ≤ 512 MB     | 前后 1–2  |
//   | ≥ 28 GiB（≈32GB 级） | 1536 MB      | 128 MB       | ≤ 1024 MB    | 前后各 3  |
//
// 阈值以「实际报值」为准并留硬件保留余量（Windows 会为显卡/BIOS 保留一部分内存，
// 32 GB 机报 ~31.7 GiB、8 GB 机报 ~7.4 GiB），见 limitsFor()。
//
// 核心职责是「在飞预留」记账：每次重解码（估算缓冲 > 16 MB）开始前先
// reserveInFlight(estimatedBytes)，超水位先回调 LRU 淘汰未显示的缓存条目，
// 仍放不下才由调用方降采样或友好拒绝。绝不由本类直接淘汰——淘汰策略（尤其
// 「当前显示帧」的保护）属于调用方（ImageCache），通过 setEvictor 注入。
//
// 线程契约：本类内部用 QMutex 保护全部账目，reserveInFlight / releaseInFlight 可在
// worker 线程调用（解码线程在拿到探头尺寸后预留）；setMainCacheBytes / setThumbCacheBytes
// 在 GUI 线程调用（缓存变化时回填）。evictor 回调由调用方注入，内部保证线程安全
// （详见 ImageCache 的 evictForBudget 落地：必要时 marshal 回 GUI 线程）。
class MemoryBudgetLedger
{
public:
    struct Limits
    {
        qint64 mainCacheBytes = 0;    // 主帧缓存上限（含 Viewport/Full）
        qint64 thumbCacheBytes = 0;   // 缩略图 L1/L2 上限
        qint64 inFlightBytes = 0;     // 在飞预留水位上限
        int lookahead = 1;            // 后台预读前瞻张数
    };

    // 按物理内存字节数选档（纯函数，便于单测）。
    static Limits limitsFor(qint64 totalPhysBytes);

    // 当前可用物理内存（字节）。取不到读数时返回 0，调用方必须按「不因此拒绝」
    // 处理（PerfBudget::wholeImageAllowed 已按此约定实现）。
    // 验收探针 SOLEVIEW_PHYS_MB=<MiB> 同样覆盖本读数，保证单机可复现。
    static qint64 availPhysBytes();

    MemoryBudgetLedger();

    // 读本机物理内存并选档。totalPhysBytes > 0 时直接按给定值选档（测试注入）。
    void configure(qint64 totalPhysBytes = 0);
    qint64 totalPhysBytes() const { QMutexLocker l(&m_mutex); return m_totalPhysBytes; }
    Limits limits() const { QMutexLocker l(&m_mutex); return m_limits; }

    // 各水位实时读数（字节）。
    qint64 mainCacheBytes() const { QMutexLocker l(&m_mutex); return m_mainCacheBytes; }
    qint64 thumbCacheBytes() const { QMutexLocker l(&m_mutex); return m_thumbCacheBytes; }
    qint64 inFlightBytes() const { QMutexLocker l(&m_mutex); return m_inFlightBytes; }
    qint64 gpuTextureBytes() const { QMutexLocker l(&m_mutex); return m_gpuTextureBytes; }
    // #25 K5：常驻瓦片内存桶（PyramidEngine / TileStoreSource）。计入 total，不抬 watermark。
    qint64 tileBytes() const { QMutexLocker l(&m_mutex); return m_tileBytes; }

    // ImageCache / 未来 RhiCanvas 在缓存与显存变化时回填（字节）。
    void setMainCacheBytes(qint64 bytes)
    {
        QMutexLocker l(&m_mutex);
        m_mainCacheBytes = qMax<qint64>(0, bytes);
    }
    void setThumbCacheBytes(qint64 bytes)
    {
        QMutexLocker l(&m_mutex);
        m_thumbCacheBytes = qMax<qint64>(0, bytes);
    }
    void addGpuBytes(qint64 bytes)
    {
        QMutexLocker l(&m_mutex);
        m_gpuTextureBytes = qMax<qint64>(0, m_gpuTextureBytes + bytes);
    }
    void subGpuBytes(qint64 bytes)
    {
        QMutexLocker l(&m_mutex);
        m_gpuTextureBytes = qMax<qint64>(0, m_gpuTextureBytes - bytes);
    }
    // #25 K5：瓦片用 delta 记账（唯一权威是各源 cacheBytes()），多实例不会互相抹账。
    void addTileBytes(qint64 bytes)
    {
        QMutexLocker l(&m_mutex);
        m_tileBytes += qMax<qint64>(0, bytes);
    }
    void subTileBytes(qint64 bytes)
    {
        QMutexLocker l(&m_mutex);
        m_tileBytes = qMax<qint64>(0, m_tileBytes - qMax<qint64>(0, bytes));
    }

    // 在飞预留：estimatedBytes 超过剩余水位时先按需回调 evictor 淘汰，仍不足返回
    // false（调用方降采样/友好拒绝）。成功返回 true 并累计 inFlightBytes。
    bool reserveInFlight(qint64 estimatedBytes);
    void releaseInFlight(qint64 bytes);

    // #79 探针：给当前线程打一个解码任务号，memProbe 会在 detail 末尾追加
    // " task=<n>"。用于把每次 reserve/release 与当次解码对齐，判断是「重复派发」
    // 还是「第二条解码路径」。只影响探针输出，不参与任何账目计算。
    static void setThreadTaskTag(quint64 tag);

    // 下溢计数（#78）：releaseInFlight 收到的字节数超过当前在飞水位时累加。    // 正常流程应恒为 0；非 0 说明存在重复释放或额度归属错乱，是「只释放一次」
    // 这条验收条款唯一可自动取证的信号（探针 detail 会同步标 underflow）。
    qint64 underflowCount() const
    {
        QMutexLocker l(&m_mutex);
        return m_underflowCount;
    }

    // 剩余在飞水位（字节）。
    qint64 inFlightHeadroom() const
    {
        QMutexLocker l(&m_mutex);
        return qMax<qint64>(0, m_limits.inFlightBytes - m_inFlightBytes);
    }

    // 是否越过在飞水位（在飞预留 + 主帧缓存 + 缩略图 + 显存）。
    bool overBudget() const;

    // 注入 LRU 淘汰器：入参为需要腾出的字节数，返回实际腾出的字节数。
    using EvictFn = std::function<qint64(qint64 neededBytes)>;
    void setEvictor(EvictFn fn)
    {
        // 加锁：reserveInFlight 会在 worker 线程持锁拷贝 m_evictor 后调用，若不锁住
        // 读写就是 std::function 的数据竞争（析构时 setEvictor(nullptr) 解绑也会与
        // 在飞 worker 的拷贝/调用并发）。
        QMutexLocker lock(&m_mutex);
        m_evictor = std::move(fn);
    }
    // #25 K5：瓦片优先淘汰器，先于主帧 evictor 调用；同样返回实际腾出字节。
    void setTileEvictor(EvictFn fn)
    {
        QMutexLocker lock(&m_mutex);
        m_tileEvictor = std::move(fn);
    }

private:
    mutable QMutex m_mutex;
    qint64 m_totalPhysBytes = 0;
    Limits m_limits;
    qint64 m_mainCacheBytes = 0;
    qint64 m_thumbCacheBytes = 0;
    qint64 m_inFlightBytes = 0;
    qint64 m_gpuTextureBytes = 0;
    qint64 m_tileBytes = 0;        // #25 K5：瓦片内存桶，不抬 watermark
    qint64 m_underflowCount = 0;   // #78：releaseInFlight 下溢次数（正常恒 0）
    EvictFn m_evictor;
    EvictFn m_tileEvictor;
};
