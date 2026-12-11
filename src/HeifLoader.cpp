#include "HeifLoader.h"
#include <QCoreApplication>

#include "ToneMap.h"

#ifdef HAS_LIBHEIF
#include <libheif/heif.h>
// heif_sequences.h / heif_track_* 是 libheif 1.19 才引入的序列 API。
// 发行版常见 1.17（Ubuntu 24.04），低于此版本时整段动画 HEIC 路径编成 stub。
#if LIBHEIF_HAVE_VERSION(1, 19, 0)
#include <libheif/heif_sequences.h>
#define SOLEVIEW_HEIF_SEQUENCES 1
#endif
#endif

#include "DecodeLimits.h"

#include <QColorSpace>
#include <QFile>
#include <QFileInfo>

#include <cstdint>
#include <cmath>
#include <cstring>

namespace {

// #76：HEIC/AVIF 门限不再单独硬编码 30000 / 1 亿像素。尺寸走 DecodeLimits，
// 内存按实际输出口径估：libheif 先出 interleaved 平面（8bit = 3 B/px；
// 10/12bit = interleaved_RRGGBB_LE 的 6 B/px），再落地一张 Format_RGB888 的
// QImage（3 B/px）。峰值约等于两者相加，留一点余量：8bit 取 7（3+3=6）、
// 高深取 10（6+3=9）。二次门限只按新增的 QImage 增量（3 B/px）算，不重复扣。
constexpr int kHeifMaxDim = DecodeLimits::kMaxDim;
constexpr quint64 kHeifMaxPixels = DecodeLimits::kMaxPixels;
static_assert(kHeifMaxDim == DecodeLimits::kMaxDim, "HEIF 单边门限必须与全局一致");
static_assert(kHeifMaxPixels == DecodeLimits::kMaxPixels, "HEIF 总像素门限必须与全局一致");

int heifBytesPerPixel(bool highDepth)
{
    return highDepth ? 10 : 7;
}

// HEIF/AVIF 家族后缀。.heics/.avifs 是图像序列容器；.hif 是常见别名。
// 纯字符串比较，不做 I/O——缩略图车道每格都会调用。
bool hasHeifExtension(const QString &path)
{
    const QString ext = QFileInfo(path).suffix().toLower();
    if (ext.isEmpty()) {
        return false;
    }
    static const char *const kExts[] = {
        "heic", "heif", "heifs", "heics", "hif", "avif", "avifs",
    };
    for (const char *e : kExts) {
        if (ext == QLatin1String(e)) {
            return true;
        }
    }
    return false;
}

} // namespace

bool isHeifPath(const QString &path)
{
    return hasHeifExtension(path);
}

bool sniffHeifHeader(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    // ISO-BMFF：前 4 字节为 box 长度，5..8 为 'ftyp'，9..12 为 major brand。
    const QByteArray head = f.read(16);
    if (head.size() < 12 || head.mid(4, 4) != QByteArrayLiteral("ftyp")) {
        return false;
    }
    const QByteArray brand = head.mid(8, 4);
    static const char *const kBrands[] = {
        "heic", "heix", "hevc", "hevx", "heim", "heis", "mif1", "msf1", "avif", "avis",
    };
    for (const char *b : kBrands) {
        if (brand == QByteArray(b)) {
            return true;
        }
    }
    return false;
}

