#include "TileRowPump.h"

#include "RegionProvider.h"

#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <QThread>
#include <QVector>
#include <QtConcurrent>

#include <algorithm>
#include <atomic>
#include <csetjmp>
#include <cstring>
#include <limits>
#include <vector>

#ifdef HAS_LIBPNG
#include <png.h>
#endif

#ifdef HAS_LIBJPEG
#include <jpeglib.h>
#include <jerror.h>
#endif

#include "ITileSource.h"

#ifdef HAS_LIBTIFF
#include "TiffClientIo.h"
#endif

namespace TileRowPump {
namespace {

#ifdef HAS_LIBPNG

// QFile 读回调：绕开 fopen，中文路径在 Windows 上不会失配。
struct PngIo
{
    QFile *file = nullptr;
};

void pngReadCallback(png_structp png, png_bytep out, png_size_t bytes)
{
    auto *io = static_cast<PngIo *>(png_get_io_ptr(png));
    if (!io || !io->file) {
        png_error(png, "no io");
        return;
    }
    if (io->file->read(reinterpret_cast<char *>(out), qint64(bytes)) != qint64(bytes)) {
        png_error(png, "read short");
    }
}

void pngErrorCallback(png_structp png, png_const_charp msg)
{
    Q_UNUSED(msg);
    // 走 libpng 的 longjmp 出口，让 open()/readRows() 统一清理。
    png_longjmp(png, 1);
}

#endif   // HAS_LIBPNG

// —— 小端读取（BMP / EXIF） ——
quint16 le16(const uchar *p)
{
    return quint16(p[0]) | (quint16(p[1]) << 8);
}

quint32 le32(const uchar *p)
{
    return quint32(p[0]) | (quint32(p[1]) << 8) | (quint32(p[2]) << 16)
           | (quint32(p[3]) << 24);
}

// EXIF APP1 里找 Orientation(0x0112)。无 EXIF / 解析不了 / 值不在 1..8 一律按 1。
int exifOrientation(const uchar *data, quint32 len)
{
    if (!data || len < 14 || std::memcmp(data, "Exif\0\0", 6) != 0) {
        return 1;
    }
    const uchar *t = data + 6;
    const quint32 n = len - 6;
    if (n < 8) {
        return 1;
    }
    bool little = false;
    if (t[0] == 'I' && t[1] == 'I') {
        little = true;
    } else if (t[0] == 'M' && t[1] == 'M') {
        little = false;
    } else {
        return 1;
    }
    // 偏移来自文件（攻击者可控 32 位值），边界一律用 64 位比较：否则
    // off/ifd 取 0xFFFFFFFE 等值时 +2/+4/+12 会回绕，判据失效并越界读。
    auto rd16 = [&](quint64 off) -> quint32 {
        if (off + 2 > quint64(n)) return 0;
        return little ? (quint32(t[off]) | (quint32(t[off + 1]) << 8))
                      : ((quint32(t[off]) << 8) | quint32(t[off + 1]));
    };
    auto rd32 = [&](quint64 off) -> quint32 {
        if (off + 4 > quint64(n)) return 0;
        return little ? (quint32(t[off]) | (quint32(t[off + 1]) << 8)
                        | (quint32(t[off + 2]) << 16) | (quint32(t[off + 3]) << 24))
                      : ((quint32(t[off]) << 24) | (quint32(t[off + 1]) << 16)
                         | (quint32(t[off + 2]) << 8) | quint32(t[off + 3]));
    };
    if (rd16(2) != 42) {
        return 1;
    }
    const quint32 ifd = rd32(4);
    if (quint64(ifd) + 2 > quint64(n)) {
        return 1;
    }
    const quint32 count = rd16(ifd);
    for (quint32 i = 0; i < count; ++i) {
        const quint64 e = quint64(ifd) + 2 + quint64(i) * 12;
        if (e + 12 > quint64(n)) {
            break;
        }
        if (rd16(e) == 0x0112) {
            const quint32 type = rd16(e + 2);
            const quint32 value = rd16(e + 8);
            if (type == 3 && value >= 1 && value <= 8) {
                return int(value);
            }
            break;
        }
    }
    return 1;
}

// —— BMP 头解析（probe 与 BmpRowPump 共用，file 需已打开且指向文件头） ——
bool parseBmpHeader(QFile &file, BmpFacts *out)
{
    const QByteArray head = file.read(14 + 124);
    if (head.size() < 14 + 40) {
        return false;
    }
    const uchar *p = reinterpret_cast<const uchar *>(head.constData());
    if (p[0] != 'B' || p[1] != 'M') {
        return false;
    }
    BmpFacts f;
    f.pixelOffset = qint64(le32(p + 10));
    f.headerSize = le32(p + 14);
    if (f.headerSize < 40 || f.headerSize > 124 || head.size() < int(14 + f.headerSize)) {
        return false;
    }
    const qint32 w = qint32(le32(p + 18));
    const qint32 hRaw = qint32(le32(p + 22));
    if (w <= 0 || hRaw == 0 || hRaw == std::numeric_limits<qint32>::min()) {
        return false;
    }
    f.width = int(w);
    f.height = int(hRaw < 0 ? -hRaw : hRaw);
    f.topDown = hRaw < 0;
    f.bitsPerPixel = int(le16(p + 28));
    f.compression = le32(p + 30);
    f.colorsUsed = le32(p + 46);
    if (f.compression == 4 || f.compression == 5) {
        f.embeddedJpegPng = true;   // BI_JPEG / BI_PNG
    }
    // BITMAPV4HEADER/BITMAPV5HEADER：alpha 掩码与色彩空间标记。
    if (f.headerSize >= 108) {
        const quint32 alphaMask = le32(p + 14 + 52);
        const quint32 csType = le32(p + 14 + 56);
        bool nonDefaultEndpoints = false;
        for (int off = 60; off <= 92; off += 4) {
            if (le32(p + 14 + off) != 0) {
                nonDefaultEndpoints = true;
                break;
            }
        }
        for (int off = 96; off <= 104; off += 4) {
            if (le32(p + 14 + off) != 0) {
                nonDefaultEndpoints = true;
                break;
            }
        }
        f.hasAlphaMask = alphaMask != 0;
        // 1=LCS_sRGB；0=LCS_CALIBRATED_RGB，只有端点/伽马全缺省时才视作 sRGB。
        f.nonSrgbColorSpace = (csType != 0 && csType != 1)
                              || (csType == 0 && nonDefaultEndpoints);
    }
    f.valid = true;
    *out = f;
    return true;
}

} // namespace

struct PngRowPump::Impl
{
    bool wantAlpha = false;
    QFile file;
    QSize size;
    int channels = 3;
    QColorSpace colorSpace;   // iCCP 可解析且 != sRGB 时才有效
    bool alphaSeen = false;
#ifdef HAS_LIBPNG
    png_structp png = nullptr;
    png_infop info = nullptr;
    PngIo io;
    int rowsRead = 0;
    bool readEnd = false;
#endif
    bool failed = false;
};

PngRowPump::PngRowPump(const QString &path, bool wantAlpha)
    : m_impl(std::make_unique<Impl>())
{
    m_impl->wantAlpha = wantAlpha;
    m_impl->file.setFileName(path);
}

PngRowPump::~PngRowPump()
{
#ifdef HAS_LIBPNG
    if (m_impl->png) {
        png_destroy_read_struct(&m_impl->png, &m_impl->info, nullptr);
    }
#endif
}

bool PngRowPump::open(QString *err)
{
#ifdef HAS_LIBPNG
    Impl *d = m_impl.get();
    if (!d->file.open(QIODevice::ReadOnly)) {
        d->failed = true;
        if (err) *err = QStringLiteral("open failed");
        return false;
    }
    d->png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr,
                                    pngErrorCallback, nullptr);
    if (!d->png) {
        d->failed = true;
        if (err) *err = QStringLiteral("png_create_read_struct failed");
        return false;
    }
    d->info = png_create_info_struct(d->png);
    if (!d->info) {
        d->failed = true;
        if (err) *err = QStringLiteral("png_create_info_struct failed");
        return false;
    }
    d->io.file = &d->file;
    // setjmp 必须在这里，且之后任何 libpng 调用都可能跳回；跳回时只置错，
    // 资源统一由析构释放。
    if (setjmp(png_jmpbuf(d->png))) {
        d->failed = true;
        if (err) *err = QStringLiteral("libpng error");
        return false;
    }
    png_set_read_fn(d->png, &d->io, pngReadCallback);
    png_read_info(d->png, d->info);

    // #93-b ICC 透传：iCCP 在 IDAT 之前，read_info 之后即可取。只保留可解析且
    // 非 sRGB 的 profile；解析失败按无 ICC 处理（像素原样），绝不阻断解码。
    {
        png_charp iccName = nullptr;
        int iccComp = 0;
        png_bytep iccProfile = nullptr;
        png_uint_32 iccLen = 0;
        if (png_get_iCCP(d->png, d->info, &iccName, &iccComp, &iccProfile, &iccLen)
                == PNG_INFO_iCCP
            && iccProfile && iccLen > 0
            && iccLen <= (1u << 24)) {
            const QColorSpace cs = QColorSpace::fromIccProfile(
                QByteArray(reinterpret_cast<const char *>(iccProfile), int(iccLen)));
            if (cs.isValid() && cs != QColorSpace::SRgb) {
                d->colorSpace = cs;
            }
        }
    }

    const png_uint_32 width = png_get_image_width(d->png, d->info);
    const png_uint_32 height = png_get_image_height(d->png, d->info);
    if (width == 0 || height == 0) {
        d->failed = true;
        if (err) *err = QStringLiteral("empty image");
        return false;
    }
    // 交错图按 pass 读完才完整，逐行读会错位；交回全量路径（交错大 PNG 极少）。
    if (png_get_interlace_type(d->png, d->info) != PNG_INTERLACE_NONE) {
        d->failed = true;
        if (err) *err = QStringLiteral("interlaced not supported");
        return false;
    }

    const int colorType = png_get_color_type(d->png, d->info);
    const int bitDepth = png_get_bit_depth(d->png, d->info);
    const bool hasAlpha = (colorType & PNG_COLOR_MASK_ALPHA) != 0
                          || png_get_valid(d->png, d->info, PNG_INFO_tRNS) != 0;

    if (bitDepth == 16) {
        png_set_strip_16(d->png);   // 行带只要 8 位
    }
    if (colorType == PNG_COLOR_TYPE_PALETTE) {
        png_set_palette_to_rgb(d->png);
    }
    if (colorType == PNG_COLOR_TYPE_GRAY && bitDepth < 8) {
        png_set_expand_gray_1_2_4_to_8(d->png);
    }
    if (colorType == PNG_COLOR_TYPE_GRAY || colorType == PNG_COLOR_TYPE_GRAY_ALPHA) {
        png_set_gray_to_rgb(d->png);
    }
    // 只有明确要 alpha（不透明图走 3ch 或瓦片不要 alpha）才 strip；
    // 其余情况保持 libpng 展开态，直接 memcpy 进带缓冲，零额外拷贝。
    if (hasAlpha && !d->wantAlpha) {
        png_set_strip_alpha(d->png);
    }
    png_read_update_info(d->png, d->info);

    const int channels = png_get_channels(d->png, d->info);
    if (channels != 3 && channels != 4) {
        d->failed = true;
        if (err) *err = QStringLiteral("unsupported channels");
        return false;
    }
    const png_size_t rowBytes = png_get_rowbytes(d->png, d->info);
    if (rowBytes < png_size_t(width) * png_size_t(channels)) {
        d->failed = true;
        if (err) *err = QStringLiteral("rowbytes too small");
        return false;
    }
    d->size = QSize(int(width), int(height));
    d->channels = channels;
    return true;
#else
    Q_UNUSED(err);
    m_impl->failed = true;
    return false;
#endif
}

