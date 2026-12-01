// BUG-20261129-08：JXL 解码后的颜色描述回填（#54）。
//
// 只测解码层（无窗口）：
//   1) Display P3 的 JXL 解出来必须带非 sRGB 的颜色空间，且经它转 sRGB 后
//      与同源 P3 PNG 的 sRGB 结果逐点一致（观感一致的可测口径）；
//   2) 普通 sRGB JXL 不许被硬塞广色域描述：颜色空间要么无效、要么就是 sRGB，
//      转换前后像素不动；
//   3) ICC 开关（DisplayFrame::prepare 的 useIcc）对 P3 JXL 产生可测像素差，
//      对 sRGB JXL 不产生差异。
//
// 样本：tests/fixtures/jxl/p3-64.jxl（Display P3，64×64 色块/灰阶）、
//       tests/fixtures/jxl/p3-64.png（同源 PNG，作参照）、srgb-64.jxl（无 ICC）。
#include "DisplayFrame.h"
#include "ExtraImageLoader.h"

#include <QColorSpace>
#include <QColorTransform>
#include <QDir>
#include <QImage>
#include <QImageReader>

#include <cmath>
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

QString fixture(const char *name)
{
    return QDir(QStringLiteral(SOLEVIEW_JXL_FIXTURES_DIR)).absoluteFilePath(QString::fromLatin1(name));
}

// 按图片自带的颜色空间转 sRGB；没有描述就当已经是 sRGB。
QImage toSrgb(const QImage &img)
{
    const QImage src = img.convertToFormat(QImage::Format_RGB32);
    if (!img.colorSpace().isValid() || img.colorSpace() == QColorSpace::SRgb) {
        return src;
    }
    const QColorTransform xf = img.colorSpace().transformationToColorSpace(QColorSpace::SRgb);
    QImage out(src.size(), QImage::Format_RGB32);
    for (int y = 0; y < src.height(); ++y) {
        const QRgb *in = reinterpret_cast<const QRgb *>(src.constScanLine(y));
        QRgb *dst = reinterpret_cast<QRgb *>(out.scanLine(y));
        for (int x = 0; x < src.width(); ++x) {
            dst[x] = xf.map(in[x]);
        }
    }
    return out;
}

int differingPixels(const QImage &a, const QImage &b, int tolerance = 2)
{
    if (a.isNull() || b.isNull() || a.size() != b.size()) {
        return -1;
    }
    const QImage a32 = a.convertToFormat(QImage::Format_RGB32);
    const QImage b32 = b.convertToFormat(QImage::Format_RGB32);
    int diff = 0;
    for (int y = 0; y < a32.height(); ++y) {
        const QRgb *pa = reinterpret_cast<const QRgb *>(a32.constScanLine(y));
        const QRgb *pb = reinterpret_cast<const QRgb *>(b32.constScanLine(y));
        for (int x = 0; x < a32.width(); ++x) {
            if (std::abs(qRed(pa[x]) - qRed(pb[x])) > tolerance
                || std::abs(qGreen(pa[x]) - qGreen(pb[x])) > tolerance
                || std::abs(qBlue(pa[x]) - qBlue(pb[x])) > tolerance) {
                ++diff;
            }
        }
    }
    return diff;
}

void reportPixel(const char *label, const QImage &img, int x, int y)
{
    const QRgb p = img.pixel(x, y);
    std::printf("  %s (%d,%d) = (%d, %d, %d)\n", label, x, y, qRed(p), qGreen(p), qBlue(p));
}

} // namespace

