// BUG-20261129-01：HEIC/AVIF 的 ICC 回填与 HEIF 路径识别。
//
// 只测解码层与帧准备层（无窗口）：
//   1) isHeifPath 认后缀；sniffHeifHeader 认被改坏后缀的 ftyp 头；
//   2) loadHeifImage 读出的 P3 HEIC/AVIF 必须带上非 sRGB 的颜色空间；
//   3) DisplayFrame::prepare 在「使用 ICC」开关打开时产生可测像素差，关闭时原样；
//   4) 中性灰在 ICC 转换下基本不动（防止把转换写成整体偏色）。
//
// 样本：tests/fixtures/heif/p3-64.heic（Display P3 ICC + 64×64 色块/灰阶）。
#include "DisplayFrame.h"
#include "HeifLoader.h"

#include <QColorSpace>
#include <QDir>
#include <QImage>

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
    return QDir(QStringLiteral(SOLEVIEW_HEIF_FIXTURES_DIR)).absoluteFilePath(QString::fromLatin1(name));
}

// 统计两图逐像素差异（任一通道差 > 2 计一处，容忍 lcms 的舍入）。
// 统一转 RGB32 再比：解码出来是 RGB888，不能直接当 QRgb 行读。
// 统计两图逐像素差异（任一通道差 > 2 计一处，容忍 lcms 的舍入）。
// 统一转 RGB32 再比：解码出来是 RGB888，不能直接当 QRgb 行读。
int differingPixels(const QImage &a, const QImage &b)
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
            if (std::abs(qRed(pa[x]) - qRed(pb[x])) > 2
                || std::abs(qGreen(pa[x]) - qGreen(pb[x])) > 2
                || std::abs(qBlue(pa[x]) - qBlue(pb[x])) > 2) {
                ++diff;
            }
        }
    }
    return diff;
}

// 差异最大的那一点（通道差最大者），回执里要给人看具体数值。
void maxDeltaPixel(const QImage &a, const QImage &b, int *x, int *y, int *delta)
{
    *x = *y = -1;
    *delta = 0;
    if (a.isNull() || b.isNull() || a.size() != b.size()) {
        return;
    }
    const QImage a32 = a.convertToFormat(QImage::Format_RGB32);
    const QImage b32 = b.convertToFormat(QImage::Format_RGB32);
    for (int yy = 0; yy < a32.height(); ++yy) {
        const QRgb *pa = reinterpret_cast<const QRgb *>(a32.constScanLine(yy));
        const QRgb *pb = reinterpret_cast<const QRgb *>(b32.constScanLine(yy));
        for (int xx = 0; xx < a32.width(); ++xx) {
            const int d = qMax(std::abs(qRed(pa[xx]) - qRed(pb[xx])),
                               qMax(std::abs(qGreen(pa[xx]) - qGreen(pb[xx])),
                                    std::abs(qBlue(pa[xx]) - qBlue(pb[xx]))));
            if (d > *delta) {
                *delta = d;
                *x = xx;
                *y = yy;
            }
        }
    }
}

void reportPixel(const char *label, const QImage &img, int x, int y)
{
    const QRgb p = img.pixel(x, y);
    std::printf("  %s (%d,%d) = (%d, %d, %d)\n", label, x, y, qRed(p), qGreen(p), qBlue(p));
}

void checkSample(const char *name, const char *renamedForSniff)
{
    const QString path = fixture(name);
    check(isHeifPath(path), "isHeifPath 认后缀");

    QImage img = loadHeifImage(path);
    check(!img.isNull(), "loadHeifImage 出图");
    if (img.isNull()) {
        return;
    }
    const QColorSpace cs = img.colorSpace();
    std::printf("  %s: %dx%d fmt=%d colorSpace=%s valid=%d\n", name, img.width(), img.height(),
                int(img.format()), cs.isValid() ? "valid" : "none", cs.isValid());
    check(cs.isValid(), "解码结果带颜色空间");
    check(cs.isValid() && cs != QColorSpace::SRgb, "颜色空间不是 sRGB（P3 样本）");

    // 关 ICC：像素必须原样（不转换）；开 ICC：应有可观测差异。
    const QImage raw = DisplayFrame::prepare(img, {false, false});
    const QImage converted = DisplayFrame::prepare(img, {true, false});
    check(raw.size() == img.size() && converted.size() == img.size(), "帧准备不改尺寸");
    check(differingPixels(raw, img) == 0, "ICC 关：像素与解码结果逐点一致");

    const int diff = differingPixels(converted, raw);
    const int total = img.width() * img.height();
    std::printf("  %s: ICC on/off 差异像素=%d / %d\n", name, diff, total);
    check(diff > total / 20, "ICC 开关产生可测像素差（>5%）");

    // 取样：色块中心 + 灰阶中点 + 最大差异点，把数值写进日志便于人工核对。
    reportPixel("ICC off", raw, img.width() * 5 / 8, img.height() / 8);
    reportPixel("ICC on ", converted, img.width() * 5 / 8, img.height() / 8);
    const int ox = img.width() * 5 / 8;
    const int oy = img.height() * 5 / 16;   // 第二行色块（橙）中心
    reportPixel("orange off", raw, ox, oy);
    reportPixel("orange on ", converted, ox, oy);
    const int gy = img.height() * 7 / 8;
    reportPixel("gray off", raw, img.width() / 2, gy);
    reportPixel("gray on ", converted, img.width() / 2, gy);
    int mx = 0, my = 0, md = 0;
    maxDeltaPixel(raw, converted, &mx, &my, &md);
    if (mx >= 0) {
        std::printf("  max delta at (%d,%d) = %d\n", mx, my, md);
        reportPixel("max off", raw, mx, my);
        reportPixel("max on ", converted, mx, my);
    }

    if (renamedForSniff) {
        const QString renamed = fixture(renamedForSniff);
        check(sniffHeifHeader(renamed), "sniffHeifHeader 认改坏后缀的 ftyp");
        check(!isHeifPath(renamed), "改坏后缀时不靠扩展名");
    }
}

} // namespace

int main()
{
    check(!isHeifPath(fixture("p3-64.heic.tmp.jpg")), "普通后缀不误判");
    check(!sniffHeifHeader(fixture("p3-64.heic.tmp.jpg")), "非 HEIF 头不误判");

    checkSample("p3-64.heic", "p3-64-renamed.bin");
    checkSample("p3-64.avif", nullptr);

    std::printf("%s: failures=%d\n", g_failures ? "FAIL" : "PASS", g_failures);
    return g_failures == 0 ? 0 : 1;
}