QSize PngRowPump::size() const
{
    return m_impl->size;
}

QColorSpace PngRowPump::colorSpace() const
{
    // #93-b：有可用 iCCP 就交给上层按带转换（与 JPEG/TIFF 同口径：只透传，
    // 是否转换成 sRGB 由 useIcc 决定）。
    return m_impl->colorSpace;
}

int PngRowPump::channels() const
{
    return m_impl->channels;
}

int PngRowPump::readRows(int want, uchar *dst, QString *err)
{
#ifdef HAS_LIBPNG
    Impl *d = m_impl.get();
    if (!dst || want <= 0) {
        return 0;
    }
    if (d->failed || !d->png) {
        if (err) *err = QStringLiteral("pump not open");
        return -1;
    }
    if (d->rowsRead >= d->size.height()) {
        return 0;
    }
    // 每次读取重置跳转点：longjmp 只回到本函数栈帧，不依赖已返回的 open()。
    if (setjmp(png_jmpbuf(d->png))) {
        m_impl->failed = true;
        if (err) *err = QStringLiteral("libpng error");
        return -1;
    }
    const int width = d->size.width();
    const int channels = d->channels;
    const int height = d->size.height();
    int n = 0;
    for (; n < want && d->rowsRead < height; ++n) {
        png_bytep row = dst + size_t(n) * size_t(width) * size_t(channels);
        png_read_row(d->png, row, nullptr);
        ++d->rowsRead;
        if (channels == 4 && !d->alphaSeen) {
            // 只在首个 <255 的 alpha 前扫描；PBRMAX 这类全 255 RGBA 仍判不透明。
            for (int x = 0; x < width; ++x) {
                if (row[size_t(x) * 4 + 3] != 255) {
                    d->alphaSeen = true;
                    break;
                }
            }
        }
    }
    if (d->rowsRead >= height && !d->readEnd) {
        png_read_end(d->png, nullptr);
        d->readEnd = true;
    }
    return n;
#else
    Q_UNUSED(want);
    Q_UNUSED(dst);
    Q_UNUSED(err);
    return -1;
#endif
}

bool PngRowPump::alphaSeen() const
{
    return m_impl->alphaSeen;
}

// ======================= M2：JPEG / BMP =======================

namespace {

#ifdef HAS_LIBJPEG

constexpr int kJpegBufferBytes = 65536;

struct JpegErrorMgr
{
    jpeg_error_mgr pub;
    jmp_buf jump;
};

struct JpegIo
{
    jpeg_source_mgr pub;
    QFile *file = nullptr;
    JOCTET *buffer = nullptr;
    bool eoiInserted = false;
};

void jpegErrorExit(j_common_ptr cinfo)
{
    auto *e = reinterpret_cast<JpegErrorMgr *>(cinfo->err);
    longjmp(e->jump, 1);
}

void jpegSilentMessage(j_common_ptr cinfo)
{
    Q_UNUSED(cinfo);
}

boolean jpegFillInput(j_decompress_ptr cinfo)
{
    auto *io = reinterpret_cast<JpegIo *>(cinfo->src);
    qint64 n = 0;
    if (io->file && io->file->isOpen()) {
        n = io->file->read(reinterpret_cast<char *>(io->buffer), kJpegBufferBytes);
        if (n < 0) {
            n = 0;
        }
    }
    if (n == 0) {
        // 扫描行没读完就 EOF：给一次伪 EOI 让解码器退出。行数不足由
        // TileBuilder 的 rowsL0 != height / incomplete-levels 兜底回落整图。
        io->buffer[0] = 0xFF;
        io->buffer[1] = JPEG_EOI;
        io->pub.next_input_byte = io->buffer;
        io->pub.bytes_in_buffer = 2;
        io->eoiInserted = true;
        return TRUE;
    }
    io->pub.next_input_byte = io->buffer;
    io->pub.bytes_in_buffer = size_t(n);
    return TRUE;
}

void jpegSkipInput(j_decompress_ptr cinfo, long numBytes)
{
    auto *io = reinterpret_cast<JpegIo *>(cinfo->src);
    if (numBytes <= 0) {
        return;
    }
    if (size_t(numBytes) <= io->pub.bytes_in_buffer) {
        io->pub.next_input_byte += numBytes;
        io->pub.bytes_in_buffer -= size_t(numBytes);
        return;
    }
    const qint64 remaining = qint64(numBytes) - qint64(io->pub.bytes_in_buffer);
    io->pub.bytes_in_buffer = 0;
    io->pub.next_input_byte = io->buffer;
    if (io->file) {
        io->file->seek(io->file->pos() + remaining);
    }
}

void jpegTermSource(j_decompress_ptr cinfo)
{
    Q_UNUSED(cinfo);
}

// APP2 ICC_PROFILE 分片按 sequence 拼接；缺片/超限返回空（按无 ICC 直通）。
QByteArray iccProfileFromMarkers(j_decompress_ptr cinfo)
{
    QVector<QByteArray> chunks;
    int total = 0;
    for (jpeg_saved_marker_ptr m = cinfo->marker_list; m; m = m->next) {
        if (m->marker != JPEG_APP0 + 2 || m->data_length < 14) {
            continue;
        }
        if (std::memcmp(m->data, "ICC_PROFILE\0", 12) != 0) {
            continue;
        }
        const int seq = m->data[12];
        const int count = m->data[13];
        if (seq < 1 || count < 1 || seq > count) {
            continue;
        }
        if (total == 0) {
            total = count;
            chunks.resize(total);
        }
        if (count != total) {
            continue;
        }
        chunks[seq - 1] = QByteArray(reinterpret_cast<const char *>(m->data + 14),
                                     int(m->data_length) - 14);
    }
    if (total <= 0) {
        return QByteArray();
    }
    QByteArray out;
    for (const QByteArray &c : chunks) {
        if (c.isEmpty()) {
            return QByteArray();   // 缺片：宁可直通，不拼半张 profile
        }
        out.append(c);
    }
    if (out.size() > (8 << 20)) {
        return QByteArray();
    }
    return out;
}

int orientationFromMarkers(j_decompress_ptr cinfo)
{
    for (jpeg_saved_marker_ptr m = cinfo->marker_list; m; m = m->next) {
        if (m->marker == JPEG_APP0 + 1 && m->data_length >= 6
            && std::memcmp(m->data, "Exif\0\0", 6) == 0) {
            return exifOrientation(m->data, m->data_length);
        }
    }
    return 1;
}

#else   // !HAS_LIBJPEG

struct JpegErrorMgr
{
    jmp_buf jump;
};

struct JpegIo
{
    QFile *file = nullptr;
};

#endif   // HAS_LIBJPEG

} // namespace

// #89：JPEG / BMP 早帧与条带 TIFF 稀疏预览共用的两个采样辅助（定义在文件后半段）。
namespace {
QSize sparsePreviewSize(const QSize &src, int maxDim, int maxOutRows);
void fillSparsePreviewRow(QImage &out, int outY, const uchar *rows, int rowsCount,
                          int rowStride, int srcW, int channels);
} // namespace

struct JpegRowPump::Impl
{
    QFile file;
    QSize size;
    QColorSpace colorSpace;
    JpegFacts facts;
    bool failed = false;
    int rowsRead = 0;
#ifdef HAS_LIBJPEG
    jpeg_decompress_struct cinfo{};
    JpegErrorMgr err{};
    JpegIo io{};
    std::vector<JOCTET> buffer;
    bool created = false;
#endif
};

JpegRowPump::JpegRowPump(const QString &path)
    : m_impl(std::make_unique<Impl>())
{
    m_impl->file.setFileName(path);
}

JpegRowPump::~JpegRowPump()
{
#ifdef HAS_LIBJPEG
    if (m_impl->created) {
        jpeg_destroy_decompress(&m_impl->cinfo);
    }
#endif
}

bool JpegRowPump::open(QString *err)
{
#ifdef HAS_LIBJPEG
    Impl *d = m_impl.get();
    if (!d->file.open(QIODevice::ReadOnly)) {
        d->failed = true;
        if (err) *err = QStringLiteral("open failed");
        return false;
    }
    d->buffer.resize(kJpegBufferBytes);
    d->io.file = &d->file;
    d->io.buffer = d->buffer.data();
    d->io.pub.init_source = [](j_decompress_ptr) {};
    d->io.pub.fill_input_buffer = jpegFillInput;
    d->io.pub.skip_input_data = jpegSkipInput;
    d->io.pub.resync_to_restart = jpeg_resync_to_restart;
    d->io.pub.term_source = jpegTermSource;

    d->cinfo.err = jpeg_std_error(&d->err.pub);
    d->err.pub.error_exit = jpegErrorExit;
    d->err.pub.output_message = jpegSilentMessage;
    if (setjmp(d->err.jump)) {
        d->failed = true;
        if (err) *err = QStringLiteral("libjpeg error");
        return false;
    }
    jpeg_create_decompress(&d->cinfo);
    d->created = true;
    // APP1=EXIF Orientation，APP2=ICC_PROFILE；都必须在上面的 read_header 前登记。
    jpeg_save_markers(&d->cinfo, JPEG_APP0 + 1, 0xFFFF);
    jpeg_save_markers(&d->cinfo, JPEG_APP0 + 2, 0xFFFF);
    d->cinfo.src = &d->io.pub;
    jpeg_read_header(&d->cinfo, TRUE);

    JpegFacts &f = d->facts;
    f.valid = true;
    f.width = int(d->cinfo.image_width);
    f.height = int(d->cinfo.image_height);
    f.components = int(d->cinfo.num_components);
    f.progressive = jpeg_has_multiple_scans(&d->cinfo) != FALSE;
    f.arithmetic = d->cinfo.arith_code != FALSE;
    f.colorSpace = int(d->cinfo.jpeg_color_space);
    f.orientation = orientationFromMarkers(&d->cinfo);

    // 结构性白名单（与 ICC/Orientation 策略无关，进得越早越安全）：
    // progressive/算术编码不可流式，CMYK/YCCK 无法按 JCS_RGB 直接出 3 通道。
    if (f.progressive || f.arithmetic) {
        d->failed = true;
        if (err) {
            *err = QString::fromLatin1(f.progressive ? "progressive jpeg" : "arithmetic jpeg");
        }
        return false;
    }
    if (f.components != 1 && f.components != 3) {
        d->failed = true;
        if (err) *err = QStringLiteral("unsupported jpeg components");
        return false;
    }
    if (d->cinfo.jpeg_color_space != JCS_GRAYSCALE && d->cinfo.jpeg_color_space != JCS_RGB
        && d->cinfo.jpeg_color_space != JCS_YCbCr) {
        d->failed = true;
        if (err) *err = QStringLiteral("unsupported jpeg colorspace");
        return false;
    }
    d->cinfo.out_color_space = JCS_RGB;
    jpeg_start_decompress(&d->cinfo);
    // ICC 解析放在最后一次可能 longjmp 的 libjpeg 调用之后：这样 setjmp 保护区里
    // 不再有 QByteArray/QColorSpace 这类非平凡局部对象跨 longjmp，消除 C++ UB。
    {
        const QByteArray icc = iccProfileFromMarkers(&d->cinfo);
        if (!icc.isEmpty()) {
            const QColorSpace cs = QColorSpace::fromIccProfile(icc);
            // 无效 / == sRGB 都按 DisplayFrame 同口径直通：不转换也不设色彩空间。
            if (cs.isValid() && cs != QColorSpace::SRgb) {
                f.hasIcc = true;
                f.icc = cs;
                d->colorSpace = cs;
            }
        }
    }
    if (d->cinfo.output_components != 3) {
        d->failed = true;
        if (err) *err = QStringLiteral("jpeg output is not rgb");
        return false;
    }
    d->size = QSize(int(d->cinfo.output_width), int(d->cinfo.output_height));
    return true;
#else
    Q_UNUSED(err);
    m_impl->failed = true;
    return false;
#endif
}

