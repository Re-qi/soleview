#pragma once

#include <QDateTime>
#include <QString>

#include "ExifParser.h"

// #53：信息浮层要的文件元数据（大小 / 修改时间 / DPI / EXIF）。
//
// 一次读齐四个字段，供两条路径共用同一口径：
//   * 本地盘：MetadataPanel 在 GUI 线程直接 read()，行为与原来逐字一致；
//   * UNC：MetadataPanel 把 read() 投到 InteractiveFast 后台，结果按路径丢弃过期，
//     避免在 GUI 线程做 2 次 stat + 3 次文件读（掉线时会卡 SMB 超时）。
// read() 只读文件、不碰任何全局状态，可安全在工作线程调用。
struct FileMeta
{
    bool valid = false;    // false = 尚无结果（UNC 首次构建的占位）
    qint64 bytes = -1;     // -1 = 未知
    QDateTime modified;    // 无效 = 未知
    ExifParser::Dpi dpi;
    ExifParser::Result exif;
};

namespace FileMetaProbe {

FileMeta read(const QString &path);

}   // namespace FileMetaProbe
