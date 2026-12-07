// 实况照片字节级探测 / 抽取纯字节单测（B1 / Issue #12）。
// ---------------------------------------------------------------------------
// 覆盖：Google 新旧两种 Motion Photo XMP、Samsung 尾部标记、同 stem 侧车、
// ftyp 偏移纠偏（视频前塞垃圾字节）、.livp 容器（静图 + 视频）、Apple 侧车，
// 以及负样本（普通 JPEG / 伪 XMP / 损坏 ZIP / 截断文件）必须干净返回非实况。
// 素材全部运行时生成到 QTemporaryDir，不落仓库、不依赖外部样本。
#include "ExtraImageLoader.h"
#include "LivePhotoMetadata.h"

#include "PsdPch.h"
#include "Psdminiz.h"

#include <QBuffer>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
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

#define CHECK_MSG(cond, msg) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s (%s)\n", __FILE__, __LINE__, #cond, \
                         qPrintable(QString(msg))); \
        } \
    } while (0)

namespace {

const int kStillW = 64;
const int kStillH = 48;

QByteArray tinyJpeg()
{
    QImage img(kStillW, kStillH, QImage::Format_RGB32);
    img.fill(QColor(40, 120, 200));
    QByteArray out;
    QBuffer buf(&out);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "JPEG", 82);
    return out;
}

// 最小合法 ISO BMFF ftyp box：size=24，major 'isom'，兼容 'isom'/'mp41'。
QByteArray minimalMp4()
{
    QByteArray b;
    auto be32 = [&b](quint32 v) {
        b.append(char((v >> 24) & 0xff));
        b.append(char((v >> 16) & 0xff));
        b.append(char((v >> 8) & 0xff));
        b.append(char(v & 0xff));
    };
    be32(24);
    b.append("ftyp");
    b.append("isom");
    be32(0);
    b.append("isom");
    b.append("mp41");
    // 再补一小段 mdat，模拟真实文件体量（导出比对要逐字节一致）。
    be32(32);
    b.append("mdat");
    b.append(QByteArray(24, char(0x11)));
    return b;
}

// JPEG 段插入：把 XMP 放进 APP1，紧跟 SOI。payload 以标准 XMP 命名空间开头。
QByteArray jpegWithXmp(const QByteArray &jpeg, const QByteArray &xmpXml)
{
    if (jpeg.size() < 2)
        return jpeg;
    QByteArray payload("http://ns.adobe.com/xap/1.0/", 29);
    payload.append(xmpXml);
    const int segLen = payload.size() + 2;
    if (segLen > 0xFFFF)
        return jpeg;
    QByteArray app1;
    app1.append(char(0xFF));
    app1.append(char(0xE1));
    app1.append(char((segLen >> 8) & 0xff));
    app1.append(char(segLen & 0xff));
    app1.append(payload);
    return jpeg.left(2) + app1 + jpeg.mid(2);
}

QByteArray legacyXmp(qint64 microVideoOffset)
{
    return QStringLiteral(
               "<?xpacket begin=\"\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n"
               "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n"
               " <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
               "  <rdf:Description rdf:about=\"\"\n"
               "    xmlns:GCamera=\"http://ns.google.com/photos/1.0/camera/\"\n"
               "    GCamera:MicroVideo=\"1\" GCamera:MicroVideoOffset=\"%1\"/>\n"
               " </rdf:RDF>\n</x:xmpmeta>\n<?xpacket end=\"w\"?>")
        .arg(microVideoOffset)
        .toUtf8();
}

