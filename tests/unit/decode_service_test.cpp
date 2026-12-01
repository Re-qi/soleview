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

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    using Lane = DecodeService::Lane;
    QSemaphore releaseHeavy;
    DecodeService service;
    const int heavyLimit = qMin(service.laneQuota(Lane::Heavy), service.maxThreads() - 1);
    for (int i = 0; i < heavyLimit; ++i) {
        service.submit(Lane::Heavy, [&] { releaseHeavy.acquire(); });
    }
    auto queuedHeavy = service.submit(Lane::Heavy, [] { return 42; });

    service.beginInteractive();
    auto queuedBackground = service.submit(Lane::Background, [] { return 42; });
    auto fast = service.submit(Lane::InteractiveFast, [] { return 42; });
    const bool fastPassed = waitFor(fast);
    const bool held = service.laneActive(Lane::Heavy) == heavyLimit
                      && !queuedHeavy.isFinished() && !queuedBackground.isFinished();

    releaseHeavy.release(heavyLimit);
    const bool heavyResumed = waitFor(queuedHeavy);
    const bool stillFrozen = !queuedBackground.isFinished();
    service.endInteractive();
    const bool backgroundResumed = waitFor(queuedBackground);

    if (!fastPassed || !held || !heavyResumed || !stillFrozen || !backgroundResumed) {
        std::fprintf(stderr, "fast=%d held=%d heavy=%d frozen=%d background=%d\n",
                     fastPassed, held, heavyResumed, stillFrozen, backgroundResumed);
        return 1;
    }
    return 0;
}
