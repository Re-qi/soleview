#include "RawImageLoader.h"
#include <QCoreApplication>

#include "ToneMap.h"

#ifdef HAS_LIBRAW
#include <libraw/libraw.h>
#endif

#include "DecodeLimits.h"

#include <QBuffer>
#include <QByteArray>
#include <QColorSpace>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QStringList>
#include <QTransform>

#include <climits>
#include <cmath>

#ifdef HAS_LIBRAW
namespace {

// #76：RAW 门限不再各自硬编码 30000 / 1 亿像素。尺寸走 DecodeLimits，
// 内存按 libraw 输出口径估：16bit RGB 6 B/px + 落地 QImage 3~4 B/px。
constexpr int kRawMaxDim = DecodeLimits::kMaxDim;
constexpr quint64 kRawMaxPixels = DecodeLimits::kMaxPixels;
static_assert(kRawMaxDim == DecodeLimits::kMaxDim, "RAW 单边门限必须与全局一致");
static_assert(kRawMaxPixels == DecodeLimits::kMaxPixels, "RAW 总像素门限必须与全局一致");

int rawBytesPerPixel(int colors, unsigned bits)
{
    if (colors <= 0 || (bits != 8 && bits != 16)) return 4;
    return colors * int(bits / 8) + 4;
}

int openRawFile(LibRaw &raw, const QString &path)
{
    const QString absPath = QFileInfo(path).absoluteFilePath();
#ifdef Q_OS_WIN
    const std::wstring wpath = absPath.toStdWString();
    return raw.open_file(wpath.c_str());
#else
    const QByteArray local = absPath.toLocal8Bit();
    return raw.open_file(local.constData());
#endif
}

// 内嵌预览（BITMAP 型）转 QImage：8bit 直接拷贝，16bit 按 >>8 落 8bit。
// 预览是 libraw 已经处理好的图，不再走 ToneMap（那是全图 HDR 路径的事）。
QImage thumbBitmapToQImage(const libraw_processed_image_t *t)
{
    if (!t || !t->data) {
        return QImage();
    }
    const int w = t->width;
    const int h = t->height;
    const int colors = t->colors;
    const DecodeLimits::Gate gate = (w > 0 && h > 0)
        ? DecodeLimits::evaluate(QSize(w, h), rawBytesPerPixel(colors, t->bits))
        : DecodeLimits::Gate{};
    if (w <= 0 || h <= 0 || gate.tooLarge || gate.shortMemory
        || (colors != 1 && colors != 3 && colors != 4)
        || (t->bits != 8 && t->bits != 16)) {
        return QImage();
    }
    const quint64 requiredBytes = quint64(w) * quint64(h) * quint64(colors) * quint64(t->bits / 8);
    if (quint64(t->data_size) < requiredBytes) {
        return QImage();
    }
    if (t->bits == 8) {
        const QImage::Format fmt = (colors == 1) ? QImage::Format_Grayscale8
                                 : (colors == 4) ? QImage::Format_RGBA8888
                                                 : QImage::Format_RGB888;
        return QImage(t->data, w, h, w * colors, fmt).copy();
    }
    if (t->bits == 16) {
        const QImage::Format fmt = (colors == 1) ? QImage::Format_Grayscale8 : QImage::Format_RGB888;
        QImage img(w, h, fmt);
        if (img.isNull()) {
            return QImage();
        }
        const ushort *src = reinterpret_cast<const ushort *>(t->data);
        for (int y = 0; y < h; ++y) {
            uchar *line = img.scanLine(y);
            const ushort *row = src + static_cast<size_t>(y) * w * colors;
            if (colors == 1) {
                for (int x = 0; x < w; ++x) {
                    line[x] = static_cast<uchar>(row[x] >> 8);
                }
            } else {
                for (int x = 0; x < w; ++x) {
                    line[x * 3 + 0] = static_cast<uchar>(row[x * colors + 0] >> 8);
                    line[x * 3 + 1] = static_cast<uchar>(row[x * colors + 1] >> 8);
                    line[x * 3 + 2] = static_cast<uchar>(row[x * colors + 2] >> 8);
                }
            }
        }
        return img;
    }
    return QImage();
}

// HDR 开启时的 16bit→8bit：按 rec709 抽亮度、99.5% 分位白点 + ACES 曲线查表，
// 替代默认的 >>8 线性截断（高光保留细节，防止整体发灰）。
QImage toneMap16ToRgb888(const ushort *src, int w, int h, int srcChannels)
{
    const int step = qMax(1, int(std::sqrt(double(w) * h / 400000.0)));
    QVector<quint32> samples;
    samples.reserve((w / step + 1) * (h / step + 1));
    for (int y = 0; y < h; y += step) {
        const ushort *row = src + static_cast<size_t>(y) * w * srcChannels;
        for (int x = 0; x < w; x += step) {
            const quint32 r = row[x * srcChannels + 0];
            const quint32 g = row[x * srcChannels + 1];
            const quint32 b = row[x * srcChannels + 2];
            samples.append((2126 * r + 7152 * g + 722 * b) / 10000);
        }
    }
    const ToneMap::Curve16 curve = ToneMap::buildCurve16(samples);

    QImage img(w, h, QImage::Format_RGB888);
    if (img.isNull()) {
        return QImage();
    }
    for (int y = 0; y < h; ++y) {
        const ushort *row = src + static_cast<size_t>(y) * w * srcChannels;
        uchar *line = img.scanLine(y);
        for (int x = 0; x < w; ++x) {
            line[x * 3 + 0] = curve.map[row[x * srcChannels + 0]];
            line[x * 3 + 1] = curve.map[row[x * srcChannels + 1]];
            line[x * 3 + 2] = curve.map[row[x * srcChannels + 2]];
        }
    }
    return img;
}

int rawProgressCallback(void *data, enum LibRaw_progress, int, int)
{
    const auto *fn = static_cast<const std::function<bool()> *>(data);
    return (fn && *fn && (*fn)()) ? 1 : 0;
}

} // namespace