QByteArray directoryXmp(qint64 videoLength)
{
    return QStringLiteral(
               "<?xpacket begin=\"\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n"
               "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n"
               " <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
               "  <rdf:Description rdf:about=\"\"\n"
               "    xmlns:Container=\"http://ns.google.com/photos/1.0/container/\"\n"
               "    xmlns:Item=\"http://ns.google.com/photos/1.0/container/item/\">\n"
               "   <Container:Directory>\n"
               "    <rdf:Seq>\n"
               "     <rdf:li rdf:parseType=\"Resource\">\n"
               "      <Container:Item Item:Mime=\"image/jpeg\" Item:Semantic=\"Primary\""
               " Item:Length=\"0\" Item:Padding=\"0\"/>\n"
               "     </rdf:li>\n"
               "     <rdf:li rdf:parseType=\"Resource\">\n"
               "      <Container:Item Item:Mime=\"video/mp4\" Item:Semantic=\"MotionPhoto\""
               " Item:Length=\"%1\"/>\n"
               "     </rdf:li>\n"
               "    </rdf:Seq>\n"
               "   </Container:Directory>\n"
               "  </rdf:Description>\n"
               " </rdf:RDF>\n</x:xmpmeta>\n<?xpacket end=\"w\"?>")
        .arg(videoLength)
        .toUtf8();
}

bool writeFile(const QTemporaryDir &dir, const QString &name, const QByteArray &bytes)
{
    QFile f(dir.filePath(name));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    const bool ok = f.write(bytes) == bytes.size();
    f.close();
    return ok;
}

QByteArray readFile(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return f.readAll();
}

// —— 最小 store-only ZIP（.livp 用）：局部头 + 中央目录 + EOCD ——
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