#ifdef HAS_LIBHEIF
namespace {

bool heifDecodingAvailableImpl() { return true; }

// 把主图的颜色配置标注到 QImage 上（只标注，不动像素）。
// HEIF 的 ICC 放在 colr 盒（'prof' / 'rICC'）；不回填的话「使用 ICC」开关对
// HEIC/AVIF 完全失效——Display P3 的图会被当成 sRGB 直显而过饱和
// （BUG-20261129-01）。像素转换统一留在 DisplayFrame::prepare。
void applyHeifColorProfile(const heif_image_handle *handle, QImage *out)
{
    if (!handle || !out || out->isNull()) {
        return;
    }
    const heif_color_profile_type type = heif_image_handle_get_color_profile_type(handle);
    if (type == heif_color_profile_type_prof || type == heif_color_profile_type_rICC) {
        const size_t size = heif_image_handle_get_raw_color_profile_size(handle);
        // 4 MB 上限：正常 ICC 只有几 KB，超过这个量级只能是坏数据。
        if (size > 0 && size <= 4u * 1024u * 1024u) {
            QByteArray icc(static_cast<int>(size), Qt::Uninitialized);
            if (heif_image_handle_get_raw_color_profile(handle, icc.data()).code
                == heif_error_Ok) {
                const QColorSpace cs = QColorSpace::fromIccProfile(icc);
                if (cs.isValid()) {
                    out->setColorSpace(cs);
                    return;
                }
            }
        }
    }
    // 没有 ICC 时退回 nclx，只认能无损对上 Qt 预置空间的两种组合：
    // P3 基色 / BT.709 基色 + sRGB 或 709 传输曲线。BT.2020/PQ 这类不硬猜，
    // 保持无标注（宁可不转换，也不要拿错空间去映射）。
    heif_color_profile_nclx *nclx = nullptr;
    if (heif_image_handle_get_nclx_color_profile(handle, &nclx).code == heif_error_Ok && nclx) {
        const bool srgbTrc =
            nclx->transfer_characteristics == heif_transfer_characteristic_IEC_61966_2_1
            || nclx->transfer_characteristics == heif_transfer_characteristic_ITU_R_BT_709_5;
        if (srgbTrc && nclx->color_primaries == heif_color_primaries_SMPTE_EG_432_1) {
            out->setColorSpace(QColorSpace::DisplayP3);
        } else if (srgbTrc && nclx->color_primaries == heif_color_primaries_ITU_R_BT_709_5) {
            out->setColorSpace(QColorSpace::SRgb);
        }
        heif_nclx_color_profile_free(nclx);
    }
}

} // namespace
#else
namespace {
bool heifDecodingAvailableImpl() { return false; }
} // namespace
#endif

bool heifDecodingAvailable()
{
    return heifDecodingAvailableImpl();
}