QSize JpegRowPump::size() const
{
    return m_impl->size;
}

QColorSpace JpegRowPump::colorSpace() const
{
    return m_impl->colorSpace;
}

int JpegRowPump::channels() const
{
    return 3;
}

int JpegRowPump::readRows(int want, uchar *dst, QString *err)
{
#ifdef HAS_LIBJPEG
    Impl *d = m_impl.get();
    if (!dst || want <= 0) {
        return 0;
    }
    if (d->failed) {
        if (err) *err = QStringLiteral("pump not open");
        return -1;
    }
    if (d->rowsRead >= d->size.height()) {
        return 0;
    }
    if (setjmp(d->err.jump)) {
        d->failed = true;
        if (err) *err = QStringLiteral("libjpeg error");
        return -1;
    }
    const int width = d->size.width();
    const int height = d->size.height();
    int n = 0;
    for (; n < want && d->rowsRead < height; ++n) {
        JSAMPROW row = dst + size_t(n) * size_t(width) * 3;
        if (jpeg_read_scanlines(&d->cinfo, &row, 1) != 1) {
            break;   // 截断/挂起：按 EOF 处理，交由上层行数校验回落
        }
        ++d->rowsRead;
    }
    if (d->io.eoiInserted) {
        // 扫描数据没读完就 EOF，jpegFillInput 注入了伪 EOI。libjpeg 会据此“伪造”
        // 剩余行并照常返回，若只管行数就会把伪行写成 complete=1 的残缺金字塔。
        // 这里显式判失败，交给 TileBuilder 回落整图。
        d->failed = true;
        if (err) *err = QStringLiteral("jpeg truncated");
        return -1;
    }
    if (d->rowsRead >= height) {
        jpeg_finish_decompress(&d->cinfo);
    }
    return n;
#else
    Q_UNUSED(want);
    Q_UNUSED(dst);
    Q_UNUSED(err);
    return -1;
#endif
}

const JpegFacts &JpegRowPump::facts() const
{
    return m_impl->facts;
}

bool JpegRowPump::buildEarlyFrame(int maxDim, int maxRows, const std::atomic<bool> *cancel,
                                  QImage *image, QString *err)
{
    if (image) {
        *image = QImage();
    }
    if (err) {
        err->clear();
    }
#ifdef HAS_LIBJPEG
    Impl *d = m_impl.get();
    if (!d || d->failed || d->size.isEmpty() || maxDim <= 0 || maxRows <= 0) {
        return false;
    }
    const QSize outSize = sparsePreviewSize(d->size, maxDim, maxRows);
    if (!outSize.isValid() || outSize.isEmpty()) {
        return false;
    }
    const int outW = outSize.width();
    const int outH = outSize.height();

    // 选仍能盖住预览的最小缩放分母：1/8 最省，缩完不够再退 1/4、1/2。
    int denom = 0;
    int scaledW = 0;
    int scaledH = 0;
    for (int candidate : {8, 4, 2}) {
        const int w = (d->size.width() + candidate - 1) / candidate;
        const int h = (d->size.height() + candidate - 1) / candidate;
        if (w >= outW && h >= outH) {
            denom = candidate;
            scaledW = w;
            scaledH = h;
            break;
        }
    }
    if (denom == 0) {
        return false;   // 1/2 都盖不住预览：这种尺寸本来就不需要早帧
    }

    // 非平凡对象一律在 setjmp 之前构造：longjmp 只跳回本函数栈帧，这些对象仍然
    // 存活并正常析构；setjmp 之后只留 POD 局部量。
    QFile file(d->file.fileName());
    std::vector<JOCTET> buffer(kJpegBufferBytes);
    JpegIo io{};
    jpeg_decompress_struct cinfo{};
    JpegErrorMgr jerr{};
    QImage preview(outSize, QImage::Format_RGB32);
    const int maxWinRows = scaledH / outH + 2;
    std::vector<uchar> window(size_t(qMax(1, maxWinRows)) * size_t(scaledW) * 3);
    volatile bool created = false;
    if (!file.open(QIODevice::ReadOnly) || preview.isNull() || window.empty()) {
        return false;
    }
    io.file = &file;
    io.buffer = buffer.data();
    io.pub.init_source = [](j_decompress_ptr) {};
    io.pub.fill_input_buffer = jpegFillInput;
    io.pub.skip_input_data = jpegSkipInput;
    io.pub.resync_to_restart = jpeg_resync_to_restart;
    io.pub.term_source = jpegTermSource;
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = jpegErrorExit;
    jerr.pub.output_message = jpegSilentMessage;

    if (setjmp(jerr.jump)) {
        if (created) {
            jpeg_destroy_decompress(&cinfo);
        }
        return false;
    }
    jpeg_create_decompress(&cinfo);
    created = true;
    cinfo.src = &io.pub;
    jpeg_read_header(&cinfo, TRUE);
    cinfo.out_color_space = JCS_RGB;
    cinfo.scale_num = 1;
    cinfo.scale_denom = denom;
    jpeg_start_decompress(&cinfo);
    if (int(cinfo.output_width) != scaledW || int(cinfo.output_height) != scaledH
        || cinfo.output_components != 3) {
        jpeg_destroy_decompress(&cinfo);
        return false;
    }

    const int rowBytes = scaledW * 3;
    int scaledRow = 0;
    for (int j = 0; j < outH; ++j) {
        if (cancel && cancel->load()) {
            jpeg_destroy_decompress(&cinfo);
            return false;
        }
        const int r0 = int(qint64(j) * scaledH / outH);
        int r1 = int(qint64(j + 1) * scaledH / outH);
        if (r1 <= r0) {
            r1 = r0 + 1;
        }
        r1 = qMin(r1, scaledH);
        int n = 0;
        for (; scaledRow < r1; ++scaledRow, ++n) {
            if (n >= maxWinRows) {
                jpeg_destroy_decompress(&cinfo);
                return false;   // 窗口按上界分配，绝不越界写
            }
            JSAMPROW row = window.data() + size_t(n) * size_t(rowBytes);
            if (jpeg_read_scanlines(&cinfo, &row, 1) != 1) {
                jpeg_destroy_decompress(&cinfo);
                return false;
            }
        }
        if (n <= 0) {
            jpeg_destroy_decompress(&cinfo);
            return false;
        }
        fillSparsePreviewRow(preview, j, window.data(), n, rowBytes, scaledW, 3);
    }
    jpeg_destroy_decompress(&cinfo);
    if (io.eoiInserted) {
        return false;   // 截断文件：不给假早帧，交给全量遍判失败回落
    }

    // 与条带 TIFF 早帧同口径：预览先在源色彩空间采样，收尾再用同一个 ICC 转 sRGB。
    if (d->colorSpace.isValid() && d->colorSpace != QColorSpace::SRgb) {
        preview.setColorSpace(d->colorSpace);
        preview.convertToColorSpace(QColorSpace::SRgb);
        if (preview.isNull()) {
            return false;
        }
    }
    preview.setText(QStringLiteral("soleview/sourceWidth"), QString::number(d->size.width()));
    preview.setText(QStringLiteral("soleview/sourceHeight"), QString::number(d->size.height()));
    preview.setText(QStringLiteral("soleview/previewKind"), QStringLiteral("jpeg-scaled"));
    preview.setText(QStringLiteral("soleview/previewRows"), QString::number(outH));
    if (image) {
        *image = preview;
    }
    return true;
#else
    Q_UNUSED(maxDim);
    Q_UNUSED(maxRows);
    Q_UNUSED(cancel);
    return false;
#endif
}

namespace {

// 把一行 BMP 原始像素（stride 字节）转成紧密 RGB888；readRows 与早帧共用同一口径。
void convertBmpRow(const uchar *src, uchar *out, int width, int bpp,
                   const QVector<QRgb> &palette)
{
    if (bpp == 24) {
        for (int x = 0; x < width; ++x) {
            const uchar *p = src + size_t(x) * 3;
            out[size_t(x) * 3 + 0] = p[2];
            out[size_t(x) * 3 + 1] = p[1];
            out[size_t(x) * 3 + 2] = p[0];
        }
    } else if (bpp == 32) {
        // 第 4 字节按 Windows 惯例一律忽略（即使非 255 也视作不透明）。
        for (int x = 0; x < width; ++x) {
            const uchar *p = src + size_t(x) * 4;
            out[size_t(x) * 3 + 0] = p[2];
            out[size_t(x) * 3 + 1] = p[1];
            out[size_t(x) * 3 + 2] = p[0];
        }
    } else if (bpp == 8) {
        for (int x = 0; x < width; ++x) {
            const QRgb c = palette.at(src[x]);
            out[size_t(x) * 3 + 0] = uchar(qRed(c));
            out[size_t(x) * 3 + 1] = uchar(qGreen(c));
            out[size_t(x) * 3 + 2] = uchar(qBlue(c));
        }
    } else if (bpp == 4) {
        for (int x = 0; x < width; ++x) {
            const uchar byte = src[x >> 1];
            const int idx = (x & 1) ? int(byte & 0x0F) : int(byte >> 4);
            const QRgb c = palette.at(idx);
            out[size_t(x) * 3 + 0] = uchar(qRed(c));
            out[size_t(x) * 3 + 1] = uchar(qGreen(c));
            out[size_t(x) * 3 + 2] = uchar(qBlue(c));
        }
    } else {   // 1bpp：bit7 是行内第一个像素
        for (int x = 0; x < width; ++x) {
            const uchar byte = src[x >> 3];
            const int idx = (byte >> (7 - (x & 7))) & 1;
            const QRgb c = palette.at(idx);
            out[size_t(x) * 3 + 0] = uchar(qRed(c));
            out[size_t(x) * 3 + 1] = uchar(qGreen(c));
            out[size_t(x) * 3 + 2] = uchar(qBlue(c));
        }
    }
}

} // namespace

struct BmpRowPump::Impl
{
    QFile file;
    QSize size;
    BmpFacts facts;
    int stride = 0;
    QVector<QRgb> palette;
    int rowsRead = 0;
    bool failed = false;
    std::vector<uchar> block;
};

BmpRowPump::BmpRowPump(const QString &path)
    : m_impl(std::make_unique<Impl>())
{
    m_impl->file.setFileName(path);
}

BmpRowPump::~BmpRowPump() = default;

