#pragma once
#include <QObject>
#include <QStringList>
#include <QVariantList>

class BackendManager;

// Help > Report a Problem... (QML singleton "ProblemReport"): one .zip with the logs
// and the data of the machine, which the user saves and sends by hand. The program
// itself sends nothing.
class ProblemReport : public QObject {
    Q_OBJECT
    // "" | "crash" | "freeze" | "killed": how the program ended the last time
    Q_PROPERTY(QString lastStop READ lastStop CONSTANT)
    Q_PROPERTY(QString issuePage READ issuePage CONSTANT)
    Q_PROPERTY(QString logFolder READ logFolder CONSTANT)
public:
    explicit ProblemReport(BackendManager *backend, QObject *parent = nullptr);

    QString lastStop() const;
    QString issuePage() const;
    QString logFolder() const;

    // What goes into the report: [{name, about, text, bytes}], everything redacted.
    // projectFile: "" = without the project.
    Q_INVOKABLE QVariantList contents(const QString &projectFile) const;
    // "" = saved, otherwise what went wrong.
    Q_INVOKABLE QString save(const QString &path, const QVariantList &files, const QString &description) const;
    Q_INVOKABLE QString defaultPath() const;

    QString systemText() const;

private:
    BackendManager *m_backend;
};
