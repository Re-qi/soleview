#include "RarArchive.h"

#include "ArchiveKinds.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QMutexLocker>

#include <cstring>
#include <memory>

#ifdef HAS_LIBARCHIVE
#include <archive.h>
#include <archive_entry.h>
#endif

namespace {

QString message(const char *text)
{
    return QCoreApplication::translate("RarArchive", text);
}

#ifdef HAS_LIBARCHIVE

// 分卷后缀前置拒绝：.part1.rar / .part001.cbr / .r00 / .r01 等。
// 只按名字判定，不打开文件；首卷即使能列条目也只有截断数据。
bool looksLikeVolumeName(const QString &path)
{
    const QString name = QFileInfo(path).fileName().toLower();
    const int dot = name.lastIndexOf(QLatin1Char('.'));
    if (dot <= 0) {
        return false;
    }
    const QString stem = name.left(dot);
    const int part = stem.lastIndexOf(QLatin1String(".part"));
    if (part >= 0) {
        int i = part + 5;
        if (i < stem.size()) {
            bool allDigits = true;
            for (; i < stem.size(); ++i) {
                if (!stem.at(i).isDigit()) {
                    allDigits = false;
                    break;
                }
            }
            if (allDigits) {
                return true;
            }
        }
    }
    // 老式多卷：archive.r00.rar / archive.r01.cbr（外层扩展名已由 stem 剥掉）。
    if (stem.size() >= 3 && stem.at(stem.size() - 3) == QLatin1Char('.')
        && stem.at(stem.size() - 2).isDigit() && stem.at(stem.size() - 1).isDigit()) {
        return true;
    }
    return false;
}

// RAR4 主头标志（偏移 7 起：crc2 + type1 + flags2 + size2）。
// 0x0100/0x0001 分卷、0x0008 固实、0x0080 加密文件名——libarchive 对这些
// 特性的报错时机不稳定，前置读 7 字节能给出确定的拒绝理由。
int rar4MainFlags(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return 0;
    }
    char sig[7];
    char head[7];
    if (f.read(sig, 7) != 7 || std::memcmp(sig, "Rar!\x1a\x07\x00", 7) != 0) {
        return 0;   // RAR5 签名不同，交给 libarchive 自己判
    }
    if (f.read(head, 7) != 7 || uchar(head[2]) != 0x73) {
        return 0;
    }
    const auto u8 = [](char c) { return quint8(uchar(c)); };
    return int(u8(head[3]) | (u8(head[4]) << 8));
}

IArchive::Status classifyError(const char *text, IArchive::Status fallback)
{
    if (!text || !*text) {
        return fallback;
    }
    const QString s = QString::fromUtf8(text).toLower();
    if (s.contains(QLatin1String("encrypt")) || s.contains(QLatin1String("password"))) {
        return IArchive::Status::Encrypted;
    }
    if (s.contains(QLatin1String("solid"))) {
        return IArchive::Status::Unsupported;
    }
    if (s.contains(QLatin1String("truncat")) || s.contains(QLatin1String("crc"))
        || s.contains(QLatin1String("huffman")) || s.contains(QLatin1String("invalid"))
        || s.contains(QLatin1String("fail"))) {
        return IArchive::Status::Corrupt;
    }
    return fallback;
}

QString libarchiveError(struct archive *a, const char *fallback)
{
    const char *text = archive_error_string(a);
    return (text && *text) ? QString::fromUtf8(text) : message(fallback);
}

struct ArchiveDeleter
{
    void operator()(struct archive *a) const
    {
        if (a) {
            archive_read_free(a);
        }
    }
};
using ArchiveHandle = std::unique_ptr<struct archive, ArchiveDeleter>;

ArchiveHandle newArchiveHandle()
{
    ArchiveHandle h(archive_read_new());
    if (h) {
        // 只支持 RAR/RAR5：别让一个伪装成 .rar 的 zip/7z 偷偷走进来。
        archive_read_support_filter_all(h.get());
        archive_read_support_format_rar(h.get());
        archive_read_support_format_rar5(h.get());
    }
    return h;
}

