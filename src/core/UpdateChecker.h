#pragma once
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QUrl>

class QNetworkReply;

// Tells the user about a newer release on GitHub (QML singleton "Updates").
//
// One plain GET of the public release list, at most once a day at the start or
// when asked for in Help > Check for Updates. Nothing about the user, the
// machine or the project is sent, and nothing is downloaded or installed: the
// user gets a notice with a link to the release page. No network = silence.
//
// Releases are tagged vYYYYMMDD[.N][-anything]; the program's own version is
// its build date (CMakeLists.txt). Settings: update/enabled, update/lastCheck,
// update/skipped, update/found (the newest release seen, kept between starts).
class UpdateChecker : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY enabledChanged)
    // "" (not checked yet) | "checking" | "current" | "available" | "failed"
    Q_PROPERTY(QString state READ state NOTIFY changed)
    // A newer release that was neither skipped nor put off: show the notice.
    Q_PROPERTY(bool notice READ notice NOTIFY changed)
    Q_PROPERTY(QString version READ version NOTIFY changed)
    Q_PROPERTY(QString notes READ notes NOTIFY changed)         // plain text
    Q_PROPERTY(QString pageUrl READ pageUrl NOTIFY changed)

public:
    explicit UpdateChecker(QObject *parent = nullptr);

    bool enabled() const;
    void setEnabled(bool on);
    QString state() const { return m_state; }
    bool notice() const;
    QString version() const { return m_version; }
    QString notes() const { return m_notes; }
    QString pageUrl() const { return m_page; }

    Q_INVOKABLE void checkAtStart();    // obeys `enabled` and the once a day limit
    Q_INVOKABLE void check();
    Q_INVOKABLE void later();           // no notice until the next start
    Q_INVOKABLE void skip();            // no notice for this release any more

    // Automated tests (GCS_TEST_API) never ask GitHub: they give their own
    // address and pretend to be another version.
    Q_INVOKABLE void setForTests(const QString &url, const QString &ownVersion);

    // -1 / 0 / 1; an unreadable version is older than any readable one.
    static int compare(const QString &a, const QString &b);

signals:
    void changed();
    void enabledChanged();

private:
    void finished(QNetworkReply *reply);
    void take(const QString &version, const QString &notes, const QString &page);
    void setState(const QString &s) { m_state = s; emit changed(); }

    QNetworkAccessManager m_net;
    QPointer<QNetworkReply> m_reply;
    QUrl m_url;
    QString m_own;
    QString m_state, m_version, m_notes, m_page;
    bool m_later = false;
};
