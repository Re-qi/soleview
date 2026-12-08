#pragma once

#include <QFontMetrics>
#include <QHash>
#include <QMenu>
#include <QRect>
#include <QVector>

class QWidgetAction;

// 应用内右键菜单与顶栏三横菜单共用的自绘层。
// ---------------------------------------------------------------------------
// 只接管绘制与尺寸，导航/级联/快捷键/Esc 仍走 QMenu 原生行为：
//   - 行高 32px、菜单圆角 10px、行圆角 6px、分隔线上下各 4px（几何仍由
//     全局 QSS 的 QMenu 规则给出，绘制在 actionGeometry 的行矩形内完成）；
//   - 16px 线性图标（MenuIcons）+ 14px 标签 + 12px 右对齐快捷键列（最小 76px）；
//   - 勾选用勾、单选用实心圆点，画在快捷键列左侧的独立位置；
//   - 正文键盘选中与悬停共用行底色；
//   - 危险行（删除）：图标危险色、悬停低饱和危险底，文字保持中性；
//   - 禁用行灰色并跳过键盘导航（QMenu 原生已跳过）。
// 显示标签/图标/快捷键通过 QAction 动态属性给定，不改动动作本体文字，
// 因此同一 QAction 挂到其他菜单（顶栏/编辑菜单）不受本设计影响。
class CtxMenu : public QMenu
{
    Q_OBJECT

public:
    enum class Presentation { ContextMenu, OriginalActions };
    explicit CtxMenu(QWidget *parent = nullptr,
                     Presentation presentation = Presentation::ContextMenu);
    void setActionIcon(const QAction *action, const char *iconId);

    // QAction 动态属性键（组装方写入，paintEvent 读取）
    static constexpr const char *kIconProp     = "appmenu.icon";     // MenuIcons id
    static constexpr const char *kLabelProp    = "appmenu.label";    // 显示标签（覆盖 text 的 \t 前段）
    static constexpr const char *kShortcutProp = "appmenu.shortcut"; // 显示快捷键（覆盖 \t 后段/shortcut()）
    static constexpr const char *kDangerProp   = "appmenu.danger";   // 危险行
    static constexpr const char *kRadioProp    = "appmenu.radio";    // 单选（实心圆点）
    static constexpr const char *kLockProp     = "appmenu.lock";     // 标签后画固定锁（设置…）
    static constexpr const char *kQuickLabelProp = "appmenu.quicklabel"; // 快捷区短标签
    static constexpr const char *kIdProp       = "appmenu.id";       // MenuCatalog id（探针按 id 寻址）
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

    // 顶层最小宽 256 / 子菜单最小宽 238（规格）；更宽按最长标签+快捷键列扩。
    void setMinWidth(int w);

    // —— 顶部快捷区（解冻增量 2026-11-14；#70 2026-12-04 放大格；
    //    2026-12-06 收成 5 格：打开/复制/重命名/删除/置顶）——
    // 快捷区使用独立 QAction（不与正文共用实例），按钮带 20px 线性图标 + 12px
    // 短标签（长语种自动降到 9px），横向等分铺满菜单宽度；同时给顶层 item
    // 设 min-width，让正文行宽与快捷区一致，消除右侧箭头列留下的死边。非空时在
    // 本菜单顶部插一枚 64px 占位 QWidgetAction（按钮区 59px + 1px 分隔 + 4px 间距），
    // 并自管悬停/按下/键盘焦点/触发/Tooltip；空列表时占位与整行一起移除。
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
    void showEvent(QShowEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    QString displayLabel(const QAction *action) const;
    QString displayQuickLabel(const QAction *action) const;
    QString displayShortcut(const QAction *action) const;
    bool hasShortcutColumn(const QList<QAction *> &actions) const;
    // 与 paintEvent 同口径复算行内列宽预算；返回需要提示的完整文本，未截断返回空串。
    QString actionToolTip(const QAction *action, const QRect &row,
                          bool shortcutCol, bool arrowCol,
                          const QFontMetrics &fmL, const QFontMetrics &fmS) const;
    // 快捷区几何：按钮矩形（格数取自 m_quick，等分铺满正文行宽）、下方分隔线 y。
    // 锚点取首条正文行的 actionGeometry（QSS padding 不进 contentsMargins，
    // 以正文行布局为唯一真源，保证绘制/命中/正文三者严格一致）。
    void quickGeometry(QVector<QRect> *buttons, int *sepBelowY) const;
    int quickBodyTop() const;
    int quickIndexAt(const QPoint &pos) const;
    // 快捷区占位动作的创建 / 置顶 / 摘除（setQuickActions 内部维护）。
    void ensureQuickSpacer();
    void removeQuickSpacer();

    Presentation m_presentation;
    bool m_keyboardNavigation = false;
    QHash<const QAction *, QString> m_actionIcons;
    int m_minWidth = 0;
    QList<QAction *> m_quick;        // 顶部快捷区绑定的真实动作（顺序=固定顺序）
    QWidgetAction *m_quickSpacer = nullptr; // 顶部 64px 占位（kQuickSpacerProp）
    int m_quickHover = -1;           // 悬停按钮下标
    int m_quickPressed = -1;         // 按下按钮下标
    int m_quickFocus = -1;           // 键盘焦点按钮下标
};
