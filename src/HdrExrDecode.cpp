#include "HdrExrDecode.h"

#include "DecodeLimits.h"   // 全量解码门限（BUG-20261127-02）与主程序同源
#include "HdrPreview.h"

#include <QFile>
#include <QFileInfo>
#include <QRunnable>
#include <QThread>
#include <QThreadPool>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <vector>

#ifdef HAS_OPENEXR
#include <ImfArray.h>
#include <ImfChromaticities.h>
#include <ImfChromaticitiesAttribute.h>
#include <ImfIO.h>
#include <ImfRgbaFile.h>
#include <ImfThreading.h>
#include <ImathBox.h>
#include <mutex>
#endif

namespace {

// 亮度统计的采样目标：约 20 万点。再多对白点几乎没有影响，只是白花 CPU。
constexpr double kMeterSamples = 200000.0;

void setFail(const QString &msg, LoadErrorCategory cat, QString *errOut, LoadErrorCategory *catOut)
{
    if (errOut) {
        *errOut = msg;
    }
    if (catOut) {
        *catOut = cat;
    }
}

bool validRasterSize(int w, int h)
{
    // 门限口径统一在 DecodeLimits（单边 65536 / 总量 4.5 亿），不在这里另立一份。
    return w > 0 && h > 0 && !DecodeLimits::exceeds(QSize(w, h));
}

int meterStep(int w, int h)
{
    const double s = std::sqrt(double(w) * double(h) / kMeterSamples);
    return std::max(1, int(s));
}

// numThreads 语义：0 = 自动（decodeThreadCount()），1 = 单线程，>=2 = 显式并行度
// （上限 8，与 decodeThreadCount 同口径）。显式值让分块数可控、可单测；生产只传 0/1。
int resolveThreads(int numThreads)
{
    if (numThreads <= 0) {
        return HdrExrDecode::decodeThreadCount();
    }
    return std::min(numThreads, 8);
}

// 解一行 Radiance 扫描线（新式 RLE / 旧式 RLE / 平铺）。
// out 非空时写 4*w 字节的 RGBE 平面缓冲；out 为空时只走一遍码流、只算下一行起点，
// 用于顺序生成行偏移表。skip 与 decode 共用这一份逻辑，避免两处解析产生偏差。
bool decodeRadianceRow(const uchar *p, int n, int w, qint64 start,
                       uchar *out, qint64 *nextOut, QString *errOut)
{
    qint64 pos = start;
    auto fail = [errOut](QLatin1String msg) -> bool {
        if (errOut) *errOut = QString(msg);
        return false;
    };
    if (pos + 4 > n) {
        return fail(QLatin1String("hdr truncated scanline"));
    }
    const bool newRle = (w >= 8 && w <= 0x7FFF
                         && p[pos] == 2 && p[pos + 1] == 2
                         && (p[pos + 2] & 0x80) == 0
                         && ((int(p[pos + 2]) << 8) | p[pos + 3]) == w);
    // 旧式 RLE 的 (1,1,1,e) 游程要复制上一像素；只在本行内回溯，块间无依赖。
    uchar prev[4] = {0, 0, 0, 0};

    if (newRle) {
        pos += 4;
        for (int ch = 0; ch < 4; ++ch) {
            int x = 0;
            uchar *plane = out ? out + size_t(ch) * size_t(w) : nullptr;
            while (x < w) {
                if (pos >= n) {
                    return fail(QLatin1String("hdr rle eof"));
                }
                const uchar code = p[pos++];
                if (code > 128) {
                    const int cnt = code & 127;
                    if (pos >= n || x + cnt > w) {
                        return fail(QLatin1String("hdr rle overflow"));
                    }
                    const uchar val = p[pos++];
                    if (plane) {
                        std::memset(plane + x, val, size_t(cnt));
                    }
                    prev[ch] = val;
                    x += cnt;
                } else {
                    const int cnt = code;
                    if (cnt == 0 || pos + cnt > n || x + cnt > w) {
                        return fail(QLatin1String("hdr rle raw overflow"));
                    }
                    if (plane) {
                        std::memcpy(plane + x, p + pos, size_t(cnt));
                    }
                    pos += cnt;
                    x += cnt;
                }
            }
        }
        *nextOut = pos;
        return true;
    }

    // Flat / Old RLE
    int x = 0;
    int rshift = 0;
    while (x < w) {
        if (pos + 4 > n) {
            return fail(QLatin1String("hdr flat eof"));
        }
        const uchar r = p[pos++];
        const uchar g = p[pos++];
        const uchar b = p[pos++];
        const uchar e = p[pos++];
        if (r == 1 && g == 1 && b == 1) {
            if (x == 0 || rshift >= 24) {
                return fail(QLatin1String("hdr old rle invalid"));
            }
            const int cnt = int(e) << rshift;
            rshift += 8;
            if (x + cnt > w) {
                return fail(QLatin1String("hdr old rle overflow"));
            }
            if (out) {
                std::memset(out + size_t(x), prev[0], size_t(cnt));
                std::memset(out + size_t(w) + x, prev[1], size_t(cnt));
                std::memset(out + size_t(w) * 2 + x, prev[2], size_t(cnt));
                std::memset(out + size_t(w) * 3 + x, prev[3], size_t(cnt));
            }
            x += cnt;
        } else {
            if (out) {
                out[size_t(x)] = r;
                out[size_t(w) + x] = g;
                out[size_t(w) * 2 + x] = b;
                out[size_t(w) * 3 + x] = e;
            }
            prev[0] = r;
            prev[1] = g;
            prev[2] = b;
            prev[3] = e;
            ++x;
            rshift = 0;
        }
    }
    *nextOut = pos;
    return true;
}

// 单像素 RGBE → 线性 RGB；e==0 表示精确黑。
void linearFromScan(const uchar *scan, int w, int sx, float invExp, float rgb[3])
{
    const uchar e = scan[size_t(w) * 3 + sx];
    if (e == 0) {
        rgb[0] = rgb[1] = rgb[2] = 0.0f;
        return;
    }
    const float f = std::ldexp(1.0f, int(e) - 128 - 8) * invExp;
    rgb[0] = (scan[size_t(sx)] + 0.5f) * f;
    rgb[1] = (scan[size_t(w) + sx] + 0.5f) * f;
    rgb[2] = (scan[size_t(w) * 2 + sx] + 0.5f) * f;
}

// 分块解码 + 局部亮度统计：每块独占自己的 Meter 与行区间，块间无共享写入。
class HdrDecodeTask : public QRunnable
{
public:
    HdrDecodeTask(int y0, int y1, int w, int step, float invExp,
                  const uchar *p, int n, const std::vector<qint64> &rowStart,
                  uchar *rgbe, int chunk, std::vector<HdrPreview::Meter> *meters)
        : m_y0(y0), m_y1(y1), m_w(w), m_step(step), m_invExp(invExp),
          m_p(p), m_n(n), m_rowStart(rowStart), m_rgbe(rgbe),
          m_chunk(chunk), m_meters(meters)
    {
        setAutoDelete(false);
    }

