#pragma once

// SoleView 深色视觉层（Win11 原型对齐）
// ---------------------------------------------------------------------------
// 颜色/圆角/字号全部取自二级界面原型 Temp/soleview-secondary-prototype.html 的 :root，
// 这里是唯一真源：任何界面都用这里的令牌，不要再各自硬编码颜色。
//
// 用法：
//   Theme::apply() 已把 appQss() 装到 qApp 上（菜单/提示/滚动条/对话框底座）；
//   对话框内部用 dialogQss()，浮层面板用 panelQss()，各自 setStyleSheet 即可。
// ---------------------------------------------------------------------------

#include <QColor>
#include <QFont>
#include <QMenu>
#include <QPalette>
#include <QString>

#if defined(Q_OS_WIN)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <dwmapi.h>
#endif

namespace UiStyle {

// —— 主题模式（2026-11-04 起支持浅色）——
// Theme::apply 切换；色板函数与三套 QSS 按它出深/浅两套值。
// 原则：深色值与历史常量逐字节一致（保证深色零回归），浅色值另起一套。
enum class Scheme { Dark, Light };
inline Scheme &activeScheme() { static Scheme s = Scheme::Dark; return s; }
inline void setScheme(Scheme s) { activeScheme() = s; }
inline bool isLight() { return activeScheme() == Scheme::Light; }
inline const char *pick(const char *dark, const char *light)
{
    return isLight() ? light : dark;
}

// 磨砂材质开关（config/ui/blur_material）。只影响右键菜单与信息浮层：
// 开 → 菜单半透明 + 尝试 DWM Acrylic；关 → 纯色不透明。
// 由 MainWindow::applyRuntimeSettings 在启动/保存设置后写入，appQss() 与
// polishMenu() 都读这里，避免各处重复拷配置。
inline bool &blurMaterial()
{
    static bool on = false;
    return on;
}
inline void setBlurMaterial(bool on) { blurMaterial() = on; }

// QMenu 圆角要干净，必须让窗口本身透明且无边框（否则四角露出黑底）。
inline void polishMenu(QMenu *menu)
{
    if (!menu) {
        return;
    }
    menu->setAttribute(Qt::WA_TranslucentBackground, true);
    menu->setWindowFlag(Qt::FramelessWindowHint, true);
    menu->setWindowFlag(Qt::NoDropShadowWindowHint, true);
#if defined(Q_OS_WIN)
    if (blurMaterial()) {
        // 真正的亚克力必须由 DWM 合成，QSS 只能给半透明底。窗口句柄在首次
        // winId() 时创建；失败（Win10 / 旧版 Win11）就退回纯半透明，不报错。
        HWND hwnd = reinterpret_cast<HWND>(menu->winId());
        if (hwnd) {
            const DWORD kBackdropAttr = 38;   // DWMWA_SYSTEMBACKDROP_TYPE
            int type = 3;                     // DWMSBT_TRANSIENTWINDOW (Acrylic)
            DwmSetWindowAttribute(hwnd, kBackdropAttr, &type, sizeof(type));
        }
    }
#endif
}

// —— 原型 :root 色板 ——
inline constexpr const char *Bg      = "#101113";  // 应用底
inline constexpr const char *Window  = "#17181b";  // 窗口
inline constexpr const char *Bar     = "#202124";  // 命令栏
inline constexpr const char *Panel   = "#242528";  // 内容面板
inline constexpr const char *Panel2  = "#2a2c30";  // 次级面板
inline constexpr const char *Field   = "#2d2f34";  // 输入框底
inline constexpr const char *Hover   = "#35383e";  // 悬停
inline constexpr const char *Text    = "#f2f2f2";  // 主文字
inline constexpr const char *Body    = "#d5d7da";  // 正文
inline constexpr const char *Muted   = "#92979e";  // 次要文字
inline constexpr const char *Dim     = "#686e76";  // 弱化文字（只限装饰）
inline constexpr const char *Accent  = "#55c0f0";  // 强调（青）
inline constexpr const char *Accent2 = "#1689bd";  // 强调深
inline constexpr const char *AccentBg = "rgba(85, 192, 240, 0.12)";
inline constexpr const char *Line    = "rgba(255, 255, 255, 0.085)";  // 细分隔
inline constexpr const char *Line2   = "rgba(255, 255, 255, 0.14)";   // 强分隔/描边
inline constexpr const char *Border  = "#787878";  // 控件描边（对 Field 3.05 / Panel 3.47）
inline constexpr const char *Danger  = "#c42b1c";  // 关闭/删除

// —— 对话框 / 无边框窗口底板（第 19 期从 QSS 裸值提为令牌）——
inline constexpr const char *DialogBg     = "#232427";  // 设置/转换对话框底
inline constexpr const char *FooterBg     = "#222326";  // 对话框底栏
inline constexpr const char *NavBg        = "#1e1f22";  // 导航栏
inline constexpr const char *TitleBg      = "#25262a";  // 对话框标题栏
inline constexpr const char *CanvasBg     = "#202020";  // 画布纯色底
inline constexpr const char *ChromeBg     = "#161719";  // 无边框窗口底
inline constexpr const char *ChromeBorder = "#3a3c40";  // 无边框窗口描边
inline constexpr const char *DialogBorder = "#4a4c51";  // 对话框外描边

// —— 控件 / 文字辅助角色（同上，避免界面代码再出现裸色值）——
inline constexpr const char *NavText          = "#bfc3c8";  // Media filmstrip stays neutral over both dark and bright photographs.
inline QColor filmstripSurface() { return isLight() ? QColor(255, 255, 255, 232) : QColor(31, 31, 31, 229); }
inline QColor filmstripEdge()    { return isLight() ? QColor(0, 0, 0, 40) : QColor(255, 255, 255, 48); }
inline QColor filmstripInset()   { return isLight() ? QColor(0xf2, 0xf3, 0xf5) : QColor(19, 19, 19); }
// 描边同时承担「选中环」「悬停环」和「无法预览」文字，浅色下压成近黑中性色；
// 选中环换强调蓝在 M-05 用独立函数引入，避免把失败文案也染蓝。
inline QColor filmstripOutline() { return isLight() ? QColor(0x1b, 0x1b, 0x1c) : QColor(Qt::white); }

// 导航项常态文字
inline constexpr const char *HeadText         = "#9ca2aa";  // 表头文字
inline constexpr const char *HintText         = "#9aa0a6";  // 页内提示文字
inline constexpr const char *SubtleText       = "#b9bec5";  // 弱正文
inline constexpr const char *FieldText        = "#e0e2e4";  // 输入控件文字
inline constexpr const char *PureWhite        = "#ffffff";  // 悬停/选中纯白
inline constexpr const char *DisabledText     = "#6f747a";  // 禁用项文字（设置页）
inline constexpr const char *DisabledTextSoft = "#6b7078";  // 禁用项文字（全局 QSS）
inline constexpr const char *DisabledBorder   = "#3a3c40";  // 禁用项描边
inline constexpr const char *DisabledBg       = "#26282b";  // 禁用项底座
inline constexpr const char *BorderHover      = "#686d75";  // 控件悬停描边
inline constexpr const char *HeadBg           = "#292b2f";  // 表头/分组条底
inline constexpr const char *GroupBg          = "#222427";  // 分组卡片底
inline constexpr const char *WellBg           = "#1e2023";  // 只读文本井底
inline constexpr const char *StatusOk         = "#7fc47f";  // 状态：已注册
inline constexpr const char *StatusWarn       = "#d6a04a";  // 状态：缺文件
inline constexpr const char *OverlayText      = "#e8eaec";  // 文件名浮层文字
inline constexpr const char *OverlayBg        = "rgba(0,0,0,0.62)";          // 文件名浮层底
inline constexpr const char *DangerBg         = "rgba(196, 43, 28, 0.20)";   // 冲突行高亮

// —— 语义色（绘制用；全部按当前主题出深/浅值）——
inline QColor color(const char *hex) { return QColor(QString::fromLatin1(hex)); }
inline QColor accent()      { return color(pick("#55c0f0", "#1689bd")); }
inline QColor accentSoft()  { return isLight() ? QColor(22, 137, 189, 31)
                                               : QColor(85, 192, 240, 31); }
inline QColor line()        { return isLight() ? QColor(0, 0, 0, 22)
                                               : QColor(255, 255, 255, 22); }
inline QColor lineStrong()  { return isLight() ? QColor(0, 0, 0, 36)
                                               : QColor(255, 255, 255, 36); }
inline QColor text()        { return color(pick("#f2f2f2", "#1b1b1b")); }
inline QColor body()        { return color(pick("#d5d7da", "#202124")); }
inline QColor muted()       { return color(pick("#92979e", "#6b7075")); }
inline QColor dim()         { return color(pick("#686e76", "#8a8f94")); }
inline QColor field()       { return color(pick("#2d2f34", "#ffffff")); }
inline QColor panel()       { return color(pick("#242528", "#ffffff")); }
inline QColor dialogBg()    { return color(pick("#232427", "#f2f3f5")); }
inline QColor footerBg()    { return color(pick("#222326", "#ececee")); }
inline QColor navBg()       { return color(pick("#1e1f22", "#e9eaec")); }
inline QColor titleBg()     { return color(pick("#25262a", "#f0f1f3")); }
inline QColor chromeBg()    { return color(pick("#161719", "#f3f4f6")); }
// canvasBg 旧画布纯色已随 UI-001 §3.8 删除：全画布背景改由 canvas:: 令牌
//（棋盘/纯色，随主题）在 ImageCanvas 绘制层负责，不再有全局纯色画布底。
// 导航项常态文字/图标色：深色 #bfc3c8；浅色必须压到 #4a4d51（对导航底 6.9:1），
// 直接用深色常量会在浅色下掉到 1.47:1（实测）。
inline QColor navText()    { return color(pick("#bfc3c8", "#4a4d51")); }
// 链接文字：浅色下 #55c0f0 对白只有 1.99:1，必须压到 #0b6f9f（5.55:1）。
// 与浮层 mapLink 同一取值，两处别各改各的。
inline QColor linkText()   { return color(pick("#55c0f0", "#0b6f9f")); }

// —— 交互反馈底色（2026-11-24 返工：全局唯一一套中性反馈套系）——
// 一套「悬停底 / 按下底 / 开启底板」：顶底栏自绘按钮、设置与弹窗按钮、下拉触发器、
// 下拉项与菜单项都从这里取；其余命名空间的反馈色（fluent::hover/controlPressed、
// menuHover、控件内本地 pick() 色对）只做转发别名，不再各自维护取值。
// 开启态只留中性底板，状态由 Filled 图标表达；强调色 / 禁用态 / 勾选标记色不在此套系。
namespace feedback {
inline const char *hoverHex()  { return pick("#35373b", "#e7e9eb"); }
inline const char *pressHex()  { return pick("#292b2f", "#dcdfe2"); }
inline const char *plateHex()  { return pick("#3a3c3e", "#e2e4e6"); }
inline QColor hover()  { return color(hoverHex()); }
inline QColor press()  { return color(pressHex()); }
inline QColor plate()  { return color(plateHex()); }
} // namespace feedback

// —— 浮动表面 / 文字分层（UI-001 §3.1，2026-11-13）——
// 菜单、下拉、提示、弹层、面板统一从这里取值，界面代码不再写裸色。
// 深色沿用既有石墨阶（色值逐字节不变，保证深色零回归）；浅色改走 Fluent 浅色阶，
// 不再用「纯白 + 中灰描边」的旧兜底，也不再用 #CDE8F7 这类偏青高亮。
inline const char *surfaceMenu()   { return pick("#242528", "#ffffff"); }
inline const char *surfaceSoft()   { return pick("#2a2c30", "#fafafb"); }
inline const char *menuLine()      { return pick("rgba(255,255,255,0.14)", "rgba(0,0,0,0.14)"); }
inline const char *menuText()      { return pick("#f2f2f2", "#1b1b1c"); }
// 菜单/下拉悬停底：feedback::hover() 的别名，转发主套系，不再单独维护色对。
inline const char *menuHover()     { return feedback::hoverHex(); }
inline const char *menuDisabled()  { return pick("#6f747a", "#8c9096"); }
inline const char *menuSeparator() { return pick("rgba(255,255,255,0.085)", "rgba(0,0,0,0.08)"); }
inline const char *tipBg()         { return pick("#2a2c30", "#ffffff"); }
inline const char *tipText()       { return pick("#e6e8ea", "#1b1b1c"); }
// 唯一交互蓝：键盘焦点环、菜单/列表选中、开关与锁定底。深浅同色，不再出现第二套蓝。
inline QColor interactive()     { return color("#1688f8"); }
inline QColor interactiveSoft() { return isLight() ? QColor(22,136,248,31) : QColor(22,136,248,36); }

// 嵌套子菜单专用（2026-11-16 用户实机回归）：父 popup 显示中再弹出的 QMenu
// 走 Qt 嵌套 popup 的 layered 窗口路径，WA_TranslucentBackground 的
// per-pixel alpha 可能整体丢失——实机表现为子菜单整块渲染成黑色实块、
// 图标/面板全部不可见（CtxMenu::paintEvent 实际执行了，QWidget::grab 自渲染
// 也正常，只有真实屏幕合成才黑，故须用真实截屏取证）。
// 默认仍走不透明窗口：面板色 paintEvent 自绘，圆角四角露底用
// autoFillBackground + palette 补成面板色，视觉无缝；磨砂半透明只保留在
// 顶层菜单（嵌套层回退纯色面板，见 paintEvent 的 appmenu.opaque 分支）。
//
// rounded=true 时反过来：窗口保留 per-pixel alpha、关掉 autoFillBackground，
// 四角真正透明、圆角不被补成方角。仅查看器右键菜单的二级菜单用它
// （2026-11-17 去外描边派单：描边去掉后，方角补齐会变成肉眼可见的方角）。
// 已在 Win11 实机按 深/浅 × 磨砂开/关 逐场景截屏核验无黑块；若某版本
// Windows 上再出现整窗黑块，把这个 true 改回 false 即可回退。
inline void polishSubmenu(QMenu *menu, bool rounded = false)
{
    if (!menu) {
        return;
    }
    menu->setProperty("appmenu.opaque", true);
    menu->setAttribute(Qt::WA_TranslucentBackground, rounded);
    menu->setWindowFlag(Qt::FramelessWindowHint, true);
    menu->setWindowFlag(Qt::NoDropShadowWindowHint, true);
    menu->setAutoFillBackground(!rounded);
    QPalette pal = menu->palette();
    pal.setColor(QPalette::Window, QColor(surfaceMenu()));
    menu->setPalette(pal);
}

// —— 设置页排版统一（2026-11-07）——
// 分组卡片底/描边、整行悬停底、只读状态标签文字。浅色分组底比内容白面板
// 低一档（#f5f7f8），靠 1px 描边勾出组边界；悬停只提亮行，不改变控件尺寸。
inline const char *setGroupBg()   { return pick("#292b2f", "#f5f7f8"); }
inline const char *setGroupLine() { return pick("#3c4046", "#dce1e6"); }
inline const char *setRowHover()  { return pick("#33373e", "#e6edf2"); }
inline const char *setRowTag()    { return pick("#aab0b7", "#545e69"); }

// —— 设置 › 一般 v2 母版定稿（2026-11-11）——
// 唯一色值来源：管理/SoleView-一般页-母版定稿/颜色与尺寸标注.md。
// 上一版（一般-Qt实现定稿.md / #24262B 蓝灰系 / #83BBFF / 蓝色开关）已作废，
// 旧值一律不再使用。本组是新增语义角色：上面所有既有令牌取值不动，其他
// 界面 / 其他十个设置页零回归。深色为中性石墨黑，禁止任何蓝灰或蓝紫背景。
// 实装口径：QSS 用 const char*，自绘（导航图标底板、开关轨道）用 QColor。
namespace fluent {
inline const char *titleBarBg()  { return pick("#1a1b1d", "#f3f3f3"); }
inline const char *navBg()       { return pick("#1c1d1f", "#edeeee"); }
inline const char *contentBg()   { return pick("#252628", "#f7f7f7"); }
inline const char *cardBg()      { return pick("#303133", "#ffffff"); }
inline const char *cardLine()    { return pick("#414244", "#dcdcdf"); }
inline const char *rowLine()     { return pick("#3e3f41", "#e6e6e8"); }
inline const char *frameLine()   { return pick("#3f4042", "#d0d0d3"); }
// 外壳「弱化」用：2026-11-17 设置界面去线后，底栏顶线只留一道极淡的分界，
// 既要能看出「按钮栏」与正文的边界，又不能回到明线。取值只用 alpha 叠加，
// 不新增实色令牌，深浅两套等强度。
inline const char *footerLine()  { return pick("rgba(255,255,255,0.07)", "rgba(0,0,0,0.07)"); }
inline const char *text()        { return pick("#f4f4f4", "#202124"); }
inline const char *desc()        { return pick("#a5a7ac", "#616367"); }
// 链接文字：与 UiStyle::linkText() 同值（深 #55c0f0 / 浅 #0b6f9f，浅色对白 5.55:1）。
// QSS 用 const char* 形态，设置 › 关于页的链接行取这一枚。
inline const char *link()        { return pick("#55c0f0", "#0b6f9f"); }
inline const char *navSelected() { return "#1688f8"; }   // 深浅同色，明亮纯蓝整行选中
inline const char *navSelText()  { return pick("#ffffff", "#071625"); }
inline const char *focus()       { return "#1688f8"; }   // 键盘焦点环
// 反馈色（悬停/按下）转发全局唯一套系 feedback；controlBg 是常态控件底色，
// 不属于反馈态，保留独立语义，不并入反馈套系。
inline const char *controlPressed() { return feedback::pressHex(); }
inline const char *hover()       { return feedback::hoverHex(); }
inline const char *controlBg()   { return pick("#3b3c3e", "#f0f0f1"); }
inline const char *controlLine() { return pick("#4c4d50", "#d5d5d8"); }
inline const char *switchOn()    { return "#32d66b"; }   // 开启：绿色，深浅同色
inline const char *switchOff()   { return pick("#65676c", "#797c81"); }
inline const char *switchKnob()  { return pick("#f8f8f8", "#ffffff"); }
inline const char *switchOnEdge(){ return "#218941"; }   // 浅色开启轨道 1px 内描边
inline const char *disabled()    { return pick("#a5a7ac", "#616367"); }
// 查看器菜单大纲的列表表面、根行和搜索状态。
inline const char *outlineBg()       { return pick("#252628", "#fdfdfd"); }
inline const char *outlineLine()     { return pick("#333436", "#e6e6e8"); }
inline const char *outlineAlt()      { return pick("#2e2f31", "#eeeff0"); }
inline const char *outlineDisabled() { return pick("#88898e", "#75777b"); }
inline const char *outlineDisabledTrack() { return pick("#3c3e41", "#dedfe1"); }
inline const char *outlineDisabledKnob()  { return pick("#909297", "#73777d"); }
inline const char *outlineDanger()   { return pick("#ff847a", "#c62b22"); }
inline const char *searchHit()      { return pick("#183954", "#e2effc"); }
inline const char *searchWord()     { return pick("#26527a", "#bfdcff"); }
// 状态色（规格 §颜色与状态真实性）：浅色 #246B3B / #92480B 在白色卡片上
// 6.48:1 / 6.66:1、在 #F7F7F7 上 6.05:1 / 6.22:1，均达到 4.5:1；状态同时有文字。
inline const char *statusOk()    { return pick("#7fc47f", "#246b3b"); }
inline const char *statusWarn()  { return pick("#d6a04a", "#92480b"); }
// 冲突：深色红条 #382C2D 底 + #FFB4B0 字，浅色 #FDECEC 底 + #A12625 字。
inline const char *error()       { return pick("#ffb4b0", "#a12625"); }
inline const char *dangerBg()    { return pick("#382c2d", "#fdecec"); }
inline const char *dangerLine()  { return pick("#5a3a3c", "#f3c9c7"); }
inline const char *dangerIconText() { return pick("#1a1b1d", "#ffffff"); }
inline const char *neutralIcon() { return "#69717c"; }

inline QColor accentColor()     { return color(navSelected()); }
inline QColor navSelTextColor() { return color(navSelText()); }
inline QColor textColor()       { return color(text()); }
inline QColor descColor()       { return color(desc()); }
inline QColor borderColor()     { return color(controlLine()); }
inline QColor cardBgColor()     { return color(cardBg()); }
inline QColor hoverColor()      { return color(hover()); }
inline QColor switchOnColor()   { return color(switchOn()); }
inline QColor switchOffColor()  { return color(switchOff()); }
inline QColor knobColor()       { return color(switchKnob()); }
inline QColor switchEdgeColor() { return color(switchOnEdge()); }
inline QColor statusOkColor()   { return color(statusOk()); }
inline QColor statusWarnColor() { return color(statusWarn()); }

// 14 个分类图标底板色：高饱和彩色，两套主题复用同一组，不蒙灰（硬验收点 4）。
// 顺序必须与 addPage 调用顺序一致；设置页拆到 13 页后仍每页一色（补两枚备用色）。
inline QColor categoryColor(int index)
{
    static const char *colors[] = {
        "#298ffc", "#7655f5", "#08aabb", "#f49b0b", "#1ab851", "#5964ee",
        "#e9527d", "#e97d22", "#69717c", "#00806c", "#9b55e8", "#089be3",
        "#d84343", "#7fb800"
    };
    constexpr int kCount = int(sizeof(colors) / sizeof(colors[0]));
    return color(colors[(index >= 0 && index < kCount) ? index : 8]);
}
} // namespace fluent

// —— 图片信息 HUD 材质（Tab-HUD 设计定稿 2026-11-13）——
// HUD 是固定深色材质，不随主题翻转；颜色只在这里登记，绘制在 MetadataPanel。
// 底 #212121@91%（磨砂开=背板采样真实模糊），无模糊路径回退 #242424 实底；
// 边界 1px 白 16%，键 #C3C3C3 / 值 #F4F4F4 / 刻度 #BDBDBD，焦点环 #1688f8。
namespace hud {
inline constexpr int Radius      = 12;
inline constexpr int PadH        = 13;   // 水平内边距
inline constexpr int PadTop      = 9;
inline constexpr int PadBottom   = 11;
inline constexpr int TitleH      = 30;
inline constexpr int ToolBtn     = 28;   // 复制/关闭热区 28×28
inline constexpr int KeyCol      = 76;   // 键列
inline constexpr int KeyValGap   = 8;    // 列间
inline constexpr int RowH        = 18;   // 行框
inline constexpr int RowGap      = 2;
inline constexpr int SepH        = 9;    // 组间隔（4+1px 细分隔+4）
inline constexpr int WidthBase   = 314;  // 基准宽
inline constexpr int WidthNormal = 340;  // 常规上限
inline constexpr int WidthMax    = 440;  // 确需扩宽上限
inline QColor plateTint()   { return isLight() ? QColor(255, 255, 255, 232) : QColor(33, 33, 33, 232); }
inline QColor plateSolid()  { return isLight() ? QColor(0xfa, 0xfa, 0xfb) : QColor(0x24, 0x24, 0x24); }
inline QColor border()      { return isLight() ? QColor(0, 0, 0, 36) : QColor(255, 255, 255, 41); }
inline QColor keyText()     { return isLight() ? QColor(0x5f, 0x63, 0x68) : QColor(0xc3, 0xc3, 0xc3); }
inline QColor valText()     { return isLight() ? QColor(0x1b, 0x1b, 0x1c) : QColor(0xf4, 0xf4, 0xf4); }
inline QColor tickText()    { return isLight() ? QColor(0x6b, 0x70, 0x75) : QColor(0xbd, 0xbd, 0xbd); }
inline QColor chartPlate()  { return isLight() ? QColor(0xff, 0xff, 0xff) : QColor(0x1a, 0x1b, 0x1d); }
inline QColor chartLine()   { return isLight() ? QColor(0, 0, 0, 23) : QColor(255, 255, 255, 23); }
inline QColor chartBar()    { return isLight() ? QColor(0xa0, 0xa0, 0xa0) : QColor(0xb0, 0xb0, 0xb0); }
// 性能页分段耗时条（Issue #67）：只做链路分段着色，不承担语义状态。
// 深色取中亮度彩色压在 #1a1b1d 图表底上；浅色同相压深，保证 3:1 以上边界可读。
inline QColor perfInfo()    { return isLight() ? QColor(0x2f, 0x6f, 0xe0) : QColor(0x5b, 0x8d, 0xef); }
inline QColor perfDecode()  { return isLight() ? QColor(0xb8, 0x72, 0x0d) : QColor(0xe0, 0xa0, 0x3c); }
inline QColor perfColor()   { return isLight() ? QColor(0x0f, 0x8a, 0x7a) : QColor(0x35, 0xb6, 0xa5); }
inline QColor perfRender()  { return isLight() ? QColor(0x2f, 0x8f, 0x3f) : QColor(0x5c, 0xc3, 0x6d); }
inline QColor perfWait()    { return isLight() ? QColor(0xc9, 0xcc, 0xd1) : QColor(0x4a, 0x4d, 0x52); }
// 信息/性能两段式分段控件（照 HdrPanel 的中性高亮，取同一组色阶）：
// 轨道、悬停、选中底、浅色选中描边与开关关闭轨道。
inline const char *segTrack()   { return pick("#26282c", "#eceef1"); }
inline const char *segHover()   { return pick("#2e3237", "#e3e6ea"); }
inline const char *segOn()      { return pick("#3c4046", "#ffffff"); }
inline const char *segOnEdge()  { return pick("#3c4046", "#dfe1e5"); }
inline const char *switchOffTrack() { return pick("#5a5e64", "#c9ccd1"); }
inline QColor focusRing()   { return QColor(0x16, 0x88, 0xf8); }     // 键盘焦点环（蓝，深浅同色）
inline QColor shadow()      { return isLight() ? QColor(0, 0, 0, 46) : QColor(0, 0, 0, 84); }
inline constexpr int ShadowBlur = 18;
inline constexpr int ShadowDy   = 5;
inline constexpr int BackdropBlur = 20;  // 背后模糊
} // namespace hud

// —— 全画布背景 + 显示透明区域 + 图片阴影（UI-001 §3.8 返工标定，2026-11-14）——
// 三控件：画布背景（棋盘/纯色）、显示透明区域（开关）、图片阴影（开关）。
// 颜色随应用深浅主题自动决定（isLight()）；绘制层先铺全画布背景，再按
// 「显示透明区域」在图片矩形内铺指示棋盘（仅纯色模式下需要——棋盘模式下
// 全画布棋盘本身连续透出），再画图片外圈克制的边框投影（剪除矩形内部，
// 严禁形成覆盖透明区域的大块底板），最后画原始带 Alpha 图片。
// 数值标定自用户提供的果核看图参考图（派单/证据/UI-001-M05-参考图/）：
// 深色画布纯色 #292929、内嵌指示棋盘 #343434/#424242、全画布棋盘
// #141414/#202020（均 8px 方格）。浅色无参考图，按同构对比外推并在回执注明。
namespace canvas {
enum class Backdrop { Checker = 0, Solid = 1 };
inline constexpr int GridCell = 8;   // 方格边长（逻辑像素）
inline constexpr int TileEdge = GridCell * 2;
// 全画布棋盘（棋盘模式）
inline QColor checkerA(bool light) { return light ? QColor(0xeb, 0xeb, 0xeb) : QColor(0x14, 0x14, 0x14); }
inline QColor checkerB(bool light) { return light ? QColor(0xf5, 0xf5, 0xf5) : QColor(0x20, 0x20, 0x20); }
// 全画布纯色
inline QColor solid(bool light)    { return light ? QColor(0xf7, 0xf7, 0xf7) : QColor(0x29, 0x29, 0x29); }
// 「显示透明区域」指示棋盘：仅纯色模式下画在图片矩形内，比画布亮一档
// （深色）以读出透明范围；浅色同构反向。
inline QColor indicatorA(bool light) { return light ? QColor(0xd9, 0xd9, 0xd9) : QColor(0x34, 0x34, 0x34); }
inline QColor indicatorB(bool light) { return light ? QColor(0xe4, 0xe4, 0xe4) : QColor(0x42, 0x42, 0x42); }
// 图片阴影：沿图片最外层矩形一圈的克制投影（绘制时剪除矩形内部），
// 只为看清边界，不是卡片底；不进复制/打印/批量转换/另存为/导出。
inline QColor shadowColor(bool light)  { return light ? QColor(0, 0, 0, 40) : QColor(0, 0, 0, 70); }
inline int    shadowBlur(bool light)   { return light ? 12 : 14; }   // 逻辑像素
inline int    shadowDy(bool light)     { return light ? 2 : 2; }
inline int    shadowMargin(bool light) { return light ? 24 : 26; }   // 源矩形外扩，容模糊扩散
} // namespace canvas

// —— 图片总览网格（2026-11-21 网格与进度联动返工）——
// 依据：E:/A1/XiaoMiFeng/Output/专题产物/图片总览-20261119/图片总览-用户确认网格原型.html
// （--canvas / --selected，选中文件名蓝底）+ 图二选中交互参考。
// 卡片是整格底板：悬停=选中底 45% 叠在内容底上，选中=实底，文件名默认隐藏。
namespace overview {
inline QColor canvas() { return color(fluent::navBg()); }
inline QColor cardSelected() { return isLight() ? QColor(0xd8, 0xd8, 0xd5) : QColor(0x38, 0x38, 0x38); }
// 只做「底 + 选中底」的透明度叠加，不引入第三套中间色。
inline QColor blend(const QColor &base, const QColor &tint, double weight)
{
    const double w = qBound(0.0, weight, 1.0);
    auto ch = [w](int b, int t) { return int(qRound(b * (1.0 - w) + t * w)); };
    return QColor(ch(base.red(), tint.red()), ch(base.green(), tint.green()),
                  ch(base.blue(), tint.blue()), 255);
}
inline QColor cardHover() { return blend(canvas(), cardSelected(), 0.45); }
// 缩略图未就绪时的占位底：在卡片底上还要能看出格子边界。
inline QColor thumbPlaceholder() { return isLight() ? QColor(0xcb, 0xcc, 0xca) : QColor(0x2b, 0x2c, 0x2f); }
inline QColor nameText() { return body(); }
// 选中文件名底：图二的蓝底白字。浅色压到 #0b5fa8、深色 #1a63cc，
// 对白字 6.2:1 / 5.6:1（12px 正文安全）；不用 #55c0f0 青，白字只有 2.1:1。
inline QColor nameChip() { return isLight() ? QColor(0x0b, 0x5f, 0xa8) : QColor(0x1a, 0x63, 0xcc); }
inline QColor nameChipText() { return QColor(Qt::white); }
} // namespace overview

// 交互反馈套系 feedback 已上移到本文件前部（浮动表面令牌之前），见 namespace feedback。

// —— 底栏自定义预览条（#69 2026-12-04）——
// 预览条曾把分隔线/滑条写死成低 alpha 白，浅色主题下几乎隐身。这里统一登记语义
// 令牌，深浅两套取值都走既有套系，界面代码不再出现裸色。
namespace dockPreview {
inline QColor separator()  { return fluent::borderColor(); }              // 竖分隔线：主描边色
inline QColor track()      { return color(pick("#5d6166", "#c4c8ce")); }  // 滑条轨道
inline QColor thumb()      { return interactive(); }                      // 滑块：唯一交互蓝
inline QColor capsuleBg()  { return feedback::plate(); }                  // 适合/100% 文字胶囊底
inline QColor capsuleInk() { return text(); }                             // 胶囊文字
} // namespace dockPreview

// —— 尺寸令牌 ——
inline constexpr int RadiusDialog = 10;
inline constexpr int RadiusCard   = 9;
inline constexpr int RadiusButton = 6;
inline constexpr int RadiusInput  = 5;
inline constexpr int RadiusCheck  = 4;
inline constexpr int TitleBarH    = 43;
inline constexpr int NavWidth     = 204;
inline constexpr int FooterH      = 62;
inline constexpr int InfoPanelW   = 344;
// 拨动开关统一规格（2026-11-22，视觉母版 Qlementine Switch）：轨道 40×22、
// 圆角 11、滑块 16、滑块内边距 3、轨道描边 1；控件/命中区 48×30
// （轨道 + 焦点环 2px + 外距 2px）。设置弹窗内所有页面共用同一套，
// 不再分 mini / 大纲放大档。已在设计规范 §3 控件尺寸登记。
inline constexpr int SwitchTrackW = 40;
inline constexpr int SwitchTrackH = 22;
inline constexpr int SwitchRadius = 11;
inline constexpr int SwitchKnob   = 16;
inline constexpr int SwitchInset  = 3;
inline constexpr int SwitchPad    = 4;

// 12px ≈ 9pt 微软雅黑，与原型 12px 正文一致
inline QFont font(int px = 12)
{
    QFont f(QStringLiteral("Microsoft YaHei UI"));
    f.setPixelSize(px);
    return f;
}

// QSS 令牌替换：把 @name@ 换成当前主题取值。统一入口，避免各样式串
// 各自 .arg() 后序号错位，也避免再往 QSS 里写裸色值。
inline QString resolveQss(QString qss)
{
    struct Pair { const char *key; const char *val; };
    const Pair map[] = {
        { "@menuBg@",         surfaceMenu() },
        { "@menuLine@",       menuLine() },
        { "@menuText@",       menuText() },
        { "@menuHover@",      menuHover() },
        { "@menuDisabled@",   menuDisabled() },
        { "@menuSep@",        menuSeparator() },
        { "@tipBg@",          tipBg() },
        { "@tipText@",        tipText() },
        { "@hudTitle@",       pick("#f4f4f4", "#1b1b1c") },
        { "@hudKey@",         pick("#c3c3c3", "#5f6368") },
        { "@hudVal@",         pick("#f4f4f4", "#1b1b1c") },
        { "@hudLink@",        pick("#e3e3e3", "#3a3f45") },
        { "@hudLinkHover@",   pick("#ffffff", "#101113") },
        { "@hudSep@",         pick("rgba(255,255,255,0.12)", "rgba(0,0,0,0.12)") },
        // 2026-11-22 弹窗批次：把设置窗母版的 @Gen*@ 语义角色并进统一解析表。
        // 二级界面（设置 / 图片转换 / Gamma / 编辑书签）的 QSS 从此共用一套键名，
        // 各对话框不再各自写裸色；取值仍只来自 namespace fluent（同一个真源）。
        { "@GenTitleBg@",     fluent::titleBarBg() },
        { "@GenNavBg@",       fluent::navBg() },
        { "@GenContentBg@",   fluent::contentBg() },
        { "@GenCardBg@",      fluent::cardBg() },
        { "@GenCardLine@",    fluent::cardLine() },
        { "@GenRowLine@",     fluent::rowLine() },
        { "@GenFooterLine@",  fluent::footerLine() },
        { "@GenText@",        fluent::text() },
        { "@GenDesc@",        fluent::desc() },
        { "@GenAccent@",      fluent::focus() },
        { "@GenHover@",       fluent::hover() },
        { "@GenCtrlBg@",      fluent::controlBg() },
        { "@GenCtrlLine@",    fluent::controlLine() },
        { "@GenPressed@",     fluent::controlPressed() },
        { "@GenNavSel@",      fluent::navSelected() },
        { "@GenKnob@",        fluent::switchKnob() },
        { "@GenDisabled@",    fluent::disabled() },
        { "@GenError@",       fluent::error() },
        { "@GenDangerBg@",    fluent::dangerBg() },
    };
    for (const auto &e : map) {
        qss.replace(QLatin1String(e.key), QLatin1String(e.val));
    }
    // 交互反馈底色：QSS 里不能调函数，这里把 feedback 令牌统一灌进去，
    // 设置/弹窗按钮、菜单项与自绘控件因此共用同一套悬停底与按下底。
    qss.replace(QStringLiteral("@fbHover@"), feedback::hover().name());
    qss.replace(QStringLiteral("@fbPress@"), feedback::press().name());
    qss.replace(QStringLiteral("@fbPlate@"), feedback::plate().name());
    return qss;
}

// 应用级：菜单、提示、滚动条、对话框底座。由 Theme::apply 安装；按主题出两套。
inline QString darkAppQss()
{
    QString qss = QStringLiteral(R"(
QDialog { background: %1; color: #f2f2f2; }
QWidget { color: #f2f2f2; }

QMenu { background: @menuBg@; color: @menuText@;
        border-radius: 8px; padding: 4px; }
QMenu::item { height: 32px; padding: 0 12px 0 26px; border-radius: 6px; font-size: 14px; }
QMenu::item:selected { background: @menuHover@; }
QMenu::item:disabled { color: @menuDisabled@; }
QMenu::separator { height: 1px; background: @menuSep@; margin: 4px 7px; }
QMenu::icon { left: 8px; }
/* 勾选列：Qt 原生对勾偏小且颜色不受控，改用自带浅色对勾（深色菜单底） */
QMenu::indicator { width: 14px; height: 14px; left: 6px; }
QMenu::indicator:checked { image: url(:/ui/check-light.png); }
QMenu::right-arrow { width: 12px; height: 12px; right: 8px;
                     image: url(:/ui/chevron-right.png); }

QToolTip { background: @tipBg@; color: @tipText@;
           border-radius: 6px; padding: 6px 8px; }

QScrollBar:vertical { background: transparent; width: 10px; margin: 2px; }
QScrollBar::handle:vertical { background: rgba(255,255,255,0.34); border-radius: 4px; min-height: 28px; }
QScrollBar::handle:vertical:hover { background: rgba(255,255,255,0.46); }
QScrollBar:horizontal { background: transparent; height: 10px; margin: 2px; }
QScrollBar::handle:horizontal { background: rgba(255,255,255,0.34); border-radius: 4px; min-width: 28px; }
QScrollBar::handle:horizontal:hover { background: rgba(255,255,255,0.46); }
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }

QLineEdit, QPlainTextEdit, QTextEdit { background: #2d2f34; color: #e0e2e4;
    border: 1px solid #787878; border-radius: 5px; padding: 0 8px; font-size: 12px;
    selection-background-color: #1689bd; }
QLineEdit { min-height: 26px; }
QLineEdit:hover, QPlainTextEdit:hover { border-color: #686d75; }
QLineEdit:focus, QPlainTextEdit:focus { border-color: #55c0f0; }
QLineEdit:disabled { color: #6b7078; }

QComboBox { background: #2d2f34; color: #e0e2e4; border: 1px solid #787878;
    border-radius: 5px; padding: 0 26px 0 9px; font-size: 12px; min-height: 26px; }
QComboBox:hover { border-color: #686d75; }
QComboBox:focus { border-color: #55c0f0; }
QComboBox::drop-down { border: 0; width: 22px; }
QComboBox::down-arrow { image: url(:/ui/chevron-down.png); width: 12px; height: 12px; }
QComboBox QAbstractItemView { background: @menuBg@; color: @menuText@;
    border-radius: 8px; padding: 4px; outline: 0; selection-background-color: @menuHover@;
    selection-color: @menuText@; }

QCheckBox { color: #d0d2d5; font-size: 12px; spacing: 9px; }
QCheckBox::indicator { width: 16px; height: 16px; border: 1px solid #696e75;
    border-radius: 4px; background: #2d2f33; }
QCheckBox::indicator:hover { border-color: #9ba1a8; }
QCheckBox::indicator:checked { background: #55c0f0; border-color: #55c0f0;
    image: url(:/ui/check.png); }
QCheckBox::indicator:checked:hover { background: #72caf1; }
QCheckBox::indicator:disabled { border-color: #4a4d52; background: #26282b; }

QRadioButton { color: #c9cdd2; font-size: 12px; spacing: 7px; }
QRadioButton::indicator { width: 14px; height: 14px; border-radius: 7px;
    border: 1px solid #696e75; background: #2d2f33; }
QRadioButton::indicator:checked { border: 4px solid #55c0f0; background: #ffffff; }
QRadioButton::indicator:hover { border-color: #9ba1a8; }

QPushButton { background: #303237; color: #e1e3e5; border: 0;
    border-radius: 6px; padding: 0 16px; min-height: 30px; font-size: 12px; }
QPushButton:hover { background: @fbHover@; }
QPushButton:pressed { background: @fbPress@; }
QPushButton:disabled { color: #6b7078; background: #292b2f; }

QSpinBox, QDoubleSpinBox { background: #2d2f34; color: #e0e2e4; border: 1px solid #787878;
    border-radius: 5px; padding: 0 4px 0 8px; font-size: 12px; min-height: 26px; }
QSpinBox::up-button, QSpinBox::down-button { width: 15px; border: 0; background: transparent; }
QSpinBox::up-arrow, QSpinBox::down-arrow { width: 9px; height: 9px; }

QSlider::groove:horizontal { height: 3px; background: #5d6166; border-radius: 3px; }
QSlider::sub-page:horizontal { background: #55c0f0; border-radius: 3px; }
QSlider::handle:horizontal { width: 11px; height: 11px; margin: -4px 0;
    border-radius: 6px; background: #f2f4f5; }

QProgressBar { background: #383b40; border: 0; border-radius: 4px; height: 5px;
    text-align: center; color: transparent; }
QProgressBar::chunk { background: #55c0f0; border-radius: 4px; }

QGroupBox { border: 1px solid rgba(255,255,255,0.085); border-radius: 7px;
    margin-top: 14px; padding: 12px 10px 10px; font-size: 12px; color: #eceeef; }
QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 4px; }

QLabel { color: #d5d7da; font-size: 12px; }
QTreeWidget, QTreeView, QListView, QTableWidget { background: #1e2023; color: #d5d7da;
    border: 1px solid rgba(255,255,255,0.085); border-radius: 6px;
    alternate-background-color: #222427; selection-background-color: rgba(85,192,240,0.18);
    selection-color: #ffffff; }
/* 列表/树的悬停只在行上给浅底，不做整体缩放（交互状态统一规范 P0-3） */
QTreeView::item:hover, QListView::item:hover, QTableWidget::item:hover { background: @fbHover@; }
QTreeView::item:selected, QListView::item:selected, QTableWidget::item:selected {
    background: rgba(85,192,240,0.18); color: #ffffff; }
QHeaderView::section { background: #292b2f; color: #9ca2aa; border: 0;
    border-bottom: 1px solid rgba(255,255,255,0.085); padding: 5px 8px; font-size: 11px; }
QTabWidget::pane { border: 0; }
QTabBar::tab { background: transparent; color: #92979e; padding: 7px 13px;
    border-bottom: 2px solid transparent; font-size: 12px; }
QTabBar::tab:selected { color: #55c0f0; border-bottom-color: #55c0f0; }
QTabBar::tab:hover { color: #ffffff; }
)").arg(QLatin1String(DialogBg));
    // 磨砂材质开：菜单给半透明底，剩下的交给 DWM 合成（polishMenu 里设 Acrylic）；
    // 关：保持纯色，避免「半透明但没模糊」的糊字。
    if (blurMaterial()) {
        qss.replace(QStringLiteral("QMenu { background: @menuBg@;"),
                    QStringLiteral("QMenu { background: rgba(39,41,45,0.82);"));
    }
    return resolveQss(qss);
}

// 浅色应用级：与深色同构（选择器一一对应），只换色值与对勾图标。
// 菜单白底 → 深色对勾 check.png；勾选框蓝底 → 白勾 check-light.png。
inline QString lightAppQss()
{
    QString qss = QStringLiteral(R"(
QDialog { background: #f2f3f5; color: #1b1b1b; }
QWidget { color: #1b1b1b; }

QMenu { background: @menuBg@; color: @menuText@;
        border-radius: 8px; padding: 4px; }
QMenu::item { height: 32px; padding: 0 12px 0 26px; border-radius: 6px; font-size: 14px; }
QMenu::item:selected { background: @menuHover@; color: @menuText@; }
QMenu::item:disabled { color: @menuDisabled@; }
QMenu::separator { height: 1px; background: @menuSep@; margin: 4px 7px; }
QMenu::icon { left: 8px; }
QMenu::indicator { width: 14px; height: 14px; left: 6px; }
QMenu::indicator:checked { image: url(:/ui/check.png); }
QMenu::right-arrow { width: 12px; height: 12px; right: 8px;
                     image: url(:/ui/chevron-right.png); }

QToolTip { background: @tipBg@; color: @tipText@;
           border-radius: 6px; padding: 6px 8px; }

QScrollBar:vertical { background: transparent; width: 10px; margin: 2px; }
QScrollBar::handle:vertical { background: rgba(0,0,0,0.28); border-radius: 4px; min-height: 28px; }
QScrollBar::handle:vertical:hover { background: rgba(0,0,0,0.42); }
QScrollBar:horizontal { background: transparent; height: 10px; margin: 2px; }
QScrollBar::handle:horizontal { background: rgba(0,0,0,0.28); border-radius: 4px; min-width: 28px; }
QScrollBar::handle:horizontal:hover { background: rgba(0,0,0,0.42); }
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }

QLineEdit, QPlainTextEdit, QTextEdit { background: #ffffff; color: #1b1b1b;
    border: 1px solid #8a8a8a; border-radius: 5px; padding: 0 8px; font-size: 12px;
    selection-background-color: #1689bd; }
QLineEdit { min-height: 26px; }
QLineEdit:hover, QPlainTextEdit:hover { border-color: #6b6b6b; }
QLineEdit:focus, QPlainTextEdit:focus { border-color: #1689bd; }
QLineEdit:disabled { color: #a0a0a0; }

QComboBox { background: #ffffff; color: #1b1b1b; border: 1px solid #8a8a8a;
    border-radius: 5px; padding: 0 26px 0 9px; font-size: 12px; min-height: 26px; }
QComboBox:hover { border-color: #6b6b6b; }
QComboBox:focus { border-color: #1689bd; }
QComboBox::drop-down { border: 0; width: 22px; }
QComboBox::down-arrow { image: url(:/ui/chevron-down.png); width: 12px; height: 12px; }
QComboBox QAbstractItemView { background: @menuBg@; color: @menuText@;
    border-radius: 8px; padding: 4px; outline: 0; selection-background-color: @menuHover@;
    selection-color: @menuText@; }

QCheckBox { color: #202124; font-size: 12px; spacing: 9px; }
QCheckBox::indicator { width: 16px; height: 16px; border: 1px solid #8a8a8a;
    border-radius: 4px; background: #ffffff; }
QCheckBox::indicator:hover { border-color: #5f5f5f; }
QCheckBox::indicator:checked { background: #1689bd; border-color: #1689bd;
    image: url(:/ui/check-light.png); }
QCheckBox::indicator:checked:hover { background: #1b9bca; }
QCheckBox::indicator:disabled { border-color: #d0d0d0; background: #f0f0f0; }

QRadioButton { color: #202124; font-size: 12px; spacing: 7px; }
QRadioButton::indicator { width: 14px; height: 14px; border-radius: 7px;
    border: 1px solid #8a8a8a; background: #ffffff; }
QRadioButton::indicator:checked { border: 4px solid #1689bd; background: #ffffff; }
QRadioButton::indicator:hover { border-color: #5f5f5f; }

QPushButton { background: #fbfbfb; color: #1b1b1b; border: 0;
    border-radius: 6px; padding: 0 16px; min-height: 30px; font-size: 12px; }
QPushButton:hover { background: @fbHover@; }
QPushButton:pressed { background: @fbPress@; }
QPushButton:disabled { color: #a0a0a0; background: #f5f5f5; }

/* 以下 19 条补齐深色块已有、浅色块此前缺失的选择器（UI-001 §2.1）。
   不补会退回 Qt 默认外观，与周围 Fluent 控件出现两套设计语言。 */
QSpinBox, QDoubleSpinBox { background: #ffffff; color: #1b1b1b; border: 1px solid #8a8a8a;
    border-radius: 5px; padding: 0 4px 0 8px; font-size: 12px; min-height: 26px; }
QSpinBox::up-button, QSpinBox::down-button { width: 15px; border: 0; background: transparent; }
QSpinBox::up-arrow, QSpinBox::down-arrow { width: 9px; height: 9px; }

QSlider::groove:horizontal { height: 3px; background: #c9ccd1; border-radius: 3px; }
QSlider::sub-page:horizontal { background: #1688f8; border-radius: 3px; }
QSlider::handle:horizontal { width: 11px; height: 11px; margin: -4px 0;
    border-radius: 6px; background: #ffffff; border: 1px solid #8a8a8a; }

QProgressBar { background: #e4e6e8; border: 0; border-radius: 4px; height: 5px;
    text-align: center; color: transparent; }
QProgressBar::chunk { background: #1688f8; border-radius: 4px; }

QGroupBox { border: 1px solid rgba(0,0,0,0.08); border-radius: 7px;
    margin-top: 14px; padding: 12px 10px 10px; font-size: 12px; color: #1b1b1c; }
QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 4px; }

QLabel { color: #1b1b1b; font-size: 12px; }

QTreeWidget, QTreeView, QListView, QTableWidget { background: #ffffff; color: #202124;
    border: 1px solid rgba(0,0,0,0.08); border-radius: 6px;
    alternate-background-color: #f7f8f9; selection-background-color: rgba(22,136,248,0.14);
    selection-color: #101113; }
QTreeView::item:hover, QListView::item:hover, QTableWidget::item:hover { background: @fbHover@; }
QTreeView::item:selected, QListView::item:selected, QTableWidget::item:selected {
    background: rgba(22,136,248,0.14); color: #101113; }
QHeaderView::section { background: #f2f3f5; color: #5f6368; border: 0;
    border-bottom: 1px solid rgba(0,0,0,0.08); padding: 5px 8px; font-size: 11px; }
QTabWidget::pane { border: 0; }
QTabBar::tab { background: transparent; color: #6b7075; padding: 7px 13px;
    border-bottom: 2px solid transparent; font-size: 12px; }
QTabBar::tab:selected { color: #1688f8; border-bottom-color: #1688f8; }
QTabBar::tab:hover { color: #1b1b1b; }
)");
    // 磨砂开：白菜单半透明，DWM 合成交给 polishMenu。
    if (blurMaterial()) {
        qss.replace(QStringLiteral("QMenu { background: @menuBg@;"),
                    QStringLiteral("QMenu { background: rgba(255,255,255,0.82);"));
    }
    return resolveQss(qss);
}

inline QString appQss() { return isLight() ? lightAppQss() : darkAppQss(); }

// 对话框内部（设置 / 图片转换 / Gamma / 编辑书签共用）；按主题出深/浅两套。
// 2026-11-22 第 4 批：两套正文都改走 @Gen*@ 语义令牌，因此返回前必须过 resolveQss
// （原先只用 %1..%5 .arg()，漏了这层会让令牌原样留在 QSS 里、整条规则被 Qt 丢弃）。
inline QString dialogQss()
{
    if (isLight()) {
        return resolveQss(QStringLiteral(R"(
QDialog { background: @GenContentBg@; }
QWidget#dlgTitleBar { background: @GenTitleBg@; border-bottom: 0;
    border-top-left-radius: 10px; border-top-right-radius: 10px; }
QLabel#dlgTitle { font-size: 11px; color: @GenDesc@; }
QWidget#dlgFooter { background: @GenTitleBg@; border-top: 1px solid @GenFooterLine@;
    border-bottom-left-radius: 10px; border-bottom-right-radius: 10px; }
QLabel#footerNote { color: @GenDesc@; font-size: 11px; }

QWidget#navRail { background: #e6e8eb; }
QLabel#navCaption { color: #5c5f63; font-size: 11px; letter-spacing: 1px; padding: 0 10px; }
QPushButton#navItem { background: transparent; border: 1px solid transparent; border-radius: 6px;
    color: #3b3f44; text-align: left; padding: 0 11px; min-height: 33px; font-size: 12px; }
QPushButton#navItem:hover { background: #d8dade; color: #101214; }
QPushButton#navItem:checked { background: rgba(22,137,189,0.12); border-color: rgba(22,137,189,0.16);
    color: #1689bd; }
QFrame#navDivider { background: rgba(0,0,0,0.085); border: 0; }

QWidget#contentPane { background: #ffffff; }
QLabel#pageTitle { font-size: 21px; color: #1b1b1b; }
QLabel#pageDesc { font-size: 12px; color: #5f6368; }
QLabel#sectionTitle { font-size: 12px; font-weight: 600; color: #2b2e33; }
QLabel#rowLabel { color: #303236; font-size: 12px; }
QLabel#hint { color: #5f6368; font-size: 11px; }
QFrame#hLine { background: rgba(0,0,0,0.085); border: 0; max-height: 1px; }
QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; border: 0; }

QPushButton#btnPrimary { background: @GenCtrlBg@; color: @GenText@; border: 1px solid @GenCtrlLine@;
    border-radius: 7px; min-height: 30px; padding: 0 12px; font-size: 13px; font-weight: 600; }
QPushButton#btnPrimary:hover { background: @GenHover@; }
QPushButton#btnPrimary:disabled { color: @GenDisabled@; background: transparent;
    border-color: @GenCtrlLine@; }
QPushButton#btnSubtle, QPushButton#genNeutral { background: transparent; color: @GenText@;
    border: 1px solid transparent; border-radius: 7px; min-height: 30px; padding: 0 12px;
    font-size: 13px; }
QPushButton#btnSubtle:hover, QPushButton#genNeutral:hover { background: @GenHover@; }
QPushButton#btnSubtle:disabled, QPushButton#genNeutral:disabled { color: @GenDisabled@; background: transparent; }
QPushButton#btnDangerText { background: transparent; color: @GenError@;
    border: 1px solid transparent; border-radius: 7px; min-height: 30px; padding: 0 12px;
    font-size: 13px; }
QPushButton#btnDangerText:hover { background: @GenDangerBg@; }
QPushButton#btnDangerText:disabled { color: @GenDisabled@; background: transparent; }
QPushButton#cardButton { background: #ffffff; border: 1px solid #999999; border-radius: 7px;
    color: #303236; min-height: 54px; }
QPushButton#cardButton:hover { background: #f0f2f4; }
QPushButton#cardButton:checked { background: rgba(22,137,189,0.12); border-color: #1689bd;
    color: #1689bd; }
QPushButton#closeBtn { background: transparent; border: 0; color: @GenDesc@; min-width: 30px;
    min-height: 28px; padding: 0; border-radius: 6px; font-size: 14px; }
QPushButton#closeBtn:hover { background: @GenHover@; color: @GenText@; }

/* 系统确认框（Qt 标准 QMessageBox）：与深色块同一组规则，只靠令牌切换深浅。 */
QMessageBox { background: @GenContentBg@; }
QLabel#qt_msgbox_label { color: @GenText@; font-size: 13px; }
QLabel#qt_msgbox_informativelabel { color: @GenDesc@; font-size: 12px; }
QMessageBox QPushButton { background: @GenCtrlBg@; color: @GenText@;
    border: 1px solid @GenCtrlLine@; border-radius: 7px; min-height: 30px; min-width: 88px;
    padding: 0 12px; font-size: 13px; }
QMessageBox QPushButton:hover { background: @GenHover@; }
QMessageBox QPushButton:default { font-weight: 600; }
QMessageBox QPushButton:disabled { color: @GenDisabled@; }
)")); 
    }
    return resolveQss(QStringLiteral(R"(
QDialog { background: @GenContentBg@; }
QWidget#dlgTitleBar { background: @GenTitleBg@; border-bottom: 0;
    border-top-left-radius: 10px; border-top-right-radius: 10px; }
QLabel#dlgTitle { font-size: 11px; color: @GenDesc@; }
QWidget#dlgFooter { background: @GenTitleBg@; border-top: 1px solid @GenFooterLine@;
    border-bottom-left-radius: 10px; border-bottom-right-radius: 10px; }
QLabel#footerNote { color: @GenDesc@; font-size: 11px; }

QWidget#navRail { background: @GenNavBg@; }
QLabel#navCaption { color: @GenDesc@; font-size: 11px; letter-spacing: 1px; padding: 0 10px; }
QPushButton#navItem { background: transparent; border: 1px solid transparent; border-radius: 6px;
    color: #bfc3c8; text-align: left; padding: 0 11px; min-height: 33px; font-size: 12px; }
QPushButton#navItem:hover { background: #2d2f34; color: #ffffff; }
QPushButton#navItem:checked { background: rgba(85,192,240,0.12); border-color: rgba(85,192,240,0.16);
    color: #55c0f0; }
QFrame#navDivider { background: rgba(255,255,255,0.085); border: 0; }

QWidget#contentPane { background: #242528; }
QLabel#pageTitle { font-size: 21px; color: #f2f2f2; }
QLabel#pageDesc { font-size: 12px; color: #92979e; }
QLabel#sectionTitle { font-size: 12px; font-weight: 600; color: #eceeef; }
QLabel#rowLabel { color: #c5c8cc; font-size: 12px; }
QLabel#hint { color: #92979e; font-size: 11px; }
QFrame#hLine { background: rgba(255,255,255,0.085); border: 0; max-height: 1px; }
QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; border: 0; }

QPushButton#btnPrimary { background: @GenCtrlBg@; color: @GenText@; border: 1px solid @GenCtrlLine@;
    border-radius: 7px; min-height: 30px; padding: 0 12px; font-size: 13px; font-weight: 600; }
QPushButton#btnPrimary:hover { background: @GenHover@; }
QPushButton#btnPrimary:disabled { color: @GenDisabled@; background: transparent;
    border-color: @GenCtrlLine@; }
QPushButton#btnSubtle, QPushButton#genNeutral { background: transparent; color: @GenText@;
    border: 1px solid transparent; border-radius: 7px; min-height: 30px; padding: 0 12px;
    font-size: 13px; }
QPushButton#btnSubtle:hover, QPushButton#genNeutral:hover { background: @GenHover@; }
QPushButton#btnSubtle:disabled, QPushButton#genNeutral:disabled { color: @GenDisabled@; background: transparent; }
QPushButton#btnDangerText { background: transparent; color: @GenError@;
    border: 1px solid transparent; border-radius: 7px; min-height: 30px; padding: 0 12px;
    font-size: 13px; }
QPushButton#btnDangerText:hover { background: @GenDangerBg@; }
QPushButton#btnDangerText:disabled { color: @GenDisabled@; background: transparent; }
QPushButton#cardButton { background: #2b2d31; border: 1px solid #45484e; border-radius: 7px;
    color: #c6cacf; min-height: 54px; }
QPushButton#cardButton:hover { background: #34373c; }
QPushButton#cardButton:checked { background: rgba(85,192,240,0.12); border-color: #55c0f0;
    color: #55c0f0; }
QPushButton#closeBtn { background: transparent; border: 0; color: @GenDesc@; min-width: 30px;
    min-height: 28px; padding: 0; border-radius: 6px; font-size: 14px; }
QPushButton#closeBtn:hover { background: @GenHover@; color: @GenText@; }

/* —— 系统确认框（Qt 标准 QMessageBox，第 4 批弹窗统一，2026-11-22）——
   静态 API 建出来的框体不做自绘，只统一按钮尺寸/底座/默认钮字重与正文层级，
   让「删除确认 / 错误提示 / 热键冲突 / 转换结果」与二级界面同一套观感。 */
QMessageBox { background: @GenContentBg@; }
QLabel#qt_msgbox_label { color: @GenText@; font-size: 13px; }
QLabel#qt_msgbox_informativelabel { color: @GenDesc@; font-size: 12px; }
QMessageBox QPushButton { background: @GenCtrlBg@; color: @GenText@;
    border: 1px solid @GenCtrlLine@; border-radius: 7px; min-height: 30px; min-width: 88px;
    padding: 0 12px; font-size: 13px; }
QMessageBox QPushButton:hover { background: @GenHover@; }
QMessageBox QPushButton:default { font-weight: 600; }
QMessageBox QPushButton:disabled { color: @GenDisabled@; }
)"));
}

// 图片信息 HUD（左上覆盖层，Tab-HUD 设计定稿 2026-11-13）
// 2026-11-13 按 UI-001 §3.3 改为跟随主题：深色沿用 #212121@91% 材质不变，
// 浅色给 #FFFFFF@91% + 中性描边，避免浅色画布角落突然压一块深板。
// 底色/文字/边界由 HudBackdrop 自绘（hud::）+ hudQss() 共同出，
// panelQss() 只保留图层面板（与 HUD 同形态但跟随主题的白/深卡片）。
inline QString hudQss()
{
    return resolveQss(QStringLiteral(R"(
QWidget#infoPanel { background: transparent; }
/* 全局 QLabel 的 12px 会覆盖 setFont()，小字体档位改用动态属性选择器
   （MetadataPanel 重建行时写入 smallFont 属性）。 */
QLabel#infoTitle { color: @hudVal@; }
QLabel#infoKey { color: @hudKey@; }
QLabel#infoVal { color: @hudVal@; }
QLabel#infoVal[strong="true"] { font-weight: 600; }
QLabel#infoKey[smallFont="true"], QLabel#infoVal[smallFont="true"] { font-size: 10px; }
/* 复制/关闭 28x28 热区按钮为 paintEvent 自绘（悬停底/焦点环自绘），
   QSS 只负责抵消全局 QPushButton 的 min-height/padding。 */
QPushButton#hudToolBtn { min-height: 0; max-height: 28px; min-width: 28px;
    max-width: 28px; padding: 0; background: transparent; border: 0; }
/* 地图入口：中性文字链接（设计定稿：不用强调蓝），下划线由字体属性出 */
QPushButton#mapLink { background: transparent; border: 0; padding: 0;
    text-align: left; font-size: 12px; color: @hudLink@; }
QPushButton#mapLink:hover { color: @hudLinkHover@; }
QPushButton#mapLink[kbdFocus="true"] { border: 1px solid #1688f8; border-radius: 4px; }
QPushButton#histToggle { background: transparent; border: 0; padding: 0;
    text-align: left; font-size: 12px; font-weight: 600; color: @hudVal@; }
QPushButton#histToggle:hover { color: @hudLinkHover@; }
QPushButton#histToggle[kbdFocus="true"] { border: 1px solid #1688f8; border-radius: 4px; }
QFrame#hudSep { background: @hudSep@; border: 0; max-height: 1px; }
/* 性能页（Issue #67）：键名/图例走次要文字，值/分组标题走主文字；
   状态行用次要文字。颜色统一从 hud 令牌出，主题切换随 hudQss 重装。 */
QLabel#perfKey, QLabel#perfLegend { color: @hudKey@; }
QLabel#perfVal, QLabel#perfSection { color: @hudVal@; }
QLabel#perfStatus { color: @hudKey@; }
)"));
}

// 信息面板（图层面板共用形态）：跟随主题的卡片底。
// 浮层标准统一（2026-11-14）：图层面板底板/边界/圆角/阴影由 HudBackdrop /
// HudEffect 自绘（与信息浮层同源），面板本体透明，QSS 只管内容行与文字。
inline QString panelQss()
{
    if (isLight()) {
        return QStringLiteral(R"(
QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; border: 0; }
/* 图层面板：底板由 HudBackdrop 自绘，本体透明。
   所有按钮显式 min-height:0 / padding 抵消全局 QPushButton 的 30px 底高。 */
QWidget#layerPanel { background: transparent; border: 0; }
/* 标题 14px/600 由代码设置（与 infoTitle 一致），QSS 只管颜色。 */
QLabel#panelTitle { color: #1b1b1c; }
QPushButton#hudToolBtn { min-height: 0; max-height: 28px; min-width: 28px;
    max-width: 28px; padding: 0; background: transparent; border: 0; }
QPushButton#layerComposite, QPushButton#layerRow { min-height: 30px; background: transparent;
    border: 1px solid transparent; border-radius: 6px; text-align: left; padding: 0 8px;
    color: #1b1b1b; font-size: 12px; }
QPushButton#layerComposite { padding-left: 12px; }
QPushButton#layerComposite:hover, QWidget#layerItem:hover { background: rgba(0,0,0,0.05); }
QPushButton#layerComposite:checked, QWidget#layerItem[selected="true"] {
    background: rgba(11,111,159,0.10); border-radius: 6px; }
QPushButton#layerRow:focus, QPushButton#layerComposite:focus, QPushButton#layerFold:focus { border: 1px solid #0b6f9f; }
QPushButton#layerFold { min-height: 30px; padding: 0 8px 0 52px; background: transparent;
    border: 1px solid transparent; border-radius: 6px; text-align: left;
    color: #1b1b1b; font-size: 12px; font-weight: 600; }
QPushButton#layerFold:hover { background: rgba(0,0,0,0.05); }
QLabel#layerThumb { border: 1px solid #dfe0e2; border-radius: 3px; }
QLabel#layerHint { color: #5f6368; font-size: 11px; background: rgba(0,0,0,0.04);
    border-radius: 4px; }
)");
    }
    return QStringLiteral(R"(
QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; border: 0; }
/* 图层面板：底板由 HudBackdrop 自绘（深色材质+磨砂），本体透明。 */
QWidget#layerPanel { background: transparent; border: 0; }
QLabel#panelTitle { color: #f4f4f4; }
QPushButton#hudToolBtn { min-height: 0; max-height: 28px; min-width: 28px;
    max-width: 28px; padding: 0; background: transparent; border: 0; }
QPushButton#layerComposite, QPushButton#layerRow { min-height: 30px; background: transparent;
    border: 1px solid transparent; border-radius: 6px; text-align: left; padding: 0 8px;
    color: #e9eaec; font-size: 12px; }
QPushButton#layerComposite { padding-left: 12px; }
QPushButton#layerComposite:hover, QWidget#layerItem:hover { background: rgba(255,255,255,0.06); }
QPushButton#layerComposite:checked, QWidget#layerItem[selected="true"] {
    background: rgba(85,192,240,0.16); border-radius: 6px; }
QPushButton#layerRow:focus, QPushButton#layerComposite:focus, QPushButton#layerFold:focus { border: 1px solid #55c0f0; }
QPushButton#layerFold { min-height: 30px; padding: 0 8px 0 52px; background: transparent;
    border: 1px solid transparent; border-radius: 6px; text-align: left;
    color: #e9eaec; font-size: 12px; font-weight: 600; }
QPushButton#layerFold:hover { background: rgba(255,255,255,0.06); }
QLabel#layerThumb { border: 1px solid rgba(255,255,255,0.12); border-radius: 3px; }
QLabel#layerHint { color: #9ba0a5; font-size: 11px; background: rgba(255,255,255,0.05);
    border-radius: 4px; }
)");
}

} // namespace UiStyle