namespace {

// 读 TIFF 头里 IFD0 的 Orientation(0x0112) 原始值，容忍非标值（如 Kodak DCS 的 9）。
// RAW 绝大多数是 TIFF 容器（NEF/CR2/DNG/ARW/DCS），文件头即 TIFF 块；不是 TIFF 或
// 读不到就返回 0（未知）。返回 1..8 为 EXIF 标准方向，9 为 Kodak DCS 非标值。
int readTiffOrientation(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return 0;
    }
    const QByteArray hdr = f.read(8);
    if (hdr.size() < 8) {
        return 0;
    }
    bool le;
    if (hdr[0] == 'I' && hdr[1] == 'I') {
        le = true;
    } else if (hdr[0] == 'M' && hdr[1] == 'M') {
        le = false;
    } else {
        return 0;   // 不是 TIFF 头
    }
    auto rd16 = [&](const char *p) -> quint16 {
        const uchar *b = reinterpret_cast<const uchar *>(p);
        return le ? quint16(b[0] | (b[1] << 8)) : quint16((b[0] << 8) | b[1]);
    };
    auto rd32 = [&](const char *p) -> quint32 {
        const uchar *b = reinterpret_cast<const uchar *>(p);
        return le ? quint32(b[0] | (b[1] << 8) | (b[2] << 16) | (quint32(b[3]) << 24))
                  : quint32((quint32(b[0]) << 24) | (quint32(b[1]) << 16)
                            | (quint32(b[2]) << 8) | b[3]);
    };
    if (rd16(hdr.constData() + 2) != 42) {
        return 0;
    }
    const quint32 ifd0 = rd32(hdr.constData() + 4);
    if (ifd0 < 8 || !f.seek(qint64(ifd0))) {
        return 0;
    }
    const QByteArray cnt = f.read(2);
    if (cnt.size() < 2) {
        return 0;
    }
    const quint16 count = rd16(cnt.constData());
    if (count == 0 || count > 4096) {
        return 0;   // 异常条目数，别硬读
    }
    const QByteArray entries = f.read(int(count) * 12);
    if (entries.size() < int(count) * 12) {
        return 0;
    }
    for (quint16 i = 0; i < count; ++i) {
        const char *e = entries.constData() + int(i) * 12;
        if (rd16(e) != 0x0112) {
            continue;
        }
        const quint16 type = rd16(e + 2);
        if (type == 3) {
            return int(rd16(e + 8));   // SHORT，值内联在 value 字段
        }
        if (type == 4) {
            return int(rd32(e + 8));   // LONG
        }
    }
    return 0;
}

