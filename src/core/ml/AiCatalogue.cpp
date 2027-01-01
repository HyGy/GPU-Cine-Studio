#include "AiCatalogue.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>

namespace {
// Ids, versions and file names become folder and file names.
bool isPlainName(const QString &s)
{
    static const QRegularExpression re(QStringLiteral("\\A[A-Za-z0-9][A-Za-z0-9._-]{0,99}\\z"));
    return re.match(s).hasMatch();
}

bool isAllowedUrl(const QString &s, bool localHttp)
{
    const QUrl u(s, QUrl::StrictMode);
    if (!u.isValid() || u.host().isEmpty() || !u.userInfo().isEmpty()) return false;
    return u.scheme() == QLatin1String("https")
           || (localHttp && u.scheme() == QLatin1String("http") && u.host() == QLatin1String("127.0.0.1"));
}

QStringList strings(const QJsonValue &v)
{
    QStringList out;
    for (const QJsonValue &s : v.toArray()) out << s.toString();
    return out;
}

// "" = fine
QString readEntry(const QJsonObject &o, bool isModel, bool localHttp, AiEntry *e)
{
    const auto str = [&o](const char *key) { return o.value(QLatin1String(key)).toString(); };
    e->id = str("id");
    e->name = str("name");
    e->version = str("version");
    e->author = str("author");
    e->homepage = str("homepage");
    e->devices = strings(o.value(QLatin1String("devices")));
    const QJsonObject licence = o.value(QLatin1String("licence")).toObject();
    e->licenceName = licence.value(QLatin1String("name")).toString();
    e->licenceUrl = licence.value(QLatin1String("url")).toString();
    if (!isPlainName(e->id)) return QStringLiteral("bad id \"%1\"").arg(e->id);
    if (!isPlainName(e->version)) return e->id + QStringLiteral(": bad version");
    if (e->name.isEmpty() || e->author.isEmpty() || e->licenceName.isEmpty())
        return e->id + QStringLiteral(": name, author or licence is missing");
    if (!isAllowedUrl(e->homepage, localHttp) || !isAllowedUrl(e->licenceUrl, localHttp))
        return e->id + QStringLiteral(": homepage or licence address is not https");
    if (e->devices.isEmpty()) return e->id + QStringLiteral(": no devices");
    for (const QString &d : e->devices)
        if (d != QLatin1String("cpu") && d != QLatin1String("gpu")) return e->id + QStringLiteral(": unknown device");

    QSet<QString> names;
    for (const QJsonValue &v : o.value(QLatin1String("files")).toArray()) {
        const QJsonObject f = v.toObject();
        AiFile file;
        file.name = f.value(QLatin1String("name")).toString();
        file.url = f.value(QLatin1String("url")).toString();
        file.sha256 = f.value(QLatin1String("sha256")).toString();
        file.size = f.value(QLatin1String("size")).toInteger();
        file.offset = f.value(QLatin1String("offset")).toInteger(-1);
        static const QRegularExpression hash(QStringLiteral("\\A[0-9a-f]{64}\\z"));
        if (!isPlainName(file.name) || names.contains(file.name)
            || file.name == QLatin1String("installed.json") || file.name.endsWith(QLatin1String(".part")))
            return e->id + QStringLiteral(": bad file name \"%1\"").arg(file.name);
        if (!isAllowedUrl(file.url, localHttp)) return e->id + QStringLiteral(": address is not https: ") + file.url;
        if (file.size <= 0) return e->id + QStringLiteral(": size is missing");
        if (!hash.match(file.sha256).hasMatch()) return e->id + QStringLiteral(": bad SHA-256");
        names.insert(file.name);
        e->files.append(file);
    }
    if (e->files.isEmpty()) return e->id + QStringLiteral(": no files");

    if (isModel) {
        e->task = str("task");
        e->summary = str("summary");
        e->attribution = str("attribution");
        e->trainingData = str("trainingData");
        e->runtimes = strings(o.value(QLatin1String("runtimes")));
        e->graph = str("graph");
        e->engine = str("engine");
        e->halves = strings(o.value(QLatin1String("halves")));
        e->videoMemory = o.value(QLatin1String("videoMemory")).toInt();
        const QJsonObject fixed = o.value(QLatin1String("fixed")).toObject();
        for (auto i = fixed.begin(); i != fixed.end(); ++i) {
            if (i.value().toInt() < 1) return e->id + QStringLiteral(": a fixed size is not a number");
            e->fixed.insert(i.key(), i.value().toInt());
        }
        for (const QString &h : std::as_const(e->halves))
            if (!names.contains(h)) return e->id + QStringLiteral(": halves names a file that is not there");
        e->wordTimes = str("wordTimes");
        e->family = str("family");
        e->language = str("language");
        e->languageName = str("languageName");
        e->prompt = str("prompt");
        e->errors = o.value(QLatin1String("errors")).toDouble();
        e->errorsPlain = o.value(QLatin1String("errorsPlain")).toDouble();
        if (!e->engine.isEmpty() && e->engine != QLatin1String("whisper") && e->engine != QLatin1String("tinyasr") && e->engine != QLatin1String("voice")) return e->id + QStringLiteral(": unknown engine");
        if (!e->graph.isEmpty() && (!isPlainName(e->graph) || names.contains(e->graph) || e->graph == QLatin1String("installed.json")))
            return e->id + QStringLiteral(": bad graph name");
        if (e->task.isEmpty() || e->summary.isEmpty() || e->trainingData.isEmpty() || (e->runtimes.isEmpty() && e->engine.isEmpty()))
            return e->id + QStringLiteral(": task, summary, training data or runtimes missing");
    } else {
        e->take = strings(o.value(QLatin1String("take")));
        e->library = str("library");
        e->unpackedSize = o.value(QLatin1String("unpackedSize")).toInteger();
        if (e->take.isEmpty() || !isPlainName(e->library) || e->unpackedSize <= 0)
            return e->id + QStringLiteral(": take, library or unpackedSize is missing");
    }
    return {};
}
}

AiCatalogue AiCatalogue::parse(const QByteArray &json, bool localHttp, QString *error)
{
    AiCatalogue c;
    const auto fail = [error](const QString &why) { if (error) *error = why; return AiCatalogue(); };
    if (error) error->clear();
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
    if (!doc.isObject()) return fail(QStringLiteral("not a JSON object: ") + pe.errorString());
    if (doc.object().value(QLatin1String("schema")).toInt() != 1) return fail(QStringLiteral("unknown schema"));
    QSet<QString> ids;
    for (const bool isModel : {false, true}) {
        const QJsonArray list = doc.object().value(isModel ? QLatin1String("models") : QLatin1String("runtimes")).toArray();
        for (const QJsonValue &v : list) {
            AiEntry e;
            const QString why = readEntry(v.toObject(), isModel, localHttp, &e);
            if (!why.isEmpty()) return fail(why);
            if (ids.contains(e.id)) return fail(e.id + QStringLiteral(": this id is there twice"));
            for (const QString &r : std::as_const(e.runtimes))
                if (!c.runtime(r)) return fail(e.id + QStringLiteral(": unknown runtime ") + r);
            ids.insert(e.id);
            (isModel ? c.models : c.runtimes).append(e);
        }
    }
    return c;
}
