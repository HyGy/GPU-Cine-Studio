#include "ToolRegistry.h"
#include "SchemaCheck.h"

#include <QDebug>

#include <QStringList>
#include <functional>
#include <optional>

namespace {

struct ArgError {
    QString message;
};

// Strict argument readers: a present key of the wrong type is an error,
// never silently coerced.
class Args {
public:
    explicit Args(const QJsonObject &o) : m_o(o) {}

    bool has(const QString &k) const { return m_o.contains(k) && !m_o.value(k).isNull(); }

    QString str(const QString &k, bool required, const QString &def = QString()) const {
        if (!has(k)) { if (required) fail(k + " is required"); return def; }
        if (!m_o.value(k).isString()) fail(k + " must be a string");
        return m_o.value(k).toString();
    }
    QStringList strList(const QString &k, bool required) const {
        if (!has(k)) { if (required) fail(k + " is required"); return {}; }
        if (!m_o.value(k).isArray()) fail(k + " must be an array of strings");
        QStringList out;
        for (const QJsonValue &v : m_o.value(k).toArray()) {
            if (!v.isString()) fail(k + " must be an array of strings");
            out << v.toString();
        }
        return out;
    }
    std::optional<bool> optBool(const QString &k) const {
        if (!has(k)) return std::nullopt;
        if (!m_o.value(k).isBool()) fail(k + " must be true or false");
        return m_o.value(k).toBool();
    }
    bool boolean(const QString &k, bool def) const { return optBool(k).value_or(def); }
    double number(const QString &k, bool required, double def = 0) const {
        if (!has(k)) { if (required) fail(k + " is required"); return def; }
        if (!m_o.value(k).isDouble()) fail(k + " must be a number");
        return m_o.value(k).toDouble();
    }
    QJsonObject object(const QString &k, bool required) const {
        if (!has(k)) { if (required) fail(k + " is required"); return {}; }
        if (!m_o.value(k).isObject()) fail(k + " must be an object");
        return m_o.value(k).toObject();
    }
    QJsonArray array(const QString &k, bool required) const {
        if (!has(k)) { if (required) fail(k + " is required"); return {}; }
        if (!m_o.value(k).isArray()) fail(k + " must be an array");
        return m_o.value(k).toArray();
    }
    QJsonValue value(const QString &k) const { return m_o.value(k); }

private:
    [[noreturn]] static void fail(const QString &m) { throw ArgError{m}; }
    QJsonObject m_o;
};

using Handler = std::function<QJsonObject(EditCommands *, const Args &, const EditContext &)>;

struct Tool {
    const char *name;
    const char *description;
    const char *required;   // comma-separated required args (schema hint)
    Handler handler;
};

const QList<Tool> &tools()
{
    static const QList<Tool> t = {
        {"set_clip_effects", "Replace a clip's whole effect stack: clipId, effects [{id?, type, name?, enabled?, params}], label?",
         "clipId,effects",
         [](EditCommands *e, const Args &a, const EditContext &c) {
             return e->setClipEffects(a.str("clipId", true), a.array("effects", true), a.str("label", false), c);
         }},
        {"add_effect", "Append an effect to clips: clipIds, effect {type, name?, mediaType? video|audio, params?}",
         "clipIds,effect",
         [](EditCommands *e, const Args &a, const EditContext &c) {
             return e->addEffect(a.strList("clipIds", true), a.object("effect", true), c);
         }},
        {"set_effect_params", "Merge params into one effect: clipId, effectId, params {...}, label?",
         "clipId,effectId,params",
         [](EditCommands *e, const Args &a, const EditContext &c) {
             return e->setEffectParams(a.str("clipId", true), a.str("effectId", true),
                                       a.object("params", true), a.str("label", false), c);
         }},
        {"set_effect_enabled", "Enable/disable one effect: clipId, effectId, enabled",
         "clipId,effectId,enabled",
         [](EditCommands *e, const Args &a, const EditContext &c) {
             if (!a.has("enabled")) throw ArgError{QStringLiteral("enabled is required")};
             return e->setEffectEnabled(a.str("clipId", true), a.str("effectId", true), a.boolean("enabled", true), c);
         }},
        {"remove_effect", "Remove one effect: clipId, effectId",
         "clipId,effectId",
         [](EditCommands *e, const Args &a, const EditContext &c) {
             return e->removeEffect(a.str("clipId", true), a.str("effectId", true), c);
         }},
        {"delete_clips", "Delete clips (and their linked partners): clipIds, ripple? (default: toolbar mode), rippleAllTracks?",
         "clipIds",
         [](EditCommands *e, const Args &a, const EditContext &c) {
             return e->deleteClips(a.strList("clipIds", true), a.optBool("ripple"), a.optBool("rippleAllTracks"), c);
         }},
        {"split_clips", "Split at at_s (default: playhead), exactly one of clipIds | trackId | allTracks",
         "",
         [](EditCommands *e, const Args &a, const EditContext &c) {
             return e->splitClips(a.number("at_s", false, -1), a.strList("clipIds", false),
                                  a.str("trackId", false), a.boolean("allTracks", false), c);
         }},
        {"trim_to_playhead", "Q/W: trim the clip(s) under the playhead: side start|end (active track or Split All mode)",
         "side",
         [](EditCommands *e, const Args &a, const EditContext &c) {
             return e->trimToPlayhead(a.str("side", true), c);
         }},
        {"add_track", "Add a track: type video|audio|av, name?",
         "type",
         [](EditCommands *e, const Args &a, const EditContext &c) {
             return e->addTrack(a.str("type", true), a.str("name", false), c);
         }},
        {"delete_tracks", "Delete tracks and their clips: trackIds, includeLinked? (default true)",
         "trackIds",
         [](EditCommands *e, const Args &a, const EditContext &c) {
             return e->deleteTracks(a.strList("trackIds", true), a.boolean("includeLinked", true), c);
         }},
        {"set_track", "Set ONE track property: trackId + one of volume (0..4), pan (-1..1), muted, solo, hidden",
         "trackId",
         [](EditCommands *e, const Args &a, const EditContext &c) {
             static const QStringList props = {"volume", "pan", "muted", "solo", "hidden"};
             QString prop;
             for (const QString &p : props) {
                 if (!a.has(p)) continue;
                 if (!prop.isEmpty())
                     throw ArgError{QStringLiteral("set_track takes exactly one property per call")};
                 prop = p;
             }
             if (prop.isEmpty())
                 throw ArgError{QStringLiteral("one of volume, pan, muted, solo, hidden is required")};
             return e->setTrackProperty(a.str("trackId", true), prop, a.value(prop), c);
         }},
        {"undo", "Undo the last edit: expectLabel? (conflict when the step has another label)",
         "",
         [](EditCommands *e, const Args &a, const EditContext &c) {
             return e->undo(a.str("expectLabel", false), c);
         }},
        {"redo", "Redo: expectLabel?",
         "",
         [](EditCommands *e, const Args &a, const EditContext &c) {
             return e->redo(a.str("expectLabel", false), c);
         }},
    };
    return t;
}

// MCP annotation hints of the edit tools (plan section 3).
bool isDestructive(const QString &n)
{
    static const QStringList d = {"set_clip_effects", "remove_effect", "delete_clips",
                                  "trim_to_playhead", "delete_tracks"};
    return d.contains(n);
}

bool isIdempotent(const QString &n)
{
    static const QStringList i = {"set_effect_params", "set_effect_enabled", "set_track"};
    return i.contains(n);
}

} // namespace

