#include "MemoryBudgetLedger.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <QElapsedTimer>

#include <cstdio>
#include <cstdlib>

namespace {

constexpr qint64 kGiB = qint64(1) << 30;
constexpr qint64 kMiB = qint64(1) << 20;

// #79：当前线程的解码任务号（0 = 未标注）。reserve/release 与解码在同一 worker
// 线程上执行，所以 thread_local 足以把账目行与具体某次解码对齐。
thread_local quint64 t_decodeTaskTag = 0;

// 内存账本探针（验收专用，默认零开销）：SOLEVIEW_MEMORY_PROBE=<CSV> 时追加一行
// elapsed_us,event,inflight_mb,cache_mb,thumb_mb,watermark_mb,detail。用于取证
// 「三档内存水位不越界」（§4.4）。入参直接传账本内部原始值，不回调 getter（getter
// 会再抢同一把锁，持锁调用必死锁）。
// #79：探针秒表必须锚在进程启动（configure 时），不能锚在「第一次写探针」。
// 否则若首个 reserve 发生在打开后数秒，它会打印 0，后续 release 打印的是相对
// 那次 reserve 的差值，看起来就像「解码没记账」——曾据此误报过一单。
QElapsedTimer &probeTimer()
{
    static QElapsedTimer t;
    return t;
}

void memProbeAnchor()
{
    if (!probeTimer().isValid()) {
        probeTimer().start();
    }
}

inline void memProbe(const char *event, qint64 inflight, qint64 cache, qint64 thumb,
                     qint64 watermark, const char *detail)
{
    static FILE *f = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        const char *p = std::getenv("SOLEVIEW_MEMORY_PROBE");
        if (p && *p)
            f = std::fopen(p, "a");
    }
    if (!f)
        return;
    memProbeAnchor();
    const QElapsedTimer &t = probeTimer();
    const qint64 mib = 1024 * 1024;
    std::fprintf(f, "%lld,%s,%lld,%lld,%lld,%lld,%s",
                 static_cast<long long>(t.nsecsElapsed() / 1000),
                 event,
                 static_cast<long long>(inflight / mib),
                 static_cast<long long>(cache / mib),
                 static_cast<long long>(thumb / mib),
                 static_cast<long long>(watermark / mib),
                 detail ? detail : "");
    if (t_decodeTaskTag != 0) {
        // #79：追加在 detail 尾部而非新列，保持 7 列解析口径不变。
        std::fprintf(f, " task=%llu", static_cast<unsigned long long>(t_decodeTaskTag));
    }
    std::fputc('\n', f);
    std::fflush(f);
}

} // namespace

void MemoryBudgetLedger::setThreadTaskTag(quint64 tag)
{
    t_decodeTaskTag = tag;
}

qint64 MemoryBudgetLedger::availPhysBytes()
{
    // 验收探针与 configure() 同口径：SOLEVIEW_PHYS_MB 强制按指定值，
    // 这样「整图直出是否被可用内存兜底拦住」在单台机器上也能复现。
    if (const char *p = std::getenv("SOLEVIEW_PHYS_MB")) {
        const long long mb = std::strtoll(p, nullptr, 10);
        if (mb > 0) {
            return qint64(mb) * kMiB;
        }
    }
#ifdef _WIN32
    MEMORYSTATUSEX st;
    st.dwLength = sizeof(st);
    if (GlobalMemoryStatusEx(&st)) {
        return qint64(st.ullAvailPhys);
    }
#endif
    return 0;
}