QByteArray buildStoreZip(const QVector<QPair<QString, QByteArray>> &entries)
{
    QByteArray body;
    QVector<quint32> offsets;
    for (const auto &e : entries) {
        offsets.append(quint32(body.size()));
        const QByteArray name = e.first.toUtf8();
        const QByteArray &raw = e.second;
        const quint32 crc = quint32(mz_crc32(MZ_CRC32_INIT,
                                             reinterpret_cast<const unsigned char *>(
                                                 raw.constData()),
                                             size_t(raw.size())));
        wrLE32(body, 0x04034b50);
        wrLE16(body, 20);
        wrLE16(body, 0);      // flags
        wrLE16(body, 0);      // store
        wrLE16(body, 0);
        wrLE16(body, 0);
        wrLE32(body, crc);
        wrLE32(body, quint32(raw.size()));
        wrLE32(body, quint32(raw.size()));
        wrLE16(body, quint16(name.size()));
        wrLE16(body, 0);
        body.append(name);
        body.append(raw);
    }
    const int cdStart = body.size();
    for (int i = 0; i < entries.size(); ++i) {
        const QByteArray name = entries.at(i).first.toUtf8();
        const QByteArray &raw = entries.at(i).second;
        const quint32 crc = quint32(mz_crc32(MZ_CRC32_INIT,
                                             reinterpret_cast<const unsigned char *>(
                                                 raw.constData()),
                                             size_t(raw.size())));
        wrLE32(body, 0x02014b50);
        wrLE16(body, 20);
        wrLE16(body, 20);
        wrLE16(body, 0);
        wrLE16(body, 0);
        wrLE16(body, 0);
        wrLE16(body, 0);
        wrLE32(body, crc);
        wrLE32(body, quint32(raw.size()));
        wrLE32(body, quint32(raw.size()));
        wrLE16(body, quint16(name.size()));
        wrLE16(body, 0);
        wrLE16(body, 0);
        wrLE16(body, 0);
        wrLE16(body, 0);
        wrLE32(body, 0);
        wrLE32(body, offsets.at(i));
        body.append(name);
    }
    const quint32 cdSize = quint32(body.size() - cdStart);
    wrLE32(body, 0x06054b50);
    wrLE16(body, 0);
    wrLE16(body, 0);
    wrLE16(body, quint16(entries.size()));
    wrLE16(body, quint16(entries.size()));
    wrLE32(body, cdSize);
    wrLE32(body, quint32(cdStart));
    wrLE16(body, 0);
    return body;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    CHECK(dir.isValid());
    if (!dir.isValid())
        return 1;

    const QByteArray jpeg = tinyJpeg();
    CHECK(!jpeg.isEmpty());
    const QByteArray mp4 = minimalMp4();
    const qint64 mp4Size = mp4.size();
    CHECK(mp4Size > 8);

    // 0) ftyp 校验本身：合法 box 通过；长度越界 / 标签不符一律拒绝。
    CHECK(LivePhoto::isValidFtyp(mp4, 0));
    {
        QByteArray bad = mp4;
        bad[0] = char(0x00);
        bad[1] = char(0x01);   // size 变成 257，超出 8..256
        CHECK(!LivePhoto::isValidFtyp(bad, 0));
        QByteArray wrongTag = mp4;
        wrongTag[4] = 'm';
        CHECK(!LivePhoto::isValidFtyp(wrongTag, 0));
        CHECK(!LivePhoto::isValidFtyp(mp4, 4));   // 偏移处不是 box 头
    }

    // 1) Google 旧版：MicroVideoOffset 自文件尾回溯，视频紧跟 JPEG。
    {
        const QString path = dir.filePath(QStringLiteral("google_legacy.jpg"));
        const QByteArray still = jpegWithXmp(jpeg, legacyXmp(mp4Size));
        const QByteArray file = still + mp4;
        CHECK(writeFile(dir, QStringLiteral("google_legacy.jpg"), file));

        const LivePhoto::Info info = LivePhoto::probeFile(path);
        CHECK(info.live);
        CHECK(info.kind == LivePhoto::Kind::AndroidMotionPhoto);
        CHECK(info.source == LivePhoto::Source::EmbeddedSlice);
        CHECK(info.flavor == QLatin1String("google-legacy"));
        CHECK(info.videoOffset == qint64(still.size()));
        CHECK(info.videoSize == mp4Size);

        const QString dest = dir.filePath(QStringLiteral("google_legacy.mp4"));
        QString error;
        CHECK(LivePhoto::extractVideoToFile(info, dest, &error));
        CHECK(readFile(dest) == mp4);
    }

    // 2) Google 新版：Container:Directory 的 MotionPhoto 条目 Item:Length。
    {
        const QString path = dir.filePath(QStringLiteral("google_dir.jpg"));
        const QByteArray still = jpegWithXmp(jpeg, directoryXmp(mp4Size));
        CHECK(writeFile(dir, QStringLiteral("google_dir.jpg"), still + mp4));

        const LivePhoto::Info info = LivePhoto::probeFile(path);
        CHECK(info.live);
        CHECK(info.flavor == QLatin1String("google-directory"));
        CHECK(info.videoOffset == qint64(still.size()));
        const QString dest = dir.filePath(QStringLiteral("google_dir.mp4"));
        CHECK(LivePhoto::extractVideoToFile(info, dest, nullptr));
        CHECK(readFile(dest) == mp4);
    }

    // 3) Samsung：MotionPhoto_Data 标记之后即 MP4（无 XMP）。
    {
        const QByteArray marker("MotionPhoto_Data");
        const QString path = dir.filePath(QStringLiteral("samsung.jpg"));
        CHECK(writeFile(dir, QStringLiteral("samsung.jpg"), jpeg + marker + mp4));

        const LivePhoto::Info info = LivePhoto::probeFile(path);
        CHECK(info.live);
        CHECK(info.flavor == QLatin1String("samsung"));
        CHECK(info.videoOffset == qint64(jpeg.size() + marker.size()));
        const QString dest = dir.filePath(QStringLiteral("samsung.mp4"));
        CHECK(LivePhoto::extractVideoToFile(info, dest, nullptr));
        CHECK(readFile(dest) == mp4);
    }

    // 4) Android 同 stem 侧车：IMG_001.jpg + IMG_001.mp4。
    {
        const QString still = dir.filePath(QStringLiteral("IMG_001.jpg"));
        CHECK(writeFile(dir, QStringLiteral("IMG_001.jpg"), jpeg));
        CHECK(writeFile(dir, QStringLiteral("IMG_001.mp4"), mp4));

        const LivePhoto::Info info = LivePhoto::probeFile(still);
        CHECK(info.live);
        CHECK(info.source == LivePhoto::Source::Sidecar);
        CHECK(info.flavor == QLatin1String("android-sidecar"));
        CHECK(info.videoPath == dir.filePath(QStringLiteral("IMG_001.mp4")));
        const QString dest = dir.filePath(QStringLiteral("sidecar_out.mp4"));
        CHECK(LivePhoto::extractVideoToFile(info, dest, nullptr));
        CHECK(readFile(dest) == mp4);
    }

    // 5) ftyp 偏移纠偏：名义偏移前塞 10 字节垃圾（厂家追加元数据），
    //    探测必须把起点纠到真正的 ftyp，而不是从垃圾字节开始切。
    {
        const QByteArray junk(10, char(0x7E));
        const QString path = dir.filePath(QStringLiteral("google_skew.jpg"));
        // 名义偏移 = 视频总长度（含前面 10 字节垃圾），故名义起点落在垃圾首字节。
        const QByteArray still = jpegWithXmp(jpeg, legacyXmp(mp4Size + junk.size()));
        CHECK(writeFile(dir, QStringLiteral("google_skew.jpg"), still + junk + mp4));

        const LivePhoto::Info info = LivePhoto::probeFile(path);
        CHECK(info.live);
        CHECK(info.videoOffset == qint64(still.size() + junk.size()));
        CHECK(info.videoOffset >= 0);
        if (info.videoOffset < 0 || !info.live) {
            std::fprintf(stderr, "  detail: %s\n", qPrintable(info.detail));
        }
        const QString dest = dir.filePath(QStringLiteral("google_skew.mp4"));
        CHECK(LivePhoto::extractVideoToFile(info, dest, nullptr));
        CHECK(readFile(dest) == mp4);   // 纠偏后逐字节一致：垃圾字节没有混进去
    }

    // 6) .livp 容器：静图 + 视频，探测 / 静图内存提取 / 主程序静图加载 / 视频导出。
    {
        const QByteArray livp = buildStoreZip({
            { QStringLiteral("IMG_0002.JPG"), jpeg },
            { QStringLiteral("IMG_0002.MOV"), mp4 },
            { QStringLiteral("metadata.json"), QByteArray("{}") },
        });
        const QString path = dir.filePath(QStringLiteral("IMG_0002.livp"));
        CHECK(writeFile(dir, QStringLiteral("IMG_0002.livp"), livp));

        const LivePhoto::Info info = LivePhoto::probeFile(path);
        CHECK(info.live);
        CHECK(info.kind == LivePhoto::Kind::AppleLivePhoto);
        CHECK(info.source == LivePhoto::Source::ZipEntry);
        CHECK(info.flavor == QLatin1String("livp"));
        CHECK(info.stillEntry == QLatin1String("IMG_0002.JPG"));
        CHECK(info.stillExt == QLatin1String("jpg"));
        CHECK(info.videoEntry == QLatin1String("IMG_0002.MOV"));

        QByteArray stillBytes;
        QString stillExt;
        QString error;
        CHECK(LivePhoto::extractLivpStillImage(path, &stillBytes, &stillExt, &error));
        CHECK(stillBytes == jpeg);
        CHECK(stillExt == QLatin1String("jpg"));

        // 主程序静图链路：ExtraImageLoader 直接把 .livp 当图片打开（内嵌静图）。
        QString loadError;
        LoadErrorCategory category = LoadErrorCategory::None;
        const QImage loaded = ExtraImageLoader::load(path, QSize(), &loadError, &category);
        CHECK(!loaded.isNull());
        CHECK(loaded.size() == QSize(kStillW, kStillH));
        CHECK_MSG(loadError.isEmpty(), loadError);

        const QString dest = dir.filePath(QStringLiteral("livp_out.mov"));
        CHECK(LivePhoto::extractVideoToFile(info, dest, nullptr));
        CHECK(readFile(dest) == mp4);
    }

    // 7) Apple 侧车：IMG_0003.JPG + IMG_0003.MOV（.MOV 决定 Apple 形态）。
    {
        const QByteArray jpegA = jpeg;
        CHECK(writeFile(dir, QStringLiteral("IMG_0003.JPG"), jpegA));
        CHECK(writeFile(dir, QStringLiteral("IMG_0003.MOV"), mp4));
        const LivePhoto::Info info =
            LivePhoto::probeFile(dir.filePath(QStringLiteral("IMG_0003.JPG")));
        CHECK(info.live);
        CHECK(info.kind == LivePhoto::Kind::AppleLivePhoto);
        CHECK(info.source == LivePhoto::Source::Sidecar);
        CHECK(info.flavor == QLatin1String("apple-sidecar"));
    }

    // 8) 负样本。
    {
        // 8a 普通 JPEG：没有 XMP / 标记 / 侧车。
        CHECK(writeFile(dir, QStringLiteral("plain.jpg"), jpeg));
        const LivePhoto::Info info = LivePhoto::probeFile(dir.filePath(QStringLiteral("plain.jpg")));
        CHECK(!info.live);
        CHECK(info.kind == LivePhoto::Kind::None);

        // 8b 伪 XMP：MicroVideoOffset 指向的位置不是 ftyp（指向文件尾前 1 字节）。
        CHECK(writeFile(dir, QStringLiteral("fake_xmp.jpg"),
                        jpegWithXmp(jpeg, legacyXmp(1))));
        const LivePhoto::Info fake =
            LivePhoto::probeFile(dir.filePath(QStringLiteral("fake_xmp.jpg")));
        CHECK(!fake.live);
        CHECK(fake.videoOffset < 0);

        // 8c Container:Directory 长度越界（比整个文件还大）→ 非实况。
        CHECK(writeFile(dir, QStringLiteral("bad_length.jpg"),
                        jpegWithXmp(jpeg, directoryXmp(jpeg.size() * 4))));
        CHECK(!LivePhoto::probeFile(dir.filePath(QStringLiteral("bad_length.jpg"))).live);

        // 8d 损坏的 .livp（不是 ZIP）：干净返回非实况，不解析垃圾。
        CHECK(writeFile(dir, QStringLiteral("broken.livp"), QByteArray(128, char(0x5A))));
        const LivePhoto::Info broken =
            LivePhoto::probeFile(dir.filePath(QStringLiteral("broken.livp")));
        CHECK(!broken.live);
        CHECK_MSG(!broken.detail.isEmpty(), broken.detail);

        // 8e 截断文件：XMP 说视频在尾部，实际尾部被截断成 4 字节。
        QByteArray truncated = jpegWithXmp(jpeg, legacyXmp(mp4Size)) + mp4.left(4);
        CHECK(writeFile(dir, QStringLiteral("truncated.jpg"), truncated));
        CHECK(!LivePhoto::probeFile(dir.filePath(QStringLiteral("truncated.jpg"))).live);

        // 8f 空文件 / 不存在路径：不崩溃、返回非实况。
        CHECK(writeFile(dir, QStringLiteral("empty.jpg"), QByteArray()));
        CHECK(!LivePhoto::probeFile(dir.filePath(QStringLiteral("empty.jpg"))).live);
        CHECK(!LivePhoto::probeFile(dir.filePath(QStringLiteral("nope.jpg"))).live);

        // 8g 偏移合法但内容不是 ftyp 的伪视频（前 8 字节是文本）：
        //     导出必须拒绝，不能把任意字节当视频写出去。
        QByteArray textVideo(16, char('x'));
        const QString fakeVideoStill = dir.filePath(QStringLiteral("fake_video.jpg"));
        CHECK(writeFile(dir, QStringLiteral("fake_video.jpg"),
                        jpegWithXmp(jpeg, legacyXmp(textVideo.size())) + textVideo));
        const LivePhoto::Info fakeVideo = LivePhoto::probeFile(fakeVideoStill);
        CHECK(!fakeVideo.live);
    }

    if (g_failures == 0) {
        std::printf("livephoto-meta.pure: PASS\n");
        return 0;
    }
    std::printf("livephoto-meta.pure: FAIL (%d)\n", g_failures);
    return 1;
}
