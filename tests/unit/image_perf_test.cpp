// #67 性能页纯逻辑：PerfProbe 阶段时间戳 → 分段耗时 / 加载路径分类。
// 不打开窗口、不解码图片，只验时间线归并与缺失阶段的口径。

#include "ImagePerf.h"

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
bool near(double a, double b)
{
    return (a < 0.0 && b < 0.0) || (a >= 0.0 && b >= 0.0 && (a - b) < 0.001 && (b - a) < 0.001);
}
} // namespace

int main()
{
    // 1. 完整链路：open→task→probe→read→icc→show→done，段间不重叠。
    {
        ImagePerf::Timeline t;
        t.openUs = 100000;
        t.taskUs = 110000;    // 排队 10ms（不计入任何一段）
        t.probeUs = 115000;   // 信息探测 5ms
        t.readUs = 165000;    // 图像解码 50ms
        t.iccUs = 193000;     // 色彩转换 28ms
        t.showUs = 200000;
        t.doneUs = 207500;    // 渲染上屏 7.5ms
        t.previewUs = 120000; // 请求到首帧预览 20ms
        t.detail = QByteArrayLiteral("qimagereader");

        const ImagePerf::Snapshot s = ImagePerf::summarize(t, QStringLiteral("a.jpg"));
        CHECK(s.valid);
        CHECK(s.sampled);
        CHECK(near(s.infoMs, 5.0));
        CHECK(near(s.decodeMs, 50.0));
        CHECK(near(s.colorMs, 28.0));
        CHECK(near(s.renderMs, 7.5));
        CHECK(near(s.totalMs, 107.5));
        CHECK(near(s.previewMs, 20.0));
        CHECK(s.route == ImagePerf::Route::Normal);
    }

    // 2. 缺阶段：只有 open→done（例如缓存命中路径没有解码段）→ 其余为 -1。
    {
        ImagePerf::Timeline t;
        t.openUs = 5000;
        t.doneUs = 9000;
        const ImagePerf::Snapshot s = ImagePerf::summarize(t, QStringLiteral("b.png"));
        CHECK(s.valid);
        CHECK(near(s.totalMs, 4.0));
        CHECK(s.infoMs < 0.0);
        CHECK(s.decodeMs < 0.0);
        CHECK(s.colorMs < 0.0);
        CHECK(s.renderMs < 0.0);
        CHECK(s.previewMs < 0.0);
        CHECK(s.route == ImagePerf::Route::None);
    }

    // 3. 主缓存命中：有 cache-hit 标记且没有解码段 → 路径必须落成 CacheHit。
    {
        ImagePerf::Timeline t;
        t.openUs = 1000;
        t.cacheMarked = true;
        t.cacheHit = true;
        t.showUs = 1500;
        t.doneUs = 2000;
        const ImagePerf::Snapshot s = ImagePerf::summarize(t, QStringLiteral("c.png"));
        CHECK(s.route == ImagePerf::Route::CacheHit);
        CHECK(s.cacheHit);
        CHECK(near(s.renderMs, 0.5));
    }

    // 4. 时间戳异常（后段早于前段 / 缺起点）不得算出负数段，统一 -1。
    {
        ImagePerf::Timeline t;
        t.taskUs = 9000;
        t.probeUs = 8000;   // 倒挂
        t.readUs = 7000;    // 早于 probe，解码段也不成立
        t.doneUs = 11000;   // 倒挂
        t.showUs = 13000;
        const ImagePerf::Snapshot s = ImagePerf::summarize(t, QStringLiteral("d.png"));
        CHECK(s.infoMs < 0.0);
        CHECK(s.decodeMs < 0.0);
        CHECK(s.renderMs < 0.0);
        CHECK(s.totalMs < 0.0);
        CHECK(!s.valid);
    }

    // 5. loader detail → 路径分类（真实解码分支，不靠文案猜测）。
    CHECK(ImagePerf::routeFromDetail(QByteArrayLiteral("qimagereader"))
          == ImagePerf::Route::Normal);
    CHECK(ImagePerf::routeFromDetail(QByteArrayLiteral("raw")) == ImagePerf::Route::Raw);
    CHECK(ImagePerf::routeFromDetail(QByteArrayLiteral("heif-sniff"))
          == ImagePerf::Route::Heif);
    CHECK(ImagePerf::routeFromDetail(QByteArrayLiteral("psd")) == ImagePerf::Route::Psd);
    CHECK(ImagePerf::routeFromDetail(QByteArrayLiteral("svg")) == ImagePerf::Route::Svg);
    CHECK(ImagePerf::routeFromDetail(QByteArrayLiteral("archive"))
          == ImagePerf::Route::Archive);
    CHECK(ImagePerf::routeFromDetail(QByteArrayLiteral("extra")) == ImagePerf::Route::Extra);
    CHECK(ImagePerf::routeFromDetail(QByteArrayLiteral("boot-reuse"))
          == ImagePerf::Route::BootReuse);
    CHECK(ImagePerf::routeFromDetail(QByteArrayLiteral("overview"))
          == ImagePerf::Route::Overview);
    CHECK(ImagePerf::routeFromDetail(QByteArrayLiteral("pyramid"))
          == ImagePerf::Route::Pyramid);
    CHECK(ImagePerf::routeFromDetail(QByteArrayLiteral("unknown"))
          == ImagePerf::Route::None);

    // 6. 实时记录器：关闭时不收、开启后按 seq 归组。
    {
        ImagePerf::setLiveEnabled(false);
        ImagePerf::recordMark(7, "open", "", 1000);
        CHECK(ImagePerf::timelineFor(7).openUs < 0);

        ImagePerf::setLiveEnabled(true);
        ImagePerf::recordMark(7, "open", "", 1000);
        ImagePerf::recordMark(7, "decode-start", "", 2000);
        ImagePerf::recordMark(7, "probe-done", "640x480", 3000);
        ImagePerf::recordMark(7, "read-decode-done", "qimagereader", 9000);
        ImagePerf::recordMark(7, "icc-done", "on", 9500);
        ImagePerf::recordMark(7, "show-full", "", 10000);
        ImagePerf::recordMark(7, "show-done", "", 10100);
        const ImagePerf::Timeline t = ImagePerf::timelineFor(7);
        CHECK(t.openUs == 1000);
        CHECK(t.taskUs == 2000);
        CHECK(t.probeUs == 3000);
        CHECK(t.readUs == 9000);
        CHECK(t.iccUs == 9500);
        CHECK(t.doneUs == 10100);
        CHECK(t.detail == QByteArrayLiteral("qimagereader"));
        ImagePerf::setLiveEnabled(false);
    }

    if (g_failures == 0) {
        std::printf("imageperf.pure: PASS\n");
        return 0;
    }
    std::printf("imageperf.pure: FAIL (%d)\n", g_failures);
    return 1;
}
