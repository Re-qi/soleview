#include "LivePhotoMetadata.h"

#include "ZipArchive.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QList>

#include <limits>

namespace {

// 名义偏移不命中 ftyp 时的纠偏窗口（单侧）。
constexpr qint64 kFtypSearchRadius = 64LL * 1024;
// .livp 里视频条目小于这个尺寸才在探测阶段整条解压做 ftyp 校验；更大的条目
// 等到导出时再校验（避免每次切图都解压一段几十 MB 的视频）。
constexpr qint64 kLivpProbeValidateBytes = 8LL * 1024 * 1024;
// 拷贝分块：嵌入式切片与侧车都按块搬运，不整文件读进内存。
constexpr qint64 kCopyChunk = 1024 * 1024;

const char *kXmpSig = "http://ns.adobe.com/xap/1.0/";
const int kXmpSigLen = 29;   // 含结尾 0x00

// Samsung 动图照片的嵌入段标记：其后紧接 MP4。
const char *kSamsungMarker = "MotionPhoto_Data";

qint64 be32At(const QByteArray &b, int off)
{
    if (off < 0 || off + 4 > b.size())
        return -1;
    return (qint64(quint8(b.at(off))) << 24) | (qint64(quint8(b.at(off + 1))) << 16)
           | (qint64(quint8(b.at(off + 2))) << 8) | qint64(quint8(b.at(off + 3)));
}

bool isValidFtypBytes(const QByteArray &bytes, qint64 pos)
{
    if (pos < 0 || pos + 8 > bytes.size())
        return false;
    const int at = int(pos);
    const qint64 size = be32At(bytes, at);
    // box size 8..256：合法 ftyp 至少 8 字节，正常实现不超过 256（品牌表再长也不会
    // 到这个量级）。这个窗口足够宽，能容纳 isom/mp41/qt/… 各种品牌组合。
    if (size < 8 || size > 256)
        return false;
    return bytes.mid(at + 4, 4) == QByteArrayLiteral("ftyp");
}

// 顺序扫 JPEG 段，取第一份标准 XMP 包（与 PanoMetadata 同一口径，只按段长 seek，
// 不整文件读）。非 JPEG（没有 FFD8 头）直接返回空。
QByteArray readJpegXmp(QFile &f)
{
    if (f.size() < 4)
        return {};
    f.seek(0);
    const QByteArray head = f.read(2);
    if (head.size() != 2 || head.at(0) != '\xFF' || head.at(1) != '\xD8')
        return {};

    qint64 pos = 2;
    const qint64 size = f.size();
    while (pos + 4 < size) {
        f.seek(pos);
        const QByteArray mk = f.read(2);
        if (mk.size() != 2 || static_cast<quint8>(mk.at(0)) != 0xFF)
            return {};
        const quint8 marker = static_cast<quint8>(mk.at(1));
        if (marker == 0xFF) {   // 填充字节
            pos += 1;
            continue;
        }
        if (marker == 0xD8 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) {
            pos += 2;
            continue;
        }
        if (marker == 0xDA || marker == 0xD9)   // 图像数据 / 文件尾：XMP 只会更早
            return {};
        const QByteArray lenBytes = f.read(2);
        if (lenBytes.size() != 2)
            return {};
        const int segLen = (static_cast<int>(static_cast<quint8>(lenBytes.at(0))) << 8)
                           | static_cast<int>(static_cast<quint8>(lenBytes.at(1)));
        if (segLen < 2)
            return {};
        if (marker == 0xE1 && segLen >= 2 + kXmpSigLen + 4) {
            const QByteArray payload = f.read(segLen - 2);
            if (payload.size() == segLen - 2
                && payload.startsWith(QByteArray(kXmpSig, kXmpSigLen))) {
                return payload.mid(kXmpSigLen);
            }
        }
        pos += 2 + segLen;
    }
    return {};
}

// XMP 属性取值：允许任意命名空间前缀（GPano:/GCamera:/Item:/Container: 或干脆裸名），
// 只认「本地名 + = + 引号」这一种写法，避免把值里出现的同名字符串当成属性。
QString xmpAttr(const QByteArray &xml, const char *localName)
{
    const QByteArray needle = QByteArray(localName) + '=';
    int from = 0;
    while (from < xml.size()) {
        const int at = xml.indexOf(needle, from);
        if (at < 0)
            return {};
        if (at > 0) {
            const char before = xml.at(at - 1);
            if (before != ':' && before != ' ' && before != '\t' && before != '\n'
                && before != '<' && before != '"' && before != '\'') {
                from = at + 1;
                continue;
            }
        }
        int vstart = at + needle.size();
        while (vstart < xml.size() && (xml.at(vstart) == ' ' || xml.at(vstart) == '\t'))
            ++vstart;
        if (vstart >= xml.size())
            return {};
        const char quote = xml.at(vstart);
        if (quote != '"' && quote != '\'') {
            from = at + 1;
            continue;
        }
        const int vend = xml.indexOf(quote, vstart + 1);
        if (vend <= vstart)
            return {};
        return QString::fromUtf8(xml.mid(vstart + 1, vend - vstart - 1)).trimmed();
    }
    return {};
}

// 在 [start,end) 这段元素文本里取属性（用于 Container:Item 元素内的 Item:Length）。
QString attrInBlock(const QByteArray &xml, int start, int end, const char *localName)
{
    if (start < 0 || end <= start || end > xml.size())
        return {};
    const QByteArray block = xml.mid(start, end - start);
    return xmpAttr(block, localName);
}

// Google 新版：Container:Directory 中 Semantic="MotionPhoto" 的那个 Item 的 Length。
// 返回 -1 表示 XMP 里没有这一项；返回 0 表示有标记但长度不可用。
qint64 motionPhotoLengthFromXmp(const QByteArray &xml)
{
    int from = 0;
    while (from < xml.size()) {
        const int sem = xml.indexOf("Semantic=", from);
        if (sem < 0)
            return -1;
        const int elemStart = xml.lastIndexOf('<', sem);
        const int elemEnd = xml.indexOf('>', sem);
        const QString value = attrInBlock(xml, elemStart, elemEnd + 1, "Semantic");
        if (value.compare(QLatin1String("MotionPhoto"), Qt::CaseInsensitive) == 0) {
            const QString len = attrInBlock(xml, elemStart, elemEnd + 1, "Length");
            bool ok = false;
            const qint64 n = len.toLongLong(&ok);
            return (ok && n > 0) ? n : 0;
        }
        from = sem + 1;
    }
    return -1;
}

bool flagEnabled(const QString &value)
{
    const QString v = value.trimmed().toLower();
    return v == QLatin1String("1") || v == QLatin1String("true")
           || v == QLatin1String("yes");
}

// 在 [lo,hi] 内查找合法 ftyp box，返回其绝对起点；找不到返回 -1。
// 先试名义偏移，命中即返回；不命中再把窗口读进内存逐字节扫 "ftyp"。
qint64 locateFtyp(QFile &f, qint64 nominal, qint64 fileSize)
{
    const auto readFtypAt = [&f, fileSize](qint64 pos) -> bool {
        if (pos < 0 || pos + 8 > fileSize)
            return false;
        if (!f.seek(pos))
            return false;
        const QByteArray head = f.read(8);
        return isValidFtypBytes(head, 0);
    };

    if (readFtypAt(nominal))
        return nominal;

    const qint64 lo = qMax<qint64>(0, nominal - kFtypSearchRadius);
    const qint64 hi = qMin<qint64>(fileSize, nominal + kFtypSearchRadius + 4);
    if (hi <= lo)
        return -1;

    if (!f.seek(lo))
        return -1;
    const QByteArray window = f.read(hi - lo);
    if (window.isEmpty())
        return -1;

    qint64 best = -1;
    qint64 bestDist = std::numeric_limits<qint64>::max();
    int from = 0;
    while (true) {
        const int at = window.indexOf(QByteArrayLiteral("ftyp"), from);
        if (at < 0)
            break;
        const qint64 abs = lo + at;
        const qint64 boxStart = abs - 4;
        if (boxStart >= 0 && isValidFtypBytes(window, at - 4)) {
            const qint64 dist = qAbs(boxStart - nominal);
            if (dist < bestDist) {
                bestDist = dist;
                best = boxStart;
            }
        }
        from = at + 1;
    }
    return best;
}

// 同目录同 stem 的视频侧车。exts 顺序即优先级；大小写不敏感（Windows 常见
// IMG_0001.MOV 全大写）。返回第一个「存在且 ftyp 合法」的候选。
QString findSidecar(const QString &stillPath, const QStringList &exts, qint64 *sizeOut)
{
    const QFileInfo fi(stillPath);
    const QString stem = fi.completeBaseName();
    if (stem.isEmpty())
        return {};
    QDir dir(fi.absolutePath());
    const QFileInfoList infos = dir.entryInfoList({stem + QStringLiteral(".*")}, QDir::Files);
    for (const QString &ext : exts) {
        for (const QFileInfo &cand : infos) {
            if (cand.suffix().compare(ext, Qt::CaseInsensitive) != 0)
                continue;
            if (cand.absoluteFilePath() == fi.absoluteFilePath())
                continue;
            if (cand.size() <= 0 || cand.size() > LivePhoto::kMaxVideoBytes)
                continue;
            QFile v(cand.absoluteFilePath());
            if (!v.open(QIODevice::ReadOnly))
                continue;
            const QByteArray head = v.read(8);
            v.close();
            if (!isValidFtypBytes(head, 0))
                continue;
            if (sizeOut)
                *sizeOut = cand.size();
            return cand.absoluteFilePath();
        }
    }
    return {};
}

bool copyFileSlice(QFile &src, qint64 offset, qint64 length, const QString &destPath,
                   QString *error)
{
    if (offset < 0 || length <= 0 || length > LivePhoto::kMaxVideoBytes) {
        if (error)
            *error = QLatin1String("实况视频长度异常，已取消导出");
        return false;
    }
    if (!src.seek(offset)) {
        if (error)
            *error = QLatin1String("无法定位视频数据（源文件可能已变动）");
        return false;
    }
    QFile out(destPath);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error)
            *error = QLatin1String("无法写入导出文件：%1").arg(destPath);
        return false;
    }
    qint64 left = length;
    QByteArray chunk;
    while (left > 0) {
        const qint64 want = qMin(left, kCopyChunk);
        chunk = src.read(want);
        if (chunk.size() != want) {
            out.close();
            out.remove();
            if (error)
                *error = QLatin1String("读取视频数据时提前结束（源文件可能被截断或占用）");
            return false;
        }
        if (out.write(chunk) != chunk.size()) {
            out.close();
            out.remove();
            if (error)
                *error = QLatin1String("写入导出文件失败（磁盘空间或权限不足）");
            return false;
        }
        left -= want;
    }
    out.flush();
    out.close();
    return true;
}

