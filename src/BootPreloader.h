#pragma once

#include <QImage>
#include <QString>

// 启动预解码（GitHub issue #40）。
//
// 目标：命令行明确传入单张本地图片时，在 MainWindow 构造前就起一次后台解码，
// 和窗口构造 / 首次绘制并行；前台真正请求这张图时若「路径、图源 mtime/size、
// 影响成帧的选项」全部一致，直接复用结果，不再做第二次全量解码。
//
// 边界（本版刻意不做）：
//   · 只覆盖命令行传入的单图；空启动、恢复会话、多文件、包内条目一律不预解码；
//   · RAW / PSD / SVG / 依赖视口尺寸的 WMF/EMF 跳过，交给既有加载路径；
//   · 超 DecodeLimits 门限的文件不预解码（防止后台 OOM），仍走原拒绝路径；
//   · 结果只在 take()/takeBlocking() 时消费一次；过期、选项变化、路径不符、
//     进程退出或等待超时都直接作废，走原路径。
namespace BootPreloader {

// 影响成帧结果的选项快照（与 ImageCache 的 FrameMeta / DisplayFrame 口径一致）。
struct Options
{
    bool imageIcc = false;
    bool hdrTonemap = false;
    float hdrEv = 0.0f;
    bool noRaw = false;
};

// 只在主线程调用（读取 QSettings）。
Options optionsFromConfig();

// 主线程调用；不满足条件时静默空操作。
void start(const QString &path);

// 命中则把结果写进 *out 并消费掉；路径/图源/选项任一不符返回 false（并作废）。
bool take(const QString &path, QImage *out);

// 供解码 worker（非 GUI 线程）使用：同一路径的预解码还在飞时，最多等 timeoutMs。
// 命中返回 true 并消费结果；超时/不符返回 false，调用方走自己的解码路径。
// expected 必须由主线程在提交任务时快照好传入——worker 不读 QSettings。
bool takeBlocking(const QString &path, QImage *out, int timeoutMs,
                  const Options &expected);

// 主线程便利重载：按当前配置快照调用上面的版本。
bool takeBlocking(const QString &path, QImage *out, int timeoutMs);

// 明确放弃这一路预解码（比如 worker 等超时后，晚到的结果必须丢弃）。
void forget(const QString &path);

// 进程退出或明确放弃时调用（测试也用它复位）。
void reset();

} // namespace BootPreloader
