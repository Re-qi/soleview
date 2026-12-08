#include "RhiCanvas.h"

#include "PerfProbe.h"
#include "RhiTileMath.h"

#include <QFile>
#include <QVector>
#include <rhi/qrhi.h>

#include <algorithm>
#include <cstring>

namespace {

QShader loadShader(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QShader::fromSerialized(file.readAll()) : QShader();
}

void setColor(float *dest, const QColor &color)
{
    dest[0] = float(color.redF());
    dest[1] = float(color.greenF());
    dest[2] = float(color.blueF());
    dest[3] = 1.0f;
}

bool sameTiles(const QVector<RhiTileQuad> &a, const QVector<RhiTileQuad> &b)
{
    if (a.size() != b.size()) {
        return false;
    }
    for (int i = 0; i < a.size(); ++i) {
        if (a.at(i).id != b.at(i).id || a.at(i).cacheKey != b.at(i).cacheKey
            || a.at(i).destination != b.at(i).destination) {
            return false;
        }
    }
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// RhiTileRenderer
// ---------------------------------------------------------------------------

std::array<float, 24> RhiTileRenderer::buildParams(const QRectF &destination,
                                                   const QSizeF &viewportSize,
                                                   const QColor &backgroundA,
                                                   const QColor &backgroundB,
                                                   const QColor &indicatorA,
                                                   const QColor &indicatorB,
                                                   int checkerSize)
{
    const QRectF dst = RhiTileMath::expandDestinationForShader(destination);
    std::array<float, 24> params{
        float(dst.x()), float(dst.y()), float(dst.width()), float(dst.height()),
        float(viewportSize.width()), float(viewportSize.height()), float(checkerSize), 0.0f
    };
    setColor(params.data() + 8, backgroundA);
    setColor(params.data() + 12, backgroundB);
    setColor(params.data() + 16, indicatorA);
    setColor(params.data() + 20, indicatorB);
    return params;
}

bool RhiTileRenderer::prepareImageTexture(QRhi *rhi, QRhiResourceUpdateBatch *updates,
                                          const QImage &srcImg, std::unique_ptr<QRhiTexture> &tex,
                                          bool skipUpload, bool *premultipliedOut,
                                          bool *recreatedOut, QString *errorOut)
{
    *recreatedOut = false;
    QImage image = srcImg;
    if (image.isNull()) {
        if (errorOut) {
            *errorOut = QStringLiteral("空纹理源");
        }
        return false;
    }
    const int limit = rhi->resourceLimit(QRhi::TextureSizeMax);
    if (image.width() > limit || image.height() > limit) {
        if (errorOut) {
            *errorOut = QStringLiteral("图片超过显卡纹理尺寸上限");
        }
        return false;
    }
    QRhiTexture::Format format = QRhiTexture::BGRA8;
    const bool premultiplied = image.format() == QImage::Format_ARGB32_Premultiplied
                              || image.format() == QImage::Format_RGBA8888_Premultiplied;
    *premultipliedOut = premultiplied;
    if ((image.format() != QImage::Format_ARGB32 && image.format() != QImage::Format_RGB32
         && image.format() != QImage::Format_ARGB32_Premultiplied)
        || !rhi->isTextureFormatSupported(format)) {
        format = QRhiTexture::RGBA8;
        image.convertTo(premultiplied ? QImage::Format_RGBA8888_Premultiplied
                                      : QImage::Format_RGBA8888);
    }
    if (!tex || tex->pixelSize() != image.size() || tex->format() != format) {
        tex.reset(rhi->newTexture(format, image.size()));
        if (!tex->create()) {
            if (errorOut) {
                *errorOut = QStringLiteral("显卡纹理分配失败");
            }
            return false;
        }
        *recreatedOut = true;
        skipUpload = false;
    }
    if (!skipUpload) {
        updates->uploadTexture(tex.get(), image);
    }
    return true;
}

bool RhiTileRenderer::ensureUniforms(QRhi *rhi, bool *createdOut, QString *errorOut)
{
    *createdOut = false;
    if (m_uniforms) {
        return true;
    }
    m_uniformStride = quint32(rhi->ubufAligned(int(sizeof(m_params))));
    if (m_uniformStride < sizeof(m_params)) {
        m_uniformStride = quint32(sizeof(m_params));
    }
    int slotCount = kMaxUniformSlots;
    const int maxRange = rhi->resourceLimit(QRhi::MaxUniformBufferRange);
    if (maxRange > 0) {
        slotCount = qBound(1, maxRange / int(m_uniformStride), kMaxUniformSlots);
    }
    m_uniformSlots = slotCount;
    m_uniforms.reset(rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer,
                                    quint32(slotCount) * m_uniformStride));
    if (!m_uniforms->create()) {
        if (errorOut) {
            *errorOut = QStringLiteral("动态 Uniform 缓冲分配失败");
        }
        return false;
    }
    *createdOut = true;
    return true;
}

bool RhiTileRenderer::ensureSampler(QRhi *rhi, bool *createdOut)
{
    *createdOut = false;
    if (m_sampler) {
        return true;
    }
    const auto filter = m_nearest ? QRhiSampler::Nearest : QRhiSampler::Linear;
    m_sampler.reset(rhi->newSampler(filter, filter, QRhiSampler::None,
                                    QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
    if (!m_sampler->create()) {
        return false;
    }
    *createdOut = true;
    return true;
}

QRhiShaderResourceBindings *RhiTileRenderer::createBindings(QRhi *rhi, QRhiTexture *tex) const
{
    using Binding = QRhiShaderResourceBinding;
    auto *srb = rhi->newShaderResourceBindings();
    // 插槽 0 一律带动态偏移，总览 SRB 与全部瓦片 SRB 的布局完全一致。
    srb->setBindings({
        Binding::uniformBufferWithDynamicOffset(0, Binding::FragmentStage, m_uniforms.get(),
                                                quint32(sizeof(m_params))),
        Binding::sampledTexture(1, Binding::FragmentStage, tex, m_sampler.get())
    });
    return srb;
}

bool RhiTileRenderer::preparePipeline(QRhi *rhi, QRhiRenderTarget *rt, bool *createdOut,
                                      QString *errorOut)
{
    *createdOut = false;
    QRhiRenderPassDescriptor *desc = rt->renderPassDescriptor();
    if (m_pipeline && m_pipeline->renderPassDescriptor() == desc) {
        return true;
    }
    const QShader vertex = loadShader(QStringLiteral(":/rhi/canvas.vert.qsb"));
    const QShader fragment = loadShader(QStringLiteral(":/rhi/canvas.frag.qsb"));
    if (!vertex.isValid() || !fragment.isValid()) {
        if (errorOut) {
            *errorOut = QStringLiteral("RHI 着色器加载失败");
        }
        return false;
    }
    m_pipeline.reset(rhi->newGraphicsPipeline());
    m_pipeline->setShaderStages({{QRhiShaderStage::Vertex, vertex},
                                 {QRhiShaderStage::Fragment, fragment}});
    m_pipeline->setShaderResourceBindings(m_bindings.get());
    m_pipeline->setRenderPassDescriptor(desc);
    m_pipeline->setSampleCount(rt->sampleCount());
    m_pipeline->setFlags(QRhiGraphicsPipeline::UsesScissor);
    if (!m_pipeline->create()) {
        if (errorOut) {
            *errorOut = QStringLiteral("显卡画布渲染管线创建失败");
        }
        return false;
    }
    *createdOut = true;
    return true;
}

void RhiTileRenderer::clearGpuTiles()
{
    m_gpuTiles.clear();
    m_gpuTileBytes = 0;
}

bool RhiTileRenderer::evictGpuTile()
{
    auto best = m_gpuTiles.end();
    for (auto it = m_gpuTiles.begin(); it != m_gpuTiles.end(); ++it) {
        if (it->second.lastUsedFrame == m_frameCounter) {
            continue;
        }
        if (best == m_gpuTiles.end() || it->second.lastUsedFrame < best->second.lastUsedFrame) {
            best = it;
        }
    }
    if (best == m_gpuTiles.end()) {
        return false;
    }
    m_gpuTileBytes -= best->second.bytes;
    m_gpuTiles.erase(best);
    return true;
}

bool RhiTileRenderer::setFrame(const QPixmap &pixmap, const QRectF &destination,
                               const QSizeF &viewportSize, const QColor &backgroundA,
                               const QColor &backgroundB, const QColor &indicatorA,
                               const QColor &indicatorB, int checkerSize, bool nearest)
{
    const auto params = buildParams(destination, viewportSize, backgroundA, backgroundB,
                                    indicatorA, indicatorB, checkerSize);
    if (!m_tiledMode && m_source.cacheKey() == pixmap.cacheKey() && m_params == params
        && m_nearest == nearest) {
        return false;
    }
    if (m_tiledMode) {
        m_clearGpuTilesPending = true;
    }
    if (m_nearest != nearest) {
        m_nearest = nearest;
        m_sampler.reset();
        m_bindings.reset();
        m_pipeline.reset();
        m_clearGpuTilesPending = true;
    }
    m_tiledMode = false;
    m_tileQuads.clear();
    m_source = pixmap;
    m_params = params;
    return true;
}

void RhiTileRenderer::clearFrame()
{
    m_source = QPixmap();
    m_uploadedKey = 0;
}

bool RhiTileRenderer::setTiledFrame(quint64 sourceToken, const QPixmap &overview,
                                    const QRectF &destination, const QSizeF &viewportSize,
                                    const QVector<RhiTileQuad> &tiles,
                                    const QColor &backgroundA, const QColor &backgroundB,
                                    const QColor &indicatorA, const QColor &indicatorB,
                                    int checkerSize, bool nearest)
{
    const auto params = buildParams(destination, viewportSize, backgroundA, backgroundB,
                                    indicatorA, indicatorB, checkerSize);
    const bool tokenChanged = sourceToken != m_sourceToken;
    if (m_tiledMode && !tokenChanged && m_source.cacheKey() == overview.cacheKey()
        && m_params == params && m_nearest == nearest && sameTiles(m_tileQuads, tiles)) {
        return false;
    }
    if (tokenChanged || !m_tiledMode) {
        m_clearGpuTilesPending = true;
    }
    if (m_nearest != nearest) {
        m_nearest = nearest;
        m_sampler.reset();
        m_bindings.reset();
        m_pipeline.reset();
        m_clearGpuTilesPending = true;
    }
    m_tiledMode = true;
    m_sourceToken = sourceToken;
    m_source = overview;
    m_params = params;
    m_tileQuads = tiles;
    return true;
}

void RhiTileRenderer::clearTiledState()
{
    m_tiledMode = false;
    m_tileQuads.clear();
    m_clearGpuTilesPending = true;
    m_gpuSourceToken = 0;
    clearGpuTiles();   // 立即还显存，不能等下一次 render（画布可能就此隐藏）
    m_source = QPixmap();
    m_uploadedKey = 0;
}

bool RhiTileRenderer::render(QRhi *rhi, QRhiCommandBuffer *cb, QRhiRenderTarget *rt,
                             const QSizeF &logicalViewport, QString *errorOut)
{
    m_lastRenderedTileCount = 0;
    const auto setError = [errorOut](const QString &text) {
        if (errorOut) {
            *errorOut = text;
        }
    };
    if (!rhi || !cb || !rt) {
        setError(QStringLiteral("D3D11 上下文未就绪"));
        return false;
    }
    if (m_source.isNull()) {
        setError(QStringLiteral("没有可绘制的画面"));
        return false;
    }
    if (m_rhi != rhi) {
        releaseResources();
        m_rhi = rhi;
    }

    if (!m_tiledMode || m_clearGpuTilesPending || m_sourceToken != m_gpuSourceToken) {
        clearGpuTiles();
    }
    m_clearGpuTilesPending = false;

    QRhiResourceUpdateBatch *updates = rhi->nextResourceUpdateBatch();
    const qint64 sourceKey = m_source.cacheKey();
    const bool skipUpload = m_texture && m_uploadedKey == sourceKey;
    bool textureRecreated = false;
    if (!prepareImageTexture(rhi, updates, m_source.toImage(), m_texture, skipUpload,
                             &m_premultiplied, &textureRecreated, errorOut)) {
        updates->release();
        return false;
    }
    m_uploadedKey = sourceKey;
    if (textureRecreated) {
        m_bindings.reset();
        m_pipeline.reset();
    }

    bool uniformsCreated = false;
    if (!ensureUniforms(rhi, &uniformsCreated, errorOut)) {
        updates->release();
        return false;
    }
    if (uniformsCreated) {
        clearGpuTiles();
    }
    bool samplerCreated = false;
    if (!ensureSampler(rhi, &samplerCreated)) {
        setError(QStringLiteral("采样器创建失败"));
        updates->release();
        return false;
    }
    if (samplerCreated) {
        m_bindings.reset();
        m_pipeline.reset();
        clearGpuTiles();
    }
    if (!m_bindings) {
        m_bindings.reset(createBindings(rhi, m_texture.get()));
        if (!m_bindings->create()) {
            setError(QStringLiteral("着色器资源绑定创建失败"));
            updates->release();
            return false;
        }
    }
    bool pipelineCreated = false;
    if (!preparePipeline(rhi, rt, &pipelineCreated, errorOut)) {
        updates->release();
        return false;
    }
    (void)pipelineCreated;

    const QSize rtPixel = rt->pixelSize();
    QSizeF viewport = logicalViewport;
    if (viewport.width() <= 0.0 || viewport.height() <= 0.0) {
        viewport = QSizeF(rtPixel.width(), rtPixel.height());
    }

    struct PreparedTile
    {
        QRhiShaderResourceBindings *bindings = nullptr;
        RhiTileMath::ScissorRect scissor;
        QRectF destination;
        bool premultiplied = false;
    };
    QVector<PreparedTile> prepared;
    if (m_tiledMode) {
        const int maxTiles = qMax(0, m_uniformSlots - 1);
        prepared.reserve(qMin(maxTiles, m_tileQuads.size()));
        for (const RhiTileQuad &quad : m_tileQuads) {
            if (prepared.size() >= maxTiles) {
                break;
            }
            const RhiTileMath::ScissorRect scissor =
                RhiTileMath::computeTileScissor(quad.destination, viewport, rtPixel);
            if (scissor.empty()) {
                continue;
            }
            auto it = m_gpuTiles.find(quad.id);
            if (it != m_gpuTiles.end() && it->second.cacheKey != quad.cacheKey) {
                m_gpuTileBytes -= it->second.bytes;
                m_gpuTiles.erase(it);
                it = m_gpuTiles.end();
            }
            if (it == m_gpuTiles.end()) {
                while (m_gpuTiles.size() >= kMaxGpuTiles
                       || (m_gpuTileBytes > kMaxGpuTileBytes && !m_gpuTiles.empty())) {
                    if (!evictGpuTile()) {
                        break;
                    }
                }
                GpuTile tile;
                bool tileRecreated = false;
                if (!prepareImageTexture(rhi, updates, quad.image, tile.texture, false,
                                         &tile.premultiplied, &tileRecreated, errorOut)) {
                    updates->release();
                    return false;
                }
                tile.cacheKey = quad.cacheKey;
                tile.bytes = qint64(quad.image.width()) * qint64(quad.image.height()) * 4;
                tile.lastUsedFrame = m_frameCounter;
                tile.bindings.reset(createBindings(rhi, tile.texture.get()));
                if (!tile.bindings->create()) {
                    setError(QStringLiteral("瓦片着色器资源绑定创建失败"));
                    updates->release();
                    return false;
                }
                it = m_gpuTiles.emplace(quad.id, std::move(tile)).first;
                m_gpuTileBytes += it->second.bytes;
            } else {
                it->second.lastUsedFrame = m_frameCounter;
            }
            prepared.append(PreparedTile{it->second.bindings.get(), scissor, quad.destination,
                                         it->second.premultiplied});
        }
    }

    // 动态 UBO：槽 0 = 总览/单图，槽 1..N = 瓦片；每槽 stride 对齐且布局相同。
    const int activeSlots = 1 + prepared.size();
    QByteArray ubo(activeSlots * int(m_uniformStride), Qt::Uninitialized);
    const auto writeSlot = [&](int slot, const std::array<float, 24> &p) {
        std::memcpy(ubo.data() + slot * int(m_uniformStride), p.data(), sizeof(p));
    };
    std::array<float, 24> base = m_params;
    base[7] = m_premultiplied ? 1.0f : 0.0f;
    writeSlot(0, base);
    for (int i = 0; i < prepared.size(); ++i) {
        std::array<float, 24> p = base;
        const QRectF dst = RhiTileMath::expandDestinationForShader(prepared.at(i).destination);
        p[0] = float(dst.x());
        p[1] = float(dst.y());
        p[2] = float(dst.width());
        p[3] = float(dst.height());
        p[7] = prepared.at(i).premultiplied ? 1.0f : 0.0f;
        writeSlot(i + 1, p);
    }
    updates->updateDynamicBuffer(m_uniforms.get(), 0, quint32(ubo.size()), ubo.constData());

    const QColor backdrop = QColor::fromRgbF(m_params[8], m_params[9], m_params[10]);
    cb->beginPass(rt, backdrop, {1.0f, 0}, updates);
    cb->setGraphicsPipeline(m_pipeline.get());
    cb->setViewport({0.0f, 0.0f, float(rtPixel.width()), float(rtPixel.height())});
    cb->setScissor(QRhiScissor(0, 0, rtPixel.width(), rtPixel.height()));
    {
        const QRhiCommandBuffer::DynamicOffset offset(0, 0);
        cb->setShaderResources(m_bindings.get(), 1, &offset);
        cb->draw(3);
    }
    for (int i = 0; i < prepared.size(); ++i) {
        const QRhiCommandBuffer::DynamicOffset offset(0, quint32((i + 1) * m_uniformStride));
        const RhiTileMath::ScissorRect &s = prepared.at(i).scissor;
        cb->setShaderResources(prepared.at(i).bindings, 1, &offset);
        cb->setScissor(QRhiScissor(s.x, s.y, s.w, s.h));
        cb->draw(3);
    }
    cb->endPass();

    m_lastRenderedTileCount = prepared.size();
    m_gpuSourceToken = m_sourceToken;
    ++m_frameCounter;
    return true;
}

void RhiTileRenderer::releaseResources()
{
    m_pipeline.reset();
    m_bindings.reset();
    m_sampler.reset();
    m_texture.reset();
    m_uniforms.reset();
    clearGpuTiles();
    m_rhi = nullptr;
    m_uniformStride = 0;
    m_uniformSlots = kMaxUniformSlots;
    m_uploadedKey = 0;
}

// ---------------------------------------------------------------------------
// RhiCanvas
// ---------------------------------------------------------------------------

RhiCanvas::RhiCanvas(QWidget *parent)
    : QRhiWidget(parent)
{
    setApi(Api::Direct3D11);
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFocusPolicy(Qt::NoFocus);
}

RhiCanvas::~RhiCanvas()
{
    releaseResources();
}

int RhiCanvas::maxTextureSize() const
{
    if (m_rhi) {
        const int limit = m_rhi->resourceLimit(QRhi::TextureSizeMax);
        if (limit > 0) {
            return limit;
        }
    }
    // 未初始化（首帧前）按 D3D11 的保守保底值处理：宁可让超大图先软绘一帧，
    // 也不要把「未知」当成「无上限」交给 prepareImageTexture 去撞 renderFailed。
    return kFallbackTextureSizeMax;
}

bool RhiCanvas::exceedsTextureLimit(const QSize &size, int limit)
{
    if (size.isEmpty() || limit <= 0) {
        return false;
    }
    return size.width() > limit || size.height() > limit;
}

void RhiCanvas::setFrame(const QPixmap &pixmap, const QRectF &destination,
                         const QColor &backgroundA, const QColor &backgroundB,
                         const QColor &indicatorA, const QColor &indicatorB,
                         int checkerSize, bool nearest)
{
    m_frameSuppressed = false;
    // #96 补充条款 1：整单边超显卡纹理上限时本帧临时软绘。
    // 关键：绝不走到 render() 的 prepareImageTexture 失败分支——那会 emit
    // renderFailed，ImageCanvas 收到后永久销毁本画布，切回瓦片源或下一张普通图
    // 都回不到 GPU 加速。
    if (!pixmap.isNull() && exceedsTextureLimit(pixmap.size(), maxTextureSize())) {
        m_frameSuppressed = true;
        m_renderer.clearFrame();
        hide();
        return;
    }
    if (!m_renderer.setFrame(pixmap, destination, QSizeF(width(), height()),
                             backgroundA, backgroundB, indicatorA, indicatorB,
                             checkerSize, nearest)) {
        return;
    }
    update();
}

void RhiCanvas::setTiledFrame(quint64 sourceToken, const QPixmap &overview,
                              const QRectF &destination, const QVector<TileQuad> &tiles,
                              const QColor &backgroundA, const QColor &backgroundB,
                              const QColor &indicatorA, const QColor &indicatorB,
                              int checkerSize, bool nearest)
{
    m_frameSuppressed = false;
    if (!m_renderer.setTiledFrame(sourceToken, overview, destination, QSizeF(width(), height()),
                                  tiles, backgroundA, backgroundB, indicatorA, indicatorB,
                                  checkerSize, nearest)) {
        return;
    }
    update();
}

void RhiCanvas::clearTiledState()
{
    m_renderer.clearTiledState();
}

void RhiCanvas::initialize(QRhiCommandBuffer *)
{
    if (m_rhi != rhi()) {
        m_renderer.releaseResources();
        m_rhi = rhi();
    }
}

void RhiCanvas::fail(const QString &reason)
{
    if (m_failureReason.isEmpty()) {
        m_failureReason = reason;
        m_frameReady = false;
        emit renderFailed();
    }
}

void RhiCanvas::render(QRhiCommandBuffer *cb)
{
    if (!m_renderer.hasFrame() || !m_failureReason.isEmpty()) {
        return;
    }
    if (!m_rhi || m_rhi->backend() != QRhi::D3D11 || !renderTarget()) {
        fail(tr("D3D11 初始化失败"));
        return;
    }
    QString error;
    if (!m_renderer.render(m_rhi, cb, renderTarget(), QSizeF(width(), height()), &error)) {
        fail(error.isEmpty() ? tr("显卡画布渲染失败") : error);
        return;
    }
    if (!m_frameReady) {
        const QByteArray detail = m_rhi->driverInfo().deviceName + " dpr="
                                  + QByteArray::number(devicePixelRatioF(), 'f', 2);
        PerfProbe::mark(PerfProbe::currentSeq(), "rhi-first-frame", detail.constData());
        m_frameReady = true;
    }
    if (m_renderer.lastTiledRenderedWithTiles()
        && m_perfTiledToken != m_renderer.tiledSourceToken()) {
        m_perfTiledToken = m_renderer.tiledSourceToken();
        const QByteArray detail = QByteArray::number(m_renderer.lastRenderedTileCount())
                                  + " tiles token=" + QByteArray::number(m_perfTiledToken);
        PerfProbe::mark(PerfProbe::currentSeq(), "rhi-tiled-frame", detail.constData());
    }
}

void RhiCanvas::releaseResources()
{
    m_renderer.releaseResources();
    m_rhi = nullptr;
    m_frameReady = false;
    m_frameSuppressed = false;
    m_perfTiledToken = 0;
}
