#pragma once

#include <QColor>
#include <QImage>
#include <QPixmap>
#include <QRhiWidget>
#include <QRectF>
#include <array>
#include <memory>

class QRhiBuffer;
class QRhiGraphicsPipeline;
class QRhiResourceUpdateBatch;
class QRhiSampler;
class QRhiShaderResourceBindings;

// Presentation only. ImageCanvas still owns all view geometry and input.
class RhiCanvas final : public QRhiWidget
{
public:
    explicit RhiCanvas(QWidget *parent);
    ~RhiCanvas() override;

    void setFrame(const QPixmap &pixmap, const QRectF &destination,
                  const QColor &backgroundA, const QColor &backgroundB,
                  const QColor &indicatorA, const QColor &indicatorB,
                  int checkerSize, bool nearest);
    bool frameReady() const { return m_frameReady; }
    QString failureReason() const { return m_failureReason; }

protected:
    void initialize(QRhiCommandBuffer *) override;
    void render(QRhiCommandBuffer *cb) override;
    void releaseResources() override;

private:
    void fail(const QString &reason);
    bool prepareTexture(QRhiResourceUpdateBatch *updates);
    bool preparePipeline();

    QRhi *m_rhi = nullptr;
    std::unique_ptr<QRhiBuffer> m_uniforms;
    std::unique_ptr<QRhiTexture> m_texture;
    std::unique_ptr<QRhiSampler> m_sampler;
    std::unique_ptr<QRhiShaderResourceBindings> m_bindings;
    std::unique_ptr<QRhiGraphicsPipeline> m_pipeline;
    std::array<float, 24> m_params{};
    QPixmap m_source;
    qint64 m_uploadedKey = 0;
    bool m_nearest = false;
    bool m_premultiplied = false;
    bool m_frameReady = false;
    QString m_failureReason;
};
