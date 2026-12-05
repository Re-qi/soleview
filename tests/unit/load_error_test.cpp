// #53：解码失败「无类别」兜底的回归。
// 规则：本地路径才按魔数补判（probe 要 open 文件）；UNC 路径保持通用解码错误——
// 路径是网络盘本身不能推出「共享不可达」，也不能为了补文案再 open 一次。
#include "LoadError.h"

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
    // 1) UNC + 无类别：不得推出任何具体类别（尤其不能变成网络错误），
    //    且探测函数一次都不能被调用（= GUI 线程不会去 open 网络文件）。
    {
        int probeCalls = 0;
        const LoadErrorCategory cat = LoadError::classifyUnknown(
            QStringLiteral("//server/share/x.png"), LoadErrorCategory::None,
            [&probeCalls]() { ++probeCalls; return LoadErrorCategory::Corrupt; });
        CHECK(cat == LoadErrorCategory::None);
        CHECK(cat != LoadErrorCategory::Corrupt);
        CHECK(cat != LoadErrorCategory::Unsupported);
        CHECK(cat != LoadErrorCategory::TooLarge);
        CHECK(probeCalls == 0);
    }

    // 2) UNC + 已知类别：原样保留，也不探测。
    {
        int probeCalls = 0;
        CHECK(LoadError::classifyUnknown(QStringLiteral("\\\\server\\share\\x.png"),
                                         LoadErrorCategory::Corrupt,
                                         [&probeCalls]() { ++probeCalls; return LoadErrorCategory::None; })
              == LoadErrorCategory::Corrupt);
        CHECK(probeCalls == 0);
    }

    // 3) 本地 + 无类别：照旧补判，行为不变。
    {
        int probeCalls = 0;
        CHECK(LoadError::classifyUnknown(QStringLiteral("C:/pics/x.png"),
                                         LoadErrorCategory::None,
                                         [&probeCalls]() { ++probeCalls; return LoadErrorCategory::Corrupt; })
              == LoadErrorCategory::Corrupt);
        CHECK(probeCalls == 1);
    }

    // 4) 本地 + 已知类别：不重复探测。
    {
        int probeCalls = 0;
        CHECK(LoadError::classifyUnknown(QStringLiteral("C:/pics/x.png"),
                                         LoadErrorCategory::TooLarge,
                                         [&probeCalls]() { ++probeCalls; return LoadErrorCategory::Corrupt; })
              == LoadErrorCategory::TooLarge);
        CHECK(probeCalls == 0);
    }

    // 5) #76 ShortMemory 是独立类别：不能被兜底探针改写成 Corrupt（否则内存不足
    //    又被说成「文件损坏」），也不该在 UNC 路径上多一次网络 I/O。
    {
        int probeCalls = 0;
        CHECK(LoadError::classifyUnknown(QStringLiteral("C:/pics/x.heic"),
                                         LoadErrorCategory::ShortMemory,
                                         [&probeCalls]() { ++probeCalls; return LoadErrorCategory::Corrupt; })
              == LoadErrorCategory::ShortMemory);
        CHECK(probeCalls == 0);
        CHECK(LoadError::classifyUnknown(QStringLiteral("//server/share/x.heic"),
                                         LoadErrorCategory::ShortMemory,
                                         [&probeCalls]() { ++probeCalls; return LoadErrorCategory::Corrupt; })
              == LoadErrorCategory::ShortMemory);
        CHECK(probeCalls == 0);
        // 与 TooLarge / Corrupt / Unsupported 是同级的互斥取值。
        CHECK(LoadErrorCategory::ShortMemory != LoadErrorCategory::TooLarge);
        CHECK(LoadErrorCategory::ShortMemory != LoadErrorCategory::Corrupt);
    }

    if (g_failures == 0) {
        std::printf("load-error.pure: PASS\n");
        return 0;
    }
    std::printf("load-error.pure: FAIL (%d)\n", g_failures);
    return 1;
}
