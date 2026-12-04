#include "AsyncTrash.h"

#include <QFile>
#include <QThread>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objbase.h>
#endif

namespace AsyncTrash {
namespace {

// COM  apartment 守卫：QtConcurrent 线程池线程默认是 MTA，
// QFile::moveToTrash 走 Shell IFileOperation，必须 STA。
class ComGuard
{
public:
    ComGuard()
    {
#ifdef Q_OS_WIN
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        // S_FALSE = 本线程已初始化；RPC_E_CHANGED_MODE = 已是 MTA。
        // 后者不归我们释放，但 Shell 调用仍可在 MTA 下走代理完成。
        m_owns = SUCCEEDED(hr);
#endif
    }
    ~ComGuard()
    {
#ifdef Q_OS_WIN
        if (m_owns) {
            CoUninitialize();
        }
#endif
    }

private:
#ifdef Q_OS_WIN
    bool m_owns = false;
#endif
};

} // namespace

int testDelayMs()
{
    const QByteArray raw = qgetenv("SOLEVIEW_TRASH_TEST_DELAY_MS");
    if (raw.isEmpty()) {
        return 0;
    }
    bool ok = false;
    const int ms = raw.toInt(&ok);
    return ok ? qBound(0, ms, 60000) : 0;
}

namespace {

// 测试硬拦截：dry-run/模拟分支一律在 backend 之前返回，
// QFile::moveToTrash、Shell 与 QFile::remove 都不会被执行。
bool simulatedMode()
{
    return qgetenv("SOLEVIEW_TRASH_DRYRUN") == "1"
           || qgetenv("SOLEVIEW_TRASH_TEST_FAIL") == "1"
           || qgetenv("SOLEVIEW_TRASH_TEST_OK") == "1";
}

// 模拟成功只在 TEST_OK 且未同时要求失败时成立；两者都设时失败优先。
bool simulatedOk()
{
    return qgetenv("SOLEVIEW_TRASH_TEST_OK") == "1"
           && qgetenv("SOLEVIEW_TRASH_TEST_FAIL") != "1";
}

// 只读测试钩子：把实际尝试删除的路径追加到 SOLEVIEW_TRASH_TEST_LOG。
// 只在模拟分支写，生产路径（无 env）完全不受影响。
void appendAttempt(const QString &path)
{
    const QByteArray logPath = qgetenv("SOLEVIEW_TRASH_TEST_LOG");
    if (logPath.isEmpty()) {
        return;
    }
    QFile f(QString::fromLocal8Bit(logPath));
    if (f.open(QIODevice::Append | QIODevice::Text)) {
        f.write(path.toUtf8());
        f.write("\n");
    }
}

} // namespace

TrashResult moveToTrash(const QString &path)
{
    ComGuard com;
    const int delay = testDelayMs();
    if (delay > 0) {
        QThread::msleep(static_cast<unsigned long>(delay));
    }
    TrashResult r;
    // 硬拦截：先记录尝试路径，再按模拟结果返回，绝不调用真实回收站。
    if (simulatedMode()) {
        appendAttempt(path);
        if (simulatedOk()) {
            r.ok = true;
        } else {
            r.error = QStringLiteral("simulated trash failure (backend not invoked)");
        }
        return r;
    }
    r.ok = QFile::moveToTrash(path);
    if (!r.ok) {
        r.error = QStringLiteral("moveToTrash failed");
    }
    return r;
}

TrashResult removePermanently(const QString &path)
{
    ComGuard com;
    const int delay = testDelayMs();
    if (delay > 0) {
        QThread::msleep(static_cast<unsigned long>(delay));
    }
    TrashResult r;
    // 硬拦截：测试分支绝不执行 QFile::remove（永久删除）。
    if (simulatedMode()) {
        appendAttempt(QStringLiteral("permanent:") + path);
        if (simulatedOk()) {
            r.ok = true;
        } else {
            r.error = QStringLiteral("simulated permanent failure (backend not invoked)");
        }
        return r;
    }
    r.ok = QFile::remove(path);
    if (!r.ok) {
        r.error = QStringLiteral("permanent remove failed");
    }
    return r;
}

DeleteAdvance shouldAdvanceAfterDelete(const QString &deletedPath,
                                       const QString &currentPath,
                                       quint64 navGenAtDelete, quint64 navGenNow,
                                       int dirCount)
{
    if (currentPath != deletedPath) {
        return DeleteAdvance::Keep;    // 当前目录可能只有一张图，但它与这次删除无关。
    }
    if (dirCount <= 1) {
        return DeleteAdvance::Clear;   // 目录空了：清图状态
    }
    if (navGenNow != navGenAtDelete) {
        return DeleteAdvance::Keep;    // 用户已翻图/换目录：保持当前图，不额外跳
    }
    return DeleteAdvance::Advance;     // 用户没动：原行为，前进一张
}

QString trashFailurePrompt(const QString &fileName)
{
    return QObject::tr("无法移入回收站（可能是不支持回收站的网络盘）。是否永久删除该文件？\n%1")
        .arg(fileName);
}

QString permanentDeletedToast(const QString &fileName)
{
    return QObject::tr("已永久删除：%1").arg(fileName);
}

QString cancelledToast()
{
    return QObject::tr("已取消，文件未删除");
}

QString busyToast()
{
    return QObject::tr("正在删除，请稍候");
}

QString permanentFailedToast(const QString &error)
{
    return QObject::tr("永久删除失败：%1").arg(error);
}

} // namespace AsyncTrash
