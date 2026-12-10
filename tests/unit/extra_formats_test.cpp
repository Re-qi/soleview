// T1 / T2 / T3 全格式解码、动图帧导航、RAW 注册表与坏文件安全单测。
#include "DirectoryLoader.h"
#include "ExtraImageLoader.h"
#include "FrameNavigator.h"
#include "RawImageLoader.h"
#include "RawJpgGroup.h"
#include "RotateLossless.h"
#include "SvgLoader.h"

#include <QApplication>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QStringList>
#include <QTemporaryDir>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objidl.h>
#include <wincodec.h>
#include <gdiplus.h>
#endif

#include <cstdio>
#include <cstring>

static int g_failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

// 把合成字节写成临时文件再走 ExtraImageLoader::load（派发按扩展名）。
static QImage decodeFormat(QTemporaryDir &dir, const QString &name, const QByteArray &bytes,
                           LoadErrorCategory *cat = nullptr, QString *err = nullptr)
{
    const QString path = dir.filePath(name);
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        ++g_failures;
        return QImage();
    }
    if (f.write(bytes) != bytes.size()) {
        ++g_failures;
        return QImage();
    }
    f.close();
    return ExtraImageLoader::load(path, QSize(), err, cat);
}

static bool sameColor(const QImage &img, int x, int y, int r, int g, int b, int alpha = 255)
{
    return img.pixelColor(x, y) == QColor(r, g, b, alpha);
}

#ifdef Q_OS_WIN
static bool createTestJxr(const QString &outPath)
{
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool needUninit = (hr == S_OK || hr == S_FALSE);

    IWICImagingFactory *factory = nullptr;
    hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                          IID_PPV_ARGS(&factory));
    if (FAILED(hr) || !factory) {
        if (needUninit) CoUninitialize();
        return false;
    }

    IWICStream *stream = nullptr;
    IWICBitmapEncoder *encoder = nullptr;
    IWICBitmapFrameEncode *frame = nullptr;
    bool ok = false;

    const std::wstring wpath = outPath.toStdWString();
    if (SUCCEEDED(factory->CreateStream(&stream)) && stream
        && SUCCEEDED(stream->InitializeFromFilename(wpath.c_str(), GENERIC_WRITE))
        && SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatWmp, nullptr, &encoder)) && encoder
        && SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache))
        && SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) && frame) {
        const UINT w = 32, h = 24;
        frame->Initialize(nullptr);
        frame->SetSize(w, h);
        WICPixelFormatGUID pf = GUID_WICPixelFormat24bppBGR;
        frame->SetPixelFormat(&pf);
        QByteArray pixels(int(w * h * 3), '\0');
        for (UINT y = 0; y < h; ++y) {
            for (UINT x = 0; x < w; ++x) {
                const int off = int((y * w + x) * 3);
                pixels[off + 0] = char(200);
                pixels[off + 1] = char(120);
                pixels[off + 2] = char(40);
            }
        }
        if (SUCCEEDED(frame->WritePixels(h, w * 3, UINT(pixels.size()),
                                         reinterpret_cast<BYTE *>(pixels.data())))
            && SUCCEEDED(frame->Commit())
            && SUCCEEDED(encoder->Commit())) {
            ok = true;
        }
    }

    if (frame) frame->Release();
    if (encoder) encoder->Release();
    if (stream) stream->Release();
    factory->Release();
    if (needUninit) CoUninitialize();
    return ok;
}

static bool createTestEmf(const QString &outPath)
{
    ULONG_PTR token = 0;
    Gdiplus::GdiplusStartupInput input;
    if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) {
        return false;
    }
    bool ok = false;
    {
        HDC hdc = GetDC(nullptr);
        const std::wstring wpath = outPath.toStdWString();
        Gdiplus::RectF bounds(0.0f, 0.0f, 120.0f, 90.0f);
        Gdiplus::Metafile meta(wpath.c_str(), hdc, bounds, Gdiplus::MetafileFrameUnitPixel,
                               Gdiplus::EmfTypeEmfPlusDual);
        if (meta.GetLastStatus() == Gdiplus::Ok) {
            Gdiplus::Graphics g(&meta);
            Gdiplus::SolidBrush blue(Gdiplus::Color(255, 30, 110, 220));
            Gdiplus::SolidBrush gold(Gdiplus::Color(255, 240, 190, 40));
            g.FillRectangle(&blue, 4, 4, 112, 82);
            g.FillEllipse(&gold, 30, 20, 60, 50);
            ok = (g.GetLastStatus() == Gdiplus::Ok);
        }
        ReleaseDC(nullptr, hdc);
    }
    return ok && QFileInfo::exists(outPath);
}
#endif

