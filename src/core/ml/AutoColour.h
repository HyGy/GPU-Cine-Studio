#pragma once
#include <QJSValue>
#include <QObject>
#include <QVariantList>

#include "AutoLutMath.h"

class AiModels;
class AiWorkerHost;
class ColourMatte;
class LutLibrary;

// The AI modes of the Primaries' A button: the selected node's input picture
// goes to a downloaded model, its answer becomes a LUT in the project's list
// (LutLibrary). Always asynchronous, one at a time. QML singleton "AutoColour".
class AutoColour : public QObject {
    Q_OBJECT
    // {id, name, credit, model (to download when not ready), ready}; only
    // those the list of models knows.
    Q_PROPERTY(QVariantList methods READ methods NOTIFY methodsChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
public:
    AutoColour(AiModels *models, AiWorkerHost *worker, ColourMatte *matte, LutLibrary *luts, QObject *parent = nullptr);

    QVariantList methods() const;
    bool busy() const { return m_busy; }

    // done(result): {ok, id, name, file, note | message}. The picture must be
    // here already (ColourMatte::usingProbe()).
    Q_INVOKABLE void run(const QString &method, const QString &clipName, const QJSValue &done);

signals:
    void methodsChanged();
    void busyChanged();

private:
    struct Job;
    void next(const std::shared_ptr<Job> &job);
    void finish(const std::shared_ptr<Job> &job, QVariantMap result);

    AiModels *m_models;
    AiWorkerHost *m_worker;
    ColourMatte *m_matte;
    LutLibrary *m_luts;
    bool m_busy = false;
};