bool BmpRowPump::open(QString *err)
{
    Impl *d = m_impl.get();
    if (!d->file.open(QIODevice::ReadOnly)) {
        d->failed = true;
        if (err) *err = QStringLiteral("open failed");
        return false;
    }
    BmpFacts f;
    if (!parseBmpHeader(d->file, &f) || !bmpTileEligible(f)) {
        d->failed = true;
        if (err) *err = QStringLiteral("unsupported bmp");
        return false;
    }
    d->facts = f;
    d->stride = int(((qint64(f.bitsPerPixel) * qint64(f.width) + 31) / 32) * 4);
    const qint64 dataBytes = qint64(d->stride) * qint64(f.height);
    if (f.pixelOffset <= 0 || f.pixelOffset + dataBytes > d->file.size()) {
        d->failed = true;
        if (err) *err = QStringLiteral("bmp truncated");
        return false;
    }
    if (f.bitsPerPixel <= 8) {
        // 调色板按 2^bpp 定长预置全黑：畸形 BMP 的 biClrUsed 可以小于索引取值域，
        // 若按 biClrUsed 缩容，像素索引就会越过 palette 末尾越界读。定长后任何
        // 1/4/8bpp 索引天然在界内，文件里缺的项保持 qRgb(0,0,0)。
        const int paletteSize = 1 << f.bitsPerPixel;
        const int count = f.colorsUsed > 0
                              ? int(qMin<quint32>(f.colorsUsed, 256))
                              : paletteSize;
        const int fill = qMin(count, paletteSize);
        const qint64 paletteOffset = 14 + qint64(f.headerSize);
        d->palette.resize(paletteSize);
        d->palette.fill(qRgb(0, 0, 0));
        if (!d->file.seek(paletteOffset)) {
            d->failed = true;
            if (err) *err = QStringLiteral("bmp palette seek");
            return false;
        }
        QByteArray entries = d->file.read(qint64(fill) * 4);
        if (entries.size() < fill * 4) {
            d->failed = true;
            if (err) *err = QStringLiteral("bmp palette short");
            return false;
        }
        const uchar *p = reinterpret_cast<const uchar *>(entries.constData());
        for (int i = 0; i < fill; ++i) {
            d->palette[i] = qRgb(p[i * 4 + 2], p[i * 4 + 1], p[i * 4 + 0]);
        }
    }
    d->size = QSize(f.width, f.height);
    return true;
}

QSize BmpRowPump::size() const
{
    return m_impl->size;
}

QColorSpace BmpRowPump::colorSpace() const
{
    return QColorSpace();   // 非 sRGB 标记的 BMP 已在 probe 阶段回落
}

int BmpRowPump::channels() const
{
    return 3;
}

int BmpRowPump::readRows(int want, uchar *dst, QString *err)
{
    Impl *d = m_impl.get();
    if (!dst || want <= 0) {
        return 0;
    }
    if (d->failed) {
        if (err) *err = QStringLiteral("pump not open");
        return -1;
    }
    const int height = d->size.height();
    if (d->rowsRead >= height) {
        return 0;
    }
    const int n = qMin(want, height - d->rowsRead);
    const int stride = d->stride;
    const qint64 blockBytes = qint64(n) * qint64(stride);
    // bottom-up 的「输出行 y0..y0+n-1」在文件里是连续的一段（自下而上），
    // 一次 seek + 一次 read 整带读入，再按行反序；绝不逐行 seek。
    const qint64 blockStart = d->facts.topDown
                                  ? d->facts.pixelOffset + qint64(d->rowsRead) * stride
                                  : d->facts.pixelOffset
                                        + qint64(height - (d->rowsRead + n)) * stride;
    d->block.resize(size_t(blockBytes));
    if (!d->file.seek(blockStart)
        || d->file.read(reinterpret_cast<char *>(d->block.data()), blockBytes) != blockBytes) {
        d->failed = true;
        if (err) *err = QStringLiteral("bmp read short");
        return -1;
    }
    const int width = d->size.width();
    const int bpp = d->facts.bitsPerPixel;
    for (int i = 0; i < n; ++i) {
        const uchar *src = d->block.data()
                           + size_t(d->facts.topDown ? i : (n - 1 - i)) * size_t(stride);
        uchar *out = dst + size_t(i) * size_t(width) * 3;
        convertBmpRow(src, out, width, bpp, d->palette);
    }
    d->rowsRead += n;
    return n;
}

const BmpFacts &BmpRowPump::facts() const
{
    return m_impl->facts;
}

bool BmpRowPump::buildEarlyFrame(int maxDim, int maxRows, const std::atomic<bool> *cancel,
                                 QImage *image, QString *err)
{
    if (image) {
        *image = QImage();
    }
    if (err) {
        err->clear();
    }
    Impl *d = m_impl.get();
    if (!d || d->failed || d->size.isEmpty() || maxDim <= 0 || maxRows <= 0) {
        return false;
    }
    const int W = d->size.width();
    const int H = d->size.height();
    const int stride = d->stride;
    if (W <= 0 || H <= 0 || stride <= 0) {
        return false;
    }
    const QSize outSize = sparsePreviewSize(d->size, maxDim, maxRows);
    if (!outSize.isValid() || outSize.isEmpty()) {
        return false;
    }
    QImage preview(outSize, QImage::Format_RGB32);
    if (preview.isNull()) {
        return false;
    }
    // 独立只读句柄：绝不与主句柄共用 QFile 位置状态（主句柄正在顺序全量遍）。
    QFile f(d->file.fileName());
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    const qint64 fileSize = f.size();
    std::vector<uchar> raw(static_cast<size_t>(stride));
    std::vector<uchar> rgb(size_t(W) * 3);
    const int bpp = d->facts.bitsPerPixel;
    for (int j = 0; j < outSize.height(); ++j) {
        if (cancel && cancel->load()) {
            return false;
        }
        const int srcY = outSize.height() > 1
                             ? int(qint64(j) * (H - 1) / (outSize.height() - 1))
                             : 0;
        const qint64 rowIndex = d->facts.topDown ? qint64(srcY) : qint64(H - 1 - srcY);
        const qint64 off = d->facts.pixelOffset + rowIndex * qint64(stride);
        if (off < 0 || qint64(stride) > fileSize || off > fileSize - qint64(stride)) {
            return false;
        }
        if (!f.seek(off)
            || f.read(reinterpret_cast<char *>(raw.data()), qint64(stride)) != qint64(stride)) {
            return false;
        }
        convertBmpRow(raw.data(), rgb.data(), W, bpp, d->palette);
        fillSparsePreviewRow(preview, j, rgb.data(), 1, W * 3, W, 3);
    }
    preview.setText(QStringLiteral("soleview/sourceWidth"), QString::number(W));
    preview.setText(QStringLiteral("soleview/sourceHeight"), QString::number(H));
    preview.setText(QStringLiteral("soleview/previewKind"), QStringLiteral("bmp-sparse"));
    preview.setText(QStringLiteral("soleview/previewRows"),
                    QString::number(outSize.height()));
    if (image) {
        *image = preview;
    }
    return true;
}

// ======================= M3：条带 TIFF =======================

namespace {

// 多线程条带解码的门槛（巨图才值得并行；小图并行只会把带宽浪费在调度上）。
//
// 阈值放宽（用户反馈「50MP–1.2GP 的大 TIFF 还在走单核」）：
//   * kDefaultMtMinPixels 16 MP → 4 MP：4 MP 以上的条带 TIFF 已经值得并行，
//     16 MP 门槛把绝大多数合理尺寸的大图挡在单核路径上。
//   * kMtMinStrips 32 → 8：条带数少但每条带够大时，多 worker 仍能吃到并行收益。
//   * kMaxMtStripBytes 8 MiB → 64 MiB：宽幅大图（如 1.2 GP）单条带很容易超过
//     8 MiB，之前会直接退回单核；每个 worker 只解自己那几个条带，缓冲上限按
//     「worker 数 × 单条带」仍受 MemoryBudgetLedger 约束。
//   * kMtMinBandStrips 4 → 2：一次 band 只跨 2 条带时也允许并行，减少小 band
//     退回单核的机会。
constexpr quint64 kDefaultMtMinPixels = 4000000ULL;    // 4 MP
constexpr int kMtMinStrips = 8;                         // 至少 8 条带
constexpr qint64 kMaxMtStripBytes = 64LL << 20;        // 单条带解码缓冲 ≤ 64 MiB
constexpr int kMtMinBandStrips = 2;                    // 本次至少 2 条待解码条带

// 测试注入的像素阈值（0 = 恢复默认）。生产路径从不写它。
std::atomic<quint64> g_mtMinPixels{kDefaultMtMinPixels};

quint64 mtMinPixels()
{
    const quint64 v = g_mtMinPixels.load(std::memory_order_relaxed);
    return v > 0 ? v : kDefaultMtMinPixels;
}

} // namespace

struct TiffStripRowPump::Impl
{
    QString path;
    QFile *file = nullptr;
    QByteArray name;     // TIFFClientOpen 保存 name 指针，必须活到 TIFFClose
    QSize size;
    QColorSpace colorSpace;
    int channels = 3;
    quint64 rowBytes = 0;
    int rowsRead = 0;
    int rowsPerStrip = 0;
    bool failed = false;
    bool alphaSeen = false;
    // 单条带未压缩整图：直接 QFile::seek+read，绕开 libtiff 整条带缓冲。
    bool bypass = false;
    qint64 stripOffset = 0;

    // 冷 miss 首帧解出的条带：仅存活到全量遍消费完，键是条带号。
    struct CachedStrip
    {
        QByteArray bytes;
        int rows = 0;
    };
    QHash<int, CachedStrip> previewCache;
    qint64 previewCacheBytes = 0;

    void clearPreviewCache()
    {
        previewCache.clear();
        previewCacheBytes = 0;
    }
#ifdef HAS_LIBTIFF
    TIFF *tif = nullptr;

    // 并发 worker 的独立只读句柄（每个 worker 一把，绝不跨线程共享 TIFF*）。
    struct MtWorker
    {
        QFile *file = nullptr;
        QByteArray name;
        TIFF *tif = nullptr;
    };
    std::vector<MtWorker> mtWorkers;

    void closeMtWorkers()
    {
        for (MtWorker &w : mtWorkers) {
            if (w.tif) {
                TIFFClose(w.tif);
                w.tif = nullptr;
            }
            delete w.file;
            w.file = nullptr;
        }
        mtWorkers.clear();
    }

    // 解一条带：把 [startRow, startRow+rowCount) 与本条带交集的行写进 dst（行距 rowBytes）。
    // 条带首行在 startRow 之前的行顺序解到 scratchRow —— LZW/Deflate + Predictor 这类
    // 有状态解压必须在一个条带内部从首行走到目标行；条带之间在 TIFF 文件里彼此独立，
    // 因此不同 worker 各解各的条带零冲突。
    bool decodeStripInto(TIFF *wtif, int strip, uchar *dst, int startRow, int rowCount,
                         uchar *scratchRow) const
    {
        const int height = size.height();
        const int rps = qMax(1, rowsPerStrip);
        // 行号必须落在 int 内：open() 已拒绝 int 溢出的尺寸，这里只是最后的防线。
        const qint64 sStart64 = qint64(strip) * qint64(rps);
        if (sStart64 < 0 || sStart64 > qint64(height)) {
            return false;
        }
        const int sStart = int(sStart64);
        const int sEnd = int(qMin<qint64>(height, sStart64 + rps));
        const int readUntil = qMin(sEnd, startRow + rowCount);
        for (int r = sStart; r < readUntil; ++r) {
            uchar *target = (r >= startRow)
                                ? (dst + size_t(r - startRow) * size_t(rowBytes))
                                : scratchRow;
            if (TIFFReadScanline(wtif, target, uint32_t(r)) < 0) {
                return false;
            }
        }
        return true;
    }

    // 延迟打开最多 count 个独立只读句柄；返回实际可用数量（不足 2 个即视为不可并行）。
    int ensureMtWorkers(int count)
    {
        while (int(mtWorkers.size()) < count) {
            mtWorkers.emplace_back();
            MtWorker &w = mtWorkers.back();
            QString openErr;
            w.tif = TiffIo::open(path, &w.file, &w.name, &openErr);
            if (!w.tif) {
                mtWorkers.pop_back();
                break;
            }
        }
        return int(mtWorkers.size());
    }

