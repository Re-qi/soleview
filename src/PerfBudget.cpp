#include "PerfBudget.h"

namespace PerfBudget {

namespace {
constexpr qint64 kGiB = 1024LL * 1024 * 1024;
}

Profile profileFor(Tier tier)
{
    Profile p;
    p.tier = tier;
    switch (tier) {
    case Tier::Low:
        p.suggestedCacheMb = 192;
        p.wholeImageMaxPixels = 0;   // 超阈值大图一律走低内存单遍流式
        break;
    case Tier::Medium:
        p.suggestedCacheMb = 512;
        p.wholeImageMaxPixels = 100000000ULL;   // 约 400 MB
        break;
    case Tier::High:
        p.suggestedCacheMb = 1536;
        p.wholeImageMaxPixels = 300000000ULL;   // 约 1.2 GB，覆盖 2.89 亿像素材质拼图
        break;
    case Tier::Unlimited:
        p.suggestedCacheMb = 4096;
        p.wholeImageMaxPixels = kHardMaxPixels;  // 约 1.8 GB，解除软件档位水位限制
        break;
    }
    return p;
}

Tier autoTierFor(qint64 totalPhysBytes)
{
    // 阈值与 MemoryBudgetLedger::limitsFor 同口径：Windows 会为显卡/BIOS 保留一部分
    // 物理内存，按「实际报值」留余量，否则 32 GB 机会掉进中档、8 GB 机会掉进低档。
    if (totalPhysBytes < 7 * kGiB) {
        return Tier::Low;
    }
    if (totalPhysBytes < 28 * kGiB) {
        return Tier::Medium;
    }
    return Tier::High;
}

qint64 wholeImageBytes(const QSize &src)
{
    if (src.width() <= 0 || src.height() <= 0) {
        return 0;
    }
    return qint64(src.width()) * qint64(src.height()) * 4;
}

bool wholeImageAllowed(const Profile &profile, const QSize &src, qint64 availPhysBytes)
{
    if (profile.wholeImageMaxPixels == 0 || src.width() <= 0 || src.height() <= 0) {
        return false;
    }
    const quint64 pixels = quint64(src.width()) * quint64(src.height());
    // 硬极限优先：超 4.5 亿像素连无限制档也不允许，QImage 自身就装不下。
    if (pixels > kHardMaxPixels || pixels > profile.wholeImageMaxPixels) {
        return false;
    }
    if (availPhysBytes > 0) {
        // 用当前可用内存而不是总内存：别的进程占着的内存换页起来一样会冻机。
        // 比较的是「真实峰值」（QImage + 画布 QPixmap 两份），不是单张位图的字节数。
        const double peak = double(wholeImageBytes(src)) * (double(kPeakBytesPerPixel) / 4.0);
        if (peak > double(availPhysBytes) * kAvailPhysRatio) {
            return false;
        }
    }
    return true;
}

} // namespace PerfBudget