#ifdef HAS_LIBHEIF
namespace {

// 8x8 Bayer 矩阵（0..63），高位深→8bit 有序抖动用。
// 直接右移等于截断，渐变上会重现色带；加抖动后量化误差被打散成细颗粒。
constexpr uint8_t kBayer8x8[64] = {
     0, 32,  8, 40,  2, 34, 10, 42,
    48, 16, 56, 24, 50, 18, 58, 26,
    12, 44,  4, 36, 14, 46,  6, 38,
    60, 28, 52, 20, 62, 30, 54, 22,
     3, 35, 11, 43,  1, 33,  9, 41,
    51, 19, 59, 27, 49, 17, 57, 25,
    15, 47,  7, 39, 13, 45,  5, 37,
    63, 31, 55, 23, 61, 29, 53, 21,
};

// interleaved_RRGGBB_LE 平面（每像素 6 字节，每分量 16bit 小端）→ Format_RGB888。
// 实测（libheif 1.23.6）像素值是源位深的原值（10bit 图即 0..1023），
// 并非左移到满量程的 16bit；有效位深从 heif_image_get_bits_per_pixel_range 取。
QImage ditherRgb16LeToRgb888(const uint8_t *data, size_t stride, int w, int h, int rangeBits)
{
    QImage out(w, h, QImage::Format_RGB888);
    if (out.isNull()) {
        return QImage();
    }
    const int shift = qBound(0, rangeBits - 8, 8);
    const int step = 1 << shift;
    uint8_t thresh[64];
    for (int i = 0; i < 64; ++i) {
        thresh[i] = static_cast<uint8_t>(qMin(step - 1, (kBayer8x8[i] * step + step / 2) >> 6));
    }

    for (int y = 0; y < h; ++y) {
        const uint8_t *src = data + static_cast<size_t>(y) * stride;
        const uint8_t *trow = thresh + ((y & 7) << 3);
        uint8_t *dst = out.scanLine(y);
        for (int x = 0; x < w; ++x) {
            const uint8_t *p = src + static_cast<size_t>(x) * 6;
            const int t = trow[x & 7];
            const int r = (p[0] | (p[1] << 8)) + t;
            const int g = (p[2] | (p[3] << 8)) + t;
            const int b = (p[4] | (p[5] << 8)) + t;
            dst[x * 3 + 0] = static_cast<uint8_t>(qMin(255, r >> shift));
            dst[x * 3 + 1] = static_cast<uint8_t>(qMin(255, g >> shift));
            dst[x * 3 + 2] = static_cast<uint8_t>(qMin(255, b >> shift));
        }
    }
    return out;
}

// HDR 开启时替代抖动：RRGGBB_LE 平面（源位深原值，非满量程 16bit）直接做
// ACES 色调映射。白点按 99.5% 分位在实际像素值上统计，rangeBits 不参与。
QImage toneMapRgb16LeToRgb888(const uint8_t *data, size_t stride, int w, int h)
{
    const auto pixelAt = [](const uint8_t *p, int *r, int *g, int *b) {
        *r = p[0] | (p[1] << 8);
        *g = p[2] | (p[3] << 8);
        *b = p[4] | (p[5] << 8);
    };

    // 亮度抽样（~40 万样本以内），口径与 ToneMap::sampleLuma16 一致
    const int step = qMax(1, int(std::sqrt(double(w) * h / 400000.0)));
    QVector<quint32> samples;
    samples.reserve((w / step + 1) * (h / step + 1));
    for (int y = 0; y < h; y += step) {
        const uint8_t *src = data + static_cast<size_t>(y) * stride;
        for (int x = 0; x < w; x += step) {
            int r, g, b;
            pixelAt(src + static_cast<size_t>(x) * 6, &r, &g, &b);
            samples.append((2126 * quint32(r) + 7152 * quint32(g) + 722 * quint32(b)) / 10000);
        }
    }
    const ToneMap::Curve16 curve = ToneMap::buildCurve16(samples);

    QImage out(w, h, QImage::Format_RGB888);
    if (out.isNull()) {
        return QImage();
    }
    for (int y = 0; y < h; ++y) {
        const uint8_t *src = data + static_cast<size_t>(y) * stride;
        uint8_t *dst = out.scanLine(y);
        for (int x = 0; x < w; ++x) {
            int r, g, b;
            pixelAt(src + static_cast<size_t>(x) * 6, &r, &g, &b);
            dst[x * 3 + 0] = curve.map[r];
            dst[x * 3 + 1] = curve.map[g];
            dst[x * 3 + 2] = curve.map[b];
        }
    }
    return out;
}

} // namespace

