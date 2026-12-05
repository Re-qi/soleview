// PsdLoader 纯字节单元测试（issue #39：正常 PSD / 损坏 PSD / 扩展名边界）。
// psd_sdk 不提供写 PSD 能力，最小正常样本按 PSD v1 结构在运行时拼字节：
// 头 26 字节 + ColorMode + ImageResources + LayerMask + ImageData（compression=0 裸 RGB）。
// 合成预览必须取自文件末尾的 Image Data 段，不做逐层重合成。
#include "PsdLoader.h"

#include <QApplication>
#include <QFile>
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

namespace {

void wrBE16(QByteArray &b, quint16 v)
{
    b.append(char((v >> 8) & 0xff));
    b.append(char(v & 0xff));
}

void wrBE32(QByteArray &b, quint32 v)
{
    b.append(char((v >> 24) & 0xff));
    b.append(char((v >> 16) & 0xff));
    b.append(char((v >> 8) & 0xff));
    b.append(char(v & 0xff));
}

// 拼一个最小 PSD v1 文件。
// layerMaskBytes：Layer/Mask 段载荷（空 QByteArray = 无图层段）；
// imagePayload：Image Data 段压缩字之后的通道载荷。
QByteArray buildPsd(int width, int height, quint16 channels, quint16 depth,
                    quint16 colorMode, const QByteArray &layerMaskBytes,
                    quint16 compression, const QByteArray &imagePayload,
                    quint16 version = 1)
{
    QByteArray b;
    b.append("8BPS", 4);
    wrBE16(b, version);                    // 1 = PSD，2 = PSB
    b.append(QByteArray(6, char(0)));      // 保留字段必须为 0
    wrBE16(b, channels);
    wrBE32(b, quint32(height));
    wrBE32(b, quint32(width));
    wrBE16(b, depth);
    wrBE16(b, colorMode);

    wrBE32(b, 0);                          // ColorModeData 段长度 0
    wrBE32(b, 0);                          // ImageResources 段长度 0
    // PSB（version 2）的 Layer/Mask 段长度是 8 字节，PSD 是 4 字节。
    if (version == 2) {
        wrBE32(b, 0);
        wrBE32(b, quint32(layerMaskBytes.size()));
    } else {
        wrBE32(b, quint32(layerMaskBytes.size()));
    }
    b.append(layerMaskBytes);

    wrBE16(b, compression);
    b.append(imagePayload);
    return b;
}

bool writeBytes(const QTemporaryDir &dir, const QString &name, const QByteArray &bytes)
{
    QFile f(dir.path() + QLatin1Char('/') + name);
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write(bytes);
    f.close();
    return true;
}

// 拼一个「带 1 个 RGB 图层」的 Layer/Mask 段载荷（供 buildPsd 使用）。
// 图层像素用 RAW（compression=0）平面，方便 withLayerPixels=true 时也能解出来。
QByteArray buildLayerMaskBytes(int top, int left, int bottom, int right)
{
    const int lw = right - left;
    const int lh = bottom - top;
    QByteArray body;                        // 图层数 + 图层记录 + 通道数据
    wrBE16(body, 1);                        // layer count
    wrBE32(body, quint32(top));
    wrBE32(body, quint32(left));
    wrBE32(body, quint32(bottom));
    wrBE32(body, quint32(right));
    wrBE16(body, 3);                        // 3 个通道：R/G/B
    const quint32 channelSize = quint32(2 + lw * lh);   // 压缩字 + 裸平面
    for (int i = 0; i < 3; ++i) {
        wrBE16(body, quint16(i));           // 0=R 1=G 2=B
        wrBE32(body, channelSize);
    }
    body.append("8BIM", 4);
    body.append("norm", 4);
    body.append(char(255));                 // opacity
    body.append(char(0));                   // clipping
    body.append(char(0));                   // flags：可见
    body.append(char(0));                   // filler
    // 额外数据：蒙版段长度 0 + 混合范围长度 0 + Pascal 图层名（空名，补齐到 4 字节）
    wrBE32(body, 12);
    wrBE32(body, 0);
    wrBE32(body, 0);
    body.append(char(0));
    body.append(QByteArray(3, char(0)));
    for (int i = 0; i < 3; ++i) {
        wrBE16(body, 0);                    // compression = RAW
        const char v = char(i == 0 ? 0x21 : (i == 1 ? 0x42 : 0x63));
        body.append(QByteArray(lw * lh, v));
    }

    QByteArray section;
    wrBE32(section, quint32(body.size()));  // Layer Information 段长度
    section.append(body);
    wrBE32(section, 0);                     // 全局图层蒙版信息长度 0
    return section;
}

} // namespace

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen"));
    QApplication app(argc, argv);

    QTemporaryDir dir;
    CHECK(dir.isValid());

    // 用例 1：正常 PSD——2×2、8bit、RGB、无图层段，Image Data 段为裸 RGB 平面。
    // 合成预览来自文件自带的 Image Data 段（Photoshop 保存的结果），不是逐层重合成。
    {
        const int w = 2, h = 2;
        // 平面顺序：R 平面 → G 平面 → B 平面，每平面 scan-line 顺序、无填充。
        const QByteArray rPlane = QByteArray::fromRawData("\xFF\x00\x00\x00", 4);
        const QByteArray gPlane = QByteArray::fromRawData("\x00\xFF\x00\x00", 4);
        const QByteArray bPlane = QByteArray::fromRawData("\x00\x00\xFF\x00", 4);
        QByteArray payload;
        payload.append(rPlane);
        payload.append(gPlane);
        payload.append(bPlane);

        const QByteArray psd = buildPsd(w, h, 3, 8, 3 /*RGB*/, QByteArray(), 0, payload);
        CHECK(writeBytes(dir, QStringLiteral("good.psd"), psd));

        const PsdDocument doc = PsdLoader::load(dir.path() + QStringLiteral("/good.psd"), false);
        CHECK(doc.valid());
        CHECK(doc.canvasSize == QSize(w, h));
        CHECK(!doc.composite.isNull());
        CHECK(doc.composite.width() == w && doc.composite.height() == h);
        // 第 0 像素：R=255 G=0 B=0（取自合成段首像素）。
        CHECK(qRed(doc.composite.pixel(0, 0)) == 255);
        CHECK(qGreen(doc.composite.pixel(0, 0)) == 0);
        CHECK(qBlue(doc.composite.pixel(0, 0)) == 0);
    }

    // 用例 2a：文件头截断——只有魔数 + 3 字节，头部不完整。
    {
        QByteArray truncated("8BPS\x00\x01\x00", 7);
        CHECK(writeBytes(dir, QStringLiteral("trunc_head.psd"), truncated));

        const PsdDocument doc = PsdLoader::load(dir.path() + QStringLiteral("/trunc_head.psd"), false);
        CHECK(!doc.valid());
        CHECK(doc.errorCategory != LoadErrorCategory::None);
    }

    // 用例 2b：版本号非法——魔数正确，但版本字段不是 1/2。
    {
        QByteArray psd = buildPsd(2, 2, 3, 8, 3, QByteArray(), 0,
                                 QByteArray(12, char(0)));
        // 版本字段在偏移 4（魔数 4 字节之后），覆写成非法值 99。
        psd[4] = char(0x00);
        psd[5] = char(99);

        CHECK(writeBytes(dir, QStringLiteral("bad_version.psd"), psd));
        const PsdDocument doc = PsdLoader::load(dir.path() + QStringLiteral("/bad_version.psd"), false);
        CHECK(!doc.valid());
        CHECK(doc.errorCategory != LoadErrorCategory::None);
    }

    // 用例 2c：Image Data 段被截——头与图层段声明合法，但合成通道载荷中途断掉。
    // 带一个 4 字节空 Layer/Mask 段（layered=true），让闸门按「图像数据不完整」拦截。
    {
        const QByteArray layerMask(4, char(0));
        // 完整载荷应为 2×2×3=12 字节，这里只给 3 字节。
        const QByteArray shortPayload = QByteArray("\xFF\x00\x00", 3);
        const QByteArray psd = buildPsd(2, 2, 3, 8, 3, layerMask, 0, shortPayload);
        CHECK(writeBytes(dir, QStringLiteral("trunc_image.psd"), psd));

        const PsdDocument doc = PsdLoader::load(dir.path() + QStringLiteral("/trunc_image.psd"), false);
        CHECK(!doc.valid());
        CHECK(doc.errorCategory != LoadErrorCategory::None);
    }

    // 用例 2d：PSB（version 2）分支——最小 v2 文件同样要能取到原始合成预览。
    // 修复前测试只验了 isPsdPath("x.psb")，没有任何 PSB 解码覆盖。
    {
        const int w = 2, h = 2;
        const QByteArray rPlane = QByteArray::fromRawData("\x11\x00\x00\x00", 4);
        const QByteArray gPlane = QByteArray::fromRawData("\x22\x00\x00\x00", 4);
        const QByteArray bPlane = QByteArray::fromRawData("\x33\x00\x00\x00", 4);
        QByteArray payload;
        payload.append(rPlane);
        payload.append(gPlane);
        payload.append(bPlane);

        const QByteArray psb = buildPsd(w, h, 3, 8, 3, QByteArray(), 0, payload, 2 /*PSB*/);
        CHECK(writeBytes(dir, QStringLiteral("good.psb"), psb));
        const PsdDocument doc = PsdLoader::load(dir.path() + QStringLiteral("/good.psb"), false);
        CHECK(doc.valid());
        CHECK(doc.canvasSize == QSize(w, h));
        CHECK(doc.errorCategory == LoadErrorCategory::None);
        CHECK(doc.composite.size() == QSize(w, h));
        CHECK(qRed(doc.composite.pixel(0, 0)) == 0x11);
        CHECK(qGreen(doc.composite.pixel(0, 0)) == 0x22);
        CHECK(qBlue(doc.composite.pixel(0, 0)) == 0x33);
    }

    // 用例 2e：超大 PSB 走降采样预览，而不是误判「画布尺寸异常」。
    // 真实样本实测：E:\A1\XiaoMiFeng\测试素材\...\top100\heic1502a.psb，version 2，
    // 69536×22230（1,545,785,280 像素）、8bit RGB/3 通道/RAW、4,637,379,310 字节，
    // Image Resource 1036 内嵌 160×51 JPEG 缩略图。修复前 load() 0ms 返回
    // Corrupt / "PSD 画布尺寸异常或超出限制"、composite 空；修复后抽样合成段取到
    // 约 1024×327 的降采样预览（抽样读取约 68MB，未整读 4.6GB）。
    // 4.6GB 文件不适合入库做单测，这里构造 70000×8 的最小超大 PSB（宽 > 65536
    // 触发同一门限，仅 1.68MB）验证同一条抽样路径。
    {
        const int w = 70000, h = 8;
        const int pixels = w * h;
        QByteArray payload;
        payload.append(QByteArray(pixels, char(0x11)));
        payload.append(QByteArray(pixels, char(0x22)));
        payload.append(QByteArray(pixels, char(0x33)));
        const QByteArray psb = buildPsd(w, h, 3, 8, 3, QByteArray(), 0, payload, 2 /*PSB*/);
        CHECK(writeBytes(dir, QStringLiteral("huge.psb"), psb));

        const PsdDocument doc = PsdLoader::load(dir.path() + QStringLiteral("/huge.psb"), false);
        CHECK(doc.valid());
        CHECK(doc.errorCategory == LoadErrorCategory::None);
        CHECK(doc.canvasSize == QSize(w, h));
        CHECK(doc.composite.width() > 0 && doc.composite.height() > 0);
        CHECK(doc.composite.width() <= 1024);
        CHECK(qRed(doc.composite.pixel(0, 0)) == 0x11);
        CHECK(qGreen(doc.composite.pixel(0, 0)) == 0x22);
        CHECK(qBlue(doc.composite.pixel(0, 0)) == 0x33);
        bool hasDownsampleNote = false;
        for (const QString &note : doc.limitations)
            if (note.contains(QStringLiteral("降采样"))) hasDownsampleNote = true;
        CHECK(hasDownsampleNote);
    }

    // 用例 2e（#76）：长边 40000 的合法 PSB 不再被旧的 30000 单边硬门限整张拒绝。
    // 320 万像素远低于总像素门限，按 psd_sdk 的实际内存口径也应放行。
    {
        const int w = 40000, h = 8;
        QByteArray payload(w * h * 3, char(0x40));
        const QByteArray psb = buildPsd(w, h, 3, 8, 3, QByteArray(), 0, payload, 2 /*PSB*/);
        CHECK(writeBytes(dir, QStringLiteral("long_edge.psb"), psb));

        const PsdDocument doc =
            PsdLoader::load(dir.path() + QStringLiteral("/long_edge.psb"), false);
        CHECK(doc.valid());
        CHECK(doc.errorCategory == LoadErrorCategory::None);
        CHECK(doc.canvasSize == QSize(w, h));
        CHECK(!doc.composite.isNull());
        CHECK(doc.composite.size() == QSize(w, h));
    }

    // 用例 2f（#76）：带图层的 PSD——withLayerPixels=false（只取元信息）时，
    // layer.bounds 必须保留真实位置与尺寸，不能因为「本轮不解像素」就把 bounds 清零。
    // 旧实现先按 8 B/px 做内存预检，shortMemory 时把 lw/lh 归零，连 bounds 一起丢了。
    {
        const int canvasW = 16, canvasH = 16;
        const QByteArray layerMask = buildLayerMaskBytes(1 /*top*/, 2 /*left*/,
                                                         9 /*bottom*/, 8 /*right*/);
        QByteArray composite;
        composite.append(QByteArray(canvasW * canvasH, char(0x11)));
        composite.append(QByteArray(canvasW * canvasH, char(0x22)));
        composite.append(QByteArray(canvasW * canvasH, char(0x33)));
        const QByteArray psd = buildPsd(canvasW, canvasH, 3, 8, 3, layerMask, 0, composite);
        CHECK(writeBytes(dir, QStringLiteral("layered.psd"), psd));

        const PsdDocument metaOnly =
            PsdLoader::load(dir.path() + QStringLiteral("/layered.psd"), false);
        CHECK(metaOnly.valid());
        CHECK(metaOnly.errorCategory == LoadErrorCategory::None);
        CHECK(metaOnly.layers.size() == 1);
        const QRect expectedBounds(2, 1, 6, 8);   // left, top, Σwidth, Σheight
        CHECK(metaOnly.layers[0].bounds == expectedBounds);
        CHECK(!metaOnly.layers[0].previewable);   // 仅取元信息，单层预览不可用
        CHECK(metaOnly.layers[0].image.isNull());

        // withLayerPixels=true 时同一层的 bounds 不变，并且能解出 6×8 的像素。
        const PsdDocument withPixels =
            PsdLoader::load(dir.path() + QStringLiteral("/layered.psd"), true);
        CHECK(withPixels.layers.size() == 1);
        CHECK(withPixels.layers[0].bounds == expectedBounds);
        CHECK(withPixels.layers[0].previewable);
        CHECK(withPixels.layers[0].image.size() == QSize(6, 8));
        CHECK(qRed(withPixels.layers[0].image.pixel(0, 0)) == 0x21);
        CHECK(qGreen(withPixels.layers[0].image.pixel(0, 0)) == 0x42);
        CHECK(qBlue(withPixels.layers[0].image.pixel(0, 0)) == 0x63);
    }

    // 用例 3：isPsdPath 扩展名边界（大小写 / 别名 / 伪后缀 / 无后缀）。
    {
        CHECK(PsdLoader::isPsdPath(QStringLiteral("x.PSD")));
        CHECK(PsdLoader::isPsdPath(QStringLiteral("x.psb")));
        CHECK(PsdLoader::isPsdPath(QStringLiteral("x.PsB")));
        CHECK(PsdLoader::isPsdPath(QStringLiteral("dir/y.psd")));
        CHECK(!PsdLoader::isPsdPath(QStringLiteral("x.png")));
        CHECK(!PsdLoader::isPsdPath(QStringLiteral("psd")));
        CHECK(!PsdLoader::isPsdPath(QStringLiteral("x.psd.bak")));
        CHECK(!PsdLoader::isPsdPath(QStringLiteral("x.photoshop")));
    }

    if (g_failures == 0) {
        std::printf("psd.pure: PASS\n");
        return 0;
    }
    std::printf("psd.pure: FAIL (%d)\n", g_failures);
    return 1;
}
