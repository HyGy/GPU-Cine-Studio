#pragma once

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
