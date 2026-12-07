#pragma once

#include "LivePhotoMetadata.h"

#include <QObject>
#include <QString>

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

// 可选组件「实况照片查看器」的安装状态与安装动作（B1 / Issue #12）。
// ---------------------------------------------------------------------------
// 组件 = 与 soleview.exe 同目录的 soleview-live.exe + live-version.txt。
// 状态只认文件事实（不看注册表），因此安装向导勾选安装与设置页下载安装共用
// 同一份状态：两条路径写的是同样的两个文件，不会出现「装了但设置页说没装」。
//
// 下载源：环境变量 SOLEVIEW_LIVE_SOURCE（回退 QUIKVIEW_LIVE_SOURCE）优先，
// 其次 config/ext/live_source。支持 http(s) 与本地文件（file:// 或盘符路径）。
// 包格式：zip，内含 soleview-live.exe 与 live-version.txt；另需同址
// <url>.sha256 做完整性校验，校验不通过一律不落盘，保留原有可用状态。
namespace LivePhotoExt {

enum class State {
    NotInstalled = 0,
    Installing,
    Installed,
    Failed,
};

struct Status {
    State state = State::NotInstalled;
    QString version;      // 已安装组件的版本（来自 live-version.txt）
    QString path;         // soleview-live.exe 的绝对路径
    QString error;        // 失败原因（可展示）
    int percent = 0;      // 安装进度 0-100
    bool compatible = true;   // 版本是否与主程序可用（major.minor 一致）
};

class Manager : public QObject
{
    Q_OBJECT
public:
    static Manager &instance();

    Status status() const;
    QString sourceUrl() const;
    bool sourceConfigured() const;
    // 下载 → 校验 → 落盘。已在安装中则忽略重复调用。
    void startInstall();
    void cancelInstall();
    bool uninstall(QString *error);

    // 启动组件进程：分参数传递（--image），中文与带空格路径不靠引号拼接。
    // 组件自己用 LivePhoto::probeFile 复核来源，因此这里不传偏移/长度；
    // 文件在探测后被改动也不会让组件切到错误的字节段。
    bool launch(const QString &imagePath, QString *error);

    static QString exePath();
    static QString versionFilePath();
    static bool versionCompatible(const QString &componentVersion);

signals:
    void changed();
    void progressChanged(int percent);

private:
    explicit Manager(QObject *parent = nullptr);
    void setFailure(const QString &message);
    void finishInstallFromFile(const QString &zipPath, const QString &shaPath);
    void verifyAndExtract(const QByteArray &zipBytes, const QString &expectedSha);
    QString downloadTempPath() const;

    QNetworkAccessManager *m_net = nullptr;
    QNetworkReply *m_reply = nullptr;
    QNetworkReply *m_shaReply = nullptr;
    QTimer *m_timeout = nullptr;
    State m_state = State::NotInstalled;
    QString m_error;
    int m_percent = 0;
};

} // namespace LivePhotoExt
