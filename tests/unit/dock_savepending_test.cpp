// #6 无损保存独立按钮（Action::SaveLossless）回归：pending 态在三样式
// （floating / capsule / edge）× 三档（宽 / 中 / 窄）下的可见性、落位与命中区。
//
// 离屏 QApplication，直接构造 ControlBar；条目矩形取自 layoutDump() 落盘串，
// 与 --smoke dockdump 探针同一口径，不靠截图判定。
//
// 断言口径（按语义，不按裸数字硬判）：
//   1. pending 态岛上必须出现 SaveLossless（岛上枚举序 9），命中区 30×30，
//      矩形在外壳内、不与任何其它岛上条目重叠；
//   2. 隐藏集合不得把保存项收进「更多」菜单（MainWindow 兜底分支用菜单编号 13
//      表示无损保存；这里按语义断言隐藏集合不含 13）；
//   3. 有滑条时轨道 ≥ 48；pending 不把宽档滑条压短（与同档 clean 态轨道等长）；
//   4. 非 pending 态岛上不出现 SaveLossless；
//   5. 缩放胶囊 52×30、页码胶囊 41×30 不因新按钮变形。
#include "Chrome.h"

#include <QApplication>
#include <QRect>
#include <QRegularExpression>
#include <QString>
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

// 岛上条目枚举序（与 ControlBar::Action 一一对应）。
enum IslandAction {
    ActOpen = 1, ActList = 2, ActGroupBy = 3, ActOverview = 4,
    ActZoomOut = 5, ActZoomValue = 6, ActZoomIn = 7, ActRotate = 8,
    ActSaveLossless = 9, ActFullscreen = 10, ActPrev = 11, ActSlider = 12,
    ActPageValue = 13, ActNext = 14, ActLock = 15, ActMore = 16,
};

// MainWindow「更多」菜单里无损保存的菜单编号（hidden.contains(13) 兜底分支）。
constexpr int kSaveMenuHiddenId = 13;

struct Item {
    int act = 0;
    QRect rect;
};

static QVector<Item> parseItems(const QString &dump)
{
    QVector<Item> out;
    QRegularExpression re(QStringLiteral(R"((\d+):(-?\d+),(-?\d+),(-?\d+),(-?\d+))"));
    auto it = re.globalMatch(dump);
    while (it.hasNext()) {
        const auto m = it.next();
        out.push_back({m.captured(1).toInt(),
                       QRect(m.captured(2).toInt(), m.captured(3).toInt(),
                             m.captured(4).toInt(), m.captured(5).toInt())});
    }
    return out;
}

static const Item *findItem(const QVector<Item> &items, int act)
{
    for (const Item &it : items) {
        if (it.act == act) { return &it; }
    }
    return nullptr;
}

// 两矩形是否有正面积重叠（仅共边不算重叠）。
static bool areaOverlap(const QRect &a, const QRect &b)
{
    const QRect inter = a.intersected(b);
    return inter.width() > 0 && inter.height() > 0;
}

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen"));
    QApplication app(argc, argv);

    struct Cell {
        Style style;
        const char *name;
        int avail;
        int expectTier;
    };
    const Cell cells[] = {
        { Style::Floating, "floating-wide",   1600, 0 },
        { Style::Capsule,  "capsule-wide",   1600, 0 },
        { Style::Edge,     "edge-wide",      1600, 0 },
        { Style::Floating, "floating-medium",  458, 1 },
        { Style::Capsule,  "capsule-medium",   458, 1 },
        { Style::Edge,     "edge-medium",      458, 1 },
        { Style::Floating, "floating-narrow",   240, 2 },
        { Style::Capsule,  "capsule-narrow",    240, 2 },
        { Style::Edge,     "edge-narrow",       240, 2 },
    };

    for (const Cell &c : cells) {
        // —— clean 态基线：同一样式 / 可用宽，记录轨道与岛宽 ——
        Chrome::ControlBar clean;
        clean.setStyle(c.style);
        clean.setPage(3, 10);
        clean.setSavePending(false);
        clean.setAvailableWidth(c.avail);
        CHECK(clean.tierLevel() == c.expectTier);
        const QVector<Item> cleanItems = parseItems(clean.layoutDump());
        CHECK(findItem(cleanItems, ActSaveLossless) == nullptr);
        const int cleanTrack = clean.trackWidth();
        const int cleanWidth = clean.width();

        // —— pending 态：构造待保存几何变更 ——
        Chrome::ControlBar bar;
        bar.setStyle(c.style);
        bar.setPage(3, 10);
        bar.setSavePending(true);
        bar.setAvailableWidth(c.avail);
        CHECK(bar.isSavePending());
        CHECK(bar.tierLevel() == c.expectTier);

        const QString dump = bar.layoutDump();
        const QVector<Item> items = parseItems(dump);
        const Item *save = findItem(items, ActSaveLossless);

        // A1：保存钮必须上岛、命中区 30×30、在外壳内无裁切。
        CHECK(save != nullptr);
        if (save != nullptr) {
            CHECK(save->rect.width() == 30);
            CHECK(save->rect.height() == 30);
            CHECK(save->rect.x() >= 0);
            CHECK(save->rect.y() >= 0);
            CHECK(save->rect.x() + save->rect.width() <= bar.width());
            CHECK(save->rect.y() + save->rect.height() <= 44);

            // A2：不与任何其它岛上条目（Prev / Next / More / 缩放 / 滑条…）重叠。
            for (const Item &it : items) {
                if (it.act == ActSaveLossless) { continue; }
                CHECK(!areaOverlap(save->rect, it.rect));
            }
        }

        // A3：保存项不得进隐藏集合（菜单编号 13 = 无损保存，按语义断言）。
        CHECK(!bar.hiddenActionIds().contains(kSaveMenuHiddenId));

        // A4：有滑条时轨道 ≥ 48；pending 不得把宽档滑条压短。
        const Item *slider = findItem(items, ActSlider);
        if (slider != nullptr) {
            CHECK(bar.trackWidth() >= 48);
        }
        if (c.expectTier == 0) {
            CHECK(bar.trackWidth() == cleanTrack);
        }

        // A5：缩放胶囊 52×30、页码胶囊 41×30 不变形。
        const Item *zoom = findItem(items, ActZoomValue);
        if (zoom != nullptr) {
            CHECK(zoom->rect.width() == 52);
            CHECK(zoom->rect.height() == 30);
        }
        const Item *page = findItem(items, ActPageValue);
        if (page != nullptr) {
            CHECK(page->rect.width() == 41);
            CHECK(page->rect.height() == 30);
        }

        // pending 带来独立按钮，岛宽不得比 clean 更窄。
        CHECK(bar.width() >= cleanWidth);
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "dock-savepending.pure: %d 项断言失败\n", g_failures);
        return 1;
    }
    std::printf("dock-savepending.pure: OK\n");
    return 0;
}
