// #57 纯测：铬件字体族栈（Chrome::uiFont 用的那一份口径）。
//
// 两件事：
//   1. 族栈内容 —— 按界面语言点名 CJK 字体，拉丁仍留 Segoe UI；
//   2. 真实字形来源 —— 在系统字体库里排一遍「具」「信」，确认出形的 rawFont 就是
//      简中（或繁中 / 日文）字体，而不是系统回退随手给的日文字体。
//      截图看不出族名，这一条才是「不再取日文字形」的机器可判定证据。
#include "UiFont.h"

#include <QFontDatabase>
#include <QFontInfo>
#include <QGlyphRun>
#include <QGuiApplication>
#include <QStringList>
#include <QTextLayout>
#include <QTextOption>

#include <cstdio>

namespace {

int g_failures = 0;

void check(bool ok, const char *expr, int line)
{
    if (ok) {
        return;
    }
    std::fprintf(stderr, "FAIL ui_font_test.cpp:%d  %s\n", line, expr);
    ++g_failures;
}

#define CHECK(cond) check((cond), #cond, __LINE__)

bool hasFamily(const QString &family)
{
    return QFontDatabase::families().contains(family, Qt::CaseInsensitive);
}

// 「这个字最终由哪个字体出形」：排一行字，取第一个有字形的 run 的 rawFont。
QString glyphFamily(const QFont &font, const QString &text)
{
    QTextLayout layout(text, font);
    QTextOption opt;
    opt.setWrapMode(QTextOption::NoWrap);
    layout.setTextOption(opt);
    layout.beginLayout();
    QTextLine line = layout.createLine();
    layout.endLayout();
    if (!line.isValid()) {
        return QString();
    }
    for (const QGlyphRun &run : line.glyphRuns()) {
        const QString name = run.rawFont().familyName();
        if (!name.isEmpty()) {
            return name;
        }
    }
    return QString();
}

bool looksSimplifiedChinese(const QString &family)
{
    return family.contains(QLatin1String("YaHei"), Qt::CaseInsensitive);
}

bool looksJapanese(const QString &family)
{
    return family.contains(QLatin1String("Yu Gothic"), Qt::CaseInsensitive)
           || family.contains(QLatin1String("MS Gothic"), Qt::CaseInsensitive)
           || family.contains(QLatin1String("Meiryo"), Qt::CaseInsensitive);
}

} // namespace

int main(int argc, char **argv)
{
    // 字体族与字形来源都要走系统字体库：Windows 上 offscreen 插件不会加载
    // DirectWrite 字体库（只有极少数族），那样「具/信」一律查不到。这里用真实
    // windows 平台但不建窗口，只查库与排版。
    QGuiApplication app(argc, argv);

    // —— 1. 族栈口径 ——
    const QStringList zh = UiFont::familiesFor(QStringLiteral("zh_CN"));
    CHECK(zh.value(0) == QLatin1String("Microsoft YaHei UI"));
    CHECK(zh.contains(QStringLiteral("Segoe UI")));

    const QStringList tw = UiFont::familiesFor(QStringLiteral("zh_TW"));
    CHECK(tw.value(0) == QLatin1String("Microsoft JhengHei UI"));

    const QStringList ja = UiFont::familiesFor(QStringLiteral("ja_JP"));
    CHECK(ja.value(0) == QLatin1String("Yu Gothic UI"));

    const QStringList en = UiFont::familiesFor(QStringLiteral("en_US"));
    CHECK(en.size() == 1);
    CHECK(en.value(0) == QLatin1String("Segoe UI"));

    // 未知 / 空语言码按英文处理，不要凭空塞 CJK 字体。
    CHECK(UiFont::familiesFor(QString()).value(0) == QLatin1String("Segoe UI"));

    // —— 2. 真实字形来源 ——
    const QFont zhFont = UiFont::font(12, QFont::Normal, QStringLiteral("zh_CN"));
    std::printf("zh_CN families=%s primary=%s\n",
                qPrintable(zhFont.families().join(QLatin1Char('|'))),
                qPrintable(QFontInfo(zhFont).family()));

    if (!hasFamily(QStringLiteral("Microsoft YaHei UI"))) {
        std::printf("SKIP 本机没有 Microsoft YaHei UI，跳过简中字形断言\n");
    } else {
        for (const QString &ch : {QStringLiteral("具"), QStringLiteral("信")}) {
            const QString fam = glyphFamily(zhFont, ch);
            std::printf("zh_CN glyph %s -> %s\n", qPrintable(ch), qPrintable(fam));
            CHECK(!fam.isEmpty());
            CHECK(looksSimplifiedChinese(fam));
            CHECK(!looksJapanese(fam));   // 就是本单要防的回退
        }
    }

    // 日文界面保持日文字形（与简中互不串味）。
    const QFont jaFont = UiFont::font(12, QFont::Normal, QStringLiteral("ja_JP"));
    if (hasFamily(QStringLiteral("Yu Gothic UI"))) {
        const QString fam = glyphFamily(jaFont, QStringLiteral("具"));
        std::printf("ja_JP glyph 具 -> %s\n", qPrintable(fam));
        CHECK(!fam.isEmpty());
        CHECK(fam.contains(QLatin1String("Yu Gothic"), Qt::CaseInsensitive));
    } else {
        std::printf("SKIP 本机没有 Yu Gothic UI，跳过日文字形断言\n");
    }

    // 英文界面不变：主字体仍是 Segoe UI。
    const QFont enFont = UiFont::font(12, QFont::Normal, QStringLiteral("en_US"));
    if (hasFamily(QStringLiteral("Segoe UI"))) {
        std::printf("en_US primary=%s\n", qPrintable(QFontInfo(enFont).family()));
        CHECK(QFontInfo(enFont).family().compare(QLatin1String("Segoe UI"), Qt::CaseInsensitive) == 0);
    }

    // 诊断（不断言）：修复前的写法 QFont("Segoe UI") 在同一台机器上把「具」交给
    // 谁出形。这就是「中文靠系统回退」的实证——回退结果随系统区域走，才有本单。
    {
        QFont legacy(QStringLiteral("Segoe UI"));
        legacy.setPixelSize(12);
        const QString fam = glyphFamily(legacy, QStringLiteral("具"));
        std::printf("legacy(Segoe UI only) glyph 具 -> %s\n", qPrintable(fam));
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "ui_font_test: %d 处失败\n", g_failures);
        return 1;
    }
    std::printf("OK ui-font.pure 全部通过\n");
    return 0;
}
