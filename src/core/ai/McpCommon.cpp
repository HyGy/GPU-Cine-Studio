#include "McpCommon.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QStandardPaths>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <csignal>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace Mcp {

// ---------------------------------------------------------------- paths

QString runtimeDir()
{
    const QString overrideDir = qEnvironmentVariable("GCS_MCP_RUNTIME_DIR");
    if (!overrideDir.isEmpty()) return QDir::cleanPath(overrideDir);
    QString base = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (base.isEmpty()) base = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (base.isEmpty()) return QString();
    return QDir::cleanPath(base + QStringLiteral("/gpu-cine-studio"));
}

QString socketPathFor(const QString &dir, qint64 pid)
{
    return dir + QLatin1Char('/') + QString::number(pid) + QStringLiteral(".sock");
}

QString discoveryPathFor(const QString &dir, qint64 pid)
{
    return dir + QLatin1Char('/') + QString::number(pid) + QStringLiteral(".json");
}

bool socketPathFits(const QString &path)
{
    return QFile::encodeName(path).size() + 1 <= kSunPathMax;
}

static bool verifyDir(const QString &dir, QString *error)
{
    struct stat st;
    const QByteArray p = QFile::encodeName(dir);
    if (::lstat(p.constData(), &st) != 0) {
        if (error) *error = QStringLiteral("%1: %2").arg(dir, QString::fromLocal8Bit(strerror(errno)));
        return false;
    }
    if (S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) {
        if (error) *error = QStringLiteral("%1 is not a directory (symlinks are refused)").arg(dir);
        return false;
    }
    if (st.st_uid != ::getuid()) {
        if (error) *error = QStringLiteral("%1 is owned by uid %2, not by us").arg(dir).arg(st.st_uid);
        return false;
    }
    if (st.st_mode & 077) {
        if (error) *error = QStringLiteral("%1 has mode %2, expected 0700").arg(dir).arg(st.st_mode & 0777, 4, 8, QLatin1Char('0'));
        return false;
    }
    return true;
}

bool ensureRuntimeDir(const QString &dir, QString *error)
{
    if (dir.isEmpty()) {
        if (error) *error = QStringLiteral("no runtime directory (XDG_RUNTIME_DIR unset)");
        return false;
    }
    const QByteArray p = QFile::encodeName(dir);
    struct stat st;
    if (::lstat(p.constData(), &st) != 0) {
        if (errno != ENOENT) {
            if (error) *error = QStringLiteral("%1: %2").arg(dir, QString::fromLocal8Bit(strerror(errno)));
            return false;
        }
        // Parent must exist (XDG_RUNTIME_DIR itself); only the last level is ours.
        if (::mkdir(p.constData(), 0700) != 0 && errno != EEXIST) {
            if (error) *error = QStringLiteral("cannot create %1: %2").arg(dir, QString::fromLocal8Bit(strerror(errno)));
            return false;
        }
    }
    return verifyDir(dir, error);
}

bool checkRuntimeDir(const QString &dir, QString *error)
{
    if (dir.isEmpty()) {
        if (error) *error = QStringLiteral("no runtime directory (XDG_RUNTIME_DIR unset)");
        return false;
    }
    return verifyDir(dir, error);
}

bool writeFileAtomic(const QString &path, const QByteArray &data, QString *error)
{
    const QString tmp = path + QStringLiteral(".tmp");
    const QByteArray tp = QFile::encodeName(tmp);
    ::unlink(tp.constData());
    const int fd = ::open(tp.constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        if (error) *error = QStringLiteral("cannot write %1: %2").arg(tmp, QString::fromLocal8Bit(strerror(errno)));
        return false;
    }
    qsizetype off = 0;
    while (off < data.size()) {
        const ssize_t n = ::write(fd, data.constData() + off, size_t(data.size() - off));
        if (n < 0) {
            if (errno == EINTR) continue;
            if (error) *error = QStringLiteral("write %1: %2").arg(tmp, QString::fromLocal8Bit(strerror(errno)));
            ::close(fd);
            ::unlink(tp.constData());
            return false;
        }
        off += n;
    }
    ::fchmod(fd, 0600);
    ::close(fd);
    if (::rename(tp.constData(), QFile::encodeName(path).constData()) != 0) {
        if (error) *error = QStringLiteral("rename to %1: %2").arg(path, QString::fromLocal8Bit(strerror(errno)));
        ::unlink(tp.constData());
        return false;
    }
    return true;
}

