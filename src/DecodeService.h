#pragma once

#include <QElapsedTimer>
#include <QFuture>
#include <QObject>
#include <QPromise>
#include <QQueue>
#include <QThreadPool>
#include <QTimer>

#include <array>
#include <atomic>
#include <exception>
#include <functional>
#include <memory>
#include <type_traits>
#include <utility>

#include "MemoryBudgetLedger.h"

// 统一解码调度大脑（S2.5，Refs #60 第 3 项）。
//
// 收口现网分散在 ImageCache / ImageProbe / ImageCanvas / PyramidEngine /
// BootPreloader 与 MainWindow 的多个孤立线程池到「单一共享工作池 m_workerPool」，
// 并提供三类能力：
//
//   1) 单一工作池：maxThreads = qBound(2, physicalCoreCount, 12)，全进程并行解码
//      + 条带并行 + 瓦片读取都走这一个池，杜绝「线程池套线程池」导致的线程飙高。
//   2) 逻辑车道配额（并发名额，而非物理隔离池）：
//        InteractiveFast = 1–2 个名额（普通图 + 快帧预览，永不被大图堵死）；
//        Heavy           = qBound(1, cores/2, 4)（RAW/EXR/大图/金字塔建层）；
//        Background      = 1–2 个名额（空闲预读 / 非可见缩略图 / 目录 ImageProbe）。
//   3) 前台优先 + 250ms 空闲恢复：activeInteractiveCount()>0 时冻结 Background
//      槽的新任务派发；前台清空并空闲 250ms 后恢复（对齐现网 300ms 预读节拍）。
//
// 线程契约：beginInteractive / endInteractive / tryAcquire / release 都在 GUI 线程
// 调用（与 ImageCache 的公共接口同一模型）。activeInteractiveCount 与 lane 活跃数
// 用原子量，纯读取可在任意线程安全进行。
class DecodeService : public QObject
{
    Q_OBJECT
public:
    enum class Lane {
        InteractiveFast = 0,
        Heavy = 1,
        Background = 2,
        kLaneCount = 3
    };

    // 全进程单例（唯一共享工作池所有者）。构造即探测物理核并配置内存账本。
    static DecodeService &instance();

    explicit DecodeService(QObject *parent = nullptr);
    ~DecodeService() override;

    // 进程退出前显式收尾：close 已置取消令牌，这里等当前带写完再销毁 QApplication，
    // 避免 pool 线程在 Qt 全局析构后继续用 Qt 对象。
    void shutdown();

    QThreadPool *pool() { return &m_pool; }
    int maxThreads() const { return m_maxThreads; }
    int physicalCores() const { return m_cores; }

    // 逻辑车道配额（同一时刻并发名额）。
    int laneQuota(Lane lane) const { return m_laneQuota[int(lane)]; }
    int laneActive(Lane lane) const { return m_laneActive[int(lane)].load(std::memory_order_acquire); }
    // 尝试占一个车道名额：成功返回 true，调用方负责在工作结束后 release。
    // Background 车道在前台活跃（frozen）时直接返回 false。
    bool tryAcquire(Lane lane);
    void release(Lane lane);

    // Required work waits for its lane instead of bypassing the quota.
    template <typename Work>
    auto submit(Lane lane, Work work) -> QFuture<std::invoke_result_t<Work &>>
    {
        using Result = std::invoke_result_t<Work &>;
        auto promise = std::make_shared<QPromise<Result>>();
        promise->start();
        auto future = promise->future();
        m_pending[int(lane)].enqueue([promise, work = std::move(work)]() mutable {
            if (!promise->isCanceled()) {
                try {
                    if constexpr (std::is_void_v<Result>) {
                        work();
                    } else {
                        promise->addResult(work());
                    }
                } catch (...) {
                    promise->setException(std::current_exception());
                }
            }
            promise->finish();
        });
        dispatch();
        return future;
    }

    // 前台优先：进入/退出前台交互（看图/翻图/缩放）。活跃 >0 即冻结 Background。
    void beginInteractive();
    void endInteractive();
    int activeInteractiveCount() const { return m_activeInteractive.load(std::memory_order_acquire); }
    bool backgroundFrozen() const { return m_backgroundFrozen; }

    // 统一内存预算账本（§4.4 三档）。
    MemoryBudgetLedger &ledger() { return m_ledger; }

    // 高频连按检测（Latest-Wins 的节奏判定）：每次前台 requestFull 调用一次，
    // 距上一次 < 180ms 返回 true（调用方据此推进 generation 丢弃中间帧）。
    bool registerRequest();

signals:
    // 空闲 250ms 到点、Background 解冻。ImageProbe / 预读 / 缩略图据此重泵积压。
    void backgroundResumed();
    void capacityAvailable();

private slots:
    void onIdleTimeout();

private:
    void dispatch();

    std::array<QQueue<std::function<void()>>, 3> m_pending;
    QThreadPool m_pool;
    MemoryBudgetLedger m_ledger;
    int m_cores = 1;
    int m_maxThreads = 2;
    std::array<int, 3> m_laneQuota{{2, 1, 2}};
    std::array<std::atomic<int>, 3> m_laneActive{{0, 0, 0}};
    std::atomic<int> m_activeInteractive{0};
    bool m_backgroundFrozen = false;
    QTimer m_idleTimer;          // 250ms 空闲窗口
    QElapsedTimer m_clock;       // 高频连按节奏钟
    quint64 m_lastRequestMs = 0;
};
