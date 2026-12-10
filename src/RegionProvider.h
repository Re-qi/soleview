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

#include <functional>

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

// #25 K2b：行带接收器。RegionProvider 只负责「解一行、攒一带、交出去」，
// 不认识 TileStore；降采样与落盘由 TileBuilder 实现。
class TileSink
{
public:
    virtual ~TileSink() = default;
    // level=0 时 argb 是 width×bandRows 的紧密行带（无 padding）；每像素
    // bandChannels() 字节：3=RGB888，4=RGBA8888（R,G,B,A 内存序）。
    virtual void onBandReady(int level, int bandRows, const uchar *argb, int width) = 0;
    // 每交完一带查一次；true 表示立即停止解码并清理。
    // 只反映「用户取消 / 调用方主动中止」，绝不能把下游写盘失败折进来——
    // 否则上层会把写盘失败当成取消静默不回落。
    virtual bool isCancelled() const = 0;
    // 下游（建层/落盘）已经失败：解码侧应当尽早停手，但原因要单独回报。
    virtual bool failed() const { return false; }
    // 建层需要 4ch alpha 行带（源图首遍实测出现过 alpha<255）。默认 false：
    // 不透明图仍走 3ch，零额外拷贝。
    virtual bool wantsAlpha() const { return false; }
};

// 仅供测试：让整图直出的那一次分配确定性失败（验证「整图分配失败绝不能连累
// 单遍流式建层」）。默认 false，生产零影响。
void setTestWholeImageAllocFail(bool fail);

// 按 maxSize 约束读出一张全览。失败返回空图，调用方静默回退全量解码。
// 峰值内存：一条扫描线 + 目标图。不读整图，不分配整图。
// sink != nullptr 时，同一遍 inflate 里额外把每个源行写进 256 行行带并整带交出
// （只多一块 width×256×channels 的缓冲），用于流式建瓦片；全览输出行为不变。
// 取消返回空图且 errOut="cancelled"。
// hasAlphaOut 非空时回报源 PNG 是否真的出现过 alpha<255（RGBA 头不等于有透明像素）。
// wholeOut 非空时（#96 轨道一），同一遍 inflate 里额外把每个源行按原始分辨率写进
// 这张整图，调用方负责按 PerfBudget 判定是否有资格要它；解不完时 wholeOut 保持空图。
// 整图是可选增强：分配失败只让 wholeOut 保持空图，单遍流式（瓦片 + 全览）照旧完成。
//
// onProgress（#96 冷开进度条）：解到一定行数时回调 0..100（按源行计，单调不减）。
// 回调在解码线程执行，只允许做 queued 回投；为空时零开销。
//
// useIcc（#93-b）：true 时带 iCCP 的 PNG 在行级转换成 sRGB 再交给带/全览/整图；
// false 时像素原样输出，只在返回值上标注源色彩空间（交由显示层按开关转换）。
QImage readOverview(const QString &path, const QSize &maxSize,
                    QString *errOut = nullptr, TileSink *sink = nullptr,
                    bool *hasAlphaOut = nullptr, QImage *wholeOut = nullptr,
                    std::function<void(int)> onProgress = {}, bool useIcc = false);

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

// 是否可走瓦片路径。sdrOnly=true 时排除带 ICC 的图（调用方不做 ICC 转换）；
// sdrOnly=false 时允许 iCCP（行源会透传 profile，由建层/显示按开关转换）。
// 允许 colorType 6，但瓦片存 RGB、alpha 会被丢弃（与全览路径同口径，
// 半透明区域会显示为原色而非背景混合，属第一刀已知边界）。
bool tileEligible(const PngFacts &facts, bool sdrOnly = true);

}   // namespace RegionProvider
