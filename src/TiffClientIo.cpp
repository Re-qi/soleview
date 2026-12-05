#include "TiffClientIo.h"

#include <QFile>

#include <limits>

namespace TiffIo {

tmsize_t fileRead(thandle_t handle, void *buf, tmsize_t size)
{
    auto *f = static_cast<QFile *>(handle);
    if (!f || size <= 0) {
        return 0;
    }
    const qint64 n = f->read(static_cast<char *>(buf), size);
    return n < 0 ? 0 : tmsize_t(n);
}

tmsize_t fileWrite(thandle_t, void *, tmsize_t)
{
    return 0;   // 只读
}

toff_t fileSeek(thandle_t handle, toff_t off, int whence)
{
    auto *f = static_cast<QFile *>(handle);
    if (!f) {
        return toff_t(-1);
    }
    qint64 base = 0;
    switch (whence) {
    case SEEK_SET: base = 0; break;
    case SEEK_CUR: base = f->pos(); break;
    case SEEK_END: base = f->size(); break;
    default: return toff_t(-1);
    }
    // libtiff 的 toff_t 是无符号，但 fseek 语义允许负偏移（SEEK_CUR 回退）。
    // 负数在 toff_t 里是二进制补码，这里还原成 qint64 再和 base 相加。
    const qint64 delta = (off > toff_t(std::numeric_limits<qint64>::max()))
                             ? -qint64(~off) - 1
                             : qint64(off);
    if (!f->seek(base + delta)) {
        return toff_t(-1);
    }
    return toff_t(f->pos());
}

int fileClose(thandle_t)
{
    return 0;   // QFile 由调用方持有
}

toff_t fileSize(thandle_t handle)
{
    auto *f = static_cast<QFile *>(handle);
    return f ? toff_t(f->size()) : toff_t(0);
}

int fileMap(thandle_t, void **, toff_t *)
{
    return 0;   // 不映射：整图映射会破坏「不展开整图」的承诺
}

void fileUnmap(thandle_t, void *, toff_t)
{
}

TIFF *open(const QString &path, QFile **fileOut, QByteArray *nameOut, QString *error)
{
    if (!fileOut || !nameOut) {
        if (error) {
            *error = QStringLiteral("bad-args");
        }
        return nullptr;
    }
    auto *f = new QFile(path);
    if (!f->open(QIODevice::ReadOnly)) {
        delete f;
        if (error) {
            *error = QStringLiteral("无法读取文件");
        }
        return nullptr;
    }
    *nameOut = QFile::encodeName(path);
    TIFF *tif = TIFFClientOpen(nameOut->constData(), "r", f,
                               fileRead, fileWrite, fileSeek, fileClose,
                               fileSize, fileMap, fileUnmap);
    if (!tif) {
        delete f;
        if (error) {
            *error = QStringLiteral("不是可读的 TIFF");
        }
        return nullptr;
    }
    *fileOut = f;
    return tif;
}

} // namespace TiffIo
