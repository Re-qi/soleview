#pragma once

// 打开图片/目录分段耗时探针（验收专用，默认零开销）。
// 开启：设置环境变量 SOLEVIEW_PERF_LOG=<日志路径>（兼容 QUIKVIEW_PERF_LOG）。
// 每次打点追加一行：seq,stage,elapsed_us,detail（seq=-1 为应用启动）
//   - 只在本文件内用 C 标准库 fputs 与 QElapsedTimer，不触碰 QSettings、
//     信号和样式，避免探针本身污染被测路径；未开启时每个函数首个判断即返回。
//   - 外部脚本按 seq 归组，算「点击 → 首帧」「扫描/排序/胶片栏/解码」分段。
//   - 首帧判定：begin() 时置 pendingPaint；ImageCanvas 首帧 paintEvent 消费。
//
// S0 线程安全（Issue #60）：
//   - seq / pendingPaint / imageShown 全部 std::atomic：GUI 线程 begin()、
//     解码 worker 打点、画布首帧 paint 可能并发读写，普通 static 会漂号。
//   - mark() 的整行 fprintf + fflush 用 std::mutex 串行（worker 与 GUI 线程
//     会同时写同一文件）；未开启 SOLEVIEW_PERF_LOG 时在加锁前就返回。
//   - worker 不得再调 currentSeq() 取号：由 GUI 线程提交任务时捕获 seq 传入。
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>

#include <QByteArray>
#include <QElapsedTimer>
#include <QString>

namespace PerfProbe {

inline FILE *file()
{
    // 函数内静态量初始化由 C++11 保证线程安全：并发首调也只尝试打开一次。
    static FILE *const f = [] {
        const char *p = std::getenv("SOLEVIEW_PERF_LOG");
        if (!p || !*p)
            p = std::getenv("QUIKVIEW_PERF_LOG");
        return (p && *p) ? std::fopen(p, "a") : nullptr;
    }();
    return f;
}

// 全进程单调起点；第一次打点时 lazily 启动（静态初始化同样线程安全）。
inline qint64 originUs()
{
    static const QElapsedTimer t = [] {
        QElapsedTimer x;
        x.start();
        return x;
    }();
    return t.nsecsElapsed() / 1000;
}

inline constexpr int StartupSequence = -1;

// 可选实时接收器（图片信息 HUD「性能」页，Issue #67）：与文件日志互不影响。
// 未安装时 mark() 只走原来的文件分支；安装后即使没开 SOLEVIEW_PERF_LOG 也会
// 计算一次单调时间（微秒）并回调。回调在打点线程同步执行，必须自己短小加锁。
using Recorder = void (*)(int seq, const char *stage, const char *detail, qint64 us);

inline Recorder &recorderRef()
{
    static Recorder r = nullptr;
    return r;
}

inline Recorder recorder()
{
    return recorderRef();
}

inline void setRecorder(Recorder r)
{
    recorderRef() = r;
}

inline void mark(int seq, const char *stage, const char *detail)
{
    FILE *f = file();
    const Recorder rec = recorder();
    if ((!f && !rec) || seq == 0)
        return;   // 未开日志且无实时接收器：首判即返回，不加锁、不取时
    const qint64 us = originUs();
    if (rec) {
        rec(seq, stage, detail, us);
    }
    if (!f) {
        return;
    }
    // 多线程同时打点：整行写入必须串行，否则 CSV 会出现半行/串行。
    static std::mutex writeMutex;
    const std::lock_guard<std::mutex> lock(writeMutex);
    std::fprintf(f, "%d,%s,%lld,%s\n", seq, stage,
                 static_cast<long long>(us), detail ? detail : "");
    std::fflush(f);
}

inline bool enabled()
{
    return file() != nullptr;
}

inline std::atomic<int> &seqRef()
{
    static std::atomic<int> s{0};
    return s;
}

inline int currentSeq()
{
    return seqRef().load(std::memory_order_acquire);
}

inline std::atomic<bool> &pendingPaintRef()
{
    static std::atomic<bool> p{false};
    return p;
}

inline std::atomic<bool> &imageShownRef()
{
    static std::atomic<bool> s{false};
    return s;
}

// begin() 时锁定本次流程的序号：paint 可能晚于下一次 begin 才到，
// 用「当前 seq」记 first-paint 会把上一张的首帧记到新一张头上。
inline std::atomic<int> &pendingPaintSeqRef()
{
    static std::atomic<int> q{0};
    return q;
}

// 一次打开流程的起点。trigger: file=folder/…；detail 建议带文件名（可为空）。
inline int begin(const char *trigger, const char *detail)
{
    const int s = seqRef().fetch_add(1, std::memory_order_acq_rel) + 1;
    // 先作废旧页的待定首帧，再换成本次序号，避免半更新状态被 paint 消费。
    pendingPaintRef().store(false, std::memory_order_release);
    imageShownRef().store(false, std::memory_order_release);
    pendingPaintSeqRef().store(s, std::memory_order_release);
    pendingPaintRef().store(true, std::memory_order_release);
    mark(s, "open", trigger);
    if (detail)
        mark(s, "trigger-detail", detail);
    return s;
}

// 图片已经 setPixmap 到画布：此后发生的 paint 才是「图片首帧」。
inline void markImageShown()
{
    imageShownRef().store(true, std::memory_order_release);
}

// ImageCanvas 首帧 paint 时调用；同一 seq 只记一次，且必须在图片上屏之后。
inline void firstPaint()
{
    if (!pendingPaintRef().load(std::memory_order_acquire)
        || !imageShownRef().load(std::memory_order_acquire)) {
        return;
    }
    // 抢占消费权：并发 paint（多画布/重入）也只落一行。
    if (!pendingPaintRef().exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    mark(pendingPaintSeqRef().load(std::memory_order_acquire), "first-paint", "");
}

} // namespace PerfProbe