    void run() override
    {
        std::vector<uchar> scratch(size_t(m_w) * 4);
        HdrPreview::Meter &meter = (*m_meters)[size_t(m_chunk)];
        for (int y = m_y0; y < m_y1; ++y) {
            uchar *dst = m_rgbe ? m_rgbe + size_t(y) * size_t(m_w) * 4 : scratch.data();
            qint64 next = 0;
            if (!decodeRadianceRow(m_p, m_n, m_w, m_rowStart[size_t(y)], dst, &next, &m_error)) {
                m_ok = false;
                return;
            }
            if (y % m_step != 0) {
                continue;
            }
            for (int x = 0; x < m_w; x += m_step) {
                float rgb[3];
                linearFromScan(dst, m_w, x, m_invExp, rgb);
                meter.add(rgb[0], rgb[1], rgb[2]);
            }
        }
    }

    bool ok() const { return m_ok; }
    const QString &error() const { return m_error; }

private:
    int m_y0 = 0;
    int m_y1 = 0;
    int m_w = 0;
    int m_step = 1;
    float m_invExp = 1.0f;
    const uchar *m_p = nullptr;
    int m_n = 0;
    const std::vector<qint64> &m_rowStart;
    uchar *m_rgbe = nullptr;
    int m_chunk = 0;
    std::vector<HdrPreview::Meter> *m_meters = nullptr;
    bool m_ok = true;
    QString m_error;
};

// 分块色调映射：曲线只读共享，各行写入 QImage 的独立扫描线。
class HdrMapTask : public QRunnable
{
public:
    HdrMapTask(int y0, int y1, int w, int h, bool flipX, bool flipY, float invExp,
               const uchar *p, int n, const std::vector<qint64> &rowStart,
               const uchar *rgbe, uchar *base, int bytesPerLine,
               const HdrPreview::Curve *curve)
        : m_y0(y0), m_y1(y1), m_w(w), m_h(h), m_flipX(flipX), m_flipY(flipY),
          m_invExp(invExp), m_p(p), m_n(n), m_rowStart(rowStart), m_rgbe(rgbe),
          m_base(base), m_bytesPerLine(bytesPerLine), m_curve(curve)
    {
        setAutoDelete(false);
    }

