// Issue #56：SVG intrinsic size 传递 / 栅格硬上限 / 缩放落点防抖的纯逻辑单测。
// 不建窗口，只用 QCoreApplication 事件循环驱动 SvgRasterGate 的 QTimer。
#include "SvgLoader.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QImage>
#include <QString>
#include <QTimer>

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

void waitMs(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

}   // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QString samplesDir = QStringLiteral(SOLEVIEW_FORMAT_SAMPLES_DIR);
    const QString svgz = samplesDir + QStringLiteral("/sample.svgz");
    CHECK(QFileInfo::exists(svgz));

    // 1. intrinsic size = SVG 自带 width/height，不是任何视口栅格尺寸。
    {
        QString err = QStringLiteral("dirty");
        LoadErrorCategory cat = LoadErrorCategory::Corrupt;
        const QSize intrinsic = SvgLoader::intrinsicSize(svgz, &err, &cat);
        CHECK(intrinsic == QSize(128, 96));
        CHECK(err.isEmpty());
        CHECK(cat == LoadErrorCategory::None);
    }

    // 2. 全图栅格按视口放大，但 intrinsic 提示仍是 128×96（画布据此算 100%）。
    {
        const QImage img = SvgLoader::render(svgz, QSize(1400, 1000), true);
        CHECK(!img.isNull());
        CHECK(img.width() > 128 && img.height() > 96);
        CHECK(SvgLoader::intrinsicSizeHint(img) == QSize(128, 96));

        const QImage noHint = SvgLoader::render(svgz, QSize(64, 48), false);
        CHECK(!noHint.isNull());
        CHECK(noHint.width() <= 64 && noHint.height() <= 48);
        CHECK(SvgLoader::intrinsicSizeHint(noHint) == QSize(128, 96));
    }

    // 3. QImage 文本元数据往返：空尺寸清掉提示。
    {
        QImage img(8, 6, QImage::Format_ARGB32);
        CHECK(SvgLoader::intrinsicSizeHint(img).isEmpty());
        SvgLoader::setIntrinsicSizeHint(&img, QSize(128, 96));
        CHECK(SvgLoader::intrinsicSizeHint(img) == QSize(128, 96));
        SvgLoader::setIntrinsicSizeHint(&img, QSize());
        CHECK(SvgLoader::intrinsicSizeHint(img).isEmpty());
    }

    // 4. 硬上限：单边 4096、总像素 800 万，绝不越界。
    {
        CHECK(SvgLoader::clampRasterSize(QSize(512, 384)) == QSize(512, 384));
        const QSize capped = SvgLoader::clampRasterSize(QSize(100000, 100000));
        CHECK(capped.isValid() && !capped.isEmpty());
        CHECK(capped.width() <= SvgLoader::kRasterEdgeLimit);
        CHECK(capped.height() <= SvgLoader::kRasterEdgeLimit);
        CHECK(qint64(capped.width()) * capped.height() <= SvgLoader::kRasterPixelLimit);
        CHECK(SvgLoader::clampRasterSize(QSize()).isEmpty());
    }

    // 5. 目标栅格 = natural × zoom × DPR，越界收敛到同一硬上限。
    {
        using Gate = SvgLoader::SvgRasterGate;
        CHECK(Gate::targetSize(QSize(128, 96), 4.0, 1.0) == QSize(512, 384));
        CHECK(Gate::targetSize(QSize(128, 96), 4.0, 2.0) == QSize(1024, 768));
        const QSize huge = Gate::targetSize(QSize(128, 96), 1000.0, 2.0);
        CHECK(huge.width() <= SvgLoader::kRasterEdgeLimit);
        CHECK(huge.height() <= SvgLoader::kRasterEdgeLimit);
        CHECK(qint64(huge.width()) * huge.height() <= SvgLoader::kRasterPixelLimit);
        CHECK(Gate::targetSize(QSize(), 4.0, 1.0).isEmpty());
        CHECK(Gate::targetSize(QSize(128, 96), 0.0, 1.0).isEmpty());
    }

    // 6. 只有目标明显超过当前栅格才重解码：连续小步滚轮不反复栅格化。
    {
        using Gate = SvgLoader::SvgRasterGate;
        const QSize raster(1078, 809);
        CHECK(!Gate::needsReraster(raster, QSize(512, 384)));
        CHECK(!Gate::needsReraster(raster, QSize(1100, 825)));   // 2%：不值得
        CHECK(Gate::needsReraster(raster, QSize(1536, 1152)));  // +42%：重栅格
        CHECK(Gate::needsReraster(QSize(), QSize(128, 96)));
        CHECK(!Gate::needsReraster(raster, QSize()));
    }

    // 7. 防抖：10 次连续「滚轮」只重启闸门，停手 160ms 后回调恰好一次。
    {
        using Gate = SvgLoader::SvgRasterGate;
        Gate gate;
        int fires = 0;
        qreal lastZoom = 0.0;
        QSize lastTarget;
        gate.setCallback([&](qreal zoom, QSize target) {
            ++fires;
            lastZoom = zoom;
            lastTarget = target;
        });
        for (int i = 0; i < 10; ++i) {
            gate.schedule(8.0 + 0.5 * i, QSize(1024 + 64 * i, 768 + 48 * i));
        }
        CHECK(gate.isScheduled());
        waitMs(80);
        CHECK(fires == 0);
        waitMs(180);
        CHECK(fires == 1);
        CHECK(!gate.isScheduled());
        CHECK(lastZoom == 12.5);
        CHECK(lastTarget == QSize(1600, 1200));

        // cancel 后不落地；再排一次仍可正常工作。
        gate.schedule(4.0, QSize(512, 384));
        gate.cancel();
        waitMs(220);
        CHECK(fires == 1);
        gate.schedule(4.0, QSize(512, 384));
        waitMs(220);
        CHECK(fires == 2);
    }

    if (g_failures == 0) {
        std::printf("svg-intrinsic.pure: PASS\n");
        return 0;
    }
    std::printf("svg-intrinsic.pure: FAIL (%d)\n", g_failures);
    return 1;
}
