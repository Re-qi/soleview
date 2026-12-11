#pragma once

// 可选组件的「随包本地源」查找（#12 / 全景组件）。
//
// 安装器无论是否勾选组件，都会把组件 zip + .sha256 放进
// <安装目录>\components\；设置页点「安装」时若没有配置下载源，
// 就回退到这份随包分发的本地包，离线也能装。
//
// 命名：components\<prefix>-<version>.zip，例如
//   components\soleview-pano-0.9.0.1.zip
// 精确版本优先；找不到时取同前缀里名字最大的一份（清理升级残留）。

#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QStringList>

namespace ExtPackage {

inline QString findLocalZip(const QString &appDir, const QString &prefix, const QString &version)
{
    const QDir dir(QDir(appDir).filePath(QStringLiteral("components")));
    if (!dir.exists())
        return {};

    const QString exact =
        dir.filePath(QStringLiteral("%1-%2.zip").arg(prefix, version));
    if (QFileInfo::exists(exact))
        return exact;

    const QStringList names =
        dir.entryList({QStringLiteral("%1-*.zip").arg(prefix)}, QDir::Files, QDir::Name | QDir::Reversed);
    return names.isEmpty() ? QString() : dir.filePath(names.first());
}

} // namespace ExtPackage