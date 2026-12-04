#pragma once

#include <QDir>
#include <QString>
#include <QtGlobal>

#include "PathNormalize.h"

// #53：目录监视的纯逻辑决策（header-only，零 I/O、零 QObject）。
//
// QFileSystemWatcher::addPath 在不可达的 SMB 路径上会阻塞调用线程数十秒。所以：
//   * 本地盘继续沿用 DirectoryLoader 的 GUI 线程 watcher（本地 stat 快，行为不变）；
//   * 网络盘把挂载投到 UncDirectoryWatcher 的独立线程（阻塞只发生在那条线程）；
//   * 后台索引说目录不可达时干脆不挂（与原来的静默降级一致）。
//
// 这里把「挂不挂 / 在哪挂 / 哪个结果该丢」收敛成纯函数，单测不需要真实 SMB
// 也能确定性覆盖首次挂载策略与代次取消。
namespace DirWatchPolicy {

// 首次目录监视的落点。
enum class InitialWatch {
    Skip,          // 目录为空，或后台扫描证明不可达：不挂
    LocalDirect,   // 本地盘：GUI 线程直挂（沿用既有 DirectoryLoader）
    UncAsync,      // 网络盘：投到独立监视线程，GUI 线程绝不碰 addPath
};

// 后台索引回来后决定首次挂载方式。dirReachable 取 Index::dirExists（后台 stat 结果），
// 调用方不得在 GUI 线程为这个判断再问一次网络。
inline InitialWatch initialWatch(const QString &dirPath, bool dirReachable)
{
    if (dirPath.isEmpty() || !dirReachable) {
        return InitialWatch::Skip;
    }
    return PathNormalize::isUncPath(dirPath) ? InitialWatch::UncAsync
                                             : InitialWatch::LocalDirect;
}

// 打开新文件时（后台索引回来之前）对既有本地监视的处置。
// 网络目标必须先撤销本地监视：MainWindow::activeWatchedDirectory() 是本地优先，
// 不清掉旧本地目录，它就会在本段网络浏览期间一直遮蔽 UNC 目录——事件重扫取错
// 目录、旧目录的 QFileSystemWatcher 句柄也一直挂着（独立复审 2026-12-05 P1）。
enum class LocalWatchAction {
    Revoke,   // 网络目标：撤销旧的本地监视（stopWatching）
    Move,     // 本地目标：沿用 watchDirectory（其内部自带 stopWatching）
};

inline LocalWatchAction localWatchForOpen(const QString &openedPath)
{
    return PathNormalize::isUncPath(openedPath) ? LocalWatchAction::Revoke
                                                : LocalWatchAction::Move;
}

// 当前生效的监视目录：本地 watcher 非空则优先，否则用网络目录。
// 「同一时刻只有一个非空」由打开入口的配对撤销保证（本地→网络撤本地、
// 网络→本地撤网络），这里只做优先级兜底。
inline QString effectiveWatchDir(const QString &localDir, const QString &uncDir)
{
    return !localDir.isEmpty() ? localDir : uncDir;
}

// 监视线程处理「挂载/停止」任务时的代次准入：只接受比已处理更新的代次。
// 用户已切到别的目录时，排队中更旧的任务直接丢弃、不碰网络。
inline bool acceptTask(quint64 taskToken, quint64 lastHandledToken)
{
    return taskToken > lastHandledToken;
}

// GUI 侧回收挂载结果：只认最新代次（旧代次的结果静默丢弃）。
inline bool acceptResult(quint64 taskToken, quint64 currentToken)
{
    return taskToken == currentToken;
}

// 目录比较键：只做纯字符串归一（cleanPath + 分隔符 + 大小写折叠）。
// 绝不能用 PathNormalize::samePath——它为了兼容 8.3 短名会调 GetLongPathNameW，
// 在掉线的网络目录上那是一次会阻塞的 SMB 往返，正好把「丢弃旧事件」这个纯判断
// 变成新的卡点。
inline QString watchKey(const QString &dirPath)
{
    if (dirPath.isEmpty()) {
        return QString();
    }
    QString key = QDir::cleanPath(dirPath);
    key.replace(QLatin1Char('\\'), QLatin1Char('/'));
    return key.toLower();
}

// 两个目录是否同一处（仅字符串层面，零 I/O）。
inline bool sameWatchDir(const QString &a, const QString &b)
{
    return !a.isEmpty() && !b.isEmpty() && watchKey(a) == watchKey(b);
}

// GUI 侧回收目录事件：窗口没在关、确实挂着目录、且事件目录与当前监视目录同源。
// 切图/切目录/关窗后到达的旧事件一律丢弃，绝不触发一次无关重扫。
inline bool acceptChangeEvent(const QString &eventDir, const QString &activeDir, bool closing)
{
    if (closing || activeDir.isEmpty() || eventDir.isEmpty()) {
        return false;
    }
    return sameWatchDir(eventDir, activeDir);
}

}   // namespace DirWatchPolicy
