// 显示就绪帧逐位等价校验：旧路径复刻（DisplayFrame::legacyPrepare）与新路径
// （DisplayFrame::prepare）对同一输入必须逐字节一致。覆盖：内嵌非 sRGB ICC /
// 高位深(16bit) / 带透明 / 无 profile 四类，两种选项组合（ICC 开关 × tone map 开关）。
#include "DisplayFrame.h"
#include "ExtraImageLoader.h"
#include "ToneMap.h"

#include <QApplication>
#include <QBuffer>
#include <QByteArray>
#include <QColorSpace>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QImage>
#include <QImageReader>
#include <QStringList>

#include <cstdio>
#include <cstring>

static int g_failures = 0;
static int g_pairs = 0;
static int g_skipped = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

namespace {

QImage decodeAny(const QString &path)
{
    if (ExtraImageLoader::isExtraPath(path)) {
        QString err;
        LoadErrorCategory cat = LoadErrorCategory::None;
        const QImage img = ExtraImageLoader::load(path, QSize(), &err, &cat, false);
        if (!img.isNull())
            return img;
    }
    QImageReader reader(path);
    reader.setAutoTransform(true);
    return reader.read();
}

// 逐字节 + 关键属性比对；detail 回填首个不一致原因。
bool imagesEqual(const QImage &a, const QImage &b, QString &detail)
{
    if (a.isNull() || b.isNull()) {
        if (a.isNull() != b.isNull()) {
            detail = QStringLiteral("isNull 不一致: %1 vs %2").arg(a.isNull(), b.isNull());
            return false;
        }
        return true;
    }
    if (a.size() != b.size()) {
        detail = QStringLiteral("尺寸不一致: %1x%2 vs %3x%4")
                     .arg(a.width()).arg(a.height()).arg(b.width()).arg(b.height());
        return false;
    }
    if (a.format() != b.format()) {
        detail = QStringLiteral("格式不一致: %1 vs %2").arg(a.format()).arg(b.format());
        return false;
    }
    const bool aCs = a.colorSpace().isValid();
    const bool bCs = b.colorSpace().isValid();
    if (aCs != bCs) {
        detail = QStringLiteral("colorSpace 有效性不一致: %1 vs %2").arg(aCs).arg(bCs);
        return false;
    }
    const bool aSrgb = aCs && a.colorSpace() == QColorSpace::SRgb;
    const bool bSrgb = bCs && b.colorSpace() == QColorSpace::SRgb;
    if (aSrgb != bSrgb) {
        detail = QStringLiteral("sRGB 标记不一致: %1 vs %2").arg(aSrgb).arg(bSrgb);
        return false;
    }
    if (a.sizeInBytes() != b.sizeInBytes()) {
        detail = QStringLiteral("字节数不一致: %1 vs %2").arg(a.sizeInBytes()).arg(b.sizeInBytes());
        return false;
    }
    if (std::memcmp(a.constBits(), b.constBits(), a.sizeInBytes()) != 0) {
        detail = QStringLiteral("像素字节不一致（%1 字节）").arg(a.sizeInBytes());
        return false;
    }
    return true;
}

QImage makeRgb(int w, int h)
{
    QImage img(w, h, QImage::Format_RGB888);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            uchar *line = img.scanLine(y);
            const int off = x * 3;
            line[off + 0] = uchar(255 * x / w);
            line[off + 1] = uchar(120);
            line[off + 2] = uchar(255 * y / h);
        }
    return img;
}

QImage makeRgba(int w, int h)
{
    QImage img(w, h, QImage::Format_RGBA8888);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            uchar *line = img.scanLine(y);
            const int off = x * 4;
            line[off + 0] = uchar(40);
            line[off + 1] = uchar(120);
            line[off + 2] = uchar(200);
            line[off + 3] = uchar(255 * x / w);   // 半透明渐变
        }
    return img;
}

QImage makeGray16(int w, int h)
{
    QImage img(w, h, QImage::Format_Grayscale16);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            quint16 v = quint16(65535 * x / w);
            *reinterpret_cast<quint16 *>(img.scanLine(y) + x * 2) = v;
        }
    return img;
}

QColorSpace loadAdobeRgb()
{
    const QString path = QStringLiteral(R"(C:\Windows\System32\spool\drivers\color\AdobeRGB1998.icc)");
    QFile f(path);
    if (f.open(QIODevice::ReadOnly))
        return QColorSpace::fromIccProfile(f.readAll());
    return QColorSpace();
}

void wrLE16(QByteArray &b, quint16 v)
{
    b.append(char(v & 0xff));
    b.append(char((v >> 8) & 0xff));
}