namespace {

// libheif 上下文解码主流程：ctx 的所有权交给本函数，成功失败都负责释放。
// sequenceFallbackPath 为空时不做「纯序列容器退第一帧」（内存来源没有文件路径）。
QImage decodeHeifContext(heif_context *ctx, const QString &sequenceFallbackPath,
                         QString *errorOut, bool toneMapSdr,
                         LoadErrorCategory *categoryOut)
{
    heif_image_handle *handle = nullptr;
    heif_error err = heif_context_get_primary_image_handle(ctx, &handle);
    if (err.code != heif_error_Ok || !handle) {
        if (handle) {
            heif_image_handle_release(handle);
            handle = nullptr;
        }
        // 纯图像序列容器（部分 .avifs / .heics 无主项 pitm，只有序列轨道）：回退取第一帧视觉轨道。
#ifdef SOLEVIEW_HEIF_SEQUENCES
        if (heif_context_has_sequence(ctx) && !sequenceFallbackPath.isEmpty()) {
            QVector<QImage> seqFrames;
            QVector<int> seqDelays;
            heif_context_free(ctx);
            if (loadHeifAnimationFrames(sequenceFallbackPath, seqFrames, seqDelays, errorOut)
                && !seqFrames.isEmpty()) {
                return seqFrames.first();
            }
            if (categoryOut) *categoryOut = LoadErrorCategory::Corrupt;
            return QImage();
        }
#endif
        if (errorOut) *errorOut = QCoreApplication::translate("HeifLoader", "libheif 获取主图像失败：%1").arg(QString::fromUtf8(err.message));
        if (categoryOut) *categoryOut = LoadErrorCategory::Corrupt;
        heif_context_free(ctx);
        return QImage();
    }

    const int handleW = heif_image_handle_get_width(handle);
    const int handleH = heif_image_handle_get_height(handle);
    const int lumaBits = heif_image_handle_get_luma_bits_per_pixel(handle);
    // #76：尺寸走 DecodeLimits，内存按 libheif 输出与 QImage 的实际峰值估算。
    const DecodeLimits::Gate gate = (handleW > 0 && handleH > 0)
        ? DecodeLimits::evaluate(QSize(handleW, handleH), heifBytesPerPixel(lumaBits > 8))
        : DecodeLimits::Gate{};
    // 门限拒绝要按原因分开报：尺寸超限 = TooLarge（换工具缩图），可用内存不足 =
    // ShortMemory（关点程序再来）。以前统一报「尺寸或可用内存超出限制」并被外层
    // 归到 Corrupt，用户会以为文件坏了。
    if (handleW <= 0 || handleH <= 0) {
        if (errorOut) *errorOut = QCoreApplication::translate("HeifLoader", "libheif 图像尺寸无效");
        if (categoryOut) *categoryOut = LoadErrorCategory::Corrupt;
        heif_image_handle_release(handle);
        heif_context_free(ctx);
        return QImage();
    }
    if (gate.tooLarge) {
        if (errorOut) *errorOut = QCoreApplication::translate(
            "HeifLoader", "HEIC/AVIF 图像（%1×%2）超出可解码尺寸").arg(handleW).arg(handleH);
        if (categoryOut) *categoryOut = LoadErrorCategory::TooLarge;
        heif_image_handle_release(handle);
        heif_context_free(ctx);
        return QImage();
    }
    if (gate.shortMemory) {
        if (errorOut) *errorOut = QCoreApplication::translate(
            "HeifLoader", "HEIC/AVIF 图像（%1×%2）整图解码约需 %3 MB，当前可用内存不足，未整图解码")
            .arg(handleW).arg(handleH).arg(gate.needBytes / (1024ULL * 1024ULL));
        if (categoryOut) *categoryOut = LoadErrorCategory::ShortMemory;
        heif_image_handle_release(handle);
        heif_context_free(ctx);
        return QImage();
    }

    // 位深探测：8bit 走原有路径不加开销；>8bit（10/12bit）申请 16bit 平面，
    // 避免在解码层就被砍成 8bit。申请失败（旧版 libheif 不认该 chroma 等）退回 8bit。
    bool highDepth = lumaBits > 8;

    heif_image *img = nullptr;
    err = heif_decode_image(handle, &img, heif_colorspace_RGB,
                            highDepth ? heif_chroma_interleaved_RRGGBB_LE
                                      : heif_chroma_interleaved_RGB,
                            nullptr);
    if (err.code != heif_error_Ok && highDepth) {
        if (img) {
            heif_image_release(img);
            img = nullptr;
        }
        highDepth = false;
        err = heif_decode_image(handle, &img, heif_colorspace_RGB, heif_chroma_interleaved_RGB, nullptr);
    }
    if (err.code != heif_error_Ok || !img) {
        if (img) heif_image_release(img);
        if (errorOut) *errorOut = QCoreApplication::translate("HeifLoader", "libheif 解码失败：%1").arg(QString::fromUtf8(err.message));
        if (categoryOut) *categoryOut = LoadErrorCategory::Corrupt;
        heif_image_handle_release(handle);
        heif_context_free(ctx);
        return QImage();
    }

    size_t stride = 0;
#if LIBHEIF_HAVE_VERSION(1, 19, 0)
    const uint8_t *data = heif_image_get_plane_readonly2(img, heif_channel_interleaved, &stride);
#else
    // libheif 1.17 只有 readonly1（readonly2 是 1.19 起带位深语义的新接口）。
    int strideI = 0;
    const uint8_t *data = heif_image_get_plane_readonly(img, heif_channel_interleaved, &strideI);
    stride = size_t(strideI > 0 ? strideI : 0);
#endif
    const int w = heif_image_get_width(img, heif_channel_interleaved);
    const int h = heif_image_get_height(img, heif_channel_interleaved);
    const size_t minStride = (w > 0) ? static_cast<size_t>(w) * (highDepth ? 6u : 3u) : 0u;
    // #76：解码结果落地 QImage 前再过一次内存门限。此时 libheif 的解码缓冲已经
    // 分配完，这里只需要按**即将新增的那张 QImage** （Format_RGB888 = 3 B/px）
    // 做增量预检，不能再按 heifBytesPerPixel 把 libheif 那份再扣一遍——那等于同一
    // 份预算扣两次，本来放得下的图会被误拒。
    const DecodeLimits::Gate outGate = (w > 0 && h > 0)
        ? DecodeLimits::evaluate(QSize(w, h), 3)
        : DecodeLimits::Gate{};
    // 坏数据（平面缺失 / 行距不足）与策略拒绝要分开报：以前全写成「尺寸或行距无效」，
    // 内存不足也被说成文件坏了。
    if (!data || w <= 0 || h <= 0 || stride < minStride) {
        if (errorOut) *errorOut = QCoreApplication::translate("HeifLoader", "libheif 图像尺寸或行距无效");
        if (categoryOut) *categoryOut = LoadErrorCategory::Corrupt;
        heif_image_release(img);
        heif_image_handle_release(handle);
        heif_context_free(ctx);
        return QImage();
    }
    if (outGate.tooLarge) {
        if (errorOut) *errorOut = QCoreApplication::translate(
            "HeifLoader", "HEIC/AVIF 图像（%1×%2）超出可解码尺寸").arg(w).arg(h);
        if (categoryOut) *categoryOut = LoadErrorCategory::TooLarge;
        heif_image_release(img);
        heif_image_handle_release(handle);
        heif_context_free(ctx);
        return QImage();
    }
    if (outGate.shortMemory) {
        if (errorOut) *errorOut = QCoreApplication::translate(
            "HeifLoader", "HEIC/AVIF 图像（%1×%2）落地显示位图约需 %3 MB，当前可用内存不足")
            .arg(w).arg(h).arg(outGate.needBytes / (1024ULL * 1024ULL));
        if (categoryOut) *categoryOut = LoadErrorCategory::ShortMemory;
        heif_image_release(img);
        heif_image_handle_release(handle);
        heif_context_free(ctx);
        return QImage();
    }

    QImage out;
    if (highDepth) {
        const int rangeBits = heif_image_get_bits_per_pixel_range(img, heif_channel_interleaved);
        out = toneMapSdr
            ? toneMapRgb16LeToRgb888(data, stride, w, h)
            : ditherRgb16LeToRgb888(data, stride, w, h, rangeBits > 0 ? rangeBits : lumaBits);
    } else {
        // interleaved_RGB 为 8 位、每像素 3 字节；stride 可能带 padding，逐行拷贝。
        out = QImage(w, h, QImage::Format_RGB888);
        if (!out.isNull()) {
            constexpr int bytesPerPixel = 3;
            for (int y = 0; y < h; ++y) {
                std::memcpy(out.scanLine(y), data + static_cast<size_t>(y) * stride,
                            static_cast<size_t>(w) * bytesPerPixel);
            }
        }
    }

    heif_image_release(img);
    // 颜色配置要在 handle 释放前取：ICC/nclx 都挂在主图 handle 上。
    applyHeifColorProfile(handle, &out);
    heif_image_handle_release(handle);
    heif_context_free(ctx);
    return out;
}

} // namespace

