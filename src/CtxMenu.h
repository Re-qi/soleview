#pragma once

#include "StyledMenu.h"

#include <QRect>
#include <QVector>

class QWidgetAction;

// 顶层查看器右键菜单：在 StyledMenu 之上只负责**顶部 0~5 格快捷区**。
// ---------------------------------------------------------------------------
// #98 / #99 拆类（2026-12-09）：正文自绘、右边界与宽度口径全部由 StyledMenu 承担，
// 本类不再持有任何「无快捷区菜单」的宽度特例，只保留快捷区相关状态与事件：
//   - 快捷区使用独立 QAction（不与正文共用实例），按钮带 20px 线性图标 + 12px
//     短标签（长语种自动降到 9px），横向等分铺满正文行宽；
//   - 非空时在本菜单顶部插一枚 64px 占位 QWidgetAction（按钮区 59px + 1px 分隔
//     + 4px 间距），并自管悬停/按下/键盘焦点/触发/Tooltip；空列表时占位与整行
//     一起移除，此时 sizeHint() 直接委托 StyledMenu（纯菜单口径，不残留快捷区 QSS）。
//   - 1~5 格时 width 按「快捷行宽 / 正文最宽行 / m_minWidth」三者取大，**不**套用
//     QMenu::sizeHint().width() 下限——带 QSS 单侧 padding 且只剩 1 格时 Qt 会把
//     宽度算成两倍（实测 508px vs 正文 256px）。
// 本类只由 MainWindow::buildContextMenu() 的顶层右键菜单实例化；所有无快捷区的
// 菜单（汉堡菜单、右键菜单的二级/三级子菜单）一律用 StyledMenu。
class CtxMenu : public StyledMenu
{
    Q_OBJECT

public:
    using StyledMenu::Presentation;
    // 兼容别名：正文属性键仍以 CtxMenu::kXxx 书写（组装方与单测不改名）。
    using StyledMenu::kIconProp;
    using StyledMenu::kLabelProp;
    using StyledMenu::kShortcutProp;
    using StyledMenu::kDangerProp;
    using StyledMenu::kRadioProp;
    using StyledMenu::kLockProp;
    using StyledMenu::kIdProp;

    static constexpr const char *kQuickLabelProp = "appmenu.quicklabel"; // 快捷区短标签
    // 快捷区顶部占位（#92 2026-12-09）：以一枚不可激活的 QWidgetAction 精确吃掉
    // 64px 顶部空间，替代此前的不对称 QSS padding-top——后者会让 Qt 在
    // QMenu::sizeHint() 里重复计高，底部多出 60px+ 空黑底；而把高度压回又会让
    // Qt 的 actionAt 命中测试丢掉最后两行（#85）。所有遍历 actions() 的位置
    // （绘制/几何/sizeHint/键盘/菜单可见项守卫/探针）都必须忽略这一项。
    static constexpr const char *kQuickSpacerProp = "appmenu.quickspacer";
    static bool isQuickSpacer(const QAction *action)
    {
        return action && action->property(kQuickSpacerProp).toBool();
    }

    explicit CtxMenu(QWidget *parent = nullptr,
                     Presentation presentation = Presentation::ContextMenu);

    // —— 顶部快捷区（解冻增量 2026-11-14；#70 2026-12-04 放大格；
    //    2026-12-06 收成 5 格：打开/复制/重命名/删除/置顶）——
    void setQuickActions(const QList<QAction *> &acts);
    bool hasQuickArea() const { return !m_quick.isEmpty(); }
    // 探针支持：把键盘焦点放到快捷区第 idx 个可用按钮（-1 清除）。
    // 同时切到键盘导航态，让 2px 焦点环与正文的键盘聚焦口径一致。
    void setQuickFocus(int idx)
    {
        m_quickFocus = idx;
        m_keyboardNavigation = idx >= 0;
    }
    // 探针支持：直接指定快捷区悬停格（-1 交回真实光标位置），
    // 避免高 DPI 下 QCursor::setPos 与逻辑坐标换算导致截图取不到悬停态。
    void setQuickHover(int idx) { m_quickHover = idx; update(); }
    // 探针支持：快捷区按钮矩形（菜单坐标）与绑定动作。
    QRect quickButtonRect(int idx) const;
    QList<QAction *> quickActions() const { return m_quick; }
    // 与鼠标释放同一条触发路径（QAction::trigger + 关闭菜单）；公开给冒烟
    // 探针模拟「从顶部触发」，不绕过任何行为实现。
    void triggerQuick(int idx);

    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    bool isNonBodyAction(const QAction *action) const override;

private:
    QString displayQuickLabel(const QAction *action) const;
    // 快捷区几何：按钮矩形（格数取自 m_quick，等分铺满正文行宽）、下方分隔线 y。
    // 锚点取首条正文行的 actionGeometry（QSS padding 不进 contentsMargins，
    // 以正文行布局为唯一真源，保证绘制/命中/正文三者严格一致）。
    void quickGeometry(QVector<QRect> *buttons, int *sepBelowY) const;
    int quickBodyTop() const;
    int quickIndexAt(const QPoint &pos) const;
    void paintQuickArea(QPainter &painter);
    // 快捷区占位动作的创建 / 置顶 / 摘除（setQuickActions 内部维护）。
    void ensureQuickSpacer();
    void removeQuickSpacer();

    QList<QAction *> m_quick;        // 顶部快捷区绑定的真实动作（顺序=固定顺序）
    QWidgetAction *m_quickSpacer = nullptr; // 顶部 64px 占位（kQuickSpacerProp）
    int m_quickHover = -1;           // 悬停按钮下标
    int m_quickPressed = -1;         // 按下按钮下标
    int m_quickFocus = -1;           // 键盘焦点按钮下标
};
