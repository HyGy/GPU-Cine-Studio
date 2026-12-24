#pragma once

#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QUrl>

// A clip's or bin item's path (plain, or a file:// URL, percent-encoded or
// not) as a plain local path. For the timeline file formats.
inline QString plainLocalPath(const QString &p)
{
    if (!p.startsWith(QLatin1String("file://"))) return p;
    const QString decoded = QUrl(p).toLocalFile(), raw = p.mid(7);
    return decoded.isEmpty() || (!QFileInfo::exists(decoded) && QFileInfo::exists(raw)) ? raw : decoded;
}

// A media address of another program's file (a URL, a plain or a relative path) as a local path.
inline QString mediaPathOf(const QString &url, const QString &baseDir)
{
    if (url.isEmpty()) return {};
    QString p;
    if (url.startsWith(QLatin1String("file:"), Qt::CaseInsensitive)) {
        const QUrl u(url);
        p = u.toLocalFile();
        if (p.isEmpty()) p = QUrl::fromPercentEncoding(url.mid(5).toUtf8());
        else if (p.startsWith(QLatin1String("//localhost/"))) p = p.mid(11);
    } else {
        p = url;
        // a relative URL may be percent-encoded, a plain path is not
        if (QDir::isAbsolutePath(p)) return QDir::cleanPath(p);
        if (!QFileInfo::exists(QDir(baseDir).absoluteFilePath(p)))
            p = QUrl::fromPercentEncoding(url.toUtf8());
    }
    const bool windows = p.size() > 2 && p[1] == QLatin1Char(':');
    return QDir::cleanPath(QDir::isAbsolutePath(p) || windows ? p : QDir(baseDir).absoluteFilePath(p));
}
