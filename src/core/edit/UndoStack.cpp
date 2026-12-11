#include "UndoStack.h"

#include <QDateTime>
#include <QDebug>
#include <QVariantMap>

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
    Entry e;
    e.state = m_pendingBefore;
    e.label = label.isEmpty() ? QStringLiteral("Edit") : label;
    e.ts = QDateTime::currentMSecsSinceEpoch();
    e.source = m_source;
    e.clientName = m_client;
    if (m_source == QLatin1String("ai")) e.label.prepend(QStringLiteral("AI: "));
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

bool UndoStack::completeUndo(const QString &afterState)
{
    if (m_undo.isEmpty()) return false;
    Entry e = m_undo.takeLast();
    e.state = afterState;
    e.ts = QDateTime::currentMSecsSinceEpoch();
    m_redo.append(e);
    trim(m_redo);
    bump();
    emit stacksChanged();
    return true;
}

bool UndoStack::completeRedo(const QString &afterState)
{
    if (m_redo.isEmpty()) return false;
    Entry e = m_redo.takeLast();
    e.state = afterState;
    e.ts = QDateTime::currentMSecsSinceEpoch();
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