// 按 EXIF Orientation 翻到正确显示方向。相机只会产生 1/3/6/8 四种物理方向，9 是
// Kodak DCS 的非标值、等同 8；镜像类（2/4/5/7）相机不产生，未知/无效一律不翻，避免瞎转。
QImage applyExifOrientation(const QImage &img, int orientation)
{
    if (img.isNull()) {
        return img;
    }
    switch (orientation) {
    case 3: return img.transformed(QTransform().rotate(180));
    case 6: return img.transformed(QTransform().rotate(90));   // 顺时针 90°
    case 8:
    case 9: return img.transformed(QTransform().rotate(270));  // 逆时针 90°
    default: return img;
    }
}

} // namespace

// #101：压缩版哈苏 3FR/FFF。IFD0 只有未压缩内嵌预览（H6D-100c 为 1288×966），
// 真正 RAW 主图在 SubIFD（12000×8816，Compression=7 JPEG 条带）。LibRaw 0.22 的
// open_file 对这类容器直接返回 -2，Qt tiff 插件则只读出 IFD0 预览。
// 只看头标签、不碰像素；后缀不是 fff/3fr 或厂商不是 Hasselblad 一律 false。
bool isCompressedHasselbladRaw(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix != QLatin1String("fff") && suffix != QLatin1String("3fr")) {
        return false;
    }
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray hdr = f.read(8);
    if (hdr.size() < 8) {
        return false;
    }
    bool le;
    if (hdr[0] == 'I' && hdr[1] == 'I') {
        le = true;
    } else if (hdr[0] == 'M' && hdr[1] == 'M') {
        le = false;
    } else {
        return false;
    }
    const auto u16 = [le](const char *p) -> quint32 {
        const uchar *b = reinterpret_cast<const uchar *>(p);
        return le ? quint32(b[0] | (b[1] << 8)) : quint32((b[0] << 8) | b[1]);
    };
    const auto u32 = [le](const char *p) -> quint32 {
        const uchar *b = reinterpret_cast<const uchar *>(p);
        return le ? quint32(b[0] | (b[1] << 8) | (b[2] << 16) | (quint32(b[3]) << 24))
                  : quint32((quint32(b[0]) << 24) | (quint32(b[1]) << 16)
                            | (quint32(b[2]) << 8) | b[3]);
    };
    if (u16(hdr.constData() + 2) != 42) {
        return false;
    }
    QVector<quint32> pending;
    pending.append(u32(hdr.constData() + 4));
    bool sawHasselblad = false;
    bool compressedMain = false;
    qint64 previewArea = 0;
    int guard = 0;
    while (!pending.isEmpty() && guard++ < 16 && !compressedMain) {
        const quint32 off = pending.takeFirst();
        if (off < 8 || !f.seek(qint64(off))) {
            continue;
        }
        const QByteArray cntB = f.read(2);
        if (cntB.size() < 2) {
            continue;
        }
        const quint16 count = quint16(u16(cntB.constData()));
        if (count == 0 || count > 512) {
            continue;   // 异常条目数，别硬读
        }
        const QByteArray ents = f.read(int(count) * 12);
        if (ents.size() < int(count) * 12) {
            continue;
        }
        const QByteArray nxtB = f.read(4);
        const quint32 next = nxtB.size() == 4 ? u32(nxtB.constData()) : 0;
        int w = 0, h = 0, comp = -1;
        for (int i = 0; i < int(count); ++i) {
            const char *e = ents.constData() + i * 12;
            const quint16 tag = quint16(u16(e));
            const quint16 type = quint16(u16(e + 2));
            const quint32 n = u32(e + 4);
            // 取数组首值（SHORT/LONG）：内联不够 4 字节时按偏移读。
            auto firstValue = [&]() -> quint32 {
                const int unitBytes = type == 3 ? 2 : (type == 4 ? 4 : 0);
                if (unitBytes == 0 || n == 0) {
                    return 0;
                }
                if (int(n) * unitBytes <= 4) {
                    return type == 3 ? u16(e + 8) : u32(e + 8);
                }
                const qint64 cur = f.pos();
                const QByteArray v = f.seek(qint64(u32(e + 8))) ? f.read(4) : QByteArray();
                f.seek(cur);
                if (v.size() < 4) {
                    return 0;
                }
                return type == 3 ? u16(v.constData()) : u32(v.constData());
            };
            if (tag == 256) {
                w = int(firstValue());
            } else if (tag == 257) {
                h = int(firstValue());
            } else if (tag == 259) {
                comp = int(firstValue());
            } else if (tag == 330 && type == 4) {
                if (int(n) * 4 <= 4) {
                    pending.append(u32(e + 8));
                } else {
                    const qint64 cur = f.pos();
                    const QByteArray arr = f.seek(qint64(u32(e + 8)))
                                               ? f.read(int(qMin<quint32>(n, 16)) * 4)
                                               : QByteArray();
                    f.seek(cur);
                    for (int k = 0; k + 4 <= arr.size(); k += 4) {
                        pending.append(u32(arr.constData() + k));
                    }
                }
            } else if (tag == 271 && type == 2) {
                QByteArray name;
                if (n <= 4) {
                    name = QByteArray(e + 8, int(n));
                } else {
                    const qint64 cur = f.pos();
                    if (f.seek(qint64(u32(e + 8)))) {
                        name = f.read(int(qMin<quint32>(n, 32)));
                    }
                    f.seek(cur);
                }
                if (QString::fromLatin1(name).contains(QLatin1String("hasselblad"),
                                                       Qt::CaseInsensitive)) {
                    sawHasselblad = true;
                }
            }
        }
        if (w > 0 && h > 0) {
            const qint64 area = qint64(w) * qint64(h);
            if (previewArea == 0) {
                previewArea = area;
            } else if (comp == 7 && area > previewArea * 2) {
                compressedMain = true;   // 全尺寸主图是 JPEG 压缩条带
            }
        }
        if (next != 0) {
            pending.append(next);
        }
    }
    return sawHasselblad && compressedMain;
}