    void run() override
    {
        std::vector<uchar> scratch(size_t(m_w) * 4);
        for (int y = m_y0; y < m_y1; ++y) {
            const uchar *src = nullptr;
            if (m_rgbe) {
                src = m_rgbe + size_t(y) * size_t(m_w) * 4;
            } else {
                qint64 next = 0;
                if (!decodeRadianceRow(m_p, m_n, m_w, m_rowStart[size_t(y)],
                                       scratch.data(), &next, &m_error)) {
                    m_ok = false;
                    return;
                }
                src = scratch.data();
            }
            const int dstY = m_flipY ? (m_h - 1 - y) : y;
            uchar *dst = m_base + size_t(dstY) * size_t(m_bytesPerLine);
            for (int x = 0; x < m_w; ++x) {
                const int sx = m_flipX ? (m_w - 1 - x) : x;
                float rgb[3];
                linearFromScan(src, m_w, sx, m_invExp, rgb);
                dst[x * 3 + 0] = (*m_curve)(rgb[0]);
                dst[x * 3 + 1] = (*m_curve)(rgb[1]);
                dst[x * 3 + 2] = (*m_curve)(rgb[2]);
            }
        }
    }

    bool ok() const { return m_ok; }
    const QString &error() const { return m_error; }

private:
    int m_y0 = 0;
    int m_y1 = 0;
    int m_w = 0;
    int m_h = 0;
    bool m_flipX = false;
    bool m_flipY = false;
    float m_invExp = 1.0f;
    const uchar *m_p = nullptr;
    int m_n = 0;
    const std::vector<qint64> &m_rowStart;
    const uchar *m_rgbe = nullptr;
    uchar *m_base = nullptr;
    int m_bytesPerLine = 0;
    const HdrPreview::Curve *m_curve = nullptr;
    bool m_ok = true;
    QString m_error;
};

} // namespace

