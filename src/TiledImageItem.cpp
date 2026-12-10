#include "TiledImageItem.h"

#include "ITileSource.h"
#include "PerfProbe.h"

#include <QPainter>
#include <QStyleOptionGraphicsItem>

#include <cmath>
#include <limits>

TiledImageItem::TiledImageItem(std::shared_ptr<ITileSource> engine, const QSize &sourceSize,
                               int perfSeq, QGraphicsItem *parent)
    : QGraphicsPixmapItem(parent)
    , m_engine(std::move(engine))
    , m_sourceSize(sourceSize)
    , m_perfSeq(perfSeq)
{
    setTransformationMode(Qt::SmoothTransformation);
    if (m_engine) {
        m_engine->setTileRequestsEnabled(true);
    }
    // 关键：不开这个 flag 时 option->exposedRect 恒等于整张 boundingRect，
    // 放大后会把「左上角」当成可见区，视口内反而只剩总览垫底。
    setFlag(QGraphicsItem::ItemUsesExtendedStyleOption, true);
}

TiledImageItem::~TiledImageItem()
{
    if (m_engine) {
        m_engine->setTileRequestsEnabled(false);
    }
}

QRectF TiledImageItem::boundingRect() const
{
    return QRectF(0.0, 0.0, qreal(m_sourceSize.width()), qreal(m_sourceSize.height()));
}

void TiledImageItem::setOrientation(int orientation)
{
    m_orientation = (orientation >= 2 && orientation <= 4) ? orientation : 1;
    const qreal w = qreal(m_sourceSize.width());
    const qreal h = qreal(m_sourceSize.height());
    QTransform t;
    switch (m_orientation) {
    case 2:
        t.translate(w, 0.0);
        t.scale(-1.0, 1.0);
        break;
    case 3:
        t.translate(w, h);
        t.scale(-1.0, -1.0);
        break;
    case 4:
        t.translate(0.0, h);
        t.scale(1.0, -1.0);
        break;
    default:
        break;   // 单位变换
    }
    setTransform(t);
    update();
}

void TiledImageItem::onTileReady(int level)
{
    if (level == m_markedLevel) {
        update();   // 旧层结果不触发重绘
    }
}

void TiledImageItem::setOverview(const QImage &overview)
{
    m_overview = overview;
    // 基类的 pixmap 只作为「总览图」的载体（缩略图入口、透明判定会用），
    // 实际绘制由 paint() 负责，boundingRect() 仍是原图尺寸。
    QGraphicsPixmapItem::setPixmap(QPixmap::fromImage(overview));
    update();
}

int TiledImageItem::chooseLevel(qreal viewScale) const
{
    if (!m_engine) {
        return 0;
    }
    return PyramidMath::chooseLevel(m_engine->info().levels, m_sourceSize.width(), viewScale);
}

