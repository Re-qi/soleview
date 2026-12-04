// DOCK-2 底栏三档样式（Floating / Capsule / Edge）映射与几何/档位单测。
// 覆盖：配置键 ↔ 枚举互转与未知值回落；宽档轨道长度、贴底满宽与滑条上限；
// 窄档不超可用宽、轨道收起；宽档不常驻页码。
// #44：翻页两键相邻且统一排在进度区左侧（宽/中/窄三档都要断言）。
// 离屏 QApplication，不依赖真实光标。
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
    ActPrev = 11, ActSlider = 12, ActPageValue = 13,
    ActNext = 14, ActLock = 15, ActMore = 16,
};

struct Item {
    int act = 0;
    QRect rect;
};

static bool hasHidden(const QVector<int> &ids, int id)
{
    return ids.contains(id);
}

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

// 两枚翻页键相邻：左键右缘到右键左缘之间只留 1–8px 呼吸位。
static void checkNavAdjacent(const QVector<Item> &items)
{
    const Item *prev = findItem(items, ActPrev);
    const Item *next = findItem(items, ActNext);
    CHECK(prev != nullptr);
    CHECK(next != nullptr);
    if (!prev || !next) {
        return;
    }
    const int gap = next->rect.left() - prev->rect.right() - 1;
    CHECK(gap >= 1 && gap <= 8);
    CHECK(next->rect.left() >= prev->rect.right() + 1);
}

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen"));
    QApplication app(argc, argv);

    // —— 1. 配置键 ↔ 枚举互转；未知 / 空串一律回落 Floating ——
    CHECK(Chrome::ControlBar::styleFromString(QStringLiteral("floating")) == Style::Floating);
    CHECK(Chrome::ControlBar::styleFromString(QStringLiteral("capsule")) == Style::Capsule);
    CHECK(Chrome::ControlBar::styleFromString(QStringLiteral("edge")) == Style::Edge);
    CHECK(Chrome::ControlBar::styleFromString(QStringLiteral("weird")) == Style::Floating);
    CHECK(Chrome::ControlBar::styleFromString(QString()) == Style::Floating);

    CHECK(Chrome::ControlBar::styleKey(Style::Floating) == QStringLiteral("floating"));
    CHECK(Chrome::ControlBar::styleKey(Style::Capsule) == QStringLiteral("capsule"));
    CHECK(Chrome::ControlBar::styleKey(Style::Edge) == QStringLiteral("edge"));
    // 往返一致性
    CHECK(Chrome::ControlBar::styleKey(
              Chrome::ControlBar::styleFromString(QStringLiteral("capsule")))
          == QStringLiteral("capsule"));

    // —— 2. 三样式宽档几何（可用宽 1600，目录 10 张、当前第 3 张）——
    struct Case {
        Style style;
        const char *name;
        int expectTrack;      // 悬浮两档轨道定稿宽；Edge 只校验区间
        int expectWideWidth;  // 悬浮宽档自然宽（#44 换序后重算）；Edge 为 0 表示满宽
        bool filledWidth;     // Edge 宽档背景铺满可用宽
    };
    const Case cases[] = {
        { Style::Floating, "floating", 120, 540, false },
        { Style::Capsule,  "capsule",  288, 708, false },
        { Style::Edge,     "edge",       0,   0, true  },
    };

    for (const Case &c : cases) {
        Chrome::ControlBar bar;
        bar.setStyle(c.style);
        bar.setPage(3, 10);
        CHECK(bar.style() == c.style);

        // 宽档：进宽档、带滑条、不超出可用宽。
        bar.setAvailableWidth(1600);
        CHECK(bar.tierLevel() == 0);
        CHECK(bar.trackWidth() > 0);
        CHECK(bar.width() <= 1600);
        // 宽档全部动作上岛：滑条(9)、页码(10)都不在「更多」隐藏表里。
        CHECK(!hasHidden(bar.hiddenActionIds(), 9));
        CHECK(!hasHidden(bar.hiddenActionIds(), 10));

        // #44 宽档顺序：Prev → Next → 滑条 → 锁定。
        const QVector<Item> wideItems = parseItems(bar.layoutDump());
        checkNavAdjacent(wideItems);
        const Item *prev = findItem(wideItems, ActPrev);
        const Item *next = findItem(wideItems, ActNext);
        const Item *slider = findItem(wideItems, ActSlider);
        const Item *lock = findItem(wideItems, ActLock);
        CHECK(prev != nullptr && next != nullptr && slider != nullptr && lock != nullptr);
        if (prev && next && slider && lock) {
            CHECK(next->rect.left() > prev->rect.right());
            CHECK(slider->rect.left() > next->rect.right());
            CHECK(lock->rect.left() > slider->rect.right());
        }

        if (c.filledWidth) {
            // 贴底宽档：背景铺满窗口宽度；滑条有上限，最大化时两侧留白。
            CHECK(bar.width() == 1600);
            CHECK(bar.trackWidth() <= 320);
            CHECK(bar.trackWidth() >= 120);
            // 最大化更宽窗口：轨道被上限卡住，不再随窗口拉伸到边。
            bar.setAvailableWidth(2560);
            CHECK(bar.tierLevel() == 0);
            CHECK(bar.width() == 2560);
            CHECK(bar.trackWidth() == 320);
        } else {
            // 两套悬浮：自然宽岛，不满铺；轨道长度按各样式定稿。
            CHECK(bar.width() < 1600);
            CHECK(bar.trackWidth() == c.expectTrack);
            CHECK(bar.width() == c.expectWideWidth);
        }

        if (c.style == Style::Capsule) {
            bar.setAvailableWidth(650);
            CHECK(bar.tierLevel() == 0);
            CHECK(bar.trackWidth() == 182);
            CHECK(bar.width() == 602);
            checkNavAdjacent(parseItems(bar.layoutDump()));
        }

        // —— 中档：Prev → Next → 页码，翻页键仍相邻且在读数左侧 ——
        bar.setAvailableWidth(458);
        CHECK(bar.tierLevel() == 1);
        CHECK(bar.trackWidth() == 0);
        const QVector<Item> mediumItems = parseItems(bar.layoutDump());
        checkNavAdjacent(mediumItems);
        const Item *mNext = findItem(mediumItems, ActNext);
        const Item *mPage = findItem(mediumItems, ActPageValue);
        CHECK(mNext != nullptr && mPage != nullptr);
        if (mNext && mPage) {
            CHECK(mPage->rect.left() > mNext->rect.right());
        }
        if (!c.filledWidth) {
            CHECK(bar.width() == 319);
        } else {
            CHECK(bar.width() == 458);
        }

        // 窄窗：悬浮两套轨道收起；Edge 外壳铺满可用宽、滑条压到 48 保留且不进隐藏表。
        bar.setAvailableWidth(240);
        CHECK(bar.tierLevel() == 2);
        const QVector<Item> narrowItems = parseItems(bar.layoutDump());
        checkNavAdjacent(narrowItems);
        const Item *nNext = findItem(narrowItems, ActNext);
        const Item *nMore = findItem(narrowItems, ActMore);
        const Item *nSlider = findItem(narrowItems, ActSlider);
        CHECK(nNext != nullptr && nMore != nullptr);
        if (c.style == Style::Edge) {
            CHECK(bar.width() == 240);
            CHECK(bar.trackWidth() == 48);
            CHECK(!hasHidden(bar.hiddenActionIds(), 9));
            CHECK(nSlider != nullptr);
            if (nNext && nSlider && nMore) {
                CHECK(nSlider->rect.left() > nNext->rect.right());
                CHECK(nMore->rect.left() > nSlider->rect.right());
            }
        } else {
            CHECK(bar.trackWidth() == 0);
            CHECK(bar.width() <= 240);
            CHECK(bar.preferredWidth() <= 240 || bar.width() <= 240);
            CHECK(nSlider == nullptr);
            CHECK(nMore != nullptr && nNext != nullptr && nMore->rect.left() > nNext->rect.right());
        }
    }

    // —— 3. 6px 回滞：换序后按新自然宽重算阈值，但跨档仍需多 6px 才回宽档 ——
    for (Style style : { Style::Floating, Style::Capsule }) {
        Chrome::ControlBar bar;
        bar.setStyle(style);
        bar.setPage(3, 10);
        // Capsule 先缩到 120 px 才降档，因此与 Floating 的宽档下限相同。
        const int wideBase = 540 + 2 * 24;
        const int mediumBase = 319 + 2 * 24;
        bar.setAvailableWidth(1600);
        CHECK(bar.tierLevel() == 0);
        bar.setAvailableWidth(wideBase + 5);
        CHECK(bar.tierLevel() == 0);              // 已在宽档，低于 +6 仍留宽
        bar.setAvailableWidth(wideBase - 1);
        CHECK(bar.tierLevel() == 1);              // 跌破阈值才降中档
        bar.setAvailableWidth(wideBase + 5);
        CHECK(bar.tierLevel() == 1);              // 中档回宽档要 +6
        bar.setAvailableWidth(wideBase + 6);
        CHECK(bar.tierLevel() == 0);
        bar.setAvailableWidth(mediumBase - 1);
        CHECK(bar.tierLevel() == 2);
        bar.setAvailableWidth(mediumBase + 5);
        CHECK(bar.tierLevel() == 2);              // 窄档回中档同样要 +6
        bar.setAvailableWidth(mediumBase + 6);
        CHECK(bar.tierLevel() == 1);
    }

    // —— 4. 单张图：滑条禁用但几何不崩；多图目录宽档轨道在位 ——
    {
        Chrome::ControlBar bar;
        bar.setStyle(Style::Edge);
        bar.setPage(1, 1);
        bar.setAvailableWidth(1600);
        CHECK(bar.tierLevel() == 0);
        CHECK(bar.width() == 1600);

        bar.setPage(1, 500);
        bar.setAvailableWidth(1600);
        CHECK(bar.trackWidth() > 0);
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "dockstyle.pure: %d 项断言失败\n", g_failures);
        return 1;
    }
    std::printf("dockstyle.pure: OK\n");
    return 0;
}
