#pragma once

#include <QByteArray>
#include <QFile>
#include <QHash>
#include <QList>
#include <QMutex>
#include <QString>

#include "IArchive.h"

// ZIP / CBZ 只读解析（派单《ZIP 与 CBZ 压缩包直读》2026-11-18 第一阶段）。
//
// 依赖选型见回执：不引入 QuaZip / minizip-ng，走「自研中央目录解析 + 复用 in-tree miniz」。
// third_party/psd_sdk 已经随 PSD 带了一份 miniz（public domain），但编译开关是
// MINIZ_NO_ARCHIVE_APIS——archive API 不参与编译，只留 tinfl / crc32 两个原语。
// 本类正好只需要这两个原语：EOCD / 中央目录 / 局部头由本类自己解析，
// 解压调 tinfl_decompress_mem_to_mem()，校验调 mz_crc32()。
// 结果：零新增依赖、零新增 DLL、不增加 exe 体积（符号已在 Psd 静态库里）。
//
// 范围边界（与派单 §二.4 对齐）：
//  - 不落盘解压：条目字节只在内存里出现，读完即弃；
//  - 不解密：加密条目直接拒绝并给出「暂不支持加密压缩包」；
//  - 不支持分卷（multi-disk）、不支持 PKZIP 以外的压缩方式（只认 store / deflate）；
//  - 只列条目不递归：子目录的层级留给第二阶段（条目的 name 里带 '/' 时按原样保留）。
// 类型/枚举都在 IArchive 里：现有 ZipArchive::Status / ::Entry / ::ReadStatus
// 通过别名保持源码兼容，调用方无需跟着改。
class ZipArchive final : public IArchive
{
public:
    using Status = IArchive::Status;
    using Entry = IArchive::Entry;
    using ReadStatus = IArchive::ReadStatus;

    // 单图上限（派单 §三：单图 >256MB 拒绝），也是解压输出的内存上限。
    static constexpr qint64 kMaxEntryBytes = IArchive::kMaxEntryBytes;

    ZipArchive() = default;
    ~ZipArchive() override;
    ZipArchive(const ZipArchive &) = delete;
    ZipArchive &operator=(const ZipArchive &) = delete;

    // 打开并解析中央目录。失败时返回 false，error 里是可展示的文案（已本地化），
    // status() 给出机器可判的分类。
    bool open(const QString &filePath, QString *error = nullptr) override;
    void close() override;

    bool isOpen() const override { return m_open; }
    Status status() const override { return m_status; }
    const QString &path() const override { return m_path; }
    qint64 archiveBytes() const override { return m_fileSize; }
    const QList<Entry> &entries() const override { return m_entries; }
    // 条目名 → 下标（-1 = 不在包内）
    int indexOf(const QString &entryName) const override;

    // 解压单个条目到内存。拒绝加密 / 超过 kMaxEntryBytes / 不支持的压缩方式；
    // 解完做 CRC 校验（不符按损坏处理）。失败返回空 QByteArray 并填 error/status。
    // 上层（ArchiveStore）按 ReadStatus 映射 LoadErrorCategory，不比文案。
    QByteArray read(const Entry &entry, QString *error = nullptr,
                    ReadStatus *status = nullptr) const override;

private:
    // 线程安全：解码在 ImageCache 的线程池里跑，同一个包可能被两个线程同时要数据。
    bool readAt(quint64 offset, quint64 length, QByteArray *out) const;
    bool parseCentralDirectory(QString *errorText);
    quint64 dataOffsetOf(const Entry &entry, bool *ok, QString *error) const;

    mutable QFile m_file;
    mutable QMutex m_ioMutex;   // QFile 的 seek/read 不是线程安全的
    QList<Entry> m_entries;
    QHash<QString, int> m_byName;
    QString m_path;
    qint64 m_fileSize = 0;
    bool m_open = false;
    Status m_status = Status::Ok;
};
