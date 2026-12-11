#include "EdgeResizer.h"

#include <QApplication>
#include <QCursor>
#include <QEvent>
#include <QMouseEvent>
#include <QWidget>
#include <QWindow>

EdgeResizer::EdgeResizer(QWidget *window, int margin, QObject *parent)
    : QObject(parent)
    , m_window(window)
    , m_margin(margin)
{
    // 挂在应用级：无边框窗口里画布、顶栏各自会吃掉 press，只有应用级过滤器
    // 才抢得到「先看一眼」的机会。
    qApp->installEventFilter(this);
}

Qt::Edges EdgeResizer::edgesAt(const QPoint &globalPos) const
{
    if (!m_window || !m_window->isVisible() || m_window->isMaximized()
        || m_window->isFullScreen()) {
        return {};
    }
    const QRect r = m_window->frameGeometry();
    if (!r.adjusted(-m_margin, -m_margin, m_margin, m_margin).contains(globalPos))
        return {};

    Qt::Edges edges;
    if (globalPos.x() <= r.left() + m_margin)
        edges |= Qt::LeftEdge;
    else if (globalPos.x() >= r.right() - m_margin)
        edges |= Qt::RightEdge;
    if (globalPos.y() <= r.top() + m_margin)
        edges |= Qt::TopEdge;
    else if (globalPos.y() >= r.bottom() - m_margin)
        edges |= Qt::BottomEdge;
    return edges;
}

bool EdgeResizer::eventFilter(QObject *watched, QEvent *event)
{
    if (!m_window)
        return false;

    const QEvent::Type type = event->type();

    // 失活/隐藏时收尾：光标要撤掉（否则样式残留在别的窗口上），
    // 拖到一半的抓取也要放掉，不然鼠标会被这个窗口一直扣着。
    if (type == QEvent::WindowDeactivate || type == QEvent::Hide) {
        if (watched == m_window || watched == m_window->windowHandle()) {
            if (m_resizing) {
                m_resizing = false;
                m_window->releaseMouse();
            }
            clearCursor();
        }
        return false;
    }
    if (type != QEvent::MouseMove && type != QEvent::MouseButtonPress
        && type != QEvent::MouseButtonRelease && type != QEvent::Leave) {
        return false;
    }

    // 接收者有两种：落在画布空白处时是 QWidgetWindow（QWindow），落在具体控件上
    // 才是 QWidget。两者都要认；其它顶层（对话框等）一律不碰。
    QWidget *w = qobject_cast<QWidget *>(watched);
    const bool mine = (watched == m_window) || (watched == m_window->windowHandle())
                      || (w && (w == m_window || m_window->isAncestorOf(w)));
    if (!mine)
        return false;

    if (type == QEvent::Leave) {
        if (!m_resizing)
            clearCursor();
        return false;
    }

    auto *me = static_cast<QMouseEvent *>(event);
    const QPoint gp = me->globalPosition().toPoint();

    if (type == QEvent::MouseButtonRelease) {
        if (!m_resizing || me->button() != Qt::LeftButton)
            return false;
        m_resizing = false;
        m_window->releaseMouse();
        updateCursor(gp);
        return true;
    }

    if (m_resizing) {
        if (type == QEvent::MouseMove) {
            applyDrag(gp);
            return true;
        }
        return false;
    }

    updateCursor(gp);

    if (type == QEvent::MouseButtonPress && me->button() == Qt::LeftButton) {
        const Qt::Edges edges = edgesAt(gp);
        if (edges == Qt::Edges())
            return false;
        // Wayland 上合成器能接管就交给它；X11 上 Qt 未实现，返回 false。
        if (QWindow *win = m_window->windowHandle()) {
            if (win->startSystemResize(edges))
                return true;
        }
        m_resizing = true;
        m_edges = edges;
        m_pressGlobal = gp;
        m_startGeom = m_window->geometry();
        m_window->grabMouse();
        return true;   // 吞掉，别让画布顺手开始平移
    }
    return false;
}

void EdgeResizer::applyDrag(const QPoint &globalPos)
{
    if (!m_window || !m_resizing)
        return;
    const QPoint d = globalPos - m_pressGlobal;
    const int minW = qMax(m_window->minimumWidth(), 1);
    const int minH = qMax(m_window->minimumHeight(), 1);
    int l = m_startGeom.left();
    int t = m_startGeom.top();
    int r = m_startGeom.right();
    int b = m_startGeom.bottom();
    // 对边固定、被拖的一侧跟着走，并夹住最小尺寸（否则能拖成一条线）。
    if (m_edges.testFlag(Qt::LeftEdge))
        l = qMin(l + d.x(), r - minW + 1);
    if (m_edges.testFlag(Qt::RightEdge))
        r = qMax(r + d.x(), l + minW - 1);
    if (m_edges.testFlag(Qt::TopEdge))
        t = qMin(t + d.y(), b - minH + 1);
    if (m_edges.testFlag(Qt::BottomEdge))
        b = qMax(b + d.y(), t + minH - 1);
    m_window->setGeometry(QRect(QPoint(l, t), QPoint(r, b)));
}

void EdgeResizer::updateCursor(const QPoint &globalPos)
{
    const Qt::Edges edges = edgesAt(globalPos);
    if (edges == Qt::Edges()) {
        clearCursor();
        return;
    }
    const bool left = edges.testFlag(Qt::LeftEdge);
    const bool right = edges.testFlag(Qt::RightEdge);
    const bool top = edges.testFlag(Qt::TopEdge);
    const bool bottom = edges.testFlag(Qt::BottomEdge);
    Qt::CursorShape shape = Qt::SizeVerCursor;
    if ((left && top) || (right && bottom))
        shape = Qt::SizeFDiagCursor;
    else if ((right && top) || (left && bottom))
        shape = Qt::SizeBDiagCursor;
    else if (left || right)
        shape = Qt::SizeHorCursor;
    // 用 override 光标而不是 setCursor：画布、顶栏各自设过光标，
    // 逐个改回来容易把人家原本的指针样式弄丢。
    if (m_cursorActive)
        QApplication::changeOverrideCursor(QCursor(shape));
    else {
        QApplication::setOverrideCursor(QCursor(shape));
        m_cursorActive = true;
    }
}

void EdgeResizer::clearCursor()
{
    if (!m_cursorActive)
        return;
    QApplication::restoreOverrideCursor();
    m_cursorActive = false;
}