bool writeBytes(const QByteArray &bytes, const QString &destPath, QString *error)
{
    QFile out(destPath);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error)
            *error = QLatin1String("无法写入导出文件：%1").arg(destPath);
        return false;
    }
    if (out.write(bytes) != bytes.size()) {
        out.close();
        out.remove();
        if (error)
            *error = QLatin1String("写入导出文件失败（磁盘空间或权限不足）");
        return false;
    }
    out.flush();
    out.close();
    return true;
}

QString stillExtPriority(const QString &ext)
{
    // 小写扩展名；不在静图集合里返回空。
    const QString s = ext.toLower();
    if (s == QLatin1String("heic") || s == QLatin1String("heif") || s == QLatin1String("hif"))
        return QStringLiteral("0");
    if (s == QLatin1String("jpg") || s == QLatin1String("jpeg"))
        return QStringLiteral("1");
    if (s == QLatin1String("png"))
        return QStringLiteral("2");
    return {};
}

bool isVideoExt(const QString &ext)
{
    const QString s = ext.toLower();
    return s == QLatin1String("mov") || s == QLatin1String("mp4");
}

// .livp：ZIP 容器。主静图与视频按扩展名挑选；视频条目不大时顺手做 ftyp 校验。
LivePhoto::Info probeLivp(const QString &path)
{
    LivePhoto::Info out;
    out.path = path;
    out.kind = LivePhoto::Kind::AppleLivePhoto;
    out.source = LivePhoto::Source::ZipEntry;

    ZipArchive zip;
    QString zipError;
    if (!zip.open(path, &zipError)) {
        out.detail = QStringLiteral("livp 不是可读的 ZIP：%1").arg(zipError);
        return out;
    }

    int stillIndex = -1;
    QString stillPri;
    int videoIndex = -1;
    for (int i = 0; i < zip.entries().size(); ++i) {
        const ZipArchive::Entry &e = zip.entries().at(i);
        if (e.isDir)
            continue;
        const QString suffix = e.name.section(QLatin1Char('.'), -1).toLower();
        const QString pri = stillExtPriority(suffix);
        if (!pri.isEmpty()) {
            // 先按扩展名优先级（HEIC > JPEG > PNG），同级取更大的一张。
            if (stillIndex < 0 || pri < stillPri
                || (pri == stillPri && e.size >= zip.entries().at(stillIndex).size)) {
                stillIndex = i;
                stillPri = pri;
            }
            continue;
        }
        if (isVideoExt(suffix)) {
            if (videoIndex < 0 || e.size >= zip.entries().at(videoIndex).size)
                videoIndex = i;
        }
    }

    if (stillIndex < 0) {
        out.detail = QStringLiteral("livp 内没有可识别的静图条目");
        return out;
    }
    out.stillEntry = zip.entries().at(stillIndex).name;
    out.stillExt = out.stillEntry.section(QLatin1Char('.'), -1).toLower();
    if (videoIndex < 0) {
        out.detail = QStringLiteral("livp 内没有 .mov/.mp4 视频条目");
        return out;
    }

    const ZipArchive::Entry &video = zip.entries().at(videoIndex);
    out.videoEntry = video.name;
    out.videoSize = qint64(video.size);
    if (video.size == 0 || qint64(video.size) > LivePhoto::kMaxVideoBytes) {
        out.detail = QStringLiteral("livp 视频条目大小异常（%1 字节）").arg(video.size);
        return out;
    }
    if (qint64(video.size) <= kLivpProbeValidateBytes) {
        QString readError;
        const QByteArray bytes = zip.read(video, &readError);
        if (bytes.isEmpty()) {
            out.detail = QStringLiteral("livp 视频条目解压失败：%1").arg(readError);
            return out;
        }
        if (!isValidFtypBytes(bytes, 0)) {
            out.detail = QStringLiteral("livp 视频条目开头不是合法 ftyp box");
            return out;
        }
        out.detail = QStringLiteral("livp 容器：静图 %1 + 视频 %2（ftyp 已校验）")
                         .arg(out.stillEntry, out.videoEntry);
    } else {
        out.detail = QStringLiteral("livp 容器：静图 %1 + 视频 %2（大条目，导出时校验 ftyp）")
                         .arg(out.stillEntry, out.videoEntry);
    }
    out.flavor = QStringLiteral("livp");
    out.live = true;
    return out;
}

} // namespace