ToolRegistry::ToolRegistry(EditCommands *edit)
    : m_edit(edit)
{
}

void ToolRegistry::registerReadTool(const QJsonObject &spec, ReadHandler handler)
{
    QJsonObject s = spec;
    QJsonObject ann = s.value(QStringLiteral("annotations")).toObject();
    ann.insert(QStringLiteral("readOnlyHint"), true);
    if (!ann.contains(QStringLiteral("destructiveHint"))) ann.insert(QStringLiteral("destructiveHint"), false);
    if (!ann.contains(QStringLiteral("openWorldHint"))) ann.insert(QStringLiteral("openWorldHint"), false);
    s.insert(QStringLiteral("annotations"), ann);
    const QString name = s.value(QStringLiteral("name")).toString();
    for (const char *k : {"inputSchema", "outputSchema"}) {
        if (!s.contains(QLatin1String(k))) continue;
        const QString e = SchemaCheck::checkSubset(s.value(QLatin1String(k)).toObject());
        if (!e.isEmpty()) qWarning().noquote() << "ToolRegistry:" << name << k << "outside the schema subset:" << e;
    }
    for (ReadTool &t : m_readTools) {
        if (t.spec.value(QStringLiteral("name")).toString() == name) {
            t = ReadTool{s, std::move(handler)};
            return;
        }
    }
    m_readTools.append(ReadTool{s, std::move(handler)});
}

