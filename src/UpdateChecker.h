#pragma once

#include <QObject>
#include <QRect>
#include <QSize>
#include <QString>

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;
class QWidget;

// 检查更新：查询 GitHub Releases 的 latest，并与当前版本逐段比较。
//
// 设计约束（HANDOFF 第 10 期）：
//  - 网络走 QNetworkAccessManager，默认使用系统代理；请求 8s 超时。
//  - 自动检查在启动后延迟 5s 才发（由 main.cpp 挂接），且 ≥24h 才真发一次
//    （时间戳记在 config 的 etc/last_update_check）；手动检查不受频控。
//  - 失败时自动检查完全静默，手动检查由 UpdateNotifier 提示「检查失败，请检查网络」。
//  - 版本比较是逐段数字比较，不按字符串比（0.10.0 > 0.9.9）。
class UpdateChecker : public QObject
{
    Q_OBJECT
public:
    enum class Mode { Manual, Automatic };

    static UpdateChecker &instance();

    // 发起一次检查。返回 false 表示没有发请求（已有请求在飞 / 自动检查未到 24h）。
    bool check(Mode mode);

    // 版本比较：a < b → -1，a == b → 0，a > b → 1。
    // 规则：剥掉前缀 v/V 与 +build 元数据；核心段按数字逐段比，缺段按 0；
    // 同号时预发布（0.4.0-dev）低于正式版（0.4.0）。
    static int compareVersions(const QString &a, const QString &b);
    static bool isNewer(const QString &candidate, const QString &current);

signals:
    // 一次检查结束（任何结果都发），用于恢复「检查更新」按钮。
    void finished(bool manual);
    // version 已带 v 前缀（如 v0.4.1），url 为 Release 页面。
    void updateAvailable(const QString &version, const QString &url, bool manual);
    void upToDate(bool manual);
    void checkFailed(bool manual);

private:
    explicit UpdateChecker(QObject *parent = nullptr);

    void onReplyFinished();
    void onTimeout();

    QNetworkAccessManager *m_nam = nullptr;
    QNetworkReply *m_reply = nullptr;
    QTimer *m_timeout = nullptr;
    bool m_manual = false;
    bool m_timedOut = false;
};

// 把 UpdateChecker 的结果变成顶部提示条。
// 手动/自动共用：有新版都提示（带「前往下载」），失败/已最新只在手动检查时提示。
class UpdateNotifier : public QObject
{
    Q_OBJECT
public:
    explicit UpdateNotifier(QWidget *fallbackAnchor, QObject *parent = nullptr);

private:
    QWidget *targetAnchor() const;

    QWidget *m_fallback = nullptr;
};

// 顶部更新提示条的几何唯一真源（2026-12-06：不再铺满顶部热区、固定避让顶栏）。
// 提示条只是锚点窗口里的一个子控件，所以窗口尺寸变化时必须按这里重排；
// 单独拆出来也方便离屏单测核对「不与顶栏 0..38 重叠」。
namespace UpdateToastGeometry {
// 胶囊高（px）。比桌面 Toast 的 30px 略矮 2px，让主窗口提示条落在 48..75，
// 正好停在顶部居中 Toast 槽（y=76 起）之上，两个浮层同时出现也不叠字。
constexpr int kPlateHeight = 28;

// 锚点窗口是否带顶栏时胶囊的上沿（锚点客户区坐标）：
// 主窗口 48（38px 顶栏 + 10px 间距之下，顶栏展开/滑入/收起都不会压到它）；
// 设置对话框等无顶栏弹窗 12。
int topFor(bool anchorHasTopBar);

// 胶囊自身矩形：宽度按内容算（不超过锚点宽 - 24），水平居中，竖向按 topFor。
QRect rectFor(const QSize &anchorSize, int plateWidth, bool anchorHasTopBar);
} // namespace UpdateToastGeometry