int fileMode(const QString &path)
{
    struct stat st;
    if (::lstat(QFile::encodeName(path).constData(), &st) != 0) return -1;
    return int(st.st_mode & 0777);
}

// ---------------------------------------------------------------- processes

qint64 procStartTime(qint64 pid)
{
    if (pid <= 0) return -1;
    QFile f(QStringLiteral("/proc/%1/stat").arg(pid));
    if (!f.open(QIODevice::ReadOnly)) return -1;
    const QByteArray s = f.readAll();
    // comm (field 2) may contain spaces and ')': fields after the LAST ')'.
    const int close = s.lastIndexOf(')');
    if (close < 0) return -1;
    const QList<QByteArray> rest = s.mid(close + 2).split(' ');
    // rest[0] is field 3 (state) -> field 22 is rest[19].
    if (rest.size() < 20) return -1;
    bool ok = false;
    const qint64 v = rest.at(19).toLongLong(&ok);
    return ok ? v : -1;
}

QString procExeName(qint64 pid)
{
    if (pid <= 0) return QString();
    char buf[4096];
    const QByteArray link = QStringLiteral("/proc/%1/exe").arg(pid).toLatin1();
    const ssize_t n = ::readlink(link.constData(), buf, sizeof(buf) - 1);
    if (n > 0) {
        QString target = QFile::decodeName(QByteArray(buf, int(n)));
        if (target.endsWith(QLatin1String(" (deleted)"))) target.chop(10);
        return QFileInfo(target).fileName();
    }
    QFile comm(QStringLiteral("/proc/%1/comm").arg(pid));
    if (!comm.open(QIODevice::ReadOnly)) return QString();
    return QString::fromLocal8Bit(comm.readAll()).trimmed();
}

bool pidAlive(qint64 pid)
{
    if (pid <= 0) return false;
    return ::kill(pid_t(pid), 0) == 0;
}

bool isLiveInstance(qint64 pid, qint64 startTime, const QString &exeName)
{
    if (!pidAlive(pid)) return false;
    if (startTime > 0 && procStartTime(pid) != startTime) return false;
    return procExeName(pid) == exeName;
}

// ---------------------------------------------------------------- discovery

std::optional<InstanceInfo> readDiscovery(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return std::nullopt;
    if (f.size() > 64 * 1024) return std::nullopt;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) return std::nullopt;
    const QJsonObject o = doc.object();
    InstanceInfo i;
    i.raw = o;
    i.pid = qint64(o.value(QStringLiteral("pid")).toDouble());
    i.startTime = qint64(o.value(QStringLiteral("startTime")).toDouble(-1));
    i.instanceId = o.value(QStringLiteral("instanceId")).toString();
    i.appVersion = o.value(QStringLiteral("appVersion")).toString();
    i.socket = o.value(QStringLiteral("socket")).toString();
    i.lastActiveMs = qint64(o.value(QStringLiteral("lastActiveMs")).toDouble());
    i.projectName = o.value(QStringLiteral("projectName")).toString();
    i.projectPath = o.value(QStringLiteral("projectPath")).toString();
    i.windowTitle = o.value(QStringLiteral("windowTitle")).toString();
    i.readOnly = o.value(QStringLiteral("readOnly")).toBool();
    if (i.pid <= 0) return std::nullopt;
    return i;
}

QJsonObject discoveryJson(const InstanceInfo &i)
{
    return QJsonObject{
        {QStringLiteral("pid"), double(i.pid)},
        {QStringLiteral("startTime"), double(i.startTime)},
        {QStringLiteral("instanceId"), i.instanceId},
        {QStringLiteral("appVersion"), i.appVersion},
        {QStringLiteral("socket"), i.socket},
        {QStringLiteral("lastActiveMs"), double(i.lastActiveMs)},
        {QStringLiteral("projectName"), i.projectName},
        {QStringLiteral("projectPath"), i.projectPath},
        {QStringLiteral("windowTitle"), i.windowTitle},
        {QStringLiteral("readOnly"), i.readOnly},
    };
}

