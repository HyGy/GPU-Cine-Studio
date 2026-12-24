#include "UpdateChecker.h"

#include <QDateTime>
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSettings>

namespace {
const QString kPages = QStringLiteral("https://github.com/HyGy/GPU-Cine-Studio/releases/");
constexpr qint64 kMaxReply = 2 * 1024 * 1024;

// {date, number}, {0, 0} = unreadable
std::pair<int, int> parse(const QString &v)
{
    static const QRegularExpression re(QStringLiteral("^v?(\\d{8})(?:\\.(\\d{1,4}))?(?:-.*)?$"));
    const auto m = re.match(v.trimmed());
    return m.hasMatch() ? std::pair<int, int>(m.captured(1).toInt(), m.captured(2).toInt()) : std::pair<int, int>(0, 0);
}
}

UpdateChecker::UpdateChecker(QObject *parent) : QObject(parent), m_own(QStringLiteral(APP_VERSION))
{
    if (qEnvironmentVariableIsEmpty("GCS_TEST_API"))
        m_url = QUrl(QStringLiteral("https://api.github.com/repos/HyGy/GPU-Cine-Studio/releases?per_page=20"));
}

int UpdateChecker::compare(const QString &a, const QString &b)
{
    const auto x = parse(a), y = parse(b);
    return x < y ? -1 : (y < x ? 1 : 0);
}

bool UpdateChecker::enabled() const { return QSettings().value(QStringLiteral("update/enabled"), true).toBool(); }

void UpdateChecker::setEnabled(bool on)
{
    if (on == enabled()) return;
    QSettings().setValue(QStringLiteral("update/enabled"), on);
    emit enabledChanged();
    emit changed();
}

bool UpdateChecker::notice() const
{
    return enabled() && m_state == QLatin1String("available") && !m_later
           && QSettings().value(QStringLiteral("update/skipped")).toString() != m_version;
}

void UpdateChecker::checkAtStart()
{
    if (!enabled()) return;
    QSettings s;
    const QDateTime last = QDateTime::fromString(s.value(QStringLiteral("update/lastCheck")).toString(), Qt::ISODate);
    const qint64 age = last.isValid() ? last.secsTo(QDateTime::currentDateTimeUtc()) : -1;
    if (age < 0 || age >= 24 * 3600) { check(); return; }
    // asked today already: what was found then
    const QJsonObject f = QJsonDocument::fromJson(s.value(QStringLiteral("update/found")).toString().toUtf8()).object();
    take(f.value(QLatin1String("version")).toString(), f.value(QLatin1String("notes")).toString(),
         f.value(QLatin1String("page")).toString());
}

void UpdateChecker::check()
{
    if (m_reply || m_url.isEmpty()) return;
    QNetworkRequest rq(m_url);
    rq.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("gpu-cine-studio"));   // GitHub wants one
    rq.setRawHeader("Accept", "application/vnd.github+json");
    rq.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    rq.setTransferTimeout(15000);
    m_reply = m_net.get(rq);
    QNetworkReply *r = m_reply;
    connect(r, &QNetworkReply::downloadProgress, r, [r](qint64 got) { if (got > kMaxReply) r->abort(); });
    connect(r, &QNetworkReply::finished, this, [this, r]() { finished(r); });
    setState(QStringLiteral("checking"));
}

void UpdateChecker::finished(QNetworkReply *r)
{
    r->deleteLater();
    m_reply = nullptr;
    const bool ok = r->error() == QNetworkReply::NoError && r->bytesAvailable() <= kMaxReply;
    const QJsonDocument doc = ok ? QJsonDocument::fromJson(r->readAll()) : QJsonDocument();
    if (!doc.isArray()) {
        qDebug() << "UpdateChecker: no answer:" << r->errorString();
        setState(QStringLiteral("failed"));
        return;
    }
    // Pre-releases count too (releases/latest leaves them out).
    QString version, notes, page;
    for (const QJsonValue &v : doc.array()) {
        const QJsonObject o = v.toObject();
        const QString tag = o.value(QLatin1String("tag_name")).toString();
        const QString url = o.value(QLatin1String("html_url")).toString();
        if (o.value(QLatin1String("draft")).toBool() || !url.startsWith(kPages) || parse(tag).first == 0) continue;
        if (!version.isEmpty() && compare(tag, version) <= 0) continue;
        version = tag;
        notes = o.value(QLatin1String("body")).toString().left(20000);
        page = url;
    }
    QSettings s;
    s.setValue(QStringLiteral("update/lastCheck"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    s.setValue(QStringLiteral("update/found"), QString::fromUtf8(QJsonDocument(QJsonObject{
        {QStringLiteral("version"), version}, {QStringLiteral("notes"), notes}, {QStringLiteral("page"), page}})
        .toJson(QJsonDocument::Compact)));
    take(version, notes, page);
}

void UpdateChecker::take(const QString &version, const QString &notes, const QString &page)
{
    m_version = version;
    m_notes = notes;
    m_page = page.startsWith(kPages) ? page : QString();
    setState(parse(m_own).first > 0 && !m_page.isEmpty() && compare(version, m_own) > 0
             ? QStringLiteral("available") : QStringLiteral("current"));
}

void UpdateChecker::later() { m_later = true; emit changed(); }

void UpdateChecker::skip()
{
    QSettings().setValue(QStringLiteral("update/skipped"), m_version);
    emit changed();
}

void UpdateChecker::setForTests(const QString &url, const QString &ownVersion)
{
    if (qEnvironmentVariableIsEmpty("GCS_TEST_API")) return;
    m_url = QUrl(url);
    m_own = ownVersion;
    m_later = false;
}
