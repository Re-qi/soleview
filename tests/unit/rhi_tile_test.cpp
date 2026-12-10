// Batch 3：瓦片模式 ↔ D3D11 画布单测。
//   A. RhiTileMath 纯几何：DPR 1.0/1.25/1.5/2.0 下半开像素分区无缝无重叠、
//      float32 UV 恒落在 [0,1)（着色器不会因 1-ULP 漏成背景色）。
//   B. TiledImageItem::collectVisibleTiles 纯逻辑：缩放过小只留总览、选层、
//      异常视口的 160 请求上限。
//   C. 真实离屏 QRhi::D3D11 像素回读：5 帧覆盖 scissor Y 朝向、四象限无接缝、
//      缺块回落总览、换源清显存、半透明混合、单图释放瓦片缓存。
#include "ITileSource.h"
#include "RhiCanvas.h"
#include "RhiTileMath.h"
#include "TiledImageItem.h"

#include <QApplication>
#include <QImage>
#include <QPixmap>
#include <QVector>
#include <rhi/qrhi.h>
#include <rhi/qrhi_platform.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>

namespace {

int g_failed = 0;

void check(const char *name, bool ok)
{
    if (ok) {
        std::printf("PASS %s\n", name);
    } else {
        ++g_failed;
        std::printf("FAIL %s\n", name);
    }
}

constexpr int kViewportW = 400;
constexpr int kViewportH = 300;
const QRectF kDestination(50.3, 40.7, 274.6, 205.8);   // 分数逻辑边界

QImage solidImage(const QColor &color, QImage::Format format, int w = 64, int h = 64)
{
    QImage img(w, h, format);
    img.fill(color);
    return img;
}

quint64 tileId(int level, int tx, int ty)
{
    return (quint64(quint32(level)) << 40) | (quint64(quint32(tx)) << 20)
           | quint64(quint32(ty));
}

RhiTileQuad makeTile(const QColor &color, const QRectF &dst, int tx, int ty,
                     QImage::Format format = QImage::Format_RGB888)
{
    RhiTileQuad q;
    q.id = tileId(0, tx, ty);
    const QImage img = solidImage(color, format);
    q.cacheKey = img.cacheKey();
    q.destination = dst;
    q.image = img;
    return q;
}

// ---- A. 纯几何 -----------------------------------------------------------

bool uvInside(const RhiTileMath::ScissorRect &s, const QRectF &dst,
              double sx, double sy, int rtW, int rtH)
{
    const QRectF expanded = RhiTileMath::expandDestinationForShader(dst);
    for (int iy = 0; iy < s.h; ++iy) {
        // scissor 是左下原点，转回着色器用的左上原点。
        const int topPixel = rtH - (s.y + s.h) + iy;
        const float px = float((double(s.x) + 0.5) / sx);
        const float py = float((double(topPixel) + 0.5) / sy);
        const float ux = (px - float(expanded.x())) / float(expanded.width());
        const float uy = (py - float(expanded.y())) / float(expanded.height());
        if (!(ux >= 0.0f && ux < 1.0f && uy >= 0.0f && uy < 1.0f)) {
            return false;
        }
    }
    return true;
}

void testRhiTileMath()
{
    const char *const labels[4] = {"1.0", "1.25", "1.5", "2.0"};
    const QSizeF viewport(kViewportW, kViewportH);
    const double midX = kDestination.left() + kDestination.width() / 2.0;
    const double midY = kDestination.top() + kDestination.height() / 2.0;
    const QRectF quads[4] = {
        QRectF(kDestination.left(), kDestination.top(),
               midX - kDestination.left(), midY - kDestination.top()),
        QRectF(midX, kDestination.top(),
               kDestination.right() - midX, midY - kDestination.top()),
        QRectF(kDestination.left(), midY,
               midX - kDestination.left(), kDestination.bottom() - midY),
        QRectF(midX, midY,
               kDestination.right() - midX, kDestination.bottom() - midY),
    };
    for (int dprIndex = 0; dprIndex < 4; ++dprIndex) {
        const double dpr[] = {1.0, 1.25, 1.5, 2.0};
        const double scale = dpr[dprIndex];
        const char *label = labels[dprIndex];
        const int rtW = qRound(kViewportW * scale);
        const int rtH = qRound(kViewportH * scale);
        const QSize rtPixel(rtW, rtH);
        RhiTileMath::ScissorRect s[4];
        for (int i = 0; i < 4; ++i) {
            s[i] = RhiTileMath::computeTileScissor(quads[i], viewport, rtPixel);
        }
        bool nonempty = true;
        for (int i = 0; i < 4; ++i) {
            nonempty = nonempty && !s[i].empty();
        }
        std::printf("%s math/nonempty/%s\n", nonempty ? "PASS" : "FAIL", label);
        if (!nonempty) {
            ++g_failed;
        }

        // 半开区间：左块右沿 == 右块左沿；上块下沿 == 下块上沿（左下原点）。
        bool partition = s[0].x + s[0].w == s[1].x && s[2].x + s[2].w == s[3].x
                         && s[0].x == s[2].x && s[1].x == s[3].x
                         && s[0].y == s[1].y && s[2].y == s[3].y
                         && s[0].y == s[2].y + s[2].h
                         && s[1].y == s[3].y + s[3].h;
        std::printf("%s math/partition/%s\n", partition ? "PASS" : "FAIL", label);
        if (!partition) {
            ++g_failed;
        }

        const double sx = double(rtW) / kViewportW;
        const double sy = double(rtH) / kViewportH;
        bool uv = true;
        for (int i = 0; i < 4; ++i) {
            uv = uv && uvInside(s[i], quads[i], sx, sy, rtW, rtH);
        }
        std::printf("%s math/float32-uv/%s\n", uv ? "PASS" : "FAIL", label);
        if (!uv) {
            ++g_failed;
        }
    }
}

// ---- B. collectVisibleTiles 纯逻辑 --------------------------------------

class MockTileSource : public ITileSource
{
public:
    const PyramidInfo &info() const override { return m_info; }
    QImage cachedTile(int, int, int) override
    {
        ++m_queries;
        return QImage();
    }
    void setActiveLevel(int level) override { m_activeLevel = level; }
    void setTileRequestsEnabled(bool enabled) override { m_enabled = enabled; }
    qint64 cacheBytes() const override { return 0; }

