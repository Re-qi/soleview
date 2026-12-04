#include "ImagePerf.h"

#include "PerfProbe.h"

#include <QList>

#include <algorithm>
#include <atomic>

namespace ImagePerf {
namespace {

struct Store
{
    std::mutex mutex;
    QHash<int, Timeline> timelines;
    bool attached = false;
};

Store &store()
{
    static Store s;
    return s;
}

// 采样开关：worker 每次打点先读它，关闭时零锁零分配直接返回。
std::atomic<bool> &enabledRef()
{
    static std::atomic<bool> on{false};
    return on;
}

double spanMs(qint64 fromUs, qint64 toUs)
{
    if (fromUs < 0 || toUs < 0 || toUs < fromUs)
        return -1.0;
    return double(toUs - fromUs) / 1000.0;
}

void trimLocked(Store &s)
{
    // 连翻只留最近 8 次流程：够 HUD 读当前/上一张，也不会无限增长。
    constexpr int kKeep = 8;
    if (s.timelines.size() <= kKeep)
        return;
    QList<int> keys = s.timelines.keys();
    std::sort(keys.begin(), keys.end());
    for (int i = 0; i < keys.size() - kKeep; ++i)
        s.timelines.remove(keys.at(i));
}

} // namespace

Route routeFromDetail(const QByteArray &detail)
{
    // 顺序敏感：heif-sniff 必须先于其它判断，但只认 heif 前缀。
    if (detail.isEmpty())
        return Route::None;
    if (detail == QByteArrayLiteral("qimagereader"))
        return Route::Normal;
    if (detail == QByteArrayLiteral("raw"))
        return Route::Raw;
    if (detail == QByteArrayLiteral("heif") || detail == QByteArrayLiteral("heif-sniff"))
        return Route::Heif;
    if (detail == QByteArrayLiteral("psd"))
        return Route::Psd;
    if (detail == QByteArrayLiteral("svg"))
        return Route::Svg;
    if (detail == QByteArrayLiteral("archive"))
        return Route::Archive;
    if (detail == QByteArrayLiteral("extra"))
        return Route::Extra;
    if (detail == QByteArrayLiteral("boot-reuse"))
        return Route::BootReuse;
    if (detail == QByteArrayLiteral("overview"))
        return Route::Overview;
    if (detail == QByteArrayLiteral("pyramid"))
        return Route::Pyramid;
    return Route::None;
}

double Timeline::infoMs() const { return spanMs(taskUs, probeUs); }
double Timeline::previewMs() const { return spanMs(openUs, previewUs); }
double Timeline::decodeMs() const { return spanMs(probeUs, readUs); }
double Timeline::colorMs() const { return spanMs(readUs, iccUs); }
double Timeline::renderMs() const { return spanMs(showUs, doneUs); }
double Timeline::totalMs() const
{
    const qint64 endUs = doneUs >= 0 ? doneUs : paintUs;
    return spanMs(openUs, endUs);
}

Snapshot summarize(const Timeline &t, const QString &path)
{
    Snapshot s;
    s.path = path;
    s.sampled = t.openUs >= 0 && (t.doneUs >= 0 || t.showUs >= 0 || t.paintUs >= 0);
    s.valid = s.sampled;
    s.cacheHit = t.cacheHit;
    s.cacheMarked = t.cacheMarked;
    s.cacheCleared = t.cacheCleared;
    s.infoMs = t.infoMs();
    s.previewMs = t.previewMs();
    s.decodeMs = t.decodeMs();
    s.colorMs = t.colorMs();
    s.renderMs = t.renderMs();
    s.totalMs = t.totalMs();
    s.route = routeFromDetail(t.detail);
    // 没有任何解码阶段且命中主缓存：路径就是「主缓存命中」，不能落成空路径。
    if (s.route == Route::None && t.cacheMarked && t.cacheHit && t.readUs < 0)
        s.route = Route::CacheHit;
    return s;
}

void setLiveEnabled(bool on)
{
    Store &s = store();
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        if (!s.attached) {
            PerfProbe::setRecorder(&ImagePerf::recordMark);
            s.attached = true;
        }
        if (!on)
            s.timelines.clear();
    }
    enabledRef().store(on, std::memory_order_release);
}

bool liveEnabled()
{
    return enabledRef().load(std::memory_order_acquire);
}

void recordMark(int seq, const char *stage, const char *detail, qint64 us)
{
    if (!enabledRef().load(std::memory_order_relaxed) || seq <= 0 || !stage)
        return;
    Store &s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    Timeline &t = s.timelines[seq];
    const QLatin1String name(stage);
    if (name == QLatin1String("open")) {
        t.openUs = us;
    } else if (name == QLatin1String("decode-start")) {
        t.taskUs = us;
    } else if (name == QLatin1String("probe-done")) {
        t.probeUs = us;
    } else if (name == QLatin1String("read-decode-done")) {
        t.readUs = us;
        t.detail = QByteArray(detail ? detail : "");
    } else if (name == QLatin1String("icc-done")) {
        t.iccUs = us;
    } else if (name == QLatin1String("decode-full")) {
        t.decodeFullUs = us;
    } else if (name == QLatin1String("show-preview")) {
        t.previewUs = us;
    } else if (name == QLatin1String("show-full")) {
        t.showUs = us;
    } else if (name == QLatin1String("show-done")) {
        t.doneUs = us;
    } else if (name == QLatin1String("first-paint")) {
        t.paintUs = us;
    } else if (name == QLatin1String("cache-hit")) {
        t.cacheHit = true;
        t.cacheMarked = true;
    } else if (name == QLatin1String("cache-miss")) {
        t.cacheHit = false;
        t.cacheMarked = true;
    }
    trimLocked(s);
}

Timeline timelineFor(int seq)
{
    Store &s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.timelines.value(seq);
}

} // namespace ImagePerf
