#pragma once

// S3a：叠在 QGraphicsScene 里的瓦片显示项。
// 场景坐标 = 原图像素坐标（boundingRect = 原图尺寸），所以 ImageCanvas 的
// fit/100%/平移几何直接沿用，不需要第二套缩放状态机。
// 绘制顺序：低清总览垫底 → 只画与视口相交、当前 LOD 命中的瓦片。
// 完全绕开 ImageCanvas 的 m_sourcePixmap 重采样（SamplingTask）。

#include <QGraphicsPixmapItem>
#include <QImage>
#include <QSize>

#include <memory>

class PyramidEngine;

class TiledImageItem : public QGraphicsPixmapItem
{
public:
    TiledImageItem(std::shared_ptr<PyramidEngine> engine, const QSize &sourceSize,
                   int perfSeq, QGraphicsItem *parent = nullptr);
    ~TiledImageItem() override;

    QRectF boundingRect() const override;
    void paint(QPainter *painter, const QStyleOptionGraphicsItem *option,
               QWidget *widget) override;

    void setOverview(const QImage &overview);
    void onTileReady(int level);
    QSize sourceSize() const { return m_sourceSize; }
    PyramidEngine *engine() const { return m_engine.get(); }

private:
    int chooseLevel(qreal viewScale) const;

    std::shared_ptr<PyramidEngine> m_engine;
    QSize m_sourceSize;
    QImage m_overview;
    int m_perfSeq = 0;
    int m_markedLevel = -1;
    bool m_markedFirstTile = false;
    bool m_markedComplete = false;
    bool m_markedDetail = false;
};
