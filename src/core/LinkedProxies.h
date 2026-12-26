#ifndef LINKEDPROXIES_H
#define LINKEDPROXIES_H

#include <QHash>
#include <QStringList>
#include <QVariantMap>

// The ready proxies of the projects that linked timelines come from. Their
// cache registries are read, never written; nothing is made for them here.
class LinkedProxies
{
public:
    // projectFiles: .gpucs files (their .cache is beside them); sources: file
    // used here -> the path their project knows it by. true = something changed.
    bool set(const QStringList &projectFiles, const QVariantMap &sources);
    void clear() { m_dirs.clear(); m_sources.clear(); }

    // source -> proxy file for the set "<WxH>@<format>"; where a project does
    // not have that one, its nearest in size.
    QHash<QString, QString> forVariant(const QString &variant) const;
    // The sets that have at least one ready file.
    QStringList variants() const;

private:
    QHash<QString, QHash<QString, QString>> read() const;   // source -> set -> proxy file

    QStringList m_dirs;
    QHash<QString, QString> m_sources;
};

#endif // LINKEDPROXIES_H
