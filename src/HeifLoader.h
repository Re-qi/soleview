#pragma once

#include "LoadError.h"

#include <QByteArray>
#include <QImage>
#include <QString>
#include <QVector>

// HEIC/AVIF 解码（libheif）。QImageReader 不认 HEIF/AVIF，这里用 libheif 兜底。
// 返回空 QImage 表示该文件不是 HEIF/AVIF 或解码失败。
// toneMapSdr：>8bit 图不抖动截断，改为 ToneMap::Curve16 色调映射后出 8bit
//（HDR 显示开关）；8bit 图两条路径逐字节相同。
// categoryOut：失败类别出参（带默认值，既有调用点无需改动）。#76 起门限拒绝
// 不再统一报 Corrupt——尺寸超限给 TooLarge、可用内存不足给 ShortMemory。
QImage loadHeifImage(const QString &path, QString *errorOut = nullptr,
                     bool toneMapSdr = false,
                     LoadErrorCategory *categoryOut = nullptr);

// 从内存字节解 HEIC/AVIF（.livp 压缩包里的静图，不落盘）。语义与 loadHeifImage 一致：
// 走同一个解码主流程与门限；序列容器无文件路径可回退时按「无主图」处理。
QImage loadHeifImageFromData(const QByteArray &bytes, QString *errorOut = nullptr,
                             bool toneMapSdr = false,
                             LoadErrorCategory *categoryOut = nullptr);

// 探测 HEIF/AVIF 文件是否包含多帧图像序列（如 .avifs / .heics / 动态 .avif）。
bool hasHeifAnimation(const QString &path);

// 解码 HEIF/AVIF 图像序列全部帧与每帧时长（毫秒）。
bool loadHeifAnimationFrames(const QString &path, QVector<QImage> &frames,
                             QVector<int> &delaysMs, QString *errorOut = nullptr);

// 扩展名是否属于 HEIF/AVIF 家族（heic/heif/heifs/heics/hif/avif/avifs）。
// 纯字符串判断，不碰磁盘：缩略图/全量车道每张图都会问一次。
bool isHeifPath(const QString &path);

// 头部嗅探：扩展名被改坏（.bin、无后缀、.heif 变体）时靠 12 字节 ftyp 认回来。
// 会打开文件读 16 字节，只在标准解码已失败、需要兜底时才调用。
bool sniffHeifHeader(const QString &path);

// 本次构建是否带 libheif 解码（决定 HEIF 失败该报「损坏」还是「不支持」）。
bool heifDecodingAvailable();