    // 统一解码一组条带到 [startRow, startRow+rowCount) 对应的 dst 中：
    // 达阈值走阈值门控多线程，否则单线程顺序走主句柄。readRows 与 readRowRange 共用。
    bool decodeStripList(const QVector<int> &strips, uchar *dst, int startRow, int rowCount)
    {
        if (strips.isEmpty()) {
            return true;
        }
        const int height = size.height();
        const int rps = qMax(1, rowsPerStrip);
        const int stripCount = qMax(1, (height + rps - 1) / rps);
        const qint64 stripBytes = qint64(rps) * qint64(rowBytes);
        const int workers = qBound(1, QThread::idealThreadCount() - 2, 6);
        const bool mtEligible =
            !bypass && workers > 1 && stripCount >= kMtMinStrips && stripBytes > 0
            && stripBytes <= kMaxMtStripBytes
            && quint64(size.width()) * quint64(height) >= mtMinPixels()
            && strips.size() >= kMtMinBandStrips;
        if (mtEligible) {
            const int wantHandles = qMin(workers, int(strips.size()));
            const int handles = ensureMtWorkers(wantHandles);
            if (handles >= 2) {
                std::atomic<bool> mtFailed{false};
                const int slices = qMin(handles, int(strips.size()));
                QVector<int> sliceIds(slices);
                for (int i = 0; i < slices; ++i) {
                    sliceIds[i] = i;
                }
                const int total = int(strips.size());
                QtConcurrent::blockingMap(sliceIds, [&](int &k) {
                    if (mtFailed.load(std::memory_order_relaxed)) {
                        return;
                    }
                    const int begin = total * k / slices;
                    const int end = total * (k + 1) / slices;
                    if (begin >= end) {
                        return;
                    }
                    std::vector<uchar> scratchRow(size_t(rowBytes), uchar(0));
                    TIFF *wtif = mtWorkers[size_t(k)].tif;
                    for (int si = begin; si < end; ++si) {
                        if (mtFailed.load(std::memory_order_relaxed)) {
                            return;
                        }
                        if (!decodeStripInto(wtif, strips.at(si), dst, startRow, rowCount,
                                             scratchRow.data())) {
                            mtFailed.store(true, std::memory_order_relaxed);
                            return;
                        }
                    }
                });
                return !mtFailed.load(std::memory_order_relaxed);
            }
        }
        std::vector<uchar> scratchRow(size_t(rowBytes), uchar(0));
        for (int s : strips) {
            if (!decodeStripInto(tif, s, dst, startRow, rowCount, scratchRow.data())) {
                return false;
            }
        }
        return true;
    }
#endif
    ~Impl()
    {
#ifdef HAS_LIBTIFF
        closeMtWorkers();
        if (tif) {
            TIFFClose(tif);
            tif = nullptr;
        }
#endif
        delete file;
        file = nullptr;
    }
};

TiffStripRowPump::TiffStripRowPump(const QString &path)
    : m_impl(std::make_unique<Impl>())
{
    m_impl->path = path;
}

TiffStripRowPump::~TiffStripRowPump() = default;

bool TiffStripRowPump::open(QString *err)
{
#ifdef HAS_LIBTIFF
    Impl *d = m_impl.get();
    QString openErr;
    QByteArray name;
    d->tif = TiffIo::open(d->path, &d->file, &name, &openErr);
    if (!d->tif) {
        d->failed = true;
        if (err) *err = openErr.isEmpty() ? QStringLiteral("tiff-open-failed") : openErr;
        return false;
    }
    d->name = name;

    uint32_t w = 0;
    uint32_t h = 0;
    if (!TIFFGetField(d->tif, TIFFTAG_IMAGEWIDTH, &w)
        || !TIFFGetField(d->tif, TIFFTAG_IMAGELENGTH, &h) || w == 0 || h == 0) {
        d->failed = true;
        if (err) *err = QStringLiteral("tiff-dimensions");
        return false;
    }
    // 尺寸防御：int() 之前先按 uint32 判界，否则 262144 以上的病态尺寸会静默截断。
    if (w > uint32_t(std::numeric_limits<int>::max())
        || h > uint32_t(std::numeric_limits<int>::max())) {
        d->failed = true;
        if (err) *err = QStringLiteral("tiff-dimensions");
        return false;
    }
    if (TIFFIsTiled(d->tif)) {
        d->failed = true;
        if (err) *err = QStringLiteral("tiff-tiled");
        return false;
    }
    uint16_t bps = 0;
    uint16_t spp = 0;
    uint16_t compression = 0;
    uint16_t photometric = 0;
    uint16_t planar = 1;
    uint16_t sampleFormat = 1;
    uint32_t rowsPerStrip = 0;
    uint16_t orient = 1;
    TIFFGetFieldDefaulted(d->tif, TIFFTAG_BITSPERSAMPLE, &bps);
    TIFFGetFieldDefaulted(d->tif, TIFFTAG_SAMPLESPERPIXEL, &spp);
    TIFFGetFieldDefaulted(d->tif, TIFFTAG_COMPRESSION, &compression);
    TIFFGetFieldDefaulted(d->tif, TIFFTAG_PHOTOMETRIC, &photometric);
    TIFFGetFieldDefaulted(d->tif, TIFFTAG_PLANARCONFIG, &planar);
    TIFFGetFieldDefaulted(d->tif, TIFFTAG_SAMPLEFORMAT, &sampleFormat);
    TIFFGetFieldDefaulted(d->tif, TIFFTAG_ROWSPERSTRIP, &rowsPerStrip);
    // 条带流式路径用 TIFFReadScanline 原样读、不做旋转：2/3/4 由显示层项目变换
    // 表达（像素不动），5..8 含 90° 转置无法流式，交回整图路径（QImageReader 会转向）。
    TIFFGetFieldDefaulted(d->tif, TIFFTAG_ORIENTATION, &orient);
    if (orient < 1 || orient > 4) {
        d->failed = true;
        if (err) *err = QStringLiteral("tiff-orientation");
        return false;
    }
    if (bps != 8 || planar != PLANARCONFIG_CONTIG || sampleFormat != SAMPLEFORMAT_UINT
        || photometric != PHOTOMETRIC_RGB) {
        d->failed = true;
        if (err) *err = QStringLiteral("tiff-unsupported-layout");
        return false;
    }
    if (spp == 3) {
        d->channels = 3;
    } else if (spp == 4) {
        uint16_t extraCount = 0;
        uint16_t *extra = nullptr;
        int extra0 = -1;
        if (TIFFGetField(d->tif, TIFFTAG_EXTRASAMPLES, &extraCount, &extra)
            && extraCount > 0 && extra) {
            extra0 = int(extra[0]);
        }
        if (extra0 != EXTRASAMPLE_UNASSALPHA) {
            d->failed = true;
            if (err) *err = QStringLiteral("tiff-alpha-not-unassoc");
            return false;
        }
        d->channels = 4;
    } else {
        d->failed = true;
        if (err) *err = QStringLiteral("tiff-unsupported-samples");
        return false;
    }

    const tmsize_t scan = TIFFScanlineSize(d->tif);
    if (scan <= 0 || quint64(scan) < quint64(w) * quint64(d->channels)) {
        d->failed = true;
        if (err) *err = QStringLiteral("tiff-scanline-size");
        return false;
    }
    d->rowBytes = quint64(scan);
    d->size = QSize(int(w), int(h));
    d->rowsPerStrip = int(rowsPerStrip > 0 ? rowsPerStrip : h);

    // ICC：只有可解析且非 sRGB 才设 colorSpace（与 DisplayFrame 同口径直通）。
    uint32_t iccCount = 0;
    void *iccData = nullptr;
    if (TIFFGetField(d->tif, TIFFTAG_ICCPROFILE, &iccCount, &iccData)
        && iccCount > 0 && iccData) {
        const QColorSpace cs = QColorSpace::fromIccProfile(
            QByteArray(static_cast<const char *>(iccData), int(iccCount)));
        if (cs.isValid() && cs != QColorSpace::SRgb) {
            d->colorSpace = cs;
        }
    }

    // 单条带未压缩（rps>=height）：libtiff 会为整条带申请 height*rowBytes 的缓冲
    // （potw1849a 18281×10283 即 564 MB）。改为记下条带偏移，readRows 直接 seek+read。
    if (compression == COMPRESSION_NONE && int(rowsPerStrip) >= int(h)) {
        const uint64_t off = TIFFGetStrileOffset(d->tif, 0);
        const uint64_t cnt = TIFFGetStrileByteCount(d->tif, 0);
        const quint64 need = quint64(h) * quint64(d->rowBytes);
        const quint64 fsz = quint64(d->file->size());
        // 严格 64 位防溢出：off <= fsz && need <= fsz - off && cnt >= need。
        if (off <= fsz && need <= fsz - off && cnt >= need) {
            d->bypass = true;
            d->stripOffset = qint64(off);
        }
    }
    return true;
#else
    Q_UNUSED(err);
    m_impl->failed = true;
    return false;
#endif
}

QSize TiffStripRowPump::size() const
{
    return m_impl->size;
}

QColorSpace TiffStripRowPump::colorSpace() const
{
    return m_impl->colorSpace;
}

int TiffStripRowPump::channels() const
{
    return m_impl->channels;
}

