#include "DecodeService.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QFutureWatcher>
#include <QSemaphore>
#include <QTimer>

#include <cstdio>

namespace {

bool waitFor(QFuture<int> future)
{
    QEventLoop loop;
    QFutureWatcher<int> watcher;
    QObject::connect(&watcher, &QFutureWatcher<int>::finished, &loop, &QEventLoop::quit);
    QTimer::singleShot(3000, &loop, &QEventLoop::quit);
    watcher.setFuture(future);
    loop.exec();
    return future.isFinished() && !future.isCanceled() && future.result() == 42;
}

} // namespace

// DecodeService 调度大脑纯逻辑单测：车道配额、前台冻结 Background、InteractiveFast
// 前台立即执行、capacityAvailable 容量释放信号（#62）。
int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    using Lane = DecodeService::Lane;

    // —— 组 1：Heavy 名额满排队 + Background 冻结 + InteractiveFast 前台立即执行 ——
    QSemaphore releaseHeavy;
    DecodeService service;
    const int heavyLimit = qMin(service.laneQuota(Lane::Heavy), service.maxThreads() - 1);
    for (int i = 0; i < heavyLimit; ++i) {
        service.submit(Lane::Heavy, [&] { releaseHeavy.acquire(); });
    }
    auto queuedHeavy = service.submit(Lane::Heavy, [] { return 42; });

    // #62：capacityAvailable 应在每次名额释放时发出（ImageCanvas 据此重触发重采样）。
    int capacitySignals = 0;
    QObject::connect(&service, &DecodeService::capacityAvailable, &service,
                     [&]() { ++capacitySignals; });

    service.beginInteractive();
    auto queuedBackground = service.submit(Lane::Background, [] { return 42; });
    auto fast = service.submit(Lane::InteractiveFast, [] { return 42; });
    // #62：前台冻结期间，InteractiveFast 车道任务立即执行，不等 250ms 空闲恢复。
    const bool fastPassed = waitFor(fast);
    const bool held = service.laneActive(Lane::Heavy) == heavyLimit
                      && !queuedHeavy.isFinished() && !queuedBackground.isFinished();

    releaseHeavy.release(heavyLimit);
    const bool heavyResumed = waitFor(queuedHeavy);
    const bool stillFrozen = !queuedBackground.isFinished();
    service.endInteractive();
    const bool backgroundResumed = waitFor(queuedBackground);

    // —— 组 2：#62 InteractiveFast 名额满时新任务排队，释放后经 dispatch 重试执行 ——
    QSemaphore releaseFast;
    const int fastQuota = service.laneQuota(Lane::InteractiveFast);
    for (int i = 0; i < fastQuota; ++i) {
        service.submit(Lane::InteractiveFast, [&] { releaseFast.acquire(); });
    }
    auto queuedFast = service.submit(Lane::InteractiveFast, [] { return 42; });
    // 名额占满：queuedFast 应暂未执行（还排在队列里，等名额释放）。
    const bool fastQueued = !queuedFast.isFinished();
    releaseFast.release(fastQuota);
    const bool fastRetried = waitFor(queuedFast);

    const bool capacityEmitted = capacitySignals > 0;

    if (!fastPassed || !held || !heavyResumed || !stillFrozen || !backgroundResumed
        || !fastQueued || !fastRetried || !capacityEmitted) {
        std::fprintf(stderr,
                     "fast=%d held=%d heavy=%d frozen=%d background=%d fastQueued=%d fastRetried=%d capacity=%d\n",
                     fastPassed, held, heavyResumed, stillFrozen, backgroundResumed,
                     fastQueued, fastRetried, capacityEmitted);
        return 1;
    }
    return 0;
}