// RAR 用 Unix 时间戳；DirectoryLoader 的「按修改时间」排序按 DOS 数字口径比较。
quint32 dosStampFromMtime(time_t stamp)
{
    if (stamp <= 0) {
        return 0;
    }
    const QDateTime dt = QDateTime::fromSecsSinceEpoch(qint64(stamp));
    if (!dt.isValid() || dt.date().year() < 1980 || dt.date().year() > 2107) {
        return 0;
    }
    const quint32 date = quint32((dt.date().year() - 1980) << 9)
                         | quint32(dt.date().month() << 5) | quint32(dt.date().day());
    const quint32 time = quint32(dt.time().hour() << 11)
                         | quint32(dt.time().minute() << 5) | quint32(dt.time().second() / 2);
    return (date << 16) | time;
}

#endif // HAS_LIBARCHIVE

} // namespace

RarArchive::~RarArchive() = default;

void RarArchive::close()
{
    m_entries.clear();
    m_byName.clear();
    m_path.clear();
    m_fileSize = 0;
    m_open = false;
    m_broken = false;
    m_status = Status::Ok;
}

int RarArchive::indexOf(const QString &entryName) const
{
    return m_byName.value(entryName, -1);
}

#ifdef HAS_LIBARCHIVE

bool RarArchive::validate(const QString &filePath, QString *error)
{
    const QString name = QFileInfo(filePath).fileName();
    if (looksLikeVolumeName(name)) {
        m_status = Status::Unsupported;
        if (error) {
            *error = message(QT_TRANSLATE_NOOP("RarArchive", "暂不支持分卷压缩包"));
        }
        return false;
    }
    const int mainFlags = rar4MainFlags(filePath);
    if (mainFlags & (0x0100 | 0x0001)) {
        m_status = Status::Unsupported;
        if (error) {
            *error = message(QT_TRANSLATE_NOOP("RarArchive", "暂不支持分卷压缩包"));
        }
        return false;
    }
    if (mainFlags & 0x0008) {
        m_status = Status::Unsupported;
        if (error) {
            *error = message(QT_TRANSLATE_NOOP("RarArchive", "暂不支持固实 RAR 压缩包"));
        }
        return false;
    }
    if (mainFlags & 0x0080) {
        m_status = Status::Encrypted;
        if (error) {
            *error = message(QT_TRANSLATE_NOOP("RarArchive", "暂不支持加密压缩包"));
        }
        return false;
    }

    ArchiveHandle a = newArchiveHandle();
    if (!a) {
        m_status = Status::Unsupported;
        if (error) {
            *error = message(QT_TRANSLATE_NOOP("RarArchive", "当前版本不支持 RAR 压缩包"));
        }
        return false;
    }
    int rc = archive_read_open_filename(a.get(), QFile::encodeName(filePath).constData(),
                                        64 * 1024);
    if (rc != ARCHIVE_OK) {
        m_status = classifyError(archive_error_string(a.get()), Status::Corrupt);
        if (error) {
            *error = libarchiveError(a.get(), "RAR 压缩包无法打开");
        }
        return false;
    }

    QList<Entry> entries;
    QHash<QString, int> byName;
    bool sawHeader = false;
    char buf[64 * 1024];
    for (;;) {
        struct archive_entry *entry = nullptr;
        rc = archive_read_next_header(a.get(), &entry);
        if (rc == ARCHIVE_EOF) {
            break;
        }
        if (rc != ARCHIVE_OK) {
            m_status = classifyError(archive_error_string(a.get()), Status::Corrupt);
            if (error) {
                *error = libarchiveError(a.get(), "RAR 压缩包已损坏");
            }
            return false;
        }
        if (!sawHeader) {
            sawHeader = true;
            // archive_format_name() 在 open 之后还是 null，必须等首个 header。
            const char *fmt = archive_format_name(a.get());
            if (!fmt || (std::strcmp(fmt, "RAR") != 0 && std::strcmp(fmt, "RAR5") != 0)) {
                m_status = Status::NotRar;
                if (error) {
                    *error = message(QT_TRANSLATE_NOOP("RarArchive", "不是有效的 RAR 压缩包"));
                }
                return false;
            }
        }
        if (archive_entry_is_encrypted(entry)) {
            m_status = Status::Encrypted;
            if (error) {
                *error = message(QT_TRANSLATE_NOOP("RarArchive", "暂不支持加密压缩包"));
            }
            return false;
        }
        const char *rawName = archive_entry_pathname(entry);
        if (!rawName || !*rawName) {
            m_status = Status::Corrupt;
            if (error) {
                *error = message(QT_TRANSLATE_NOOP("RarArchive", "RAR 压缩包条目名缺失"));
            }
            return false;
        }

        Entry e;
        e.name = QString::fromUtf8(rawName);
        const qint64 declared = archive_entry_size(entry);
        e.size = declared > 0 ? quint64(declared) : 0;
        if (e.size > quint64(kMaxEntryBytes)) {
            m_status = Status::Unsupported;
            if (error) {
                *error = message(QT_TRANSLATE_NOOP("RarArchive", "包内文件超过 256 MB，已拒绝解码"));
            }
            return false;
        }
        e.isDir = archive_entry_filetype(entry) == AE_IFDIR || e.name.endsWith(QLatin1Char('/'));
        e.dosDateTime = dosStampFromMtime(archive_entry_mtime(entry));

        // 关键：libarchive 对加密内容/损坏数据可能「成功」吐出等长错误字节，
        // 所以 open 阶段逐条读完并丢弃，任何 <0 或长度不符都整包拒绝。
        la_ssize_t got = 0;
        quint64 total = 0;
        while ((got = archive_read_data(a.get(), buf, sizeof(buf))) > 0) {
            total += quint64(got);
        }
        if (got < 0 || total != e.size) {
            m_status = classifyError(archive_error_string(a.get()), Status::Corrupt);
            if (error) {
                *error = libarchiveError(a.get(), "RAR 压缩包数据损坏");
            }
            return false;
        }
        if (archive_read_has_encrypted_entries(a.get()) > 0) {
            m_status = Status::Encrypted;
            if (error) {
                *error = message(QT_TRANSLATE_NOOP("RarArchive", "暂不支持加密压缩包"));
            }
            return false;
        }
        e.compressedSize = total;
        if (!byName.contains(e.name)) {
            byName.insert(e.name, entries.size());
        }
        entries.append(e);
    }
    if (!sawHeader) {
        m_status = Status::NotRar;
        if (error) {
            *error = message(QT_TRANSLATE_NOOP("RarArchive", "不是有效的 RAR 压缩包"));
        }
        return false;
    }
    if (archive_read_has_encrypted_entries(a.get()) > 0) {
        m_status = Status::Encrypted;
        if (error) {
            *error = message(QT_TRANSLATE_NOOP("RarArchive", "暂不支持加密压缩包"));
        }
        return false;
    }
    m_entries = entries;
    m_byName = byName;
    return true;
}

