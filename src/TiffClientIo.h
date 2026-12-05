#pragma once

// #25 D3-1 M3：libtiff 的 QFile 客户端回调（共享 I/O）。
//
// 从 PyramidEngine.cpp 顶部机械搬出：PyramidEngine 与 TiffStripRowPump 共用同一套
// TIFFClientOpen 回调，保证 Windows 中文/Unicode 路径全部走 QFile（绕开 libtiff
// 的 ANSI fopen），且两处打开口径完全一致。
//
// 线程契约：与 libtiff 句柄一样，单句柄只在单一线程内使用。

#include <QByteArray>
#include <QString>

#include <tiffio.h>   // tmsize_t / toff_t / thandle_t / TIFF

class QFile;

namespace TiffIo {

// —— TIFFClientOpen 的 7 个回调（实现见 TiffClientIo.cpp），thandle 均为 QFile* ——
tmsize_t fileRead(thandle_t handle, void *buf, tmsize_t size);
tmsize_t fileWrite(thandle_t handle, void *buf, tmsize_t size);
toff_t fileSeek(thandle_t handle, toff_t off, int whence);
int fileClose(thandle_t handle);
toff_t fileSize(thandle_t handle);
int fileMap(thandle_t handle, void **base, toff_t *size);
void fileUnmap(thandle_t handle, void *base, toff_t size);

// 便捷打开：new QFile(path) + TIFFClientOpen("r")。成功时把 QFile* 与内部 name 缓冲
// 回写给调用方；name 必须活到 TIFFClose（libtiff 会保留该指针）。失败返回 nullptr 并填 error。
// 调用方负责在 TIFFClose 后 delete file。
TIFF *open(const QString &path, QFile **file, QByteArray *name, QString *error);

} // namespace TiffIo