void wrLE32(QByteArray &b, quint32 v)
{
    b.append(char(v & 0xff));
    b.append(char((v >> 8) & 0xff));
    b.append(char((v >> 16) & 0xff));
    b.append(char((v >> 24) & 0xff));
}

// 三段 IFD 的最小 TIFF（与 exif_parser_test 同一结构）：IFD0 → Exif IFD → Interop IFD。
// colorSpace < 0 省略 0xA001；interop 为空省略 Interop IFD。
QByteArray buildColorTiff(int colorSpace, const QByteArray &interop)
{
    const bool hasInterop = !interop.isEmpty();
    const int exifEntries = (colorSpace >= 0 ? 1 : 0) + (hasInterop ? 1 : 0);
    const int exifIfd = 26;
    const int interopIfd = exifIfd + 2 + 12 * exifEntries + 4;

    QByteArray tiff;
    tiff.append("II", 2);
    wrLE16(tiff, 42);
    wrLE32(tiff, 8);

    wrLE16(tiff, 1);
    wrLE16(tiff, 0x8769);
    wrLE16(tiff, 4);
    wrLE32(tiff, 1);
    wrLE32(tiff, quint32(exifIfd));
    wrLE32(tiff, 0);

    wrLE16(tiff, quint16(exifEntries));
    if (colorSpace >= 0) {
        wrLE16(tiff, 0xA001);
        wrLE16(tiff, 3);
        wrLE32(tiff, 1);
        wrLE16(tiff, quint16(colorSpace));
        tiff.append(char(0));
        tiff.append(char(0));
    }
    if (hasInterop) {
        wrLE16(tiff, 0xA005);
        wrLE16(tiff, 4);
        wrLE32(tiff, 1);
        wrLE32(tiff, quint32(interopIfd));
    }
    wrLE32(tiff, 0);

    if (hasInterop) {
        wrLE16(tiff, 1);
        wrLE16(tiff, 0x0001);
        wrLE16(tiff, 2);
        wrLE32(tiff, quint32(interop.size()));
        QByteArray inlineVal = interop.left(4);
        inlineVal.append(QByteArray(4 - inlineVal.size(), char(0)));
        tiff.append(inlineVal);
        wrLE32(tiff, 0);
    }
    return tiff;
}

void wrBE16(QByteArray &b, quint16 v)
{
    b.append(char((v >> 8) & 0xff));   // JPEG 段长度是大端
    b.append(char(v & 0xff));
}

// 把 APP1(Exif) 塞到已有 JPEG 的 SOI 后面（不动原有 APP2 ICC 等段）。
bool injectExif(const QString &path, int colorSpace, const QByteArray &interop)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const QByteArray jpeg = f.readAll();
    f.close();
    if (jpeg.size() < 2 || uchar(jpeg.at(0)) != 0xFF || uchar(jpeg.at(1)) != 0xD8)
        return false;
    const QByteArray tiff = buildColorTiff(colorSpace, interop);
    QByteArray app1;
    app1.append(char(0xFF));
    app1.append(char(0xE1));
    wrBE16(app1, quint16(2 + 6 + tiff.size()));
    app1.append("Exif\0\0", 6);
    app1.append(tiff);

    QFile out(path);
    if (!out.open(QIODevice::WriteOnly))
        return false;
    out.write(jpeg.left(2) + app1 + jpeg.mid(2));
    out.close();
    return true;
}

// 存一张 JPEG，再挂 EXIF 标记——模拟相机直出「只有 EXIF 标记、没有内嵌 ICC」的文件。
bool writeJpegWithExif(const QString &path, const QImage &img, int colorSpace,
                       const QByteArray &interop)
{
    if (!img.save(path, "JPEG", 92))
        return false;
    return injectExif(path, colorSpace, interop);
}

