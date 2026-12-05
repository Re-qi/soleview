#include "PsdLoader.h"
#include <QCoreApplication>

#include <QFileInfo>
#include <QFile>
#include <QTextStream>
#include <QPainter>

// MolecularMatters/psd_sdk（BSD-2-Clause，vendor 在 third_party/psd_sdk）。
// 这里只做「二进制解析 -> 本项目 PsdDocument」的适配，不复制其实现代码。
#include "Psd.h"
#include "PsdPlatform.h"
#include "PsdMallocAllocator.h"
#include "PsdNativeFile.h"
#include "PsdDocument.h"
#include "PsdColorMode.h"
#include "PsdLayer.h"
#include "PsdChannel.h"
#include "PsdChannelType.h"
#include "PsdLayerType.h"
#include "PsdLayerMaskSection.h"
#include "PsdImageDataSection.h"
#include "PsdPlanarImage.h"
#include "PsdParseDocument.h"
#include "PsdParseLayerMaskSection.h"
#include "PsdParseImageDataSection.h"
#include "PsdBlendMode.h"
#include "PsdFixedSizeString.h"
// windows.h（DecodeLimits 的可用内存预检）必须放在 psd_sdk 之后：
// 它会带进一批通用宏，先引入会破坏 PsdNamespace 的命名空间开合。
#include "DecodeLimits.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace {

// #76：PSD/PSB 不再自带一份 30000 / 1 亿像素口径。尺寸统一走 DecodeLimits，
// 内存按本路径的实际峰值估：psd_sdk 保留 planar 通道（channels × bytes/channel），
// 合成还要一张 32 位 QImage。
constexpr int kPsdMaxDim = DecodeLimits::kMaxDim;
constexpr quint64 kPsdMaxPixels = DecodeLimits::kMaxPixels;

int psdCompositeBytesPerPixel(unsigned bits, unsigned channels)
{
    const int bytesPerChannel = int(qMax(1u, bits / 8u));
    const int ch = int(qBound(1u, channels, 8u));
    return ch * bytesPerChannel + 4;
}

QString fromUtf16Name(const uint16_t *p)
{
    if (!p) return {};
    QString s;
    while (*p) {
        s.append(QChar(ushort(*p)));
        ++p;
    }
    return s;
}

QString fourCC(quint32 key)
{
    char c[5] = { char((key >> 24) & 0xff), char((key >> 16) & 0xff),
                  char((key >> 8) & 0xff), char(key & 0xff), 0 };
    return QString::fromLatin1(c, 4);
}

// 从平面通道数据组装 QImage。16bit 按 >>8、32bit float 按 *255 降采样到 8bit，
// 由调用方在 limitations 里如实标注，不冒充原始精度。
QImage makeImage(int w, int h, const void *r, const void *g, const void *b,
                 const void *a, int sampleBytes, bool hasAlpha)
{
    if (w <= 0 || h <= 0 || !r || !g || !b) return {};
    QImage img(w, h, hasAlpha ? QImage::Format_ARGB32 : QImage::Format_RGB32);
    if (img.isNull()) return {};
    QRgb *px = reinterpret_cast<QRgb *>(img.bits());
    auto get = [&](const void *p, size_t i) -> uchar {
        if (!p) return 0;
        if (sampleBytes == 1) return uchar(static_cast<const uchar *>(p)[i]);
        if (sampleBytes == 2) return uchar(static_cast<const uint16_t *>(p)[i] >> 8);
        const float v = static_cast<const float *>(p)[i];
        const float clamped = std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f;
        return uchar(std::lround(clamped * 255.0f));
    };
    const size_t total = static_cast<size_t>(w) * static_cast<size_t>(h);
    for (size_t i = 0; i < total; ++i)
        px[i] = qRgba(get(r, i), get(g, i), get(b, i), hasAlpha ? get(a, i) : 255);
    return img;
}

quint32 readBe32(const QByteArray &b, int pos)
{
    if (pos < 0 || pos + 4 > b.size()) return 0;
    return (quint32(uchar(b.at(pos))) << 24) | (quint32(uchar(b.at(pos + 1))) << 16)
         | (quint32(uchar(b.at(pos + 2))) << 8) | quint32(uchar(b.at(pos + 3)));
}