bool hasValidCameraWb(const float camMul[4])
{
    if (camMul == nullptr) {
        return false;
    }
    // 只检查 R/G/B 三通道：Fuji RAF 第 4 通道常为 0，属于正常情况，不据此回退。
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(camMul[i]) || camMul[i] <= 0.0f) {
            return false;
        }
    }
    return true;
}

QImage normalizeRawThumbnailColorSpace(const QImage &img)
{
    if (img.isNull()) {
        return img;
    }
    const QColorSpace cs = img.colorSpace();
    if (!cs.isValid() || cs == QColorSpace::SRgb) {
        return img;   // 隐式共享，不复制像素
    }
    // AdobeRGB / Display P3 等内嵌预览统一落回 sRGB；必须在 worker 线程做完，
    // GUI 侧只拿显示就绪帧（不把 DisplayFrame::prepare 塞进 finishPreview）。
    QImage out = img;
    out.convertToColorSpace(QColorSpace::SRgb);
    return out;
}

bool isTiffContainerRawPreview(const QString &path, const QSize &decodedSize)
{
    if (decodedSize.width() <= 0 || decodedSize.height() <= 0) {
        return false;
    }
    // Stage 1：.tif/.tiff（绝不把 tif/tiff 加进 rawFileExtensions()）走尺寸启发式；
    // .fff/.3fr 本身就是哈苏 RAW 容器（#101），不用短边过滤，交给 Stage 2 实证。
    const QFileInfo fi(path);
    const QString suffix = fi.suffix().toLower();
    const bool tiffSuffix = suffix == QLatin1String("tif")
                            || suffix == QLatin1String("tiff");
    const bool hasselbladSuffix = suffix == QLatin1String("fff")
                                  || suffix == QLatin1String("3fr");
    if (!tiffSuffix && !hasselbladSuffix) {
        return false;
    }
    if (fi.size() <= 1024 * 1024) {
        return false;
    }
    // 实测 5 个 TIFF 容器样本：Kodak 内嵌预览短边 128/104，Nikon D800 全幅
    // TIFF 短边 2456/3680/4912；512 把所有样本泾渭分开。哈苏预览 966×1288
    // 短边超 512，按 RAW 后缀跳过这条，靠 Stage 2 的 LibRaw 正验证兜底。
    if (tiffSuffix && qMin(decodedSize.width(), decodedSize.height()) > 512) {
        return false;
    }
#ifndef HAS_LIBRAW
    return false;
#else
    // Stage 2：轻量 open_file（只跑 identify，不 unpack/dcraw_process）做实证。
    LibRaw raw;
    if (openRawFile(raw, path) != LIBRAW_SUCCESS) {
        raw.recycle();
        return false;
    }
    const libraw_iparams_t &idata = raw.imgdata.idata;
    const libraw_image_sizes_t &sizes = raw.imgdata.sizes;
    // 必须在 recycle() 之前把需要的字段拷出来。
    const QString make = QString::fromLatin1(idata.make);
    const QString model = QString::fromLatin1(idata.model);
    const unsigned filters = idata.filters;
    const unsigned isFoveon = idata.is_foveon;
    const unsigned dngVersion = idata.dng_version;
    const int fullW = qMax(int(sizes.iwidth), int(sizes.raw_width));
    const int fullH = qMax(int(sizes.iheight), int(sizes.raw_height));
    raw.recycle();

    // 正验证：必须被 LibRaw 识别为相机 RAW 容器。普通 TIFF / 多页 TIFF /
    // 平铺 TIFF / 巨幅 TIFF 的 make/model 为空且无传感器阵列，必在此被挡下。
    if (make.isEmpty() || model.isEmpty()
        || (filters == 0 && isFoveon == 0 && dngVersion == 0)
        || fullW <= 0 || fullH <= 0) {
        return false;
    }
    const int fullLong = qMax(fullW, fullH);
    const int fullShort = qMin(fullW, fullH);
    const int decLong = qMax(decodedSize.width(), decodedSize.height());
    const int decShort = qMin(decodedSize.width(), decodedSize.height());
    const double scale = qMin(double(fullLong) / double(decLong),
                              double(fullShort) / double(decShort));
    return scale > 1.5;
#endif
}