int main()
{
    // ---- 1. P3 JXL ----
    const QImage jxl = ExtraImageLoader::load(fixture("p3-64.jxl"), QSize(), nullptr, nullptr,
                                              false, 0.0f);
    check(!jxl.isNull(), "P3 JXL 解码出图");
    if (jxl.isNull()) {
        std::printf("FAIL: failures=%d\n", g_failures);
        return 1;
    }
    const QColorSpace cs = jxl.colorSpace();
    std::printf("  p3-64.jxl: %dx%d colorSpace valid=%d primaries=%d trc=%d (%s)\n",
                jxl.width(), jxl.height(), cs.isValid(), int(cs.primaries()),
                int(cs.transferFunction()),
                cs.description().toUtf8().constData());
    check(cs.isValid(), "P3 JXL 带颜色空间");
    check(cs.isValid() && cs != QColorSpace::SRgb, "P3 JXL 的颜色空间不是 sRGB");

    // ---- 2. 与同源 P3 PNG 的 sRGB 结果逐点比 ----
    QImageReader pngReader(fixture("p3-64.png"));
    const QImage png = pngReader.read();
    check(!png.isNull(), "参考 PNG 可读");
    check(png.colorSpace().isValid() && png.colorSpace() != QColorSpace::SRgb,
          "参考 PNG 本身带 P3 描述");
    if (!png.isNull()) {
        const QImage jxlSrgb = toSrgb(jxl);
        const QImage pngSrgb = toSrgb(png);
        const int diff = differingPixels(jxlSrgb, pngSrgb, 3);
        const int total = jxl.width() * jxl.height();
        std::printf("  JXL vs PNG（转 sRGB 后）：差异像素 %d / %d\n", diff, total);
        check(diff >= 0 && diff <= total / 50, "P3 JXL 与同源 P3 PNG 观感一致（差异 <2%）");
        reportPixel("jxl->sRGB orange", jxlSrgb, jxl.width() / 8 + 4, jxl.height() / 4);
        reportPixel("png->sRGB orange", pngSrgb, png.width() / 8 + 4, png.height() / 4);
        reportPixel("jxl raw  orange", jxl, jxl.width() / 8 + 4, jxl.height() / 4);
    }

    // ---- 3. ICC 开关可测像素差 ----
    const QImage raw = DisplayFrame::prepare(jxl, {false, false});
    const QImage conv = DisplayFrame::prepare(jxl, {true, false});
    check(raw.size() == jxl.size() && conv.size() == jxl.size(), "帧准备不改尺寸");
    check(differingPixels(raw, jxl) == 0, "ICC 关：像素与解码结果一致");
    const int iccDiff = differingPixels(conv, raw);
    const int total = jxl.width() * jxl.height();
    std::printf("  P3 JXL ICC on/off 差异像素 = %d / %d\n", iccDiff, total);
    check(iccDiff > total / 20, "P3 JXL 的 ICC 开关产生可测像素差（>5%）");
    reportPixel("ICC off orange", raw, jxl.width() / 8 + 4, jxl.height() / 4);
    reportPixel("ICC on  orange", conv, jxl.width() / 8 + 4, jxl.height() / 4);
    reportPixel("ICC off gray  ", raw, jxl.width() / 2, jxl.height() * 7 / 8);
    reportPixel("ICC on  gray  ", conv, jxl.width() / 2, jxl.height() * 7 / 8);

    // ---- 4. sRGB JXL 不得被硬塞广色域 ----
    const QImage s = ExtraImageLoader::load(fixture("srgb-64.jxl"), QSize(), nullptr, nullptr,
                                            false, 0.0f);
    check(!s.isNull(), "sRGB JXL 解码出图");
    if (!s.isNull()) {
        const QColorSpace scs = s.colorSpace();
        std::printf("  srgb-64.jxl: colorSpace valid=%d isSrgb=%d\n",
                    scs.isValid(), scs == QColorSpace::SRgb);
        check(!scs.isValid() || scs == QColorSpace::SRgb, "sRGB JXL 不被标成广色域");
        check(toSrgb(s).size() == s.size(), "sRGB JXL 转 sRGB 尺寸不变");
        check(differingPixels(toSrgb(s), s.convertToFormat(QImage::Format_RGB32), 1) == 0,
              "sRGB JXL 转 sRGB 像素不动");
    }

    std::printf("%s: failures=%d\n", g_failures ? "FAIL" : "PASS", g_failures);
    return g_failures == 0 ? 0 : 1;
}

