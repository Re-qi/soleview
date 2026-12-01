// #9 底栏自定义布局（DockLayout 顺序表）纯逻辑与几何回归。
// 覆盖：出厂序与现行宽档观感一致；规范化（未知键 / 动作去重 / 分隔线清理 /
// 翻页组补齐 / 锁固定末尾 / 大小写与空白）；序列化往返；图标与命令映射；
// ControlBar 应用顺序后的可见顺序与落点；默认序 = 未自定义；三套外壳共用同一顺序；
// 窄档放不下的项进「更多」且底栏不越界。
// 离屏 QApplication，不依赖真实光标与桌面。
#include "Chrome.h"
#include "DockLayout.h"

#include <QApplication>
#include <QRect>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QVector>

#include <cstdio>

static int g_failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

using Style = Chrome::ControlBar::Style;

namespace {

QString k(const char *s)
{
    return QString::fromLatin1(s);
}

// 出厂序：现行宽档观感（前三颗 → 缩放组 → 旋转 / 无损保存 / 全屏 → 翻页组 → 锁）。
QStringList expectedDefault()
{
    return { k(DockLayout::Key::Open),        k(DockLayout::Key::Separator),
             k(DockLayout::Key::Overview),    k(DockLayout::Key::List),
             k(DockLayout::Key::Separator),   k(DockLayout::Key::ZoomOut),
             k(DockLayout::Key::ZoomValue),   k(DockLayout::Key::ZoomIn),
             k(DockLayout::Key::Separator),   k(DockLayout::Key::Rotate),
             k(DockLayout::Key::SaveLossless), k(DockLayout::Key::Fullscreen),
             k(DockLayout::Key::Separator),   k(DockLayout::Key::Pager),
             k(DockLayout::Key::Lock) };
}

int indexOfKey(const QStringList &list, const char *key)
{
    return list.indexOf(k(key));
}

// 从 layoutDump 的 items=[...] 里取动作编号序列（默认布局没有 key，只能按编号验）。
QVector<int> actionIds(const QString &dump)
{
    QVector<int> ids;
    const int start = dump.indexOf(QStringLiteral("items=["));
    if (start < 0) {
        return ids;
    }
    const int end = dump.indexOf(QLatin1Char(']'), start);
    const QString body = dump.mid(start + 7, end - start - 7);
    QRegularExpression re(QStringLiteral("(\\d+):"));
    auto it = re.globalMatch(body);
    while (it.hasNext()) {
        ids << it.next().captured(1).toInt();
    }
    return ids;
}

} // namespace

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen"));
    QApplication app(argc, argv);

    // —— 1. 出厂序 ——
    CHECK(DockLayout::defaultOrder() == expectedDefault());
    CHECK(DockLayout::isDefault(DockLayout::defaultOrder()));
    // 空表不是「出厂」：规范化后只剩骨架（翻页组 + 锁），不能当成未自定义。
    CHECK(!DockLayout::isDefault({}));
    CHECK(DockLayout::sanitize(QStringList())
          == QStringList({ k(DockLayout::Key::Pager), k(DockLayout::Key::Lock) }));
    CHECK(!DockLayout::isDefault({ k(DockLayout::Key::Open) }));

    // —— 1b. 骨架识别：只剩「翻页组 + 锁」不是有效自定义，配置层按未自定义处理 ——
    // 旧版把空表直接 sanitize 后落盘成 skeleton，启动时会把四钮抹掉（#4 验收问题）。
    CHECK(DockLayout::hasAnyAction(DockLayout::defaultOrder()));
    CHECK(!DockLayout::hasAnyAction(DockLayout::sanitize(QStringList())));
    CHECK(!DockLayout::hasAnyAction({ k(DockLayout::Key::Pager), k(DockLayout::Key::Lock) }));
    CHECK(DockLayout::hasAnyAction({ k(DockLayout::Key::Rotate) }));

    // —— 2. 规范化：未知键丢弃、动作去重、分隔线清理、翻页组补齐、锁固定末尾 ——
    {
        const QStringList messy = DockLayout::sanitize(
            { k("ROTATE"), k("open"), k("rotate"), k("sep"), k("bogus"),
              k("sep"), k("sep"), k("pager"), k("lock"), k("open") });
        const QStringList want = { k(DockLayout::Key::Rotate),
                                   k(DockLayout::Key::Open),
                                   k(DockLayout::Key::Separator),
                                   k(DockLayout::Key::Pager),
                                   k(DockLayout::Key::Lock) };
        CHECK(messy == want);
        // 首部分隔线、连续分隔线、末尾分隔线都清掉。
        CHECK(DockLayout::sanitize({ k("sep"), k("sep"), k("open"), k("sep") })
              == QStringList({ k(DockLayout::Key::Open), k(DockLayout::Key::Pager),
                               k(DockLayout::Key::Lock) }));
        // 锁不论写在哪，最后统一补在末尾。
        CHECK(DockLayout::sanitize({ k("lock"), k("open") })
              == QStringList({ k(DockLayout::Key::Open), k(DockLayout::Key::Pager),
                               k(DockLayout::Key::Lock) }));
        // 翻页组写两次只保留一份，且缺失时自动补在锁之前。
        const QStringList twoPagers = DockLayout::sanitize(
            { k("pager"), k("open"), k("pager") });
        CHECK(twoPagers.count(k(DockLayout::Key::Pager)) == 1);
        CHECK(twoPagers.last() == k(DockLayout::Key::Lock));
        CHECK(DockLayout::sanitize({ k("open"), k("list") })
              == QStringList({ k(DockLayout::Key::Open), k(DockLayout::Key::List),
                               k(DockLayout::Key::Pager), k(DockLayout::Key::Lock) }));
        // 空白与大小写容忍。
        CHECK(DockLayout::sanitize({ QStringLiteral("  Open  ") }).first()
              == k(DockLayout::Key::Open));
    }

    // —— 3. 序列化往返 ——
    {
        const QStringList custom = { k(DockLayout::Key::List), k(DockLayout::Key::Open),
                                     k(DockLayout::Key::Separator),
                                     k(DockLayout::Key::Rotate), k(DockLayout::Key::Pager) };
        const QString joined = DockLayout::serialize(custom);
        CHECK(!joined.isEmpty());
        CHECK(DockLayout::sanitize(joined) == DockLayout::sanitize(custom));
        CHECK(DockLayout::sanitize(QString()) == DockLayout::sanitize(QStringList()));
    }

    // —— 4. 图标与命令映射 ——
    {
        // 分隔线与翻页组没有图标；普通动作必须有图标，否则底栏会出现空位。
        CHECK(DockLayout::iconId(k(DockLayout::Key::Separator)).isEmpty());
        CHECK(DockLayout::iconId(k(DockLayout::Key::Pager)).isEmpty());
        for (const DockLayout::Entry &e : DockLayout::entries()) {
            if (e.kind == DockLayout::Kind::Action) {
                CHECK(!DockLayout::iconId(QString::fromLatin1(e.key)).isEmpty());
            }
        }
        // 有命令的键映射到非空命令 ID；纯本地动作（总览 / 缩略图 / 倍率 / 无损保存）为空。
        CHECK(!DockLayout::commandId(k(DockLayout::Key::Rotate)).isEmpty());
        CHECK(!DockLayout::commandId(k(DockLayout::Key::Fullscreen)).isEmpty());
        CHECK(!DockLayout::commandId(k(DockLayout::Key::Open)).isEmpty());
        CHECK(DockLayout::commandId(k(DockLayout::Key::Overview)).isEmpty());
        CHECK(DockLayout::commandId(k(DockLayout::Key::ZoomValue)).isEmpty());
        CHECK(DockLayout::commandId(QStringLiteral("bogus")).isEmpty());
        CHECK(DockLayout::find(QStringLiteral("bogus")) == nullptr);
    }

    // —— 5. 默认态：未自定义、顺序即出厂、无隐藏项 ——
    {
        Chrome::ControlBar bar;
        bar.setPage(3, 10);
        bar.setAvailableWidth(1600);
        CHECK(bar.tierLevel() == 0);
        CHECK(!bar.hasCustomLayout());
        CHECK(bar.buttonLayout() == DockLayout::defaultOrder());
        CHECK(bar.hiddenKeys().isEmpty());
        const QVector<int> ids = actionIds(bar.layoutDump());
        CHECK(!ids.isEmpty());
        // 宽档第一项是「打开」(Action::Open = 1)。
        CHECK(ids.first() == 1);
        // 默认分支不带 key：按 key 的取证接口在默认态应返回空，避免误判。
        CHECK(bar.buttonLayoutDump().isEmpty());
        CHECK(bar.itemRectFor(k(DockLayout::Key::Open)).isNull());
    }

    // —— 5b. 启动契约：空表 = 未自定义（配置为空时 MainWindow 直接喂 setButtonLayout({})）——
    {
        Chrome::ControlBar fresh;
        fresh.setPage(3, 10);
        fresh.setButtonLayout(QStringList());
        CHECK(!fresh.hasCustomLayout());
        fresh.setAvailableWidth(1600);
        const QVector<int> freshIds = actionIds(fresh.layoutDump());
        // 出厂分支必须把四钮（打开 1 / 总览 4 / 缩略图 2 / 旋转 8）和缩放都留在岛上。
        CHECK(freshIds.contains(1));
        CHECK(freshIds.contains(2));
        CHECK(freshIds.contains(4));
        CHECK(freshIds.contains(8));
        CHECK(freshIds.contains(5) && freshIds.contains(7));

        // 已自定义后再次喂空表 = 回到出厂，不是「只剩骨架」。
        Chrome::ControlBar back;
        back.setPage(3, 10);
        back.setButtonLayout({ k(DockLayout::Key::Rotate), k(DockLayout::Key::Open) });
        CHECK(back.hasCustomLayout());
        back.setButtonLayout(QStringList());
        CHECK(!back.hasCustomLayout());
    }

    // —— 6. 应用自定义顺序：可见顺序与落点都跟着走 ——
    {
        Chrome::ControlBar bar;
        bar.setPage(3, 10);
        bar.setButtonLayout({ k(DockLayout::Key::Rotate), k(DockLayout::Key::Open),
                              k(DockLayout::Key::Overview), k(DockLayout::Key::List) });
        bar.setAvailableWidth(1600);
        CHECK(bar.hasCustomLayout());
        CHECK(bar.buttonLayout().first() == k(DockLayout::Key::Rotate));

        const QString dump = bar.buttonLayoutDump();
        CHECK(dump.startsWith(QStringLiteral("rotate,open,overview,list")));
        const QRect rotate = bar.itemRectFor(k(DockLayout::Key::Rotate));
        const QRect open = bar.itemRectFor(k(DockLayout::Key::Open));
        const QRect overview = bar.itemRectFor(k(DockLayout::Key::Overview));
        const QRect list = bar.itemRectFor(k(DockLayout::Key::List));
        CHECK(!rotate.isNull() && !open.isNull() && !overview.isNull() && !list.isNull());
        CHECK(rotate.x() < open.x());
        CHECK(open.x() < overview.x());
        CHECK(overview.x() < list.x());
        // 不重叠。
        CHECK(rotate.right() < open.x());
        CHECK(list.right() < bar.width());
        CHECK(bar.width() <= 1600);
    }

    // —— 7. 拖回出厂序 = 取消自定义（不留「假自定义」）——
    {
        Chrome::ControlBar bar;
        bar.setButtonLayout({ k(DockLayout::Key::List), k(DockLayout::Key::Open) });
        CHECK(bar.hasCustomLayout());
        bar.setButtonLayout(DockLayout::defaultOrder());
        CHECK(!bar.hasCustomLayout());
        CHECK(bar.buttonLayout() == DockLayout::defaultOrder());
    }

    // —— 8. 三套外壳共用同一顺序（按钮身份不随外壳变）——
    for (Style style : { Style::Floating, Style::Capsule, Style::Edge }) {
        Chrome::ControlBar bar;
        bar.setStyle(style);
        bar.setPage(3, 10);
        bar.setButtonLayout({ k(DockLayout::Key::List), k(DockLayout::Key::Rotate),
                              k(DockLayout::Key::Open),
                              k(DockLayout::Key::Overview) });
        bar.setAvailableWidth(1600);
        CHECK(bar.tierLevel() == 0);
        const QString dump = bar.buttonLayoutDump();
        CHECK(dump.startsWith(QStringLiteral("list,rotate,open,overview")));
        const QRect l = bar.itemRectFor(k(DockLayout::Key::List));
        const QRect r = bar.itemRectFor(k(DockLayout::Key::Rotate));
        const QRect o = bar.itemRectFor(k(DockLayout::Key::Open));
        CHECK(!l.isNull() && !r.isNull() && !o.isNull());
        CHECK(l.x() < r.x() && r.x() < o.x());
    }

    // —— 9. 窄档：放不下的项收进「更多」，底栏不越界 ——
    for (Style style : { Style::Floating, Style::Capsule, Style::Edge }) {
        Chrome::ControlBar bar;
        bar.setStyle(style);
        bar.setPage(3, 10);
        // 把可用区整表都摊上去，窄档必然要折叠。
        bar.setButtonLayout(DockLayout::paletteOrder());
        bar.setAvailableWidth(240);
        CHECK(bar.tierLevel() == 2);
        CHECK(bar.hasCustomLayout());
        CHECK(bar.width() <= 240);
        // 触发一次排布（items() 在取布局时才算），才有折叠结果可查。
        const QVector<int> ids = actionIds(bar.layoutDump());
        CHECK(!ids.isEmpty());
        const QStringList hidden = bar.hiddenKeys();
        CHECK(!hidden.isEmpty());
        // 折叠项必须来自可用区，且不能把翻页组或锁折进去（骨架常驻）。
        const QStringList palette = DockLayout::paletteOrder();
        for (const QString &key : hidden) {
            CHECK(palette.contains(key));
            CHECK(key != k(DockLayout::Key::Pager));
            CHECK(key != k(DockLayout::Key::Lock));
        }
        // 折叠的键不再占落点。
        for (const QString &key : hidden) {
            CHECK(bar.itemRectFor(key).isNull());
        }
        // 翻页组在窄档退成「上一张 / 下一张」仍上岛，锁固定在末端。
        CHECK(ids.contains(static_cast<int>(11)));   // Prev
        CHECK(ids.contains(static_cast<int>(14)));   // Next
        CHECK(ids.contains(static_cast<int>(15)));   // Lock
        const QRect lock = bar.itemRectFor(k(DockLayout::Key::Lock));
        CHECK(!lock.isNull());
        CHECK(lock.right() < bar.width());
        // 有折叠才出现「更多」。
        if (!hidden.isEmpty()) {
            CHECK(ids.contains(static_cast<int>(16)));   // More
        }
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "docklayout.pure: %d 项断言失败\n", g_failures);
        return 1;
    }
    std::printf("docklayout.pure: OK\n");
    return 0;
}
