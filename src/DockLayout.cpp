#include "DockLayout.h"

#include <QHash>
#include <QSet>

#include "CommandCatalog.h"

namespace DockLayout {
namespace {

// 图标一律走 AppIcon 的语义 id（唯一映射表在 AppIcon.cpp），这里不拼路径。
// #69 定稿家族逐项对齐：打开 folder_open、总览 apps、缩略图 image_multiple、
// 定位 folder_search、缩小 subtract、放大 add、全屏 full_screen_maximize、
// 左右旋 arrow_rotate_{counter,}clockwise、调整大小 resize、编辑器 image_edit、
// 无损保存 save、另存为 save_edit、删除 delete、复制 copy、打印 print、
// 图片信息 info、书签 bookmark、置顶 pin、无边框 square、锁 lock_{open,closed}。
// 适合／100% 是文字胶囊，没有图标 id（由绘制层直接出字）。
// 翻转 chevron_left / chevron_right 与滑条同属 Pager 固定骨架。
const QVector<Entry> &table()
{
    static const QVector<Entry> t = {
        { Key::Open,         "folder-open",                 Cmd::FileOpen,             Kind::Action },
        { Key::Overview,     "apps",                        nullptr,                   Kind::Action },
        { Key::List,         "list",                        nullptr,                   Kind::Action },
        { Key::ZoomOut,      "subtract",                    Cmd::ZoomOut,              Kind::Action },
        { Key::ZoomValue,    "",                            nullptr,                   Kind::Action },
        { Key::ZoomIn,       "add",                         Cmd::ZoomIn,               Kind::Action },
        { Key::Rotate,       "arrow-rotate-counterclockwise", Cmd::RotateLeft,         Kind::Action },
        { Key::RotateRight,  "arrow-rotate-clockwise",      Cmd::RotateRight,          Kind::Action },
        { Key::SaveLossless, "save",                        nullptr,                   Kind::Action },
        { Key::Fullscreen,   "full-screen-maximize",        Cmd::Fullscreen,           Kind::Action },
        { Key::Delete,       "trash",                       Cmd::FileDelete,           Kind::Action },
        { Key::Copy,         "copy",                        Cmd::CopyClipboard,        Kind::Action },
        { Key::SaveAs,       "save-edit",                   Cmd::FileSaveAs,           Kind::Action },
        { Key::Print,        "print",                       Cmd::FilePrint,            Kind::Action },
        { Key::Info,         "info",                        Cmd::InfoPanel,            Kind::Action },
        { Key::Reveal,       "folder-target",               Cmd::FileLocate,           Kind::Action },
        { Key::Resize,       "resize",                      Cmd::Resize,               Kind::Action },
        { Key::Pin,          "pin",                         Cmd::OnTop,                Kind::Action },
        { Key::Borderless,   "square",                      nullptr,                   Kind::Action },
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

QStringList availablePalette(const QStringList &currentOrder)
{
    QSet<QString> used;
    for (const QString &key : currentOrder) {
        const Entry *e = find(key);
        if (e && e->kind == Kind::Action)
            used.insert(QString::fromLatin1(e->key));
    }
    QStringList out;
    for (const QString &key : paletteOrder()) {
        if (kindOf(key) != Kind::Action)
            continue;   // 分隔线由设置页的独立竖线控件承载，可反复添加
        if (used.contains(key))
            continue;
        out << key;
    }
    return out;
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

QStringList insertAt(const QStringList &order, const QString &key, int index, int sourceIndex)
{
    const QString k = key.trimmed().toLower();
    if (!find(k))
        return order;
    QStringList out = order;
    int at = qBound(0, index, out.size());
    if (sourceIndex >= 0) {
        // 预览内移动：下标必须指向同一项，否则视为伪造/过期载荷，原样返回，
        // 不能回退成「按 key 插入」。
        if (sourceIndex >= out.size()
            || out.at(sourceIndex).trimmed().toLower() != k)
            return order;
        out.removeAt(sourceIndex);
        if (sourceIndex < at)
            --at;   // 源项摘走后，落点左移一位
    } else if (kindOf(k) != Kind::Separator) {
        // 普通动作按命令 ID 去重：从可用区拖入已有动作等于换位。
        // 摘走的位置在落点左边时落点也要左移，否则向右拖会偏一格。
        for (int i = out.size() - 1; i >= 0; --i) {
            if (out.at(i).trimmed().toLower() != k)
                continue;
            out.removeAt(i);
            if (i < at)
                --at;
        }
    }
    at = qBound(0, at, out.size());
    out.insert(at, k);
    return out;
}

QStringList removeAt(const QStringList &order, int index, const QString &key)
{
    QStringList out = order;
    if (index < 0 || index >= out.size())
        return out;
    if (out.at(index).trimmed().toLower() != key.trimmed().toLower())
        return out;
    out.removeAt(index);
    return out;
}

QString makeDragPayload(const QString &key, int sourceIndex)
{
    const QString k = key.trimmed().toLower();
    if (sourceIndex < 0)
        return QStringLiteral("add:") + k;
    return QStringLiteral("move:") + QString::number(sourceIndex) + QLatin1Char(':') + k;
}

DragPayload parseDragPayload(const QString &raw)
{
    DragPayload p;
    if (raw.isEmpty())
        return p;
    const QStringList parts = raw.split(QLatin1Char(':'));
    const QString key = parts.last();
    const Entry *e = find(key);
    if (!e || key != QLatin1String(e->key))
        return p;   // 只认表内规范 key，大小写/空白变体与未知项一律拒绝

    if (parts.size() == 2 && parts.first() == QLatin1String("add")) {
        // 可用区只有普通动作与分隔线；翻页组与锁不能从这里新增。
        if (e->kind != Kind::Action && e->kind != Kind::Separator)
            return p;
        p.valid = true;
        p.fromPalette = true;
        p.key = key;
        return p;
    }

    if (parts.size() == 3 && parts.first() == QLatin1String("move")) {
        bool ok = false;
        const int idx = parts.at(1).toInt(&ok);
        // 只收规范十进制；越界与「下标指向别的项」由落点按当前顺序表再校验。
        if (!ok || idx < 0 || parts.at(1) != QString::number(idx))
            return p;
        if (e->kind == Kind::Lock)
            return p;   // 锁固定在末端，不可移动
        p.valid = true;
        p.fromPalette = false;
        p.sourceIndex = idx;
        p.key = key;
        return p;
    }
    return p;
}

static bool separatorSlotLegal(const QStringList &order, int at)
{
    if (at <= 0 || at >= order.size())
        return false;
    const QString prev = order.at(at - 1).trimmed().toLower();
    const QString next = order.at(at).trimmed().toLower();
    return prev != QLatin1String(Key::Separator)
           && next != QLatin1String(Key::Separator)
           && next != QLatin1String(Key::Lock);
}

int separatorSlot(const QStringList &order, int preferred)
{
    const int n = order.size();
    if (n < 2)
        return -1;
    const int start = qBound(0, preferred, n);
    for (int d = 0; d <= n; ++d) {
        const int lo = start - d;
        if (lo >= 1 && lo < n && separatorSlotLegal(order, lo))
            return lo;
        const int hi = start + d;
        if (d > 0 && hi >= 1 && hi < n && separatorSlotLegal(order, hi))
            return hi;
    }
    return -1;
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