QImage loadHeifImage(const QString &path, QString *errorOut, bool toneMapSdr,
                     LoadErrorCategory *categoryOut)
{
    if (categoryOut) *categoryOut = LoadErrorCategory::None;
    // libheif 1.23（MSYS2 构建）按 UTF-8 解释 char* 路径：toLocal8Bit（GBK）
    // 在中文目录下必然打不开文件（实测 .heic 同样受害）。统一转 UTF-8。
    const QByteArray local = QFileInfo(path).absoluteFilePath().toUtf8();

    heif_context *ctx = heif_context_alloc();
    if (!ctx) {
        if (errorOut) *errorOut = QCoreApplication::translate("HeifLoader", "libheif 上下文分配失败");
        return QImage();
    }

    const heif_error err = heif_context_read_from_file(ctx, local.constData(), nullptr);
    if (err.code != heif_error_Ok) {
        if (errorOut) *errorOut = QCoreApplication::translate("HeifLoader", "libheif 读取失败：%1").arg(QString::fromUtf8(err.message));
        if (categoryOut) *categoryOut = LoadErrorCategory::Corrupt;
        heif_context_free(ctx);
        return QImage();
    }
    return decodeHeifContext(ctx, path, errorOut, toneMapSdr, categoryOut);
}

QImage loadHeifImageFromData(const QByteArray &bytes, QString *errorOut, bool toneMapSdr,
                             LoadErrorCategory *categoryOut)
{
    if (categoryOut) *categoryOut = LoadErrorCategory::None;
    if (bytes.isEmpty()) {
        if (errorOut) *errorOut = QCoreApplication::translate("HeifLoader", "HEIC/AVIF 数据为空");
        if (categoryOut) *categoryOut = LoadErrorCategory::Corrupt;
        return QImage();
    }
    heif_context *ctx = heif_context_alloc();
    if (!ctx) {
        if (errorOut) *errorOut = QCoreApplication::translate("HeifLoader", "libheif 上下文分配失败");
        return QImage();
    }
    // without_copy：数据只在本次调用期间由调用方持有，与 ctx 生命周期严格对齐。
    const heif_error err = heif_context_read_from_memory_without_copy(
        ctx, bytes.constData(), size_t(bytes.size()), nullptr);
    if (err.code != heif_error_Ok) {
        if (errorOut) *errorOut = QCoreApplication::translate("HeifLoader", "libheif 读取失败：%1").arg(QString::fromUtf8(err.message));
        if (categoryOut) *categoryOut = LoadErrorCategory::Corrupt;
        heif_context_free(ctx);
        return QImage();
    }
    return decodeHeifContext(ctx, QString(), errorOut, toneMapSdr, categoryOut);
}

