#pragma once

#include <QByteArray>
#include <QList>
#include <QString>

// 压缩包后端的只读抽象（RAR4/RAR5 直读接入时抽出，2026-11-29）。
// ZipArchive（自研中央目录 + miniz）与 RarArchive（libarchive）都实现它；
// ArchiveStore 的注册表、虚拟路径、解码缓存只依赖本接口，不再绑定具体后端。
//
// 接口刻意保持窄：只提供「打开后列条目 + 按条目读原始字节」。
// 加密/损坏/分卷的拒绝语义放在各后端里，ArchiveStore 只消费分类枚举。
class IArchive
{
public:
    enum class Status {
        Ok = 0,
        NotFound,    // 文件不存在 / 打不开
        NotZip,      // 找不到 EOCD：不是 zip（ZIP 后端专用）
        Corrupt,     // 结构损坏（越界、解压失败、CRC 不符）
        Encrypted,   // 加密 / 加密文件名：明确拒绝，不尝试解密
        Unsupported, // 分卷 / 固实 / 单条目超限等无法处理的特性
        NotRar,      // 不是 RAR4/RAR5（RAR 后端专用）
    };

    // 条目的公共视图。zip 字段沿用原有口径，rar 由 libarchive 映射过来。
    struct Entry
    {
        QString name;             // 包内路径（UTF-8 解码后）
        quint64 size = 0;         // 未压缩字节数
        quint64 compressedSize = 0;
        quint64 localOffset = 0;  // ZIP 局部头偏移；RAR 恒为 0
        quint32 crc = 0;          // ZIP 的 CRC32；RAR 不暴露，恒为 0
        quint32 dosDateTime = 0;  // 修改时间（date<<16 | time），排序用
        quint16 method = 0;       // ZIP: 0=store, 8=deflate；RAR: 0
        quint16 flags = 0;        // 后端私有标志
        bool encrypted = false;
        bool isDir = false;
    };

    // 单图上限（与 ZIP 后端同一口径）：超过即在读取前拒绝。
    static constexpr qint64 kMaxEntryBytes = 256LL * 1024 * 1024;

    enum class ReadStatus {
        Ok = 0,
        NotOpen,
        Encrypted,
        TooLarge,
        UnsupportedMethod,
        Corrupt,
    };

    virtual ~IArchive() = default;

    virtual bool open(const QString &filePath, QString *error = nullptr) = 0;
    virtual void close() = 0;

    virtual bool isOpen() const = 0;
    virtual Status status() const = 0;
    virtual const QString &path() const = 0;
    virtual qint64 archiveBytes() const = 0;
    virtual const QList<Entry> &entries() const = 0;
    virtual int indexOf(const QString &entryName) const = 0;

    virtual QByteArray read(const Entry &entry, QString *error = nullptr,
                            ReadStatus *status = nullptr) const = 0;
};
