#include "UpdateChecker.h"

#include "Config.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDesktopServices>
#include <QEvent>
#include <QFontMetrics>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QList>
#include <QMouseEvent>
#include <QNetworkAccessManager>
#include <QNetworkProxyFactory>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QPointer>
#include <QTimer>
#include <QUrl>
#include <QWidget>

// ===========================================================================
// 顶部更新提示条几何（唯一真源，头文件里给单测/探针共用）
// ===========================================================================
namespace UpdateToastGeometry {

int topFor(bool anchorHasTopBar)
{
    // 主窗口顶栏占 0..38（applyChromeLayout 里 y=1、高 38）；提示条落在 48，
    // 顶栏展开、滑入滑出、自动收起都不会压到它，也不会挡住顶栏按钮。
    // 无顶栏的弹窗（设置对话框等）回到 12 的常规顶部内边距。
    return anchorHasTopBar ? 48 : 12;
}

QRect rectFor(const QSize &anchorSize, int plateWidth, bool anchorHasTopBar)
{
    const int maxW = qMax(1, anchorSize.width() - 24);
    const int w = qBound(1, plateWidth, maxW);
    const int x = qMax(0, (anchorSize.width() - w) / 2);
    return QRect(x, topFor(anchorHasTopBar), w, kPlateHeight);
}

} // namespace UpdateToastGeometry

