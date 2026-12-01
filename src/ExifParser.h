#pragma once

#include <QMap>
#include <QString>

// 极简 EXIF 解析（MIT-clean，仅 Qt + 标准库）。
// 支持 JPEG(APP1) 与 TIFF 的 IFD0 常用标签 + GPS IFD，输出人类可读键值。
class ExifParser
{
public:
    struct Result {
        QMap<QString, QString> tags;
        bool hasGps = false;
        double lat = 0.0;
        double lng = 0.0;
    };

    static Result parse(const QString &filePath);

    // 物理分辨率（像素/英寸），供信息浮层「打印尺寸」换算。
    // 值取 IFD0 的 XResolution / YResolution（ResolutionUnit=3 时按 2.54 折算成
    // 英寸口径）；0 表示该文件没有分辨率记录（调用方按 96 dpi 假设处理）。
    struct Dpi {
        double x = 0.0;
        double y = 0.0;
    };
    // 只读文件头部（JPEG APP1 或裸 TIFF 的 IFD0），不整文件读入：
    // 信息浮层每换一张图都要算一次打印尺寸，不能按「解析整份 EXIF」的成本走。
    static Dpi dpi(const QString &filePath);

    // EXIF 声明的色彩空间（不含内嵌 ICC）。相机直出的 AdobeRGB JPEG 常写成
    // ColorSpace=0xFFFF(Uncalibrated) + InteropIndex=R03，没有 ICC；解码器读不到
    // 颜色配置就按 sRGB 上屏，红绿端会明显发灰（#51）。
    enum class TaggedColorSpace {
        Unknown,        // 无 EXIF / 没有相关标签 / 声明无法映射到 Qt 空间
        SRgb,           // ColorSpace=1，或 InteropIndex=R98
        AdobeRgb,       // ColorSpace=0xFFFF 且 InteropIndex=R03
        Uncalibrated,   // 声明 Uncalibrated，但 InteropIndex 不认识（宁可不转换）
    };
    // 只扫文件头部（JPEG APP1 段 <64KB），按 IFD0 → Exif IFD → Interop IFD 走一遍。
    static TaggedColorSpace taggedColorSpace(const QString &filePath);
};
