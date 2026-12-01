#include "DockLayout.h"

#include <QHash>
#include <QSet>

#include "CommandCatalog.h"

namespace DockLayout {
namespace {

// 图标一律走 AppIcon 的语义 id（唯一映射表在 AppIcon.cpp），这里不拼路径。
// 与定稿表一一对应：打开 folder_open、总览 apps、缩略图 image_multiple、
// 缩小 subtract、放大 add、左旋 arrow_rotate_counterclockwise、全屏 full_screen_maximize；
// 翻页 chevron_left / chevron_right；可添加项按定稿家族给 id。
const QVector<Entry> &table()
{
    static const QVector<Entry> t = {
        { Key::Open,         "folder-open",                 Cmd::FileOpen,             Kind::Action },
        { Key::Overview,     "apps",                        nullptr,                   Kind::Action },
        { Key::List,         "list",                        nullptr,                   Kind::Action },
        { Key::ZoomOut,      "subtract",                    Cmd::ZoomOut,              Kind::Action },
        { Key::ZoomValue,    "frame",                       nullptr,                   Kind::Action },
        { Key::ZoomIn,       "add",                         Cmd::ZoomIn,               Kind::Action },
        { Key::Rotate,       "arrow-rotate-counterclockwise", Cmd::RotateLeft,         Kind::Action },
        { Key::RotateRight,  "rotate-cw",                   Cmd::RotateRight,          Kind::Action },
        // 包内缺 save_edit / resize / square 家族：按图标系统既有回退规则，
        // 无损保存改用 checkmark_circle（写回完成），另存为用 save，调整大小用 crop，
        // 无边框用 frame。缺件记录见回执「未做项」。
        { Key::SaveLossless, "checkmark-circle",            nullptr,                   Kind::Action },
        { Key::Fullscreen,   "full-screen-maximize",        Cmd::Fullscreen,           Kind::Action },
        { Key::Delete,       "trash",                       Cmd::FileDelete,           Kind::Action },
        { Key::Copy,         "copy",                        Cmd::CopyClipboard,        Kind::Action },
        { Key::SaveAs,       "save",                        Cmd::FileSaveAs,           Kind::Action },
        { Key::Print,        "print",                       Cmd::FilePrint,            Kind::Action },
        { Key::Info,         "info",                        Cmd::InfoPanel,            Kind::Action },
        { Key::Reveal,       "folder-target",               Cmd::FileLocate,           Kind::Action },
        { Key::Resize,       "crop",                        Cmd::Resize,               Kind::Action },
        { Key::Pin,          "pin",                         Cmd::OnTop,                Kind::Action },
        { Key::Borderless,   "frame",                       nullptr,                   Kind::Action },
        { Key::Bookmark,     "bookmark",                    Cmd::BookmarkToggle,       Kind::Action },
        { Key::OpenWith,     "image-edit",                  Cmd::FileOpenWithEditor,   Kind::Action },
        { Key::Separator,    "",                            nullptr,                   Kind::Separator },
        { Key::Pager,        "",                            nullptr,                   Kind::Pager },
        { Key::Lock,         "lock",                        nullptr,                   Kind::Lock },
    };
    return t;
}

} // namespace

const QVector<Entry> &entries()
{
    return table();
}

const Entry *find(const QString &key)
{
    const QString k = key.trimmed().toLower();
    for (const Entry &e : table()) {
        if (k == QLatin1String(e.key))
            return &e;
    }
    return nullptr;
}

Kind kindOf(const QString &key)
{
    const Entry *e = find(key);
    return e ? e->kind : Kind::Action;
}

QString iconId(const QString &key)
{
    const Entry *e = find(key);
    return e ? QString::fromLatin1(e->icon) : QString();
}

QString commandId(const QString &key)
{
    const Entry *e = find(key);
    return e ? QString::fromLatin1(e->cmd) : QString();
}

bool isAction(const QString &key)
{
    return kindOf(key) == Kind::Action;
}

bool isSeparator(const QString &key)
{
    return kindOf(key) == Kind::Separator;
}

bool isLockedTail(const QString &key)
{
    return kindOf(key) == Kind::Lock;
}

QStringList defaultOrder()
{
    // 现行宽档观感：前三颗 → 缩放组 → 旋转（+无损保存）→ 全屏 → 翻页组 → 锁。
    return { QString::fromLatin1(Key::Open),
             QString::fromLatin1(Key::Separator),
             QString::fromLatin1(Key::Overview),
             QString::fromLatin1(Key::List),
             QString::fromLatin1(Key::Separator),
             QString::fromLatin1(Key::ZoomOut),
             QString::fromLatin1(Key::ZoomValue),
             QString::fromLatin1(Key::ZoomIn),
             QString::fromLatin1(Key::Separator),
             QString::fromLatin1(Key::Rotate),
             QString::fromLatin1(Key::SaveLossless),
             QString::fromLatin1(Key::Fullscreen),
             QString::fromLatin1(Key::Separator),
             QString::fromLatin1(Key::Pager),
             QString::fromLatin1(Key::Lock) };
}

QStringList paletteOrder()
{
    static const QStringList keys = []() {
        QStringList out;
        for (const Entry &e : table()) {
            if (e.kind == Kind::Action || e.kind == Kind::Separator)
                out << QString::fromLatin1(e.key);
        }
        return out;
    }();
    return keys;
}

QStringList sanitize(const QStringList &order)
{
    QStringList out;
    QSet<QString> seen;
    bool pager = false;
    for (const QString &raw : order) {
        const QString k = raw.trimmed().toLower();
        const Entry *e = find(k);
        if (!e)
            continue;
        if (e->kind == Kind::Action) {
            if (seen.contains(k))
                continue;   // 普通动作按命令去重
            seen.insert(k);
            out << k;
        } else if (e->kind == Kind::Separator) {
            if (out.isEmpty() || out.last() == QLatin1String(Key::Separator))
                continue;   // 开头与连续多余的分隔线去掉
            out << k;
        } else if (e->kind == Kind::Pager) {
            if (pager)
                continue;
            pager = true;
            out << k;
        }
        // 锁在末尾统一补，不在这里插入
    }
    while (!out.isEmpty() && out.last() == QLatin1String(Key::Separator))
        out.removeLast();   // 末尾分隔线去掉
    if (!pager) {
        // 翻页组是底栏的骨架，缺了就补回锁之前。
        out << QString::fromLatin1(Key::Pager);
    }
    out << QString::fromLatin1(Key::Lock);
    return out;
}

QStringList sanitize(const QString &joined)
{
    QStringList in;
    for (const QString &part : joined.split(QLatin1Char(','), Qt::SkipEmptyParts))
        in << part;
    return sanitize(in);
}

QString serialize(const QStringList &order)
{
    return sanitize(order).join(QLatin1Char(','));
}

bool isDefault(const QStringList &order)
{
    return sanitize(order) == defaultOrder();
}

bool hasAnyAction(const QStringList &order)
{
    for (const QString &key : order) {
        if (kindOf(key) == Kind::Action)
            return true;
    }
    return false;
}

} // namespace DockLayout