namespace {

// 请求超时：自动/手动统一 8s（HANDOFF 第 10 期硬要求）
constexpr int kTimeoutMs = 8000;
// 响应体大小上限（1 MB，防止恶意或异常响应耗尽内存）
constexpr qint64 kMaxUpdateBodyBytes = 1024 * 1024;
// 自动检查频控：≥24h
constexpr qint64 kAutoCheckIntervalSecs = 24 * 60 * 60;

bool isSafeReleaseUrl(const QString &raw, bool allowAnyHttpsHost)
{
    const QUrl u(raw);
    if (!u.isValid() || u.host().isEmpty()) {
        return false;
    }
    if (u.scheme().compare(QLatin1String("https"), Qt::CaseInsensitive) != 0) {
        return false;
    }
    if (!allowAnyHttpsHost) {
        const QString h = u.host();
        if (h.compare(QLatin1String("github.com"), Qt::CaseInsensitive) != 0
            && !h.endsWith(QLatin1String(".github.com"), Qt::CaseInsensitive)) {
            return false;
        }
    }
    return true;
}

#ifndef SOLEVIEW_VERSION
#ifdef QUIKVIEW_VERSION
#define SOLEVIEW_VERSION QUIKVIEW_VERSION
#else
#define SOLEVIEW_VERSION "0.0.0"
#endif
#endif

QUrl updateUrl()
{
    // 测试逃生口：上游仓库还没有 Release 时，用 SOLEVIEW_UPDATE_URL（兼容 QUIKVIEW_UPDATE_URL）
    // 指向任意公开仓库的 releases/latest，验证解析/比较链路。正常用户不会设置。
    QByteArray override = qgetenv("SOLEVIEW_UPDATE_URL");
    if (override.isEmpty())
        override = qgetenv("QUIKVIEW_UPDATE_URL");
    if (!override.isEmpty())
        return QUrl(QString::fromUtf8(override));
    return QUrl(QStringLiteral("https://api.github.com/repos/xdsT2/soleview/releases/latest"));
}

QString displayVersion(const QString &tag)
{
    QString v = tag.trimmed();
    if (!v.startsWith(QLatin1Char('v')) && !v.startsWith(QLatin1Char('V')))
        v.prepend(QLatin1Char('v'));
    return v;
}

struct ParsedVersion {
    QList<qlonglong> core;
    QString pre;
};

ParsedVersion parseVersion(QString v)
{
    v = v.trimmed();
    if (v.startsWith(QLatin1Char('v')) || v.startsWith(QLatin1Char('V')))
        v.remove(0, 1);
    // 剥掉 +build 元数据；- 之后是预发布后缀
    const int plus = v.indexOf(QLatin1Char('+'));
    if (plus >= 0)
        v.truncate(plus);
    const int dash = v.indexOf(QLatin1Char('-'));
    ParsedVersion out;
    const QString core = dash >= 0 ? v.left(dash) : v;
    out.pre = dash >= 0 ? v.mid(dash + 1) : QString();
    const QStringList parts = core.split(QLatin1Char('.'), Qt::SkipEmptyParts);
    for (const QString &p : parts) {
        bool ok = false;
        const qlonglong n = p.toLongLong(&ok);
        out.core.append(ok ? n : 0);   // 非数字段按 0，保证不崩
    }
    if (out.core.isEmpty())
        out.core.append(0);
    return out;
}

// 顶部提示条：深色圆角，和主窗口 Toast 同一套观感；有下载地址时多一个「前往下载」链接。
// 2026-12-06 修正：只占胶囊自身矩形（不再铺满顶部热区），竖向固定落在顶栏下沿之下，
// Z-order 永远压在顶栏之上；锚点尺寸变化时重新居中。
class UpdateToast : public QWidget
{
public:
    UpdateToast(QWidget *anchor, const QString &text, const QString &url)
        : QWidget(anchor)
        , m_text(text)
        , m_url(url)
        , m_hasTopBar(anchorHasTopBar(anchor))
    {
        setObjectName(QStringLiteral("updateToast"));
        setAttribute(Qt::WA_DeleteOnClose);
        setAttribute(Qt::WA_NoSystemBackground);
        setFocusPolicy(Qt::NoFocus);
        setMouseTracking(true);   // 悬停「前往下载」要换成手型光标

        // 同一窗口只留最新一条：连续点「检查更新」不叠出多条。
        auto &live = liveToasts();
        if (QPointer<UpdateToast> old = live.value(anchor)) {
            if (old) {
                old->close();
            }
        }
        live.insert(anchor, this);

        if (anchor) {
            anchor->installEventFilter(this);
        }
        reposition();
        show();
        raise();
        // 有可点的下载链接时多留 3s，避免用户还没点到就消失；
        // 「已是最新 / 检查失败」仍用 5s。
        QTimer::singleShot(m_url.isEmpty() ? 5000 : 8000, this, &QWidget::close);
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (watched == parentWidget() && event->type() == QEvent::Resize) {
            // 锚点窗口尺寸变了（最大化 / 拖宽 / 顶栏状态变化）→ 重新居中并抬到最上层。
            reposition();
            raise();
        }
        return QWidget::eventFilter(watched, event);
    }

    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        QFont f = font();
        f.setPointSizeF(9.5);
        p.setFont(f);
        const QFontMetrics fm = p.fontMetrics();