QImage loadRawImage(const QString &path, QString *errorOut, bool toneMapSdr,
                    const std::function<bool()> &isCancelled,
                    LoadErrorCategory *categoryOut)
{
    if (isCancelled && isCancelled()) {
        return QImage();
    }
    LibRaw raw;
    // 强制使用机身白平衡（As-Shot WB）与 sRGB 输出色彩空间：LibRaw 默认
    // use_camera_wb=0 会退回传感器日光矩阵，导致富士 RAF 等机种严重偏绿/偏色，
    // 且全图落地时与内嵌缩略图发生明显色差跳变。
    raw.imgdata.params.use_camera_wb = 1;
    raw.imgdata.params.use_auto_wb = 0;
    raw.imgdata.params.output_color = 1;   // 1 = sRGB
    // 输出固定 8bit：绝不设 16 —— 16bit 会撑破 DecodeLimits 的 7 B/px 预算，
    // 且会触发 toneMap16ToRgb888 的 ACES 曲线（SDR RAW 不该走 HDR tone map）。
    raw.imgdata.params.output_bps = 8;
    raw.imgdata.params.highlight = 2;      // blend，保高光细节
    raw.imgdata.params.half_size = 0;      // 全尺寸，不降采样
    // A/B 实测（11 个真实机种，内嵌 JPEG 预览 vs 全解码 luma/通道平衡）：
    // |Δluma| 均值 nb0=24.28 / nb1=61.73（g45）、nb0=22.78 / nb1=50.46（g24）；
    // nb1 还把暗样本（Fuji X-E2 预览 luma=68.3）压到 14.1/24.1，nb0 为 52.6/66.7。
    raw.imgdata.params.no_auto_bright = 0;
    // gamm={1/2.4,12.92}（sRGB 标准曲线）比 {0.45,4.5} 的 |Δluma| 均值
    // 22.78 vs 24.28，且 X-E2 / Kodak DCS560C 分别 1.58 / 0.03（g45: 15.75 / 13.04）。
    raw.imgdata.params.gamm[0] = 1.0 / 2.4;
    raw.imgdata.params.gamm[1] = 12.92;
    if (isCancelled) {
        raw.set_progress_handler(rawProgressCallback,
                                 const_cast<std::function<bool()> *>(&isCancelled));
    }
    if (openRawFile(raw, path) != LIBRAW_SUCCESS) {
        // #101：压缩版哈苏 3FR/FFF 是「文件没坏但开源解码器解不了」，要能给出
        // 可行动的提示（仅预览 / 用 Phocus 导出），不能退化成「文件可能已损坏」。
        const bool compressedHasselblad = isCompressedHasselbladRaw(path);
        if (categoryOut && compressedHasselblad) {
            *categoryOut = LoadErrorCategory::CompressedRaw;
        }
        if (errorOut && !(isCancelled && isCancelled())) {
            *errorOut = compressedHasselblad
                            ? QCoreApplication::translate(
                                  "RawImageLoader",
                                  "压缩格式哈苏 RAW（3FR/FFF），开源解码器不支持全尺寸解码")
                            : QCoreApplication::translate("RawImageLoader", "libraw 打开失败");
        }
        raw.recycle();
        return QImage();
    }
    // 机身有效画幅（DefaultCrop）裁切：Sony A7 IV 等 Lossless ARW 按 512×512 分块
    // 存储，传感器区 7168×5120 里只有 7008×4672 是真实成像区，其余是黑边
    // （实测右侧 127px、底边 431px 纯黑）。不裁就会在右侧/底边露出大黑边。
    // 必须在 unpack/dcraw_process 之前设 cropbox（raw2image 阶段生效）。
    {
        const libraw_image_sizes_t &sz = raw.imgdata.sizes;
        // LibRaw 0.21 起改成 raw_inset_crops[2]（带 aspect），0.21 之前是单个
        // raw_inset_crop。Debian 11 / Ubuntu 22.04 这类发行版仍是 0.20，
        // 直接按版本分支取第一个 crop。
#if LIBRAW_VERSION >= 0x00150000
        const libraw_raw_inset_crop_t &inset = sz.raw_inset_crops[0];
#else
        const libraw_raw_inset_crop_t &inset = sz.raw_inset_crop;
#endif
        unsigned cb[4] = {0, 0, 0, 0};
        if (computeRawInsetCropbox(int(sz.raw_width), int(sz.raw_height),
                                   int(sz.left_margin), int(sz.top_margin),
                                   int(sz.width), int(sz.height), int(inset.cleft),
                                   int(inset.ctop), int(inset.cwidth),
                                   int(inset.cheight), cb)) {
            raw.imgdata.params.cropbox[0] = cb[0];
            raw.imgdata.params.cropbox[1] = cb[1];
            raw.imgdata.params.cropbox[2] = cb[2];
            raw.imgdata.params.cropbox[3] = cb[3];
        }
    }
    if (raw.unpack() != LIBRAW_SUCCESS) {
        if (errorOut && !(isCancelled && isCancelled())) {
            *errorOut = QCoreApplication::translate("RawImageLoader", "libraw 解包失败");
        }
        raw.recycle();
        return QImage();
    }
    // 安全回退必须严格放在 unpack() 之后：cam_mul 只有解包后才可靠。
    // 极少数机型（如 Kodak DCS460D）cam_mul=[0,1,0,0]，此时 use_camera_wb
    // 会产生异常增益；改用 auto_wb。Fuji X-T1/X-E2 的 [541,302,540,0] 等
    // 第 4 通道为 0 的正常样本不会触发（只检查 0..2）。
    if (raw.imgdata.params.use_camera_wb
        && !hasValidCameraWb(raw.imgdata.color.cam_mul)) {
        raw.imgdata.params.use_camera_wb = 0;
        raw.imgdata.params.use_auto_wb = 1;
    }
    if (raw.dcraw_process() != LIBRAW_SUCCESS) {
        if (errorOut && !(isCancelled && isCancelled())) {
            *errorOut = QCoreApplication::translate("RawImageLoader", "libraw 处理失败");
        }
        raw.recycle();
        return QImage();
    }
    if (isCancelled && isCancelled()) {
        raw.recycle();
        return QImage();
    }

    int err = 0;
    libraw_processed_image_t *proc = raw.dcraw_make_mem_image(&err);
    if (proc == nullptr || err != LIBRAW_SUCCESS) {
        if (proc) {
            LibRaw::dcraw_clear_mem(proc);
        }
        if (errorOut) *errorOut = QCoreApplication::translate("RawImageLoader", "libraw 内存图像生成失败");
        raw.recycle();
        return QImage();
    }

    QImage img;
    const int w = proc->width;
    const int h = proc->height;
    const int colors = proc->colors; // 1 = Gray, 3 = RGB, 4 = RGBA
    const unsigned int bits = proc->bits; // 8 或 16
    const quint64 requiredBytes = (w > 0 && h > 0 && colors > 0 && (bits == 8 || bits == 16))
        ? quint64(w) * quint64(h) * quint64(colors) * quint64(bits / 8)
        : 0;

    // #76：尺寸与内存统一走 DecodeLimits；bpp 按 libraw 输出 + QImage 实际峰值。
    const DecodeLimits::Gate gate = (w > 0 && h > 0)
        ? DecodeLimits::evaluate(QSize(w, h), rawBytesPerPixel(colors, bits))
        : DecodeLimits::Gate{};
    if (w <= 0 || h <= 0 || gate.tooLarge || gate.shortMemory
        || (colors != 1 && colors != 3 && colors != 4)
        || (bits != 8 && bits != 16)
        || quint64(proc->data_size) < requiredBytes) {
        if (errorOut) {
            if (gate.shortMemory) {
                *errorOut = QCoreApplication::translate(
                    "RawImageLoader", "RAW 图像约需 %1 MB，当前可用内存不足")
                    .arg(gate.needBytes / (1024ULL * 1024ULL));
            } else {
                *errorOut = QCoreApplication::translate(
                    "RawImageLoader", "不支持的 RAW 图像参数（colors=%1, bits=%2）").arg(colors).arg(bits);
            }
        }
    } else if (bits == 8) {
        const QImage::Format fmt = (colors == 1) ? QImage::Format_Grayscale8
                                 : (colors == 4) ? QImage::Format_RGBA8888
                                                 : QImage::Format_RGB888;
        img = QImage(proc->data, w, h, w * colors, fmt).copy();
    } else if (bits == 16) {
        if (colors == 1) {
            img = QImage(w, h, QImage::Format_Grayscale8);
            if (!img.isNull()) {
                const ushort *src = reinterpret_cast<const ushort *>(proc->data);
                for (int y = 0; y < h; ++y) {
                    uchar *line = img.scanLine(y);
                    const ushort *row = src + static_cast<size_t>(y) * w;
                    for (int x = 0; x < w; ++x) {
                        line[x] = static_cast<uchar>(row[x] >> 8);
                    }
                }
            }
        } else if (toneMapSdr) {
            img = toneMap16ToRgb888(reinterpret_cast<const ushort *>(proc->data),
                                    w, h, colors);
        } else {
            // 16 位转 8 位 RGB 显示
            img = QImage(w, h, QImage::Format_RGB888);
            if (!img.isNull()) {
                const ushort *src = reinterpret_cast<const ushort *>(proc->data);
                const int srcChannels = colors;
                for (int y = 0; y < h; ++y) {
                    uchar *line = img.scanLine(y);
                    const ushort *row = src + static_cast<size_t>(y) * w * srcChannels;
                    for (int x = 0; x < w; ++x) {
                        line[x * 3 + 0] = static_cast<uchar>(row[x * srcChannels + 0] >> 8);
                        line[x * 3 + 1] = static_cast<uchar>(row[x * srcChannels + 1] >> 8);
                        line[x * 3 + 2] = static_cast<uchar>(row[x * srcChannels + 2] >> 8);
                    }
                }
            }
        }
    }

    // 方向补翻：libraw 对个别机型的非标 Orientation（Kodak DCS 的 9）不认，
    // sizes.flip 仍为 0、dcraw_process 没翻，解码结果横置。flip!=0 表示 libraw
    // 已在内部翻过，这里绝不重复翻；只有 flip==0 时按 TIFF Orientation 自己补。
    if (!img.isNull() && raw.imgdata.sizes.flip == 0) {
        img = applyExifOrientation(img, readTiffOrientation(path));
    }

    LibRaw::dcraw_clear_mem(proc);
    raw.recycle();
    return img;
}
#else
QImage loadRawImage(const QString &, QString *errorOut, bool,
                    const std::function<bool()> &, LoadErrorCategory *)
{
    if (errorOut) *errorOut = QCoreApplication::translate("RawImageLoader", "当前构建未启用 libraw，无法解码 RAW");
    return QImage();
}
#endif

