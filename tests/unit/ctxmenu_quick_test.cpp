// #88 升级版：右键菜单顶部快捷区（最多 5 项，默认 打开/复制/重命名/删除/设置）。
//
// 纯函数 + 配置层单测（不构造主窗口、不碰真实 %LOCALAPPDATA%）：配置文件一律写进
// QTemporaryDir，用完即删，退出后不留临时目录。
//   1) 出厂五项 / 上限常量 / 候选池成员（都在 MenuCatalog 单一真源里）；
//   2) 归一化：去空白、去重、过滤非法 id、截断到 5 项、保持原顺序；
//   3) 配置：缺键 = 出厂五项；显式空串 = 空列表；顺序往返；写盘前归一化；
//      历史坏值（重复 / 非法 / 超长 / QStringList 写法）都被接住；
//   4) 「恢复默认菜单」同时复位可见性与快捷区；
//   5) 正文去重规则与 settings 必可达（快捷区 / 正文原位必居其一）。
#include "Config.h"
#include "MenuCatalog.h"

#include <QCoreApplication>
#include <QDir>
#include <QSettings>
#include <QStringList>
#include <QTemporaryDir>

#include <cstdio>

namespace {

int g_failures = 0;

void check(bool ok, const char *what)
{
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "FAIL: %s\n", what);
    } else {
        std::printf("OK: %s\n", what);
    }
}

QString dump(const QStringList &ids)
{
    return ids.isEmpty() ? QStringLiteral("<empty>") : ids.join(QLatin1Char('/'));
}

QStringList list(std::initializer_list<const char *> items)
{
    QStringList out;
    for (const char *item : items) {
        out.append(QString::fromLatin1(item));
    }
    return out;
}

