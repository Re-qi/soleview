// #53：目录监视策略纯回归（不需要真实局域网 SMB）。
//
// 覆盖三件在 GUI 线程上决定「卡不卡」的事：
//   1. 首次挂载该不该做、本地直挂还是网络异步；
//   2. 监视线程的代次准入（旧任务不碰网络）与 GUI 侧的结果代次过滤；
//   3. 目录事件的准入（关窗 / 切目录 / 不同目录的旧事件一律丢弃）。
#include "DirWatchPolicy.h"
#include "PathNormalize.h"

#include <cstdio>

static int g_failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

using DirWatchPolicy::InitialWatch;

int main()
{
    // 1) 首次挂载落点：后台索引说不可达就不挂；网络可达必须走异步线程。
    CHECK(DirWatchPolicy::initialWatch(QString(), true) == InitialWatch::Skip);
    CHECK(DirWatchPolicy::initialWatch(QStringLiteral("C:/pics"), false) == InitialWatch::Skip);
    CHECK(DirWatchPolicy::initialWatch(QStringLiteral("C:/pics"), true)
          == InitialWatch::LocalDirect);
    CHECK(DirWatchPolicy::initialWatch(QStringLiteral("//server/share/pics"), false)
          == InitialWatch::Skip);
    CHECK(DirWatchPolicy::initialWatch(QStringLiteral("//server/share/pics"), true)
          == InitialWatch::UncAsync);
    CHECK(DirWatchPolicy::initialWatch(QStringLiteral("\\\\server\\share\\pics"), true)
          == InitialWatch::UncAsync);
    // 设备前缀不是 SMB 共享：按本地处理，不能被误判成网络路径。
    CHECK(DirWatchPolicy::initialWatch(QStringLiteral("//?/C:/pics"), true)
          == InitialWatch::LocalDirect);

    // 2) 监视线程代次准入：只处理比已处理更新的任务。
    CHECK(DirWatchPolicy::acceptTask(1, 0));
    CHECK(!DirWatchPolicy::acceptTask(0, 0));
    CHECK(DirWatchPolicy::acceptTask(5, 4));
    CHECK(!DirWatchPolicy::acceptTask(3, 4));

    // 3) GUI 侧结果过滤：只认最新代次，旧结果静默丢弃。
    CHECK(DirWatchPolicy::acceptResult(7, 7));
    CHECK(!DirWatchPolicy::acceptResult(6, 7));
    CHECK(!DirWatchPolicy::acceptResult(8, 7));

    // 4) 目录事件准入：关窗 / 未挂 / 异目录 / 空事件一律不触发重扫。
    const QString active = QStringLiteral("//server/share/pics");
    CHECK(!DirWatchPolicy::acceptChangeEvent(active, active, true));      // 正在关窗
    CHECK(!DirWatchPolicy::acceptChangeEvent(active, QString(), false));  // 没挂任何目录
    CHECK(!DirWatchPolicy::acceptChangeEvent(QString(), active, false));  // 空事件
    CHECK(!DirWatchPolicy::acceptChangeEvent(QStringLiteral("//server/share/other"), active, false));
    CHECK(DirWatchPolicy::acceptChangeEvent(active, active, false));
    // 同目录的不同写法（分隔符 / 大小写）必须认成同一处——否则 Windows 上事件全被丢。
    CHECK(DirWatchPolicy::acceptChangeEvent(QStringLiteral("\\\\SERVER\\Share\\Pics"),
                                            active, false));
    CHECK(DirWatchPolicy::acceptChangeEvent(active, QStringLiteral("\\\\server\\share\\pics"),
                                            false));
    // 尾分隔符差异也认同一处（纯字符串 cleanPath，不触发任何 stat）。
    CHECK(DirWatchPolicy::acceptChangeEvent(active + QStringLiteral("/"), active, false));
    CHECK(DirWatchPolicy::sameWatchDir(QStringLiteral("C:/Pics"), QStringLiteral("c:\\pics")));
    CHECK(!DirWatchPolicy::sameWatchDir(QStringLiteral("C:/pics"), QStringLiteral("C:/pics2")));

    // 5) 打开目标切换：本地目录 → 网络图必须撤销旧的本地监视（独立复审 P1）。
    //    旧本地监视若残留，本地优先的生效口径会一直返回旧本地目录，网络目录的
    //    事件重扫就串到旧目录；撤销后 watchedDirectory 归空才轮到网络目录生效。
    const QString localDir = QStringLiteral("C:/pics");
    const QString uncDir = QStringLiteral("//server/share/pics");
    CHECK(DirWatchPolicy::localWatchForOpen(QStringLiteral("//server/share/pics/a.png"))
          == DirWatchPolicy::LocalWatchAction::Revoke);
    CHECK(DirWatchPolicy::localWatchForOpen(QStringLiteral("\\\\server\\share\\pics\\a.png"))
          == DirWatchPolicy::LocalWatchAction::Revoke);
    CHECK(DirWatchPolicy::localWatchForOpen(QStringLiteral("C:/pics/a.png"))
          == DirWatchPolicy::LocalWatchAction::Move);
    // 撤销后本地监视（watchedDirectory）为空：生效目录切到网络目录。
    CHECK(DirWatchPolicy::effectiveWatchDir(QString(), uncDir) == uncDir);
    // 回归保护：本地监视没撤销时生效目录仍被旧本地目录遮蔽——这正是 P1 的失效形态。
    CHECK(DirWatchPolicy::effectiveWatchDir(localDir, uncDir) == localDir);
    // 反向（网络 → 本地）：目录不同，openFile 入口据此撤销网络监视；撤后本地生效。
    CHECK(!DirWatchPolicy::sameWatchDir(localDir, uncDir));
    CHECK(DirWatchPolicy::effectiveWatchDir(localDir, QString()) == localDir);

    if (g_failures == 0) {
        std::printf("dir-watch.pure: PASS\n");
        return 0;
    }
    std::printf("dir-watch.pure: FAIL (%d)\n", g_failures);
    return 1;
}