namespace LivePhoto {

bool isValidFtyp(const QByteArray &bytes, qint64 pos)
{
    return isValidFtypBytes(bytes, pos);
}

QString kindName(Kind kind)
{
    switch (kind) {
    case Kind::AndroidMotionPhoto:
        return QStringLiteral("android-motion-photo");
    case Kind::AppleLivePhoto:
        return QStringLiteral("apple-live-photo");
    case Kind::None:
    default:
        return QStringLiteral("none");
    }
}

QString sourceName(Source source)
{
    switch (source) {
    case Source::ZipEntry:
        return QStringLiteral("zip-entry");
    case Source::Sidecar:
        return QStringLiteral("sidecar");
    case Source::EmbeddedSlice:
    default:
        return QStringLiteral("embedded-slice");
    }
}

Info probeFile(const QString &path)
{
    Info out;
    out.path = path;
    const QFileInfo fi(path);
    if (!fi.isFile()) {
        out.detail = QStringLiteral("不是本地可读文件");
        return out;
    }
    const QString suffix = fi.suffix().toLower();
    if (suffix == QLatin1String("livp"))
        return probeLivp(path);

    const bool jpegLike = suffix == QLatin1String("jpg") || suffix == QLatin1String("jpeg")
                          || suffix == QLatin1String("jfif") || suffix == QLatin1String("jpe");
    const bool heicLike = suffix == QLatin1String("heic") || suffix == QLatin1String("heif")
                          || suffix == QLatin1String("hif") || suffix == QLatin1String("png");

    const qint64 fileSize = fi.size();
    if (fileSize <= 0) {
        out.detail = QStringLiteral("文件为空");
        return out;
    }

    if (jpegLike) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            out.detail = QStringLiteral("无法打开文件");
            return out;
        }
        const QByteArray xmp = readJpegXmp(f);
        if (!xmp.isEmpty()) {
            // ① Google 旧版：MicroVideo 标记 + MicroVideoOffset（自文件尾回溯）。
            const bool legacyFlag = flagEnabled(xmpAttr(xmp, "MicroVideo"));
            const QString offsetText = xmpAttr(xmp, "MicroVideoOffset");
            bool offsetOk = false;
            const qint64 backOffset = offsetText.toLongLong(&offsetOk);
            if ((legacyFlag || offsetOk) && offsetOk && backOffset > 0
                && backOffset <= fileSize - 8) {
                const qint64 nominal = fileSize - backOffset;
                const qint64 located = locateFtyp(f, nominal, fileSize);
                if (located >= 0) {
                    out.kind = Kind::AndroidMotionPhoto;
                    out.source = Source::EmbeddedSlice;
                    out.videoOffset = located;
                    out.videoSize = fileSize - located;
                    out.flavor = QStringLiteral("google-legacy");
                    out.detail = QStringLiteral("XMP MicroVideoOffset=%1（自文件尾），"
                                                "ftyp 起点 %2")
                                     .arg(backOffset)
                                     .arg(located);
                    out.live = true;
                    f.close();
                    return out;
                }
                // 名义偏移找不到 ftyp：继续看新版 Directory，最后才判负。
            }

            // ② Google 新版：Container:Directory 的 MotionPhoto 条目 Item:Length。
            const qint64 dirLength = motionPhotoLengthFromXmp(xmp);
            if (dirLength > 0 && dirLength <= fileSize - 8) {
                const qint64 nominal = fileSize - dirLength;
                const qint64 located = locateFtyp(f, nominal, fileSize);
                if (located >= 0) {
                    out.kind = Kind::AndroidMotionPhoto;
                    out.source = Source::EmbeddedSlice;
                    out.videoOffset = located;
                    out.videoSize = fileSize - located;
                    out.flavor = QStringLiteral("google-directory");
                    out.detail = QStringLiteral("XMP Container:Directory MotionPhoto "
                                                "Length=%1（自文件尾），ftyp 起点 %2")
                                     .arg(dirLength)
                                     .arg(located);
                    out.live = true;
                    f.close();
                    return out;
                }
            }
        }
        f.close();
    }

    // ③ Samsung：尾部 MotionPhoto_Data 标记，其后即嵌入式 MP4。
    // 标记可能离文件尾很远（后面跟着整段 MP4），按块从头部扫，记住最后一次命中。
    {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            out.detail = QStringLiteral("无法打开文件");
            return out;
        }
        const QByteArray marker(kSamsungMarker);
        qint64 lastAt = -1;
        qint64 pos = 0;
        QByteArray carry;
        while (pos < fileSize) {
            const QByteArray chunk = f.read(qMin<qint64>(kCopyChunk, fileSize - pos));
            if (chunk.isEmpty())
                break;
            QByteArray window = carry + chunk;
            int from = 0;
            while (true) {
                const int at = window.indexOf(marker, from);
                if (at < 0)
                    break;
                lastAt = pos - carry.size() + at;
                from = at + 1;
            }
            // 保留末尾 marker.size()-1 字节，避免标记跨块漏掉。
            carry = window.right(marker.size() - 1);
            pos += chunk.size();
        }
        if (lastAt >= 0) {
            const qint64 nominal = lastAt + marker.size();
            const qint64 located = locateFtyp(f, nominal, fileSize);
            if (located >= 0) {
                out.kind = Kind::AndroidMotionPhoto;
                out.source = Source::EmbeddedSlice;
                out.videoOffset = located;
                out.videoSize = fileSize - located;
                out.flavor = QStringLiteral("samsung");
                out.detail = QStringLiteral("Samsung MotionPhoto_Data @%1，ftyp 起点 %2")
                                 .arg(lastAt)
                                 .arg(located);
                out.live = true;
                f.close();
                return out;
            }
            out.detail = QStringLiteral("找到 MotionPhoto_Data 标记，但其后没有合法 ftyp box");
        }
        f.close();
    }

    if (!jpegLike && !heicLike) {
        out.detail = QStringLiteral("不支持的后缀：%1").arg(suffix);
        return out;
    }

    // ④⑥ 侧车：同目录同 stem。Apple 只认 .mov/.mp4，Android 只认 .mp4/.mov，
    // 两者都接受——形态由扩展名决定，视频本身都是同一类 ISO BMFF。
    qint64 sidecarSize = 0;
    const QString sidecar = findSidecar(path,
                                        {QStringLiteral("mov"), QStringLiteral("mp4")},
                                        &sidecarSize);
    if (!sidecar.isEmpty()) {
        out.kind = (sidecar.endsWith(QLatin1String(".mov"), Qt::CaseInsensitive))
                       ? Kind::AppleLivePhoto
                       : Kind::AndroidMotionPhoto;
        out.source = Source::Sidecar;
        out.videoPath = sidecar;
        out.videoSize = sidecarSize;
        out.flavor = (out.kind == Kind::AppleLivePhoto) ? QStringLiteral("apple-sidecar")
                                                        : QStringLiteral("android-sidecar");
        out.detail = QStringLiteral("同 stem 侧车视频：%1").arg(QFileInfo(sidecar).fileName());
        out.live = true;
        return out;
    }

    out.detail = QStringLiteral("未找到实况视频（无 XMP 标记 / 无 Samsung 标记 / 无侧车）");
    return out;
}

