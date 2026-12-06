#pragma once

#include <QImage>
#include <QString>
#include <QStringList>

#include <functional>

// 相机 RAW 解码（libraw）。QImageReader 不认 RAW，这里用 libraw 兜底。
// 返回空 QImage 表示该文件不是支持的 RAW 或解码失败。
// toneMapSdr：16bit RAW 不再 >>8 截断，改为 ToneMap ACES 曲线映射出 8bit
//（HDR 显示开关）；8bit RAW 两条路径逐字节相同。
// isCancelled：可选取消轮询；返回 true 时通过 libraw 进度回调尽快中止并返回空图。
QImage loadRawImage(const QString &path, QString *errorOut = nullptr,
                    bool toneMapSdr = false,
                    const std::function<bool()> &isCancelled = {});

// libraw 支持的全部相机 RAW 扩展名（不含点、全小写），全仓唯一事实来源。
const QStringList &rawFileExtensions();

// 扩展名是否属于 libraw 能开的 RAW（nef/cr2/arw…）。只判后缀，不碰文件内容，
// 供 ImageCache 在后台线程判断该走 libraw 路径。
bool isRawFilePath(const QString &path);

// 只取 RAW 内嵌预览（libraw unpack_thumb → dcraw_make_mem_thumb）。
// 失败返回空图，调用方回落全尺寸解码。不做 dcraw_process，通常几十毫秒。
// 预览若带 AdobeRGB / Display P3 等非 sRGB 色彩空间，在 worker 线程就地归一到 sRGB。
QImage loadRawThumbnail(const QString &path);

// 机身白平衡回退判定：cam_mul[0..2] 必须全部有限且 > 0，LibRaw 才可用
// use_camera_wb；否则（典型如 Kodak DCS460D 的 [0,1,0,0]）必须改用 auto_wb。
// 只检查 0..2：Fuji RAF 的第 4 通道常为 0，不应误判为无效。
bool hasValidCameraWb(const float camMul[4]);

// 把 RAW 内嵌预览的非 sRGB 色彩空间归一到 sRGB（worker 线程内调用）。
// 已是 sRGB / 无有效 ICC 时原样返回（隐式共享，零像素拷贝）。
QImage normalizeRawThumbnailColorSpace(const QImage &img);

// TIFF 容器套 RAW 的精准兜底判定（两阶段）：
//   Stage 1（便宜）：仅 .tif/.tiff + 文件 > 1MB + QImageReader 解出的图小到只能
//                    是内嵌预览（短边 <= 512，实测 Kodak 内嵌 192×128/156×104，
//                    Nikon D800 全幅 TIFF 短边 2456..4912）；
//   Stage 2（实证）：LibRaw open_file 轻量识别，必须是相机 RAW（厂商+机型+Bayer/
//                    XTrans/Foveon/DNG 阵列）且传感器全尺寸严格大于预览 1.5×。
// 普通 TIFF / 多页 TIFF / 平铺 TIFF / 巨幅 TIFF 一律 false，且绝不进 loadRawImage。
bool isTiffContainerRawPreview(const QString &path, const QSize &decodedSize);
