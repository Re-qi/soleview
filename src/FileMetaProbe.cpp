#include "FileMetaProbe.h"

#include <QFileInfo>

namespace FileMetaProbe {

FileMeta read(const QString &path)
{
    FileMeta meta;
    const QFileInfo info(path);
    meta.bytes = info.size();
    meta.modified = info.lastModified();
    meta.dpi = ExifParser::dpi(path);
    meta.exif = ExifParser::parse(path);
    meta.valid = true;
    return meta;
}

}   // namespace FileMetaProbe
