#pragma once

// 图片信息 HUD「性能」页的纯逻辑快照（Issue #67）。
// ---------------------------------------------------------------------------
// 数据只来自已有 PerfProbe 阶段打点与 ImageCache 的真实缓存标记，不估算、不补零：
//   open → decode-task → probe-done → read-decode-done → icc-done
//        → decode-full → show-preview/show-full → show-done → first-paint
// 每个阶段都是 QElapsedTimer 单调时钟（微秒）。缺失阶段在界面上显示「—」。
//
// 本文件不依赖 Windows / Qt Widgets：Timeline::summarize() 可在单元测试里直接
// 喂时间戳验证分段计算；live recorder 把 PerfProbe 打点按 seq 归组，供 HUD 读取。
#include <QByteArray>
#include <QHash>
#include <QString>
#include <mutex>

namespace ImagePerf {

// 加载路径（只做分类，文案由 MetadataPanel 按当前界面语言翻译）。
enum class Route {
    None = 0,
    CacheHit,
    Normal,
    Raw,
    Heif,
    Psd,
    Svg,
    Archive,
    Extra,
    BootReuse,
    Overview,
    Pyramid,
};

// 由 PerfProbe「read-decode-done」的 detail 判定真实解码分支。
Route routeFromDetail(const QByteArray &detail);

// 一次打开流程的阶段时间戳（微秒，-1 = 未记录）。
struct Timeline
{
    qint64 openUs = -1;
    qint64 taskUs = -1;
    qint64 probeUs = -1;
    qint64 readUs = -1;
    qint64 iccUs = -1;
    qint64 decodeFullUs = -1;
    qint64 previewUs = -1;   // show-preview（首帧预览上屏）
    qint64 showUs = -1;      // show-full（全量帧开始装图）
    qint64 doneUs = -1;      // show-done（setPixmap 完成）
    qint64 paintUs = -1;     // first-paint（画布首帧）

    QByteArray detail;       // read-decode-done 的 loader 分支
    bool cacheHit = false;
    bool cacheMarked = false; // 本图 requestFull 是否命中主缓存
    bool cacheCleared = false; // 用户点过「清理缓存」（展示用，不影响历史耗时）

    // 每段耗时（毫秒，-1 = 该段不存在）。段与段互不重叠，sum 可小于总耗时
    // （差额是排队/调度，不编造成任何一段）。
    double infoMs() const;
    double previewMs() const;
    double decodeMs() const;
    double colorMs() const;
    double renderMs() const;
    double totalMs() const;
};

// HUD 直接消费的最终快照。
struct Snapshot
{
    QString path;
    bool valid = false;
    bool sampled = false;    // 采样开启且至少拿到 open→上屏
    Route route = Route::None;
    bool cacheHit = false;
    bool cacheMarked = false;
    bool cacheCleared = false;
    double infoMs = -1.0;
    double previewMs = -1.0;
    double decodeMs = -1.0;
    double colorMs = -1.0;
    double renderMs = -1.0;
    double totalMs = -1.0;

    // 资源占用（由 MainWindow 从操作系统读取后填入；-1 = 未采样）。
    qint64 pixelBytes = -1;
    qint64 rssBytes = -1;
    qint64 peakRssBytes = -1;
    double cpuPercent = -1.0;   // 单核百分比；coresUsed 为折算核数
    double coresUsed = -1.0;
    // 主帧缓存实时占用（ImageCache 真实读数，用于「缓存状态」行）。
    qint64 cacheUsedBytes = -1;
    qint64 cacheLimitBytes = -1;
};

Snapshot summarize(const Timeline &timeline, const QString &path);

// —— 实时记录器（PerfProbe 回调）——
// 默认关闭；HUD「性能检测」开关调用 setLiveEnabled。关闭时 record() 首判即返回，
// 不取时、不锁表，翻页路径零额外开销。
void setLiveEnabled(bool on);
bool liveEnabled();
void recordMark(int seq, const char *stage, const char *detail, qint64 us);
Timeline timelineFor(int seq);

} // namespace ImagePerf
