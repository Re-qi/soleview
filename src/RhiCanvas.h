#pragma once

#include <QColor>
#include <QImage>
#include <QPixmap>
#include <QRectF>
#include <QSize>
#include <QSizeF>
#include <QRhiWidget>
#include <QVector>
#include <array>
#include <memory>
#include <unordered_map>

class QRhi;
class QRhiBuffer;
class QRhiCommandBuffer;
class QRhiGraphicsPipeline;
class QRhiRenderTarget;
class QRhiResourceUpdateBatch;
class QRhiSampler;
class QRhiShaderResourceBindings;
class QRhiTexture;

// Batch 3：一块要交给 GPU 画上去的瓦片。
//   id         —— (level<<40)|(tx<<20)|ty，显存 LRU 的键（跨帧稳定）
//   cacheKey   —— QImage::cacheKey()，像素真的换了才重新上传
//   destination—— 逻辑视口坐标（与 setFrame 的 destination 同口径）
struct RhiTileQuad
{
    quint64 id = 0;
    qint64 cacheKey = 0;
    QRectF destination;
    QImage image;
};

// 可复用的 D3D11 瓦片渲染器：不依赖 QRhiWidget 顶层窗口，
// 所以离屏单测可以直接拿真实 QRhi + QRhiTextureRenderTarget 做像素级回读。
//
// 统一着色器（零新 .qsb）：canvas.vert 画全屏三角形，canvas.frag 按
// uniform 里的 destination 采样。每块瓦片 = 一次 draw + 一个 scissor +
// 一个 dynamic uniform offset，插槽 0 固定是「单图 / 总览垫底」帧。
class RhiTileRenderer
{
public:
    // 1（slot 0：单图或总览）+ 256（当前屏内可见瓦片）
    static constexpr int kMaxUniformSlots = 1 + 256;
    // 显存 LRU 上限 ≈ 256 × 256×256×4 ≈ 64 MiB VRAM
    static constexpr int kMaxGpuTiles = 256;

    bool setFrame(const QPixmap &pixmap, const QRectF &destination, const QSizeF &viewportSize,
                  const QColor &backgroundA, const QColor &backgroundB,
                  const QColor &indicatorA, const QColor &indicatorB,
                  int checkerSize, bool nearest);
    // 丢掉当前单图源（只放引用，不释放 GPU 纹理，纹理留给下一帧复用）。
    void clearFrame();
    bool setTiledFrame(quint64 sourceToken, const QPixmap &overview, const QRectF &destination,
                       const QSizeF &viewportSize, const QVector<RhiTileQuad> &tiles,
                       const QColor &backgroundA, const QColor &backgroundB,
                       const QColor &indicatorA, const QColor &indicatorB,
                       int checkerSize, bool nearest);
    void clearTiledState();

    bool render(QRhi *rhi, QRhiCommandBuffer *cb, QRhiRenderTarget *rt,
                const QSizeF &logicalViewport, QString *errorOut);

    void releaseResources();

    int cachedGpuTileCount() const { return int(m_gpuTiles.size()); }
    int lastRenderedTileCount() const { return m_lastRenderedTileCount; }
    bool lastTiledRenderedWithTiles() const { return m_tiledMode && m_lastRenderedTileCount > 0; }
    bool hasFrame() const { return !m_source.isNull(); }
    quint64 tiledSourceToken() const { return m_sourceToken; }
    // 约 256 × 256×256×4 ≈ 64 MiB，按实际纹理字节数再兜一层，防止大块把显存吃满。
    static constexpr qint64 kMaxGpuTileBytes = qint64(64) * 1024 * 1024;

private:
    struct GpuTile
    {
        std::unique_ptr<QRhiTexture> texture;
        std::unique_ptr<QRhiShaderResourceBindings> bindings;
        qint64 cacheKey = 0;
        qint64 bytes = 0;
        bool premultiplied = false;
        quint64 lastUsedFrame = 0;
    };

