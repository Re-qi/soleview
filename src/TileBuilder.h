#pragma once

// #25 K2b：PNG 流式建层。一次 inflate 同时产出全览与多级瓦片，不整图驻留。
//
// 入口只有一个：build()。失败原因写 err（"not-eligible" / "budget" / "cancelled" /
// 具体 IO 错误）。已完整建好的图直接返回 true（命中），不重复解码。
// 线程契约：在后台车道调用；内部会 reserveInFlight 并在所有出口释放。

#include <QSize>
#include <QString>

#include <atomic>

namespace TileBuilder {

// 建层过程中最多保留的层数（L0 + 5 级降采样，最小边到 ~350px 停）。
constexpr int kMaxLevels = 6;

bool build(const QString &path, const std::atomic<bool> *cancel = nullptr,
           QString *err = nullptr);

// 纯函数：按源尺寸算层数（最小边缩到 ~350px 即停，至少 1 层）。
int levelCountFor(const QSize &source);

// 纯函数（单测用）：32000×9038 → 6 层，各层最小边 9038/4519/2260/1130/565/283。
QSize levelSize(const QSize &source, int level);

} // namespace TileBuilder
