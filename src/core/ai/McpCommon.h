#ifndef MCPCOMMON_H
#define MCPCOMMON_H

// Shared MCP plumbing (MCP phase 2): runtime-dir / discovery-file handling,
// stale-instance detection, protocol version negotiation, JSON-RPC message
// helpers and the newline framing. Qt Core only - this file is used by the
// app's in-process server AND by the `gpu-cine-studio --mcp` stdio relay,
// which must never touch GUI, GL, GStreamer or QSettings.
//
// Layout: <rt> = $GCS_MCP_RUNTIME_DIR, else $XDG_RUNTIME_DIR/gpu-cine-studio,
// else QStandardPaths::RuntimeLocation + /gpu-cine-studio. Per instance:
// <rt>/<pid>.sock (0600) and <rt>/<pid>.json (0600, written atomically).

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QStringList>
#include <optional>

namespace Mcp {

// Name the stale check expects for /proc/<pid>/exe (basename) or, when the
// exe link is unreadable, /proc/<pid>/comm.
inline constexpr const char *kExeName = "gpu-cine-studio";
// sockaddr_un.sun_path on Linux (incl. the terminating NUL).
inline constexpr int kSunPathMax = 108;
inline constexpr int kMaxSessions = 4;
inline constexpr qsizetype kMaxInboundLine = 4 * 1024 * 1024;
inline constexpr qint64 kMaxOutboundPending = 64LL * 1024 * 1024;

// ---------------------------------------------------------------- paths
QString runtimeDir();
QString socketPathFor(const QString &dir, qint64 pid);
QString discoveryPathFor(const QString &dir, qint64 pid);
// strlen(path) + NUL must fit sun_path; the app refuses (no truncation).
bool socketPathFits(const QString &path);

// Creates <dir> with 0700 when missing, then verifies it: a real directory
// (lstat, no symlink), owned by getuid(), no group/other permission bits.
bool ensureRuntimeDir(const QString &dir, QString *error);
// Same checks without creating anything (relay side).
bool checkRuntimeDir(const QString &dir, QString *error);

// Writes temp file (0600) + fsync-free rename: readers never see a partial
// file. False + *error on failure.
bool writeFileAtomic(const QString &path, const QByteArray &data, QString *error);
// st_mode & 0777 of path (lstat), -1 if missing.
int fileMode(const QString &path);

// ---------------------------------------------------------------- processes
// Field 22 (starttime, clock ticks since boot) of /proc/<pid>/stat, -1 if
// the process does not exist / is unreadable.
qint64 procStartTime(qint64 pid);
// Basename of /proc/<pid>/exe (" (deleted)" suffix stripped - a rebuilt
// binary of a running instance); falls back to /proc/<pid>/comm when the link
// is unreadable. Empty when the process is gone.
QString procExeName(qint64 pid);
// kill(pid, 0) == 0 (a pid of another user, EPERM, counts as NOT alive for
// us: our runtime dir is 0700 and only our own processes write into it).
bool pidAlive(qint64 pid);
// The instance that wrote <pid>.json / <pid>.sock is still running:
// pidAlive && (startTime <= 0 || procStartTime(pid) == startTime) &&
// procExeName(pid) == kExeName.
bool isLiveInstance(qint64 pid, qint64 startTime, const QString &exeName = QLatin1String(kExeName));

// ---------------------------------------------------------------- discovery
struct InstanceInfo {
    qint64 pid = 0;
    qint64 startTime = -1;
    QString instanceId;
    QString appVersion;
    QString socket;
    qint64 lastActiveMs = 0;
    QString projectName;
    QString projectPath;
    QString windowTitle;
    bool readOnly = false;
    QJsonObject raw;
};
std::optional<InstanceInfo> readDiscovery(const QString &path);
QJsonObject discoveryJson(const InstanceInfo &info);
// Live instances (isLiveInstance) with a readable <pid>.json, newest
// lastActiveMs first; excludePid skipped. Never modifies the directory.
QList<InstanceInfo> liveInstances(const QString &dir, qint64 excludePid = 0,
                                  const QString &exeName = QLatin1String(kExeName));
// Removes <n>.sock / <n>.json (n != ownPid) whose writer is gone: dead pid,
// pid reused (json startTime != /proc/n/stat), or not a gpu-cine-studio
// process. Files of live instances are never touched. Returns the removed
// file names.
// exeName: tests only.
QStringList cleanupStale(const QString &dir, qint64 ownPid, const QString &exeName = QLatin1String(kExeName));

// ---------------------------------------------------------------- protocol
const QStringList &supportedVersions();     // newest first
QString negotiateVersion(const QString &requested);
// Protocol >= 2025-06-18: title, outputSchema, structuredContent.
bool hasStructuredContent(const QString &version);

QJsonObject response(const QJsonValue &id, const QJsonObject &result);
QJsonObject errorResponse(const QJsonValue &id, int code, const QString &message,
                          const QJsonValue &data = QJsonValue::Undefined);
QJsonObject notification(const QString &method, const QJsonObject &params = {});
QByteArray encode(const QJsonObject &msg);   // compact JSON + '\n'
// Stable map key for a JSON-RPC id (string vs number distinguished).
QString idKey(const QJsonValue &id);

// MCP tool-call result: success -> text = compact structured (+ structured-
// Content when the version has it); error -> isError, text only.
QJsonObject toolResult(const QJsonObject &structured, bool isError, const QString &version,
                       const QJsonArray &extraContent = {});
// {error:{code,message[,details]}[, instance]} for isError results.
QJsonObject toolError(const QString &code, const QString &message,
                      const QJsonObject &details = {}, const QJsonObject &instance = {});
// Strips fields the negotiated version does not know (title, outputSchema).
QJsonArray shapeToolList(const QJsonArray &tools, const QString &version);

// get_status tool definition, shared by the app and the relay's detached mode.
QJsonObject getStatusToolSpec();
// Sanitised clientInfo.name: printable, trimmed, max 40 chars.
QString sanitizeClientName(const QString &name);
// Text of a client for the UI: one line, printable, at most `max` characters.
QString oneLine(const QString &text, int max);

// Newline-delimited JSON framing with a line-length cap.
class LineReader {
public:
    explicit LineReader(qsizetype maxLine = kMaxInboundLine) : m_max(maxLine) {}
    void append(const QByteArray &data) { m_buf.append(data); }
    // Next non-empty line (without '\n', trimmed); false when none complete.
    bool next(QByteArray *line);
    // An unterminated line grew beyond maxLine.
    bool overflow() const { return m_overflow || (m_buf.size() > m_max && m_buf.indexOf('\n') < 0); }
    void clear() { m_buf.clear(); }

private:
    QByteArray m_buf;
    qsizetype m_max;
    bool m_overflow = false;
};

} // namespace Mcp

#endif // MCPCOMMON_H
