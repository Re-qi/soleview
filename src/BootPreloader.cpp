#include "BootPreloader.h"

#include "ArchiveStore.h"
#include "Config.h"
#include "DecodeLimits.h"
#include "PathNormalize.h"
#include "RegionProvider.h"
#include "DecodeService.h"
#include "DisplayFrame.h"
#include "ExtraImageLoader.h"
#include "LoadError.h"
#include "PsdLoader.h"
#include "RawImageLoader.h"
#include "SvgLoader.h"
#include "TileRowPump.h"

#include <QDeadlineTimer>
#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QThread>
#include <QWaitCondition>

namespace BootPreloader {

namespace {

struct Slot
{
    QString path;
    QString matchKey;  // 分隔符/大小写归一后的比较键（Windows 大小写不敏感）
    qint64 mtimeSec = 0;
    qint64 sizeBytes = 0;
    Options opt;
    QImage image;
    bool started = false;   // 本槽已认领一个目标（即使还没解完）
    bool finished = false;  // worker 已落地（成功 or 失败），用于唤醒 waiter
    bool ready = false;     // 有可复用的就绪帧
};

QMutex g_mutex;
QWaitCondition g_done;
Slot g_slot;
quint64 g_token = 0;

// 必须在持锁状态下调用。作废当前任务和结果，旧 worker 回来按 token 自弃。
void clearLocked()
{
    ++g_token;
    g_slot = Slot();
    g_done.wakeAll();
}

// 启动参数与 MainWindow::openFile 的唯一归一化口径：本地文件还原 8.3 短名并
// 取绝对长路径；包内条目原样返回。UNC 只统一分隔符、不做 cleanPath 以外的
// 任何 I/O（#53：GUI 线程绝不因路径字符串去碰网络）。
QString canonicalBootPath(const QString &path)
{
    if (path.isEmpty() || ArchiveStore::isEntryPath(path)) {
        return path;
    }
    if (PathNormalize::isUncPath(path)) {
        return QDir::cleanPath(QDir::fromNativeSeparators(path));
    }
    return PathNormalize::toLongPath(QFileInfo(path).absoluteFilePath());
}

// 字面比较键：统一 '/'，Windows 下再折叠大小写（盘符大小写也算同一路径）。
QString bootMatchKey(const QString &path)
{
    QString key = path;
    key.replace(QLatin1Char('\\'), QLatin1Char('/'));
#ifdef Q_OS_WIN
    key = key.toLower();
#endif
    return key;
}

// 快路径不碰文件系统；仅当字面写法不一致时才回退到归一化比较，兼容命令行
// 传来的反斜杠 / 相对路径 / 8.3 短名与前台长路径之间的失配。
bool slotMatchesPath(const Slot &slot, const QString &path)
{
    if (slot.path == path || slot.matchKey == bootMatchKey(path)) {
        return true;
    }
    if (path.isEmpty() || slot.matchKey.isEmpty()) {
        return false;
    }
    return slot.matchKey == bootMatchKey(canonicalBootPath(path));
}

qint64 mtimeOf(const QString &path)
{
    return QFileInfo(path).lastModified().toSecsSinceEpoch();
}

qint64 sizeOf(const QString &path)
{
    return QFileInfo(path).size();
}

bool sameOptions(const Options &a, const Options &b)
{
    return a.imageIcc == b.imageIcc && a.hdrTonemap == b.hdrTonemap
           && qFuzzyCompare(a.hdrEv + 1.0f, b.hdrEv + 1.0f) && a.noRaw == b.noRaw;
}

// 这些 extra 格式的解码尺寸取决于视口提示，而启动时还不知道视口；
// 复用会造成「预解码尺寸 != 前台全量尺寸」，直接跳过交给原路径。
bool isViewportSizedExtra(const QString &suffix)
{
    static const QSet<QString> kSkip = {
        QStringLiteral("wmf"), QStringLiteral("emf")
    };
    return kSkip.contains(suffix);
}

// #25 O-1 / O-2：这张图的前台打开路径是否由瓦片接管（不再消费整图预解码）。
// 瓦片命中/流式建层只需要 overview.png 或按带解码，BootPreloader 在这里预先
// 整图解码只会：① 和 Heavy 车道的 overview 读抢 CPU/磁盘（重开 ov_ms 300+ms）；
// ② 把几百 MB 整图（无 overview 的 JPEG/BMP/538 MiB TIFF）留在内存里，
// 前台却从不 take()，白白制造峰值。仅当瓦片开关打开且本地路径时判定。
bool tileOpenOwnsPath(const QString &path, const QString &suffix, const Options &opt)
{
    if (!Config::instance().tileStore() || PathNormalize::isUncPath(path)) {
        return false;   // 关闭瓦片 / 网络盘：完整保留原有预解码与 #73 行为
    }
    // P2-1：TIFF 不能一律跳过。PyramidEngine 只接管「分块且达阈值」或「条带且
    // stripTileEligible」的文件；多页 / 16bit / CMYK / 非白名单压缩等都会回落
    // requestFull（ImageCache 会消费预解码），小图也走整图路径。这里用
    // TileRowPump 的头/IFD 探测（libtiff 只读 TAG，不解像素）拿尺寸与资格：
    // 仅当达到全览门限且确实会由金字塔/流式瓦片接管时才跳过整图预解码。
    if (suffix == QLatin1String("tif") || suffix == QLatin1String("tiff")) {
        const TileRowPump::SourceInfo info = TileRowPump::probe(path, opt.imageIcc);
        if (!info.valid || !RegionProvider::wantsOverview(info.size(), QSize())) {
            return false;   // 未知/小图：保留预解码
        }
        // tiff-tiled 交后台 PyramidEngine 判定是否接管；多页/回退类不跳过。
        return info.eligible
               || (info.reason == QLatin1String("tiff-tiled") && !info.multiPage);
    }
    // 与 MainWindow 的分派门限同口径：白名单格式 + 达到全览门限才走瓦片。
    // probe 只读文件头（PNG 到首个 IDAT / JPEG 头 / BMP 头），不解像素。
    const TileRowPump::SourceInfo info = TileRowPump::probe(path, opt.imageIcc);
    if (!info.valid || !info.eligible) {
        return false;
    }
    return RegionProvider::wantsOverview(info.size(), QSize());
}

// 与前台同一条生产链路：解码 → DisplayFrame::prepare（ICC / tone map）。
// 走的是 ImageCache 全图分支同一批入口，保证复用结果的像素与常规加载一致。
QImage decodeAndPrepare(const QString &path, const Options &opt)
{
    // 测试注入的慢解码：仅用于确定性地覆盖 takeBlocking 超时路径，
    // 正式运行没有这个环境变量（值为空/0）。
    const QByteArray delay = qgetenv("SOLEVIEW_BOOT_PRELOAD_DELAY_MS");
    if (!delay.isEmpty()) {
        const int ms = delay.toInt();
        if (ms > 0 && ms < 60000) {
            QThread::msleep(static_cast<unsigned long>(ms));
        }
    }

    QString err;
    LoadErrorCategory cat = LoadErrorCategory::None;
    QImage img;
    // #37 同源风险：任何整图解码入口在 read() 之前都要过同一道门限。
    // 门限外返回空图（不申请内存），前台会按原拒绝路径报 TooLarge。
    // #73：PNG 用轻量头解析拿尺寸，绕开 QImageReader 的构造开销（152 MB 的图
    // 上构造 + setAutoTransform 实测要 3 秒）。
    QSize srcSize;
    if (RegionProvider::supportsOverview(path)) {
        srcSize = RegionProvider::probeSize(path);
    }
    if (!srcSize.isValid()) {
        QImageReader probe(path);
        srcSize = probe.size();
    }
    if (DecodeLimits::exceeds(srcSize)) {
        return QImage();
    }
    // #73：预解码阶段对大图也走全览降采样。否则这里全量解 6 s，前台 worker
    // 等 3 s 超时后再自己解一遍——同一张图解两次，首屏直接翻倍。
    if (RegionProvider::supportsOverview(path)
        && RegionProvider::wantsOverview(srcSize, QSize())) {
        img = RegionProvider::readOverview(path, QSize(), &err);
    }
    if (img.isNull()) {
        if (ExtraImageLoader::isExtraPath(path)) {
            img = ExtraImageLoader::load(path, QSize(), &err, &cat, opt.hdrTonemap, opt.hdrEv);
        } else {
            QImageReader reader(path);
            reader.setAutoTransform(true);
            img = reader.read();
        }
    }
    if (img.isNull()) {
        return QImage();
    }
    // 带源路径：无内嵌 ICC 时按 EXIF 声明补色彩空间（#51），与前台同一口径。
    return DisplayFrame::prepare(path, img, DisplayFrame::PrepareOptions{opt.imageIcc, opt.hdrTonemap});
}

} // namespace

Options optionsFromConfig()
{
    Options o;
    o.imageIcc = Config::instance().imageIcc();
    o.hdrTonemap = Config::instance().hdrTonemap();
    o.hdrEv = Config::instance().hdrExposureEv();
    o.noRaw = Config::instance().noRawLoad();
    return o;
}

void start(const QString &path)
{
    // 包内条目不是独立文件（没有 mtime/size），本版不预解码。
    if (path.isEmpty() || ArchiveStore::isEntryPath(path)) {
        return;
    }
    const QFileInfo fi(path);
    if (!fi.isFile()) {
        return;
    }
    // 命令行路径可能是反斜杠 / 相对路径 / 8.3 短名；与 MainWindow::openFile
    // 同口径归一化后再探测和解码，否则前台拿到的长路径永远取不到这份结果。
    const QString canonical = PathNormalize::isUncPath(path)
                                  ? QDir::cleanPath(QDir::fromNativeSeparators(path))
                                  : PathNormalize::toLongPath(fi.absoluteFilePath());
    const QString suffix = fi.suffix().toLower();
    // RAW / PSD / SVG / 视口相关矢量走各自 loader，QImageReader 的结果不等价。
    if (isRawFilePath(path) || PsdLoader::isPsdPath(path) || SvgLoader::isSvgPath(path)
        || isViewportSizedExtra(suffix)) {
        return;
    }
    const Options opt = optionsFromConfig();
    // #25 O-1/O-2：命中已有瓦片缓存或满足瓦片资格的大图，前台根本不用整图预解码。
    // 必须先于 QImageReader 探测：大 PNG 构造 QImageReader 本身就要数秒（#73）。
    if (tileOpenOwnsPath(canonical, suffix, opt)) {
        return;
    }
    // 只看头部拿尺寸：门限外的图连后台都不解，避免亿像素 TIFF 在这里 OOM。
    QImageReader probe(canonical);
    if (DecodeLimits::exceeds(probe.size())) {
        return;
    }

    Slot slot;
    slot.path = canonical;
    slot.matchKey = bootMatchKey(canonical);
    slot.mtimeSec = fi.lastModified().toSecsSinceEpoch();
    slot.sizeBytes = fi.size();
    slot.opt = opt;
    // worker 落地时会 g_slot = slot；started 必须在快照里就是 true，
    // 否则消费端的 !started 快路径会把已就绪结果当成「从未启动」丢掉。
    slot.started = true;

    quint64 token = 0;
    {
        QMutexLocker lock(&g_mutex);
        token = ++g_token;
        g_slot = Slot();
        g_slot.path = slot.path;        // 只占位，ready 仍为 false
        g_slot.matchKey = slot.matchKey;
        g_slot.started = true;
    }

    DecodeService::instance().submit(DecodeService::Lane::InteractiveFast, [slot, token]() {
        const QImage img = decodeAndPrepare(slot.path, slot.opt);
        QMutexLocker lock(&g_mutex);
        if (token == g_token && g_slot.matchKey == slot.matchKey) {
            if (!img.isNull()) {
                g_slot = slot;
                g_slot.image = img;
                g_slot.ready = true;
            }
            g_slot.finished = true;   // 失败也要唤醒，waiter 不必白等满 timeout
        }
        g_done.wakeAll();
    });
}

bool take(const QString &path, QImage *out)
{
    QMutexLocker lock(&g_mutex);
    if (!g_slot.started) {
        return false;   // 未启动场景：连 canonicalBootPath 的 I/O 都不做
    }
    if (!slotMatchesPath(g_slot, path)) {
        // 目标已经换成别的图：旧结果没有消费方，立刻作废。
        clearLocked();
        return false;
    }
    if (!g_slot.finished || !g_slot.ready) {
        return false;   // 还在飞：留给 worker 的 takeBlocking 合流
    }
    // 图源在预解码期间被改写 → 结果作废。槽里存的是归一化路径。
    if (g_slot.mtimeSec != mtimeOf(g_slot.path) || g_slot.sizeBytes != sizeOf(g_slot.path)) {
        clearLocked();
        return false;
    }
    // 选项变了（ICC / tone map / EV / RAW 开关）→ 帧不能再复用。
    if (!sameOptions(g_slot.opt, optionsFromConfig())) {
        clearLocked();
        return false;
    }
    if (out) {
        *out = g_slot.image;
    }
    clearLocked();   // 只消费一次
    return true;
}

bool takeBlocking(const QString &path, QImage *out, int timeoutMs,
                  const Options &expected)
{
    QMutexLocker lock(&g_mutex);
    if (!g_slot.started) {
        return false;   // 未启动场景：零文件系统调用
    }
    if (!slotMatchesPath(g_slot, path)) {
        clearLocked();
        return false;
    }
    // 等待期间槽可能被 start() 换成另一张图；用 matchKey 当版本戳，
    // 唤醒后必须还是当初这一次请求对应的槽，否则连晚到的结果一起作废。
    const QString expectedKey = g_slot.matchKey;
    if (!g_slot.finished) {
        g_done.wait(&g_mutex, QDeadlineTimer(qMax(0, timeoutMs)));
    }
    if (g_slot.matchKey != expectedKey || !g_slot.finished || !g_slot.ready) {
        // 超时或解码失败：连晚到的结果一起作废，不让它常驻内存。
        if (g_slot.started) {
            clearLocked();
        }
        return false;
    }
    if (g_slot.mtimeSec != mtimeOf(g_slot.path) || g_slot.sizeBytes != sizeOf(g_slot.path)) {
        clearLocked();
        return false;
    }
    if (!sameOptions(g_slot.opt, expected)) {
        clearLocked();
        return false;
    }
    if (out) {
        *out = g_slot.image;
    }
    clearLocked();
    return true;
}

bool takeBlocking(const QString &path, QImage *out, int timeoutMs)
{
    return takeBlocking(path, out, timeoutMs, optionsFromConfig());
}

void forget(const QString &path)
{
    QMutexLocker lock(&g_mutex);
    if (!g_slot.started) {
        return;   // 未启动场景：零文件系统调用
    }
    if (slotMatchesPath(g_slot, path)) {
        clearLocked();
    }
}

void reset()
{
    QMutexLocker lock(&g_mutex);
    clearLocked();
}

} // namespace BootPreloader
