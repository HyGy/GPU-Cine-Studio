#include "UndoStack.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSet>
#include <QVariantMap>

#include <algorithm>
#include <climits>
#include <utility>

// ---- operations ------------------------------------------------------------
// ops = {"tracks": D, "clips": D, "subtitles": D, "timelineGrade": D} (each only when it changed), or
// {"full": [before, after]} when the rows cannot be told apart by id.
// D = {"del": [[index, row]...], "add": [[index, row]...],
//      "chg": [{"id", "a": {fields before}, "b": {fields after}}...],
//      "ord": {"a": [ids], "b": [ids]}}   (each part only when not empty)
namespace {

const std::pair<const char *, const char *> kArrays[] = {{"tracks", "trackId"}, {"clips", "clipId"}, {"subtitles", "id"}, {"timelineGrade", "id"}};

qsizetype skipString(QStringView s, qsizetype i)   // s[i] == '"'; returns the index after it
{
    for (++i; i < s.size(); ++i) {
        if (s[i] == u'\\') ++i;
        else if (s[i] == u'"') return i + 1;
    }
    return s.size();
}

qsizetype skipValue(QStringView s, qsizetype i)
{
    int depth = 0;
    while (i < s.size()) {
        const QChar c = s[i];
        if (c == u'"') { i = skipString(s, i); if (depth == 0) return i; continue; }
        if (c == u'{' || c == u'[') ++depth;
        else if (c == u'}' || c == u']') { if (depth == 0) return i; if (--depth == 0) return i + 1; }
        else if (c == u',' && depth == 0) return i;
        ++i;
    }
    return i;
}

qsizetype skipSpace(QStringView s, qsizetype i)
{
    while (i < s.size() && s[i].isSpace()) ++i;
    return i;
}

// The rows of the top-level arrays as text, without parsing them: only rows
// that differ are parsed later (a big graded timeline is megabytes of JSON).
bool splitState(QStringView s, QHash<QString, QVector<QStringView>> *out)
{
    qsizetype i = skipSpace(s, 0);
    if (i >= s.size() || s[i] != u'{') return false;
    i = skipSpace(s, i + 1);
    while (i < s.size() && s[i] == u'"') {
        const qsizetype e = skipString(s, i);
        const QString key = s.mid(i + 1, e - i - 2).toString();
        i = skipSpace(s, e);
        if (i >= s.size() || s[i] != u':') return false;
        i = skipSpace(s, i + 1);
        if (i < s.size() && s[i] == u'[') {
            QVector<QStringView> rows;
            i = skipSpace(s, i + 1);
            while (i < s.size() && s[i] != u']') {
                const qsizetype v = skipValue(s, i);
                rows.append(s.mid(i, v - i));
                i = skipSpace(s, v);
                if (i < s.size() && s[i] == u',') i = skipSpace(s, i + 1);
            }
            if (i >= s.size()) return false;
            ++i;
            out->insert(key, rows);
        } else {
            i = skipValue(s, i);
        }
        i = skipSpace(s, i);
        if (i < s.size() && s[i] == u',') i = skipSpace(s, i + 1);
    }
    return i < s.size() && s[i] == u'}' && out->contains(QStringLiteral("tracks")) && out->contains(QStringLiteral("clips"));
}

QJsonObject parseRow(QStringView row) { return QJsonDocument::fromJson(row.toUtf8()).object(); }
QString rowText(const QJsonObject &o) { return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)); }

QString rowId(QStringView row, const QString &idKey)
{
    const QString head = QStringLiteral("{\"") + idKey + QStringLiteral("\":\"");
    if (row.startsWith(head)) {
        const qsizetype e = row.indexOf(u'"', head.size());
        const QStringView id = row.mid(head.size(), e - head.size());
        if (e > 0 && !id.contains(u'\\')) return id.toString();
    }
    return parseRow(row).value(idKey).toString();
}

// false: a missing or repeated id.
bool idsOf(const QVector<QStringView> &rows, const QString &idKey, QStringList *ids, QHash<QString, int> *at)
{
    for (int i = 0; i < rows.size(); ++i) {
        const QString id = rowId(rows[i], idKey);
        if (id.isEmpty() || at->contains(id)) return false;
        ids->append(id);
        at->insert(id, i);
    }
    return true;
}

