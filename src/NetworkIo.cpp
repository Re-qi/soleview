#include "NetworkIo.h"

#include <QString>

namespace NetworkIo {

QThreadPool *pool()
{
    static QThreadPool *instance = [] {
        auto *p = new QThreadPool;   // 进程级：不 delete，避免静态析构与 Qt 线程清理抢跑
        p->setMaxThreadCount(2);
        p->setObjectName(QStringLiteral("networkIoPool"));
        return p;
    }();
    return instance;
}

}   // namespace NetworkIo
