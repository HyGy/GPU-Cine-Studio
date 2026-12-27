#pragma once
#include <QByteArray>
#include <QString>
#include <QStringList>

// Everything the program (and the libraries in it) writes to stderr is kept in a
// file: <config>/logs/<yyyyMMdd-HHmmss>-<pid>.txt, one per start, the last 10.
//
// stderr IS that file from start() on; a thread copies what arrives to the
// terminal the program was started from. So nothing is lost in a crash, a slow
// terminal holds nobody up, and a child that outlives us keeps a valid stderr.
//
// Beside a running program's log there is a locked <same name>.running. One that
// is left without its lock belongs to a program that did not end in order.
namespace RunLog {

struct Stop {                 // how an earlier run ended, if not in order
    enum Kind { None, Crash, Freeze, Killed } kind = None;
    QString log;              // its log
};

// First thing in main() after the settings' identity is set. GCS_RUN_LOG=0: no file.
void start();
// The program ends in order (also registered with atexit; needed before _exit).
void end();

QString folder();
QString currentFile();        // "" when there is none
QStringList files();          // the logs of all kept runs, newest first
bool inUse(const QString &file);
const Stop &lastStop();

// Of the program file, for finding the debug data that belongs to it. "" = none.
const char *buildId();

// Only for the crash handler: brings the terminal up to date. Async-signal-safe.
void echoFromSignal();

// The kind of end a log tells about (not Killed: that takes the .running file).
Stop::Kind kindFromText(const QByteArray &text);

} // namespace RunLog