bool ToolRegistry::has(const QString &name) const
{
    for (const ReadTool &t : m_readTools)
        if (t.spec.value(QStringLiteral("name")).toString() == name) return true;
    for (const Tool &t : tools())
        if (name == QLatin1String(t.name)) return true;
    return false;
}

bool ToolRegistry::isReadOnly(const QString &name) const
{
    for (const ReadTool &t : m_readTools)
        if (t.spec.value(QStringLiteral("name")).toString() == name) return true;
    return false;
}

QJsonObject ToolRegistry::call(const QString &name, const QJsonObject &args, const EditContext &ctx)
{
    for (const ReadTool &t : m_readTools) {
        if (t.spec.value(QStringLiteral("name")).toString() != name) continue;
        // Strict arguments from the tool's inputSchema (unknown keys, types,
        // enum, min/max) before the handler sees them.
        const QString err = SchemaCheck::validate(t.spec.value(QStringLiteral("inputSchema")).toObject(), args);
        if (!err.isEmpty()) return EditCommands::error(QStringLiteral("invalid_argument"), err);
        return t.handler(args);
    }
    for (const Tool &t : tools()) {
        if (name != QLatin1String(t.name)) continue;
        if (!m_edit)
            return EditCommands::error(QStringLiteral("no_project"), QStringLiteral("Editing is not available."));
        try {
            Args a(args);
            if (a.has(QStringLiteral("expectedRevision"))) {
                const double expected = a.number(QStringLiteral("expectedRevision"), true);
                const qint64 actual = m_edit->revision();
                if (qint64(expected) != actual) {
                    return EditCommands::error(
                        QStringLiteral("conflict"),
                        QStringLiteral("The timeline changed (revision %1, expected %2).").arg(actual).arg(qint64(expected)),
                        QJsonObject{{QStringLiteral("expected"), expected}, {QStringLiteral("actual"), double(actual)}});
                }
            }
            return t.handler(m_edit, a, ctx);
        } catch (const ArgError &e) {
            return EditCommands::error(QStringLiteral("invalid_argument"), e.message);
        }
    }
    return EditCommands::error(QStringLiteral("not_found"), QStringLiteral("Unknown tool %1").arg(name));
}

QJsonArray ToolRegistry::list(bool readOnlyMode) const
{
    QJsonArray out;
    for (const ReadTool &t : m_readTools) out.append(t.spec);
    if (readOnlyMode) return out;
    for (const Tool &t : tools()) {
        const QString name = QString::fromLatin1(t.name);
        QJsonArray required;
        for (const QString &r : QString::fromLatin1(t.required).split(',', Qt::SkipEmptyParts)) required.append(r);
        out.append(QJsonObject{
            {QStringLiteral("name"), name},
            {QStringLiteral("description"), QString::fromLatin1(t.description)
                 + QStringLiteral(". Optional expectedRevision (number): fails with conflict when the timeline revision differs.")},
            {QStringLiteral("inputSchema"), QJsonObject{{QStringLiteral("type"), QStringLiteral("object")},
                                                         {QStringLiteral("properties"), QJsonObject{}},
                                                         {QStringLiteral("required"), required}}},
            {QStringLiteral("annotations"), QJsonObject{{QStringLiteral("readOnlyHint"), false},
                                                        {QStringLiteral("destructiveHint"), isDestructive(name)},
                                                        {QStringLiteral("idempotentHint"), isIdempotent(name)},
                                                        {QStringLiteral("openWorldHint"), false}}},
        });
    }
    return out;
}