// 超大画布的低成本预览之一：Photoshop 存在 Image Resources 段里的合成缩略图
// （resource 1033 / 1036，JPEG）。只读资源段（通常几 KB），绝不触碰动辄数 GB 的
// Image Data 段。返回空 QImage 表示没有可用缩略图。
QImage embeddedThumbnail(const QString &path, qint64 sectionOffset, qint64 sectionLength)
{
    if (sectionOffset < 0 || sectionLength < 12 || sectionLength > 64 * 1024 * 1024)
        return {};
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || !f.seek(sectionOffset))
        return {};
    const QByteArray res = f.read(sectionLength);
    if (res.size() != sectionLength)
        return {};

    int pos = 0;
    while (pos + 12 <= res.size()) {
        if (res.mid(pos, 4) != QByteArrayLiteral("8BIM"))
            break;
        const quint16 id = quint16(uchar(res.at(pos + 4))) << 8
                         | quint16(uchar(res.at(pos + 5)));
        // Pascal 名字：1 字节长度 + 字符，整个字段按偶数对齐。
        int namePos = pos + 6;
        if (namePos >= res.size()) break;
        const int nameLen = int(uchar(res.at(namePos)));
        namePos += 1 + nameLen + ((1 + nameLen) % 2);
        if (namePos + 4 > res.size()) break;
        const quint32 dataSize = readBe32(res, namePos);
        const int dataStart = namePos + 4;
        if (dataStart < 0 || dataSize > quint32(res.size() - dataStart)) break;

        if ((id == 1033 || id == 1036) && dataSize > 28) {
            const QByteArray blob = res.mid(dataStart, int(dataSize));
            // 资源头：format(4) width(4) height(4) rowBytes(4) size(4) compressedSize(4)
            if (readBe32(blob, 0) == 1u) {   // 1 = JPEG
                const QByteArray jpeg = blob.mid(28);
                if (jpeg.size() > 2 && uchar(jpeg.at(0)) == 0xff && uchar(jpeg.at(1)) == 0xd8) {
                    QImage img;
                    if (img.loadFromData(jpeg, "JPEG") && !img.isNull())
                        return img;
                }
            }
        }
        const int padded = int(dataSize) + (int(dataSize) % 2);
        pos = dataStart + padded;
    }
    return {};
}

// 超大画布的低成本预览之二：对 RAW 合成段做等距抽样降采样。
// RAW 的平面顺序是 R 全平面 → G 全平面 → B 全平面，每平面按行连续存放。
// 这里只 seek+read 被采样的行（约 maxWidth × 3 行 × width 字节），不整读文件、
// 不进入 psd_sdk 的整平面分配路径，因此 4.6GB 的 PSB 也能秒级出预览。
QImage sampledRawComposite(const QString &path, qint64 payloadOffset, quint32 width,
                           quint32 height, unsigned channels, int maxWidth)
{
    if (width == 0 || height == 0 || channels < 3 || payloadOffset < 0 || maxWidth < 16)
        return {};
    const int tw = int(qMin<quint32>(width, quint32(maxWidth)));
    const qint64 th64 = qRound(double(tw) * double(height) / double(width));
    const qint64 maxRows = qint64(maxWidth);
    const int th = int(qBound(qint64(1), th64, maxRows));
    if (tw <= 0 || th <= 0) return {};

    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    const qint64 fileSize = f.size();
    const qint64 planePixels = qint64(width) * qint64(height);   // 8bit 每像素 1 字节
    if (planePixels <= 0 || payloadOffset + 3 * planePixels > fileSize)
        return {};

    QVector<quint32> srcX(tw);
    for (int i = 0; i < tw; ++i)
        srcX[i] = quint32((quint64(i) * quint64(width)) / quint64(tw));

    QImage img(tw, th, QImage::Format_RGB32);
    if (img.isNull()) return {};
    QByteArray rowBuf(qint64(width), char(0));
    QByteArray rRow(tw, char(0)), gRow(tw, char(0)), bRow(tw, char(0));

    for (int j = 0; j < th; ++j) {
        const quint64 srcY = (quint64(j) * quint64(height)) / quint64(th);
        QByteArray *planes[3] = { &rRow, &gRow, &bRow };
        for (unsigned c = 0; c < 3; ++c) {
            const qint64 off = payloadOffset + qint64(c) * planePixels
                             + qint64(srcY) * qint64(width);
            if (off < payloadOffset || off + qint64(width) > fileSize) return {};
            if (!f.seek(off) || f.read(rowBuf.data(), qint64(width)) != qint64(width))
                return {};
            for (int i = 0; i < tw; ++i)
                (*planes[c])[i] = rowBuf.at(int(srcX[i]));
        }
        QRgb *line = reinterpret_cast<QRgb *>(img.scanLine(j));
        for (int i = 0; i < tw; ++i)
            line[i] = qRgb(uchar(rRow.at(i)), uchar(gRow.at(i)), uchar(bRow.at(i)));
    }
    return img;
}

} // namespace

