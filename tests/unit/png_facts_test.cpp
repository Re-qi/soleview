// #25 K2a：PNG 头部事实与瓦片资格判定纯测试。
// 用 QImage 现造 8bit RGB / RGBA PNG 与一个非 PNG 文件，验证 probeFacts 只读头
// 不误判、tileEligible 的边界（APNG/交错/16bit/调色板/ICC/tRNS 的判定在
// probeFacts 层已无法现造，靠字段构造断言）。

#include "RegionProvider.h"

#include <QColorSpace>
#include <QGuiApplication>
#include <QImage>
#include <QTemporaryDir>

#include <cstdio>

static int g_failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);

    QTemporaryDir tmp;
    CHECK(tmp.isValid());

    // 1. 8bit RGB PNG：尺寸/位深/颜色类型正确，且资格通过。
    {
        QImage img(120, 80, QImage::Format_RGB888);
        img.fill(QColor(10, 20, 30));
        const QString p = tmp.path() + QStringLiteral("/rgb.png");
        CHECK(img.save(p));

        const auto f = RegionProvider::probeFacts(p);
        CHECK(f.valid);
        CHECK(f.w == 120);
        CHECK(f.h == 80);
        CHECK(f.bitDepth == 8);
        CHECK(f.colorType == 2);
        CHECK(!f.isApng);
        CHECK(!f.interlaced);
        CHECK(RegionProvider::tileEligible(f));
    }

    // 2. 8bit RGBA PNG：头部允许进入瓦片；真实 alpha 由首遍解码检测后回落 #73。
    {
        QImage img(64, 48, QImage::Format_ARGB32);
        img.fill(QColor(200, 100, 50, 128));
        const QString p = tmp.path() + QStringLiteral("/rgba.png");
        CHECK(img.save(p));

        const auto f = RegionProvider::probeFacts(p);
        CHECK(f.valid);
        CHECK(f.colorType == 6);
        CHECK(RegionProvider::tileEligible(f));
    }

    // 2b. 透明 RGBA 的全览必须保留 alpha（#73 首屏同链路），不透明对照不报 alpha。
    {
        QImage img(64, 48, QImage::Format_ARGB32);
        img.fill(QColor(200, 100, 50, 0));
        const QString p = tmp.path() + QStringLiteral("/transparent.png");
        CHECK(img.save(p));
        bool hasAlpha = false;
        const QImage ov = RegionProvider::readOverview(p, QSize(64, 48), nullptr, nullptr,
                                                       &hasAlpha);
        CHECK(hasAlpha);
        CHECK(!ov.isNull());
        CHECK(ov.pixelColor(0, 0).alpha() == 0);   // 透明区不得被压成不透明

        QImage opaque(64, 48, QImage::Format_ARGB32);
        opaque.fill(QColor(200, 100, 50, 255));
        const QString po = tmp.path() + QStringLiteral("/opaque-rgba.png");
        CHECK(opaque.save(po));
        bool opaqueAlpha = true;
        CHECK(!RegionProvider::readOverview(po, QSize(64, 48), nullptr, nullptr,
                                            &opaqueAlpha).isNull());
        CHECK(!opaqueAlpha);
    }

    // 3. 非 PNG：facts 无效，资格为假。
    {
        const QString p = tmp.path() + QStringLiteral("/junk.bin");
        QFile f(p);
        CHECK(f.open(QIODevice::WriteOnly));
        f.write(QByteArray(64, 'x'));
        f.close();
        const auto facts = RegionProvider::probeFacts(p);
        CHECK(!facts.valid);
        CHECK(!RegionProvider::tileEligible(facts));
    }

    // 4. 字段级边界：直接构造 facts 断言资格规则（避免为造样本引入编码器依赖）。
    {
        RegionProvider::PngFacts f;
        f.valid = true;
        f.w = 100;
        f.h = 100;
        f.bitDepth = 8;
        f.colorType = 2;
        CHECK(RegionProvider::tileEligible(f));

        f.hasIcc = true;
        CHECK(!RegionProvider::tileEligible(f, true));    // sdrOnly 排除 ICC
        CHECK(RegionProvider::tileEligible(f, false));    // 非 sdrOnly 可放行

        f.hasIcc = false;
        f.isApng = true;
        CHECK(!RegionProvider::tileEligible(f));
        f.isApng = false;

        f.interlaced = true;
        CHECK(!RegionProvider::tileEligible(f));
        f.interlaced = false;

        f.bitDepth = 16;
        CHECK(!RegionProvider::tileEligible(f));
        f.bitDepth = 8;

        f.colorType = 3;   // 调色板
        CHECK(!RegionProvider::tileEligible(f));
        f.colorType = 6;   // RGBA 头部仍可进入，真实 alpha 在 build 首遍判定
        CHECK(RegionProvider::tileEligible(f));
        f.colorType = 2;

        f.hasTrns = true;
        CHECK(!RegionProvider::tileEligible(f));
        f.hasTrns = false;
        CHECK(RegionProvider::tileEligible(f));
    }

    // 5. 真 iCCP PNG（#93-b）：头部识别 hasIcc；useIcc=true 才进瓦片；
    //    readOverview(useIcc=true) 行级转 sRGB，useIcc=false 像素原样只标注空间。
    {
        QImage img(120, 80, QImage::Format_RGB888);
        img.fill(QColor(200, 30, 40));
        const QColorSpace cs(QColorSpace::AdobeRgb);
        img.setColorSpace(cs);
        const QString p = tmp.path() + QStringLiteral("/icc.png");
        CHECK(img.save(p));

        const auto f = RegionProvider::probeFacts(p);
        CHECK(f.valid);
        CHECK(f.hasIcc);
        CHECK(!RegionProvider::tileEligible(f, true));
        CHECK(RegionProvider::tileEligible(f, false));

        QImage expected = img;
        expected.convertToColorSpace(QColorSpace::SRgb);
        const QColor want = expected.pixelColor(60, 40);
        CHECK(want != QColor(200, 30, 40));   // AdobeRGB→sRGB 必须真的变色

        const QImage ov = RegionProvider::readOverview(p, QSize(120, 80), nullptr, nullptr,
                                                       nullptr, nullptr, {}, true);
        CHECK(!ov.isNull());
        const QColor got = ov.pixelColor(60, 40);
        CHECK(qAbs(got.red() - want.red()) <= 2);
        CHECK(qAbs(got.green() - want.green()) <= 2);
        CHECK(qAbs(got.blue() - want.blue()) <= 2);

        const QImage raw = RegionProvider::readOverview(p, QSize(120, 80));
        CHECK(!raw.isNull());
        CHECK(raw.pixelColor(60, 40) == QColor(200, 30, 40));
        CHECK(raw.colorSpace().isValid());   // 交给显示层按开关转换
    }

    if (g_failures == 0) {
        std::printf("pngfacts.pure: PASS\n");
        return 0;
    }
    std::printf("pngfacts.pure: FAIL (%d)\n", g_failures);
    return 1;
}
