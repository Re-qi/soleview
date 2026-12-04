// 打印布局纯计算单测（X-1 / #13）：横竖方向、1:1 物理尺寸、DPI 回落、
// 超边裁切、四边页边距与硬边距钳制、PDF 零边距。不创建窗口。
#include "PrintLayout.h"

#include <cmath>
#include <cstdio>

static int g_failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

static bool near(qreal a, qreal b, qreal tol = 1e-6)
{
    return std::fabs(a - b) <= tol;
}

int main()
{
    using namespace PrintLayout;

    // 1. 竖图默认纵向，横图默认横向；内容不旋转（宽高关系保持不变）。
    {
        Input in;
        in.imagePixels = QSize(1200, 1800);
        in.dpiX = in.dpiY = 300.0;
        in.paperSizeMm = a4Mm();
        const Result r = compute(in);
        CHECK(r.landscape == false);
        CHECK(near(r.paperRectMm.width(), 210.0));
        CHECK(near(r.paperRectMm.height(), 297.0));
        CHECK(r.imageRectMm.width() < r.imageRectMm.height());
    }
    {
        Input in;
        in.imagePixels = QSize(1800, 1200);
        in.dpiX = in.dpiY = 300.0;
        in.paperSizeMm = a4Mm();
        const Result r = compute(in);
        CHECK(r.landscape == true);
        CHECK(near(r.paperRectMm.width(), 297.0));
        CHECK(near(r.paperRectMm.height(), 210.0));
        CHECK(r.imageRectMm.width() > r.imageRectMm.height());
    }

    // 2. 手动覆盖：横图强制纵向、竖图强制横向。
    {
        Input in;
        in.imagePixels = QSize(1800, 1200);
        in.dpiX = in.dpiY = 300.0;
        in.paperSizeMm = a4Mm();
        in.orientation = Orientation::Portrait;
        const Result r = compute(in);
        CHECK(r.landscape == false);
        CHECK(near(r.paperRectMm.width(), 210.0));
        CHECK(near(r.paperRectMm.height(), 297.0));
    }
    {
        Input in;
        in.imagePixels = QSize(1200, 1800);
        in.dpiX = in.dpiY = 300.0;
        in.paperSizeMm = a4Mm();
        in.orientation = Orientation::Landscape;
        const Result r = compute(in);
        CHECK(r.landscape == true);
        CHECK(near(r.paperRectMm.width(), 297.0));
    }

    // 3. 300 dpi 1:1：像素 ÷ DPI × 25.4，误差 ≤ 0.5 mm。
    {
        Input in;
        in.imagePixels = QSize(3000, 2100);
        in.dpiX = in.dpiY = 300.0;
        in.paperSizeMm = a4Mm();
        in.orientation = Orientation::Landscape;
        in.mode = Mode::ActualSize;
        const Result r = compute(in);
        CHECK(near(r.imageRectMm.width(), 3000.0 * 25.4 / 300.0, 0.5));
        CHECK(near(r.imageRectMm.height(), 2100.0 * 25.4 / 300.0, 0.5));
        CHECK(!r.dpiEstimated);
        CHECK(!r.clipped);   // 254×177.8 mm 落在 A4 横向可打印区内
    }

    // 4. 无 DPI：双轴回落 96 并标记估算；1:1 按 96 出物理尺寸。
    {
        Input in;
        in.imagePixels = QSize(960, 480);
        in.paperSizeMm = a4Mm();
        in.orientation = Orientation::Landscape;
        in.mode = Mode::ActualSize;
        const Result r = compute(in);
        CHECK(r.dpiEstimated);
        CHECK(near(r.effectiveDpi.width(), 96.0));
        CHECK(near(r.effectiveDpi.height(), 96.0));
        CHECK(near(r.imageRectMm.width(), 254.0, 0.5));
        CHECK(near(r.imageRectMm.height(), 127.0, 0.5));
    }
    // 单轴缺失也标记估算，缺失轴跟另一有效轴。
    {
        Input in;
        in.imagePixels = QSize(300, 300);
        in.dpiX = 300.0;
        in.dpiY = 0.0;
        in.paperSizeMm = a4Mm();
        const Result r = compute(in);
        CHECK(r.dpiEstimated);
        CHECK(near(r.effectiveDpi.width(), 300.0));
        CHECK(near(r.effectiveDpi.height(), 300.0));
    }

    // 5. 1:1 超边：标记裁切，绘制矩形仍为物理原尺寸（不静默缩小）。
    {
        Input in;
        in.imagePixels = QSize(6000, 4000);
        in.dpiX = in.dpiY = 300.0;
        in.paperSizeMm = a4Mm();
        in.orientation = Orientation::Landscape;
        in.mode = Mode::ActualSize;
        in.margins = MarginsMm{10.0, 10.0, 10.0, 10.0};
        const Result r = compute(in);
        CHECK(r.clipped);
        CHECK(near(r.imageRectMm.width(), 6000.0 * 25.4 / 300.0, 0.5));
        CHECK(near(r.imageRectMm.height(), 4000.0 * 25.4 / 300.0, 0.5));
        CHECK(r.imageRectMm.width() > r.printableRectMm.width());
        CHECK(r.clipRectMm == r.printableRectMm);
    }

    // 6. 四边页边距生效 + 硬边距钳制：用户 0 被硬边距抬高，可打印区按四边收缩。
    {
        Input in;
        in.imagePixels = QSize(1200, 1800);
        in.dpiX = in.dpiY = 300.0;
        in.paperSizeMm = a4Mm();
        in.margins = MarginsMm{5.0, 6.0, 7.0, 8.0};
        in.hardMargins = MarginsMm{3.0, 3.0, 3.0, 3.0};
        const Result r = compute(in);
        CHECK(!r.hardMarginClamped);
        CHECK(near(r.printableRectMm.left(), 5.0));
        CHECK(near(r.printableRectMm.top(), 6.0));
        CHECK(near(r.printableRectMm.right(), 210.0 - 7.0));
        CHECK(near(r.printableRectMm.bottom(), 297.0 - 8.0));

        Input h = in;
        h.margins = MarginsMm{0.0, 0.0, 0.0, 0.0};
        h.hardMargins = MarginsMm{4.0, 5.0, 6.0, 7.0};
        const Result hr = compute(h);
        CHECK(hr.hardMarginClamped);
        CHECK(near(hr.printableRectMm.left(), 4.0));
        CHECK(near(hr.printableRectMm.top(), 5.0));
        CHECK(near(hr.printableRectMm.right(), 210.0 - 6.0));
        CHECK(near(hr.printableRectMm.bottom(), 297.0 - 7.0));
        CHECK(hr.imageRectMm.left() >= hr.printableRectMm.left() - 1e-6);
        CHECK(hr.imageRectMm.right() <= hr.printableRectMm.right() + 1e-6);
    }

    // 7. PDF 零边距：硬边距全 0 时用户可设 0，可打印区 = 纸张。
    {
        Input in;
        in.imagePixels = QSize(1000, 1000);
        in.dpiX = in.dpiY = 300.0;
        in.paperSizeMm = a4Mm();
        in.margins = MarginsMm{0.0, 0.0, 0.0, 0.0};
        in.hardMargins = MarginsMm{0.0, 0.0, 0.0, 0.0};
        const Result r = compute(in);
        CHECK(!r.hardMarginClamped);
        CHECK(r.printableRectMm == r.paperRectMm);
        CHECK(near(r.imageRectMm.width(), r.imageRectMm.height()));
    }

    if (g_failures == 0) {
        std::printf("print-layout: ALL PASS\n");
        return 0;
    }
    std::fprintf(stderr, "print-layout: %d FAILURE(S)\n", g_failures);
    return 1;
}