// 机身有效画幅 → params.cropbox 的换算与守卫（纯函数，无 libraw 依赖）。
// 放在 #ifdef 之外：单测在未启用 libraw 的构建里也必须能直接覆盖坐标换算。
// 与 HAS_LIBRAW 分支内的 decideRawInsetCrop 保持同一套口径。
bool computeRawInsetCropbox(int rawWidth, int rawHeight, int leftMargin, int topMargin,
                            int activeWidth, int activeHeight, int cleft, int ctop,
                            int cwidth, int cheight, unsigned cropbox[4])
{
    const auto reject = [&]() {
        if (cropbox) {
            cropbox[0] = cropbox[1] = cropbox[2] = cropbox[3] = 0;
        }
        return false;
    };
    // 1. inset 本身必须合法。
    if (cwidth <= 0 || cheight <= 0 || rawWidth <= 0 || rawHeight <= 0
        || activeWidth <= 0 || activeHeight <= 0
        || leftMargin < 0 || topMargin < 0) {
        return reject();
    }
    // 2. inset 必须完整落在传感器原始区内（raw 坐标系，含 margin）。
    if (cleft < 0 || ctop < 0
        || cleft + cwidth > rawWidth || ctop + cheight > rawHeight) {
        return reject();
    }
    // 3. inset 必须落在**有效活动区**内（活动区 = raw 去掉 margin）。
    if (cleft < leftMargin || ctop < topMargin
        || cleft + cwidth > leftMargin + activeWidth
        || ctop + cheight > topMargin + activeHeight) {
        return reject();
    }
    // 4. 只有确实小于活动区才裁；全幅 crop 一律不动（严防误裁正常相机 RAW）。
    if (cwidth >= activeWidth && cheight >= activeHeight) {
        return reject();
    }
    if (cropbox) {
        cropbox[0] = static_cast<unsigned>(cleft - leftMargin);
        cropbox[1] = static_cast<unsigned>(ctop - topMargin);
        cropbox[2] = static_cast<unsigned>(cwidth);
        cropbox[3] = static_cast<unsigned>(cheight);
    }
    return true;
}

