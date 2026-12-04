// #53：UNC 目录监视线程的离屏回归（本地临时目录，不需要局域网 SMB）。
//
// 目的不是复现「SMB 超时」（那需要真实断链），而是钉住修复后的线程契约：
//   * 挂载由独立线程完成，结果以队列信号回到 GUI 线程；
//   * 旧代次的挂载结果不会冒充当前目录；
//   * 撤销后不再接受旧目录事件（切图/切目录/关窗的丢弃策略）。
#include "DirWatchPolicy.h"
#include "UncDirectoryWatcher.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QTemporaryDir>
#include <QThread>

#include <cstdio>
#include <functional>

static int g_failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

// 处理队列事件直到 pred 成立或超时。返回 pred 的最终值。
static bool pumpUntil(const std::function<bool()> &pred, int timeoutMs)
{
    QElapsedTimer clock;
    clock.start();
    while (!pred() && clock.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    return pred();
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    if (!tmp.isValid()) {
        std::printf("unc-watch.async: FAIL (temp dir)\n");
        return 1;
    }
    const QString dirA = tmp.filePath(QStringLiteral("dir-a"));
    const QString dirB = tmp.filePath(QStringLiteral("dir-b"));
    CHECK(QDir().mkpath(dirA));
    CHECK(QDir().mkpath(dirB));

    UncDirectoryWatcher watcher;

    // 收集结果与事件；同时确认信号确实在 GUI 线程交付（而不是监视线程）。
    QList<QPair<quint64, bool>> results;
    QStringList finishedDirs;
    QStringList changeEvents;
    bool offMainThread = false;
    QObject::connect(&watcher, &UncDirectoryWatcher::watchFinished, &app,
                     [&](const QString &dir, quint64 token, bool ok) {
        if (QThread::currentThread() != app.thread()) {
            offMainThread = true;
        }
        results.append({token, ok});
        finishedDirs.append(dir);
    });
    QObject::connect(&watcher, &UncDirectoryWatcher::directoryChanged, &app,
                     [&](const QString &dir) {
        if (QThread::currentThread() != app.thread()) {
            offMainThread = true;
        }
        changeEvents.append(dir);
    });

    // 1) 首次挂载：独立线程 addPath 成功，结果回投 GUI 线程。
    const quint64 tokenA = watcher.watch(dirA);
    CHECK(pumpUntil([&]() { return results.size() >= 1; }, 8000));
    CHECK(results.size() == 1 && results[0].first == tokenA);
    CHECK(results.size() == 1 && results[0].second);
    CHECK(DirWatchPolicy::acceptResult(tokenA, watcher.token()));
    CHECK(!offMainThread);

    // 2) 真实变化：本地目录新建文件必须收到 directoryChanged，且路径能通过准入。
    {
        QFile f(QDir(dirA).filePath(QStringLiteral("appear-53.png")));
        CHECK(f.open(QIODevice::WriteOnly));
        f.write("x");
        f.close();
    }
    CHECK(pumpUntil([&]() { return !changeEvents.isEmpty(); }, 8000));
    CHECK(!changeEvents.isEmpty());
    if (!changeEvents.isEmpty()) {
        CHECK(DirWatchPolicy::acceptChangeEvent(changeEvents.first(), watcher.watchedPath(), false));
    }

    // 3) 代次取消：连发两次挂载，旧代次的结果不得被当成当前结果。
    results.clear();
    finishedDirs.clear();
    const quint64 tokenB1 = watcher.watch(dirA);
    const quint64 tokenB2 = watcher.watch(dirB);
    CHECK(tokenB2 > tokenB1);
    CHECK(pumpUntil([&]() {
        for (const auto &r : results) {
            if (r.first == tokenB2) return true;
        }
        return false;
    }, 8000));
    for (const auto &r : results) {
        if (r.first != tokenB2) {
            CHECK(!DirWatchPolicy::acceptResult(r.first, tokenB2));   // 旧代次一律丢弃
        }
    }
    CHECK(watcher.watchedPath() == QDir(dirB).absolutePath());

    // 4) 撤销：watchedPath 立刻清空；之后的事件按「未挂目录」丢弃。
    const quint64 stopped = watcher.stop();
    CHECK(stopped > tokenB2);
    CHECK(watcher.watchedPath().isEmpty());
    changeEvents.clear();
    {
        QFile f(QDir(dirB).filePath(QStringLiteral("after-stop-53.png")));
        CHECK(f.open(QIODevice::WriteOnly));
        f.write("x");
        f.close();
    }
    pumpUntil([&]() { return false; }, 500);   // 给旧事件 500ms 到达机会
    for (const QString &dir : changeEvents) {
        CHECK(!DirWatchPolicy::acceptChangeEvent(dir, watcher.watchedPath(), false));
    }

    if (g_failures == 0) {
        std::printf("unc-watch.async: PASS\n");
        return 0;
    }
    std::printf("unc-watch.async: FAIL (%d)\n", g_failures);
    return 1;
}