namespace PsdLoader {

bool isPsdPath(const QString &path)
{
    const QString s = QFileInfo(path).suffix().toLower();
    return s == QLatin1String("psd") || s == QLatin1String("psb");
}

PsdDocument load(const QString &path, bool withLayerPixels)
{
    PsdDocument out;
    psd::MallocAllocator allocator;
    psd::NativeFile file(&allocator);
    const std::wstring nativePath = path.toStdWString();
    if (!file.OpenRead(nativePath.c_str())) {
        out.error = QCoreApplication::translate("PsdLoader", "无法打开 PSD 文件");
        out.errorCategory = LoadErrorCategory::Corrupt;   // I/O 层失败，文件读不出来
        return out;
    }
    psd::Document *doc = psd::CreateDocument(&file, &allocator);
    if (!doc) {
        file.Close();
        out.error = QCoreApplication::translate("PsdLoader", "不是有效的 PSD/PSB 文件");
        out.errorCategory = LoadErrorCategory::Unsupported;   // 魔数/版本不在白名单
        return out;
    }

    const uint32_t rawW = doc->width;
    const uint32_t rawH = doc->height;
    const unsigned bits = doc->bitsPerChannel;
    const unsigned channels = doc->channelCount;
    const bool badDims = (rawW == 0 || rawH == 0);
    const bool dimsRepresentable = rawW <= quint32(std::numeric_limits<int>::max())
                                   && rawH <= quint32(std::numeric_limits<int>::max());
    const QSize rawSize = (dimsRepresentable && !badDims)
        ? QSize(int(rawW), int(rawH)) : QSize();
    // #76：按 psd_sdk 的 planar 通道 + QImage 实际峰值做尺寸与内存双重预检。
    const DecodeLimits::Gate gate =
        DecodeLimits::evaluate(rawSize, psdCompositeBytesPerPixel(bits, channels));
    const bool tooLarge = !badDims
        && (!dimsRepresentable || gate.tooLarge || gate.shortMemory);
    if (badDims || tooLarge) {
        if (tooLarge) {
            // 超大但结构合法的 PSD/PSB（实测 69536×22230 的 4.6GB PSB 就是这一类）：
            // 绝不能进 psd_sdk 的整平面分配路径——三通道裸数据 + QImage 要 6GB+ 内存。
            // 先在文件内找低成本预览：RAW 合成段等距抽样，其次 Photoshop 内嵌缩略图。
            const qint64 imgStart = (doc->imageDataSection.offset <= quint64(std::numeric_limits<qint64>::max()))
                ? qint64(doc->imageDataSection.offset) : -1;
            int compression = -1;
            qint64 payloadOffset = -1;
            if (imgStart >= 0) {
                QFile probe(path);
                if (probe.open(QIODevice::ReadOnly) && probe.seek(imgStart)) {
                    uchar hdr[2] = {};
                    if (probe.read(reinterpret_cast<char *>(hdr), 2) == 2) {
                        compression = (int(hdr[0]) << 8) | int(hdr[1]);
                        payloadOffset = imgStart + 2;
                    }
                }
            }
            if (compression == 0 && bits == 8)
                out.composite = sampledRawComposite(path, payloadOffset, rawW, rawH, channels, 1024);
            if (out.composite.isNull()) {
                const qint64 rOff = (doc->imageResourcesSection.offset <= quint64(std::numeric_limits<qint64>::max()))
                    ? qint64(doc->imageResourcesSection.offset) : -1;
                const qint64 rLen = (doc->imageResourcesSection.length <= quint64(std::numeric_limits<qint64>::max()))
                    ? qint64(doc->imageResourcesSection.length) : -1;
                out.composite = embeddedThumbnail(path, rOff, rLen);
            }
            if (!out.composite.isNull()) {
                if (rawW <= quint32(std::numeric_limits<int>::max())
                    && rawH <= quint32(std::numeric_limits<int>::max()))
                    out.canvasSize = QSize(int(rawW), int(rawH));
                out.limitations << QCoreApplication::translate(
                    "PsdLoader", "超大画布（%1×%2）仅提供降采样预览，未整图解码")
                    .arg(rawW).arg(rawH);
                psd::DestroyDocument(doc, &allocator);
                file.Close();
                return out;
            }
        }
        psd::DestroyDocument(doc, &allocator);
        file.Close();
        if (badDims) {
            out.error = QCoreApplication::translate("PsdLoader", "PSD 画布尺寸异常或超出限制");
        } else if (gate.shortMemory) {
            out.error = QCoreApplication::translate(
                "PsdLoader", "PSD 画布（%1×%2）整图解码约需 %3 MB，当前可用内存不足，未整图解码")
                .arg(rawW).arg(rawH).arg(gate.needBytes / (1024ULL * 1024ULL));
        } else {
            out.error = QCoreApplication::translate(
                "PsdLoader", "PSD 画布超出预览尺寸限制（%1×%2），未尝试整图解码")
                .arg(rawW).arg(rawH);
        }
        // 尺寸字段全 0 是头部损坏；尺寸合法只是太大 / 内存不够则是门限拒绝，不是文件坏。
        // 内存不够与尺寸超限也要分开（#76）：TooLarge 让用户去缩图，ShortMemory 让他
        // 关点程序再来，两者的建议完全不同。
        out.errorCategory = badDims ? LoadErrorCategory::Corrupt
                                    : (gate.shortMemory ? LoadErrorCategory::ShortMemory
                                                        : LoadErrorCategory::TooLarge);
        return out;
    }
    if (bits != 8 && bits != 16 && bits != 32) {
        psd::DestroyDocument(doc, &allocator);
        file.Close();
        out.error = QCoreApplication::translate("PsdLoader", "不支持的 PSD 位深（%1 bit）").arg(bits);
        out.errorCategory = LoadErrorCategory::Unsupported;
        return out;
    }
    // psd_sdk ReadImageDataSectionRLE 内部使用 channelSize[256] 栈数组；PSD 规范上限 56 通道。
    if (channels < 3 || channels > 56) {
        psd::DestroyDocument(doc, &allocator);
        file.Close();
        out.error = QCoreApplication::translate("PsdLoader", "不支持的 PSD 通道数（%1）").arg(channels);
        out.errorCategory = LoadErrorCategory::Unsupported;
        return out;
    }
    const int w = int(rawW);
    const int h = int(rawH);
    out.canvasSize = QSize(w, h);
    const int sampleBytes = bits == 8 ? 1 : (bits == 16 ? 2 : 4);
    const bool rgb = (doc->colorMode == psd::colorMode::RGB);
    // 前置隔离：psd_sdk 的 ParseLayerMaskSection 在 ZIP 压缩的层结构上会死循环
    // （实测 psd-zip.psd 挂起 18s+）。直接从 psd_sdk 已解析的 section 偏移读 2 字节压缩字，
    // 既避免整文件 readAll() 也不受 PSB 64 位段长与有符号偏移溢出的影响。
    const qint64 imgStart = (doc->imageDataSection.offset <= uint64_t(std::numeric_limits<qint64>::max()))
        ? qint64(doc->imageDataSection.offset)
        : -1;
    int compression = -1;
    qint64 fileBytes = 0;
    {
        QFile probe(path);
        if (probe.open(QIODevice::ReadOnly)) {
            fileBytes = probe.size();
            if (imgStart >= 0 && imgStart + 2 <= fileBytes && probe.seek(imgStart)) {
                uchar hdr[2] = {};
                if (probe.read(reinterpret_cast<char *>(hdr), 2) == 2) {
                    compression = (int(hdr[0]) << 8) | int(hdr[1]);
                    if (compression == 2 || compression == 3) {
                        out.error = QCoreApplication::translate("PsdLoader", "ZIP 压缩的 PSD 暂不支持（已隔离第三方解析器的挂起路径）");
                        out.errorCategory = LoadErrorCategory::Unsupported;
                        out.limitations << QCoreApplication::translate("PsdLoader", "ZIP / ZIP+Prediction 未接入，文件未修改");
                        psd::DestroyDocument(doc, &allocator);
                        file.Close();
                        return out;
                    }
                }
            }
        }
    }

    if (!rgb)
        out.limitations << QCoreApplication::translate("PsdLoader", "仅 RGB 色彩模式可显示（当前 mode=%1）").arg(int(doc->colorMode));
    if (bits != 8)
        out.limitations << QCoreApplication::translate("PsdLoader", "%1bit 像素已降采样为 8bit 显示").arg(bits);

    // ---- 原始合成预览（Image Data 段 / Section 5）----
    // 派单要求「真实 PSD 整图仍用可用的原始合成预览」：只用 Photoshop 保存的
    // 合成结果，绝不逐层重合成冒充。没有该段就明确报错，不静默降级。
    // 资格判定（只在真有图层段时做）：psd_sdk 不校验这一段的内容，缺段或压缩字段
    // 非法时会在内部留下半初始化结构，随后的 DestroyImageDataSection 直接
    // 0xC0000005（改前基线同样崩）。所以先按字节做闸门，不合格就不进解析器——
    // 不解码，只决定报哪一类。
    // 「没有图层段」的合成图钉文件（layerSectionLen==0，如 shell-ext 的 test-thumb.psd）
    // 维持改前行为：照常解析，避免把既有 chrome_popup 回归用例一起改了。
    const bool layered = (doc->layerMaskInfoSection.length > 0);
    bool abortedCorrupt = false;
    {
        const qint64 after = (imgStart >= 0) ? (fileBytes - imgStart) : -1;
        const qint64 minBytes = (compression == 0)
                                    ? 2 + qint64(w) * h * 3 * sampleBytes   // 未压缩：精确下限
                                    : 2 + qint64(2) * h * 3;               // RLE：每行每通道 2B 计数
        const bool noImageData = layered && after < 2;
        const bool shortImageData = layered && after >= 2 && (compression != 0 && compression != 1
                                                              ? true : after < minBytes);
        if (!rgb) {
            // CMYK / Lab 等模式：不是「没存预览」，是本程序不显示这类模式
            out.error = QCoreApplication::translate("PsdLoader", "仅 RGB 色彩模式可显示（当前 mode=%1）").arg(int(doc->colorMode));
            out.errorCategory = LoadErrorCategory::Unsupported;
        } else if (noImageData) {
            // 段起点后连压缩字都没有：保存 PSD 时没写合成图（Photoshop 关掉「最大兼容」即如此）
            out.error = QCoreApplication::translate("PsdLoader", "缺少可用的原始合成预览（保存 PSD 时请开启「最大兼容」）");
            out.errorCategory = LoadErrorCategory::NoCompatPreview;
        } else if (shortImageData) {
            abortedCorrupt = true;
            out.error = (compression != 0 && compression != 1)
                            ? QCoreApplication::translate("PsdLoader", "图像数据段头无效（压缩方式未知）")
                            : QCoreApplication::translate("PsdLoader", "图像数据不完整（文件可能被截断或写入中断）");
            out.errorCategory = LoadErrorCategory::Corrupt;
        } else {
            psd::ImageDataSection *section = psd::ParseImageDataSection(doc, &file, &allocator);
            if (section && section->imageCount >= 3) {
                const void *p0 = section->images[0].data;
                const void *p1 = section->images[1].data;
                const void *p2 = section->images[2].data;
                const bool hasAlpha = section->imageCount >= 4;
                const void *p3 = hasAlpha ? section->images[3].data : nullptr;
                out.composite = makeImage(w, h, p0, p1, p2, p3, sampleBytes, hasAlpha);
            }
            if (section) {
                psd::DestroyImageDataSection(section, &allocator);
            }
            if (out.composite.isNull()) {
                out.error = QCoreApplication::translate("PsdLoader", "缺少可用的原始合成预览（保存 PSD 时请开启「最大兼容」）");
                // PSD/PSB 专属类别：文件结构解析成功，只是没拿到可用的兼容性预览
                out.errorCategory = LoadErrorCategory::NoCompatPreview;
            }
        }
    }

    if (abortedCorrupt) {
        psd::DestroyDocument(doc, &allocator);
        file.Close();
        return out;
    }

    // ---- 图层树与单层像素 ----
    psd::LayerMaskSection *lms = psd::ParseLayerMaskSection(doc, &file, &allocator);
    if (lms) {
        int nonNormal = 0, masked = 0, noPixel = 0;
        for (unsigned i = 0; i < lms->layerCount; ++i) {
            psd::Layer *L = &lms->layers[i];
            PsdLayer layer;
            const int64_t lw64 = int64_t(L->right) - int64_t(L->left);
            const int64_t lh64 = int64_t(L->bottom) - int64_t(L->top);
            const bool layerDimsOk = (lw64 > 0 && lh64 > 0
                                      && lw64 <= int64_t(kPsdMaxDim) && lh64 <= int64_t(kPsdMaxDim)
                                      && uint64_t(lw64) * uint64_t(lh64) <= kPsdMaxPixels);
            // bounds 是元信息，尺寸合法就必须如实保留：withLayerPixels=false（缩略图/
            // 预读只取元信息）时也要给面板正确的位置与大小，不能因为「本轮不解像素、
            // 内存预检可能不够」就把 bounds 清零。
            const int lw = layerDimsOk ? int(lw64) : 0;
            const int lh = layerDimsOk ? int(lh64) : 0;
            layer.bounds = QRect(int(L->left), int(L->top), lw, lh);
            layer.visible = L->isVisible;
            layer.opacity = int(L->opacity);
            layer.blendKey = fourCC(L->blendModeKey);
            layer.groupStart = (L->type == psd::layerType::OPEN_FOLDER
                                || L->type == psd::layerType::CLOSED_FOLDER);
            layer.groupEnd = (L->type == psd::layerType::SECTION_DIVIDER);

            const QString uni = fromUtf16Name(L->utf16Name);
            const QString ascii = QString::fromUtf8(L->name.c_str());
            layer.name = !uni.isEmpty() ? uni
                       : !ascii.isEmpty() ? ascii
                       : QCoreApplication::translate("PsdLoader", "图层 %1").arg(i + 1);

            // psd_sdk 已建立 parent 链，用它得到分组深度，比 lsct 推导更准
            int depth = 0;
            for (psd::Layer *p = L->parent; p; p = p->parent)
                ++depth;
            layer.groupDepth = depth;

            if (psd::blendMode::KeyToEnum(L->blendModeKey) != psd::blendMode::NORMAL) {
                ++nonNormal;
                layer.limitation = QCoreApplication::translate("PsdLoader", "混合模式 %1 未在简化合成中还原").arg(layer.blendKey);
            }
            if (L->layerMask || L->vectorMask) {
                ++masked;
                layer.limitation += QCoreApplication::translate("PsdLoader", "；蒙版未应用");
            }
            if (L->smartObject)
                layer.limitation += QCoreApplication::translate("PsdLoader", "；智能对象未展开");

            const bool groupMarker = (L->type != psd::layerType::ANY);
            if (groupMarker || lw <= 0 || lh <= 0 || !rgb) {
                layer.previewable = false;
                layer.limitation += groupMarker
                    ? QCoreApplication::translate("PsdLoader", "；分组边界，无可预览像素")
                    : QCoreApplication::translate("PsdLoader", "；无独立像素或色彩模式不支持");
                ++noPixel;
            } else if (withLayerPixels) {
                // 单层像素只有真要 ExtractLayer 才整层落内存，预检也只在这一刻做：
                // 按该层真实的通道口径（planar 通道 + 一张 QImage）估，而不是一刀切 8 B/px，
                // 也不再把「仅取元信息」的调用一起拒掉。
                const unsigned chCount = L->channelCount > 0 ? L->channelCount : 4u;
                const int layerBpp = psdCompositeBytesPerPixel(bits, chCount);
                const DecodeLimits::Gate layerGate = layerDimsOk
                    ? DecodeLimits::evaluate(QSize(lw, lh), layerBpp)
                    : DecodeLimits::Gate{};
                if (layerGate.shortMemory) {
                    layer.previewable = false;
                    layer.limitation += QCoreApplication::translate(
                        "PsdLoader", "；图层像素内存不足，未解码");
                    ++noPixel;
                } else {
                    psd::ExtractLayer(doc, &file, &allocator, L);
                    const void *r = nullptr, *g = nullptr, *b = nullptr, *a = nullptr;
                    for (unsigned c = 0; c < L->channelCount; ++c) {
                        const psd::Channel &ch = L->channels[c];
                        switch (ch.type) {
                        case psd::channelType::R: r = ch.data; break;
                        case psd::channelType::G: g = ch.data; break;
                        case psd::channelType::B: b = ch.data; break;
                        case psd::channelType::TRANSPARENCY_MASK: a = ch.data; break;
                        default: break;
                        }
                    }
                    if (r && g && b)
                        layer.image = makeImage(lw, lh, r, g, b, a, sampleBytes, a != nullptr);
                    if (layer.image.isNull()) {
                        layer.previewable = false;
                        layer.limitation += QCoreApplication::translate("PsdLoader", "；图层像素解码失败");
                        ++noPixel;
                    }
                }
            } else {
                layer.previewable = false;   // 仅取元信息，单层预览不可用
            }
            out.layers.append(layer);
        }
        if (nonNormal)
            out.limitations << QCoreApplication::translate("PsdLoader", "%1 个图层为非 normal 混合，简化合成不还原").arg(nonNormal);
        if (masked)
            out.limitations << QCoreApplication::translate("PsdLoader", "%1 个图层带蒙版，简化合成不应用").arg(masked);
        if (noPixel)
            out.limitations << QCoreApplication::translate("PsdLoader", "%1 个图层无独立像素（分组边界 / 调整层）").arg(noPixel);
        psd::DestroyLayerMaskSection(lms, &allocator);
    }
    psd::DestroyDocument(doc, &allocator);
    file.Close();
    return out;
}

// 与 load() 的画布门限保持一致：超大画布（如刚才的降采样预览）绝不在这里
// 申请整幅 QImage，否则 69536×22230 会一次要 6GB+ 内存。
static bool canvasWithinLimits(const QSize &size)
{
    if (size.isEmpty()) return false;
    // #76：统一走 DecodeLimits；bpp 按 8bit RGBA 合成（4 通道 × 1B + QImage 4B）。
    const DecodeLimits::Gate gate =
        DecodeLimits::evaluate(size, psdCompositeBytesPerPixel(8, 4));
    return !gate.tooLarge && !gate.shortMemory;
}

QImage compositeFromVisible(const PsdDocument &doc, const QVector<bool> &visible)
{
    if (!canvasWithinLimits(doc.canvasSize)) return {};
    QImage out(doc.canvasSize, QImage::Format_ARGB32);
    if (out.isNull()) return {};
    out.fill(Qt::transparent);
    QPainter p(&out);
    // psd_sdk 的 layer 顺序为「底层在前」（实测 [0]=背景、[N-1]=最顶），
    // 因此按正序从底往上绘制；面板显示时再倒序成文档顺序。
    for (int i = 0; i < doc.layers.size(); ++i) {
        const PsdLayer &L = doc.layers.at(i);
        if (!L.previewable || L.image.isNull()) continue;
        if (i < visible.size() && !visible.at(i)) continue;
        p.setOpacity(qreal(L.opacity) / 255.0);
        p.drawImage(L.bounds.topLeft(), L.image);
    }
    p.end();
    return out;
}

QImage layerOnCanvas(const PsdDocument &doc, int index)
{
    if (!canvasWithinLimits(doc.canvasSize) || index < 0 || index >= doc.layers.size()) return {};
    QImage out(doc.canvasSize, QImage::Format_ARGB32);
    if (out.isNull()) return {};
    out.fill(Qt::transparent);
    const PsdLayer &L = doc.layers.at(index);
    if (L.previewable && !L.image.isNull()) {
        QPainter p(&out);
        p.drawImage(L.bounds.topLeft(), L.image);
        p.end();
    }
    return out;
}

} // namespace PsdLoader
