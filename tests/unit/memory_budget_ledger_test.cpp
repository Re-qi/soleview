// S2.5 调度大脑：MemoryBudgetLedger 三档内存账本纯逻辑单测。
// 只测选档、在飞预留、越档位总水位淘汰与释放，不碰线程/解码器。

#include "MemoryBudgetLedger.h"

#include <cstdio>
#include <functional>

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
constexpr qint64 kMiB = qint64(1) << 20;
} // namespace

int main()
{
    // 1. 三档选档（§4.4 表格，阈值留硬件保留余量：<7GiB 低档 / <28GiB 中档 / ≥28GiB 高档）。
    {
        const auto low = MemoryBudgetLedger::limitsFor(4 * kGiB);
        CHECK(low.mainCacheBytes == 192 * kMiB);
        CHECK(low.thumbCacheBytes == 32 * kMiB);
        CHECK(low.inFlightBytes == 192 * kMiB);
        CHECK(low.lookahead == 1);

        const auto mid = MemoryBudgetLedger::limitsFor(16 * kGiB);
        CHECK(mid.mainCacheBytes == 512 * kMiB);
        CHECK(mid.thumbCacheBytes == 64 * kMiB);
        CHECK(mid.inFlightBytes == 512 * kMiB);
        CHECK(mid.lookahead == 2);

        const auto high = MemoryBudgetLedger::limitsFor(64 * kGiB);
        CHECK(high.mainCacheBytes == 1536 * kMiB);
        CHECK(high.thumbCacheBytes == 128 * kMiB);
        CHECK(high.inFlightBytes == 1024 * kMiB);
        CHECK(high.lookahead == 3);

        // 硬件保留余量边界：7 GiB / 28 GiB 是分档线。
        CHECK(MemoryBudgetLedger::limitsFor(7 * kGiB - 1).mainCacheBytes == 192 * kMiB);
        CHECK(MemoryBudgetLedger::limitsFor(7 * kGiB).mainCacheBytes == 512 * kMiB);
        CHECK(MemoryBudgetLedger::limitsFor(28 * kGiB - 1).mainCacheBytes == 512 * kMiB);
        CHECK(MemoryBudgetLedger::limitsFor(28 * kGiB).mainCacheBytes == 1536 * kMiB);

        // 真实 8 GiB 机报 ~7.4 GiB → 应落中档而非低档；真实 32 GiB 机报 ~31.84 GiB → 高档。
        CHECK(MemoryBudgetLedger::limitsFor(7578 * kMiB).mainCacheBytes == 512 * kMiB);
        CHECK(MemoryBudgetLedger::limitsFor(32604 * kMiB).mainCacheBytes == 1536 * kMiB);
    }

    // 2. 预留与释放：累计正确，释放多于预留也不为负。
    {
        MemoryBudgetLedger ledger;
        ledger.configure(16 * kGiB);
        CHECK(ledger.inFlightBytes() == 0);

        CHECK(ledger.reserveInFlight(100 * kMiB));
        CHECK(ledger.inFlightBytes() == 100 * kMiB);

        ledger.releaseInFlight(40 * kMiB);
        CHECK(ledger.inFlightBytes() == 60 * kMiB);

        ledger.releaseInFlight(60 * kMiB);
        CHECK(ledger.inFlightBytes() == 0);
        CHECK(ledger.underflowCount() == 0);   // #78：正常归还不得记下溢
    }

    // 2b. #78 下溢可见：释放多于持有 → 水位钳到 0，且计数 +1（#75 的「只释放一次」
    //     从此可自动取证，不再依赖人工走码）。
    {
        MemoryBudgetLedger ledger;
        ledger.configure(16 * kGiB);
        CHECK(ledger.reserveInFlight(100 * kMiB));
        ledger.releaseInFlight(100 * kMiB);
        CHECK(ledger.inFlightBytes() == 0);
        CHECK(ledger.underflowCount() == 0);

        ledger.releaseInFlight(100 * kMiB);   // 重复释放
        CHECK(ledger.inFlightBytes() == 0);   // 不为负
        CHECK(ledger.underflowCount() == 1);

        ledger.releaseInFlight(1);            // 再释放一次也是下溢
        CHECK(ledger.underflowCount() == 2);

        // 下溢后重新预留仍正常累加，计数不参与水位计算。
        CHECK(ledger.reserveInFlight(50 * kMiB));
        CHECK(ledger.inFlightBytes() == 50 * kMiB);
        CHECK(ledger.underflowCount() == 2);
    }

    // 3. 总水位内直接放行，不触发淘汰器。
    //    低档总水位 = 192 + 32 + 192 = 416 MiB；主缓存 100 MiB + 在飞 200 MiB = 300 ≤ 416。
    {
        MemoryBudgetLedger ledger;
        ledger.configure(4 * kGiB);
        ledger.setMainCacheBytes(100 * kMiB);
        int evictCalls = 0;
        ledger.setEvictor([&](qint64) -> qint64 { ++evictCalls; return 0; });

        CHECK(ledger.reserveInFlight(200 * kMiB));
        CHECK(evictCalls == 0);
        CHECK(ledger.inFlightBytes() == 200 * kMiB);
    }

    // 4. 越总水位 → 先淘汰；淘汰腾出足够空间后放行。
    //    主缓存 350 MiB + 在飞 100 MiB = 450 > 416；淘汰 50 MiB 后 300 + 100 = 400 ≤ 416。
    {
        MemoryBudgetLedger ledger;
        ledger.configure(4 * kGiB);
        ledger.setMainCacheBytes(350 * kMiB);
        int evictCalls = 0;
        ledger.setEvictor([&](qint64 need) -> qint64 {
            ++evictCalls;
            CHECK(need > 0);
            // 模拟淘汰 50 MiB 主帧缓存：回填账本（setMainCacheBytes 内部有锁，
            // reserveInFlight 调用 evictor 时已释放锁，不会死锁）。
            ledger.setMainCacheBytes(300 * kMiB);
            return 50 * kMiB;
        });

        CHECK(ledger.reserveInFlight(100 * kMiB));
        CHECK(evictCalls == 1);
        CHECK(ledger.inFlightBytes() == 100 * kMiB);
    }

    // 5. 越总水位 → 淘汰后仍放不下 → 友好拒绝。
    //    主缓存 350 MiB，淘汰器不腾空间（返回 0），350 + 100 = 450 > 416 → false。
    {
        MemoryBudgetLedger ledger;
        ledger.configure(4 * kGiB);
        ledger.setMainCacheBytes(350 * kMiB);
        int evictCalls = 0;
        ledger.setEvictor([&](qint64) -> qint64 { ++evictCalls; return 0; });

        CHECK(!ledger.reserveInFlight(100 * kMiB));
        CHECK(evictCalls == 1);
        CHECK(ledger.inFlightBytes() == 0);   // 未预留成功，不累计
    }

    // 6. overBudget：越过档位总水位即真（缓存/显存回填可直接推越水位）。
    {
        MemoryBudgetLedger ledger;
        ledger.configure(4 * kGiB);   // 总水位 416 MiB
        ledger.setMainCacheBytes(400 * kMiB);
        CHECK(!ledger.overBudget());

        ledger.setMainCacheBytes(420 * kMiB);   // 420 > 416
        CHECK(ledger.overBudget());

        ledger.setMainCacheBytes(400 * kMiB);
        ledger.addGpuBytes(32 * kMiB);          // 400 + 32 = 432 > 416
        CHECK(ledger.overBudget());

        ledger.subGpuBytes(32 * kMiB);
        CHECK(!ledger.overBudget());
    }

    if (g_failures == 0) {
        std::printf("memorybudget.pure: PASS\n");
        return 0;
    }
    std::printf("memorybudget.pure: FAIL (%d)\n", g_failures);
    return 1;
}