static bool hasNonZeroPixel(const QImage &img)
{
    if (img.isNull() || img.width() <= 0 || img.height() <= 0) return false;
    const QImage rgba = img.convertToFormat(QImage::Format_RGBA8888);
    const uchar *bits = rgba.constBits();
    const qsizetype total = rgba.sizeInBytes();
    for (qsizetype i = 0; i < total; i += 17) {
        if (bits[i] != 0) return true;
    }
    return false;
}

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen"));
    QApplication app(argc, argv);

    const QString samplesDir = QStringLiteral(SOLEVIEW_FORMAT_SAMPLES_DIR);
    CHECK(QDir(samplesDir).exists());

    // 1. T1: RAW 39 种扩展名统一事实来源 & 白名单一致性
    {
        const QStringList &raws = rawFileExtensions();
        CHECK(raws.size() == 39);
        for (const char *ext : { "dng", "nef", "cr2", "cr3", "crw", "arw", "nrw",
                                 "3fr", "fff", "iiq", "rwl", "x3f", "ari" }) {
            CHECK(raws.contains(QLatin1String(ext)));
            CHECK(isRawFilePath(QStringLiteral("test.") + QLatin1String(ext)));
            CHECK(RawJpgGroup::isRawSideExt(QLatin1String(ext)));
        }
        CHECK(RawJpgGroup::isRawSideExt(QStringLiteral("psb")));
        CHECK(RawJpgGroup::isJpgSideExt(QStringLiteral("jpe")));

        const QStringList allExts = DirectoryLoader::imageExtensions();
        for (const char *ext : { "*.psb", "*.svgz", "*.cr3", "*.jpe", "*.dib", "*.pnm",
                                 "*.qoi", "*.hdr", "*.dds", "*.jxr", "*.wmf", "*.emf",
                                 "*.ani", "*.pcx", "*.sgi", "*.pam", "*.pfm", "*.ras",
                                 "*.ff", "*.xwd", "*.dpx", "*.apng", "*.jp2", "*.j2k",
                                 "*.jxl", "*.exr", "*.kra", "*.ora", "*.avifs", "*.heics" }) {
            CHECK(allExts.contains(QLatin1String(ext)));
        }
    }

    // 2. T1: SVGZ（含中文路径）与截断拦截
    {
        QString err;
        LoadErrorCategory cat = LoadErrorCategory::None;
        const QImage s1 = SvgLoader::render(samplesDir + QStringLiteral("/sample.svgz"),
                                            QSize(256, 256), true, &err, &cat);
        CHECK(!s1.isNull());
        CHECK(s1.width() > 0 && s1.height() > 0);
        CHECK(hasNonZeroPixel(s1));

        const QImage sZh = SvgLoader::render(samplesDir + QStringLiteral("/中文目录/测试矢量.svgz"),
                                             QSize(256, 256), true, &err, &cat);
        CHECK(!sZh.isNull());

        const QImage bad = SvgLoader::render(samplesDir + QStringLiteral("/bad_trunc.svgz"),
                                             QSize(256, 256), true, &err, &cat);
        CHECK(bad.isNull());
        CHECK(cat == LoadErrorCategory::Corrupt);
    }

    // 3. T1: QImageReader 别名（jpe / dib / pnm）
    {
        for (const char *name : { "sample.jpe", "sample.dib", "sample.pnm" }) {
            QImageReader r(samplesDir + QLatin1Char('/') + QLatin1String(name));
            const QImage img = r.read();
            CHECK(!img.isNull());
            CHECK(img.width() == 64 && img.height() == 48);
        }
    }

    // 4. T2 + T3: ExtraImageLoader 全部静态格式
    {
        struct Case { const char *file; int w; int h; };
        const Case cases[] = {
            { "sample.qoi",      64, 48 },
            { "sample.hdr",      64, 48 },
            { "sample_bgra.dds", 16, 16 },
            { "sample_bc1.dds",  16, 16 },
            { "sample_bc3.dds",  16, 16 },
            { "sample.ani",      32, 32 },
            { "sample.pcx",      64, 48 },
            { "sample.sgi",      64, 48 },
            { "sample.pam",      64, 48 },
            { "sample.pfm",      64, 48 },
            { "sample.ras",      64, 48 },
            { "sample.ff",       32, 24 },
            { "sample.xwd",      64, 48 },
            { "sample.dpx",      64, 48 },
            { "anim.apng",       64, 48 },
            { "sample.jp2",      64, 48 },
            { "sample.j2k",      64, 48 },
            { "sample.jxl",      64, 48 },
            { "sample.exr",      64, 48 },
            { "sample.kra",      64, 48 },
            { "sample.ora",      64, 48 },
        };
        for (const Case &c : cases) {
            const QString p = samplesDir + QLatin1Char('/') + QLatin1String(c.file);
            QString err;
            LoadErrorCategory cat = LoadErrorCategory::None;
            const QImage img = ExtraImageLoader::load(p, QSize(), &err, &cat);
            if (img.isNull()) {
                std::fprintf(stderr, "Failed to load %s: %s\n", c.file, err.toUtf8().constData());
            }
            CHECK(!img.isNull());
            CHECK(img.width() == c.w && img.height() == c.h);
            CHECK(hasNonZeroPixel(img));
        }
    }

