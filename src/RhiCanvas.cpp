#include "RhiCanvas.h"

#include "PerfProbe.h"

#include <QFile>
#include <rhi/qrhi.h>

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

} // namespace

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

void RhiCanvas::setFrame(const QPixmap &pixmap, const QRectF &destination,
                         const QColor &backgroundA, const QColor &backgroundB,
                         const QColor &indicatorA, const QColor &indicatorB,
                         int checkerSize, bool nearest)
{
    std::array<float, 24> params{
        float(destination.x()), float(destination.y()), float(destination.width()),
        float(destination.height()), float(width()), float(height()), float(checkerSize), 0.0f
    };
    setColor(params.data() + 8, backgroundA);
    setColor(params.data() + 12, backgroundB);
    setColor(params.data() + 16, indicatorA);
    setColor(params.data() + 20, indicatorB);
    if (m_nearest != nearest) {
        m_nearest = nearest;
        m_pipeline.reset();
        m_bindings.reset();
        m_sampler.reset();
    } else if (m_source.cacheKey() == pixmap.cacheKey() && m_params == params) {
        return;
    }
    m_source = pixmap;
    m_params = params;
    update();
}

void RhiCanvas::initialize(QRhiCommandBuffer *)
{
    if (m_rhi != rhi()) {
        releaseResources();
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

bool RhiCanvas::prepareTexture(QRhiResourceUpdateBatch *updates)
{
    if (m_texture && m_uploadedKey == m_source.cacheKey()) {
        return true;
    }
    const int limit = m_rhi->resourceLimit(QRhi::TextureSizeMax);
    if (m_source.width() > limit || m_source.height() > limit) {
        fail(tr("图片超过显卡纹理尺寸上限"));
        return false;
    }
    QImage image = m_source.toImage();
    QRhiTexture::Format format = QRhiTexture::BGRA8;
    m_premultiplied = image.format() == QImage::Format_ARGB32_Premultiplied
                      || image.format() == QImage::Format_RGBA8888_Premultiplied;
    if ((image.format() != QImage::Format_ARGB32 && image.format() != QImage::Format_RGB32
         && image.format() != QImage::Format_ARGB32_Premultiplied)
        || !m_rhi->isTextureFormatSupported(format)) {
        format = QRhiTexture::RGBA8;
        image.convertTo(m_premultiplied ? QImage::Format_RGBA8888_Premultiplied
                                        : QImage::Format_RGBA8888);
    }
    if (!m_texture || m_texture->pixelSize() != image.size() || m_texture->format() != format) {
        m_pipeline.reset();
        m_bindings.reset();
        m_texture.reset(m_rhi->newTexture(format, image.size()));
        if (image.isNull() || !m_texture->create()) {
            fail(tr("显卡纹理分配失败"));
            return false;
        }
    }
    updates->uploadTexture(m_texture.get(), image);
    m_uploadedKey = m_source.cacheKey();
    return true;
}

bool RhiCanvas::preparePipeline()
{
    auto *descriptor = renderTarget()->renderPassDescriptor();
    if (m_pipeline && m_pipeline->renderPassDescriptor() == descriptor) {
        return true;
    }
    if (!m_uniforms) {
        m_uniforms.reset(m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer,
                                          quint32(sizeof(m_params))));
        if (!m_uniforms->create()) {
            return false;
        }
    }
    if (!m_sampler) {
        const auto filter = m_nearest ? QRhiSampler::Nearest : QRhiSampler::Linear;
        m_sampler.reset(m_rhi->newSampler(filter, filter, QRhiSampler::None,
                                          QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
        if (!m_sampler->create()) {
            return false;
        }
    }
    if (!m_bindings) {
        m_bindings.reset(m_rhi->newShaderResourceBindings());
        using Binding = QRhiShaderResourceBinding;
        m_bindings->setBindings({
            Binding::uniformBuffer(0, Binding::FragmentStage, m_uniforms.get()),
            Binding::sampledTexture(1, Binding::FragmentStage, m_texture.get(), m_sampler.get())
        });
        if (!m_bindings->create()) {
            return false;
        }
    }
    const QShader vertex = loadShader(QStringLiteral(":/rhi/canvas.vert.qsb"));
    const QShader fragment = loadShader(QStringLiteral(":/rhi/canvas.frag.qsb"));
    if (!vertex.isValid() || !fragment.isValid()) {
        return false;
    }
    m_pipeline.reset(m_rhi->newGraphicsPipeline());
    m_pipeline->setShaderStages({{QRhiShaderStage::Vertex, vertex},
                                 {QRhiShaderStage::Fragment, fragment}});
    m_pipeline->setShaderResourceBindings(m_bindings.get());
    m_pipeline->setRenderPassDescriptor(descriptor);
    m_pipeline->setSampleCount(renderTarget()->sampleCount());
    return m_pipeline->create();
}

void RhiCanvas::render(QRhiCommandBuffer *cb)
{
    if (m_source.isNull() || !m_failureReason.isEmpty()) {
        return;
    }
    if (!m_rhi || m_rhi->backend() != QRhi::D3D11 || !renderTarget()) {
        fail(tr("D3D11 初始化失败"));
        return;
    }
    auto *updates = m_rhi->nextResourceUpdateBatch();
    if (!prepareTexture(updates) || !preparePipeline()) {
        updates->release();
        fail(tr("显卡画布渲染管线初始化失败"));
        return;
    }
    auto params = m_params;
    params[7] = m_premultiplied ? 1.0f : 0.0f;
    updates->updateDynamicBuffer(m_uniforms.get(), 0, quint32(sizeof(params)), params.data());
    const QSize size = renderTarget()->pixelSize();
    cb->beginPass(renderTarget(), Qt::black, {1.0f, 0}, updates);
    cb->setGraphicsPipeline(m_pipeline.get());
    cb->setViewport({0, 0, float(size.width()), float(size.height())});
    cb->setShaderResources();
    cb->draw(3);
    cb->endPass();
    if (!m_frameReady) {
        const QByteArray detail = m_rhi->driverInfo().deviceName + " dpr="
                                  + QByteArray::number(devicePixelRatioF(), 'f', 2);
        PerfProbe::mark(PerfProbe::currentSeq(), "rhi-first-frame", detail.constData());
    }
    m_frameReady = true;
}

void RhiCanvas::releaseResources()
{
    m_pipeline.reset();
    m_bindings.reset();
    m_sampler.reset();
    m_texture.reset();
    m_uniforms.reset();
    m_rhi = nullptr;
    m_uploadedKey = 0;
    m_frameReady = false;
}