int TiledImageItem::collectVisibleTiles(const QRectF &exposedScene, qreal viewScale,
                                        QVector<TileDraw> *out)
{
    if (out) {
        out->clear();
    }
    if (exposedScene.isEmpty() || m_sourceSize.isEmpty() || viewScale <= 0.0 || !m_engine) {
        return -1;
    }
    const PyramidInfo &info = m_engine->info();
    if (info.levels.isEmpty()) {
        return -1;
    }

    // 1) 当前视图缩放选层：每个层像素最接近 1 个屏幕像素的那层。
    const int levelIndex = chooseLevel(viewScale);
    const PyramidLevel &level = info.levels.at(levelIndex);
    if (level.width <= 0 || level.height <= 0 || level.tileW <= 0 || level.tileH <= 0) {
        return -1;
    }

    // 每层像素在屏幕上的大小；缩得太狠时只画总览（否则会请求上万个 L0 块）。
    const qreal tileScreenPx = viewScale * qreal(m_sourceSize.width()) / qreal(level.width);
    if (tileScreenPx < 0.33) {
        return -1;
    }

    // 2) LOD 切换：换层即丢弃未开始的旧层请求，并重置本次流程的打点状态。
    if (levelIndex != m_markedLevel) {
        m_markedLevel = levelIndex;
        m_engine->setActiveLevel(levelIndex);
        m_markedFirstTile = false;
        m_markedComplete = false;
        if (m_perfSeq != 0) {
            PerfProbe::mark(m_perfSeq, "pyramid-level",
                            QStringLiteral("L%1 %2x%3").arg(levelIndex)
                                .arg(level.width).arg(level.height)
                                .toUtf8().constData());
        }
    }

    const qreal sx = qreal(m_sourceSize.width()) / qreal(level.width);
    const qreal sy = qreal(m_sourceSize.height()) / qreal(level.height);
    const PyramidMath::TileSpan span = PyramidMath::visibleTileSpan(level, exposedScene, m_sourceSize);
    const int tx0 = span.tx0;
    const int ty0 = span.ty0;
    const int tx1 = span.tx1;
    const int ty1 = span.ty1;

    int missing = 0;
    int requests = 0;
    for (int ty = ty0; ty <= ty1; ++ty) {
        for (int tx = tx0; tx <= tx1; ++tx) {
            if (requests > 160) {
                ++missing;
                continue;   // 防御：异常视口不许无限排队
            }
            const QImage tile = m_engine->cachedTile(levelIndex, tx, ty);
            if (tile.isNull()) {
                ++missing;
                ++requests;
                continue;
            }
            const QRectF dst(tx * level.tileW * sx, ty * level.tileH * sy,
                             tile.width() * sx, tile.height() * sy);
            if (!dst.intersects(exposedScene)) {
                continue;
            }
            if (out) {
                out->append(TileDraw{levelIndex, tx, ty, dst, tile});
            }
            if (!m_markedFirstTile) {
                m_markedFirstTile = true;
                if (m_perfSeq != 0) {
                    PerfProbe::mark(m_perfSeq, "pyramid-tile-first",
                                    QStringLiteral("L%1 %2x%3").arg(levelIndex)
                                        .arg(tx).arg(ty)
                                        .toUtf8().constData());
                }
            }
            if (levelIndex == 0 && !m_markedDetail) {
                m_markedDetail = true;
                if (m_perfSeq != 0) {
                    PerfProbe::mark(m_perfSeq, "pyramid-detail-first", "");
                }
            }
        }
    }
    if (missing == 0 && !m_markedComplete) {
        m_markedComplete = true;
        if (m_perfSeq != 0) {
            const QSizeF exposedPx(exposedScene.width() * viewScale,
                                   exposedScene.height() * viewScale);
            PerfProbe::mark(m_perfSeq, "pyramid-tiles-complete",
                            QStringLiteral("L%1 viewport=%2x%3").arg(levelIndex)
                                .arg(qRound(exposedPx.width())).arg(qRound(exposedPx.height()))
                                .toUtf8().constData());
        }
    }
    return levelIndex;
}

void TiledImageItem::paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *)
{
    const QRectF exposed = option->exposedRect;
    if (exposed.isEmpty() || m_sourceSize.isEmpty()) {
        return;
    }
    painter->setRenderHint(QPainter::SmoothPixmapTransform, true);

    // 1) 低清总览垫底：按暴露区域取总览子矩形，避免每帧整张缩放。
    if (!m_overview.isNull()) {
        const qreal ox = qreal(m_overview.width()) / qreal(m_sourceSize.width());
        const qreal oy = qreal(m_overview.height()) / qreal(m_sourceSize.height());
        const QRectF src(exposed.left() * ox, exposed.top() * oy,
                         exposed.width() * ox, exposed.height() * oy);
        painter->drawImage(exposed, m_overview, src);
    }

    // 2) 复用共享的可见瓦片收集（与 D3D11 画布同一份真源）。
    // QGraphicsView 的 painter 世界变换 m11 即场景→视口倍率；方向 2/3/4 的项目
    // 变换会把它变成负值（镜像/180°），倍率本身取绝对值。
    QVector<TileDraw> draws;
    collectVisibleTiles(exposed, qAbs(painter->worldTransform().m11()), &draws);
    for (const TileDraw &d : draws) {
        painter->drawImage(d.sceneRect, d.tile, d.tile.rect());
    }
}