        // 控件比胶囊大 1px 一圈边框余量（reposition 里已按 contents 拍好）。
        const QRectF r(1, 1, width() - 2, UpdateToastGeometry::kPlateHeight);
        p.setPen(QPen(QColor(QStringLiteral("#555555")), 1));
        p.setBrush(QColor(QStringLiteral("#383838")));
        p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), 7, 7);

        const qreal baseline = r.center().y() + (fm.ascent() - fm.descent()) / 2.0;
        const qreal textX = r.left() + 17;
        const QString linkText = linkTextFor();
        const int gap = linkText.isEmpty() ? 0 : kLinkGap;
        const int linkW = linkText.isEmpty() ? 0 : fm.horizontalAdvance(linkText);
        // 窄锚点（窗口极窄）时胶囊会被 rectFor 钳窄：正文按余量省略，右侧链接不被挤掉。
        QString shown = m_text;
        const int textAvail = int(r.width()) - 34 - gap - linkW;
        if (textAvail > 0 && fm.horizontalAdvance(shown) > textAvail) {
            shown = fm.elidedText(shown, Qt::ElideRight, textAvail);
        }
        p.setPen(QColor(QStringLiteral("#eeeeee")));
        p.drawText(QPointF(textX, baseline), shown);

        m_linkRect = QRect();
        if (!linkText.isEmpty()) {
            const qreal linkX = textX + fm.horizontalAdvance(shown) + gap;
            m_linkRect = QRect(int(linkX), int(r.top()), fm.horizontalAdvance(linkText) + 2,
                               int(r.height()));
            p.setPen(QColor(QStringLiteral("#6cb6ff")));
            p.drawText(QPointF(linkX, baseline), linkText);
        }
    }

    void mouseMoveEvent(QMouseEvent *e) override
    {
        const bool overLink = !m_url.isEmpty() && m_linkRect.contains(e->pos());
        setCursor(overLink ? Qt::PointingHandCursor : Qt::ArrowCursor);
        QWidget::mouseMoveEvent(e);
    }

    void leaveEvent(QEvent *e) override
    {
        unsetCursor();
        QWidget::leaveEvent(e);
    }

    void mousePressEvent(QMouseEvent *e) override
    {
        if (e->button() == Qt::LeftButton && !m_url.isEmpty()
            && m_linkRect.contains(e->pos())) {
            const QUrl u(m_url);
            if (u.isValid() && u.scheme().compare(QLatin1String("https"), Qt::CaseInsensitive) == 0) {
                QDesktopServices::openUrl(u);
            }
            close();
            return;
        }
        // 点到非链接空白：提示条本身就是浮层，直接收起，不挡顶栏下面的内容。
        close();
    }

private:
    static constexpr int kLinkGap = 18;

    // 锚点窗口是否带顶栏（Chrome::TopBar）：主窗口有，设置对话框等没有。
    // 这里不实例化 Chrome::TopBar 类型（qobject_cast 会拉进 Chrome.cpp 的链接依赖），
    // 按元对象类名判断即可——也不影响离屏单测链接面。
    static bool anchorHasTopBar(QWidget *anchor)
    {
        if (!anchor) {
            return false;
        }
        for (QWidget *w : anchor->findChildren<QWidget *>()) {
            if (w->inherits("Chrome::TopBar")) {
                return true;
            }
        }
        return false;
    }

    static QHash<QWidget *, QPointer<UpdateToast>> &liveToasts();

    QString linkTextFor() const
    {
        return m_url.isEmpty() ? QString() : tr("前往下载");
    }

    // 胶囊宽度按内容算（与 paintEvent 同一套字体度量）。
    int plateWidth() const
    {
        QFont f = font();
        f.setPointSizeF(9.5);
        const QFontMetrics fm(f);
        const QString linkText = linkTextFor();
        const int gap = linkText.isEmpty() ? 0 : kLinkGap;
        const int linkW = linkText.isEmpty() ? 0 : fm.horizontalAdvance(linkText);
        return fm.horizontalAdvance(m_text) + gap + linkW + 2 * 17;
    }

    void reposition()
    {
        QWidget *anchor = parentWidget();
        if (!anchor) {
            return;
        }
        const QRect plate = UpdateToastGeometry::rectFor(anchor->size(), plateWidth(),
                                                         m_hasTopBar);
        // 外框 + 1px 边框余量：控件只包住胶囊，不再吞掉整条顶部热区。
        setGeometry(plate.adjusted(-1, -1, 1, 1));
    }

    QString m_text;
    QString m_url;
    QRect m_linkRect;
    bool m_hasTopBar = false;
};

QHash<QWidget *, QPointer<UpdateToast>> &UpdateToast::liveToasts()
{
    static QHash<QWidget *, QPointer<UpdateToast>> s;
    return s;
}

} // namespace

// ===========================================================================
// UpdateChecker
// ===========================================================================

