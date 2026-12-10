// DecodeLimits 纯逻辑单测（BUG-20261127-02：亿级单色 TIF/BMP 闪退门限）。
// 只验尺寸判定与门限常量：不碰解码器，也不需要样本文件。
#include "DecodeLimits.h"

#include <cstdio>

static int g_failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

int main()
{
    // 1. 日常尺寸一律放行（含单边刚好等于上限、总像素刚好等于上限）
    CHECK(!DecodeLimits::exceeds(QSize(1920, 1080)));
    CHECK(!DecodeLimits::exceeds(QSize(8192, 8192)));
    CHECK(!DecodeLimits::exceeds(QSize(DecodeLimits::kMaxDim, 1000)));
    CHECK(!DecodeLimits::exceeds(QSize(10000, 10000)));   // 1 亿像素，门限内

    // 1b. 长条大图回归（BUG-20261202-05）：长边远超旧 30000 上限，但总像素在门限内，
    //     必须放行——材质库总览拼图、施工图长图、webtoon 长条都属于这一类。
    CHECK(!DecodeLimits::exceeds(QSize(32000, 9038)));    // 2.89 亿，PBRMAX 材质总览拼图
    CHECK(!DecodeLimits::exceeds(QSize(DecodeLimits::kMaxDim, 6866)));  // 449,970,176，压线内
    CHECK(DecodeLimits::exceeds(QSize(DecodeLimits::kMaxDim, 6867)));   // 450,035,712，越界
    CHECK(DecodeLimits::exceeds(QSize(1, 1000000)));      // 极窄病态长条：单边超限，解码前拦下

    // 1c. #76：统一判定 Gate——尺寸门限与 bpp 无关；内存预检只在门限内做，
    //     不会把「超门限」的样本反向放行。
    {
        const DecodeLimits::Gate ok = DecodeLimits::evaluate(QSize(32000, 9038), 7);
        CHECK(!ok.tooLarge);
        CHECK(ok.needBytes == quint64(32000) * quint64(9038) * quint64(7));
        const DecodeLimits::Gate over =
            DecodeLimits::evaluate(QSize(DecodeLimits::kMaxDim, 6867), 10);
        CHECK(over.tooLarge);
        const DecodeLimits::Gate unknown = DecodeLimits::evaluate(QSize(), 7);
        CHECK(!unknown.tooLarge && !unknown.shortMemory);
        CHECK(DecodeLimits::evaluate(QSize(32768, 32768), 1).tooLarge);
    }


    // 1d. bpp = 0 / 负数回退到 4 B/px（RGBA32 口径），不能算出 0 需求把内存预检废掉。
    {
        const DecodeLimits::Gate zero = DecodeLimits::evaluate(QSize(100, 100), 0);
        CHECK(zero.needBytes == quint64(100) * quint64(100) * 4ULL);
        const DecodeLimits::Gate negative = DecodeLimits::evaluate(QSize(100, 100), -7);
        CHECK(negative.needBytes == quint64(100) * quint64(100) * 4ULL);
    }

    // 1e. 确定性触发「门限内但内存不够」：尺寸合法（16 MP < kMaxPixels），bpp 极大。
    //     任何机器的可用物理内存都撑不住 16 MP × 10 亿字节，判定必须稳定。
    {
        const DecodeLimits::Gate shortMem =
            DecodeLimits::evaluate(QSize(4096, 4096), 1000000000);
        CHECK(!shortMem.tooLarge);
        CHECK(shortMem.shortMemory);
        CHECK(shortMem.needBytes > shortMem.availBytes);
        // 同一尺寸、正常 bpp 时不能误报内存不足。
        CHECK(!DecodeLimits::evaluate(QSize(4096, 4096), 3).shortMemory);
    }


    // 2. 超出 4.5 亿像素门限的样本必须被拦下（单边不超限，只靠总像素门限命中）
    CHECK(DecodeLimits::exceeds(QSize(32768, 32768)));    // 10.7 亿像素
    CHECK(DecodeLimits::exceeds(QSize(30000, 20000)));    // 6 亿像素，两边都在 kMaxDim 内
    CHECK(DecodeLimits::exceeds(QSize(DecodeLimits::kMaxDim + 1, 100)));   // 单边超限
    CHECK(DecodeLimits::exceeds(QSize(100, DecodeLimits::kMaxDim + 1)));   // 单边超限（另一轴）

    // 3. 单边压线但总像素超限 → 仍然拦下（两个门限任一命中即拦）
    CHECK(DecodeLimits::exceeds(QSize(DecodeLimits::kMaxDim, 20000)));

    // 4. 尺寸未知不判死：读不到头交给解码器给结论
    CHECK(!DecodeLimits::exceeds(QSize()));
    CHECK(!DecodeLimits::exceeds(QSize(0, 0)));
    CHECK(!DecodeLimits::exceeds(QSize(-1, -1)));

    // 4b. K2③：瓦片管线门限与整图门限解耦——12 亿像素的条带 TIFF 必须能开瓦片，
    //     而同一尺寸在整图门限下必须被拦（这两条同时成立才说明两套门限确实分开）。
    CHECK(!DecodeLimits::exceedsTilePipeline(QSize(40000, 30131)));   // 12.05 亿像素
    CHECK(DecodeLimits::exceeds(QSize(40000, 30131)));
    CHECK(DecodeLimits::exceedsTilePipeline(QSize(DecodeLimits::kMaxTileDim,
                                                  DecodeLimits::kMaxTileDim)));  // 687 亿像素，超总像素上限
    CHECK(DecodeLimits::exceedsTilePipeline(QSize(DecodeLimits::kMaxTileDim + 1, 100)));
    CHECK(DecodeLimits::exceedsTilePipeline(QSize(100, DecodeLimits::kMaxTileDim + 1)));
    CHECK(DecodeLimits::exceedsTilePipeline(QSize(130000, 130000)));   // 169 亿像素，只靠总像素拦
    CHECK(!DecodeLimits::exceedsTilePipeline(QSize(130000, 120000)));  // 156 亿，压线内
    CHECK(!DecodeLimits::exceedsTilePipeline(QSize()));                // 尺寸未知同样不判死
    CHECK(!DecodeLimits::exceedsTilePipeline(QSize(0, 0)));
    CHECK(!DecodeLimits::exceedsTilePipeline(QSize(-1, -1)));

    // 4c. #38：低色深 BMP（1/4/8-bit）与条带 TIFF 同口径——建层只持一条带，
    //     32768² 1-bit BMP（10.7 亿像素）与 6 亿像素样本必须能进瓦片管线，
    //     同时整图门限仍应把它们拦下（防止回落到整图解码）。
    CHECK(!DecodeLimits::exceedsTilePipeline(QSize(32768, 32768)));
    CHECK(DecodeLimits::exceeds(QSize(32768, 32768)));
    CHECK(!DecodeLimits::exceedsTilePipeline(QSize(30000, 20000)));
    CHECK(DecodeLimits::exceeds(QSize(30000, 20000)));
    // 常量口径：瓦片门限必须比整图门限宽（否则巨图仍开不了）。
    CHECK(DecodeLimits::kMaxTileDim > DecodeLimits::kMaxDim);
    CHECK(DecodeLimits::kMaxTilePixels > DecodeLimits::kMaxPixels);

    // 5. 分配上限必须兜得住门限内的最坏情况：4.5 亿像素 × 32 位/像素（RGBA32，
    //    与 estimateMemory 的 4 B/px 口径一致）
    const quint64 worstBytes = DecodeLimits::kMaxPixels * 4ULL;
    CHECK(quint64(DecodeLimits::kAllocationLimitMb) * 1024ULL * 1024ULL > worstBytes);

    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("decode-limits.pure: all checks passed\n");
    return 0;
}