int TiffStripRowPump::readRows(int want, uchar *dst, QString *err)
{
    Impl *d = m_impl.get();
    if (!dst || want <= 0) {
        return 0;
    }
    if (d->failed) {
        if (err) *err = QStringLiteral("pump not open");
        return -1;
    }
    const int height = d->size.height();
    if (d->rowsRead >= height) {
        return 0;
    }
    const int n = qMin(want, height - d->rowsRead);
    const int startRow = d->rowsRead;
    const quint64 step = d->rowBytes;
    const int channels = d->channels;

    if (d->bypass) {
        const qint64 off = d->stripOffset + qint64(startRow) * qint64(step);
        const qint64 wantBytes = qint64(n) * qint64(step);
        if (!d->file->seek(off)
            || d->file->read(reinterpret_cast<char *>(dst), wantBytes) != wantBytes) {
            d->failed = true;
            if (err) *err = QStringLiteral("tiff-strip-read-short");
            return -1;
        }
        // alpha 汇总在统一的尾部扫描里做（与逐行扫描等价）。
        if (channels == 4 && !d->alphaSeen) {
            const int width = d->size.width();
            for (int i = 0; i < n && !d->alphaSeen; ++i) {
                const uchar *row = dst + size_t(i) * size_t(step);
                for (int x = 0; x < width; ++x) {
                    if (row[size_t(x) * 4 + 3] != 255) {
                        d->alphaSeen = true;
                        break;
                    }
                }
            }
        }
        d->rowsRead += n;
        return n;
    }

#ifdef HAS_LIBTIFF
    if (!d->tif) {
        d->failed = true;
        if (err) *err = QStringLiteral("pump not open");
        return -1;
    }
    const int rps = qMax(1, d->rowsPerStrip);
    // ① 首帧预览缓存的条带逐行命中；未命中的行按条带号聚合成待解码条带。
    //    条带号随行号单调递增，同一行的条带只入列一次。
    QVector<int> uncachedStrips;
    for (int i = 0; i < n; ++i) {
        const int rowIndex = startRow + i;
        uchar *row = dst + size_t(i) * size_t(step);
        const int strip = rowIndex / rps;
        auto it = d->previewCache.find(strip);
        if (it != d->previewCache.end()) {
            Impl::CachedStrip &cs = it.value();
            const int inStrip = rowIndex - strip * rps;
            const qint64 need = qint64(inStrip + 1) * qint64(step);
            if (inStrip >= 0 && inStrip < cs.rows && need <= qint64(cs.bytes.size())) {
                std::memcpy(row, cs.bytes.constData() + size_t(inStrip) * size_t(step),
                            size_t(step));
                // 整条带消费完即释放，峰值只保留尚未读到的采样条带。
                if (inStrip + 1 >= cs.rows) {
                    d->previewCacheBytes -= qint64(cs.bytes.size());
                    d->previewCache.erase(it);
                }
                continue;
            }
            // 缓存项不完整：丢弃这一项，退回 libtiff 正常读，绝不拿坏行拼图。
            d->previewCacheBytes -= qint64(cs.bytes.size());
            d->previewCache.erase(it);
        }
        if (uncachedStrips.isEmpty() || uncachedStrips.constLast() != strip) {
            uncachedStrips.append(strip);
        }
    }

    // ② 其余条带交由 decodeStripList（达阈值走多线程，否则单线程顺序解）。
    if (!uncachedStrips.isEmpty() && !d->decodeStripList(uncachedStrips, dst, startRow, n)) {
        d->failed = true;
        if (err) *err = QStringLiteral("tiff-scanline-read-failed");
        return -1;
    }

    // 本次返回的所有行统一过一遍 alpha 扫描（RGBA 头不等于真有透明像素）。
    if (channels == 4 && !d->alphaSeen) {
        const int width = d->size.width();
        for (int i = 0; i < n && !d->alphaSeen; ++i) {
            const uchar *row = dst + size_t(i) * size_t(step);
            for (int x = 0; x < width; ++x) {
                if (row[size_t(x) * 4 + 3] != 255) {
                    d->alphaSeen = true;
                    break;
                }
            }
        }
    }
    d->rowsRead += n;
    return n;
#else
    d->failed = true;
    if (err) *err = QStringLiteral("tiff-unsupported");
    return -1;
#endif
}

bool TiffStripRowPump::readRowRange(int startRow, int rowCount, uchar *dst, QString *err)
{
    Impl *d = m_impl.get();
    if (!d || d->failed || !dst || startRow < 0 || rowCount <= 0) {
        if (err) *err = QStringLiteral("tiff-row-range-invalid");
        return false;
    }
    const int height = d->size.height();
    if (height <= 0 || startRow > height - rowCount) {
        if (err) *err = QStringLiteral("tiff-row-range-out-of-bounds");
        return false;
    }
    const quint64 step = d->rowBytes;
    if (d->bypass) {
        // 单条带未压缩：64 位 seek + read，按行段直取，不经过 libtiff。
        const qint64 off = d->stripOffset + qint64(startRow) * qint64(step);
        const qint64 wantBytes = qint64(rowCount) * qint64(step);
        if (!d->file->seek(off)
            || d->file->read(reinterpret_cast<char *>(dst), wantBytes) != wantBytes) {
            if (err) *err = QStringLiteral("tiff-strip-read-short");
            return false;
        }
        return true;
    }
#ifdef HAS_LIBTIFF
    if (!d->tif) {
        if (err) *err = QStringLiteral("pump not open");
        return false;
    }
    const int rps = qMax(1, d->rowsPerStrip);
    const int strip0 = startRow / rps;
    const int strip1 = (startRow + rowCount - 1) / rps;
    // 按需跳读：只解覆盖该行段的条带（达阈值自动走多线程条带解码），
    // 且绝不改 rowsRead / previewCache。
    QVector<int> strips;
    strips.reserve(strip1 - strip0 + 1);
    for (int s = strip0; s <= strip1; ++s) {
        strips.append(s);
    }
    if (!d->decodeStripList(strips, dst, startRow, rowCount)) {
        if (err) *err = QStringLiteral("tiff-scanline-read-failed");
        return false;
    }
    return true;
#else
    if (err) *err = QStringLiteral("tiff-unsupported");
    return false;
#endif
}

void TiffStripRowPump::setTestMtMinPixels(quint64 minPixels)
{
    // 0 = 恢复默认真值（16 MP）；只供单测在小夹具上验证 MT 等价性。
    g_mtMinPixels.store(minPixels, std::memory_order_relaxed);
}

bool TiffStripRowPump::alphaSeen() const
{
    return m_impl->alphaSeen;
}

namespace {

// 预览目标：长边受限，高度再受采样条带数/缓存预算限制；宽高比始终按源图。
// JPEG / BMP / 条带 TIFF 三种早帧共用（JPEG 与 BMP 不依赖 libtiff）。
QSize sparsePreviewSize(const QSize &src, int maxDim, int maxOutRows)
{
    if (!src.isValid() || src.width() <= 0 || src.height() <= 0 || maxDim <= 0
        || maxOutRows <= 0) {
        return QSize();
    }
    const QSize target = PyramidMath::overviewTargetSize(src, maxDim);
    int outH = qMin(target.height(), maxOutRows);
    int outW = qMax(1, int(qint64(outH) * src.width() / qMax(1, src.height())));
    if (outW > maxDim) {
        outW = maxDim;
        outH = qMax(1, int(qint64(outW) * src.height() / qMax(1, src.width())));
    }
    outH = qBound(1, outH, maxOutRows);
    outW = qBound(1, outW, maxDim);
    return QSize(outW, outH);
}

// 把一个条带窗口（rowsCount 行，紧密 rowStride 字节）按列块盒式平均到预览第 outY 行。
// 4ch 用预乘平均后反预乘，与 Sink::reduceFrom 同口径；3ch 直接均值。
void fillSparsePreviewRow(QImage &out, int outY, const uchar *rows, int rowsCount,
                          int rowStride, int srcW, int channels)
{
    if (outY < 0 || outY >= out.height() || !rows || rowsCount <= 0
        || rowStride <= 0 || srcW <= 0 || (channels != 3 && channels != 4)) {
        return;
    }
    const int outW = out.width();
    QRgb *line = reinterpret_cast<QRgb *>(out.scanLine(outY));
    for (int x = 0; x < outW; ++x) {
        const int sx0 = int(qint64(x) * srcW / outW);
        int sx1 = int(qint64(x + 1) * srcW / outW);
        if (sx1 <= sx0) {
            sx1 = sx0 + 1;
        }
        sx1 = qMin(sx1, srcW);
        if (sx0 < 0 || sx0 >= srcW || sx1 <= sx0) {
            line[x] = qRgba(0, 0, 0, 0);
            continue;
        }
        if (channels == 4) {
            quint64 asum = 0, rsum = 0, gsum = 0, bsum = 0, n = 0;
            for (int yy = 0; yy < rowsCount; ++yy) {
                const uchar *p = rows + size_t(yy) * size_t(rowStride)
                                 + size_t(sx0) * 4;
                for (int sx = sx0; sx < sx1; ++sx, p += 4) {
                    const quint32 a = p[3];
                    asum += a;
                    rsum += quint32(p[0]) * a;
                    gsum += quint32(p[1]) * a;
                    bsum += quint32(p[2]) * a;
                    ++n;
                }
            }
            if (asum == 0 || n == 0) {
                line[x] = qRgba(0, 0, 0, 0);
            } else {
                const quint64 outA = (asum + n / 2) / n;
                line[x] = qRgba(uchar((rsum + asum / 2) / asum),
                                uchar((gsum + asum / 2) / asum),
                                uchar((bsum + asum / 2) / asum),
                                uchar(qBound<quint64>(0, outA, 255)));
            }
        } else {
            quint64 r = 0, g = 0, b = 0, n = 0;
            for (int yy = 0; yy < rowsCount; ++yy) {
                const uchar *p = rows + size_t(yy) * size_t(rowStride)
                                 + size_t(sx0) * 3;
                for (int sx = sx0; sx < sx1; ++sx, p += 3) {
                    r += p[0];
                    g += p[1];
                    b += p[2];
                    ++n;
                }
            }
            line[x] = n == 0 ? qRgb(0, 0, 0)
                             : qRgb(uchar((r + n / 2) / n),
                                    uchar((g + n / 2) / n),
                                    uchar((b + n / 2) / n));
        }
    }
}

} // namespace