namespace HdrExrDecode {

bool isHdrSuffix(const QString &suffixLower)
{
    return suffixLower == QLatin1String("hdr") || suffixLower == QLatin1String("pic");
}

bool isExrSuffix(const QString &suffixLower)
{
    return suffixLower == QLatin1String("exr");
}

int decodeThreadCount()
{
    // 写死上限 8：DecodeService 另有自己的 QThreadPool，喂满核数会过度订阅。
    const int ideal = QThread::idealThreadCount();
    return std::max(1, std::min(ideal, 8));
}

// 从 EXR 头部（magic + version + 属性表）里取 dataWindow 的 box2i。
// 只扫开头一段字节，不读像素、不需要 OpenEXR 库，16K 大图也只花一次小读。
bool probeExrHeader(const QByteArray &head, int *w, int *h)
{
    const int n = head.size();
    const uchar *p = reinterpret_cast<const uchar *>(head.constData());
    if (n < 12 || p[0] != 0x76 || p[1] != 0x2f || p[2] != 0x31 || p[3] != 0x01) {
        return false;
    }
    auto le32 = [p](int off) -> quint32 {
        return quint32(p[off]) | (quint32(p[off + 1]) << 8)
               | (quint32(p[off + 2]) << 16) | (quint32(p[off + 3]) << 24);
    };
    int pos = 8;   // 4 字节 magic + 4 字节 version
    while (pos < n && p[pos] != 0) {
        const int nameStart = pos;
        while (pos < n && p[pos] != 0) {
            ++pos;
        }
        if (pos >= n) {
            return false;
        }
        const QByteArray name = head.mid(nameStart, pos - nameStart);
        ++pos;   // 跳过 name 结尾 0
        const int typeStart = pos;
        while (pos < n && p[pos] != 0) {
            ++pos;
        }
        if (pos >= n) {
            return false;
        }
        const QByteArray type = head.mid(typeStart, pos - typeStart);
        ++pos;   // 跳过 type 结尾 0
        if (pos + 4 > n) {
            return false;
        }
        const quint32 size = le32(pos);
        pos += 4;
        if (size > quint32(n - pos)) {
            return false;   // 头部被截断
        }
        if (name == "dataWindow" && type == "box2i" && size == 16) {
            const int xMin = int(le32(pos));
            const int yMin = int(le32(pos + 4));
            const int xMax = int(le32(pos + 8));
            const int yMax = int(le32(pos + 12));
            *w = xMax - xMin + 1;
            *h = yMax - yMin + 1;
            return *w > 0 && *h > 0;
        }
        pos += int(size);
    }
    return false;
}

bool probeHeader(const QString &path, int *widthOut, int *heightOut)
{
    if (!widthOut || !heightOut) {
        return false;
    }
    *widthOut = 0;
    *heightOut = 0;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray head = f.read(65536);
    f.close();
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (isExrSuffix(suffix)) {
        return probeExrHeader(head, widthOut, heightOut);
    }
    if (!isHdrSuffix(suffix)) {
        return false;
    }
    // Radiance HDR：头部是文本，空行后紧跟 "-Y <h> +X <w>" 分辨率行。
    const QList<QByteArray> lines = head.split('\n');
    bool afterBlank = false;
    for (const QByteArray &raw : lines) {
        const QByteArray line = raw.trimmed();
        if (!afterBlank) {
            if (line.isEmpty()) {
                afterBlank = true;
            }
            continue;
        }
        const QList<QByteArray> parts = line.simplified().split(' ');
        if (parts.size() != 4) {
            continue;
        }
        if ((parts[0] != "-Y" && parts[0] != "+Y")
            || (parts[2] != "+X" && parts[2] != "-X")) {
            continue;
        }
        bool okH = false, okW = false;
        const int h = parts[1].toInt(&okH);
        const int w = parts[3].toInt(&okW);
        if (okH && okW && w > 0 && h > 0) {
            *widthOut = w;
            *heightOut = h;
            return true;
        }
        return false;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Radiance HDR（.hdr / .pic，RGBE 编码）
//
// 行偏移表 + 分块并行：Radiance 每行 RLE 彼此独立，先用一次结构扫描记下每行
// 起点，后续「解码 + 亮度统计」与「色调映射」都按行区间丢进专用 QThreadPool。
// 亮度统计每块一个 Meter，按行序合并，白点与单线程路径逐样本一致。
// RGBE 缓冲策略不变（16K 为 537 MB，落在 640 MB 门限内）；超大图回退重解 RLE。
// ---------------------------------------------------------------------------
QImage decodeRadiance(const QByteArray &data, QString *errOut, LoadErrorCategory *catOut,
                      float exposureEv, int numThreads)
{
    if (data.size() < 16 || (!data.startsWith("#?RADIANCE") && !data.startsWith("#?RGBE"))) {
        setFail(QStringLiteral("hdr invalid magic"), LoadErrorCategory::Unsupported, errOut, catOut);
        return QImage();
    }
    int pos = 0;
    const int n = data.size();
    auto readLine = [&data, &pos, n]() -> QByteArray {
        const int start = pos;
        while (pos < n && data.at(pos) != '\n') {
            ++pos;
        }
        QByteArray line = data.mid(start, pos - start);
        if (pos < n && data.at(pos) == '\n') {
            ++pos;
        }
        if (line.endsWith('\r')) {
            line.chop(1);
        }
        return line;
    };

    float exposure = 1.0f;
    bool foundBlank = false;
    while (pos < n) {
        const QByteArray line = readLine();
        if (line.isEmpty()) {
            foundBlank = true;
            break;
        }
        if (line.startsWith("EXPOSURE=")) {
            bool ok = false;
            const float ex = line.mid(9).trimmed().toFloat(&ok);
            if (ok && ex > 0.0f && std::isfinite(ex)) {
                exposure *= ex;
            }
        }
    }
    if (!foundBlank || pos >= n) {
        setFail(QStringLiteral("hdr header truncated"), LoadErrorCategory::Corrupt, errOut, catOut);
        return QImage();
    }

    const QByteArray dimLine = readLine();
    const QList<QByteArray> parts = dimLine.simplified().split(' ');
    if (parts.size() != 4) {
        setFail(QStringLiteral("hdr invalid resolution line"), LoadErrorCategory::Corrupt,
                errOut, catOut);
        return QImage();
    }
    bool okH = false, okW = false;
    const int h = parts[1].toInt(&okH);
    const int w = parts[3].toInt(&okW);
    if (!okH || !okW || !validRasterSize(w, h)
        || (parts[0] != "-Y" && parts[0] != "+Y")
        || (parts[2] != "+X" && parts[2] != "-X")) {
        setFail(QStringLiteral("hdr unsupported orientation or size"), LoadErrorCategory::Corrupt,
                errOut, catOut);
        return QImage();
    }
    const bool flipY = (parts[0] == "+Y");
    const bool flipX = (parts[2] == "-X");

    QImage img(w, h, QImage::Format_RGB888);
    if (img.isNull()) {
        setFail(QStringLiteral("hdr alloc failed"), LoadErrorCategory::Corrupt, errOut, catOut);
        return QImage();
    }

    const uchar *p = reinterpret_cast<const uchar *>(data.constData());
    const float invExp = 1.0f / exposure;
    const int pixelStart = pos;

    // 顺序结构扫描：只走 RLE 码流、不写像素，得到每行起点；之后各行即可独立解码。
    std::vector<qint64> rowStart(size_t(h) + 1);
    rowStart[0] = pixelStart;
    QString scanErr;
    for (int y = 0; y < h; ++y) {
        if (!decodeRadianceRow(p, n, w, rowStart[size_t(y)], nullptr,
                               &rowStart[size_t(y) + 1], &scanErr)) {
            setFail(scanErr, LoadErrorCategory::Corrupt, errOut, catOut);
            return QImage();
        }
    }

    const quint64 rgbeBytes = quint64(w) * quint64(h) * 4u;
    const bool bufferRgbe = rgbeBytes <= (640ull << 20);   // 16K HDR 的 RGBE 是 537 MB
    std::vector<uchar> rgbe;
    if (bufferRgbe) {
        rgbe.resize(size_t(rgbeBytes));
    }

    const int threads = resolveThreads(numThreads);
    const int step = meterStep(w, h);
    const qint64 samplesPerRow = (qint64(w) + step - 1) / step;
    int chunks = std::max(1, std::min(threads, h));
    // 判据用「任意单块实际采样样本数的上界」，不能用平均值：
    //   块按 y0 = h*c/chunks 切，最大块原始行数 = ceil(h/chunks)（首/尾块可能比均值多一行）；
    //   连续 maxChunkRows 行里，采样行（y%step==0）最多 ceil(maxChunkRows/step) 行，
    //   故最大块样本数 <= ceil(ceil(h/chunks)/step) * ceil(w/step)。
    // Meter::addLuma 在 size >= kCapacity 时会「隔一丢一」稀疏化，只有单块样本数 R>kCapacity
    // 才真正触发；所以只要上界 <= kCapacity，任一单块都不会稀疏，分块合并后的样本序列与
    // 单线程逐样本一致（白点/像素逐点相同）。上界一旦超过容量就减块，重算直到满足或单块。
    while (chunks > 1) {
        const qint64 maxChunkRows = (qint64(h) + chunks - 1) / chunks;
        const qint64 maxChunkSampleRows = (maxChunkRows + step - 1) / step;
        if (maxChunkSampleRows * samplesPerRow <= qint64(HdrPreview::Meter::kCapacity)) {
            break;
        }
        --chunks;
    }
    std::vector<HdrPreview::Meter> meters(chunks);
    std::vector<std::unique_ptr<HdrDecodeTask>> decodeTasks;
    decodeTasks.reserve(size_t(chunks));
    for (int c = 0; c < chunks; ++c) {
        const int y0 = h * c / chunks;
        const int y1 = h * (c + 1) / chunks;
        decodeTasks.push_back(std::make_unique<HdrDecodeTask>(
            y0, y1, w, step, invExp, p, n, rowStart,
            bufferRgbe ? rgbe.data() : nullptr, c, &meters));
    }
    if (threads > 1) {
        QThreadPool pool;
        pool.setMaxThreadCount(threads);
        for (const auto &task : decodeTasks) {
            pool.start(task.get());
        }
        pool.waitForDone();
    } else {
        decodeTasks.front()->run();
    }
    for (const auto &task : decodeTasks) {
        if (!task->ok()) {
            setFail(task->error(), LoadErrorCategory::Corrupt, errOut, catOut);
            return QImage();
        }
    }

    // 按行序合并各块 Meter，等价于单线程按扫描序 add；白点与曲线逐像素一致。
    HdrPreview::Meter meter;
    for (const HdrPreview::Meter &part : meters) {
        meter.merge(part);
    }
    const HdrPreview::Curve curve(meter.whitePoint(), exposureEv);

    // 第二遍：色调映射按行分块并行；曲线只读共享，QImage 各行写入互不重叠。
    uchar *const imgBase = img.bits();
    const int bpl = img.bytesPerLine();
    std::vector<std::unique_ptr<HdrMapTask>> mapTasks;
    mapTasks.reserve(size_t(chunks));
    for (int c = 0; c < chunks; ++c) {
        const int y0 = h * c / chunks;
        const int y1 = h * (c + 1) / chunks;
        mapTasks.push_back(std::make_unique<HdrMapTask>(
            y0, y1, w, h, flipX, flipY, invExp, p, n, rowStart,
            bufferRgbe ? rgbe.data() : nullptr, imgBase, bpl, &curve));
    }
    if (threads > 1) {
        QThreadPool pool;
        pool.setMaxThreadCount(threads);
        for (const auto &task : mapTasks) {
            pool.start(task.get());
        }
        pool.waitForDone();
    } else {
        mapTasks.front()->run();
    }
    for (const auto &task : mapTasks) {
        if (!task->ok()) {
            setFail(task->error(), LoadErrorCategory::Corrupt, errOut, catOut);
            return QImage();
        }
    }
    return img;
}

// ---------------------------------------------------------------------------
// OpenEXR（.exr）
//
// 像素本来就整幅驻留（Imf::Rgba 数组），统计与映射都在这一份数据上完成，
// 不再额外开浮点副本。色彩元数据：有 chromaticities 且不等于 Rec.709/sRGB 时
// 先做 RGB→XYZ→sRGB 转换；缺失时按 OpenEXR 默认假设（Rec.709 基色）处理。
// ---------------------------------------------------------------------------
#ifdef HAS_OPENEXR
namespace {

class MemoryExrIStream : public Imf::IStream
{
public:
    explicit MemoryExrIStream(const QByteArray &data)
        : Imf::IStream("memory"), m_buf(data)
    {
    }
    bool read(char c[], int n) override
    {
        if (m_pos + uint64_t(n) > uint64_t(m_buf.size())) {
            throw std::runtime_error("exr: unexpected end of file");
        }
        std::memcpy(c, m_buf.constData() + m_pos, size_t(n));
        m_pos += uint64_t(n);
        return true;
    }
    uint64_t tellg() override { return m_pos; }
    void seekg(uint64_t pos) override { m_pos = pos; }
    void clear() override {}

private:
    const QByteArray &m_buf;
    uint64_t m_pos = 0;
};

bool chromaticitiesToSrgb(const Imf::Header &header, Imath::M44f *out)
{
    const auto *attr = header.findTypedAttribute<Imf::ChromaticitiesAttribute>("chromaticities");
    if (!attr) {
        return false;
    }
    const Imf::Chromaticities &src = attr->value();
    const Imf::Chromaticities dst;   // 默认即 Rec.709 / sRGB
    const bool same = src.red == dst.red && src.green == dst.green
                      && src.blue == dst.blue && src.white == dst.white;
    if (same) {
        return false;
    }
    // Imath 用行向量：p' = p · RGBtoXYZ(src) · XYZtoRGB(dst)
    const Imath::M44f m = Imf::RGBtoXYZ(src, 1.0f) * Imf::XYZtoRGB(dst, 1.0f);
    // 与单位阵足够接近就当没有（避免给绝大多数文件白算一遍矩阵）
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            const float want = (i == j) ? 1.0f : 0.0f;
            if (std::fabs(m[i][j] - want) > 1e-3f) {
                *out = m;
                return true;
            }
        }
    }
    return false;
}

// EXR 色调映射分块：readPixels 已由 OpenEXR 并行，但逐像素「色彩矩阵 + 曲线」
// 仍是 134M 次运算（16K 单线程约 5 s，成了新的主瓶颈），这里按行区间并行。
// 各像素彼此独立、曲线只读共享，写入 QImage 的独立扫描线，输出与单线程逐像素一致。
class ExrMapTask : public QRunnable
{
public:
    ExrMapTask(int y0, int y1, int w, const Imf::Rgba *pixels, bool convert,
               const Imath::M44f &matrix, const HdrPreview::Curve *curve,
               uchar *base, int bytesPerLine)
        : m_y0(y0), m_y1(y1), m_w(w), m_pixels(pixels), m_convert(convert),
          m_matrix(matrix), m_curve(curve), m_base(base), m_bytesPerLine(bytesPerLine)
    {
        setAutoDelete(false);
    }

    void run() override
    {
        for (int y = m_y0; y < m_y1; ++y) {
            uchar *dst = m_base + size_t(y) * size_t(m_bytesPerLine);
            const Imf::Rgba *row = m_pixels + size_t(y) * size_t(m_w);
            for (int x = 0; x < m_w; ++x) {
                const Imf::Rgba &px = row[x];
                float r = float(px.r);
                float g = float(px.g);
                float b = float(px.b);
                if (m_convert) {
                    const float nr = r * m_matrix[0][0] + g * m_matrix[1][0] + b * m_matrix[2][0];
                    const float ng = r * m_matrix[0][1] + g * m_matrix[1][1] + b * m_matrix[2][1];
                    const float nb = r * m_matrix[0][2] + g * m_matrix[1][2] + b * m_matrix[2][2];
                    r = nr;
                    g = ng;
                    b = nb;
                }
                dst[x * 4 + 0] = (*m_curve)(r);
                dst[x * 4 + 1] = (*m_curve)(g);
                dst[x * 4 + 2] = (*m_curve)(b);
                const float a = float(px.a);
                dst[x * 4 + 3] = std::isfinite(a)
                    ? uchar(std::clamp(int(std::lround(a * 255.0f)), 0, 255))
                    : 255;
            }
        }
    }

private:
    int m_y0 = 0;
    int m_y1 = 0;
    int m_w = 0;
    const Imf::Rgba *m_pixels = nullptr;
    bool m_convert = false;
    Imath::M44f m_matrix;
    const HdrPreview::Curve *m_curve = nullptr;
    uchar *m_base = nullptr;
    int m_bytesPerLine = 0;
};

// 进程级 OpenEXR 线程池只初始化一次。main.cpp 启动时也会设同一值；这里兜底覆盖
// 测试程序与全景组件等不经 main.cpp 的调用方，避免它们仍走默认单线程。
void ensureExrThreadPool()
{
    static std::once_flag once;
    std::call_once(once, []() {
        Imf::setGlobalThreadCount(decodeThreadCount());
    });
}

} // namespace
#endif

QImage decodeExr(const QByteArray &data, QString *errOut, LoadErrorCategory *catOut,
                 float exposureEv, int numThreads)
{
#ifdef HAS_OPENEXR
    try {
        ensureExrThreadPool();
        MemoryExrIStream stream(data);
        // 缩略图等并发路径传 numThreads=1，避免多个文件抢进程级全局池；
        // 前台正常解码用受控的 decodeThreadCount()，读流仍是串行化的安全路径。
        Imf::RgbaInputFile file(stream, resolveThreads(numThreads));
        if (!file.isComplete()) {
            setFail(QStringLiteral("exr incomplete file"), LoadErrorCategory::Corrupt, errOut, catOut);
            return QImage();
        }
        const Imath::Box2i dw = file.dataWindow();
        const int w = dw.max.x - dw.min.x + 1;
        const int h = dw.max.y - dw.min.y + 1;
        if (!validRasterSize(w, h)) {
            setFail(QStringLiteral("exr invalid dataWindow"), LoadErrorCategory::Corrupt,
                    errOut, catOut);
            return QImage();
        }
        Imf::Array2D<Imf::Rgba> pixels(h, w);
        file.setFrameBuffer(&pixels[0][0] - dw.min.x - dw.min.y * ptrdiff_t(w), 1, w);
        file.readPixels(dw.min.y, dw.max.y);

        Imath::M44f toSrgb;
        const bool convert = chromaticitiesToSrgb(file.header(), &toSrgb);

        // 先统计：只收 alpha>0 且亮度>0 的像素；矩阵先做，曝光按 sRGB 基色统计。
        const int step = meterStep(w, h);
        HdrPreview::Meter meter;
        for (int y = 0; y < h; y += step) {
            for (int x = 0; x < w; x += step) {
                const Imf::Rgba &px = pixels[y][x];
                float r = float(px.r);
                float g = float(px.g);
                float b = float(px.b);
                const float a = float(px.a);
                if (!std::isfinite(a) || a <= 0.0f) {
                    continue;
                }
                if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b)) {
                    continue;
                }
                if (convert) {
                    const float nr = r * toSrgb[0][0] + g * toSrgb[1][0] + b * toSrgb[2][0];
                    const float ng = r * toSrgb[0][1] + g * toSrgb[1][1] + b * toSrgb[2][1];
                    const float nb = r * toSrgb[0][2] + g * toSrgb[1][2] + b * toSrgb[2][2];
                    r = nr;
                    g = ng;
                    b = nb;
                }
                meter.add(r, g, b);
            }
        }
        const HdrPreview::Curve curve(meter.whitePoint(), exposureEv);