bool samePixels(const QImage &a, const QImage &b)
{
    return a.size() == b.size() && a.format() == b.format()
           && a.sizeInBytes() == b.sizeInBytes()
           && std::memcmp(a.constBits(), b.constBits(), size_t(a.sizeInBytes())) == 0;
}

} // namespace

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen"));
    QApplication app(argc, argv);

    const QString samplesDir = QStringLiteral(SOLEVIEW_FORMAT_SAMPLES_DIR);
    const QColorSpace adobe = loadAdobeRgb();

    struct Sample { QString label; QImage image; };
    QVector<Sample> samples;

    // 合成：无 profile RGB / 带透明 RGBA / 16bit 高位深
    samples.push_back({QStringLiteral("synth-rgb-untagged"), makeRgb(64, 48)});
    samples.push_back({QStringLiteral("synth-rgba-alpha"), makeRgba(64, 48)});
    samples.push_back({QStringLiteral("synth-gray16"), makeGray16(64, 48)});
    if (adobe.isValid()) {
        QImage ad = makeRgb(64, 48);
        ad.setColorSpace(adobe);
        samples.push_back({QStringLiteral("synth-adobe-icc"), ad});
    } else {
        std::fprintf(stderr, "NOTE: AdobeRGB profile 不可用，跳过非 sRGB ICC 合成样本\n");
    }

    // fixtures：JPEG/WebP/PNG/APNG/DDS/PAM/EXR/HDR/JXL/JP2
    const QStringList fixtureNames = {
        "sample.jpe", "single.webp", "single.png", "anim_png.png", "sample_bgra.dds",
        "sample.pam", "sample.exr", "sample.hdr", "sample.jxl", "sample.jp2",
    };
    for (const QString &name : fixtureNames) {
        const QImage img = decodeAny(QDir(samplesDir).absoluteFilePath(name));
        if (img.isNull()) {
            ++g_skipped;
            std::fprintf(stderr, "NOTE: 解码跳过 %s\n", qPrintable(name));
            continue;
        }
        samples.push_back({name, img});
    }

    // 大图（可选目录，由 SOLEVIEW_EQ_BIG_DIR 指定）：4000×3000 内嵌 AdobeRGB ICC、
    // 4000×3000 RGBA 透明、两张 Z049 实拍 3648×5472 / 5472×3648。覆盖整图与大 stride
    // 路径；目录或缺任一图时跳过并计入 skipped，不判失败。
    const QString bigDir = QString::fromLocal8Bit(qgetenv("SOLEVIEW_EQ_BIG_DIR"));
    if (!bigDir.isEmpty()) {
        const QStringList bigNames = {
            "perf_adobe.jpg", "perf_transparent.png",
            "perf_z049_0001.jpg", "perf_z049_0003.jpg",
        };
        for (const QString &name : bigNames) {
            const QImage img = decodeAny(QDir(bigDir).absoluteFilePath(name));
            if (img.isNull()) {
                ++g_skipped;
                std::fprintf(stderr, "NOTE: 大图解码跳过 %s\n", qPrintable(name));
                continue;
            }
            samples.push_back({QStringLiteral("big-") + name, img});
        }
    }

    const DisplayFrame::PrepareOptions opts[2] = {
        {true, false},   // ICC 开 / tone map 关（默认 SDR）
        {false, true},   // ICC 关 / tone map 开（高位深路径）
    };

    int propFail = 0;
    for (const Sample &s : samples) {
        for (const DisplayFrame::PrepareOptions &opt : opts) {
            const QImage legacy = DisplayFrame::legacyPrepare(s.image, opt);
            const QImage fresh = DisplayFrame::prepare(s.image, opt);
            ++g_pairs;
            QString detail;
            if (!imagesEqual(legacy, fresh, detail)) {
                ++g_failures;
                std::fprintf(stderr, "MISMATCH [%s] icc=%d tonemap=%d: %s\n",
                             qPrintable(s.label), opt.imageIcc, opt.hdrTonemap, qPrintable(detail));
            } else {
                std::printf("OK [%s] icc=%d tonemap=%d  size=%dx%d fmt=%d bytes=%lld\n",
                             qPrintable(s.label), opt.imageIcc, opt.hdrTonemap,
                             fresh.width(), fresh.height(), fresh.format(),
                             static_cast<long long>(fresh.sizeInBytes()));
            }
        }
    }

    // 真 HDR 素材目录（可选，SOLEVIEW_EQ_HDR_DIR）：文件经现有 loader 解码——解码层
    // linearToSrgbByte 已在解码时把浮点折成 8bit，这里只作为超大全景样本纳入逐位等价，
    // 不等同于「真浮点输入进 tone map」（真浮点 bench 见 tests/bench/display_bench.cpp
    // 浮点直通路径）。逐份解码、比对完即释放，不在样本向量常驻；目录或缺图计入 skipped。
    const QString hdrDir = QString::fromLocal8Bit(qgetenv("SOLEVIEW_EQ_HDR_DIR"));
    int hdrSamples = 0;
    if (!hdrDir.isEmpty()) {
        const QDir hd(hdrDir);
        const QStringList hdrFiles = hd.entryList(
            {QStringLiteral("*.exr"), QStringLiteral("*.hdr")}, QDir::Files, QDir::Name);
        for (const QString &name : hdrFiles) {
            const QImage img = decodeAny(hd.absoluteFilePath(name));
            if (img.isNull()) {
                ++g_skipped;
                std::fprintf(stderr, "NOTE: HDR 样本解码跳过 %s\n", qPrintable(name));
                continue;
            }
            ++hdrSamples;
            for (const DisplayFrame::PrepareOptions &opt : opts) {
                const QImage legacy = DisplayFrame::legacyPrepare(img, opt);
                const QImage fresh = DisplayFrame::prepare(img, opt);
                ++g_pairs;
                QString detail;
                if (!imagesEqual(legacy, fresh, detail)) {
                    ++g_failures;
                    std::fprintf(stderr, "MISMATCH [hdr-%s] icc=%d tonemap=%d: %s\n",
                                 qPrintable(name), opt.imageIcc, opt.hdrTonemap, qPrintable(detail));
                } else {
                    std::printf("OK [hdr-%s] icc=%d tonemap=%d  size=%dx%d fmt=%d bytes=%lld\n",
                                qPrintable(name), opt.imageIcc, opt.hdrTonemap,
                                fresh.width(), fresh.height(), fresh.format(),
                                static_cast<long long>(fresh.sizeInBytes()));
                }
            }
        }
    }

    // —— #51：EXIF tagged 色彩空间（无内嵌 ICC 的 AdobeRGB JPEG）——
    // 口径：只有「解码器没给 ICC + 文件声明 AdobeRGB」才补标注；带 ICC 的图零变化；
    // ICC 开关关闭时一律不动像素。
    {
        const QString tagDir = QDir::currentPath() + QStringLiteral("/df-tagged");
        QDir().mkpath(tagDir);
        const QImage src = makeRgb(32, 24);
        const DisplayFrame::PrepareOptions sdrOn{true, false};

        const QString adobeJpg = tagDir + QStringLiteral("/adobe_tagged.jpg");
        CHECK(writeJpegWithExif(adobeJpg, src, 0xFFFF, QByteArray("R03\0", 4)));
        const QImage raw = decodeAny(adobeJpg);
        CHECK(!raw.isNull());
        if (!raw.isNull()) {
            // 前提：Qt 解 JPEG 不会凭空给出 ICC（正是本单场景）
            CHECK(!raw.colorSpace().isValid());
            const QImage viaPath = DisplayFrame::prepare(adobeJpg, raw, sdrOn);
            const QImage baseline = DisplayFrame::prepare(raw, sdrOn);
            // 新路径确实做了 AdobeRGB→sRGB；旧签名（无路径）保持直通。
            CHECK(!samePixels(viaPath, raw));
            CHECK(samePixels(baseline, raw));
            // 关掉 ICC 开关：不做任何颜色推断
            CHECK(samePixels(DisplayFrame::prepare(adobeJpg, raw, {false, false}), raw));
            std::printf("OK [exif-tagged-adobe] 像素已按 AdobeRGB→sRGB 归一（%lld 字节）\n",
                        static_cast<long long>(viaPath.sizeInBytes()));
        }

        // sRGB tagged（0xA001=1）：标注 sRGB 后仍直通，像素零变化。
        const QString srgbJpg = tagDir + QStringLiteral("/srgb_tagged.jpg");
        CHECK(writeJpegWithExif(srgbJpg, src, 1, QByteArray()));
        const QImage rawSrgb = decodeAny(srgbJpg);
        if (!rawSrgb.isNull()) {
            CHECK(samePixels(DisplayFrame::prepare(srgbJpg, rawSrgb, sdrOn), rawSrgb));
        }

        // 带内嵌 ICC（AdobeRGB）+ 同时有 EXIF R03：不能叠加转换，与旧路径逐像素一致。
        const QString iccJpg = tagDir + QStringLiteral("/icc_adobe_with_exif.jpg");
        QImage iccSrc = src;
        iccSrc.setColorSpace(QColorSpace(QColorSpace::AdobeRgb));
        CHECK(iccSrc.save(iccJpg, "JPEG", 92));
        CHECK(injectExif(iccJpg, 0xFFFF, QByteArray("R03\0", 4)));
        const QImage rawIcc = decodeAny(iccJpg);
        if (!rawIcc.isNull() && rawIcc.colorSpace().isValid()) {
            CHECK(samePixels(DisplayFrame::prepare(iccJpg, rawIcc, sdrOn),
                             DisplayFrame::prepare(rawIcc, sdrOn)));
        } else {
            std::fprintf(stderr, "NOTE: 内嵌 ICC 样本解码后无 colorSpace，跳过 ICC 优先校验\n");
        }

        QDir(tagDir).removeRecursively();
    }

    std::printf("\n== 等价结论：比对 %d 组（%d 张内置样本 + %d 张 HDR 样本 × 2 选项），跳过 %d，不一致 %d ==\n",
                g_pairs, samples.size(), hdrSamples, g_skipped, g_failures);
    if (g_failures != 0)
        return 1;
    return 0;
}