UpdateChecker::UpdateChecker(QObject *parent)
    : QObject(parent)
    , m_nam(new QNetworkAccessManager(this))
    , m_timeout(new QTimer(this))
{
    // 默认跟随系统代理（本机由「Internet 选项」配置为 127.0.0.1:7890）。
    // 不设应用级代理：没有系统代理的环境自然直连。
    QNetworkProxyFactory::setUseSystemConfiguration(true);

    m_timeout->setSingleShot(true);
    m_timeout->setInterval(kTimeoutMs);
    connect(m_timeout, &QTimer::timeout, this, &UpdateChecker::onTimeout);
    connect(m_nam, &QNetworkAccessManager::finished, this,
            [this](QNetworkReply *reply) {
                if (reply == m_reply)
                    onReplyFinished();
            });
    connect(qApp, &QCoreApplication::aboutToQuit, this, [this]() {
        m_timeout->stop();
        if (m_nam) {
            m_nam->disconnect(this);
        }
        if (QNetworkReply *r = m_reply) {
            m_reply = nullptr;
            r->disconnect(this);
            r->abort();
        }
        delete m_nam;
        m_nam = nullptr;
    });
}

UpdateChecker &UpdateChecker::instance()
{
    static UpdateChecker inst;
    return inst;
}

bool UpdateChecker::check(Mode mode)
{
    if (!m_nam || m_reply) {
        qDebug() << "[update] ignored: unavailable or request in flight";
        return false;
    }

    const bool manual = (mode == Mode::Manual);
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    if (!manual) {
        const qint64 last = Config::instance().lastUpdateCheck();
        const qint64 age = now - last;
        if (last > 0 && age >= 0 && age < kAutoCheckIntervalSecs) {
            qDebug() << "[update] auto check skipped:" << age << "s since last check";
            return false;
        }
    }

    m_manual = manual;
    m_timedOut = false;
    // 发起即记时间戳（失败也算一次），避免失败后每次启动都重试。
    // 手动检查同样记录：紧跟其后的启动自动检查不会重复发请求。
    Config::instance().setLastUpdateCheck(now);

    const QUrl url = updateUrl();
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader,
                  QStringLiteral("SoleView/%1").arg(QStringLiteral(SOLEVIEW_VERSION)));
    req.setRawHeader("Accept", "application/vnd.github+json");
    req.setTransferTimeout(kTimeoutMs);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::NoLessSafeRedirectPolicy);

    qDebug() << "[update] request ->" << url.toString()
             << (manual ? "(manual)" : "(auto)");
    m_reply = m_nam->get(req);
    connect(m_reply, &QNetworkReply::downloadProgress, this, [this](qint64 got, qint64) {
        if (got > kMaxUpdateBodyBytes && m_reply) {
            m_reply->abort();
        }
    });
    m_timeout->start();
    return true;
}

void UpdateChecker::onTimeout()
{
    if (!m_reply)
        return;
    m_timedOut = true;
    qDebug() << "[update] timeout after" << kTimeoutMs << "ms, aborting";
    m_reply->abort();   // 触发 finished，走统一的失败分支
}