const QStringList &rawFileExtensions()
{
    static const QStringList kRawExts = {
        QStringLiteral("dng"), QStringLiteral("nef"), QStringLiteral("cr2"),
        QStringLiteral("cr3"), QStringLiteral("crw"), QStringLiteral("arw"),
        QStringLiteral("sr2"), QStringLiteral("srf"), QStringLiteral("srw"),
        QStringLiteral("rw2"), QStringLiteral("orf"), QStringLiteral("raf"),
        QStringLiteral("pef"), QStringLiteral("raw"), QStringLiteral("nrw"),
        QStringLiteral("3fr"), QStringLiteral("fff"), QStringLiteral("iiq"),
        QStringLiteral("rwl"), QStringLiteral("x3f"), QStringLiteral("mrw"),
        QStringLiteral("dcr"), QStringLiteral("kdc"), QStringLiteral("erf"),
        QStringLiteral("mef"), QStringLiteral("mos"), QStringLiteral("k25"),
        QStringLiteral("mdc"), QStringLiteral("ptx"), QStringLiteral("pxn"),
        QStringLiteral("bay"), QStringLiteral("cap"), QStringLiteral("dcs"),
        QStringLiteral("drf"), QStringLiteral("eip"), QStringLiteral("gpr"),
        QStringLiteral("rwz"), QStringLiteral("sti"), QStringLiteral("ari")
    };
    return kRawExts;
}

