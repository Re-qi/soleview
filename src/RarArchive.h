#pragma once

#include "IArchive.h"

#include <QHash>
#include <QMutex>
#include <QString>

struct archive;   // libarchive 类型只在 .cpp 内出现，公共头不依赖其头文件

// RAR4 / RAR5 只读解析（候选 #41，2026-11-29）。
//
// libarchive 的 RAR 读取器有几个必须显式防住的坑（实测见候选验证报告）：
//  - 固实 / 加密文件名会返回 ARCHIVE_FATAL，但首条可能先吐出损坏字节；
//  - 加密内容未必报错，可能「成功」返回等长但错误的字节；
//  - 分卷首卷静默截断，只给部分数据；
//  - archive_format_name() 在 open() 后还是 null，必须等首个 next_header()。
// 因此 open() 会先用独立句柄把整包头 + 数据做一次完整校验，全部通过才发布
// entries()；read() 再用独立句柄逐条重读并复核字节数，任何失败都整包失效，
// 绝不把部分/损坏字节交回调用方。
//
// HAS_LIBARCHIVE 未定义时（构建环境没装 libarchive）本类退化为明确的
// Unsupported 拒绝，不打开任何条目、不给出脏字节。
class RarArchive final : public IArchive
{
public:
    RarArchive() = default;
    ~RarArchive() override;

    RarArchive(const RarArchive &) = delete;
    RarArchive &operator=(const RarArchive &) = delete;

    bool open(const QString &filePath, QString *error = nullptr) override;
    void close() override;

    bool isOpen() const override { return m_open && !m_broken; }
    Status status() const override { return m_status; }
    const QString &path() const override { return m_path; }
    qint64 archiveBytes() const override { return m_fileSize; }
    const QList<Entry> &entries() const override { return m_entries; }
    int indexOf(const QString &entryName) const override;

    QByteArray read(const Entry &entry, QString *error = nullptr,
                    ReadStatus *status = nullptr) const override;

private:
    // open() 的完整校验：头标志 + 逐条读数据；成功后写入 m_entries/m_byName。
    bool validate(const QString &filePath, QString *error);

    QList<Entry> m_entries;
    QHash<QString, int> m_byName;
    QString m_path;
    qint64 m_fileSize = 0;
    bool m_open = false;
    mutable bool m_broken = false;   // read 出错后整包失效，防止后续拿到半张图
    mutable Status m_status = Status::Ok;   // read 出错整包失效时要同步更新
    mutable QMutex m_ioMutex;
};