    bool prepareImageTexture(QRhi *rhi, QRhiResourceUpdateBatch *updates, const QImage &srcImg,
                             std::unique_ptr<QRhiTexture> &tex, bool skipUpload,
                             bool *premultipliedOut, bool *recreatedOut, QString *errorOut);
    bool ensureUniforms(QRhi *rhi, bool *createdOut, QString *errorOut);
    bool ensureSampler(QRhi *rhi, bool *createdOut);
    QRhiShaderResourceBindings *createBindings(QRhi *rhi, QRhiTexture *tex) const;
    bool preparePipeline(QRhi *rhi, QRhiRenderTarget *rt, bool *createdOut, QString *errorOut);
    static std::array<float, 24> buildParams(const QRectF &destination, const QSizeF &viewportSize,
                                             const QColor &backgroundA, const QColor &backgroundB,
                                             const QColor &indicatorA, const QColor &indicatorB,
                                             int checkerSize);
    void clearGpuTiles();
    bool evictGpuTile();

    QRhi *m_rhi = nullptr;
    std::unique_ptr<QRhiBuffer> m_uniforms;
    quint32 m_uniformStride = 0;
    int m_uniformSlots = kMaxUniformSlots;
    std::unique_ptr<QRhiTexture> m_texture;
    std::unique_ptr<QRhiSampler> m_sampler;
    std::unique_ptr<QRhiShaderResourceBindings> m_bindings;
    std::unique_ptr<QRhiGraphicsPipeline> m_pipeline;
    std::array<float, 24> m_params{};
    QPixmap m_source;
    qint64 m_uploadedKey = 0;
    bool m_nearest = false;
    bool m_premultiplied = false;

    // 瓦片态
    bool m_tiledMode = false;
    quint64 m_sourceToken = 0;
    quint64 m_gpuSourceToken = 0;
    bool m_clearGpuTilesPending = false;
    QVector<RhiTileQuad> m_tileQuads;
    std::unordered_map<quint64, GpuTile> m_gpuTiles;
    qint64 m_gpuTileBytes = 0;
    quint64 m_frameCounter = 0;
    int m_lastRenderedTileCount = 0;
};

// Presentation only. ImageCanvas still owns all view geometry and input.
class RhiCanvas final : public QRhiWidget
{
public:
    using TileQuad = RhiTileQuad;

    explicit RhiCanvas(QWidget *parent);
    ~RhiCanvas() override;

    // #96 补充条款 1：显卡单边纹理尺寸上限。QRhi 尚未初始化时按 D3D11 的保守
    // 保底值 16384（真实上限只会更大），初始化后取 QRhi::TextureSizeMax 的实际值。
    static constexpr int kFallbackTextureSizeMax = 16384;
    int maxTextureSize() const;
    // 纯函数（单测用）：任一单边超过 limit 即视为超限（limit<=0 视为未知，不超限）。
    static bool exceedsTextureLimit(const QSize &size, int limit);
    // 最近一次 setFrame 是否因超限被临时抑制：这是「本帧软绘」，不是失败，
    // 绝不发 renderFailed，也不销毁本画布。
    bool frameSuppressedByTextureLimit() const { return m_frameSuppressed; }

    void setFrame(const QPixmap &pixmap, const QRectF &destination,
                  const QColor &backgroundA, const QColor &backgroundB,
                  const QColor &indicatorA, const QColor &indicatorB,
                  int checkerSize, bool nearest);
    // 瓦片态：sourceToken 变了即视为「换源」，旧瓦片显存纹理在下一帧 render 里释放。
    void setTiledFrame(quint64 sourceToken, const QPixmap &overview, const QRectF &destination,
                       const QVector<TileQuad> &tiles, const QColor &backgroundA,
                       const QColor &backgroundB, const QColor &indicatorA,
                       const QColor &indicatorB, int checkerSize, bool nearest);
    void clearTiledState();
    int cachedGpuTileCount() const { return m_renderer.cachedGpuTileCount(); }

    bool frameReady() const { return m_frameReady; }
    QString failureReason() const { return m_failureReason; }

protected:
    void initialize(QRhiCommandBuffer *) override;
    void render(QRhiCommandBuffer *cb) override;
    void releaseResources() override;

private:
    void fail(const QString &reason);

    RhiTileRenderer m_renderer;
    QRhi *m_rhi = nullptr;
    bool m_frameReady = false;
    bool m_frameSuppressed = false;
    QString m_failureReason;
    quint64 m_perfTiledToken = 0;
};