MemoryBudgetLedger::Limits MemoryBudgetLedger::limitsFor(qint64 totalPhysBytes)
{
    Limits l;
    // §4.4 三档以「标称容量」为准，但 Windows 会为显卡/BIOS 保留一部分物理内存，
    // 实际报值比标称略低（32 GB 机报 ~31.7 GiB、8 GB 机报 ~7.4 GiB）。阈值按
    // 实际报值留出硬件保留余量，否则 32 GB 机会掉进中档、8 GB 机会掉进低档，
    // 合法大图被低水位误拒。
    if (totalPhysBytes < 7 * kGiB) {
        l.mainCacheBytes = 192 * kMiB;
        l.thumbCacheBytes = 32 * kMiB;
        l.inFlightBytes = 192 * kMiB;
        l.lookahead = 1;
    } else if (totalPhysBytes < 28 * kGiB) {
        l.mainCacheBytes = 512 * kMiB;
        l.thumbCacheBytes = 64 * kMiB;
        l.inFlightBytes = 512 * kMiB;
        l.lookahead = 2;
    } else {
        l.mainCacheBytes = 1536 * kMiB;
        l.thumbCacheBytes = 128 * kMiB;
        l.inFlightBytes = 1024 * kMiB;
        l.lookahead = 3;
    }
    return l;
}

MemoryBudgetLedger::MemoryBudgetLedger() = default;

void MemoryBudgetLedger::configure(qint64 totalPhysBytes)
{
    if (totalPhysBytes <= 0) {
        // 验收探针：SOLEVIEW_PHYS_MB=<MiB> 强制按指定物理内存选档，用来在单台机器上
        // 复现低/中/高三档行为（不设置时零开销、不读环境变量以外的任何东西）。
        if (const char *p = std::getenv("SOLEVIEW_PHYS_MB")) {
            const long long mb = std::strtoll(p, nullptr, 10);
            if (mb > 0) {
                totalPhysBytes = qint64(mb) * kMiB;
            }
        }
    }
    if (totalPhysBytes <= 0) {
#ifdef _WIN32
        MEMORYSTATUSEX st;
        st.dwLength = sizeof(st);
        if (GlobalMemoryStatusEx(&st)) {
            totalPhysBytes = qint64(st.ullTotalPhys);
        }
#endif
    }
    if (totalPhysBytes <= 0) {
        totalPhysBytes = 16 * kGiB;   // 拿不到时按中档 16 GB 估
    }
    QMutexLocker lock(&m_mutex);
    m_totalPhysBytes = totalPhysBytes;
    m_limits = limitsFor(totalPhysBytes);
    // 验收探针：SOLEVIEW_LOOKAHEAD=0 关闭后台预读（A7 测「整图重解次数」时必须
    // 排除预读干扰），>0 时按给定值覆盖档位前瞻。不设置则不改变三档默认。
    if (const char *p = std::getenv("SOLEVIEW_LOOKAHEAD")) {
        const long long v = std::strtoll(p, nullptr, 10);
        if (v >= 0) {
            m_limits.lookahead = int(qMin<long long>(v, 16));
        }
    }
    memProbeAnchor();   // #79：时间基准锚在进程启动
}

bool MemoryBudgetLedger::overBudget() const
{
    QMutexLocker lock(&m_mutex);
    const qint64 total = m_mainCacheBytes + m_thumbCacheBytes + m_inFlightBytes
                       + m_gpuTextureBytes + m_tileBytes;
    // 档位总水位 = 主帧缓存 + 缩略图 + 在飞预留 三者上限之和（§4.4 硬规则口径：
    // cachedBytes + inFlightBytes + gpuTextureBytes 超出档位总水位即越预算）。
    const qint64 watermark = m_limits.mainCacheBytes + m_limits.thumbCacheBytes
                           + m_limits.inFlightBytes;
    return total > watermark;
}

