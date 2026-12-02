#pragma once

// 大图降采样层的磁盘缓存（#74 / 上游 #25 阶段一）。
//
// 背景：PNG 的 IDAT 是连续压缩流，要出全览就必须把 152 MB 全量 inflate 一遍，
// 32000×9038 的地板约 3.1 s。这个成本每次打开都要付一次，而同一张素材用户一天
// 可能开十几次。把解好的降采样层留在磁盘上，二次打开直接读，才是 100 ms 级。
//
// 只缓存「能代表整图」的一个层（长边 ≤ 8192），不做全分辨率瓦片：
//   * 首屏：层按视口缩放上屏，清晰度与当前全览路径一致；
//   * 放大到 100%：仍由全分辨率解码补细节（#73 的两段式），本模块不接管。
// 全分辨率瓦片属于 #25 阶段二，需要动画布，不在本模块范围内。
//
// 缓存键 = 路径 + 文件字节数 + mtime，任一变化即失效（文件被替换不会读到旧层）。
// 目录默认在用户缓存目录下，可用 SOLEVIEW_CACHE_DIR 覆盖（测试用）。

#include <QImage>
#include <QSize>
#include <QString>

namespace OverviewCache {

// 单层长边的上限。再大对首屏没有收益，只是让缓存文件和读取时间翻倍。
constexpr int kMaxLevelDim = 8192;

// 缓存目录（不存在时按需创建）。SOLEVIEW_CACHE_DIR 优先，测试据此隔离。
QString cacheDir();

// 该图片的缓存文件路径；路径不可缓存（非 PNG / 无 stat）时返回空。
QString levelFile(const QString &path);

// 读缓存层。命中返回非空图，并在 srcOut 里给出源图尺寸。
// 文件缺失 / 损坏一律返回空图（损坏的同时删掉，避免每次都白读）。
QImage load(const QString &path, const QSize &viewport, QSize *srcOut = nullptr);

// 写缓存层。level 是**未做 ICC/tone map 的原始解码结果**（全览图本身），
// sourceSize 是源图尺寸——全览只有视口那么大，不记源尺寸就不知道它是降采样版。
// 长边超过 kMaxLevelDim 时先等比缩放。写临时文件再改名，避免半截文件被读到。
// 返回 true 表示落盘成功（失败只影响下次打开速度，不影响任何显示结果）。
bool store(const QString &path, const QImage &level, const QSize &sourceSize);

// 总量超预算时按最久未访问淘汰。budgetBytes 默认 512 MB。
void trimBudget(qint64 budgetBytes = 512LL * 1024 * 1024);

// 当前缓存占用（字节）。设置页展示用。
qint64 totalBytes();

// 清空（设置页「清缓存」与测试用）。
void clear();

}   // namespace OverviewCache
