#pragma once

// #16 首版：双图并排对比（同步缩放 / 同步平移）。
//
// 复用现有 ImageCanvas（QGraphicsView 子类，滚轮缩放、拖动平移、fit 全部现成），
// 不复制主窗口的画布逻辑。两张图各自独立解码；「同步」按以下口径：
//   - 缩放：源画布 zoomChanged → 目标 setZoom(同一倍率)；
//   - 平移：源画布滚动条变化 → 目标按归一化中心 centerImageAt()，
//     两张图尺寸不同也不会错位。
// 首版只做双图；四图、卷帘、闪烁、Diff 留给后续（见 issue #16）。

#include <QPointF>
#include <QString>
#include <QWidget>

class ImageCanvas;
class QCheckBox;
class QLabel;

class CompareWindow : public QWidget
{
    Q_OBJECT

public:
    explicit CompareWindow(QWidget *parent = nullptr);

    // 两张都给：失败的那张在标题栏给出原因，另一张照常显示。
    bool loadImages(const QString &left, const QString &right);
    bool loadLeft(const QString &path);
    bool loadRight(const QString &path);

    // 离屏验收入口：当前两张图的尺寸、倍率、归一化中心，一行一张。
    QString smokeReport() const;
    // 探针：把 A 缩到 4×（应同步到 B），再把 B 平移到 (0.3,0.7)（应同步到 A）。
    QString syncSelfCheck();

protected:
    void keyPressEvent(QKeyEvent *event) override;

private:
    bool loadInto(ImageCanvas *canvas, QLabel *info, const QString &path);
    void wireCanvas(ImageCanvas *canvas);
    ImageCanvas *other(ImageCanvas *canvas) const;
    static QPointF normalizedCenter(ImageCanvas *canvas);
    void reconcileView();

    ImageCanvas *m_leftCanvas = nullptr;
    ImageCanvas *m_rightCanvas = nullptr;
    QLabel *m_leftInfo = nullptr;
    QLabel *m_rightInfo = nullptr;
    QCheckBox *m_syncZoom = nullptr;
    QCheckBox *m_syncPan = nullptr;
    bool m_syncing = false;
};