bool TiffStripRowPump::buildSparsePreview(int maxDim, int maxStrips, qint64 maxCacheBytes,
                                          const std::atomic<bool> *cancel, QImage *image,
                                          int *stripsDecoded, qint64 *cacheBytes,
                                          QString *err)
{
    if (image) {
        *image = QImage();
    }
    if (stripsDecoded) {
        *stripsDecoded = 0;
    }
    if (cacheBytes) {
        *cacheBytes = 0;
    }
    if (err) {
        err->clear();
    }
    Impl *d = m_impl.get();
    if (!d) {
        return false;
    }
    d->clearPreviewCache();
    if (d->failed || d->size.isEmpty() || maxDim <= 0 || maxStrips <= 0) {
        return false;
    }

#ifdef HAS_LIBTIFF
    const int W = d->size.width();
    const int H = d->size.height();
    const int channels = d->channels;
    const quint64 rowBytes = d->rowBytes;
    if (W <= 0 || H <= 0 || (channels != 3 && channels != 4)
        || rowBytes < quint64(W) * quint64(channels)) {
        return false;
    }

    const int rps = qMax(1, d->rowsPerStrip);
    const int stripCount = qMax(1, (H + rps - 1) / rps);
    const qint64 stripBytes = qint64(rps) * qint64(rowBytes);

    int maxOutRows = maxStrips;
    // 大条带（单条带解码尺寸 > 8 MiB）：整条缓存放不进预算，改走「条带首行抽样」——
    // 均匀挑若干条带，每条只解第一行；libtiff 读扫描线时只驻留该条带的**压缩**数据，
    // 解码后几十/几百 MiB 的整条带从不进内存。
    // 单条带文件例外：采样要覆盖到图底就得顺序解完整条带，和全量遍同价，
    // 提前解一遍只会让冷开总时长翻倍，故仍不做预览。
    constexpr qint64 kMaxCachedStripBytes = qint64(8) << 20;
    const bool headSample = !d->bypass && stripBytes > kMaxCachedStripBytes;
    if (headSample) {
        if (stripCount < 2) {
            return false;
        }
    } else if (!d->bypass) {
        // 压缩条带：缓存上限决定最多缓存多少条。
        if (stripBytes <= 0 || maxCacheBytes <= 0) {
            return false;
        }
        maxOutRows = int(qMin<qint64>(maxOutRows,
                                      qMin<qint64>(stripCount, maxCacheBytes / stripBytes)));
        maxOutRows = qMax(1, maxOutRows);
    }

    // 压缩条带：第二把 TIFF 句柄只读独立条带；绝不动主句柄的扫描线状态。
    QFile *previewFile = nullptr;
    QByteArray previewName;
    TIFF *ptif = nullptr;
    struct TiffCloser
    {
        TIFF *tif = nullptr;
        QFile *file = nullptr;
        ~TiffCloser()
        {
            if (tif) {
                TIFFClose(tif);
            }
            delete file;
        }
    } closer;
    uint32_t fileRps = 0;
    int fileStrips = 0;
    QVector<int> headStrips;
    if (!d->bypass) {
        QString openErr;
        ptif = TiffIo::open(d->path, &previewFile, &previewName, &openErr);
        if (!ptif) {
            return false;
        }
        closer.tif = ptif;
        closer.file = previewFile;
        TIFFGetFieldDefaulted(ptif, TIFFTAG_ROWSPERSTRIP, &fileRps);
        if (fileRps == 0) {
            fileRps = uint32_t(H);
        }
        fileStrips = int(TIFFNumberOfStrips(ptif));
        if (fileStrips <= 0) {
            return false;
        }
        if (headSample) {
            // 条带首行抽样：均匀挑条带，按**压缩后**字节数设双重上限（单带 24 MiB、
            // 合计 64 MiB）；超了就采样数减半重选，绝不为了预览把大块压缩数据整段
            // 读爆。
            auto evenPick = [fileStrips](int count) {
                QVector<int> picks;
                picks.reserve(count);
                for (int i = 0; i < count; ++i) {
                    picks.append(int(qint64(i) * fileStrips / count));
                }
                return picks;
            };
            constexpr qint64 kHeadSampleTotalCap = qint64(64) << 20;
            constexpr qint64 kHeadSampleStripCap = qint64(24) << 20;
            for (int sampleCount = qMin(maxOutRows, fileStrips); sampleCount >= 2;
                 sampleCount /= 2) {
                const QVector<int> picks = evenPick(sampleCount);
                qint64 total = 0;
                bool fits = true;
                for (int strip : picks) {
                    const tmsize_t raw = TIFFRawStripSize(ptif, uint32_t(strip));
                    if (raw <= 0 || raw > kHeadSampleStripCap
                        || total > kHeadSampleTotalCap - qint64(raw)) {
                        fits = false;
                        break;
                    }
                    total += qint64(raw);
                }
                if (fits) {
                    headStrips = picks;
                    break;
                }
            }
            if (headStrips.size() < 2) {
                return false;
            }
            maxOutRows = int(headStrips.size());
        }
    }

    const QSize outSize = sparsePreviewSize(d->size, maxDim, maxOutRows);
    if (!outSize.isValid() || outSize.isEmpty()) {
        return false;
    }
    QImage preview(outSize, channels == 4 ? QImage::Format_ARGB32
                                         : QImage::Format_RGB32);
    if (preview.isNull()) {
        return false;
    }
    // 预览先在源色彩空间采样，收尾时再用同一个 ICC 转 sRGB；最终全量遍仍按
    // 每带转换，像素口径不变。文本元数据放在色彩转换之后设置，避免转换过程
    // 丢失或改动。
    auto finalizePreview = [&]() -> bool {
        if (d->colorSpace.isValid() && d->colorSpace != QColorSpace::SRgb) {
            preview.setColorSpace(d->colorSpace);
            preview.convertToColorSpace(QColorSpace::SRgb);
            if (preview.isNull()) {
                return false;
            }
        }
        preview.setText(QStringLiteral("soleview/sourceWidth"), QString::number(W));
        preview.setText(QStringLiteral("soleview/sourceHeight"), QString::number(H));
        preview.setText(QStringLiteral("soleview/previewKind"),
                        QStringLiteral("tiff-sparse"));
        preview.setText(QStringLiteral("soleview/previewRows"),
                        QString::number(outSize.height()));
        if (image) {
            *image = preview;
        }
        return true;
    };

    // 单条带未压缩：按有界行直读，不缓存；全量遍仍走原 bypass 顺序读。
    if (d->bypass) {
        QFile f(d->path);
        if (!f.open(QIODevice::ReadOnly)) {
            return false;
        }
        const qint64 fileSize = f.size();
        QByteArray row;
        row.resize(int(rowBytes));
        for (int j = 0; j < outSize.height(); ++j) {
            if (cancel && cancel->load()) {
                return false;
            }
            const int srcY = outSize.height() > 1
                                 ? int(qint64(j) * (H - 1) / (outSize.height() - 1))
                                 : 0;
            const qint64 off = d->stripOffset + qint64(srcY) * qint64(rowBytes);
            if (off < 0 || qint64(rowBytes) > fileSize
                || off > fileSize - qint64(rowBytes)) {
                return false;
            }
            if (!f.seek(off)
                || f.read(row.data(), qint64(rowBytes)) != qint64(rowBytes)) {
                return false;
            }
            fillSparsePreviewRow(preview, j,
                                 reinterpret_cast<const uchar *>(row.constData()),
                                 1, int(rowBytes), W, channels);
        }
        if (stripsDecoded) {
            *stripsDecoded = 1;
        }
        if (cacheBytes) {
            *cacheBytes = 0;
        }
        return finalizePreview();
    }

    int decodedStrips = 0;
    qint64 cachedBytes = 0;

    // —— 多核并行预解稀疏预览要用的条带 ——
    // 冷开首帧只采样少量条带，但之前是一条一条串行解的；多条带时可以各 worker
    // 独占只读句柄并行解（条带之间在文件里彼此独立，零冲突）。
    // 先按采样行算出**确切**要用的条带集合与总字节，再一次性并行解完，
    // 之后的采样循环只读缓存 —— 结果与串行版逐字节一致，超预算仍同样 bail。
    // 条带首行抽样不缓存整条带（那正是大条带场景要避免的），跳过这一段。
    if (!headSample) {
        QVector<int> needStrips;
        QSet<int> seen;
        for (int j = 0; j < outSize.height(); ++j) {
            const int srcY = outSize.height() > 1
                                 ? int(qint64(j) * (H - 1) / (outSize.height() - 1))
                                 : 0;
            const int strip = qBound(0, srcY / int(fileRps), fileStrips - 1);
            if (!seen.contains(strip)) {
                seen.insert(strip);
                needStrips.append(strip);
            }
        }
        // 预算守卫：与串行版同一条规则（累计超 maxCacheBytes 就放弃预览）。
        qint64 totalNeed = 0;
        for (int strip : needStrips) {
            const int rowsInStrip = qMin(int(fileRps), H - strip * int(fileRps));
            const qint64 need = qint64(rowsInStrip) * qint64(rowBytes);
            if (rowsInStrip <= 0 || need <= 0 || totalNeed > maxCacheBytes - need) {
                d->clearPreviewCache();
                return false;
            }
            totalNeed += need;
        }
        // 每个 worker 一把独立只读句柄；不足 2 把就退回串行（仍然正确）。
        const int wantWorkers = qMin(qBound(1, QThread::idealThreadCount() - 2, 6),
                                     int(needStrips.size()));
        const int handles = wantWorkers >= 2 ? d->ensureMtWorkers(wantWorkers) : 0;
        if (handles >= 2) {
            QVector<int> sliceIds(handles);
            for (int i = 0; i < handles; ++i) {
                sliceIds[i] = i;
            }
            const int total = int(needStrips.size());
            std::atomic<bool> mtFailed{false};
            // 各 worker 往自己的缓冲里解，最后在主线程合并进 previewCache
            // （QHash 非线程安全，绝不让 worker 直接写）。
            // blockingMap 会**拷贝** lambda，按 & 捕获到的仍是只读副本，
            // 因此用 shared_ptr 共享结果缓冲（worker 写各自下标，无竞争）。
            auto results = std::make_shared<std::vector<Impl::CachedStrip>>(size_t(total));
            auto resultNeed = std::make_shared<std::vector<qint64>>(size_t(total), 0);
            auto failed = std::make_shared<std::atomic<bool>>(false);
            auto stripsRef = std::make_shared<QVector<int>>(needStrips);
            QtConcurrent::blockingMap(sliceIds, [&, results, resultNeed, failed,
                                                stripsRef](int &k) {
                if (failed->load(std::memory_order_relaxed)) {
                    return;
                }
                const int begin = total * k / handles;
                const int end = total * (k + 1) / handles;
                TIFF *wtif = d->mtWorkers[size_t(k)].tif;
                for (int si = begin; si < end; ++si) {
                    if (failed->load(std::memory_order_relaxed)) {
                        return;
                    }
                    const int strip = stripsRef->at(si);
                    const int rowsInStrip = qMin(int(fileRps), H - strip * int(fileRps));
                    const qint64 need = qint64(rowsInStrip) * qint64(rowBytes);
                    Impl::CachedStrip cs;
                    cs.bytes.resize(int(need));
                    cs.rows = rowsInStrip;
                    for (int i = 0; i < rowsInStrip; ++i) {
                        uchar *row = reinterpret_cast<uchar *>(cs.bytes.data())
                                     + size_t(i) * size_t(rowBytes);
                        if (TIFFReadScanline(wtif, row,
                                             uint32_t(strip * int(fileRps) + i)) < 0) {
                            failed->store(true, std::memory_order_relaxed);
                            return;
                        }
                    }
                    (*results)[size_t(si)] = std::move(cs);
                    (*resultNeed)[size_t(si)] = need;
                }
            });
            if (failed->load(std::memory_order_relaxed)) {
                d->clearPreviewCache();
                return false;
            }
            for (int si = 0; si < total; ++si) {
                const int strip = needStrips.at(si);
                d->previewCache.insert(strip, std::move((*results)[size_t(si)]));
                d->previewCacheBytes += (*resultNeed)[size_t(si)];
                cachedBytes += (*resultNeed)[size_t(si)];
                ++decodedStrips;
            }
        }
    }

    std::vector<uchar> headRow;
    if (headSample) {
        headRow.resize(size_t(rowBytes), uchar(0));
    }
    for (int j = 0; j < outSize.height(); ++j) {
        if (cancel && cancel->load()) {
            d->clearPreviewCache();
            return false;
        }
        if (headSample) {
            // 每条带只解第一行：均匀挑中的条带 → 均匀的纵向覆盖；libtiff 只会把
            // 该条带的压缩数据读进内存，解码后整条带从不驻留。
            const int idx = int(qint64(j) * int(headStrips.size())
                                / qMax(1, outSize.height()));
            const int strip = headStrips.at(qBound(0, idx, int(headStrips.size()) - 1));
            if (TIFFReadScanline(ptif, headRow.data(),
                                 uint32_t(strip * int(fileRps))) < 0) {
                if (j == 0) {
                    d->clearPreviewCache();
                    return false;
                }
                // 单条带解不出：沿用上一行，预览允许这一行糊掉。
                std::memcpy(preview.scanLine(j), preview.constScanLine(j - 1),
                            size_t(outSize.width()) * sizeof(QRgb));
                continue;
            }
            fillSparsePreviewRow(preview, j, headRow.data(), 1, int(rowBytes), W, channels);
            ++decodedStrips;
            continue;
        }
        const int srcY = outSize.height() > 1
                             ? int(qint64(j) * (H - 1) / (outSize.height() - 1))
                             : 0;
        const int strip = qBound(0, srcY / int(fileRps), fileStrips - 1);
        auto it = d->previewCache.constFind(strip);
        if (it == d->previewCache.constEnd()) {
            // 并行预解没覆盖到的条带（理论上不会发生）：按原串行路径补解一条。
            const int rowsInStrip = qMin(int(fileRps), H - strip * int(fileRps));
            const qint64 need = qint64(rowsInStrip) * qint64(rowBytes);
            if (rowsInStrip <= 0 || need <= 0 || cachedBytes > maxCacheBytes - need) {
                d->clearPreviewCache();
                return false;
            }
            // 与主 RowPump 同一条 libtiff 扫描线 API：Predictor/LZW/Deflate 的
            // 解码口径完全一致，缓存行可以直接给全量遍复用。
            Impl::CachedStrip cs;
            cs.bytes.resize(int(need));
            cs.rows = rowsInStrip;
            for (int i = 0; i < rowsInStrip; ++i) {
                uchar *row = reinterpret_cast<uchar *>(cs.bytes.data())
                             + size_t(i) * size_t(rowBytes);
                if (TIFFReadScanline(ptif, row,
                                     uint32_t(strip * int(fileRps) + i)) < 0) {
                    d->clearPreviewCache();
                    return false;
                }
            }
            d->previewCache.insert(strip, cs);
            d->previewCacheBytes += need;
            cachedBytes += need;
            ++decodedStrips;
            it = d->previewCache.constFind(strip);
        }
        const Impl::CachedStrip &cs = it.value();
        const int inStrip = srcY - strip * int(fileRps);
        if (inStrip < 0 || inStrip >= cs.rows) {
            d->clearPreviewCache();
            return false;
        }
        // 垂直取样本点附近最多 5 行，避免一条 16 行条带被整条平均成糊块。
        int y0 = qMax(0, inStrip - 2);
        int y1 = qMin(cs.rows, inStrip + 3);
        if (y1 <= y0) {
            y0 = qBound(0, inStrip, cs.rows - 1);
            y1 = y0 + 1;
        }
        const uchar *rows = reinterpret_cast<const uchar *>(cs.bytes.constData())
                            + size_t(y0) * size_t(rowBytes);
        fillSparsePreviewRow(preview, j, rows, y1 - y0, int(rowBytes), W, channels);
    }

    if (stripsDecoded) {
        *stripsDecoded = decodedStrips;
    }
    if (cacheBytes) {
        *cacheBytes = cachedBytes;
    }
    return finalizePreview();
#else
    Q_UNUSED(maxCacheBytes);
    Q_UNUSED(cancel);
    Q_UNUSED(stripsDecoded);
    Q_UNUSED(cacheBytes);
    Q_UNUSED(err);
    return false;
#endif
}

