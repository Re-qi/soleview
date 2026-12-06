#pragma once

// #25 K2b：流式建层（PNG/JPEG/BMP）。一次解码同时产出全览与多级瓦片，不整图驻留。
//
// 入口只有一个：build()。失败原因写 err（"not-eligible" / "budget" / "cancelled" /
// 具体 IO 错误）。已完整建好的图直接返回 true（命中），不重复解码。
// 线程契约：在后台车道调用；内部会 reserveInFlight 并在所有出口释放。
//
// useIcc：当前「使用 ICC」开关。带非 sRGB ICC 的 JPEG 只有开启时才进瓦片并逐带
// 转 sRGB；关闭时 probe 直接回落整图（避免误命中转换过的瓦片缓存）。PNG 第一刀
// 的 !hasIcc 规则不随它变化。

#include "TileStore.h"

#include <QImage>
#include <QSize>
#include <QString>

#include <atomic>
#include <functional>

namespace TileBuilder {

// 建层过程中最多保留的层数（L0 + 5 级降采样，最小边到 ~350px 停）。
constexpr int kMaxLevels = 6;

// K3 T2/T4：overview 生产回传 seam。在 worker 线程被调用一次，回调运行在 Heavy
// 车道；只允许用 QImage（隐式共享、只读安全）做 queued 回投，禁止触碰 QWidget。
// 默认空 std::function，零开销；setTestHook 仅供 QA 确定性测试，不进生产路径。
using OverviewHandler = std::function<void(const QImage &)>;

// previewSize：调用时视口尺寸（可选）。条带 TIFF 冷 miss 的首帧预览按它限制长边，
// 空则按默认 1024；只影响早帧预览，不影响随后同一遍全量建层与缓存格式。

bool build(const QString &path, const std::atomic<bool> *cancel = nullptr,
           QString *err = nullptr, OverviewHandler onOverview = {},
           bool useIcc = true, const QSize &previewSize = QSize());

// 纯函数：按源尺寸算层数（最小边缩到 ~350px 即停，至少 1 层）。
int levelCountFor(const QSize &source);

// 纯函数（单测用）：32000×9038 → 6 层，各层最小边 9038/4519/2260/1130/565/283。
QSize levelSize(const QSize &source, int level);

// 单图落盘上限 = min(1 GiB, max(3×源文件字节, 4×像素))（M1 拍板 A）。
// 4×像素是「3 B/px 全金字塔不压缩」的原始上界；高压缩源（JPEG）不再被 3× 截断。
// 小图（源 < 8 MiB）与源文件字节不可知时返回 0 = 不设限。
qint64 perImageCapBytes(qint64 sourceBytes, const QSize &sourceSize);

// 仅供测试：把单图上限强制压到指定值（0 = 恢复按源文件计算）。不进 UI/配置。
void setTestPerImageCapBytes(qint64 capBytes);

// 仅供测试：让首遍 overview 解码确定性失败（空串恢复默认）。用于验证
// 「首遍非取消失败的 RGBA 必须安全回落整图，绝不按未验通道落盘」。不进 UI/配置。
void setTestFirstPassError(const QString &error);

// 超限截断：按数值顺序从末尾丢 L0 行目录，更新 manifest 的 l0Complete / rowsDoneL0 / bytes。
// build() 内部调用；单测用合成目录直接覆盖 >100 行的字典序陷阱。
bool enforceImageCap(const TileStore::Key &key, qint64 capBytes,
                     TileStore::Manifest *m, const QSize &source);

// 仅供测试的确定性屏障钩子：在「已取跨进程锁 + 双重检查未命中」之后调用一次。
// 传入空 std::function 即恢复默认（空实现、零开销）；不进 UI / 设置页，不走环境变量。
void setTestHook(std::function<void()> hook);

} // namespace TileBuilder
