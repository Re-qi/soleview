#pragma once

#include <QObject>
#include <QString>

class QThread;

// #53：UNC / 网络目录的异步目录监视。
//
// 为什么需要它：QFileSystemWatcher::addPath 在不可达的 SMB 路径上会同步等待几十秒
// （共享断开、NAS 休眠、SMB 路由器黑洞）。原来这次挂载发生在目录索引回调里——
// 也就是 GUI 线程——于是「打开网络图」会在窗口已经出来之后再次冻住。
//
// 这个类把 QFileSystemWatcher 的创建、addPath/removePaths 全部放到一条独立线程：
//   * GUI 线程只调 watch()/stop()（投递队列事件，立即返回）；
//   * 阻塞只发生在监视线程，窗口始终可拖动；
//   * directoryChanged 由 watcher 线程以队列信号回投，GUI 侧按「代次 + 目录 + m_closing」
//     三重判据丢弃过时结果，切图/切目录/关窗都不会拿到旧事件或悬空指针。
//
// shared() 返回进程级实例，故意不参与析构：关窗时若监视线程正卡在 SMB 调用里，
// join 会把退出也拖住。线程随进程结束回收（与 NetworkIo::pool() 同一取舍）。
class UncDirectoryWatcher : public QObject
{
    Q_OBJECT
public:
    explicit UncDirectoryWatcher(QObject *parent = nullptr);
    ~UncDirectoryWatcher() override;

    // 进程级单例：必须在 GUI 线程首次调用（MainWindow 构造期）。
    static UncDirectoryWatcher *shared();

    // 投递一次挂载（仅 GUI 线程调用）。返回本次代次，调用方在结果回来时比对。
    // 旧代次的挂载任务在监视线程里会被跳过。
    quint64 watch(const QString &dirPath);

    // 撤销当前挂载（仅 GUI 线程调用）。返回新的代次，之前的在飞结果全部作废。
    quint64 stop();

    // 当前代次（watch/stop 每次自增）。调用方用它做结果过滤与单测断言。
    quint64 token() const { return m_token; }

    // 已挂上的目录（空 = 没挂 / 正在挂）。与 watchFinished 的 ok 同步更新。
    QString watchedPath() const { return m_watchDir; }

signals:
    // 挂载完成：ok=false 时静默降级（目录不可达/addPath 失败），不弹任何错。
    void watchFinished(const QString &dirPath, quint64 token, bool ok);
    // 已挂目录发生变化；接收方负责防抖与后台重扫。
    void directoryChanged(const QString &dirPath);

private:
    class Worker;

    Worker *m_worker = nullptr;
    QThread *m_thread = nullptr;
    quint64 m_token = 0;
    QString m_watchDir;
};