// 单命令判定：容器（Section / Group / Parent）一格放不下，永远不进快捷区。
bool singleCommand(AppMenu::Kind kind)
{
    return kind == AppMenu::Single || kind == AppMenu::Fixed || kind == AppMenu::Leaf;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    // ------------------------------------------------------------------
    // 1. 出厂五项与上限
    // ------------------------------------------------------------------
    check(AppMenu::kMaxQuickActions == 5, "上限常量为 5");
    const QStringList def = AppMenu::defaultQuickActions();
    check(def.size() == 5, "出厂五项：数量 5");
    check(def == list({"open_image", "copy_clipboard", "rename_file", "delete_file", "settings"}),
          "出厂五项：打开 / 复制 / 重命名 / 删除 / 设置");
    check(AppMenu::normalizeQuickActions(def) == def, "出厂五项本身已是归一化结果");
    for (const QString &id : def) {
        check(AppMenu::isQuickCandidate(id), qPrintable(QStringLiteral("出厂项在候选池：%1").arg(id)));
    }

    // ------------------------------------------------------------------
    // 2. 候选池：只收单命令，每项都有正文节点（可从正文回退 / 从正文隐藏）
    // ------------------------------------------------------------------
    QVector<AppMenu::QuickItem> pool = AppMenu::quickCandidates();
    check(pool.size() >= 8, "候选池不少于 8 项");
    for (const AppMenu::QuickItem &item : pool) {
        const QString id = QLatin1String(item.id);
        const AppMenu::Node *node = AppMenu::find(id);
        check(node != nullptr, qPrintable(QStringLiteral("候选有正文节点：%1").arg(id)));
        if (!node) {
            continue;
        }
        check(singleCommand(node->kind),
              qPrintable(QStringLiteral("候选不是容器（Group/Parent/Section）：%1").arg(id)));
        check(!AppMenu::quickLabel(id).isEmpty(),
              qPrintable(QStringLiteral("候选有短标签：%1").arg(id)));
        check(QLatin1String(item.icon) != QLatin1String(""),
              qPrintable(QStringLiteral("候选有图标名：%1").arg(id)));
        // 短标签不撑宽快捷格：2–4 个字符（「复制文件」是最长的一个例外）。
        check(AppMenu::quickLabel(id).size() >= 2 && AppMenu::quickLabel(id).size() <= 4,
              qPrintable(QStringLiteral("候选短标签 2–4 字：%1").arg(id)));
    }
    for (const char *id : {"always_on_top", "image_info", "locate_file", "copy_path",
                           "copy_file", "rot_left", "rot_right", "print",
                           "view_fit", "view_actual", "wallpaper"}) {
        check(AppMenu::isQuickCandidate(QLatin1String(id)),
              qPrintable(QStringLiteral("候选池覆盖：%1").arg(QLatin1String(id))));
    }
    for (const char *id : {"parent_rotate", "group_common", "group_task", "rot_none",
                           "copy_exif", "nonsense"}) {
        check(!AppMenu::isQuickCandidate(QLatin1String(id)),
              qPrintable(QStringLiteral("容器 / 未知 id 不进候选池：%1").arg(QLatin1String(id))));
    }

    // ------------------------------------------------------------------
    // 3. 归一化：去空白 / 去重（保留首次）/ 过滤非法 / 截断 5 / 保序
    // ------------------------------------------------------------------
    {
        const QStringList raw = {"copy_clipboard", " open_image ", "copy_clipboard",
                                 "nonsense", "parent_rotate", "delete_file"};
        const QStringList want = list({"copy_clipboard", "open_image", "delete_file"});
        const QStringList got = AppMenu::normalizeQuickActions(raw);
        check(got == want, qPrintable(QStringLiteral("归一化结果 %1").arg(dump(got))));
    }
    {
        const QStringList raw = {"open_image", "copy_clipboard", "rename_file",
                                 "delete_file", "settings", "always_on_top", "image_info"};
        const QStringList got = AppMenu::normalizeQuickActions(raw);
        check(got.size() == 5, "超长列表截断到 5 项");
        check(got == list({"open_image", "copy_clipboard", "rename_file",
                           "delete_file", "settings"}), "截断保留前 5 项，顺序不变");
    }
    check(AppMenu::normalizeQuickActions({}).isEmpty(), "空输入 → 空列表");
    check(AppMenu::normalizeQuickActions({"", "  ", ","}).isEmpty(),
          "只有空白 / 空项 → 空列表");

    // ------------------------------------------------------------------
    // 4. 配置层（临时 ini，不碰真实 AppData）
    // ------------------------------------------------------------------
    QTemporaryDir tmp;
    check(tmp.isValid(), "临时目录可用");
    if (!tmp.isValid()) {
        return 1;
    }
    const QString ini = tmp.filePath(QStringLiteral("config.ini"));
    const QString key = QStringLiteral("config/appmenu/quick_actions");

    {
        Config cfg(ini);
        check(cfg.appMenuQuickActions() == def, "缺键 → 出厂五项");
        check(!cfg.settings().contains(key), "缺键时不会顺手写盘");

        // 顺序往返
        const QStringList custom = list({"settings", "open_image", "print"});
        check(cfg.setAppMenuQuickActions(custom), "自定义顺序写盘成功");
        check(cfg.appMenuQuickActions() == custom, "顺序往返一致（设置 / 打开 / 打印）");

        // 写盘前归一化
        check(cfg.setAppMenuQuickActions({"delete_file", "delete_file", "nonsense",
                                          "copy_clipboard"}),
              "带重复与非法 id 的写盘成功");
        check(cfg.appMenuQuickActions() == list({"delete_file", "copy_clipboard"}),
              "写盘时已归一化（去重 + 过滤非法）");
        check(cfg.settings().value(key).toString() == QStringLiteral("delete_file,copy_clipboard"),
              "落盘为逗号分隔 id 列表");

        // 超过 5 项
        const QStringList many = {"open_image", "copy_clipboard", "rename_file",
                                  "delete_file", "settings", "always_on_top", "image_info"};
        check(cfg.setAppMenuQuickActions(many), "7 项写入成功（内部截断）");
        check(cfg.appMenuQuickActions().size() == 5, "读到最多 5 项");
        check(!cfg.appMenuQuickActions().contains(QStringLiteral("always_on_top")),
              "第 6 项起被截断");

        // 显式空串：用户清空快捷区
        check(cfg.setAppMenuQuickActions({}), "显式清空写盘成功");
        check(cfg.settings().contains(key), "清空后键仍然存在（不是删键）");
        check(cfg.appMenuQuickActions().isEmpty(), "显式空串 → 空列表（不回落默认）");

        // 历史坏值（手改 ini）：重复 + 非法 + 超长
        cfg.settings().setValue(key, QStringLiteral("nonsense,delete_file,,delete_file,"
                                                    "group_common,open_image,settings,"
                                                    "always_on_top,copy_clipboard"));
        cfg.settings().sync();
        const QStringList healed = cfg.appMenuQuickActions();
        check(healed == list({"delete_file", "open_image", "settings", "always_on_top",
                              "copy_clipboard"}),
              qPrintable(QStringLiteral("历史坏值被清洗：%1").arg(dump(healed))));

        // 多值写法（QSettings 把同名键读成 QStringList 的形态）
        cfg.settings().setValue(key, QStringList{"view_fit", "print"});
        cfg.settings().sync();
        check(cfg.appMenuQuickActions() == list({"view_fit", "print"}),
              "QStringList 形态的历史值也接得住");
    }

    // ------------------------------------------------------------------
    // 5. 恢复默认菜单：可见性 + 快捷区一起复位
    // ------------------------------------------------------------------
    {
        Config cfg(ini);
        cfg.settings().setValue(QStringLiteral("config/appmenu/open_image"), false);
        cfg.settings().setValue(QStringLiteral("config/appmenu/image_info"), false);
        cfg.settings().setValue(key, QStringLiteral("print"));
        cfg.settings().sync();
        check(!cfg.appMenuVisible(QStringLiteral("open_image")), "关掉「打开」后不可见");
        check(cfg.appMenuQuickActions() == list({"print"}), "快捷区只剩打印");

        check(cfg.resetAppMenuVisibility(), "恢复默认菜单成功");
        check(cfg.appMenuVisible(QStringLiteral("open_image")), "可见性复位：打开回来");
        check(cfg.appMenuVisible(QStringLiteral("image_info")), "可见性复位：图片信息回来");
        check(!cfg.settings().contains(key), "快捷区键被一起清掉");
        check(cfg.appMenuQuickActions() == def, "快捷区复位为出厂五项");
        check(cfg.appMenuVisible(QStringLiteral("settings")), "设置入口仍可见");
    }

    // ------------------------------------------------------------------
    // 6. 正文去重与 settings 必可达
    // ------------------------------------------------------------------
    check(AppMenu::quickCandidates().size() == pool.size(), "候选池两次读取规模一致");
    for (const QString &id : def) {
        QStringList quick = def;
        check(AppMenu::bodyHiddenByQuick(quick, id), qPrintable(QStringLiteral("在快捷区 → 正文隐藏：%1").arg(id)));
        quick.removeAll(id);
        check(!AppMenu::bodyHiddenByQuick(quick, id),
              qPrintable(QStringLiteral("移出快捷区 → 正文回退：%1").arg(id)));
    }
    // settings 永不可丢：快捷区里有它，或正文原位有它（两者必居其一）。
    {
        const QStringList empty;
        check(!AppMenu::bodyHiddenByQuick(empty, QStringLiteral("settings")),
              "快捷区空 → 设置保留在正文原位");
        const QStringList full = def;
        check(AppMenu::bodyHiddenByQuick(full, QStringLiteral("settings")),
              "快捷区有设置 → 正文不再重复");
    }
    // 没有快捷区时，所有候选都能回退正文（含 always_on_top 与 rename_file）。
    {
        const QStringList empty;
        for (const AppMenu::QuickItem &item : pool) {
            check(!AppMenu::bodyHiddenByQuick(empty, QLatin1String(item.id)),
                  qPrintable(QStringLiteral("清空快捷区后正文可见：%1")
                                     .arg(QLatin1String(item.id))));
        }
    }

    // ------------------------------------------------------------------
    // 7. 快捷格生效可见性：Parent（子菜单入口）不拦，分组总开关照旧拦
    // ------------------------------------------------------------------
    {
        Config cfg(ini);
        cfg.resetAppMenuVisibility();
        // 「图像旋转」Parent 出厂关闭（正文不出现二级菜单），但用户把「左转」
        // 显式放进快捷区时应当照常出现。
        check(!cfg.appMenuVisible(QStringLiteral("rot_left")),
              "旋转命令在正文默认不可见（父入口关闭）");
        check(cfg.appMenuQuickVisible(QStringLiteral("rot_left")),
              "旋转命令可进快捷格（Parent 开关不拦）");
        check(cfg.appMenuQuickVisible(QStringLiteral("view_fit")), "适合窗口可进快捷格");
        check(cfg.appMenuQuickVisible(QStringLiteral("print")), "打印可进快捷格");
        check(cfg.appMenuQuickVisible(QStringLiteral("rename_file")), "重命名可进快捷格");

        // 分组总开关照旧生效（危险操作 Section → 删除）。
        cfg.settings().setValue(QStringLiteral("config/appmenu/group_danger"), false);
        cfg.settings().sync();
        check(!cfg.appMenuQuickVisible(QStringLiteral("delete_file")),
              "危险操作总开关关掉后删除不能进快捷格");
        cfg.settings().setValue(QStringLiteral("config/appmenu/group_danger"), true);
        cfg.settings().sync();
        check(cfg.appMenuQuickVisible(QStringLiteral("delete_file")),
              "打开危险操作后删除回到快捷格");

        // 「图像处理」根组关掉 → 旋转整体不可进快捷格。
        cfg.settings().setValue(QStringLiteral("config/appmenu/group_image"), false);
        cfg.settings().sync();
        check(!cfg.appMenuQuickVisible(QStringLiteral("rot_left")),
              "图像处理总开关关掉后旋转不能进快捷格");

        // settings 关键入口：即使配置把它写成 false，快捷格仍可用。
        cfg.resetAppMenuVisibility();
        cfg.settings().setValue(QStringLiteral("config/appmenu/settings"), false);
        cfg.settings().sync();
        check(cfg.appMenuQuickVisible(QStringLiteral("settings")), "设置恒可进快捷格");
        cfg.resetAppMenuVisibility();
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "共 %d 项失败\n", g_failures);
        return 1;
    }
    std::printf("全部通过\n");
    return 0;
}
