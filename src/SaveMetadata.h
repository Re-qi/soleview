#pragma once

#include <QByteArray>
#include <QSize>
#include <QString>

// 「另存为」元数据搬运（#52）。
//
// 另存为写出的是**已经应用过旋转/裁剪/调色**的像素，所以不能把源文件的 EXIF 原样
// 复制过去：方向必须归零（1），像素宽高必须改成实际写出的尺寸。其余条目（拍摄时间、
// 相机、镜头、GPS、版权等）原样保留。
//
// 只做容器级字节搬运，不重编码像素：
//   * 源：JPEG（APP1 Exif）、PNG（eXIf chunk）；
//   * 目的：JPEG（APP1）、PNG（eXIf）；
//   * HEIC/RAW/TIFF 源与 TIFF/BMP/WebP 目的本轮不搬运，返回 Skipped（不影响已保存的图）。
// 写入走 QSaveFile（临时文件 + 原子替换），失败不改动已保存文件。
namespace SaveMetadata {

enum class Result {
    Done,      // 元数据已写入
    Skipped,   // 没有可搬运的元数据 / 该格式组合本轮不支持
    Failed,    // 读源、补丁或写目的失败（图片本身已保存成功）
};

// —— 纯字节工具（单测直接调用，不碰磁盘）——
// 从 JPEG 里取 APP1 Exif 的 TIFF 块（"Exif\0\0" 之后的部分）；没有返回空。
QByteArray tiffFromJpeg(const QByteArray &jpeg);
// 从 PNG 里取 eXIf chunk 的 TIFF 块；没有返回空。
QByteArray tiffFromPng(const QByteArray &png);
// 方向归零、宽高改成 size；标签不存在或类型不支持时跳过该标签，绝不重建 IFD。
QByteArray patchTiff(const QByteArray &tiff, const QSize &size);
// 把 TIFF 块注入 JPEG（已有 APP1 Exif 先剔除，避免重复段）。
QByteArray injectJpeg(const QByteArray &jpeg, const QByteArray &tiff);
// 把 TIFF 块注入 PNG（已有 eXIf 先剔除，插在首个 IDAT 之前）。
QByteArray injectPng(const QByteArray &png, const QByteArray &tiff);

// srcPath 与 dstPath 是否都属于本轮可搬运的容器（jpg/jpeg/png → jpg/jpeg/png）。
// 供「另存为」在 image.save() 之前先决定要不要提取源 EXIF（同路径覆盖场景）。
bool canPreserveFormats(const QString &srcPath, const QString &dstPath);

// 从磁盘源文件提取原始 TIFF 块（不打补丁）。srcPath 为空 / 后缀不支持 → 空。
// 读失败或源文件超过 512 MB 时置 errorOut 并返回空。
QByteArray extractTiffFromFile(const QString &srcPath, QString *errorOut = nullptr);

// 把原始 TIFF 块打补丁（方向归零、宽高改成 savedSize）后注入已保存的 dstPath，
// QSaveFile 原子写回。dstPath 后缀不支持 / 没有可写内容 → Skipped。
Result injectTiffToFile(const QByteArray &rawTiff, const QString &dstPath,
                        const QSize &savedSize, QString *errorOut = nullptr);

// 一步版：读 srcPath 的元数据、打补丁后写进 dstPath（内部委托上面两段式接口）。
// srcPath 为空（剪贴板/包内条目）直接 Skipped。
Result preserve(const QString &srcPath, const QString &dstPath, const QSize &savedSize,
                QString *errorOut = nullptr);

}   // namespace SaveMetadata
