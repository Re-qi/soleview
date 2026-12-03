// S3a 收尾：PyramidEngine 纯逻辑单测（不打开 TIFF、不依赖 libtiff）。
// 覆盖：层级选择、可见瓦片边界、单条带/多页/ICC/阈值资格、无缩略层总览尺寸、LRU 淘汰。
#include "ITileSource.h"
#include "PyramidEngine.h"

#include <QCoreApplication>
#include <QImage>
#include <QVector>

#include <cmath>
#include <cstdio>
#include <type_traits>

namespace {

int g_failed = 0;

void check(const char *name, bool ok)
{
    if (!ok) {
        ++g_failed;
        std::printf("FAIL %s\n", name);
    } else {
        std::printf("PASS %s\n", name);
    }
}

PyramidLevel level(int w, int h, int tw = 256, int th = 256)
{
    PyramidLevel lv;
    lv.width = w;
    lv.height = h;
    lv.tileW = tw;
    lv.tileH = th;
    return lv;
}

PyramidInfo info(int w, int h, bool tiled, bool hasIcc = false)
{
    PyramidInfo in;
    in.valid = true;
    in.tiled = tiled;
    in.width = w;
    in.height = h;
    in.tileW = 256;
    in.tileH = 256;
    in.levels.append(level(w, h));
    in.hasIcc = hasIcc;
    return in;
}

// K3 T1：经 ITileSource* 调五个接口方法，断言与直调结果一致。
// 用最小桩实现，不打开 TIFF，保持 pyramid-engine.pure 的纯逻辑属性。
class StubTileSource : public ITileSource
{
public:
    const PyramidInfo &info() const override { return m_info; }
    QImage cachedTile(int, int, int) override { return m_tile; }
    void setActiveLevel(int level) override { m_level = level; }
    void setTileRequestsEnabled(bool enabled) override { m_enabled = enabled; }
    qint64 cacheBytes() const override { return 64; }

    PyramidInfo m_info;
    QImage m_tile;
    int m_level = -1;
    bool m_enabled = false;
};

} // namespace