        QImage img(w, h, QImage::Format_RGBA8888);
        if (img.isNull()) return QImage();
        const int exrThreads = resolveThreads(numThreads);
        const int exrChunks = std::max(1, std::min(exrThreads, h));
        uchar *const imgBase = img.bits();
        const int bpl = img.bytesPerLine();
        const Imf::Rgba *const pxBase = &pixels[0][0];
        std::vector<std::unique_ptr<ExrMapTask>> mapTasks;
        mapTasks.reserve(size_t(exrChunks));
        for (int c = 0; c < exrChunks; ++c) {
            const int y0 = h * c / exrChunks;
            const int y1 = h * (c + 1) / exrChunks;
            mapTasks.push_back(std::make_unique<ExrMapTask>(
                y0, y1, w, pxBase, convert, toSrgb, &curve, imgBase, bpl));
        }
        if (exrThreads > 1) {
            QThreadPool pool;
            pool.setMaxThreadCount(exrThreads);
            for (const auto &task : mapTasks) {
                pool.start(task.get());
            }
            pool.waitForDone();
        } else {
            mapTasks.front()->run();
        }
        return img;
    } catch (const std::exception &ex) {
        setFail(QString::fromUtf8(ex.what()), LoadErrorCategory::Corrupt, errOut, catOut);
        return QImage();
    } catch (...) {
        setFail(QStringLiteral("exr unknown decode error"), LoadErrorCategory::Corrupt, errOut, catOut);
        return QImage();
    }
#else
    Q_UNUSED(data);
    setFail(QStringLiteral("exr unsupported build"), LoadErrorCategory::Unsupported, errOut, catOut);
    return QImage();
#endif
}

} // namespace HdrExrDecode