bool diffRows(const QVector<QStringView> &before, const QVector<QStringView> &after, const QString &idKey, QJsonObject *out)
{
    QStringList ib, ia;
    QHash<QString, int> atB, atA;
    if (!idsOf(before, idKey, &ib, &atB) || !idsOf(after, idKey, &ia, &atA)) return false;
    QJsonArray del, add, chg;
    QStringList keptB, keptA;
    for (int i = 0; i < ib.size(); ++i) {
        const auto j = atA.constFind(ib[i]);
        if (j == atA.constEnd()) { del.append(QJsonArray{i, parseRow(before[i])}); continue; }
        keptB << ib[i];
        if (before[i] == after[*j]) continue;
        const QJsonObject b = parseRow(before[i]), a = parseRow(after[*j]);
        QJsonObject from, to;
        for (auto it = b.begin(); it != b.end(); ++it)
            if (!a.contains(it.key()) || a.value(it.key()) != it.value()) from.insert(it.key(), it.value());
        for (auto it = a.begin(); it != a.end(); ++it)
            if (!b.contains(it.key()) || b.value(it.key()) != it.value()) to.insert(it.key(), it.value());
        if (from.isEmpty() && to.isEmpty()) continue;
        chg.append(QJsonObject{{QStringLiteral("id"), ib[i]}, {QStringLiteral("a"), from}, {QStringLiteral("b"), to}});
    }
    for (int i = 0; i < ia.size(); ++i) {
        if (atB.contains(ia[i])) keptA << ia[i];
        else add.append(QJsonArray{i, parseRow(after[i])});
    }
    if (!del.isEmpty()) out->insert(QStringLiteral("del"), del);
    if (!add.isEmpty()) out->insert(QStringLiteral("add"), add);
    if (!chg.isEmpty()) out->insert(QStringLiteral("chg"), chg);
    if (keptA != keptB)
        out->insert(QStringLiteral("ord"), QJsonObject{{QStringLiteral("a"), QJsonArray::fromStringList(ib)},
                                                       {QStringLiteral("b"), QJsonArray::fromStringList(ia)}});
    return true;
}

QByteArray diffStates(const QString &before, const QString &after)
{
    QJsonObject ops;
    if (before != after) {
        QHash<QString, QVector<QStringView>> b, a;
        bool ok = splitState(before, &b) && splitState(after, &a);
        for (const auto &[name, idKey] : kArrays) {
            if (!ok) break;
            QJsonObject d;
            const QString n = QString::fromLatin1(name);
            ok = diffRows(b.value(n), a.value(n), QString::fromLatin1(idKey), &d);
            if (!d.isEmpty()) ops.insert(n, d);
        }
        if (!ok) {
            qWarning() << "undo: rows without a unique id - this step keeps the whole timeline";
            ops = QJsonObject{{QStringLiteral("full"), QJsonArray{before, after}}};
        }
    }
    return qCompress(QJsonDocument(ops).toJson(QJsonDocument::Compact));
}

struct Rows { QStringList ids; QStringList text; };

// Same timeline content = same fingerprint. Waveform paths are looked up
// again at every load, so they do not count.
QString fingerprint(const QString &state)
{
    QJsonObject o = QJsonDocument::fromJson(state.toUtf8()).object();
    QJsonArray clips = o.value(QStringLiteral("clips")).toArray();
    for (qsizetype i = 0; i < clips.size(); ++i) {
        QJsonObject c = clips.at(i).toObject();
        c.remove(QStringLiteral("waveformPath"));
        clips.replace(i, c);
    }
    o.insert(QStringLiteral("clips"), clips);
    return QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(o).toJson(QJsonDocument::Compact),
                                                        QCryptographicHash::Sha256).toHex());
}

