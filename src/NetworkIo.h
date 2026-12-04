#pragma once

#include <QThreadPool>

// #53：网络元数据 I/O 的独立小池（固定 2 线程）。
//
// 为什么不用 DecodeService：前台车道只有 2 个名额，两个卡在 SMB 超时里的 UNC
// 探测会把本地开图/翻页的索引与解码一起排队拖住。网络任务是纯阻塞 I/O，用独立的
// 固定池既不占前台名额，也不会按请求无限开线程；池是进程级单例、不参与析构，
// 避免晚于 QApplication 销毁时的线程告警。
namespace NetworkIo {

QThreadPool *pool();

}   // namespace NetworkIo
