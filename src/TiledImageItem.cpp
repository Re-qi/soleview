#include "TiledImageItem.h"

#include "PerfProbe.h"
#include "PyramidEngine.h"

#include <QPainter>
#include <QStyleOptionGraphicsItem>

#include <cmath>
#include <limits>

TiledImageItem::TiledImageItem(std::shared_ptr<PyramidEngine> engine, const QSize &sourceSize,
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

    if (!m_engine) {
        return;
    }
    const PyramidInfo &info = m_engine->info();
    if (info.levels.isEmpty()) {
        return;
    }

    // 2) 当前视图缩放：QGraphicsView 的 painter 世界变换 m11 即场景→视口倍率。
    const qreal viewScale = painter->worldTransform().m11();
    if (viewScale <= 0.0) {
        return;
    }
    const int levelIndex = chooseLevel(viewScale);
    const PyramidLevel &level = info.levels.at(levelIndex);
    if (level.width <= 0 || level.height <= 0 || level.tileW <= 0 || level.tileH <= 0) {
        return;
    }

    // 每层像素在屏幕上的大小；缩得太狠时只画总览（否则会请求上万个 L0 块）。
    const qreal tileScreenPx = viewScale * qreal(m_sourceSize.width()) / qreal(level.width);
    if (tileScreenPx < 0.33) {
        return;
    }
    if (levelIndex != m_markedLevel) {
        m_markedLevel = levelIndex;
        if (m_engine) {
            m_engine->setActiveLevel(levelIndex);   // 换层即丢弃未开始的旧层请求
        }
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
    const PyramidMath::TileSpan span = PyramidMath::visibleTileSpan(level, exposed, m_sourceSize);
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
            if (!dst.intersects(exposed)) {
                continue;
            }
            painter->drawImage(dst, tile, tile.rect());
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
            PerfProbe::mark(m_perfSeq, "pyramid-tiles-complete",
                            QStringLiteral("L%1 viewport=%2x%3").arg(levelIndex)
                                .arg(option->rect.width()).arg(option->rect.height())
                                .toUtf8().constData());
        }
    }
}