void applyRows(Rows *rows, const QJsonObject &d, bool forward)
{
    const QJsonArray gone = d.value(forward ? QStringLiteral("del") : QStringLiteral("add")).toArray();
    const QJsonArray come = d.value(forward ? QStringLiteral("add") : QStringLiteral("del")).toArray();
    const QString from = forward ? QStringLiteral("a") : QStringLiteral("b");
    const QString to = forward ? QStringLiteral("b") : QStringLiteral("a");
    const auto idIn = [](const QJsonObject &o) {
        const QString t = o.value(QStringLiteral("clipId")).toString();
        if (!t.isEmpty()) return t;
        const QString track = o.value(QStringLiteral("trackId")).toString();
        return track.isEmpty() ? o.value(QStringLiteral("id")).toString() : track;
    };
    if (!gone.isEmpty()) {
        QSet<QString> out;
        for (const QJsonValue &v : gone) out.insert(idIn(v.toArray().at(1).toObject()));
        Rows left;
        for (int i = 0; i < rows->ids.size(); ++i) {
            if (out.contains(rows->ids[i])) continue;
            left.ids << rows->ids[i];
            left.text << rows->text[i];
        }
        *rows = left;
    }
    const QJsonArray chg = d.value(QStringLiteral("chg")).toArray();
    if (!chg.isEmpty()) {
        QHash<QString, int> at;
        for (int i = 0; i < rows->ids.size(); ++i) at.insert(rows->ids[i], i);
        for (const QJsonValue &v : chg) {
            const QJsonObject c = v.toObject();
            const int i = at.value(c.value(QStringLiteral("id")).toString(), -1);
            if (i < 0) continue;
            QJsonObject row = parseRow(rows->text[i]);
            const QJsonObject a = c.value(from).toObject(), b = c.value(to).toObject();
            for (auto it = a.begin(); it != a.end(); ++it) if (!b.contains(it.key())) row.remove(it.key());
            for (auto it = b.begin(); it != b.end(); ++it) row.insert(it.key(), it.value());
            rows->text[i] = rowText(row);
        }
    }
    for (const QJsonValue &v : come) {             // ascending places
        const QJsonObject row = v.toArray().at(1).toObject();
        const int i = qBound(0, v.toArray().at(0).toInt(), int(rows->ids.size()));
        rows->ids.insert(i, idIn(row));
        rows->text.insert(i, rowText(row));
    }
    if (d.contains(QStringLiteral("ord"))) {
        QHash<QString, int> rank;
        for (const QJsonValue &v : d.value(QStringLiteral("ord")).toObject().value(to).toArray())
            rank.insert(v.toString(), int(rank.size()));
        QVector<int> order(rows->ids.size());
        for (int i = 0; i < order.size(); ++i) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](int x, int y) {
            return rank.value(rows->ids[x], INT_MAX) < rank.value(rows->ids[y], INT_MAX);
        });
        Rows sorted;
        for (int i : order) { sorted.ids << rows->ids[i]; sorted.text << rows->text[i]; }
        *rows = sorted;
    }
}

bool isMark(const UndoStack::Entry &e) { return e.group.startsWith(QLatin1String("import:")); }
// the clicks of an object mask: masks live only as long as the program runs (MaskTask.qml)
bool isMaskStep(const UndoStack::Entry &e) { return e.group.startsWith(QLatin1String("mask:")); }
bool isOutside(const UndoStack::Entry &e) { return e.group.startsWith(QLatin1String("bin:")) || isMaskStep(e); }

} // namespace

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

UndoStack::Entry UndoStack::makeEntry(const QString &before, const QString &after, const QString &label) const
{
    Entry e;
    e.ops = diffStates(before, after);
    e.label = label.isEmpty() ? QStringLiteral("Edit") : label;
    e.ts = QDateTime::currentMSecsSinceEpoch();
    e.source = m_source;
    e.clientName = m_client;
    if (m_source == QLatin1String("ai")) e.label.prepend(QStringLiteral("AI: "));
    return e;
}