// K3 T1：PyramidEngine 必须是 ITileSource 的实现（接口契约静态断言）。
static_assert(std::is_base_of<ITileSource, PyramidEngine>::value,
              "PyramidEngine must implement ITileSource");

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    // 1) 层级选择：100% 必用 L0；50%→L1；25%→L2；全览取最接近 1 屏幕像素的层。
    {
        QVector<PyramidLevel> levels;
        for (int w : {32000, 16000, 8000, 4000, 2000, 1000, 500, 250}) {
            levels.append(level(w, w / 2));
        }
        check("chooseLevel/100-l0", PyramidMath::chooseLevel(levels, 32000, 1.0) == 0);
        check("chooseLevel/50-l1", PyramidMath::chooseLevel(levels, 32000, 0.5) == 1);
        check("chooseLevel/25-l2", PyramidMath::chooseLevel(levels, 32000, 0.25) == 2);
        check("chooseLevel/fit-l4", PyramidMath::chooseLevel(levels, 32000, 0.05) == 4);
        check("chooseLevel/invalid-l0", PyramidMath::chooseLevel(levels, 32000, 0.0) == 0);
    }

    // 2) 瓦片行列不整除边界：1000×562 / 256 的最后一块必须包含，且不越界。
    {
        const PyramidLevel lv = level(1000, 562, 256, 256);
        const QSize src(32000, 18000);
        const auto full = PyramidMath::visibleTileSpan(lv, QRectF(0, 0, 32000, 18000), src);
        check("tileSpan/full", full.tx0 == 0 && full.ty0 == 0 && full.tx1 == 3 && full.ty1 == 2);

        const auto tail = PyramidMath::visibleTileSpan(lv, QRectF(31999, 17999, 1, 1), src);
        check("tileSpan/tail", tail.tx0 == 3 && tail.ty0 == 2 && tail.tx1 == 3 && tail.ty1 == 2);

        const PyramidLevel odd = level(1000, 562, 300, 300);
        const auto oddSpan = PyramidMath::visibleTileSpan(odd, QRectF(0, 0, 32000, 18000), src);
        check("tileSpan/oddTile", oddSpan.tx1 == 3 && oddSpan.ty1 == 1);
    }

    // 3) 资格：单条带退回、多页/ICC 不接管、低于阈值走普通路径、达到阈值接管。
    {
        check("eligible/tiled-64mp", PyramidMath::isEligibleInfo(info(8000, 8000, true), true));
        check("eligible/strip", !PyramidMath::isEligibleInfo(info(8000, 8000, false), true));
        check("eligible/sample-fail", !PyramidMath::isEligibleInfo(info(8000, 8000, true), false));
        check("eligible/small", !PyramidMath::isEligibleInfo(info(4000, 4000, true), true));

        PyramidInfo multi = info(8000, 8000, true);
        multi.multiPage = true;
        check("eligible/multipage", !PyramidMath::isEligibleInfo(multi, true));

        PyramidInfo icc = info(8000, 8000, true, true);
        check("eligible/icc", !PyramidMath::isEligibleInfo(icc, true));
        check("eligible/icc-ignored", PyramidMath::isEligibleInfo(icc, true, true));
    }

    // 4) 无缩略层总览：极端长宽比不能放大，宽高同时受限。
    {
        check("overview/extreme", PyramidMath::overviewTargetSize(QSize(128, 512000), 2048)
                                      == QSize(1, 2048));
        check("overview/no-upscale", PyramidMath::overviewTargetSize(QSize(1000, 800), 2048)
                                         == QSize(1000, 800));
        check("overview/regular", PyramidMath::overviewTargetSize(QSize(32000, 18000), 2048)
                                      == QSize(2048, 1152));
        check("overview/invalid", PyramidMath::overviewTargetSize(QSize(), 2048).isEmpty());
    }

    // 5) 缓存淘汰：LRU，命中会刷新顺序；超限丢最久未用。
    {
        PyramidTileCache cache;
        QImage a(2, 2, QImage::Format_RGBA8888);
        QImage b(2, 2, QImage::Format_RGBA8888);
        QImage c(2, 2, QImage::Format_RGBA8888);
        a.fill(Qt::red);
        b.fill(Qt::green);
        c.fill(Qt::blue);

        cache.insert(1, a, 32);
        cache.insert(2, b, 32);
        check("cache/two", cache.count() == 2 && cache.bytes() == 32);

        (void)cache.find(1);          // 1 变最近使用，2 变成最旧
        cache.insert(3, c, 32);
        check("cache/evict-lru", cache.count() == 2 && cache.contains(1) && !cache.contains(2)
                                     && cache.contains(3));

        cache.clear();
        check("cache/clear", cache.count() == 0 && cache.bytes() == 0);
    }

    // 6) K3 T1：经 ITileSource 基类指针调用五个接口方法，与直调一致。
    {
        StubTileSource src;
        src.m_info = info(2048, 1536, true);
        src.m_tile = QImage(2, 2, QImage::Format_RGB888);
        ITileSource *iface = &src;
        check("iface/info", iface->info().size() == QSize(2048, 1536));
        check("iface/sourceSize", iface->sourceSize() == QSize(2048, 1536));
        check("iface/cachedTile", !iface->cachedTile(0, 0, 0).isNull());
        iface->setActiveLevel(3);
        check("iface/setActiveLevel", src.m_level == 3);
        iface->setTileRequestsEnabled(true);
        check("iface/setRequestsEnabled", src.m_enabled);
        check("iface/cacheBytes", iface->cacheBytes() == 64);
    }

    std::printf(g_failed == 0 ? "ALL PASS\n" : "%d FAILED\n", g_failed);
    return g_failed == 0 ? 0 : 1;
}