void UpdateChecker::onReplyFinished()
{
    if (!m_reply)
        return;
    m_timeout->stop();

    QNetworkReply *reply = m_reply;
    m_reply = nullptr;

    const bool manual = m_manual;
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError err = reply->error();
    const bool overLimit = reply->bytesAvailable() > kMaxUpdateBodyBytes;
    // abort() 之后 reply 已关闭，readAll 会打 "device not open" 警告；失败路径不需要 body。
    const QByteArray body = (m_timedOut || overLimit || err != QNetworkReply::NoError)
                                ? QByteArray()
                                : reply->read(kMaxUpdateBodyBytes + 1);
    reply->deleteLater();

    // GitHub 的 /releases/latest 只返回正式版：仓库只有 Pre-release（或从未发版）
    // 时返回 404。对用户就是「没有可用的新正式版」，不是网络故障。
    if (status == 404) {
        qDebug() << "[update] HTTP 404 (no stable release) -> up to date";
        emit upToDate(manual);
        emit finished(manual);
        return;
    }

    if (m_timedOut || overLimit || body.size() > kMaxUpdateBodyBytes
        || err != QNetworkReply::NoError || status < 200 || status >= 300) {
        qDebug() << "[update] failed: timedOut=" << m_timedOut
                 << "error=" << err << "status=" << status;
        emit checkFailed(manual);
        emit finished(manual);
        return;
    }

    QJsonParseError perr {};
    const QJsonDocument doc = QJsonDocument::fromJson(body, &perr);
    if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
        qDebug() << "[update] failed: bad JSON" << perr.errorString();
        emit checkFailed(manual);
        emit finished(manual);
        return;
    }
    const QJsonObject obj = doc.object();
    const QString tag = obj.value(QStringLiteral("tag_name")).toString().trimmed();
    QString url = obj.value(QStringLiteral("html_url")).toString().trimmed();
    const bool hasOverride = !qgetenv("SOLEVIEW_UPDATE_URL").isEmpty()
                             || !qgetenv("QUIKVIEW_UPDATE_URL").isEmpty();
    if (!isSafeReleaseUrl(url, hasOverride)) {
        url.clear();
    }
    if (tag.isEmpty()) {
        qDebug() << "[update] failed: no tag_name in response";
        emit checkFailed(manual);
        emit finished(manual);
        return;
    }

    const QString current = QStringLiteral(SOLEVIEW_VERSION);
    const bool newer = isNewer(tag, current);
    qDebug() << "[update] latest tag =" << tag << "current =" << current
             << "newer =" << newer;

    if (newer)
        emit updateAvailable(displayVersion(tag), url, manual);
    else
        emit upToDate(manual);
    emit finished(manual);
}

int UpdateChecker::compareVersions(const QString &a, const QString &b)
{
    const ParsedVersion pa = parseVersion(a);
    const ParsedVersion pb = parseVersion(b);

    const int n = qMax(pa.core.size(), pb.core.size());
    for (int i = 0; i < n; ++i) {
        const qlonglong va = i < pa.core.size() ? pa.core.at(i) : 0;
        const qlonglong vb = i < pb.core.size() ? pb.core.at(i) : 0;
        if (va != vb)
            return va < vb ? -1 : 1;
    }

    // 核心号相同：正式版 > 预发布版（0.4.0-dev < 0.4.0）
    if (pa.pre.isEmpty() != pb.pre.isEmpty())
        return pa.pre.isEmpty() ? 1 : -1;
    const int c = QString::compare(pa.pre, pb.pre);
    return c < 0 ? -1 : (c > 0 ? 1 : 0);
}

bool UpdateChecker::isNewer(const QString &candidate, const QString &current)
{
    return compareVersions(candidate, current) > 0;
}

// ===========================================================================
// UpdateNotifier
// ===========================================================================

UpdateNotifier::UpdateNotifier(QWidget *fallbackAnchor, QObject *parent)
    : QObject(parent)
    , m_fallback(fallbackAnchor)
{
    UpdateChecker &checker = UpdateChecker::instance();

    connect(&checker, &UpdateChecker::updateAvailable, this,
            [this](const QString &version, const QString &url, bool) {
                if (QWidget *anchor = targetAnchor())
                    new UpdateToast(anchor, tr("发现新版本 %1").arg(version), url);
            });
    connect(&checker, &UpdateChecker::upToDate, this, [this](bool manual) {
        if (!manual)
            return;
        if (QWidget *anchor = targetAnchor())
            new UpdateToast(anchor, tr("已是最新版本"), QString());
    });
    connect(&checker, &UpdateChecker::checkFailed, this, [this](bool manual) {
        if (!manual)
            return;
        if (QWidget *anchor = targetAnchor())
            new UpdateToast(anchor, tr("检查失败，请检查网络"), QString());
    });
}

QWidget *UpdateNotifier::targetAnchor() const
{
    // 设置对话框打开时它是活动窗口，提示条要落在它上面，否则会被挡在后面。
    if (QWidget *active = QApplication::activeWindow())
        return active;
    return m_fallback;
}
