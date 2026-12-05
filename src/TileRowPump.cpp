#include "TileRowPump.h"

#include <QFile>

#ifdef HAS_LIBPNG
#include <png.h>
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

} // namespace

struct PngRowPump::Impl
{
    bool wantAlpha = false;
    QFile file;
    QSize size;
    int channels = 3;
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
    // M1 的 PNG 瓦片仍排除 ICC（tileEligible !hasIcc），这里保持无效 = sRGB 直通，
    // 不改变已发版的全览/瓦片像素口径。
    return QColorSpace();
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

} // namespace TileRowPump
