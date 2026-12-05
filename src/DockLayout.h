#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

// 底栏自定义布局（#9 · 2026-11-29 定稿）。
// ---------------------------------------------------------------------------
// 一份顺序表 = 用户看到的底栏按钮序列。条目分四类：
//   Action    —— 普通按钮，按命令 ID 去重；渲染时取 DockLayout 的图标映射
//   Separator —— 两颗按钮之间的竖线，可重复；首尾与连续多余的在 sanitize 里去掉
//   Pager     —— 翻页组（上一张 / 滑条 / 下一张），整体不可拆分
//   Lock      —— 底栏锁，固定在末端
// 默认顺序不写配置（空 = 默认），渲染仍走 ControlBar 的现行布局分支，保证
// 「默认顺序与现行版本逐像素一致」。自定义时才走通用排布。
namespace DockLayout {

enum class Kind { Action, Separator, Pager, Lock };

struct Entry {
    const char *key;
    const char *icon;   // AppIcon 语义 id；分隔线为空
    const char *cmd;    // CommandCatalog id；空 = 本地动作（总览 / 缩略图 / 倍率 / 无损保存 / 无边框）
    Kind kind;
};

// 语义 key（稳定，不随界面语言变化）。
namespace Key {
inline constexpr const char *Open          = "open";
inline constexpr const char *Overview      = "overview";
inline constexpr const char *List          = "list";
inline constexpr const char *ZoomOut       = "zoom_out";
inline constexpr const char *ZoomValue     = "zoom_value";
inline constexpr const char *ZoomIn        = "zoom_in";
inline constexpr const char *Rotate        = "rotate";
inline constexpr const char *RotateRight   = "rotate_right";
inline constexpr const char *SaveLossless  = "save_lossless";
inline constexpr const char *Fullscreen    = "fullscreen";
inline constexpr const char *Delete        = "delete";
inline constexpr const char *Copy          = "copy";
inline constexpr const char *SaveAs        = "save_as";
inline constexpr const char *Print         = "print";
inline constexpr const char *Info          = "info";
inline constexpr const char *Reveal        = "reveal";
inline constexpr const char *Resize        = "resize";
inline constexpr const char *Pin           = "pin";
inline constexpr const char *Borderless    = "borderless";
inline constexpr const char *Bookmark      = "bookmark";
inline constexpr const char *OpenWith      = "open_with";
inline constexpr const char *Separator     = "sep";
inline constexpr const char *Pager         = "pager";
inline constexpr const char *Lock          = "lock";
} // namespace Key

const QVector<Entry> &entries();
const Entry *find(const QString &key);

// 出厂顺序：与现行宽档底栏的观感一致（打开 / 总览 / 缩略图 → 缩放 → 旋转 →
// 无损保存 / 全屏 → 翻页组 → 锁）。空配置即此顺序，不落盘。
QStringList defaultOrder();

// 可用按钮区：不含翻页组与锁（两者是固定结构，只能在工具栏内整体移动）。
QStringList paletteOrder();
// #69：下方只列「尚未在当前布局中」的动作；分隔线是独立布局元素，可反复添加，
// 不进这张列表（由设置页单独的竖线控件承载）。判定只看顺序表里有没有该动作，
// 不受窄窗收纳与无损保存条件显隐影响。
QStringList availablePalette(const QStringList &currentOrder);

// 规范化：未知键忽略；普通动作按 key 去重；分隔线去首尾、去连续；
// 翻页组与锁各保留一份，锁固定在末尾。
QStringList sanitize(const QStringList &order);
QStringList sanitize(const QString &joined);
QString serialize(const QStringList &order);

// 拖放变换（#80）：只做顺序表增删，不动已有条目；结果由调用方再 sanitize
// 后落盘，这样设置页与单测共用同一份语义。
// insertAt —— 把 key 放到 index。
//   sourceIndex 指向 order 里的同一条 = 预览内移动，只摘走这一条；
//   sourceIndex < 0 = 从可用区新增：分隔线可重复、直接插入，普通动作仍按
//   key 去重（保持「拖入已有动作 = 换位」的原有行为）。
//   sourceIndex 越界或指向别的 key 时原样返回：伪造/过期的 move 不回退成插入。
QStringList insertAt(const QStringList &order, const QString &key, int index,
                     int sourceIndex = -1);
// removeAt —— 拖回可用区时只移除 index 处这一条；下标或 key 不匹配原样返回。
// 分隔线可以重复，不能按 key 全删。
QStringList removeAt(const QStringList &order, int index, const QString &key);

// 拖放载荷：可用区新增 = "add:<key>"，预览内移动 = "move:<下标>:<key>"。
// 解析严格按格式与表内 key 校验，失败时 valid=false；调用方必须拒绝这次拖放，
// 不能退回成「按 key 插入」或「按 key 删除」。
struct DragPayload {
    bool valid = false;
    bool fromPalette = false;
    int sourceIndex = -1;
    QString key;
};
QString makeDragPayload(const QString &key, int sourceIndex = -1);
DragPayload parseDragPayload(const QString &raw);

// 为一条新增分隔线找合法落点（从左到右的下标，插入到该下标之前）。
// 合法 = 插入后 sanitize 会保留：不在首尾、前后都不是分隔线、后面不是锁
// （锁前的分隔线会被当末尾清理）。从 preferred 起向两侧就近查找，找不到返回 -1。
int separatorSlot(const QStringList &order, int preferred);

bool isDefault(const QStringList &order);
// 顺序表里是否含至少一个普通动作。只剩「翻页组 + 锁」的骨架不是有效自定义布局：
// 它只可能是「空表被 sanitize」的产物，启动时应按未自定义处理。
bool hasAnyAction(const QStringList &order);
bool isAction(const QString &key);
bool isSeparator(const QString &key);
bool isLockedTail(const QString &key);
Kind kindOf(const QString &key);
QString iconId(const QString &key);
QString commandId(const QString &key);

} // namespace DockLayout
