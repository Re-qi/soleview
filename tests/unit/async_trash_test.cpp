// #50：异步删除纯逻辑单测（不依赖 COM / 真实回收站 / 真实文件）。
// 覆盖：结果→提示文案映射、防重复 Delete 状态机的四种出口、测试延迟 env 解析、
// backend 之前的 dry-run 硬拦截与尝试路径捕获。
#include "AsyncTrash.h"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>

#include <cstdio>

static int g_failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    // 1) 结果→提示文案映射：失败提示必须点明「网络盘不支持回收站」，且默认不删。
    {
        const QString prompt = AsyncTrash::trashFailurePrompt(QStringLiteral("a b.png"));
        CHECK(prompt.contains(QStringLiteral("无法移入回收站")));
        CHECK(prompt.contains(QStringLiteral("网络盘")));
        CHECK(prompt.contains(QStringLiteral("是否永久删除")));
        CHECK(prompt.contains(QStringLiteral("a b.png")));
        CHECK(AsyncTrash::permanentDeletedToast(QStringLiteral("x.png"))
                  .contains(QStringLiteral("已永久删除")));
        CHECK(AsyncTrash::cancelledToast() == QStringLiteral("已取消，文件未删除"));
        CHECK(AsyncTrash::busyToast() == QStringLiteral("正在删除，请稍候"));
        CHECK(AsyncTrash::permanentFailedToast(QStringLiteral("denied"))
                  .contains(QStringLiteral("denied")));
    }

    // 2) 防重复 Delete：第一次 begin 成功，第二次被挡；四个出口都复位。
    {
        AsyncTrash::DeletePending gate;
        CHECK(!gate.active());
        CHECK(gate.begin());
        CHECK(gate.active());
        CHECK(!gate.begin());          // 重复 Delete 被挡
        CHECK(gate.active());
        gate.end();                    // 出口①：成功
        CHECK(!gate.active());
        CHECK(gate.begin());
        gate.end();                    // 出口②：回收站失败→用户选 No
        CHECK(!gate.active());
        CHECK(gate.begin());
        gate.end();                    // 出口③：用户选 Yes→永久删除成功
        CHECK(!gate.active());
        CHECK(gate.begin());
        gate.end();                    // 出口④：永久删除失败
        CHECK(!gate.active());
        CHECK(gate.begin());           // 复位后还能再删下一张
        CHECK(gate.active());
    }

    // 3) 删除完成后是否前进：双条件（路径 + 导航代次）。
    {
        const QString d = QStringLiteral("img0.jpg");
        CHECK(AsyncTrash::shouldAdvanceAfterDelete(d, d, 5, 5, 3)
              == AsyncTrash::DeleteAdvance::Advance);   // 用户没动
        CHECK(AsyncTrash::shouldAdvanceAfterDelete(d, d, 5, 6, 3)
              == AsyncTrash::DeleteAdvance::Keep);      // 用户翻图（代次变了）
        CHECK(AsyncTrash::shouldAdvanceAfterDelete(d, QStringLiteral("img1.jpg"), 5, 5, 3)
              == AsyncTrash::DeleteAdvance::Keep);      // 当前路径已变
        CHECK(AsyncTrash::shouldAdvanceAfterDelete(d, QStringLiteral("other/img1.jpg"), 5, 6, 1)
              == AsyncTrash::DeleteAdvance::Keep);      // 已打开另一个只有一张图的目录
        CHECK(AsyncTrash::shouldAdvanceAfterDelete(d, d, 5, 6, 2)
              == AsyncTrash::DeleteAdvance::Keep);      // 回到同一路径也不额外前进
        CHECK(AsyncTrash::shouldAdvanceAfterDelete(d, d, 5, 5, 1)
              == AsyncTrash::DeleteAdvance::Clear);     // 目录空
        CHECK(AsyncTrash::shouldAdvanceAfterDelete(d, d, 5, 5, 0)
              == AsyncTrash::DeleteAdvance::Clear);
    }

    // 4) 测试延迟 env（只读、clamp 0..60000）。
    {
        qunsetenv("SOLEVIEW_TRASH_TEST_DELAY_MS");
        CHECK(AsyncTrash::testDelayMs() == 0);
        qputenv("SOLEVIEW_TRASH_TEST_DELAY_MS", "300");
        CHECK(AsyncTrash::testDelayMs() == 300);
        qputenv("SOLEVIEW_TRASH_TEST_DELAY_MS", "-5");
        CHECK(AsyncTrash::testDelayMs() == 0);
        qputenv("SOLEVIEW_TRASH_TEST_DELAY_MS", "abc");
        CHECK(AsyncTrash::testDelayMs() == 0);
        qputenv("SOLEVIEW_TRASH_TEST_DELAY_MS", "999999");
        CHECK(AsyncTrash::testDelayMs() == 60000);
        qunsetenv("SOLEVIEW_TRASH_TEST_DELAY_MS");
    }

    // 5) 硬拦截：失败/成功/永久删除三种模拟都不得触碰 backend，且记录尝试路径。
    {
        QTemporaryDir tmp;
        CHECK(tmp.isValid());
        const QString filePath = tmp.filePath(QStringLiteral("A.png"));
        {
            QFile f(filePath);
            CHECK(f.open(QIODevice::WriteOnly));
            f.write("synthetic-sample");
        }
        const QString logPath = tmp.filePath(QStringLiteral("attempt.log"));
        qputenv("SOLEVIEW_TRASH_TEST_LOG", logPath.toLocal8Bit());

        // 5a) 既有的 fail-only：不删、记录路径。
        qputenv("SOLEVIEW_TRASH_TEST_FAIL", "1");
        qunsetenv("SOLEVIEW_TRASH_TEST_OK");
        qunsetenv("SOLEVIEW_TRASH_DRYRUN");
        TrashResult r = AsyncTrash::moveToTrash(filePath);
        CHECK(!r.ok);
        CHECK(QFile::exists(filePath));

        // 5b) 模拟成功：仍不删，仅让回调走成功分支。
        qunsetenv("SOLEVIEW_TRASH_TEST_FAIL");
        qputenv("SOLEVIEW_TRASH_TEST_OK", "1");
        r = AsyncTrash::moveToTrash(filePath);
        CHECK(r.ok);
        CHECK(QFile::exists(filePath));

        // 5c) 永久删除同样硬拦。
        r = AsyncTrash::removePermanently(filePath);
        CHECK(r.ok);
        CHECK(QFile::exists(filePath));

        // 5d) DRYRUN 总开关单独存在时默认失败，绝不落盘。
        qunsetenv("SOLEVIEW_TRASH_TEST_FAIL");
        qunsetenv("SOLEVIEW_TRASH_TEST_OK");
        qputenv("SOLEVIEW_TRASH_DRYRUN", "1");
        r = AsyncTrash::moveToTrash(filePath);
        CHECK(!r.ok);
        CHECK(QFile::exists(filePath));

        // 日志里必须出现普通路径与 permanent: 前缀（证明实际尝试参数被捕获）。
        QFile lf(logPath);
        CHECK(lf.open(QIODevice::ReadOnly | QIODevice::Text));
        const QString log = QString::fromUtf8(lf.readAll());
        CHECK(log.contains(filePath));
        CHECK(log.contains(QStringLiteral("permanent:") + filePath));

        qunsetenv("SOLEVIEW_TRASH_TEST_LOG");
        qunsetenv("SOLEVIEW_TRASH_TEST_FAIL");
        qunsetenv("SOLEVIEW_TRASH_TEST_OK");
        qunsetenv("SOLEVIEW_TRASH_DRYRUN");
    }

    if (g_failures == 0) {
        std::printf("async-trash.pure: PASS\n");
        return 0;
    }
    std::printf("async-trash.pure: FAIL (%d)\n", g_failures);
    return 1;
}