#ifdef Q_OS_WIN
    // 5. T2: Windows WIC (.jxr) 与 GDI+ (.emf) 原生生成并解码。
    //    生成物写系统临时目录，测试结束自动清理——不触碰受跟踪的 fixtures，
    //    避免 GDI+ EMF 头随显示器 DPI/缩放漂移导致 `git status` 变脏。
    {
        QTemporaryDir tmp;
        CHECK(tmp.isValid());

        const QString jxrPath = tmp.filePath(QStringLiteral("sample_gen.jxr"));
        CHECK(createTestJxr(jxrPath));
        const QImage jxr = ExtraImageLoader::load(jxrPath);
        CHECK(!jxr.isNull());
        CHECK(jxr.width() == 32 && jxr.height() == 24);
        CHECK(hasNonZeroPixel(jxr));

        const QString emfPath = tmp.filePath(QStringLiteral("sample_gen.emf"));
        CHECK(createTestEmf(emfPath));
        const QImage emf = ExtraImageLoader::load(emfPath, QSize(240, 180));
        CHECK(!emf.isNull());
        CHECK(emf.width() > 0 && emf.height() > 0);
        CHECK(hasNonZeroPixel(emf));
    }
#endif

    // 6. T2 + T3: FrameNavigator 多帧动图导航 + 单帧负例
    {
        for (const char *animName : { "anim.webp", "anim.apng", "anim_png.png", "sample.ani", "anim.jxl" }) {
            FrameNavigator nav;
            nav.open(samplesDir + QLatin1Char('/') + QLatin1String(animName));
            CHECK(nav.hasFrames());
            CHECK(nav.animatable());
            CHECK(nav.frameCount() >= 2);
            CHECK(nav.lastDelay() > 0);
            const QImage f1 = nav.nextFrame();
            CHECK(!f1.isNull());
            CHECK(nav.frameIndex() == 1);
            const QImage f0 = nav.prevFrame();
            CHECK(!f0.isNull());
            CHECK(nav.frameIndex() == 0);
        }
        for (const char *staticName : { "single.png", "single.webp" }) {
            FrameNavigator nav;
            nav.open(samplesDir + QLatin1Char('/') + QLatin1String(staticName));
            CHECK(!nav.hasFrames());
        }
    }

    // 7. RotateLossless 无损写回的格式拦截（#6：只放行已验证可安全改方向元数据的格式）
    {
        const RotateLossless::Probe psb = RotateLossless::probe(QStringLiteral("a.psb"));
        CHECK(!psb.supported && psb.reason == QStringLiteral("PSD"));
        const RotateLossless::Probe raw = RotateLossless::probe(QStringLiteral("a.cr3"));
        CHECK(!raw.supported && raw.reason == QStringLiteral("RAW"));
        const RotateLossless::Probe animWebp =
            RotateLossless::probe(samplesDir + QStringLiteral("/anim.webp"));
        CHECK(!animWebp.supported && animWebp.reason == QStringLiteral("ANIM_WEBP"));
        const RotateLossless::Probe animApng =
            RotateLossless::probe(samplesDir + QStringLiteral("/anim.apng"));
        CHECK(!animApng.supported && animApng.reason == QStringLiteral("ANIM"));
        const RotateLossless::Probe animPng =
            RotateLossless::probe(samplesDir + QStringLiteral("/anim_png.png"));
        CHECK(!animPng.supported && animPng.reason == QStringLiteral("PNG"));
    }

    // 8. 异常/截断/假后缀/超大头安全失败
    {
        for (const char *badName : { "bad_trunc.qoi", "bad_trunc.hdr", "bad_trunc.dds",
                                     "bad_trunc.jxl", "bad_trunc.exr", "bad_trunc.jp2",
                                     "bad_fake.exr", "bad_huge.qoi", "bad_huge.ff", "bad_huge.dds" }) {
            QString err;
            LoadErrorCategory cat = LoadErrorCategory::None;
            const QImage img = ExtraImageLoader::load(samplesDir + QLatin1Char('/') + QLatin1String(badName),
                                                      QSize(), &err, &cat);
            if (!img.isNull()) {
                std::fprintf(stderr, "Expected null for %s, got %dx%d\n", badName, img.width(), img.height());
            }
            CHECK(img.isNull());
        }
    }

    // 9. Netpbm P1–P6：ASCII / 二进制 / 注释 / maxval / 边界与异常
    {
        QTemporaryDir tmp;
        CHECK(tmp.isValid());

        // P1：ASCII bitmap，1=黑 0=白，行尾注释也跳过
        {
            const QByteArray data("P1\n# header\n3 2\n1 0 1 # tail\n0 1 0\n");
            const QImage img = decodeFormat(tmp, QStringLiteral("t.pbm"), data);
            CHECK(!img.isNull());
            if (!img.isNull()) {
                CHECK(img.format() == QImage::Format_Grayscale8);
                CHECK(img.width() == 3 && img.height() == 2);
                CHECK(sameColor(img, 0, 0, 0, 0, 0));
                CHECK(sameColor(img, 1, 0, 255, 255, 255));
                CHECK(sameColor(img, 2, 0, 0, 0, 0));
                CHECK(sameColor(img, 0, 1, 255, 255, 255));
                CHECK(sameColor(img, 1, 1, 0, 0, 0));
            }
        }
        // P2：ASCII graymap，任意 maxval 15 + token 间注释
        {
            const QByteArray data("P2\n# a\n2 # b\n1\n# c\n15\n0 15\n");
            const QImage img = decodeFormat(tmp, QStringLiteral("t.pgm"), data);
            CHECK(!img.isNull());
            if (!img.isNull()) {
                CHECK(img.width() == 2 && img.height() == 1);
                CHECK(sameColor(img, 0, 0, 0, 0, 0));
                CHECK(sameColor(img, 1, 0, 255, 255, 255));
            }
        }
        // P3：ASCII pixmap
        {
            const QByteArray data("P3\n2 1\n255\n255 0 0 0 128 0\n");
            const QImage img = decodeFormat(tmp, QStringLiteral("t.ppm"), data);
            CHECK(!img.isNull());
            if (!img.isNull()) {
                CHECK(img.format() == QImage::Format_RGB888);
                CHECK(sameColor(img, 0, 0, 255, 0, 0));
                CHECK(sameColor(img, 1, 0, 0, 128, 0));
            }
        }
        // P4：二进制 bitmap，MSB-first + 每行补齐；9 像素/行需 2 字节/行
        {
            QByteArray data("P4\n9 2\n");
            data.append(char(0x80)); data.append(char(0x00));   // x0 黑（bit7）
            data.append(char(0x01)); data.append(char(0x00));   // x7 黑（bit0）
            const QImage img = decodeFormat(tmp, QStringLiteral("t4.pbm"), data);
            CHECK(!img.isNull());
            if (!img.isNull()) {
                CHECK(img.width() == 9 && img.height() == 2);
                CHECK(sameColor(img, 0, 0, 0, 0, 0));
                CHECK(sameColor(img, 7, 0, 255, 255, 255));
                CHECK(sameColor(img, 7, 1, 0, 0, 0));
                CHECK(sameColor(img, 0, 1, 255, 255, 255));
                CHECK(sameColor(img, 8, 1, 255, 255, 255));
            }
        }
        // P5 8bit：像素首字节恰为 0x20/0x0A，头部后只能吃一个空白
        {
            QByteArray data("P5\n2 1\n255\n");
            data.append(char(0x20)); data.append(char(0x0A));
            const QImage img = decodeFormat(tmp, QStringLiteral("t5.pgm"), data);
            CHECK(!img.isNull());
            if (!img.isNull()) {
                CHECK(sameColor(img, 0, 0, 32, 32, 32));
                CHECK(sameColor(img, 1, 0, 10, 10, 10));
            }
        }
        // P5 16bit big-endian，maxval 1023
        {
            QByteArray data("P5\n2 1\n1023\n");
            data.append(char(0x00)); data.append(char(0x00));
            data.append(char(0x03)); data.append(char(0xFF));
            const QImage img = decodeFormat(tmp, QStringLiteral("t5w.pgm"), data);
            CHECK(!img.isNull());
            if (!img.isNull()) {
                CHECK(sameColor(img, 0, 0, 0, 0, 0));
                CHECK(sameColor(img, 1, 0, 255, 255, 255));
            }
        }
        // P1 连续位（无空格 "101"）与 # 注释贴数字
        {
            const QImage img = decodeFormat(tmp, QStringLiteral("t1p.pbm"),
                                            QByteArray("P1\n3#c\n1\n101\n"));
            CHECK(!img.isNull());
            if (!img.isNull()) {
                CHECK(img.width() == 3 && img.height() == 1);
                CHECK(sameColor(img, 0, 0, 0, 0, 0));
                CHECK(sameColor(img, 1, 0, 255, 255, 255));
                CHECK(sameColor(img, 2, 0, 0, 0, 0));
            }
        }
        // P6 8bit
        {
            QByteArray data("P6\n2 1\n255\n");
            data.append(char(0xFF)); data.append(char(0x00)); data.append(char(0x00));
            data.append(char(0x00)); data.append(char(0x80)); data.append(char(0x00));
            const QImage img = decodeFormat(tmp, QStringLiteral("t6.ppm"), data);
            CHECK(!img.isNull());
            if (!img.isNull()) {
                CHECK(sameColor(img, 0, 0, 255, 0, 0));
                CHECK(sameColor(img, 1, 0, 0, 128, 0));
            }
        }
        // P6 16bit big-endian，maxval 65535
        {
            QByteArray data("P6\n1 1\n65535\n");
            data.append(char(0xFF)); data.append(char(0xFF));   // R = 65535
            data.append(char(0x00)); data.append(char(0x00));   // G = 0
            data.append(char(0xFF)); data.append(char(0xFF));   // B = 65535
            const QImage img = decodeFormat(tmp, QStringLiteral("t6w.ppm"), data);
            CHECK(!img.isNull());
            if (!img.isNull()) CHECK(sameColor(img, 0, 0, 255, 0, 255));
        }
        // 截断 / 非法 maxval / 非法采样 / 二进制边界缺空白 / 超大尺寸
        {
            LoadErrorCategory cat = LoadErrorCategory::None;
            QImage img = decodeFormat(tmp, QStringLiteral("bad1.pgm"),
                                      QByteArray("P5\n3 1\n255\n") + QByteArray(2, char(0x01)),
                                      &cat);
            CHECK(img.isNull() && cat == LoadErrorCategory::Corrupt);

            cat = LoadErrorCategory::None;
            img = decodeFormat(tmp, QStringLiteral("bad2.ppm"),
                               QByteArray("P6\n1 1\n0\n") + QByteArray(3, char(0x01)),
                               &cat);
            CHECK(img.isNull() && cat == LoadErrorCategory::Corrupt);

            cat = LoadErrorCategory::None;
            img = decodeFormat(tmp, QStringLiteral("bad3.pbm"), QByteArray("P1\n1 1\n2\n"), &cat);
            CHECK(img.isNull() && cat == LoadErrorCategory::Corrupt);

            cat = LoadErrorCategory::None;
            QByteArray noSep("P5\n1 1\n255");
            noSep.append(char(0x01));
            img = decodeFormat(tmp, QStringLiteral("bad4.pgm"), noSep, &cat);
            CHECK(img.isNull() && cat == LoadErrorCategory::Corrupt);

            cat = LoadErrorCategory::None;
            img = decodeFormat(tmp, QStringLiteral("huge.pgm"),
                               QByteArray("P5\n99999 99999\n255\n"), &cat);
            CHECK(img.isNull() && cat == LoadErrorCategory::TooLarge);
        }
    }

    // 10. XBM：LSB-first、非 8 倍数宽度的行填充、十进制/十六进制混用与异常
    {
        QTemporaryDir tmp;
        CHECK(tmp.isValid());
        {
            const QByteArray data("#define icon_width 9\n#define icon_height 2\n"
                                  "static char icon_bits[] = {\n0x80, 0x00,\n0x01, 0x00\n};\n");
            const QImage img = decodeFormat(tmp, QStringLiteral("t.xbm"), data);
            CHECK(!img.isNull());
            if (!img.isNull()) {
                CHECK(img.format() == QImage::Format_Grayscale8);
                CHECK(img.width() == 9 && img.height() == 2);
                // XBM 是 LSB-first：0x80 -> x7 黑，0x01 -> x0 黑。
                CHECK(sameColor(img, 7, 0, 0, 0, 0));
                CHECK(sameColor(img, 0, 0, 255, 255, 255));
                CHECK(sameColor(img, 0, 1, 0, 0, 0));
                CHECK(sameColor(img, 8, 1, 255, 255, 255));   // 行尾补位恒白
            }
        }
        {
            const QByteArray data("#define b_width 8\n#define b_height 1\n"
                                  "static char b_bits[] = { 255, 0x00 };\n");
            const QImage img = decodeFormat(tmp, QStringLiteral("t2.xbm"), data);
            CHECK(!img.isNull());
            if (!img.isNull()) {
                CHECK(sameColor(img, 0, 0, 0, 0, 0));   // 十进制 255 全黑
                CHECK(sameColor(img, 7, 0, 0, 0, 0));
            }
        }
        // XBM #define 后接制表符
        {
            const QByteArray data("#define t_width\t3\n#define t_height\t1\n"
                                  "static char t_bits[] = { 0x05 };\n");
            const QImage img = decodeFormat(tmp, QStringLiteral("t3.xbm"), data);
            CHECK(!img.isNull());
            if (!img.isNull()) {
                CHECK(img.width() == 3 && img.height() == 1);
                CHECK(sameColor(img, 0, 0, 0, 0, 0));
                CHECK(sameColor(img, 1, 0, 255, 255, 255));
                CHECK(sameColor(img, 2, 0, 0, 0, 0));
            }
        }
        {
            LoadErrorCategory cat = LoadErrorCategory::None;
            QImage img = decodeFormat(tmp, QStringLiteral("bad.xbm"),
                                      QByteArray("#define x_width 8\nstatic char x_bits[]={0xff};"),
                                      &cat);
            CHECK(img.isNull() && cat == LoadErrorCategory::Corrupt);
            cat = LoadErrorCategory::None;
            img = decodeFormat(tmp, QStringLiteral("trunc.xbm"),
                               QByteArray("#define x_width 16\n#define x_height 1\n"
                                          "static char x_bits[]={0xff};"), &cat);
            CHECK(img.isNull() && cat == LoadErrorCategory::Corrupt);
            cat = LoadErrorCategory::None;
            img = decodeFormat(tmp, QStringLiteral("invalid.xbm"),
                               QByteArray("#define x_width 8\n#define x_height 1\n"
                                          "static char x_bits[]={0xzz};"), &cat);
            CHECK(img.isNull() && cat == LoadErrorCategory::Corrupt);
        }
    }

    // 11. XPM：cpp=1/2、None 透明、#RGB/#RRGGBB/#RRRRGGGGBBBB/命名色/g 回退与异常
    {
        QTemporaryDir tmp;
        CHECK(tmp.isValid());
        {
            const QByteArray data("static char *x[] = {\n"
                                  "\"2 1 2 1\",\n"
                                  "\"a c #FF0000\",\n"
                                  "\"b c None\",\n"
                                  "\"ab\"\n};\n");
            const QImage img = decodeFormat(tmp, QStringLiteral("t.xpm"), data);
            CHECK(!img.isNull());
            if (!img.isNull()) {
                CHECK(img.format() == QImage::Format_ARGB32);
                CHECK(sameColor(img, 0, 0, 255, 0, 0, 255));
                CHECK(sameColor(img, 1, 0, 0, 0, 0, 0));
            }
        }
        {
            const QByteArray data("static char *x[] = {\n"
                                  "\"4 1 4 2\",\n"
                                  "\"aa c red\",\n"
                                  "\"bb c #0f0\",\n"
                                  "\"cc c #FFFF00000000\",\n"
                                  "\"dd g #808080\",\n"
                                  "\"aabbccdd\"\n};\n");
            const QImage img = decodeFormat(tmp, QStringLiteral("t2.xpm"), data);
            CHECK(!img.isNull());
            if (!img.isNull()) {
                CHECK(img.width() == 4 && img.height() == 1);
                CHECK(sameColor(img, 0, 0, 255, 0, 0, 255));
                CHECK(sameColor(img, 1, 0, 0, 255, 0, 255));
                CHECK(sameColor(img, 2, 0, 255, 0, 0, 255));
                CHECK(sameColor(img, 3, 0, 128, 128, 128, 255));
            }
        }
        // XPM 注释含引号、多键混写（s/m/c，优先 c）与带空格色名 "light gray"
        {
            const QByteArray data("/* \"fake header comment\" */\n"
                                  "// \"line comment\"\n"
                                  "static char *x[] = {\n"
                                  "\"2 1 2 1\",\n"
                                  "\"a s bg m black c light gray\",\n"
                                  "\"b m white c #112233\",\n"
                                  "\"ab\"\n};\n");
            const QImage img = decodeFormat(tmp, QStringLiteral("t3.xpm"), data);
            CHECK(!img.isNull());
            if (!img.isNull()) {
                CHECK(img.width() == 2 && img.height() == 1);
                CHECK(sameColor(img, 0, 0, 211, 211, 211, 255));
                CHECK(sameColor(img, 1, 0, 0x11, 0x22, 0x33, 255));
            }
        }
        {
            LoadErrorCategory cat = LoadErrorCategory::None;
            QImage img = decodeFormat(tmp, QStringLiteral("bad.xpm"),
                                      QByteArray("static char *x[] = {\"2 1 1 1\",\"a c red\",\"a\"};"),
                                      &cat);
            CHECK(img.isNull() && cat == LoadErrorCategory::Corrupt);
            cat = LoadErrorCategory::None;
            img = decodeFormat(tmp, QStringLiteral("bad2.xpm"),
                               QByteArray("static char *x[] = {\"1 1 1 1\",\"a c notacolor\",\"b\"};"),
                               &cat);
            CHECK(img.isNull() && cat == LoadErrorCategory::Corrupt);
            cat = LoadErrorCategory::None;
            img = decodeFormat(tmp, QStringLiteral("bad3.xpm"),
                               QByteArray("static char *x[] = {\"1 1 1 1\",\"a c red\",\"b\"};"),
                               &cat);
            CHECK(img.isNull() && cat == LoadErrorCategory::Corrupt);
        }
    }

    // 12. 白名单：新格式走 ExtraImageLoader；jpm 实测被 libopenjp2 拒绝，不暴露。
    {
        const QStringList allExts = DirectoryLoader::imageExtensions();
        for (const char *ext : { "*.pbm", "*.pgm", "*.ppm", "*.pnm", "*.xbm", "*.xpm" }) {
            const QString pattern = QLatin1String(ext);
            CHECK(allExts.contains(pattern));
            CHECK(ExtraImageLoader::isExtraPath(QStringLiteral("a.") + pattern.mid(1)));
        }
        CHECK(!ExtraImageLoader::isExtraPath(QStringLiteral("a.jpm")));
        CHECK(allExts.contains(QStringLiteral("*.jfif")));
        CHECK(allExts.contains(QStringLiteral("*.jfi")));
        CHECK(allExts.contains(QStringLiteral("*.jif")));
    }

    // 13. 真 JPEG 字节另存 .jfif/.jfi/.jif：现有 QImageReader 内容嗅探仍可用
    {
        QTemporaryDir tmp;
        CHECK(tmp.isValid());
        QImage src(16, 12, QImage::Format_RGB888);
        src.fill(QColor(220, 20, 20));   // 整幅强红，避开 JPEG 色度子采样对单像素的影响
        for (const char *name : { "jpeg.jfif", "jpeg.jfi", "jpeg.jif" }) {
            const QString path = tmp.filePath(QLatin1String(name));
            CHECK(src.save(path, "JPEG"));
            QImageReader reader(path);
            const QImage img = reader.read();
            CHECK(!img.isNull());
            if (!img.isNull()) {
                CHECK(img.width() == 16 && img.height() == 12);
                CHECK(img.pixelColor(8, 6).red() > 128);
            }
        }
    }

    // 14. #101：压缩版哈苏 3FR/FFF 判定（只看 TIFF 头标签，不解码像素）
    {
        QTemporaryDir tmp;
        CHECK(tmp.isValid());

        // 合成 TIFF：IFD0 = 未压缩内嵌预览，SubIFD(tag 330) = 全尺寸主图。
        // 结构对齐真实 3FR（H6D-100c：预览 1288×966，主图 12000×8816 comp=7）。
        const auto buildTiff = [](const QByteArray &make, int pvW, int pvH, int pvComp,
                                  int mnW, int mnH, int mnComp, bool le) {
            QByteArray out;
            const auto p16 = [&out, le](quint16 v) {
                if (le) {
                    out.append(char(v & 0xFF));
                    out.append(char((v >> 8) & 0xFF));
                } else {
                    out.append(char((v >> 8) & 0xFF));
                    out.append(char(v & 0xFF));
                }
            };
            const auto p32 = [&out, le](quint32 v) {
                for (int s = 0; s < 32; s += 8) {
                    out.append(char((v >> (le ? s : 24 - s)) & 0xFF));
                }
            };
            const auto entry = [&](quint16 tag, quint16 type, quint32 count, quint32 value) {
                p16(tag);
                p16(type);
                p32(count);
                if (type == 3) {
                    p16(quint16(value));   // SHORT 内联在 value 字段前 2 字节
                    p16(0);
                } else {
                    p32(value);
                }
            };
            const QByteArray makeZ = make.isEmpty() ? QByteArray() : make + '\0';
            const int entries0 = 4 + (make.isEmpty() ? 0 : 1);
            const quint32 makeOff = 8 + 2 + quint32(entries0) * 12 + 4;
            quint32 subOff = makeOff + quint32(makeZ.size());
            if (subOff % 2) {
                ++subOff;
            }

            out.append(le ? "II" : "MM", 2);
            p16(42);
            p32(8);   // IFD0 偏移
            p16(quint16(entries0));
            entry(256, 3, 1, quint32(pvW));
            entry(257, 3, 1, quint32(pvH));
            entry(259, 3, 1, quint32(pvComp));
            entry(330, 4, 1, subOff);
            if (!make.isEmpty()) {
                entry(271, 2, quint32(makeZ.size()), makeOff);
            }
            p32(0);   // 无后续 IFD
            out.append(makeZ);
            while (quint32(out.size()) < subOff) {
                out.append('\0');
            }
            p16(3);
            entry(256, 3, 1, quint32(mnW));
            entry(257, 3, 1, quint32(mnH));
            entry(259, 3, 1, quint32(mnComp));
            p32(0);
            return out;
        };

        const auto writeSynthetic = [&tmp](const QString &name, const QByteArray &bytes) {
            QFile f(tmp.filePath(name));
            if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size()) {
                ++g_failures;
                return QString();
            }
            return f.fileName();
        };

        const QByteArray hbl("Hasselblad");
        const QString compressedFff = writeSynthetic(
            QStringLiteral("compressed.fff"),
            buildTiff(hbl, 1288, 966, 1, 12000, 8816, 7, false));
        CHECK(isCompressedHasselbladRaw(compressedFff));

        // little-endian 容器同样识别
        CHECK(isCompressedHasselbladRaw(writeSynthetic(
            QStringLiteral("compressed_le.3fr"),
            buildTiff(hbl, 1288, 966, 1, 12000, 8816, 7, true))));

        // 主图没压缩（comp != 7）：不是本问题，交给常规 LibRaw 流程
        CHECK(!isCompressedHasselbladRaw(writeSynthetic(
            QStringLiteral("uncompressed.fff"),
            buildTiff(hbl, 1288, 966, 1, 12000, 8816, 1, false))));

        // 厂商不是哈苏：不能套用哈苏专属结论
        CHECK(!isCompressedHasselbladRaw(writeSynthetic(
            QStringLiteral("other.fff"),
            buildTiff("Canon", 1288, 966, 1, 12000, 8816, 7, false))));

        // 头里没有 Make 标签：同样不认定
        CHECK(!isCompressedHasselbladRaw(writeSynthetic(
            QStringLiteral("nomake.3fr"),
            buildTiff(QByteArray(), 1288, 966, 1, 12000, 8816, 7, false))));

        // 后缀不是 fff/3fr（内容一模一样）：不走该判定
        CHECK(!isCompressedHasselbladRaw(writeSynthetic(
            QStringLiteral("same.tif"),
            buildTiff(hbl, 1288, 966, 1, 12000, 8816, 7, false))));

        // 文件不存在 / 非 TIFF 魔数
        CHECK(!isCompressedHasselbladRaw(tmp.filePath(QStringLiteral("missing.fff"))));
        CHECK(!isCompressedHasselbladRaw(writeSynthetic(
            QStringLiteral("junk.fff"), QByteArray("not a tiff at all"))));

        // #101 的错误类别直达：合成文件 LibRaw 必然打不开，应给压缩哈苏专用
        // 类别与可行动文案，而不是笼统的“文件可能已损坏”。
        {
            QString err;
            LoadErrorCategory cat = LoadErrorCategory::None;
            const QImage img = loadRawImage(compressedFff, &err, false, {}, &cat);
            CHECK(img.isNull());
            CHECK(cat == LoadErrorCategory::CompressedRaw);
            CHECK(err.contains(QStringLiteral("哈苏")));
        }
    }

    if (g_failures == 0) {
        std::printf("formats.pure: PASS\n");
        return 0;
    }
    std::printf("formats.pure: FAIL (%d)\n", g_failures);
    return 1;
}
