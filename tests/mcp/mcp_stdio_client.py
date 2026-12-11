#!/usr/bin/env python3
"""Stdlib MCP client for the GPU Cine Studio MCP tests.

McpStdioClient spawns `gpu-cine-studio --mcp [...]` (the stdio relay) with
pipes, exactly as an MCP client (Claude Code, ...) does: newline-delimited
JSON-RPC 2.0 on stdin/stdout, logs on stderr. A reader thread puts every
stdout line into a queue; every line MUST be JSON (stdout carries protocol
only) - a non-JSON line is recorded in `bad_lines` and fails the test.

RawSocketClient talks to an instance's <pid>.sock directly (no relay).
"""
import itertools
import json
import os
import queue
import socket
import subprocess
import threading
import time


class McpError(Exception):
    pass


class _Base:
    def __init__(self):
        self._ids = itertools.count(1)
        self.notifications = []          # every notification ever received
        self._notif_cond = threading.Condition()
        self._responses = {}
        self.response_order = []         # response ids in arrival order
        self._resp_cond = threading.Condition()
        self.bad_lines = []
        self.closed = False

    # -------------------------------------------------- incoming
    def _dispatch(self, line):
        line = line.strip()
        if not line:
            return
        try:
            msg = json.loads(line)
        except ValueError:
            self.bad_lines.append(line)
            return
        if not isinstance(msg, dict):
            self.bad_lines.append(line)
            return
        if "method" in msg and "id" not in msg:
            with self._notif_cond:
                self.notifications.append((time.monotonic(), msg))
                self._notif_cond.notify_all()
            return
        with self._resp_cond:
            key = json.dumps(msg.get("id"))
            self._responses[key] = msg
            self.response_order.append(msg.get("id"))
            self._resp_cond.notify_all()

    # -------------------------------------------------- outgoing
    def _send(self, msg):
        raise NotImplementedError

    def send_raw(self, text):
        raise NotImplementedError

    def request(self, method, params=None, timeout=15.0, req_id=None):
        rid = next(self._ids) if req_id is None else req_id
        msg = {"jsonrpc": "2.0", "id": rid, "method": method}
        if params is not None:
            msg["params"] = params
        self._send(msg)
        return self.wait_response(rid, timeout)

    def wait_response(self, rid, timeout=15.0):
        key = json.dumps(rid)
        deadline = time.monotonic() + timeout
        with self._resp_cond:
            while key not in self._responses:
                left = deadline - time.monotonic()
                if left <= 0 or self.closed:
                    raise McpError(f"no response for id {rid!r} within {timeout}s")
                self._resp_cond.wait(min(left, 0.2))
            return self._responses.pop(key)

    def notify(self, method, params=None):
        msg = {"jsonrpc": "2.0", "method": method}
        if params is not None:
            msg["params"] = params
        self._send(msg)

    def notification_count(self, method):
        with self._notif_cond:
            return sum(1 for _, m in self.notifications if m.get("method") == method)

    def wait_notification(self, method, timeout=10.0, after_count=None):
        """Waits until more than `after_count` (default: the count now)
        notifications `method` have arrived; returns the time it arrived."""
        with self._notif_cond:
            base = self.notification_count_unlocked(method) if after_count is None else after_count
            deadline = time.monotonic() + timeout
            while True:
                got = [t for t, m in self.notifications if m.get("method") == method]
                if len(got) > base:
                    return got[base]
                left = deadline - time.monotonic()
                if left <= 0:
                    raise McpError(f"no {method} within {timeout}s")
                self._notif_cond.wait(min(left, 0.2))

    def notification_count_unlocked(self, method):
        return sum(1 for _, m in self.notifications if m.get("method") == method)

    # -------------------------------------------------- MCP
    def initialize(self, protocol="2025-06-18", name="gcs-test", timeout=15.0):
        r = self.request("initialize", {"protocolVersion": protocol, "capabilities": {},
                                        "clientInfo": {"name": name, "version": "1"}}, timeout)
        if "error" in r:
            raise McpError(f"initialize failed: {r['error']}")
        self.protocol = r["result"]["protocolVersion"]
        self.notify("notifications/initialized")
        return r["result"]

    def list_tools(self, timeout=15.0):
        r = self.request("tools/list", {}, timeout)
        if "error" in r:
            raise McpError(f"tools/list failed: {r['error']}")
        return r["result"]["tools"]

    def call_tool(self, name, args=None, timeout=30.0):
        """-> (structured-or-parsed-text, isError, raw response)."""
        r = self.request("tools/call", {"name": name, "arguments": args or {}}, timeout)
        if "error" in r:
            return None, None, r
        res = r["result"]
        data = res.get("structuredContent")
        if data is None:
            text = next((c["text"] for c in res.get("content", []) if c.get("type") == "text"), None)
            data = json.loads(text) if text else None
        return data, bool(res.get("isError")), r


class McpStdioClient(_Base):
    def __init__(self, cmd, env=None, stderr_path=None):
        super().__init__()
        self.cmd = cmd
        self._stderr = open(stderr_path, "ab") if stderr_path else subprocess.DEVNULL
        self.started = time.monotonic()
        self.proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=self._stderr, env=env)
        self._lock = threading.Lock()
        self._reader = threading.Thread(target=self._read_loop, daemon=True)
        self._reader.start()

    def _read_loop(self):
        for raw in self.proc.stdout:
            self._dispatch(raw.decode("utf-8", "replace"))
        self.closed = True
        with self._resp_cond:
            self._resp_cond.notify_all()

    def _send(self, msg):
        self.send_raw(json.dumps(msg) + "\n")

    def send_raw(self, text):
        with self._lock:
            self.proc.stdin.write(text.encode("utf-8"))
            self.proc.stdin.flush()

    def close(self, timeout=10.0):
        """Closes stdin (EOF) and returns the relay's exit code."""
        try:
            self.proc.stdin.close()
        except OSError:
            pass
        try:
            rc = self.proc.wait(timeout)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            rc = self.proc.wait()
            raise McpError(f"relay did not exit on stdin EOF: {self.cmd}")
        finally:
            if self._stderr is not subprocess.DEVNULL:
                self._stderr.close()
        return rc


class RawSocketClient(_Base):
    """Direct connection to an instance socket (no relay)."""

    def __init__(self, path, timeout=10.0):
        super().__init__()
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(timeout)
        self.sock.connect(path)
        self._reader = threading.Thread(target=self._read_loop, daemon=True)
        self._reader.start()

    def _read_loop(self):
        buf = b""
        while True:
            try:
                chunk = self.sock.recv(65536)
            except socket.timeout:
                continue
            except OSError:
                break
            if not chunk:
                break
            buf += chunk
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                self._dispatch(line.decode("utf-8", "replace"))
        self.closed = True
        with self._resp_cond:
            self._resp_cond.notify_all()

    def _send(self, msg):
        self.send_raw(json.dumps(msg) + "\n")

    def send_raw(self, text):
        self.sock.sendall(text.encode("utf-8"))

    def wait_closed(self, timeout=5.0):
        deadline = time.monotonic() + timeout
        while not self.closed and time.monotonic() < deadline:
            time.sleep(0.05)
        return self.closed

    def close(self):
        # shutdown first: a close() alone leaves the connection open while the
        # reader thread still sits in recv().
        try:
            self.sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        try:
            self.sock.close()
        except OSError:
            pass
