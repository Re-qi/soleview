#include "UncDirectoryWatcher.h"

#include "DirWatchPolicy.h"

#include <QDir>
#include <QFileSystemWatcher>
#include <QThread>

// 监视线程里真正持有 QFileSystemWatcher 的对象。它没有对 MainWindow 的任何指针：
// 所有对外通知都走信号，跨线程由 Qt 排队投递，接收方销毁后自动断连。
class UncDirectoryWatcher::Worker : public QObject
{
    Q_OBJECT
public:
    using QObject::QObject;

    // 以下两个函数只在监视线程执行（由 UncDirectoryWatcher 用队列调用投递）。

    void doWatch(const QString &dirPath, quint64 token)
    {
        // 代次准入：用户已经切走 / 撤销时，排队中的旧任务连网络都不碰。
        if (!DirWatchPolicy::acceptTask(token, m_lastToken)) {
            return;
        }
        m_lastToken = token;
        ensureWatcher();

        const QString abs = QDir(dirPath).absolutePath();
        if (!abs.isEmpty() && m_dir == abs && m_watcher->directories().contains(abs)) {
            emit watchFinished(abs, token, true);
            return;
        }
        // 换目录：先在监视线程摘旧路径，再挂新路径。两次调用都在本线程阻塞，
        // GUI 线程完全不等。
        if (!m_watcher->directories().isEmpty()) {
            m_watcher->removePaths(m_watcher->directories());
        }
        m_dir.clear();
        if (abs.isEmpty()) {
            emit watchFinished(abs, token, false);
            return;
        }
        const bool ok = m_watcher->addPath(abs);
        if (ok) {
            m_dir = abs;
        }
        emit watchFinished(abs, token, ok);
    }

    void doStop(quint64 token)
    {
        if (!DirWatchPolicy::acceptTask(token, m_lastToken)) {
            return;
        }
        m_lastToken = token;
        if (m_watcher && !m_watcher->directories().isEmpty()) {
            m_watcher->removePaths(m_watcher->directories());
        }
        m_dir.clear();
    }

signals:
    void watchFinished(const QString &dirPath, quint64 token, bool ok);
    void directoryChanged(const QString &dirPath);

private:
    void ensureWatcher()
    {
        if (m_watcher) {
            return;
        }
        // 关键：QFileSystemWatcher 在本线程创建，addPath/removePaths 与事件投递
        // 都归本线程；它内部的 Win32 变化监听线程再往这里排队。
        m_watcher = new QFileSystemWatcher(this);
        connect(m_watcher, &QFileSystemWatcher::directoryChanged, this,
                [this](const QString &dir) {
            emit directoryChanged(QDir(dir).absolutePath());
        });
    }

    QFileSystemWatcher *m_watcher = nullptr;
    quint64 m_lastToken = 0;   // 已处理的挂载/撤销代次
    QString m_dir;             // 当前实际挂着的目录（本线程私有）
};

UncDirectoryWatcher::UncDirectoryWatcher(QObject *parent)
    : QObject(parent)
    , m_worker(new Worker)
    , m_thread(new QThread)   // 不设 parent：析构里需要能「放弃 join」而不触发二次删除
{
    m_thread->setObjectName(QStringLiteral("uncDirWatch"));
    m_worker->moveToThread(m_thread);
    connect(m_worker, &Worker::watchFinished, this,
            [this](const QString &dirPath, quint64 token, bool ok) {
        // 结果只在 GUI 线程更新缓存；旧代次的迟到结果不改变当前状态。
        if (DirWatchPolicy::acceptResult(token, m_token)) {
            m_watchDir = ok ? dirPath : QString();
        }
        emit watchFinished(dirPath, token, ok);
    });
    connect(m_worker, &Worker::directoryChanged, this,
            &UncDirectoryWatcher::directoryChanged);
    m_thread->start();
}

UncDirectoryWatcher::~UncDirectoryWatcher()
{
    if (!m_thread) {
        return;
    }
    m_thread->quit();
    if (!m_thread->wait(3000)) {
        // 监视线程仍卡在 SMB 调用里：不能 join，也不能删运行中的 QThread。
        // 放弃所有权，让线程随进程结束回收——退出窗口不能被网络 I/O 拖住。
        m_worker = nullptr;
        m_thread = nullptr;
        return;
    }
    // 线程事件循环已停：残留的 deleteLater 不再保证执行，直接删更确定。
    delete m_worker;
    m_worker = nullptr;
    delete m_thread;
    m_thread = nullptr;
}

UncDirectoryWatcher *UncDirectoryWatcher::shared()
{
    // 进程级、故意不 delete：关窗时监视线程可能正卡在 removePaths/addPath，
    // join 会把退出拖住。与 NetworkIo::pool() 同样由进程回收。
    static UncDirectoryWatcher *instance = new UncDirectoryWatcher;
    return instance;
}

quint64 UncDirectoryWatcher::watch(const QString &dirPath)
{
    const quint64 token = ++m_token;
    m_watchDir.clear();   // 换目标期间不再声称挂着旧目录
    const QString copy = dirPath;
    QMetaObject::invokeMethod(m_worker,
                              [worker = m_worker, copy, token]() {
        worker->doWatch(copy, token);
    },
                              Qt::QueuedConnection);
    return token;
}

quint64 UncDirectoryWatcher::stop()
{
    const quint64 token = ++m_token;
    m_watchDir.clear();
    QMetaObject::invokeMethod(m_worker,
                              [worker = m_worker, token]() {
        worker->doStop(token);
    },
                              Qt::QueuedConnection);
    return token;
}

#include "UncDirectoryWatcher.moc"
