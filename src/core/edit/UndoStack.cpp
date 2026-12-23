#include "UndoStack.h"

#include <QDateTime>
#include <QDebug>
#include <QVariantMap>

#include <utility>

UndoStack::UndoStack(QObject *parent)
    : QObject(parent)
{
}

void UndoStack::setLimit(int limit)
{
    if (limit < 1 || limit == m_limit) return;
    m_limit = limit;
    const int u = undoCount(), r = redoCount();
    trim(m_undo);
    trim(m_redo);
    emit limitChanged();
    if (u != undoCount() || r != redoCount()) emit stacksChanged();
}

void UndoStack::trim(QVector<Entry> &stack)
{
    while (stack.size() > m_limit) stack.removeFirst();
}

void UndoStack::bump()
{
    ++m_revision;
    emit revisionChanged();
}

bool UndoStack::begin(const QString &beforeState)
{
    if (m_depth == 0) m_pendingBefore = beforeState;
    ++m_depth;
    emit depthChanged();
    return m_depth == 1;
}

void UndoStack::resetScope()
{
    if (m_depth == 0 && m_pendingBefore.isEmpty()) return;
    m_depth = 0;
    m_pendingBefore.clear();
    emit depthChanged();
}

UndoStack::Entry UndoStack::makeEntry(const QString &state, const QString &label) const
{
    Entry e;
    e.state = state;
    e.label = label.isEmpty() ? QStringLiteral("Edit") : label;
    e.ts = QDateTime::currentMSecsSinceEpoch();
    e.source = m_source;
    e.clientName = m_client;
    if (m_source == QLatin1String("ai")) e.label.prepend(QStringLiteral("AI: "));
    return e;
}

void UndoStack::pushSettingsStep(const QString &storedId, const QString &beforeState,
                                 const QString &beforeSettings, const QString &label)
{
    Entry e = makeEntry(beforeState, label);
    e.settings = beforeSettings;
    if (!storedId.isEmpty()) {
        History &h = m_stored[storedId];
        h.undo.append(e);
        trim(h.undo);
        h.redo.clear();
        return;
    }
    m_undo.append(e);
    trim(m_undo);
    m_redo.clear();
    bump();
    m_lastCommitRevision = m_revision;
    emit stacksChanged();
    emit committed(e.label, e.source, e.clientName);
}

void UndoStack::commit(const QString &label)
{
    if (m_depth <= 0) {
        qWarning().noquote() << "undo: commit without begin:" << label;
        return;
    }
    --m_depth;
    if (m_depth > 0) {                        // inner scope (delete -> removeTransition)
        emit depthChanged();
        return;
    }
    if (m_pendingBefore.isEmpty()) {
        emit depthChanged();
        return;
    }
    const Entry e = makeEntry(m_pendingBefore, label);
    m_undo.append(e);
    trim(m_undo);
    m_pendingBefore.clear();
    // Any new edit invalidates redo - centralized here so none of the
    // instrumented call sites has to remember it.
    m_redo.clear();
    bump();
    m_lastCommitRevision = m_revision;
    emit depthChanged();
    emit stacksChanged();
    emit committed(e.label, e.source, e.clientName);
}

void UndoStack::abort()
{
    if (m_depth <= 0) return;
    --m_depth;
    if (m_depth == 0) m_pendingBefore.clear();
    emit depthChanged();
}

bool UndoStack::completeUndo(const QString &afterState, const QString &afterSettings)
{
    if (m_undo.isEmpty()) return false;
    Entry e = m_undo.takeLast();
    e.state = afterState;      // ts stays the ORIGINAL creation time
    if (!e.settings.isEmpty()) e.settings = afterSettings;
    m_redo.append(e);
    trim(m_redo);
    bump();
    emit stacksChanged();
    return true;
}

bool UndoStack::completeRedo(const QString &afterState, const QString &afterSettings)
{
    if (m_redo.isEmpty()) return false;
    Entry e = m_redo.takeLast();
    e.state = afterState;      // ts stays the ORIGINAL creation time
    if (!e.settings.isEmpty()) e.settings = afterSettings;
    m_undo.append(e);
    trim(m_undo);
    bump();
    emit stacksChanged();
    return true;
}

void UndoStack::clear()
{
    const bool hadScope = m_depth != 0 || !m_pendingBefore.isEmpty();
    m_undo.clear();
    m_redo.clear();
    m_pendingBefore.clear();
    m_depth = 0;
    bump();
    if (hadScope) emit depthChanged();
    emit stacksChanged();
}

void UndoStack::clearAll()
{
    m_stored.clear();
    clear();
}

void UndoStack::stash(const QString &id)
{
    if (m_depth != 0) qWarning() << "undo: open edit scope dropped on a timeline switch, depth" << m_depth;
    History h{std::exchange(m_undo, {}), std::exchange(m_redo, {})};
    if (id.isEmpty() || (h.undo.isEmpty() && h.redo.isEmpty())) m_stored.remove(id);
    else m_stored.insert(id, std::move(h));
    clear();   // scope, revision, signals
}

void UndoStack::take(const QString &id)
{
    History h = m_stored.take(id);
    m_undo = std::move(h.undo);
    m_redo = std::move(h.redo);
    trim(m_undo);   // the limit may have changed meanwhile
    trim(m_redo);
    bump();
    emit stacksChanged();
}

void UndoStack::drop(const QString &id)
{
    m_stored.remove(id);
}

QStringList UndoStack::storedIds() const
{
    QStringList out = m_stored.keys();
    out.sort();
    return out;
}

void UndoStack::rewriteSnapshots(const QJSValue &fn)
{
    if (!fn.isCallable()) {
        qWarning() << "UndoStack::rewriteSnapshots: argument is not a function";
        return;
    }
    auto apply = [&fn](QString &s) {
        QJSValue r = QJSValue(fn).call(QJSValueList{QJSValue(s)});
        if (r.isError()) {
            qWarning().noquote() << "UndoStack::rewriteSnapshots:" << r.toString();
            return;
        }
        s = r.toString();
    };
    for (Entry &e : m_undo) apply(e.state);
    for (Entry &e : m_redo) apply(e.state);
    for (History &h : m_stored) {
        for (Entry &e : h.undo) apply(e.state);
        for (Entry &e : h.redo) apply(e.state);
    }
    if (!m_pendingBefore.isEmpty()) {
        apply(m_pendingBefore);
        emit depthChanged();   // pendingBefore NOTIFY
    }
}

void UndoStack::bumpRevision()
{
    bump();
}

QStringList UndoStack::undoLabels() const
{
    QStringList out;
    for (const Entry &e : m_undo) out << e.label;
    return out;
}

QStringList UndoStack::redoLabels() const
{
    QStringList out;
    for (const Entry &e : m_redo) out << e.label;
    return out;
}

QVariantList UndoStack::entriesToVariant(const QVector<Entry> &stack)
{
    QVariantList out;
    for (const Entry &e : stack) {
        out << QVariantMap{
            {QStringLiteral("label"), e.label},
            {QStringLiteral("ts"), e.ts},
            {QStringLiteral("source"), e.source},
            {QStringLiteral("clientName"), e.clientName},
        };
    }
    return out;
}

QVariantList UndoStack::undoEntries() const { return entriesToVariant(m_undo); }
QVariantList UndoStack::redoEntries() const { return entriesToVariant(m_redo); }

void UndoStack::setAttribution(const QString &source, const QString &clientName)
{
    m_source = (source == QLatin1String("ai")) ? QStringLiteral("ai") : QStringLiteral("user");
    m_client = (m_source == QLatin1String("ai")) ? clientName : QString();
}
