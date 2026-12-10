#pragma once

// S3a：叠在 QGraphicsScene 里的瓦片显示项。
// 场景坐标 = 原图像素坐标（boundingRect = 原图尺寸），所以 ImageCanvas 的
// fit/100%/平移几何直接沿用，不需要第二套缩放状态机。
// 绘制顺序：低清总览垫底 → 只画与视口相交、当前 LOD 命中的瓦片。
// 完全绕开 ImageCanvas 的 m_sourcePixmap 重采样（SamplingTask）。
//
// Batch 3：瓦片选择/LOD 切换/请求上限/命中收集全部收进 collectVisibleTiles()，
// QPainter 路径与 D3D11 画布（RhiTileRenderer）共用同一份真源，绝不各写一套。

#include <QGraphicsPixmapItem>
#include <QImage>
#include <QRectF>
#include <QSize>
#include <QVector>

#include <memory>

class ITileSource;

class TiledImageItem : public QGraphicsPixmapItem
{
public:
    // 一块「可以画」的瓦片：层级 + 瓦片行列 + 场景坐标目标框 + 像素。
    struct TileDraw
    {
        int level = 0;
        int tx = 0;
        int ty = 0;
        QRectF sceneRect;
        QImage tile;
    };

    TiledImageItem(std::shared_ptr<ITileSource> engine, const QSize &sourceSize,
                   int perfSeq, QGraphicsItem *parent = nullptr);
    ~TiledImageItem() override;

    QRectF boundingRect() const override;
    void paint(QPainter *painter, const QStyleOptionGraphicsItem *option,
               QWidget *widget) override;

    void setOverview(const QImage &overview);
    void onTileReady(int level);
    QSize sourceSize() const { return m_sourceSize; }
    ITileSource *engine() const { return m_engine.get(); }
    const QImage &overview() const { return m_overview; }

    // EXIF/TIFF 方向 2/3/4（水平镜像 / 180° / 垂直镜像）：只用项目变换表达，
    // 像素与场景矩形都不动——fit/缩放/滚动条/状态尺寸全部沿用原口径。
    // 1 = 原样。调用方保证传入 1..4。
    void setOrientation(int orientation);
    int orientation() const { return m_orientation; }

    // 收集视口内可见瓦片（单真源）：
    //   exposedScene —— 暴露区域（场景=原图像素坐标）
    //   viewScale    —— 场景→视口倍率（QTransform::m11）
    //   out          —— 命中的瓦片，按行优先顺序追加；为 nullptr 时只做选择与打点
    // 返回选中的层号；因缩放过小（tileScreenPx < 0.33）或状态无效而不画瓦片时返回 -1。
    int collectVisibleTiles(const QRectF &exposedScene, qreal viewScale, QVector<TileDraw> *out);

private:
    int chooseLevel(qreal viewScale) const;

    std::shared_ptr<ITileSource> m_engine;
    QSize m_sourceSize;
    QImage m_overview;
    int m_perfSeq = 0;
    int m_orientation = 1;
    int m_markedLevel = -1;
    bool m_markedFirstTile = false;
    bool m_markedComplete = false;
    bool m_markedDetail = false;
};
