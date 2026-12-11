#pragma once

#include <QObject>
#include <QPoint>
#include <QRect>
#include <Qt>

class QWidget;

// 无边框窗口的边框缩放（Windows 之外）。
//
// Windows 上这件事由系统完整代劳：WS_THICKFRAME 给出边框，WM_NCHITTEST 把边角
// 翻译成 HTLEFT/HTBOTTOMRIGHT，拖动即原生缩放。Linux/macOS 没有这一层，
// QWidget::setWindowFlags(FramelessWindowHint) 之后窗口就只能拖、不能改大小。
//
// 这里做两件事：
//   1. 自己判命中（离外沿 margin 像素内算边框，四角因此天然同时命中两条边）；
//   2. 优先请窗口管理器代劳（QWindow::startSystemResize，Wayland 上有效，
//      能吃到系统的吸附/边缘平铺）；X11 上 Qt 没实现这条路（直接返回 false），
//      退回自己按拖动量改几何。
//
// 用法：new 出来即自动挂到 QApplication 上（它自己就是事件过滤器），
// 由 window 负责生命周期，跟随 window 一起析构。
class EdgeResizer : public QObject
{
    Q_OBJECT

public:
    explicit EdgeResizer(QWidget *window, int margin = 8, QObject *parent = nullptr);

    bool eventFilter(QObject *watched, QEvent *event) override;

    // 离窗口外沿 margin 内的返回对应的边（可能同时返回两条 = 角），否则为空。
    Qt::Edges edgesAt(const QPoint &globalPos) const;

    bool isResizing() const { return m_resizing; }

private:
    void applyDrag(const QPoint &globalPos);
    void updateCursor(const QPoint &globalPos);
    void clearCursor();

    QWidget *m_window = nullptr;
    int m_margin = 8;
    bool m_cursorActive = false;
    bool m_resizing = false;
    Qt::Edges m_edges;
    QPoint m_pressGlobal;
    QRect m_startGeom;
};
