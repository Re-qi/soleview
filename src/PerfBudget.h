#pragma once

// #96：四档「性能预算」与超大图冷开的整图直出闸门。
//
// 与 MemoryBudgetLedger 的三档自动水位是两件事：账本按物理内存自动选水位、
// 只管「在飞预留」；这里给用户一个显式档位，决定两件用户可感知的事：
//   1) 「缓存大小」的建议上限（切档时写进设置页的数值框，手改后以手改值为准）；
//   2) 冷开时允不允许把整图解进内存 1:1 直出（超限一律走单遍流式）。
//
// 全部是纯函数，不碰 QWidget / QSettings，便于单测。

#include <QSize>
#include <QtGlobal>

namespace PerfBudget {

enum class Tier {
    Low = 0,          // 缓存 192 MB；整图直出关闭，一律单遍流式
    Medium = 1,       // 缓存 512 MB；整图直出 ≤ 1 亿像素（约 400 MB）
    High = 2,         // 缓存 1536 MB；整图直出 ≤ 3 亿像素（约 1.2 GB）
    Unlimited = 3     // 缓存 4096 MB；整图直出 ≤ 4.5 亿像素（QImage 2 GiB 硬极限）
};

struct Profile
{
    Tier tier = Tier::Medium;
    int suggestedCacheMb = 512;
    quint64 wholeImageMaxPixels = 0;
};

// 纯函数：档位 → 建议缓存上限与整图直出像素上限。
Profile profileFor(Tier tier);

// 纯函数：首次默认档位，按本机物理内存自动落档（<7 / 7~28 / ≥28 GiB）。
// 无限制档永不自动选中——它要用户自己拍板。
Tier autoTierFor(qint64 totalPhysBytes);

// 物理安全兜底（含无限制档）：整图估算超过 QImage 2 GiB 硬极限（> 4.5 亿像素）
// 或「真实峰值」超过当前可用物理内存的安全占比时返回 false，调用方必须无缝回落
// 单遍流式，绝不报错拒开、绝不 OOM 换页冻机。
//
// 真实峰值按 wholeImageBytes() 的 kPeakBytesPerPixel 倍算，不是单张 QImage 的字节数：
// 整图直出之后 showImage 会把同一份像素再转成 QPixmap 上屏（ImageCanvas 持第二份），
// 32000×9038 的 1.16 GB 位图在屏上实际占 ~2.3 GB。安全占比与 DecodeLimits::estimateMemory
// 同口径（60%），避免这里放行、那里拒绝的两套门槛。
//
// availPhysBytes <= 0 表示取不到可用内存读数：按「只有超硬极限才拒」处理，
// 不因为读不到读数就把整图直出全关掉。
bool wholeImageAllowed(const Profile &profile, const QSize &src, qint64 availPhysBytes);

// 整图直出的内存估算（QImage RGB32/ARGB32 均为 4 B/px）。
qint64 wholeImageBytes(const QSize &src);

// 整图直出的真实峰值倍数：1 份 QImage + 1 份画布 QPixmap。
constexpr int kPeakBytesPerPixel = 8;

// QImage 2 GiB 硬极限对应的像素数（4 B/px → 4.5 亿像素）。
constexpr quint64 kHardMaxPixels = 450000000ULL;

// 可用物理内存占比上限，与 DecodeLimits::estimateMemory 的 6/10 同口径。
constexpr double kAvailPhysRatio = 0.6;

} // namespace PerfBudget
