#pragma once
#include <QObject>
#include <QVariantList>

class AiModels;

// Settings > Cache: what the program keeps outside the projects. Entries as in
// CacheManager::cacheUsage. Settings, keys and anything of a project are not here.
class SharedStorage : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList usage READ usage NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(double freeBytes READ freeBytes NOTIFY changed)
    Q_PROPERTY(QString folder READ folder CONSTANT)
public:
    explicit SharedStorage(AiModels *models, QObject *parent = nullptr);
    QVariantList usage() const { return m_usage; }
    bool busy() const { return m_busy; }
    double freeBytes() const { return m_free; }
    QString folder() const;
    Q_INVOKABLE void refresh();                 // counted on another thread
    // What the program makes in a project's folder beside .cache, transcripts and masks:
    // project files with their copies, stills, LUTs, stabilised recordings, import report. Only to see.
    Q_INVOKABLE QVariantList projectUsage(const QString &projectDir) const;
    Q_INVOKABLE bool empty(const QString &kind, const QString &key);

signals:
    void changed();

private:
    AiModels *m_models;
    QVariantList m_usage;
    double m_free = 0;
    bool m_busy = false, m_again = false;
};
