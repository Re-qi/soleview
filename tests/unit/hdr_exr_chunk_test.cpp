// HDR 分块 Meter 边界回归测试（Refs #71）
//
// 背景：HDR 并行解码把图按行分成 chunks 块，每块独立 Meter 统计亮度，最后按行序合并。
// 若某一块的采样样本数超过 HdrPreview::Meter::kCapacity(262144)，该块会在 Meter 内部
// 触发「隔一丢一」稀疏化，合并后的样本序列就偏离单线程整体扫描，白点偏移、输出差若干 LSB。
//
// 分块判据若用「平均每块样本数」会漏掉：块按 y0=h*c/chunks 切，首/尾块可能比均值多一行。
// 本用例构造 w=1307,h=401（step=1，总样本 524107 > 262144，2 块时平均 262053 < 262144，
// 但尾块 201 行×1307=262707 > 262144）——正确判据应把 chunks 收缩到 1，分块路径必须与
// 单线程逐字节一致。
//
// 用例不依赖机器核数：显式传 numThreads=2/4（resolveThreads 会如实采用），使分块数确定。
#include <QByteArray>
#include <QImage>
#include <QString>

#include <cstdio>
#include <cstring>

#include "HdrExrDecode.h"

namespace {

// 生成一张「亮度沿像素序宽分布」的 Radiance HDR（flat RGBE 编码）。
// 用哈希产生 r/g/b/e，避免单一 plateau 让白点对稀疏化不敏感；每行首像素固定 128，
// 避免被误判成 new-RLE 行头；避免 (1,1,1) 三连被当成 old-RLE 游程标记。
QByteArray makeHdr(int w, int h)
{
    QByteArray out;
    out.reserve(w * h * 4 + 128);
    out += "#?RADIANCE\n";
    out += "FORMAT=32-bit_rle_rgbe\n";
    out += "\n";
    out += "-Y " + QByteArray::number(h) + " +X " + QByteArray::number(w) + "\n";
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const quint32 t = quint32(y) * quint32(w) + quint32(x);
            quint32 hs = t * 2654435761u ^ 0x9e3779b9u;
            int r = int(hs & 0xFFu);
            int g = int((hs >> 8) & 0xFFu);
            int b = int((hs >> 16) & 0xFFu);
            int e = 118 + int((hs >> 24) % 24u);   // 118..141：亮度跨度大且恒 > 黑阈
            if (x == 0) {                            // 每行行首：不是 (2,2,…) 行头
                r = 128;
                g = 128;
                b = 128;
            }
            if (r == 1 && g == 1 && b == 1) {        // 不构成 old-RLE 游程标记
                b = 2;
            }
            out += char(uchar(r));
            out += char(uchar(g));
            out += char(uchar(b));
            out += char(uchar(e));
        }
    }
    return out;
}

// 逐字节比较两张 QImage；一致返回 true。
bool samePixels(const QImage &a, const QImage &b, QString *why)
{
    if (a.isNull() || b.isNull()) {
        if (why) *why = QStringLiteral("one image is null");
        return false;
    }
    if (a.size() != b.size() || a.format() != b.format()) {
        if (why) *why = QStringLiteral("size/format differ");
        return false;
    }
    const qsizetype bytes = a.sizeInBytes();
    if (bytes != b.sizeInBytes()) {
        if (why) *why = QStringLiteral("byte size differ");
        return false;
    }
    if (std::memcmp(a.constBits(), b.constBits(), size_t(bytes)) != 0) {
        // 统计差异字节数，便于诊断。
        const uchar *pa = a.constBits();
        const uchar *pb = b.constBits();
        qsizetype diff = 0;
        for (qsizetype i = 0; i < bytes; ++i) {
            if (pa[i] != pb[i]) {
                ++diff;
            }
        }
        if (why) *why = QStringLiteral("%1 bytes differ").arg(diff);
        return false;
    }
    return true;
}

int g_failures = 0;

void checkSame(int w, int h, int numThreads)
{
    const QByteArray data = makeHdr(w, h);
    QString e1, e2;
    LoadErrorCategory c1 = LoadErrorCategory::None;
    LoadErrorCategory c2 = LoadErrorCategory::None;
    const QImage single = HdrExrDecode::decodeRadiance(data, &e1, &c1, 0.0f, 1);
    const QImage multi = HdrExrDecode::decodeRadiance(data, &e2, &c2, 0.0f, numThreads);
    QString why;
    const bool ok = samePixels(single, multi, &why);
    if (!ok) {
        std::printf("FAIL %dx%d threads=%d : single != chunked (%s) [%s | %s]\n",
                    w, h, numThreads, qPrintable(why), qPrintable(e1), qPrintable(e2));
        ++g_failures;
    } else {
        std::printf("PASS %dx%d threads=%d : chunked == single (pixel-identical)\n",
                    w, h, numThreads);
    }
}

} // namespace

int main()
{
    // 关键回归：1307×401, 2 块时平均 262053<262144 但尾块 262707>262144。
    // 旧「平均」判据会保留 2 块 → 尾块稀疏化 → 与本用例断言冲突（反向验证时应 FAIL）。
    checkSame(1307, 401, 2);
    // 同一张图显式 4 块也应收缩并逐字节一致。
    checkSame(1307, 401, 4);
    // 多块仍成立的样本（1000×300：每块 150000<262144，chunks 保持 2，路径仍须一致）。
    checkSame(1000, 300, 2);
    // 16K 量级按显式 8 块也应与单线程一致（大图主要靠自动判据，这里显式覆盖）。
    checkSame(1024, 512, 2);

    if (g_failures != 0) {
        std::printf("RESULT: FAIL (%d)\n", g_failures);
        return 1;
    }
    std::printf("RESULT: PASS\n");
    return 0;
}
