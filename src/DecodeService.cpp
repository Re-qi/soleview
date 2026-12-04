#include "DecodeService.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <QThread>
#include <QVarLengthArray>

#include <cstdio>
#include <cstdlib>

namespace {

// 调度探针（验收专用，默认零开销）：SOLEVIEW_DECODE_PROBE=<CSV> 时追加一行
// elapsed_us,event,active_interactive,background_frozen,detail。用于取证
// 「前台冻结 Background → 空闲 250ms 恢复」这条时序（§4.2 / §4.3）。
inline void decodeProbe(const char *event, int active, int frozen, const char *detail)
{
    static FILE *f = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        const char *p = std::getenv("SOLEVIEW_DECODE_PROBE");
        if (p && *p)
            f = std::fopen(p, "a");
    }
    if (!f)
        return;
    static QElapsedTimer t;
    static bool started = false;
    if (!started) {
        t.start();
        started = true;
    }
    std::fprintf(f, "%lld,%s,%d,%d,%s\n",
                 static_cast<long long>(t.nsecsElapsed() / 1000),
                 event, active, frozen, detail ? detail : "");
    std::fflush(f);
}

constexpr int kIdleResumeMs = 250;      // 前台清空后空闲 250ms 恢复 Background
constexpr qint64 kLatestWinsWindowMs = 180;   // 高频连按判定窗口

// 物理核心数：Windows 优先 GetLogicalProcessorInformationEx(RelationProcessorCore)；
// 拿不到时用 idealThreadCount()/2 近似（物理核 ≈ 逻辑核 / 2）。宁可偏保守不报高。
int physicalCoreCount()
{
#ifdef _WIN32
    DWORD len = 0;
    if (GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len) == FALSE
        && GetLastError() == ERROR_INSUFFICIENT_BUFFER && len > 0) {
        QVarLengthArray<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, 256> buf(
            int(len / sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)) + 1);
        if (GetLogicalProcessorInformationEx(RelationProcessorCore, buf.data(), &len)) {
            int cores = 0;
            DWORD off = 0;
            while (off + sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX) <= len) {
                const auto *info =
                    reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *>(
                        reinterpret_cast<uchar *>(buf.data()) + off);
                if (info->Relationship == RelationProcessorCore) {
                    ++cores;
                }
                if (info->Size == 0) {
                    break;
                }
                off += info->Size;
            }
            if (cores > 0) {
                return cores;
            }
        }
    }
#endif
    return qMax(1, QThread::idealThreadCount() / 2);
}

} // namespace

DecodeService &DecodeService::instance()
{
    static DecodeService s_instance;
    return s_instance;
}

DecodeService::DecodeService(QObject *parent)
    : QObject(parent)
{
    m_cores = physicalCoreCount();
    m_maxThreads = qBound(2, m_cores, 12);
    m_pool.setMaxThreadCount(m_maxThreads);
    m_pool.setObjectName(QStringLiteral("decodeServicePool"));
    m_ledger.configure();

    m_laneQuota[int(Lane::InteractiveFast)] = 2;
    m_laneQuota[int(Lane::Heavy)] = qBound(1, m_cores / 2, 4);
    m_laneQuota[int(Lane::Background)] = 2;

    m_idleTimer.setSingleShot(true);
    m_idleTimer.setInterval(kIdleResumeMs);
    connect(&m_idleTimer, &QTimer::timeout, this, &DecodeService::onIdleTimeout);
}

void DecodeService::shutdown()
{
    m_idleTimer.stop();
    m_pool.waitForDone();   // close 已取消首建；最多等当前 256 行带写完
}

DecodeService::~DecodeService()
{
    shutdown();
}

bool DecodeService::tryAcquire(Lane lane)
{
    if (lane == Lane::Background && m_backgroundFrozen) {
        return false;
    }
    const int fast = laneActive(Lane::InteractiveFast);
    const int nonFast = laneActive(Lane::Heavy) + laneActive(Lane::Background);
    if (fast + nonFast >= m_maxThreads
        || (lane != Lane::InteractiveFast && nonFast >= m_maxThreads - 1)) {
        return false;
    }
    const int quota = m_laneQuota[int(lane)];
    if (quota <= 0) {
        return false;
    }
    int cur = m_laneActive[int(lane)].load(std::memory_order_acquire);
    while (cur < quota) {
        if (m_laneActive[int(lane)].compare_exchange_weak(cur, cur + 1,
                                                          std::memory_order_acq_rel,
                                                          std::memory_order_acquire)) {
            return true;
        }
    }
    return false;
}

void DecodeService::release(Lane lane)
{
    int cur = m_laneActive[int(lane)].load(std::memory_order_acquire);
    while (cur > 0) {
        if (m_laneActive[int(lane)].compare_exchange_weak(cur, cur - 1,
                                                          std::memory_order_acq_rel,
                                                          std::memory_order_acquire)) {
            QMetaObject::invokeMethod(this, [this]() {
                dispatch();
                emit capacityAvailable();
            }, Qt::QueuedConnection);
            return;
        }
    }
}

void DecodeService::dispatch()
{
    for (const Lane lane : {Lane::InteractiveFast, Lane::Heavy, Lane::Background}) {
        auto &queue = m_pending[int(lane)];
        while (!queue.isEmpty() && tryAcquire(lane)) {
            m_pool.start([this, lane, work = queue.dequeue()]() {
                work();
                release(lane);
            });
        }
    }
}

void DecodeService::beginInteractive()
{
    if (m_activeInteractive.fetch_add(1, std::memory_order_acq_rel) == 0) {
        // 从空闲进入前台：立刻冻结 Background，并停掉待触发的空闲恢复定时器。
        m_backgroundFrozen = true;
        m_idleTimer.stop();
    }
    decodeProbe("begin-interactive", m_activeInteractive.load(std::memory_order_acquire),
                m_backgroundFrozen ? 1 : 0, "");
}

void DecodeService::endInteractive()
{
    int cur = m_activeInteractive.load(std::memory_order_acquire);
    while (cur > 0) {
        if (m_activeInteractive.compare_exchange_weak(cur, cur - 1,
                                                      std::memory_order_acq_rel,
                                                      std::memory_order_acquire)) {
            break;
        }
    }
    decodeProbe("end-interactive", m_activeInteractive.load(std::memory_order_acquire),
                m_backgroundFrozen ? 1 : 0, "");
    if (m_activeInteractive.load(std::memory_order_acquire) == 0) {
        // 前台清空：起 250ms 空闲窗口，到点才解冻 Background（不是立刻解冻，
        // 避免连翻间隙反复解冻/冻结造成抖动）。
        m_idleTimer.start();
    }
}

void DecodeService::onIdleTimeout()
{
    if (m_activeInteractive.load(std::memory_order_acquire) == 0 && m_backgroundFrozen) {
        m_backgroundFrozen = false;
        decodeProbe("background-resume", 0, 0, "idle-250ms");
        dispatch();
        emit backgroundResumed();
    }
}

bool DecodeService::registerRequest()
{
    if (!m_clock.isValid()) {
        m_clock.start();
        m_lastRequestMs = m_clock.elapsed();
        return false;
    }
    const qint64 now = m_clock.elapsed();
    const qint64 sinceLast = now - m_lastRequestMs;
    m_lastRequestMs = now;
    return sinceLast < kLatestWinsWindowMs;
}