bool extractVideoToFile(const Info &info, const QString &destPath, QString *error)
{
    if (!info.live) {
        if (error)
            *error = QLatin1String("当前文件不是实况图，无法导出视频");
        return false;
    }
    if (destPath.isEmpty()) {
        if (error)
            *error = QLatin1String("未指定导出路径");
        return false;
    }

    switch (info.source) {
    case Source::EmbeddedSlice: {
        QFile src(info.path);
        if (!src.open(QIODevice::ReadOnly)) {
            if (error)
                *error = QLatin1String("无法读取源图片：%1").arg(info.path);
            return false;
        }
        const qint64 size = src.size();
        if (info.videoOffset < 0 || info.videoOffset + 8 > size) {
            if (error)
                *error = QLatin1String("视频偏移超出文件范围（源文件可能已被修改）");
            return false;
        }
        if (!src.seek(info.videoOffset)) {
            if (error)
                *error = QLatin1String("无法定位视频数据");
            return false;
        }
        const QByteArray head = src.read(8);
        if (!isValidFtypBytes(head, 0)) {
            if (error)
                *error = QLatin1String("视频偏移处不是合法 ftyp box，已拒绝导出");
            return false;
        }
        // 导出前按文件真实长度再截一次：探测之后文件若被截断，绝不写出半截视频。
        const qint64 length = qMin(info.videoSize, size - info.videoOffset);
        if (length <= 0 || length > kMaxVideoBytes) {
            if (error)
                *error = QLatin1String("视频长度异常，已拒绝导出");
            return false;
        }
        return copyFileSlice(src, info.videoOffset, length, destPath, error);
    }
    case Source::ZipEntry: {
        ZipArchive zip;
        QString zipError;
        if (!zip.open(info.path, &zipError)) {
            if (error)
                *error = QLatin1String("无法打开 livp：%1").arg(zipError);
            return false;
        }
        const int index = zip.indexOf(info.videoEntry);
        if (index < 0) {
            if (error)
                *error = QLatin1String("livp 内找不到视频条目：%1").arg(info.videoEntry);
            return false;
        }
        QString readError;
        const QByteArray bytes = zip.read(zip.entries().at(index), &readError);
        if (bytes.isEmpty()) {
            if (error)
                *error = QLatin1String("livp 视频条目解压失败：%1").arg(readError);
            return false;
        }
        if (bytes.size() > kMaxVideoBytes) {
            if (error)
                *error = QLatin1String("视频超出导出上限（256 MB），已拒绝");
            return false;
        }
        if (!isValidFtypBytes(bytes, 0)) {
            if (error)
                *error = QLatin1String("livp 视频条目开头不是合法 ftyp box，已拒绝导出");
            return false;
        }
        return writeBytes(bytes, destPath, error);
    }
    case Source::Sidecar: {
        QFile src(info.videoPath);
        if (!src.open(QIODevice::ReadOnly)) {
            if (error)
                *error = QLatin1String("无法读取侧车视频：%1").arg(info.videoPath);
            return false;
        }
        const qint64 size = src.size();
        if (size <= 0 || size > kMaxVideoBytes) {
            if (error)
                *error = QLatin1String("侧车视频大小异常，已拒绝导出");
            return false;
        }
        const QByteArray head = src.read(8);
        if (!isValidFtypBytes(head, 0)) {
            if (error)
                *error = QLatin1String("侧车视频开头不是合法 ftyp box，已拒绝导出");
            return false;
        }
        return copyFileSlice(src, 0, size, destPath, error);
    }
    default:
        break;
    }
    if (error)
        *error = QLatin1String("未知的视频来源");
    return false;
}

