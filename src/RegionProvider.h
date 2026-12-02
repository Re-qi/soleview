#pragma once

// 大图全览降采样（#73 / 上游 #25 阶段一）。
//
// 目的：超过阈值的图片打开时，不要为了「先看一眼」就把整图解进内存。
// 32000×9038 的 PNG 全量解要 6.2 s、峰值 1.16 GB；按视口尺寸流式降采样
// 只要 3.3 s、峰值十几 MB —— 因为跳过了 filter 重建、1.16 GB 分配与全分辨率写入，
// 而压缩流的 inflate 本身仍要全量走一遍（这个底是 3.1 s 左右，省不掉）。
//
// 只做「读出全览」，不做缓存、不落盘、不管缩放细节。放大后补细节属阶段二。

#include <QImage>
#include <QSize>
#include <QString>

namespace RegionProvider {

// 该文件是否有廉价降采样路径。当前只有 PNG（libpng 逐行读）。
bool supportsOverview(const QString &path);

// 轻量尺寸探测：只读 PNG 的 IHDR（前 33 字节），不构造 QImageReader。
// 实测 QImageReader 的构造 + setAutoTransform 在 152 MB 的 PNG 上要 3 秒，
// 走全览前必须用它代替，否则省下的时间全被探测吃回去。
// 非 PNG / 头不完整返回无效 QSize。
QSize probeSize(const QString &path);

// 这张图的尺寸是否「大到值得走全览」。普通图必须继续走原全量路径，
// 否则为了超大图把 1920×1080 的打开速度也拖慢。
// src 是源图尺寸，viewport 是当前视口（用于判断降采样是否真有意义）。
bool wantsOverview(const QSize &src, const QSize &viewport);

// 按 maxSize 约束读出一张全览。失败返回空图，调用方静默回退全量解码。
// 峰值内存：一条扫描线 + 目标图。不读整图，不分配整图。
QImage readOverview(const QString &path, const QSize &maxSize, QString *errOut = nullptr);

// —— #25 阶段二（第一刀 PNG）专用 ——

// PNG 头部事实：解一次 chunk 头到首个 IDAT 即停（1 次 open），不做解码。
struct PngFacts
{
    int w = 0;
    int h = 0;
    int bitDepth = 0;
    int colorType = 0;      // 0=gray 2=RGB 3=palette 4=gray+alpha 6=RGBA
    bool hasIcc = false;    // 有 iCCP
    bool hasTrns = false;   // 有 tRNS（调色板/单色透明）
    bool isApng = false;    // 有 acTL（动图）
    bool interlaced = false;
    bool valid = false;
};

PngFacts probeFacts(const QString &path);

// 是否可走瓦片路径。sdrOnly=true 时排除带 ICC 的图（瓦片层不做 ICC 转换）。
// 允许 colorType 6，但瓦片存 RGB、alpha 会被丢弃（与全览路径同口径，
// 半透明区域会显示为原色而非背景混合，属第一刀已知边界）。
bool tileEligible(const PngFacts &facts, bool sdrOnly = true);

}   // namespace RegionProvider