// <digits>.json / <digits>.sock -> pid, else 0.
static qint64 pidFromName(const QString &name, QString *suffix)
{
    const int dot = name.lastIndexOf(QLatin1Char('.'));
    if (dot <= 0) return 0;
    const QString ext = name.mid(dot + 1);
    if (ext != QLatin1String("json") && ext != QLatin1String("sock")) return 0;
    bool ok = false;
    const qint64 pid = name.left(dot).toLongLong(&ok);
    if (!ok || pid <= 0) return 0;
    if (suffix) *suffix = ext;
    return pid;
}

QList<InstanceInfo> liveInstances(const QString &dir, qint64 excludePid, const QString &exeName)
{
    QList<InstanceInfo> out;
    if (dir.isEmpty()) return out;
    const QStringList names = QDir(dir).entryList({QStringLiteral("*.json")}, QDir::Files | QDir::System);
    for (const QString &n : names) {
        QString ext;
        const qint64 pid = pidFromName(n, &ext);
        if (!pid || pid == excludePid) continue;
        auto info = readDiscovery(dir + QLatin1Char('/') + n);
        if (!info || info->pid != pid) continue;
        if (!isLiveInstance(pid, info->startTime, exeName)) continue;
        out.append(*info);
    }
    std::stable_sort(out.begin(), out.end(), [](const InstanceInfo &a, const InstanceInfo &b) {
        return a.lastActiveMs > b.lastActiveMs;
    });
    return out;
}

QStringList cleanupStale(const QString &dir, qint64 ownPid, const QString &exeName)
{
    QStringList removed;
    if (dir.isEmpty()) return removed;
    QDir d(dir);
    const QStringList names = d.entryList(QDir::Files | QDir::System | QDir::Hidden);
    QHash<qint64, bool> staleByPid;
    for (const QString &n : names) {
        QString ext;
        const qint64 pid = pidFromName(n, &ext);
        if (!pid || pid == ownPid) continue;
        if (!staleByPid.contains(pid)) {
            qint64 startTime = -1;
            const QString jsonPath = discoveryPathFor(dir, pid);
            if (QFileInfo::exists(jsonPath)) {
                auto info = readDiscovery(jsonPath);
                // An unreadable/corrupt json of a live gpu-cine-studio pid is
                // left alone (it may be mid-rename); the exe check still runs.
                if (info) startTime = info->startTime;
            }
            staleByPid.insert(pid, !isLiveInstance(pid, startTime, exeName));
        }
        if (staleByPid.value(pid) && d.remove(n)) removed << n;
    }
    // Leftover temp files of dead writers (<pid>.json.tmp).
    for (const QString &n : names) {
        if (!n.endsWith(QLatin1String(".json.tmp"))) continue;
        bool ok = false;
        const qint64 pid = n.left(n.indexOf(QLatin1Char('.'))).toLongLong(&ok);
        if (ok && pid != ownPid && !pidAlive(pid) && d.remove(n)) removed << n;
    }
    return removed;
}

// ---------------------------------------------------------------- protocol

const QStringList &supportedVersions()
{
    static const QStringList v = {QStringLiteral("2025-11-25"), QStringLiteral("2025-06-18"),
                                  QStringLiteral("2025-03-26")};
    return v;
}

QString negotiateVersion(const QString &requested)
{
    if (supportedVersions().contains(requested)) return requested;
    return QStringLiteral("2025-06-18");
}

bool hasStructuredContent(const QString &version)
{
    // ISO dates compare lexically.
    return version >= QLatin1String("2025-06-18");
}

QJsonObject response(const QJsonValue &id, const QJsonObject &result)
{
    return QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("id"), id},
                       {QStringLiteral("result"), result}};
}

