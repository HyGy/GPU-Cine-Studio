#ifndef MCPRELAY_H
#define MCPRELAY_H

// `gpu-cine-studio --mcp [--pid N] [--socket PATH]`: the stdio MCP server an
// external client (Claude Code, opencode, Codex CLI, ...) starts. It relays
// newline-delimited JSON-RPC between stdin/stdout and one app instance's
// <rt>/<pid>.sock (MCP plan 2.3). Runs before anything else in main(): only
// a QCoreApplication, Qt Core + Network; never QGuiApplication, QSettings,
// GStreamer, X11, GL or the GPU. stdout carries protocol only; every log
// line goes to stderr ("[gcs-mcp] ...").
//
// Instance selection: --pid N -> that instance only, never re-pinned.
// Default: the most recently active live instance at connect; when it exits
// the relay re-pins to the most recently active live instance and refuses
// edit tools (isError "instance_changed") until one read tool succeeded
// there. While no instance is reachable it answers initialize/ping itself,
// lists only get_status (appReachable:false) and every other tool returns
// isError "app_not_running".
namespace McpRelay {
int run(int argc, char **argv, const char *appVersion);
}

#endif // MCPRELAY_H