#ifdef SOLEVIEW_HEIF_SEQUENCES
bool hasHeifAnimation(const QString &path)
{
    const QByteArray local = QFileInfo(path).absoluteFilePath().toUtf8();
    heif_context *ctx = heif_context_alloc();
    if (!ctx) return false;
    heif_error err = heif_context_read_from_file(ctx, local.constData(), nullptr);
    bool hasSeq = false;
    if (err.code == heif_error_Ok && heif_context_has_sequence(ctx)) {
        heif_track *track = heif_context_get_track(ctx, 0);
        if (track) {
            const heif_track_type tt = heif_track_get_track_handler_type(track);
            hasSeq = (tt == heif_track_type_image_sequence || tt == heif_track_type_video);
            heif_track_release(track);
        }
    }
    heif_context_free(ctx);
    return hasSeq;
}

bool loadHeifAnimationFrames(const QString &path, QVector<QImage> &frames,
                             QVector<int> &delaysMs, QString *errorOut)
{
    frames.clear();
    delaysMs.clear();
    const QByteArray local = QFileInfo(path).absoluteFilePath().toUtf8();
    heif_context *ctx = heif_context_alloc();
    if (!ctx) {
        if (errorOut) *errorOut = QCoreApplication::translate("HeifLoader", "libheif 上下文分配失败");
        return false;
    }
    heif_error err = heif_context_read_from_file(ctx, local.constData(), nullptr);
    if (err.code != heif_error_Ok) {
        if (errorOut) *errorOut = QCoreApplication::translate("HeifLoader", "libheif 读取失败：%1").arg(QString::fromUtf8(err.message));
        heif_context_free(ctx);
        return false;
    }
    if (!heif_context_has_sequence(ctx)) {
        heif_context_free(ctx);
        return false;
    }
    heif_track *track = heif_context_get_track(ctx, 0);
    if (!track) {
        heif_context_free(ctx);
        return false;
    }

    uint32_t timescale = heif_track_get_timescale(track);
    if (timescale == 0) timescale = 1000;

    heif_decoding_options *opts = heif_decoding_options_alloc();
#if LIBHEIF_NUMERIC_VERSION >= ((1 << 24) | (21 << 16))
    if (opts && opts->version >= 8) {
        opts->ignore_sequence_editlist = 1;
    }
#endif

    constexpr int kMaxSeqFrames = 512;
    constexpr quint64 kMaxSeqBytes = 256ULL * 1024 * 1024;
    quint64 totalBytes = 0;

    while (frames.size() < kMaxSeqFrames) {
        heif_image *img = nullptr;
        err = heif_track_decode_next_image(track, &img,
                                           heif_colorspace_RGB,
                                           heif_chroma_interleaved_RGBA,
                                           opts);
        if (err.code == heif_error_End_of_sequence) {
            if (img) heif_image_release(img);
            break;
        }
        if (err.code != heif_error_Ok || !img) {
            if (img) heif_image_release(img);
            break;
        }
        size_t stride = 0;
    #if LIBHEIF_HAVE_VERSION(1, 19, 0)
    const uint8_t *data = heif_image_get_plane_readonly2(img, heif_channel_interleaved, &stride);
#else
    // libheif 1.17 只有 readonly1（readonly2 是 1.19 起带位深语义的新接口）。
    int strideI = 0;
    const uint8_t *data = heif_image_get_plane_readonly(img, heif_channel_interleaved, &strideI);
    stride = size_t(strideI > 0 ? strideI : 0);
#endif
        const int w = heif_image_get_width(img, heif_channel_interleaved);
        const int h = heif_image_get_height(img, heif_channel_interleaved);
        // 序列帧统一落地 RGBA8888：按 4 B/px 过尺寸/内存门限，避免低内存机器
        // 一帧帧把内存叠满（另有 kMaxSeqBytes 总预算兜底）。
        const DecodeLimits::Gate frameGate = (w > 0 && h > 0)
            ? DecodeLimits::evaluate(QSize(w, h), 4) : DecodeLimits::Gate{};
        if (data && w > 0 && h > 0 && !frameGate.tooLarge && !frameGate.shortMemory
            && stride >= static_cast<size_t>(w) * 4u) {
            QImage qimg(w, h, QImage::Format_RGBA8888);
            if (!qimg.isNull()) {
                for (int y = 0; y < h; ++y) {
                    std::memcpy(qimg.scanLine(y), data + static_cast<size_t>(y) * stride,
                                static_cast<size_t>(w) * 4u);
                }
                totalBytes += static_cast<quint64>(qimg.sizeInBytes());
                if (totalBytes > kMaxSeqBytes) {
                    heif_image_release(img);
                    break;
                }
                const uint32_t dur = heif_image_get_duration(img);
                const int ms = (dur > 0) ? qMax(16, int(std::lround(double(dur) * 1000.0 / double(timescale)))) : 100;
                frames.append(std::move(qimg));
                delaysMs.append(ms);
            }
        }
        heif_image_release(img);
    }

    if (opts) heif_decoding_options_free(opts);
    heif_track_release(track);
    heif_context_free(ctx);
    return !frames.isEmpty();
}
#else
// libheif < 1.19：没有序列/轨道 API，动画 HEIC 退化为「无动画」。
bool hasHeifAnimation(const QString &)
{
    return false;
}

bool loadHeifAnimationFrames(const QString &, QVector<QImage> &, QVector<int> &, QString *)
{
    return false;
}
#endif
#else
QImage loadHeifImage(const QString &, QString *errorOut, bool, LoadErrorCategory *categoryOut)
{
    if (errorOut) *errorOut = QCoreApplication::translate("HeifLoader", "当前构建未启用 libheif，无法解码 HEIC/AVIF");
    if (categoryOut) *categoryOut = LoadErrorCategory::Unsupported;
    return QImage();
}

QImage loadHeifImageFromData(const QByteArray &, QString *errorOut, bool,
                             LoadErrorCategory *categoryOut)
{
    if (errorOut) *errorOut = QCoreApplication::translate("HeifLoader", "当前构建未启用 libheif，无法解码 HEIC/AVIF");
    if (categoryOut) *categoryOut = LoadErrorCategory::Unsupported;
    return QImage();
}

bool hasHeifAnimation(const QString &)
{
    return false;
}

bool loadHeifAnimationFrames(const QString &, QVector<QImage> &, QVector<int> &, QString *)
{
    return false;
}
#endif