bool RarArchive::open(const QString &filePath, QString *error)
{
    close();
    if (filePath.isEmpty()) {
        m_status = Status::NotFound;
        if (error) {
            *error = message(QT_TRANSLATE_NOOP("RarArchive", "文件不存在或无法读取"));
        }
        return false;
    }
    const QString norm = QFileInfo(filePath).absoluteFilePath();
    const QFileInfo info(norm);
    if (!info.exists() || !info.isFile()) {
        m_status = Status::NotFound;
        if (error) {
            *error = message(QT_TRANSLATE_NOOP("RarArchive", "文件不存在或无法读取"));
        }
        return false;
    }
    if (!validate(norm, error)) {
        return false;
    }
    m_path = norm;
    m_fileSize = info.size();
    m_status = Status::Ok;
    m_open = true;
    return true;
}

QByteArray RarArchive::read(const Entry &entry, QString *error, ReadStatus *status) const
{
    auto fail = [error, status, this](Status st, const QString &text, bool wholeArchive) {
        if (wholeArchive) {
            m_broken = true;
            m_status = st;   // 与 isOpen()/status() 保持一致，不再出现 broken+Ok
        }
        if (error) {
            *error = text;
        }
        if (status) {
            switch (st) {
            case Status::Encrypted:
                *status = ReadStatus::Encrypted;
                break;
            case Status::Unsupported:
                *status = ReadStatus::UnsupportedMethod;
                break;
            case Status::NotFound:
                *status = ReadStatus::NotOpen;
                break;
            default:
                *status = ReadStatus::Corrupt;
                break;
            }
        }
        return QByteArray();
    };

    if (status) {
        *status = ReadStatus::Ok;
    }
    if (!m_open) {
        return fail(Status::NotFound,
                    message(QT_TRANSLATE_NOOP("RarArchive", "压缩包已关闭或未打开")), false);
    }
    if (entry.size > quint64(kMaxEntryBytes)) {
        return fail(Status::Unsupported,
                    message(QT_TRANSLATE_NOOP("RarArchive", "包内文件超过 256 MB，已拒绝解码")),
                    false);
    }

    QMutexLocker lock(&m_ioMutex);
    if (m_broken) {
        return fail(Status::Corrupt,
                    message(QT_TRANSLATE_NOOP("RarArchive", "压缩包已损坏，无法读取")), false);
    }
    ArchiveHandle a = newArchiveHandle();
    if (!a || archive_read_open_filename(a.get(), QFile::encodeName(m_path).constData(),
                                         64 * 1024) != ARCHIVE_OK) {
        return fail(Status::Corrupt,
                    a ? libarchiveError(a.get(), "RAR 压缩包无法打开")
                      : message(QT_TRANSLATE_NOOP("RarArchive", "RAR 压缩包无法打开")),
                    true);
    }

    char buf[64 * 1024];
    for (;;) {
        struct archive_entry *header = nullptr;
        const int rc = archive_read_next_header(a.get(), &header);
        if (rc == ARCHIVE_EOF) {
            return fail(Status::NotFound,
                        message(QT_TRANSLATE_NOOP("RarArchive", "包内找不到该文件")), false);
        }
        if (rc != ARCHIVE_OK) {
            return fail(classifyError(archive_error_string(a.get()), Status::Corrupt),
                        libarchiveError(a.get(), "RAR 压缩包已损坏"), true);
        }
        const char *rawName = archive_entry_pathname(header);
        if (!rawName || entry.name != QString::fromUtf8(rawName)) {
            continue;   // next_header 会自动跳过该条目的数据
        }
        if (archive_entry_is_encrypted(header)) {
            return fail(Status::Encrypted,
                        message(QT_TRANSLATE_NOOP("RarArchive", "暂不支持加密压缩包")), true);
        }
        const qint64 declared = archive_entry_size(header);
        if (declared > kMaxEntryBytes) {
            return fail(Status::Unsupported,
                        message(QT_TRANSLATE_NOOP("RarArchive", "包内文件超过 256 MB，已拒绝解码")),
                        false);
        }
        QByteArray out;
        if (declared > 0) {
            out.reserve(int(qMin<qint64>(declared, kMaxEntryBytes)));
        }
        la_ssize_t got = 0;
        while ((got = archive_read_data(a.get(), buf, sizeof(buf))) > 0) {
            out.append(buf, int(got));
        }
        // 任何 <0 都是整包失效；少读/多读同样不把字节交出去。
        if (got < 0 || quint64(out.size()) != entry.size) {
            return fail(classifyError(archive_error_string(a.get()), Status::Corrupt),
                        libarchiveError(a.get(), "RAR 压缩包数据损坏"), true);
        }
        if (archive_read_has_encrypted_entries(a.get()) > 0) {
            return fail(Status::Encrypted,
                        message(QT_TRANSLATE_NOOP("RarArchive", "暂不支持加密压缩包")), true);
        }
        return out;
    }
}

#else // !HAS_LIBARCHIVE

bool RarArchive::validate(const QString &, QString *error)
{
    m_status = Status::Unsupported;
    if (error) {
        *error = message(QT_TRANSLATE_NOOP("RarArchive", "当前版本不支持 RAR 压缩包"));
    }
    return false;
}

bool RarArchive::open(const QString &, QString *error)
{
    close();
    return validate(QString(), error);
}

QByteArray RarArchive::read(const Entry &, QString *error, ReadStatus *status) const
{
    if (error) {
        *error = message(QT_TRANSLATE_NOOP("RarArchive", "当前版本不支持 RAR 压缩包"));
    }
    if (status) {
        *status = ReadStatus::UnsupportedMethod;
    }
    return {};
}

#endif // HAS_LIBARCHIVE