// —— 资格纯函数 ——

bool jpegTileEligible(const JpegFacts &facts, bool useIcc)
{
    if (!facts.valid) {
        return false;
    }
    if (facts.progressive || facts.arithmetic) {
        return false;
    }
    if (facts.components != 1 && facts.components != 3) {
        return false;   // CMYK / YCCK
    }
    if (facts.orientation < 1 || facts.orientation > 4) {
        return false;   // 5..8 含 90° 转置，无法流式；2/3/4 由显示层项目变换处理
    }
    // 带非 sRGB ICC 的图只在用户开启 ICC 时进瓦片：关闭 ICC 的视图必须回落
    // 整图，绝不能命中按 sRGB 转换过的瓦片缓存。
    if (facts.hasIcc && !useIcc) {
        return false;
    }
    return true;
}

bool bmpTileEligible(const BmpFacts &facts)
{
    if (!facts.valid) {
        return false;
    }
    if (facts.compression != 0 || facts.embeddedJpegPng) {
        return false;   // BI_RLE4/RLE8、BI_BITFIELDS、内嵌 JPEG/PNG
    }
    if (facts.hasAlphaMask || facts.nonSrgbColorSpace) {
        return false;   // V4/V5 带 alpha 掩码或非 sRGB 标记
    }
    switch (facts.bitsPerPixel) {
    case 1:
    case 4:
    case 8:
    case 24:
    case 32:
        return true;
    default:
        return false;
    }
}

JpegFacts probeJpeg(const QString &path)
{
    JpegRowPump pump(path);
    QString err;
    pump.open(&err);   // 失败也可能是结构性白名单拒绝，facts 仍然可信
    return pump.facts();
}

BmpFacts probeBmp(const QString &path)
{
    BmpFacts facts;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return facts;
    }
    parseBmpHeader(file, &facts);
    return facts;
}

#ifdef HAS_LIBTIFF
// M3：只读 TAG 的条带 TIFF 探测（不读像素）。填充 PyramidInfo 供 stripTileEligible 判定，
// 同时统计目录链上的完整页数以识别多页 TIFF；若基准（最大面积）目录不是目录 0，
// 则 TiffStripRowPump 读第 0 目录会取错图，这里直接按 multiPage 回落。
static bool readTiffStripInfo(const QString &path, PyramidInfo *out)
{
    QFile *file = nullptr;
    QByteArray name;
    QString err;
    TIFF *tif = TiffIo::open(path, &file, &name, &err);
    if (!tif) {
        return false;
    }
    uint32_t w = 0;
    uint32_t h = 0;
    if (!TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &w)
        || !TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &h) || w == 0 || h == 0) {
        TIFFClose(tif);
        delete file;
        return false;
    }
    // 尺寸防御：int() 之前先按 uint32 判界，畸形尺寸一律按头无效拒绝。
    if (w > uint32_t(std::numeric_limits<int>::max())
        || h > uint32_t(std::numeric_limits<int>::max())) {
        TIFFClose(tif);
        delete file;
        return false;
    }
    PyramidInfo pi;
    pi.valid = true;
    pi.width = int(w);
    pi.height = int(h);
    pi.tiled = TIFFIsTiled(tif) != 0;
    uint16_t bps = 0;
    uint16_t spp = 0;
    uint16_t comp = 0;
    uint16_t photo = 0;
    uint16_t planar = 1;
    uint16_t sf = 1;
    uint32_t rps = 0;
    uint16_t orient = 1;
    TIFFGetFieldDefaulted(tif, TIFFTAG_BITSPERSAMPLE, &bps);
    TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLESPERPIXEL, &spp);
    TIFFGetFieldDefaulted(tif, TIFFTAG_COMPRESSION, &comp);
    TIFFGetFieldDefaulted(tif, TIFFTAG_PHOTOMETRIC, &photo);
    TIFFGetFieldDefaulted(tif, TIFFTAG_PLANARCONFIG, &planar);
    TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLEFORMAT, &sf);
    TIFFGetFieldDefaulted(tif, TIFFTAG_ROWSPERSTRIP, &rps);
    TIFFGetFieldDefaulted(tif, TIFFTAG_ORIENTATION, &orient);
    pi.bitsPerSample = int(bps);
    pi.samplesPerPixel = int(spp);
    pi.compression = int(comp);
    pi.photometric = int(photo);
    pi.planarConfig = int(planar);
    pi.sampleFormat = int(sf);
    pi.rowsPerStrip = int(rps);
    pi.orientation = orient;
    uint16_t extraCount = 0;
    uint16_t *extra = nullptr;
    if (TIFFGetField(tif, TIFFTAG_EXTRASAMPLES, &extraCount, &extra)
        && extraCount > 0 && extra) {
        pi.extraSamples = int(extra[0]);
    } else {
        pi.extraSamples = -1;
    }
    uint32_t iccCount = 0;
    void *iccData = nullptr;
    if (TIFFGetField(tif, TIFFTAG_ICCPROFILE, &iccCount, &iccData)
        && iccCount > 0 && iccData) {
        pi.hasIcc = true;
    }

    // 目录链上的完整页（subfiletype&1==0）计数；基准目录非目录 0 视为不接管。
    int fullPages = 1;
    quint64 baseArea = quint64(w) * quint64(h);
    bool baseIsNotDir0 = false;
    int guard = 0;
    while (TIFFReadDirectory(tif) == 1) {
        if (++guard > 64) {
            break;
        }
        uint32_t subfile = 0;
        TIFFGetFieldDefaulted(tif, TIFFTAG_SUBFILETYPE, &subfile);
        uint32_t lw = 0;
        uint32_t lh = 0;
        if (!TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &lw)
            || !TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &lh)) {
            continue;
        }
        if ((subfile & 0x1u) == 0) {
            ++fullPages;
            if (quint64(lw) * quint64(lh) > baseArea) {
                baseIsNotDir0 = true;
            }
        }
    }
    pi.multiPage = (fullPages > 1) || baseIsNotDir0;

    PyramidLevel lv;
    lv.width = pi.width;
    lv.height = pi.height;
    lv.tileW = pi.tiled ? 1 : 0;
    lv.tileH = pi.tiled ? 1 : 0;
    pi.levels.append(lv);

    TIFFClose(tif);
    delete file;
    *out = pi;
    return true;
}
#endif

SourceInfo probe(const QString &path, bool useIcc)
{
    SourceInfo info;
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix == QLatin1String("png")) {
        const RegionProvider::PngFacts f = RegionProvider::probeFacts(path);
        info.format = Format::Png;
        info.valid = f.valid;
        info.width = f.w;
        info.height = f.h;
        info.pngColorType = f.colorType;
        info.requiredChannels = 0;   // 首遍实测 alpha 后才定 3/4
        info.eligible = f.valid && RegionProvider::tileEligible(f, !useIcc);
        if (!info.eligible) {
            info.reason = QStringLiteral("png-not-eligible");
        }
        return info;
    }
    if (suffix == QLatin1String("jpg") || suffix == QLatin1String("jpeg")
        || suffix == QLatin1String("jpe")) {
        const JpegFacts f = probeJpeg(path);
        info.format = Format::Jpeg;
        info.valid = f.valid;
        info.width = f.width;
        info.height = f.height;
        info.requiredChannels = 3;
        info.hasNonSrgbIcc = f.hasIcc;
        info.colorSpace = f.icc;
        info.orientation = f.orientation;
        info.eligible = jpegTileEligible(f, useIcc);
        if (!info.eligible) {
            if (!f.valid) {
                info.reason = QStringLiteral("jpeg-header-invalid");
            } else if (f.progressive) {
                info.reason = QStringLiteral("jpeg-progressive");
            } else if (f.arithmetic) {
                info.reason = QStringLiteral("jpeg-arithmetic");
            } else if (f.components != 1 && f.components != 3) {
                info.reason = QStringLiteral("jpeg-cmyk");
            } else if (f.orientation < 1 || f.orientation > 4) {
                info.reason = QStringLiteral("jpeg-orientation");
            } else if (f.hasIcc && !useIcc) {
                info.reason = QStringLiteral("jpeg-icc-disabled");
            } else {
                info.reason = QStringLiteral("jpeg-not-eligible");
            }
        }
        return info;
    }
    if (suffix == QLatin1String("bmp")) {
        const BmpFacts f = probeBmp(path);
        info.format = Format::Bmp;
        info.valid = f.valid;
        info.width = f.width;
        info.height = f.height;
        info.requiredChannels = 3;
        info.bmpBitsPerPixel = f.bitsPerPixel;
        info.eligible = bmpTileEligible(f);
        if (!info.eligible) {
            info.reason = f.valid ? QStringLiteral("bmp-not-eligible")
                                  : QStringLiteral("bmp-header-invalid");
        }
        return info;
    }
    if (suffix == QLatin1String("tif") || suffix == QLatin1String("tiff")) {
        info.format = Format::Tiff;
#ifdef HAS_LIBTIFF
        PyramidInfo pi;
        if (!readTiffStripInfo(path, &pi) || !pi.valid) {
            info.reason = QStringLiteral("tiff-header-invalid");
            return info;
        }
        info.valid = true;
        info.width = pi.width;
        info.height = pi.height;
        info.requiredChannels = pi.samplesPerPixel == 4 ? 4 : 3;
        info.multiPage = pi.multiPage;
        info.orientation = int(pi.orientation);
        info.eligible = PyramidMath::stripTileEligible(pi, useIcc);
        if (!info.eligible) {
            if (pi.tiled) {
                info.reason = QStringLiteral("tiff-tiled");
            } else if (pi.multiPage) {
                info.reason = QStringLiteral("tiff-multipage");
            } else {
                info.reason = QStringLiteral("tiff-not-eligible");
            }
        }
#else
        info.reason = QStringLiteral("tiff-unsupported");
#endif
        return info;
    }
    return info;
}

} // namespace TileRowPump
