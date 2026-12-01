#include "DisplayFrame.h"

#include "ExifParser.h"
#include "PerfProbe.h"
#include "ToneMap.h"

#include <QColorSpace>
#include <QHash>

namespace DisplayFrame {
namespace {

// EXIF tagged 色彩空间 → QColorSpace（#51）。只认能无损映射的两种：
//   AdobeRGB（ColorSpace=0xFFFF + InteropIndex=R03）→ Qt 的 AdobeRgb 预置
//   sRGB（ColorSpace=1 或 InteropIndex=R98）→ sRGB（等于缺省，后续直通）
// Uncalibrated 且 InteropIndex 不认识时返回无效空间，宁可不转换也不用错空间映射。
QColorSpace taggedColorSpaceOf(const QString &sourcePath)
{
    switch (ExifParser::taggedColorSpace(sourcePath)) {
    case ExifParser::TaggedColorSpace::AdobeRgb:
        return QColorSpace(QColorSpace::AdobeRgb);
    case ExifParser::TaggedColorSpace::SRgb:
        return QColorSpace::SRgb;
    case ExifParser::TaggedColorSpace::Uncalibrated:
    case ExifParser::TaggedColorSpace::Unknown:
        break;
    }
    return QColorSpace();
}

// 只补缺失、不覆盖：解码器/加载器已经标注过（内嵌 ICC、HEIF nclx、JXL 编码）
// 的一律原样返回，与 HeifLoader / ExtraImageLoader 的回填口径一致。
QImage annotateTaggedColorSpace(const QImage &img, const QString &sourcePath)
{
    if (img.isNull() || sourcePath.isEmpty() || img.colorSpace().isValid()) {
        return img;
    }
    const QColorSpace cs = taggedColorSpaceOf(sourcePath);
    if (!cs.isValid()) {
        return img;
    }
    QImage out = img;   // 隐式共享拷贝；只改元数据，不复制像素
    out.setColorSpace(cs);
    return out;
}

// 基线 MainWindow::showImage 里的 toSrgb lambda（旧路径逐行复刻）：
// 关闭直通；无 ICC / 已是 sRGB 的图原样返回，普通截图像素不受影响。
QImage convertToSrgb(const QImage &img, bool enabled)
{
    if (!enabled || img.isNull()) {
        return img;
    }
    const QColorSpace cs = img.colorSpace();
    if (cs.isValid() && cs != QColorSpace::SRgb) {
        QImage out = img;   // 隐式共享拷贝；convertToColorSpace 为本 Qt 版本就地改
        out.convertToColorSpace(QColorSpace::SRgb);
        return out;
    }
    return img;
}

// 基线顺序：先 toneMap（高位深 → SDR），再 ICC→sRGB。
// S0 分段打点：seq>0 时在两道后处理之间/之后各记一条，定位「读解码 / 调色」占比。
QImage prepareImpl(const QString &sourcePath, const QImage &raw, const PrepareOptions &opt,
                   int seq)
{
    if (raw.isNull()) {
        return raw;
    }
    const QImage sdr = opt.hdrTonemap ? ToneMap::toneMapToSdr(raw) : raw;
    PerfProbe::mark(seq, "tonemap-done", opt.hdrTonemap ? "on" : "off");
    // ICC 开关关掉时不做任何颜色推断：用户明确要求按原始像素上屏。
    const QImage tagged = opt.imageIcc ? annotateTaggedColorSpace(sdr, sourcePath) : sdr;
    const QImage out = convertToSrgb(tagged, opt.imageIcc);
    PerfProbe::mark(seq, "icc-done", opt.imageIcc ? "on" : "off");
    return out;
}

} // namespace

QImage legacyPrepare(const QImage &raw, const PrepareOptions &opt)
{
    return prepareImpl(QString(), raw, opt, 0);
}

QImage prepare(const QImage &raw, const PrepareOptions &opt, int seq)
{
    return prepareImpl(QString(), raw, opt, seq);
}

QImage prepare(const QString &sourcePath, const QImage &raw, const PrepareOptions &opt, int seq)
{
    return prepareImpl(sourcePath, raw, opt, seq);
}

QString monitorTag(const QString &screenName, const QRect &geometry,
                   const QString &profilePath, const QDateTime &profileMtime)
{
    // 几何进键：同一 profile 挂到不同屏幕（或 DPR/布局变化）不串帧。
    return QStringLiteral("%1|%2x%3@%4,%5|profile=%6|mtime=%7")
        .arg(screenName, QString::number(geometry.width()),
             QString::number(geometry.height()),
             QString::number(geometry.x()), QString::number(geometry.y()),
             profilePath, profileMtime.isValid() ? profileMtime.toString(Qt::ISODate)
                                                  : QStringLiteral("none"));
}

QString cacheKey(const QString &path, qint64 mtimeSec,
                 const PrepareOptions &opt, const QString &monitorTag)
{
    // 键覆盖四类会改变输出的条件：图源内容(mtime)、ICC 开关、HDR 开关、显示 profile。
    return QStringLiteral("%1|mtime=%2|icc=%3|tonemap=%4|monitor=%5")
        .arg(path, QString::number(mtimeSec),
             opt.imageIcc ? QStringLiteral("1") : QStringLiteral("0"),
             opt.hdrTonemap ? QStringLiteral("1") : QStringLiteral("0"),
             monitorTag);
}

} // namespace DisplayFrame
