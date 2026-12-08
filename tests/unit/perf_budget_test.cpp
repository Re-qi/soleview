// #96：四档性能预算与冷开整图直出闸门（纯函数，不碰 QWidget / QSettings）。
//
// 覆盖：
//   1) 四档的建议缓存上限与整图直出像素梯度（低 0 / 中 1 亿 / 高 3 亿 / 无限制 4.5 亿）；
//   2) 自动落档按物理内存（<7 / 7~28 / ≥28 GiB），无限制档永不自动选中；
//   3) 物理安全兜底：超硬极限、超档位上限、真实峰值（8 B/px）超可用内存 60%
//      一律回落单遍流式；
//   4) 取不到可用内存读数时不得因此把整图直出全关掉。

#include "PerfBudget.h"

#include <QSize>

#include <cstdio>

static int g_failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

namespace {

constexpr qint64 kGiB = qint64(1) << 30;

void testProfiles()
{
    const PerfBudget::Profile low = PerfBudget::profileFor(PerfBudget::Tier::Low);
    CHECK(low.suggestedCacheMb == 192);
    CHECK(low.wholeImageMaxPixels == 0);   // 低档一律单遍流式

    const PerfBudget::Profile mid = PerfBudget::profileFor(PerfBudget::Tier::Medium);
    CHECK(mid.suggestedCacheMb == 512);
    CHECK(mid.wholeImageMaxPixels == 100000000ULL);

    const PerfBudget::Profile high = PerfBudget::profileFor(PerfBudget::Tier::High);
    CHECK(high.suggestedCacheMb == 1536);
    CHECK(high.wholeImageMaxPixels == 300000000ULL);

    const PerfBudget::Profile un = PerfBudget::profileFor(PerfBudget::Tier::Unlimited);
    CHECK(un.suggestedCacheMb == 4096);
    CHECK(un.wholeImageMaxPixels == PerfBudget::kHardMaxPixels);
}

void testAutoTier()
{
    CHECK(PerfBudget::autoTierFor(4 * kGiB) == PerfBudget::Tier::Low);
    CHECK(PerfBudget::autoTierFor(7 * kGiB - 1) == PerfBudget::Tier::Low);
    CHECK(PerfBudget::autoTierFor(7 * kGiB) == PerfBudget::Tier::Medium);
    // Windows 实际报值比标称略低：8 GB 机报 ~7.4 GiB、32 GB 机报 ~31.7 GiB，
    // 两者都必须落在各自档位里，不能被保留内存挤到下一档。
    CHECK(PerfBudget::autoTierFor(qint64(7.4 * double(kGiB))) == PerfBudget::Tier::Medium);
    CHECK(PerfBudget::autoTierFor(28 * kGiB - 1) == PerfBudget::Tier::Medium);
    CHECK(PerfBudget::autoTierFor(qint64(31.7 * double(kGiB))) == PerfBudget::Tier::High);
    CHECK(PerfBudget::autoTierFor(64 * kGiB) == PerfBudget::Tier::High);
}

void testWholeImageGate()
{
    const PerfBudget::Profile mid = PerfBudget::profileFor(PerfBudget::Tier::Medium);
    const PerfBudget::Profile high = PerfBudget::profileFor(PerfBudget::Tier::High);
    const PerfBudget::Profile un = PerfBudget::profileFor(PerfBudget::Tier::Unlimited);
    const PerfBudget::Profile low = PerfBudget::profileFor(PerfBudget::Tier::Low);

    // 低档：任何尺寸都不直出。
    CHECK(!PerfBudget::wholeImageAllowed(low, QSize(100, 100), 64 * kGiB));

    // 中档：1 亿像素以内放行，超过就回落。
    CHECK(PerfBudget::wholeImageAllowed(mid, QSize(10000, 10000), 64 * kGiB));
    CHECK(!PerfBudget::wholeImageAllowed(mid, QSize(10001, 10000), 64 * kGiB));

    // 高档覆盖 2.89 亿像素材质拼图（24000×12000 = 2.88 亿）。
    CHECK(PerfBudget::wholeImageAllowed(high, QSize(24000, 12000), 64 * kGiB));
    CHECK(!PerfBudget::wholeImageAllowed(high, QSize(20000, 16000), 64 * kGiB));   // 3.2 亿

    // 硬极限：无限制档也不能越过 4.5 亿像素（QImage 2 GiB 装不下）。
    CHECK(PerfBudget::wholeImageAllowed(un, QSize(30000, 15000), 64 * kGiB));   // 4.5 亿
    CHECK(!PerfBudget::wholeImageAllowed(un, QSize(30000, 15001), 64 * kGiB));

    // 可用内存兜底：真实峰值（QImage + 画布 QPixmap 两份 = 8 B/px）超过可用物理
    // 内存 60% 就回落，不报错拒开。
    const QSize src(10000, 10000);   // 1 亿像素 × 4 B/px = 4 亿字节；峰值 8 亿字节
    CHECK(PerfBudget::wholeImageBytes(src) == 400000000LL);
    CHECK(PerfBudget::kPeakBytesPerPixel == 8);
    CHECK(PerfBudget::kAvailPhysRatio == 0.6);
    // 60% 门槛：峰值 8e8 字节，需要 8e8 / 0.6 ≈ 1.27 GiB 可用内存才放行。
    CHECK(PerfBudget::wholeImageAllowed(mid, src, 1400LL * 1024 * 1024));    // 60% ≈ 840 MiB > 763
    CHECK(!PerfBudget::wholeImageAllowed(mid, src, 1200LL * 1024 * 1024));   // 60% ≈ 720 MiB < 763
    // 单份位图口径（4 B/px、80%）会误放行这两个值——正是这条回归要挡住的口子。
    CHECK(!PerfBudget::wholeImageAllowed(mid, src, 600LL * 1024 * 1024));
    CHECK(!PerfBudget::wholeImageAllowed(mid, src, 400LL * 1024 * 1024));

    // 取不到可用内存读数（0）时只按硬极限与档位判，不得因此全关。
    CHECK(PerfBudget::wholeImageAllowed(mid, src, 0));
    CHECK(!PerfBudget::wholeImageAllowed(mid, QSize(10001, 10000), 0));

    // 无效尺寸一律不直出。
    CHECK(!PerfBudget::wholeImageAllowed(un, QSize(0, 100), 64 * kGiB));
    CHECK(!PerfBudget::wholeImageAllowed(un, QSize(-1, 100), 64 * kGiB));
    CHECK(PerfBudget::wholeImageBytes(QSize(0, 0)) == 0);
}

} // namespace

int main()
{
    testProfiles();
    testAutoTier();
    testWholeImageGate();
    if (g_failures == 0) {
        std::printf("perfbudget.pure: PASS\n");
        return 0;
    }
    std::printf("perfbudget.pure: FAIL (%d)\n", g_failures);
    return 1;
}
