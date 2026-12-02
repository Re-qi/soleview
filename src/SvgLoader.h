#pragma once

#include <QImage>
#include <QSize>
#include <QString>
#include <QTimer>

#include <functional>
#include <utility>

#include "LoadError.h"

// 矢量 SVG / SVGZ 打开（派单《格式扩展三件》2026-11-18，T1 补齐 .svgz）。
//
// 白名单仍然只有一份：`DirectoryLoader.cpp` 的 kImageGroups 里加一项 svg，
// 目录扫描、文件对话框过滤器、设置页「全部支持格式」都从那张表派生。
// 本模块只负责「SVG 文件 → QImage」这一步，与 PsdLoader 同一定位。
//
// 技术路线（盘点结论）：QSvgRenderer（Qt6::Svg，主程序已因 Fluent 图标硬依赖
// Qt6Svg.dll），**不走 imageformats/qsvg 插件**：
//  - 插件 read() 按 SVG 自带的 width/height 一次栅格化，没有外部可调的栅格上限，
//    viewBox 50000px 的样张会直接申请同等量级位图（56MB/边，平方级爆内存）；
//  - QSvgRenderer 由调用方给栅格尺寸，单边/总像素上限在本模块兜住；
//  - 插件只是「能不能读」的开关，读回什么尺寸不可控，栏图/缩略图/全图三处
//    需要不同尺寸，插件做不到。
// 结果带 alpha（SVG 常带透明底），画布透明处理沿用既有棋盘逻辑，不新增开关。
namespace SvgLoader {

// 栅格上限：单边 4096 px、总像素 800 万（ARGB32 约 32 MB）。放大查看靠
// 「按当前倍率重新栅格化」而不是把位图开到无限大；上限只影响病态文件。
inline constexpr int kRasterEdgeLimit = 4096;
inline constexpr qint64 kRasterPixelLimit = 8000000;
// 缩放落点后等待多久再重栅格化：120–200ms 区间取 160ms，连续滚轮只触发一次。
inline constexpr int kRasterDebounceMs = 160;

bool isSvgPath(const QString &path);

// 栅格化到 QImage。
//  box          视口/缩略图请求盒（可为空：按 SVG 自带尺寸渲染）
//  allowUpscale true  —— 全图：小于视口时放大到视口像素（首次开图顶住清晰度）
//                false —— 缩略图/拖动预览：只缩不放
// 返回图带 intrinsic size 提示（见 intrinsicSizeHint），供画布把「100%」按
// SVG 原始像素尺寸而不是栅格位图尺寸计算。
// 失败返回空 QImage：error 是英文技术细节（只进诊断报告，不直接上屏），
// category 由 loader 层定性，UI 只按类别取文案（与 PSD/魔数白名单同一约定）。
QImage render(const QString &path, const QSize &box, bool allowUpscale,
              QString *error = nullptr, LoadErrorCategory *category = nullptr);

// 只读解析 SVG 自带尺寸（width/height 优先，其次 viewBox）；不栅格化。
// 失败返回空 QSize，错误口径与 render 一致。
QSize intrinsicSize(const QString &path, QString *error = nullptr,
                    LoadErrorCategory *category = nullptr);

// 请求尺寸 → 受硬上限约束的实际栅格尺寸（纯函数，单测直接覆盖）。
QSize clampRasterSize(const QSize &requested);

// intrinsic size 随 QImage 文本元数据传递：解码线程产出后缓存/上屏链路
// （QCache、DisplayFrame::prepare 都是隐式共享）不会把它丢掉。画布读它即可，
// 不必在 GUI 线程再读一遍 SVG 文件。
void setIntrinsicSizeHint(QImage *image, const QSize &intrinsic);
QSize intrinsicSizeHint(const QImage &image);

// 缩放落点防抖闸门：连续滚轮每次 schedule() 都重启定时器，只有停手
// kRasterDebounceMs 后回调一次。纯 QtCore，无窗口依赖，可独立单测。
class SvgRasterGate
{
public:
    using Callback = std::function<void(qreal zoom, QSize target)>;

    SvgRasterGate()
    {
        m_timer.setSingleShot(true);
        m_timer.setInterval(kRasterDebounceMs);
        // 三参重载：闸门本身不是 QObject，定时器是成员、生命周期完全由闸门持有。
        QObject::connect(&m_timer, &QTimer::timeout, [this]() {
            if (m_callback) {
                m_callback(m_zoom, m_target);
            }
        });
    }

    void setCallback(Callback callback) { m_callback = std::move(callback); }
    void schedule(qreal zoom, const QSize &target)
    {
        m_zoom = zoom;
        m_target = target;
        m_timer.start(kRasterDebounceMs);
    }
    void cancel() { m_timer.stop(); }
    bool isScheduled() const { return m_timer.isActive(); }

    // natural × zoom × DPR，向上取整后过 clampRasterSize。
    static QSize targetSize(const QSize &intrinsic, qreal zoom, qreal dpr);
    // 当前栅格是否已够用；只有当目标明显超过当前栅格（>5%）才值得重解码。
    static bool needsReraster(const QSize &currentRaster, const QSize &target);

private:
    QTimer m_timer;
    Callback m_callback;
    qreal m_zoom = 1.0;
    QSize m_target;
};

}   // namespace SvgLoader