bool isRawFilePath(const QString &path)
{
    return rawFileExtensions().contains(QFileInfo(path).suffix().toLower());
}

QImage loadRawThumbnail(const QString &path)
{
#ifdef HAS_LIBRAW
    LibRaw raw;
    if (openRawFile(raw, path) != LIBRAW_SUCCESS) {
        return QImage();
    }
    QImage img;
    // unpack_thumb 只解内嵌预览，不跑 dcraw_process；没有预览的机背/小机 RAW
    // 会失败，调用方回落全尺寸解码。
    if (raw.unpack_thumb() == LIBRAW_SUCCESS) {
        int err = 0;
        libraw_processed_image_t *thumb = raw.dcraw_make_mem_thumb(&err);
        if (thumb != nullptr) {
            if (err == LIBRAW_SUCCESS) {
                if (thumb->type == LIBRAW_IMAGE_JPEG) {
                    if (thumb->data_size > 0 && thumb->data_size <= quint32(INT_MAX)) {
                        QByteArray jpegBytes = QByteArray::fromRawData(
                            reinterpret_cast<const char *>(thumb->data),
                            static_cast<int>(thumb->data_size));
                        QBuffer buf(&jpegBytes);
                        buf.open(QIODevice::ReadOnly);
                        QImageReader reader(&buf, "jpg");
                        reader.setAutoTransform(true);
                        img = reader.read();
                        if (img.isNull()) {
                            img.loadFromData(reinterpret_cast<const uchar *>(thumb->data),
                                             static_cast<int>(thumb->data_size), "JPG");
                        }
                    }
                } else if (thumb->type == LIBRAW_IMAGE_BITMAP) {
                    img = thumbBitmapToQImage(thumb);
                }
            }
            LibRaw::dcraw_clear_mem(thumb);
        }
    }
    raw.recycle();
    // 内嵌预览可能是 AdobeRGB / Display P3：在 worker 线程内归一到 sRGB，
    // 与全图路径 DisplayFrame::prepare 的 ICC→sRGB 口径一致，避免缩略图偏色。
    return normalizeRawThumbnailColorSpace(img);
#else
    Q_UNUSED(path);
    return QImage();
#endif
}