QJsonObject errorResponse(const QJsonValue &id, int code, const QString &message, const QJsonValue &data)
{
    QJsonObject e{{QStringLiteral("code"), code}, {QStringLiteral("message"), message}};
    if (!data.isUndefined()) e.insert(QStringLiteral("data"), data);
    return QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                       {QStringLiteral("id"), id.isUndefined() ? QJsonValue(QJsonValue::Null) : id},
                       {QStringLiteral("error"), e}};
}

QJsonObject notification(const QString &method, const QJsonObject &params)
{
    QJsonObject o{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("method"), method}};
    if (!params.isEmpty()) o.insert(QStringLiteral("params"), params);
    return o;
}

QByteArray encode(const QJsonObject &msg)
{
    return QJsonDocument(msg).toJson(QJsonDocument::Compact) + '\n';
}

QString idKey(const QJsonValue &id)
{
    if (id.isString()) return QStringLiteral("s:") + id.toString();
    if (id.isDouble()) return QStringLiteral("n:") + QString::number(id.toDouble(), 'g', 17);
    return QString();
}

QJsonObject toolResult(const QJsonObject &structured, bool isError, const QString &version,
                       const QJsonArray &extraContent)
{
    QJsonArray content{QJsonObject{
        {QStringLiteral("type"), QStringLiteral("text")},
        {QStringLiteral("text"), QString::fromUtf8(QJsonDocument(structured).toJson(QJsonDocument::Compact))}}};
    for (const QJsonValue &v : extraContent) content.append(v);
    QJsonObject r{{QStringLiteral("content"), content}, {QStringLiteral("isError"), isError}};
    if (!isError && hasStructuredContent(version)) r.insert(QStringLiteral("structuredContent"), structured);
    return r;
}

QJsonObject toolError(const QString &code, const QString &message, const QJsonObject &details,
                      const QJsonObject &instance)
{
    QJsonObject e{{QStringLiteral("code"), code}, {QStringLiteral("message"), message}};
    if (!details.isEmpty()) e.insert(QStringLiteral("details"), details);
    QJsonObject o{{QStringLiteral("error"), e}};
    if (!instance.isEmpty()) o.insert(QStringLiteral("instance"), instance);
    return o;
}

QJsonArray shapeToolList(const QJsonArray &tools, const QString &version)
{
    if (hasStructuredContent(version)) return tools;
    QJsonArray out;
    for (const QJsonValue &v : tools) {
        QJsonObject t = v.toObject();
        t.remove(QStringLiteral("title"));
        t.remove(QStringLiteral("outputSchema"));
        out.append(t);
    }
    return out;
}