bool MemoryBudgetLedger::reserveInFlight(qint64 estimatedBytes)
{
    if (estimatedBytes <= 0) {
        return true;
    }
    qint64 need = 0;
    {
        QMutexLocker lock(&m_mutex);
        const qint64 total = m_mainCacheBytes + m_thumbCacheBytes + m_inFlightBytes
                           + m_gpuTextureBytes + m_tileBytes;
        const qint64 watermark = m_limits.mainCacheBytes + m_limits.thumbCacheBytes
                               + m_limits.inFlightBytes;
        if (total + estimatedBytes <= watermark) {
            m_inFlightBytes += estimatedBytes;
            char detail[64];
            std::snprintf(detail, sizeof(detail), "est_mb=%lld ok",
                          static_cast<long long>(estimatedBytes / kMiB));
            memProbe("reserve", m_inFlightBytes, m_mainCacheBytes, m_thumbCacheBytes,
                     watermark, detail);
            return true;
        }
        need = (total + estimatedBytes) - watermark;
    }
    // 越档位总水位：先 LRU 淘汰未显示缓存条目腾空间。evictor 可能跨线程 marshal
    // 回 GUI 线程，绝不能持锁调用（否则 evictForBudget 回填 setMainCacheBytes 时
    // 会拿同一把锁 → 死锁）。淘汰器内部保证不碰当前显示帧。
    // 持锁拷贝 evictor 后释放锁再调用：m_evictor 是 std::function，若在锁外直接
    // 读写会与 setEvictor（含析构时的 setEvictor(nullptr)）并发，构成数据竞争。
    EvictFn evictor;
    EvictFn tileEvictor;
    {
        QMutexLocker lock(&m_mutex);
        tileEvictor = m_tileEvictor;
        evictor = m_evictor;
    }
    // 瓦片可从磁盘重建，先淘汰它；不够再淘汰主帧缓存（用户零感知）。
    if (tileEvictor) {
        tileEvictor(need);
    }
    if (evictor) {
        evictor(need);
    }
    QMutexLocker lock(&m_mutex);
    const qint64 total = m_mainCacheBytes + m_thumbCacheBytes + m_inFlightBytes
                       + m_gpuTextureBytes + m_tileBytes;
    const qint64 watermark = m_limits.mainCacheBytes + m_limits.thumbCacheBytes
                           + m_limits.inFlightBytes;
    if (total + estimatedBytes <= watermark) {
        m_inFlightBytes += estimatedBytes;
        char detail[64];
        std::snprintf(detail, sizeof(detail), "est_mb=%lld ok-after-evict",
                      static_cast<long long>(estimatedBytes / kMiB));
        memProbe("reserve", m_inFlightBytes, m_mainCacheBytes, m_thumbCacheBytes,
                 watermark, detail);
        return true;
    }
    {
        char detail[64];
        std::snprintf(detail, sizeof(detail), "est_mb=%lld still-over",
                      static_cast<long long>(estimatedBytes / kMiB));
        memProbe("reject", m_inFlightBytes, m_mainCacheBytes, m_thumbCacheBytes,
                 watermark, detail);
    }
    return false;   // 仍放不下：调用方降采样或友好拒绝
}

void MemoryBudgetLedger::releaseInFlight(qint64 bytes)
{
    if (bytes <= 0) {
        return;
    }
    qint64 after = 0;
    qint64 cache = 0;
    qint64 thumb = 0;
    qint64 watermark = 0;
    qint64 shortfall = 0;
    {
        QMutexLocker l(&m_mutex);
        // #78：下溢判定必须在钳位之前，否则永远为假。收到比当前在飞还多的字节，
        // 说明有重复释放或额度归属错乱（#75 的二次释放就属于这一类）。
        shortfall = bytes > m_inFlightBytes ? bytes - m_inFlightBytes : 0;
        if (shortfall > 0) {
            ++m_underflowCount;
        }
        m_inFlightBytes = qMax<qint64>(0, m_inFlightBytes - bytes);
        after = m_inFlightBytes;
        cache = m_mainCacheBytes;
        thumb = m_thumbCacheBytes;
        watermark = m_limits.mainCacheBytes + m_limits.thumbCacheBytes + m_limits.inFlightBytes;
    }
    // 与 reserve 对称记一笔：验收要看「额度是否一直持到解码结束」，也要看
    // 「本次扣的是哪一笔、有没有多扣」。arg_mb 是本笔释放量，est_mb 是本笔申请量，
    // 两者配对即 sum(est) − sum(arg) == inflight 的定点核对依据。
    char detail[96];
    if (shortfall > 0) {
        std::snprintf(detail, sizeof(detail), "arg_mb=%lld underflow(short=%lld)",
                      static_cast<long long>(bytes / kMiB),
                      static_cast<long long>(shortfall / kMiB));
    } else {
        std::snprintf(detail, sizeof(detail), "arg_mb=%lld ok",
                      static_cast<long long>(bytes / kMiB));
    }
    memProbe("release", after, cache, thumb, watermark, detail);
}