    PyramidInfo m_info;
    int m_queries = 0;
    int m_activeLevel = -1;
    bool m_enabled = false;
};

static PyramidLevel mkLevel(int w, int h, int tw, int th)
{
    PyramidLevel lv;
    lv.width = w;
    lv.height = h;
    lv.tileW = tw;
    lv.tileH = th;
    return lv;
}

void testCollectVisibleTiles()
{
    // 1) 过小缩放：只留总览，不请求瓦片（-1 + 空 draws）。
    {
        auto engine = std::make_shared<MockTileSource>();
        engine->m_info.valid = true;
        engine->m_info.levels.append(mkLevel(1000, 1000, 100, 100));
        TiledImageItem item(engine, QSize(1000, 1000), 0);
        QVector<TiledImageItem::TileDraw> draws;
        const int level = item.collectVisibleTiles(QRectF(0, 0, 1000, 1000), 0.30, &draws);
        check("collect/overview-only", level == -1 && draws.isEmpty() && engine->m_queries == 0);
    }
    // 2) 100% 必选 L0，且返回可用命中（mock 无缓存 → 空 draws，但选层/请求正确）。
    {
        auto engine = std::make_shared<MockTileSource>();
        engine->m_info.valid = true;
        engine->m_info.levels.append(mkLevel(1000, 1000, 100, 100));
        engine->m_info.levels.append(mkLevel(500, 500, 100, 100));
        TiledImageItem item(engine, QSize(1000, 1000), 0);
        QVector<TiledImageItem::TileDraw> draws;
        const int level = item.collectVisibleTiles(QRectF(100, 100, 400, 400), 1.0, &draws);
        check("collect/level0", level == 0 && engine->m_activeLevel == 0
                                     && engine->m_queries > 0 && draws.isEmpty());
    }
    // 3) 异常巨视口：请求数被 160 上限截住，不会无限排队。
    {
        auto engine = std::make_shared<MockTileSource>();
        engine->m_info.valid = true;
        engine->m_info.levels.append(mkLevel(10000, 10000, 16, 16));
        TiledImageItem item(engine, QSize(10000, 10000), 0);
        QVector<TiledImageItem::TileDraw> draws;
        item.collectVisibleTiles(QRectF(0, 0, 10000, 10000), 1.0, &draws);
        check("collect/160-request-cap", engine->m_queries >= 150 && engine->m_queries <= 161);
    }
    // 4) EXIF 方向 2/3/4：项目变换只镜像内容，场景矩形与源尺寸口径不变。
    {
        auto engine = std::make_shared<MockTileSource>();
        engine->m_info.valid = true;
        engine->m_info.levels.append(mkLevel(1000, 800, 100, 100));
        TiledImageItem item(engine, QSize(1000, 800), 0);
        const QRectF sceneRect = item.mapRectToScene(item.boundingRect());
        item.setOrientation(2);   // 水平镜像
        check("orient/2-scene-unchanged",
              item.orientation() == 2
                  && qFuzzyCompare(item.mapRectToScene(item.boundingRect()).width(), sceneRect.width())
                  && qFuzzyCompare(item.mapRectToScene(item.boundingRect()).height(),
                                   sceneRect.height())
                  && qFuzzyCompare(item.mapRectToScene(item.boundingRect()).left(), 0.0)
                  && qFuzzyCompare(item.mapRectToScene(item.boundingRect()).top(), 0.0));
        const QPointF p2 = item.mapToScene(QPointF(0.0, 0.0));
        check("orient/2-corner", qFuzzyCompare(p2.x(), 1000.0) && qFuzzyCompare(p2.y(), 0.0));
        item.setOrientation(3);   // 180°
        const QPointF p3 = item.mapToScene(QPointF(0.0, 0.0));
        check("orient/3-corner", qFuzzyCompare(p3.x(), 1000.0) && qFuzzyCompare(p3.y(), 800.0));
        item.setOrientation(4);   // 垂直镜像
        const QPointF p4 = item.mapToScene(QPointF(0.0, 0.0));
        check("orient/4-corner", qFuzzyCompare(p4.x(), 0.0) && qFuzzyCompare(p4.y(), 800.0));
        item.setOrientation(6);   // 5..8 不支持：回落原样
        const QPointF p6 = item.mapToScene(QPointF(0.0, 0.0));
        check("orient/6-fallback", item.orientation() == 1 && qFuzzyCompare(p6.x(), 0.0)
                                       && qFuzzyCompare(p6.y(), 0.0));
    }
}

// ---- C. 真实 D3D11 离屏回读 ----------------------------------------------

bool drawFrame(RhiTileRenderer &renderer, QRhi *rhi, QRhiRenderTarget *rt,
               const QSizeF &viewport, QString *error)
{
    QRhiCommandBuffer *cb = nullptr;
    if (rhi->beginOffscreenFrame(&cb) != QRhi::FrameOpSuccess) {
        *error = QStringLiteral("beginOffscreenFrame 失败");
        return false;
    }
    error->clear();
    const bool ok = renderer.render(rhi, cb, rt, viewport, error);
    rhi->endOffscreenFrame();
    return ok;
}

QImage readback(QRhi *rhi, QRhiTexture *texture)
{
    QRhiCommandBuffer *cb = nullptr;
    if (rhi->beginOffscreenFrame(&cb) != QRhi::FrameOpSuccess) {
        return QImage();
    }
    QRhiReadbackResult result;
    bool done = false;
    result.completed = [&done]() { done = true; };
    QRhiResourceUpdateBatch *updates = rhi->nextResourceUpdateBatch();
    updates->readBackTexture(QRhiReadbackDescription(texture), &result);
    cb->resourceUpdate(updates);
    rhi->endOffscreenFrame();
    rhi->finish();
    if (!done || result.data.isEmpty() || result.pixelSize.isEmpty()) {
        return QImage();
    }
    // D3D11 的 RGBA8 RT 回读字节序通常是 BGRA（对应 QImage::Format_ARGB32）。
    const QImage::Format fmt = result.format == QRhiTexture::BGRA8
                               ? QImage::Format_ARGB32 : QImage::Format_RGBA8888;
    QImage img(reinterpret_cast<const uchar *>(result.data.constData()),
               result.pixelSize.width(), result.pixelSize.height(), fmt);
    return img.convertToFormat(QImage::Format_RGBA8888).copy();
}

bool sameColor(const QImage &img, int x, int y, const QColor &c)
{
    const QRgb p = img.pixel(x, y);
    return qRed(p) == c.red() && qGreen(p) == c.green() && qBlue(p) == c.blue();
}

// #96 补充条款 1：GPU 纹理超限防误杀。
//   纯函数：单边 > limit 才算超限（等于上限仍合法）；
//   行为：超限帧只「本帧软绘」，不销毁画布、不置失败原因（renderFailed 的代理信号）。
void testTextureLimit()
{
    const int limit = RhiCanvas::kFallbackTextureSizeMax;
    check("texturelimit/equal-ok", !RhiCanvas::exceedsTextureLimit(QSize(limit, limit), limit));
    check("texturelimit/one-pixel-over",
          RhiCanvas::exceedsTextureLimit(QSize(limit + 1, 8), limit));
    check("texturelimit/tall-over",
          RhiCanvas::exceedsTextureLimit(QSize(8, 32000), limit));
    check("texturelimit/empty-not-over", !RhiCanvas::exceedsTextureLimit(QSize(), limit));
    check("texturelimit/unknown-limit-not-over",
          !RhiCanvas::exceedsTextureLimit(QSize(40000, 9038), 0));
    // D3D11 的单边纹理上限（保守保底值）：32000×9038 这类 1:1 整图必须被判定超限。
    check("texturelimit/d3d11-limit-constant", RhiCanvas::kFallbackTextureSizeMax == 16384);
    check("texturelimit/300mp-over-limit",
          RhiCanvas::exceedsTextureLimit(QSize(32000, 9038),
                                         RhiCanvas::kFallbackTextureSizeMax));

    // 控件级验证只在真实窗口平台跑：offscreen 平台没有 D3D11，QRhiWidget 构造即
    // 不可用（ctest 的 offscreen 入口见 rhitile.texturelimit 的说明）。
    if (QGuiApplication::platformName() == QLatin1String("offscreen")) {
        std::printf("SKIP texturelimit/widget-offscreen\n");
        return;
    }

    // 未初始化（没有 QRhi）时按 D3D11 保守保底值 16384 处理。
    QWidget host;
    RhiCanvas canvas(&host);
    check("texturelimit/uninitialized-fallback", canvas.maxTextureSize() == limit);

    const QColor bgA(20, 20, 20), bgB(30, 30, 30);
    // 32000×9038 这类 1:1 整图按真实尺寸造不动（1.1 GB），用超限尺寸验证判定路径。
    QPixmap tooWide(limit + 16, 32);
    tooWide.fill(Qt::blue);
    canvas.setFrame(tooWide, QRectF(0, 0, 100, 100), bgA, bgB, bgA, bgB, 8, false);
    check("texturelimit/frame-suppressed", canvas.frameSuppressedByTextureLimit());
    // renderFailed 一旦发出，failureReason 必然非空且画布会被上层销毁；这里必须为空。
    check("texturelimit/no-render-failed", canvas.failureReason().isEmpty());
    check("texturelimit/canvas-hidden", canvas.isHidden());

    // 下一张普通图：抑制状态自动解除（GPU 加速可恢复）。
    QPixmap normal(64, 64);
    normal.fill(Qt::red);
    canvas.setFrame(normal, QRectF(0, 0, 100, 100), bgA, bgB, bgA, bgB, 8, false);
    check("texturelimit/recovered", !canvas.frameSuppressedByTextureLimit());
    check("texturelimit/no-failure-after-recover", canvas.failureReason().isEmpty());
}

bool testD3d11()
{
    QRhiD3D11InitParams params;
    params.enableDebugLayer = false;
    std::unique_ptr<QRhi> rhi(QRhi::create(QRhi::D3D11, &params));
    check("d3d11/create", rhi != nullptr);
    if (!rhi) {
        return false;   // 真实失败，不 skip
    }
    std::printf("INFO d3d11/device=%s\n", rhi->driverInfo().deviceName.constData());

    std::unique_ptr<QRhiTexture> color(rhi->newTexture(
        QRhiTexture::RGBA8, QSize(kViewportW, kViewportH), 1,
        QRhiTexture::RenderTarget | QRhiTexture::UsedAsTransferSource));
    if (!color->create()) {
        check("d3d11/rt-texture", false);
        return false;
    }
    std::unique_ptr<QRhiTextureRenderTarget> rt(rhi->newTextureRenderTarget(
        QRhiTextureRenderTargetDescription(QRhiColorAttachment(color.get()))));
    std::unique_ptr<QRhiRenderPassDescriptor> rp(rt->newCompatibleRenderPassDescriptor());
    rt->setRenderPassDescriptor(rp.get());
    if (!rt->create()) {
        check("d3d11/rt", false);
        return false;
    }
    check("d3d11/rt-size", rt->pixelSize() == QSize(kViewportW, kViewportH));

    const QSizeF viewport(kViewportW, kViewportH);
    const QColor backdrop(30, 30, 30);
    const QColor black(0, 0, 0);
    const QColor red(255, 0, 0), green(0, 255, 0);
    const QColor blue(0, 0, 255), yellow(255, 255, 0);
    const QColor magenta(255, 0, 255), cyan(0, 255, 255);
    const QPixmap overview = QPixmap::fromImage(solidImage(black, QImage::Format_RGB888));
    RhiTileRenderer renderer;
    QString error;

    const double midX = kDestination.left() + kDestination.width() / 2.0;
    const double midY = kDestination.top() + kDestination.height() / 2.0;
    const QRectF q00(kDestination.left(), kDestination.top(),
                     midX - kDestination.left(), midY - kDestination.top());
    const QRectF q10(midX, kDestination.top(),
                     kDestination.right() - midX, midY - kDestination.top());
    const QRectF q01(kDestination.left(), midY,
                     midX - kDestination.left(), kDestination.bottom() - midY);
    const QRectF q11(midX, midY,
                     kDestination.right() - midX, kDestination.bottom() - midY);

    // Frame 1：2×2 RGB888 瓦片，黑总览 + 灰背景。
    QVector<RhiTileQuad> four;
    four.append(makeTile(red, q00, 0, 0));
    four.append(makeTile(green, q10, 1, 0));
    four.append(makeTile(blue, q01, 0, 1));
    four.append(makeTile(yellow, q11, 1, 1));
    renderer.setTiledFrame(1, overview, kDestination, viewport, four,
                           backdrop, backdrop, backdrop, backdrop, 16, false);
    const bool f1 = drawFrame(renderer, rhi.get(), rt.get(), viewport, &error);
    check("d3d11/frame1-render", f1 && error.isEmpty());
    const QImage img1 = readback(rhi.get(), color.get());
    check("d3d11/frame1-readback", !img1.isNull());
    if (!img1.isNull()) {
        check("d3d11/scissor-y-not-flipped", sameColor(img1, 60, 50, red));
        check("d3d11/quadrant/top-right", sameColor(img1, 250, 50, green));
        check("d3d11/quadrant/bottom-left", sameColor(img1, 60, 200, blue));
        check("d3d11/quadrant/bottom-right", sameColor(img1, 250, 200, yellow));
        int seams = 0;
        for (int y = 45; y <= 240; ++y) {
            for (int x = 55; x <= 320; ++x) {
                const QRgb p = img1.pixel(x, y);
                const bool solid = p == qRgb(255, 0, 0) || p == qRgb(0, 255, 0)
                                   || p == qRgb(0, 0, 255) || p == qRgb(255, 255, 0);
                if (!solid) {
                    ++seams;
                }
            }
        }
        std::printf("INFO d3d11/frame1-seam-pixels=%d\n", seams);
        check("d3d11/no-seams", seams == 0);
    }

    // Frame 2：缺 (1,1)，右下角回落到黑总览。
    QVector<RhiTileQuad> three = four;
    three.removeLast();
    renderer.setTiledFrame(1, overview, kDestination, viewport, three,
                           backdrop, backdrop, backdrop, backdrop, 16, false);
    const bool f2 = drawFrame(renderer, rhi.get(), rt.get(), viewport, &error);
    check("d3d11/frame2-render", f2 && error.isEmpty());
    const QImage img2 = readback(rhi.get(), color.get());
    if (!img2.isNull()) {
        check("d3d11/missing-tile-falls-back-to-overview", sameColor(img2, 250, 200, black));
        check("d3d11/frame2-other-tiles-kept", sameColor(img2, 60, 50, red));
    } else {
        check("d3d11/frame2-readback", false);
    }

    // Frame 3：换源 + 单块 MAGENTA，旧瓦片显存必须清掉。
    QVector<RhiTileQuad> one;
    one.append(makeTile(magenta, kDestination, 0, 0));
    renderer.setTiledFrame(2, overview, kDestination, viewport, one,
                           backdrop, backdrop, backdrop, backdrop, 16, false);
    const bool f3 = drawFrame(renderer, rhi.get(), rt.get(), viewport, &error);
    check("d3d11/frame3-render", f3 && error.isEmpty());
    check("d3d11/source-switch-cache-cleared", renderer.cachedGpuTileCount() == 1);
    const QImage img3 = readback(rhi.get(), color.get());
    if (!img3.isNull()) {
        check("d3d11/source-switch-pixel", sameColor(img3, 100, 80, magenta));
    } else {
        check("d3d11/frame3-readback", false);
    }

    // Frame 4：半透明 RGBA8888 瓦片叠在棋盘 indicator 上。
    QVector<RhiTileQuad> alpha;
    alpha.append(makeTile(QColor(255, 0, 0, 128), kDestination, 0, 0,
                          QImage::Format_RGBA8888));
    renderer.setTiledFrame(3, overview, kDestination, viewport, alpha,
                           backdrop, QColor(60, 60, 60),
                           QColor(255, 255, 255), black, 16, false);
    const bool f4 = drawFrame(renderer, rhi.get(), rt.get(), viewport, &error);
    check("d3d11/frame4-render", f4 && error.isEmpty());
    const QImage img4 = readback(rhi.get(), color.get());
    if (!img4.isNull()) {
        // (100,80) 的 cell=(6,5) 为奇 → indicatorB 黑；结果红≈128。
        // (112,80) 的 cell=(7,5) 为偶 → indicatorA 白；结果红≈255、绿蓝≈127。
        const QRgb a = img4.pixel(100, 80);
        const QRgb b = img4.pixel(112, 80);
        const bool blended = qRed(a) >= 126 && qRed(a) <= 131 && qGreen(a) <= 2 && qBlue(a) <= 2
                             && qRed(b) >= 248 && qGreen(b) >= 120 && qBlue(b) >= 120;
        std::printf("INFO d3d11/alpha-blend=%d,%d,%d / %d,%d,%d\n",
                    qRed(a), qGreen(a), qBlue(a), qRed(b), qGreen(b), qBlue(b));
        check("d3d11/alpha-blend", blended);
    } else {
        check("d3d11/frame4-readback", false);
    }

    // Frame 5：切回单图，瓦片显存全部释放。
    const QPixmap single = QPixmap::fromImage(solidImage(cyan, QImage::Format_RGB888));
    renderer.setFrame(single, kDestination, viewport,
                      backdrop, backdrop, backdrop, backdrop, 16, false);
    const bool f5 = drawFrame(renderer, rhi.get(), rt.get(), viewport, &error);
    check("d3d11/frame5-render", f5 && error.isEmpty());
    check("d3d11/single-frame-releases-vram", renderer.cachedGpuTileCount() == 0);
    const QImage img5 = readback(rhi.get(), color.get());
    if (!img5.isNull()) {
        check("d3d11/single-frame-pixel", sameColor(img5, 100, 80, cyan));
    } else {
        check("d3d11/frame5-readback", false);
    }

    renderer.releaseResources();
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // 崩溃时也不丢诊断输出
    bool textureOnly = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--texture-limit") == 0) {
            textureOnly = true;
        }
    }
    // 必须用 QApplication：RhiCanvas 是 QWidget 子类，QGuiApplication 下构造即 abort。
    QApplication app(argc, argv);
    if (textureOnly) {
        // 独立入口：不带 offscreen（见 CMake 的 rhitile.texturelimit），
        // 才能真的构造 QRhiWidget 验证「超限只软绘、不销毁」。
        testTextureLimit();
        std::printf(g_failed == 0 ? "ALL PASS\n" : "%d FAILED\n", g_failed);
        return g_failed == 0 ? 0 : 1;
    }
    testRhiTileMath();
    testCollectVisibleTiles();
    testTextureLimit();
    check("d3d11/offscreen-executed", testD3d11());
    std::printf(g_failed == 0 ? "ALL PASS\n" : "%d FAILED\n", g_failed);
    return g_failed == 0 ? 0 : 1;
}