QJsonObject getStatusToolSpec()
{
    // Raw JSON so the schema reads like the schema files in
    // src/core/ai/schemas/ (the relay, which has no app resources, needs
    // this one too). The output is the app's result when a window is
    // reachable, or the relay's {appReachable:false, reason, ...}.
    static const QJsonObject spec = QJsonDocument::fromJson(R"JSON({
  "name": "get_status",
  "title": "App status",
  "description": "Status of the GPU Cine Studio window this client controls: app version and pid, whether a project is open (and has unsaved changes), workspace, the user's clip selection (and on the Colour workspace the graded clip and selected node), playback position (seconds + timecode), timeline revision, busy reason, preview/decoder mode, AI control state (paused, read-only, clients), and the other running windows (pid, project; start the client with `gpu-cine-studio --mcp --pid N` to work on one of those). Always callable, also while the user has paused AI control (paused:true) and when no window is reachable (appReachable:false).",
  "inputSchema": {"type": "object", "properties": {}, "additionalProperties": false},
  "outputSchema": {
    "type": "object",
    "additionalProperties": true,
    "required": ["appReachable"],
    "properties": {
      "appReachable": {"type": "boolean"},
      "reason": {"type": "string", "description": "Why no window is reachable (relay only)."},
      "paused": {"type": "boolean", "description": "The user paused AI control of this window: every other tool returns error `paused` until notifications/tools/list_changed."},
      "app": {"type": "object", "additionalProperties": true, "properties": {
        "name": {"type": "string"}, "version": {"type": "string"}, "pid": {"type": "integer"},
        "gstreamer": {"type": "string"}, "qt": {"type": "string"}}},
      "approval": {"type": "string", "enum": ["pending", "allowed", "not_required"]},
      "aiControl": {"type": "object", "additionalProperties": true, "properties": {
        "readOnly": {"type": "boolean"}, "paused": {"type": "boolean"},
        "clients": {"type": "array", "items": {"type": "string"}}}},
      "project": {"type": "object", "additionalProperties": true, "properties": {
        "open": {"type": "boolean"}, "name": {"type": "string"}, "path": {"type": "string"},
        "unsaved": {"type": "boolean"}}},
      "workspace": {"type": "string"},
      "selection": {"type": "object", "additionalProperties": true, "description": "The user's timeline selection: clipId (the current clip, '' = none) and clipIds (all selected clips).", "properties": {
        "clipId": {"type": "string"}, "clipIds": {"type": "array", "items": {"type": "string"}}}},
      "colour": {"type": ["object", "null"], "additionalProperties": true, "description": "Only on the Colour workspace (else null): clipId = the clip being graded (its grade: get_clip / set_clip_grade; the frame on screen is the playhead, see playback and preview_frame), nodeId = the node selected in the node editor ('' = none; this is the selected-node id, not named selectedNodeId).", "properties": {
        "clipId": {"type": "string"}, "nodeId": {"type": "string"}}},
      "busy": {"type": "object", "additionalProperties": true, "properties": {
        "reason": {"type": ["string", "null"]}}},
      "playback": {"type": "object", "additionalProperties": true, "properties": {
        "playing": {"type": "boolean"}, "position_s": {"type": "number", "description": "Playhead, seconds from the timeline start."},
        "position_tc": {"type": "string", "description": "Playhead as HH:MM:SS:FF (non-drop) at the project fps."},
        "positionFrame": {"type": "integer"},
        "fps": {"type": "number", "description": "The PROJECT frame rate every *_tc / *_frame value uses (e.g. 24, 25, 29.97002997)."},
        "fpsText": {"type": "string"},
        "activeTrackId": {"type": "string", "description": "The track trim_to_playhead acts on (unless splitAllTracksMode)."},
        "splitAllTracksMode": {"type": "boolean", "description": "Split All mode: trim_to_playhead acts on every track."}}},
      "revision": {"type": "integer"},
      "mode": {"type": "object", "additionalProperties": true, "properties": {
        "glTimeline": {"type": "boolean"}, "decoder": {"type": "string"}, "cpuOnly": {"type": "boolean"}}},
      "preview": {"type": "object", "additionalProperties": true, "properties": {
        "available": {"type": "boolean"}, "minimized": {"type": "boolean"}}},
      "otherInstances": {"type": "array", "items": {"type": "object", "additionalProperties": true, "properties": {
        "pid": {"type": "integer"}, "projectName": {"type": "string"}, "lastActive": {"type": "string"}}}},
      "runningInstances": {"type": "array", "items": {"type": "object", "additionalProperties": true}},
      "hint": {"type": "string"},
      "message": {"type": "string"}
    }
  },
  "annotations": {"readOnlyHint": true, "destructiveHint": false, "idempotentHint": true, "openWorldHint": false}
})JSON").object();
    return spec;
}

QString oneLine(const QString &text, int max)
{
    QString out;
    for (const QChar c : text) {
        if (c.isPrint()) out.append(c);
        else if (c.isSpace()) out.append(QLatin1Char(' '));
    }
    return out.simplified().left(max);
}

QString sanitizeClientName(const QString &name)
{
    const QString out = oneLine(name, 40);
    return out.isEmpty() ? QStringLiteral("MCP client") : out;
}

bool LineReader::next(QByteArray *line)
{
    for (;;) {
        const qsizetype nl = m_buf.indexOf('\n');
        if (nl < 0) return false;
        if (nl > m_max) { m_overflow = true; m_buf.clear(); return false; }
        QByteArray l = m_buf.left(nl).trimmed();
        m_buf.remove(0, nl + 1);
        if (l.isEmpty()) continue;
        *line = l;
        return true;
    }
}

} // namespace Mcp
