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

// 规范化：未知键忽略；普通动作按 key 去重；分隔线去首尾、去连续；
// 翻页组与锁各保留一份，锁固定在末尾。
QStringList sanitize(const QStringList &order);
QStringList sanitize(const QString &joined);
QString serialize(const QStringList &order);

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