bool extractLivpStillImage(const QString &livpPath, QByteArray *outBytes,
                           QString *outExt, QString *error)
{
    if (outBytes)
        outBytes->clear();
    if (outExt)
        outExt->clear();
    if (!QFileInfo(livpPath).isFile()) {
        if (error)
            *error = QLatin1String("livp 文件不存在或不可读");
        return false;
    }
    ZipArchive zip;
    QString zipError;
    if (!zip.open(livpPath, &zipError)) {
        if (error)
            *error = QLatin1String("livp 不是可读的 ZIP：%1").arg(zipError);
        return false;
    }

    int best = -1;
    QString bestPri;
    for (int i = 0; i < zip.entries().size(); ++i) {
        const ZipArchive::Entry &e = zip.entries().at(i);
        if (e.isDir)
            continue;
        const QString suffix = e.name.section(QLatin1Char('.'), -1).toLower();
        const QString pri = stillExtPriority(suffix);
        if (pri.isEmpty())
            continue;
        if (best < 0 || pri < bestPri
            || (pri == bestPri && e.size >= zip.entries().at(best).size)) {
            best = i;
            bestPri = pri;
        }
    }
    if (best < 0) {
        if (error)
            *error = QLatin1String("livp 内没有可识别的静图条目");
        return false;
    }

    QString readError;
    const QByteArray bytes = zip.read(zip.entries().at(best), &readError);
    if (bytes.isEmpty()) {
        if (error)
            *error = QLatin1String("livp 静图条目解压失败：%1").arg(readError);
        return false;
    }
    if (outBytes)
        *outBytes = bytes;
    if (outExt)
        *outExt = zip.entries().at(best).name.section(QLatin1Char('.'), -1).toLower();
    return true;
}

} // namespace LivePhoto