void UndoStack::pushSettingsStep(const QString &storedId, const QString &beforeState, const QString &afterState,
                                 const QString &beforeSettings, const QString &afterSettings, const QString &label,
                                 const QString &group)
{
    Entry e = makeEntry(beforeState, afterState, label);
    e.settingsFrom = beforeSettings;
    e.settingsTo = afterSettings;
    e.group = group;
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

void UndoStack::addMark(const QString &storedId, const QString &label, const QString &group, bool redo)
{
    Entry e;
    e.ops = qCompress(QByteArray("{}"));
    e.label = label;
    e.ts = QDateTime::currentMSecsSinceEpoch();
    e.source = m_source;
    e.clientName = m_client;
    e.group = group;
    QVector<Entry> &stack = storedId.isEmpty() ? (redo ? m_redo : m_undo) : redo ? m_stored[storedId].redo : m_stored[storedId].undo;
    stack.append(e);
    trim(stack);
    if (!storedId.isEmpty()) return;
    bump();
    emit stacksChanged();
}

bool UndoStack::takeRedoMark()
{
    if (m_redo.isEmpty() || !isMark(m_redo.last())) return false;
    m_redo.removeLast();
    bump();
    emit stacksChanged();
    return true;
}

void UndoStack::pushOutside(const QString &label, const QString &group)
{
    Entry e = makeEntry(QStringLiteral("{}"), QStringLiteral("{}"), label);
    e.group = group;
    m_undo.append(e);
    trim(m_undo);
    m_redo.clear();
    bump();
    m_lastCommitRevision = m_revision;
    emit stacksChanged();
    emit committed(e.label, e.source, e.clientName);
}

void UndoStack::commit(const QString &label, const QString &afterState)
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
    const Entry e = makeEntry(m_pendingBefore, afterState, label);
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

QString UndoStack::stateAfter(const QString &currentState, int steps) const
{
    return stateAfterOf(steps < 0 ? m_undo : m_redo, currentState, steps);
}

QString UndoStack::stateAfterOf(const QVector<Entry> &stack, const QString &currentState, int steps)
{
    const int n = qAbs(steps);
    if (n == 0 || n > stack.size()) return QString();
    const bool forward = steps > 0;

    QString full;                                  // set by a {"full"} step
    QHash<QString, Rows> cur;
    const auto load = [&cur](const QString &state) {
        QHash<QString, QVector<QStringView>> views;
        if (!splitState(state, &views)) return false;
        cur.clear();
        for (const auto &[name, idKey] : kArrays) {
            Rows r;
            for (const QStringView &v : views.value(QString::fromLatin1(name))) {
                r.ids << rowId(v, QString::fromLatin1(idKey));
                r.text << v.toString();
            }
            cur.insert(QString::fromLatin1(name), r);
        }
        return true;
    };
    if (!load(currentState)) { qWarning() << "undo: the current state is not readable"; return QString(); }
    for (int i = 0; i < n; ++i) {
        const Entry &e = stack.at(stack.size() - 1 - i);
        const QJsonObject ops = QJsonDocument::fromJson(qUncompress(e.ops)).object();
        if (ops.contains(QStringLiteral("full"))) {
            full = ops.value(QStringLiteral("full")).toArray().at(forward ? 1 : 0).toString();
            if (!load(full)) return QString();
            continue;
        }
        for (const auto &[name, idKey] : kArrays) {
            const QString key = QString::fromLatin1(name);
            if (ops.contains(key)) applyRows(&cur[key], ops.value(key).toObject(), forward);
        }
    }
    QString more;                                       // the others only when there are any
    for (const char *k : {"subtitles", "timelineGrade"}) {
        const QStringList rows = cur.value(QString::fromLatin1(k)).text;
        if (!rows.isEmpty()) more += QStringLiteral("],\"%1\":[").arg(QLatin1String(k)) + rows.join(u',');
    }
    return QStringLiteral("{\"tracks\":[") + cur.value(QStringLiteral("tracks")).text.join(u',')
         + QStringLiteral("],\"clips\":[") + cur.value(QStringLiteral("clips")).text.join(u',')
         + more + QStringLiteral("]}");
}

QString UndoStack::settingsAfter(int steps) const
{
    return settingsAfterOf(steps < 0 ? m_undo : m_redo, steps);
}

QString UndoStack::settingsAfterOf(const QVector<Entry> &stack, int steps)
{
    QString out;
    for (int i = 0; i < qMin(qAbs(steps), int(stack.size())); ++i) {
        const Entry &e = stack.at(stack.size() - 1 - i);
        const QString &s = steps < 0 ? e.settingsFrom : e.settingsTo;
        if (!s.isEmpty()) out = s;
    }
    return out;
}

bool UndoStack::move(int steps)
{
    QVector<Entry> &from = steps < 0 ? m_undo : m_redo;
    QVector<Entry> &to = steps < 0 ? m_redo : m_undo;
    const int n = qAbs(steps);
    if (n == 0 || n > from.size()) return false;
    for (int i = 0; i < n; ++i) to.append(from.takeLast());   // ts stays the ORIGINAL creation time
    trim(to);
    bump();
    emit stacksChanged();
    return true;
}

QVariantMap UndoStack::groupPlan(int steps) const
{
    const QVector<Entry> &live = steps < 0 ? m_undo : m_redo;
    QSet<QString> groups;
    for (int i = 0; i < qMin(qAbs(steps), int(live.size())); ++i) {
        const Entry &e = live.at(live.size() - 1 - i);
        if (!e.group.isEmpty() && !isOutside(e)) groups.insert(e.group);
    }
    QVariantList items, blocked;
    if (!groups.isEmpty()) {
        for (const QString &id : storedIds()) {
            const History h = m_stored.value(id);
            const QVector<Entry> &stack = steps < 0 ? h.undo : h.redo;
            int n = 0, deepest = 0;
            for (int i = 0; i < stack.size(); ++i)
                if (groups.contains(stack.at(stack.size() - 1 - i).group)) { ++n; deepest = i + 1; }
            if (n == 0) continue;
            if (deepest == n) {
                items << QVariantMap{{QStringLiteral("id"), id}, {QStringLiteral("steps"), steps < 0 ? -n : n}};
                continue;
            }
            for (int i = 0; i < deepest; ++i) {
                const Entry &e = stack.at(stack.size() - 1 - i);
                if (groups.contains(e.group)) continue;
                blocked << QVariantMap{{QStringLiteral("id"), id}, {QStringLiteral("label"), e.label}};
                break;
            }
        }
    }
    return {{QStringLiteral("groups"), int(groups.size())}, {QStringLiteral("items"), items}, {QStringLiteral("blocked"), blocked}};
}

QString UndoStack::storedStateAfter(const QString &storedId, const QString &currentState, int steps) const
{
    const History h = m_stored.value(storedId);
    return stateAfterOf(steps < 0 ? h.undo : h.redo, currentState, steps);
}

QString UndoStack::storedSettingsAfter(const QString &storedId, int steps) const
{
    const History h = m_stored.value(storedId);
    return settingsAfterOf(steps < 0 ? h.undo : h.redo, steps);
}

bool UndoStack::moveStored(const QString &storedId, int steps)
{
    const auto it = m_stored.find(storedId);
    if (it == m_stored.end()) return false;
    QVector<Entry> &from = steps < 0 ? it->undo : it->redo;
    QVector<Entry> &to = steps < 0 ? it->redo : it->undo;
    const int n = qAbs(steps);
    if (n == 0 || n > from.size()) return false;
    for (int i = 0; i < n; ++i) to.append(from.takeLast());
    trim(to);
    return true;
}

double UndoStack::storedBytes() const
{
    double n = 0;
    const auto add = [&n](const QVector<Entry> &stack) {
        for (const Entry &e : stack)
            n += e.ops.size() + 2.0 * (e.label.size() + e.settingsFrom.size() + e.settingsTo.size() + e.clientName.size());
    };
    add(m_undo);
    add(m_redo);
    for (const History &h : m_stored) { add(h.undo); add(h.redo); }
    return n;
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
    auto applyOps = [&apply](QVector<Entry> &stack) {
        for (Entry &e : stack) {
            QString s = QString::fromUtf8(qUncompress(e.ops));
            const QString was = s;
            apply(s);
            if (s != was) e.ops = qCompress(s.toUtf8());
        }
    };
    applyOps(m_undo);
    applyOps(m_redo);
    for (History &h : m_stored) { applyOps(h.undo); applyOps(h.redo); }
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

QVariantList UndoStack::entriesOf(const QString &storedId) const
{
    const History h = storedId.isEmpty() ? History{m_undo, m_redo} : m_stored.value(storedId);
    QVector<Entry> all = h.undo;
    for (auto it = h.redo.crbegin(); it != h.redo.crend(); ++it) all.append(*it);
    QVariantList out = entriesToVariant(all);
    for (qsizetype i = 0; i < out.size(); ++i) {
        QVariantMap m = out.at(i).toMap();
        m.insert(QStringLiteral("undone"), i >= h.undo.size());
        m.insert(QStringLiteral("group"), all.at(i).group);
        out[i] = m;
    }
    return out;
}

bool UndoStack::saveFile(const QString &path, const QString &storedId, const QString &state) const
{
    History h = storedId.isEmpty() ? History{m_undo, m_redo} : m_stored.value(storedId);
    h.redo.removeIf(isMark);
    h.undo.removeIf(isMaskStep);
    h.redo.removeIf(isMaskStep);
    if (h.undo.isEmpty() && h.redo.isEmpty()) return true;
    const auto list = [](const QVector<Entry> &stack) {
        QJsonArray a;
        for (const Entry &e : stack) {
            QJsonObject o{{QStringLiteral("label"), e.label}, {QStringLiteral("ts"), double(e.ts)},
                          {QStringLiteral("source"), e.source}, {QStringLiteral("ops"), QString::fromLatin1(e.ops.toBase64())}};
            if (!e.clientName.isEmpty()) o.insert(QStringLiteral("clientName"), e.clientName);
            if (!e.settingsFrom.isEmpty()) o.insert(QStringLiteral("settingsFrom"), e.settingsFrom);
            if (!e.settingsTo.isEmpty()) o.insert(QStringLiteral("settingsTo"), e.settingsTo);
            if (!e.group.isEmpty()) o.insert(QStringLiteral("group"), e.group);
            a.append(o);
        }
        return a;
    };
    const QJsonObject o{{QStringLiteral("version"), 1}, {QStringLiteral("state"), fingerprint(state)},
                        {QStringLiteral("undo"), list(h.undo)}, {QStringLiteral("redo"), list(h.redo)}};
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(QJsonDocument(o).toJson(QJsonDocument::Compact)) < 0 || !f.commit()) {
        qWarning() << "undo: history not saved:" << path << f.errorString();
        return false;
    }
    return true;
}

bool UndoStack::loadFile(const QString &path, const QString &storedId, const QString &state)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    if (o.value(QStringLiteral("version")).toInt() != 1 || o.value(QStringLiteral("state")).toString() != fingerprint(state)) {
        qInfo() << "undo: the saved history belongs to another version of the timeline, not used:" << path;
        return false;
    }
    const auto list = [](const QJsonValue &v, QVector<Entry> *out) {
        for (const QJsonValue &x : v.toArray()) {
            const QJsonObject eo = x.toObject();
            Entry e;
            e.ops = QByteArray::fromBase64(eo.value(QStringLiteral("ops")).toString().toLatin1());
            if (!QJsonDocument::fromJson(qUncompress(e.ops)).isObject()) return false;
            e.label = eo.value(QStringLiteral("label")).toString();
            e.ts = qint64(eo.value(QStringLiteral("ts")).toDouble());
            e.source = eo.value(QStringLiteral("source")).toString();
            e.clientName = eo.value(QStringLiteral("clientName")).toString();
            e.settingsFrom = eo.value(QStringLiteral("settingsFrom")).toString();
            e.settingsTo = eo.value(QStringLiteral("settingsTo")).toString();
            e.group = eo.value(QStringLiteral("group")).toString();
            out->append(e);
        }
        return true;
    };
    History h;
    if (!list(o.value(QStringLiteral("undo")), &h.undo) || !list(o.value(QStringLiteral("redo")), &h.redo)) {
        qWarning() << "undo: damaged history file, not used:" << path;
        return false;
    }
    trim(h.undo);
    trim(h.redo);
    if (!storedId.isEmpty()) {
        m_stored.insert(storedId, h);
    } else {
        m_undo = h.undo;
        m_redo = h.redo;
    }
    bump();
    emit stacksChanged();
    return true;
}

QVariantList UndoStack::undoEntries() const { return entriesToVariant(m_undo); }
QVariantList UndoStack::redoEntries() const { return entriesToVariant(m_redo); }

void UndoStack::setAttribution(const QString &source, const QString &clientName)
{
    m_source = (source == QLatin1String("ai")) ? QStringLiteral("ai") : QStringLiteral("user");
    m_client = (m_source == QLatin1String("ai")) ? clientName : QString();
}
