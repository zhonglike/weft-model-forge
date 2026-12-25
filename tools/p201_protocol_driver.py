#!/usr/bin/env python3
"""P2-01 process-level protocol acceptance driver.

EVIDENCE LABEL: mock_engine. This driver is a protocol test double
speaking weft.lab.protocol v1 to real wmf-protocol processes over stdio
and the local socket transport. It is NOT a real WEFTFORGE engine
integration (that requires P2-03 + engine-side Workshop/IPC).

Checks (process level):
  A stdio: negotiation, task lifecycle, idempotency replay/conflict,
    capability_not_negotiated, export artifacts.
  B crash: SIGKILL mid-task, restart, recovery rollback + idempotent retry.
  C socket: token auth (denied without, accepted with), events, and
    dual-transport business-result equality with the stdio flow.
  D registry: --register / --discover available + incompatible.

Usage: p201_protocol_driver.py <wmf-protocol> <workdir>
"""
import hashlib
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time

EXE = os.path.abspath(sys.argv[1])
WORK = os.path.abspath(sys.argv[2])
os.makedirs(WORK, exist_ok=True)
EVIDENCE = {"label": "mock_engine", "checks": []}


def check(name, cond, detail=""):
    EVIDENCE["checks"].append({"name": name, "pass": bool(cond), "detail": detail})
    print(("PASS " if cond else "FAIL ") + name + ((" :: " + detail) if detail else ""))
    if not cond:
        raise AssertionError(name + " " + detail)


ALL_CAPS = ["lab.capabilities@1", "project.lifecycle@1", "project.query@1", "task.plan@1",
            "task.execute@1", "task.query@1", "task.cancel@1", "command.execute@1",
            "asset.validate@1", "asset.export.glb@1", "asset.import.glb@1", "asset.query@1",
            "audit.query@1", "event.progress@1", "event.asset_changed@1"]


class LineClient:
    """Line-delimited JSON client over a byte stream with event capture."""

    def __init__(self, send_fn, recv_line_fn):
        self.send = send_fn
        self.recv_line = recv_line_fn
        self.seq = 0
        self.session_id = None
        self.actor_id = "mock-engine-1"
        self.events = []
        self.pending = {}

    def _read_until(self, want_id, timeout=20.0):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if want_id in self.pending:
                return self.pending.pop(want_id)
            line = self.recv_line(max(0.05, deadline - time.time()))
            if line is None:
                continue
            msg = json.loads(line)
            if msg.get("kind") == "event":
                self.events.append(msg)
            elif msg.get("in_reply_to"):
                self.pending[msg["in_reply_to"]] = msg
        raise TimeoutError("no response for " + want_id)

    def call(self, method, params=None, idem=None, timeout=20.0):
        self.seq += 1
        mid = "msg-%d" % self.seq
        env = {"protocol_version": "1.0.0", "message_id": mid, "kind": "request",
               "method": method, "actor": {"kind": "engine", "id": self.actor_id},
               "request_id": "req-%d" % self.seq, "params": params or {}}
        if self.session_id:
            env["session_id"] = self.session_id
        if idem:
            env["idempotency_key"] = idem
        self.send(json.dumps(env) + "\n")
        resp = self._read_until(mid, timeout)
        if isinstance(resp.get("result"), dict) and resp["result"].get("session_id"):
            self.session_id = resp["result"]["session_id"]
        return resp

    def hello(self, caps=None, ceiling="edit", token=None):
        params = {"product": "mock_engine", "product_version": "0.0.0-test",
                  "protocol_min": "1.0.0", "protocol_max": "1.0.0",
                  "capabilities": caps or ALL_CAPS, "platform": {"os": sys.platform},
                  "session_permission_ceiling": ceiling}
        if token:
            params["connection_token"] = token
        return self.call("protocol.hello", params)


def result(resp):
    return resp.get("result", {})


def err_code(resp):
    return resp.get("error", {}).get("code", "")


def wait_task(client, task_id, timeout=30.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        st = result(client.call("task.status", {"task_id": task_id}))
        if st.get("state") in ("succeeded", "failed", "rejected", "cancelled", "not_executed"):
            return st
        time.sleep(0.02)
    raise TimeoutError("task " + task_id + " not terminal")


BOX_TASK = {"task_type": "create_primitive_asset", "permission": "edit",
            "parameters": {"kind": "box", "name": "crate", "sx": 1.2, "sy": 0.8, "sz": 1.0,
                           "material": {"name": "painted_metal", "metallic": 0.1, "roughness": 0.4,
                                        "license_spdx": "CC0-1.0"}}}
TABLE_TASK = {"task_type": "build_table_asset", "parameters": {}}


def business_flow(client, proj_path, glb_path):
    """Identical business sequence used for dual-transport equality."""
    check("flow.create", "result" in client.call("project.create", {"path": proj_path, "name": "dual"}, "create-1"))
    exec_resp = result(client.call("task.execute", {"task": BOX_TASK}, "exec-1"))
    done = wait_task(client, exec_resp["task_id"])
    check("flow.task_succeeded", done.get("state") == "succeeded", str(done))
    exp = result(client.call("asset.export", {"glb_path": glb_path}, "exp-1"))
    info = result(client.call("project.info"))
    return {"task_state": done.get("state"), "project_hash": info.get("content_hash"),
            "asset_id": exp.get("asset", {}).get("asset_id"),
            "asset_hash": exp.get("asset", {}).get("content_hash"),
            "mesh_count": info.get("mesh_count")}


# ---------------- stdio transport ----------------
class StdioProc:
    def __init__(self, extra_args=None):
        self.proc = subprocess.Popen([EXE, "--stdio"] + (extra_args or []),
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE, text=True, encoding="utf-8", bufsize=1)
        self.buf = ""
        self.lock = threading.Lock()
        self.lines = []
        self.reader = threading.Thread(target=self._pump, daemon=True)
        self.reader.start()

    def _pump(self):
        for line in self.proc.stdout:
            with self.lock:
                self.lines.append(line)

    def send(self, data):
        self.proc.stdin.write(data)
        self.proc.stdin.flush()

    def recv_line(self, timeout):
        deadline = time.time() + timeout
        while time.time() < deadline:
            with self.lock:
                if self.lines:
                    return self.lines.pop(0)
            if self.proc.poll() is not None:
                raise RuntimeError("wmf-protocol exited early: " + self.proc.stderr.read())
            time.sleep(0.005)
        return None

    def client(self):
        return LineClient(self.send, self.recv_line)

    def kill_hard(self):
        if sys.platform == "win32":
            self.proc.kill()
        else:
            self.proc.send_signal(signal.SIGKILL)
        self.proc.wait(timeout=10)

    def stop(self):
        try:
            self.proc.stdin.close()
        except Exception:
            pass
        self.proc.wait(timeout=15)


def flow_stdio():
    print("== A: stdio flow ==")
    sp = StdioProc()
    try:
        c = sp.client()
        hello = c.hello()
        check("stdio.hello", "result" in hello and result(hello).get("negotiated_version") == "1.0.0")
        proj = os.path.join(WORK, "stdio.wmfproj")
        glb = os.path.join(WORK, "stdio.glb")
        out = business_flow(c, proj, glb)
        check("stdio.export_file", os.path.exists(glb) and os.path.exists(glb + ".manifest.json"))
        manifest = json.load(open(glb + ".manifest.json", encoding="utf-8"))
        check("stdio.manifest_asset_id", manifest.get("asset_id") == out["asset_id"])
        digest = hashlib.sha256(open(glb, "rb").read()).hexdigest()
        check("stdio.asset_hash_matches_file", digest == out["asset_hash"])
        # Idempotency: replay + conflict.
        replay = result(c.call("task.execute", {"task": BOX_TASK}, "exec-1"))
        check("stdio.idem_replay", replay.get("deduplicated") is True and replay.get("state") == "succeeded")
        other = dict(BOX_TASK)
        other["parameters"] = dict(BOX_TASK["parameters"], name="other")
        check("stdio.idem_conflict",
              err_code(c.call("task.execute", {"task": other}, "exec-1")) == "idempotency_conflict")
        # Capability gate with a restricted second session.
        c2 = sp.client()
        c2.actor_id = "mock-engine-2"
        c2.hello(caps=["lab.capabilities@1", "project.lifecycle@1", "project.query@1"])
        c2.call("project.open", {"path": proj, "mode": "read_only"})
        resp = c2.call("task.execute", {"task": BOX_TASK}, "exec-x")
        check("stdio.capability_not_negotiated", err_code(resp) == "capability_not_negotiated")
        check("stdio.no_extra_mesh", result(c.call("project.info")).get("mesh_count") == 1)
        return out
    finally:
        sp.stop()


def flow_crash():
    print("== B: crash recovery (real SIGKILL) ==")
    proj = os.path.join(WORK, "crash.wmfproj")
    sp = StdioProc(extra_args=["--step-delay-ms", "80"])
    c = sp.client()
    c.hello()
    c.call("project.create", {"path": proj, "name": "crash"}, "create-1")
    hash0 = result(c.call("project.info"))["content_hash"]
    exec_resp = result(c.call("task.execute", {"task": TABLE_TASK}, "exec-1"))
    task_id = exec_resp["task_id"]
    deadline = time.time() + 15
    while time.time() < deadline:
        if result(c.call("task.status", {"task_id": task_id})).get("state") == "executing":
            break
        time.sleep(0.01)
    sp.kill_hard()
    check("crash.process_killed", sp.proc.returncode is not None)

    sp2 = StdioProc()
    try:
        c2 = sp2.client()
        c2.hello()
        opened = result(c2.call("project.open", {"path": proj, "mode": "write"}))
        check("crash.recovered_listed", task_id in opened.get("recovery", {}).get("recovered_tasks", []))
        st = result(c2.call("task.status", {"task_id": task_id}))
        check("crash.task_failed_rolled_back",
              st.get("state") == "failed" and st.get("recovered") is True and st.get("rolled_back") is True, str(st))
        check("crash.hash_restored", result(c2.call("project.info"))["content_hash"] == hash0)
        retry = result(c2.call("task.execute", {"task": TABLE_TASK}, "exec-1"))
        check("crash.idem_retry_same_task", retry.get("task_id") == task_id and retry.get("deduplicated") is True)
        check("crash.no_double_execution", result(c2.call("project.info")).get("mesh_count") == 0)
    finally:
        sp2.stop()


# ---------------- socket transport ----------------
def make_socket_client(endpoint, token=None):
    if sys.platform == "win32":
        return make_pipe_client(endpoint)
    import socket as sock_mod
    s = sock_mod.socket(sock_mod.AF_UNIX, sock_mod.SOCK_STREAM)
    s.connect(endpoint)
    buf = {"data": b""}

    def send(data):
        s.sendall(data.encode("utf-8"))

    def recv_line(timeout):
        s.settimeout(timeout)
        while b"\n" not in buf["data"]:
            try:
                chunk = s.recv(65536)
            except sock_mod.timeout:
                return None
            if not chunk:
                raise RuntimeError("socket closed")
            buf["data"] += chunk
        line, buf["data"] = buf["data"].split(b"\n", 1)
        return line.decode("utf-8")

    client = LineClient(send, recv_line)
    client._close = s.close
    return client


def make_pipe_client(pipe_name):
    import ctypes
    import ctypes.wintypes as wt
    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    GENERIC_RW = 0x80000000 | 0x40000000
    handle = None
    deadline = time.time() + 10
    while time.time() < deadline:
        handle = k32.CreateFileW(pipe_name, GENERIC_RW, 0, None, 3, 0, None)  # OPEN_EXISTING
        if handle not in (None, -1, 0xFFFFFFFFFFFFFFFF):
            break
        err = ctypes.get_last_error()
        if err == 231:  # ERROR_PIPE_BUSY: wait for a free instance
            k32.WaitNamedPipeW(pipe_name, 2000)
        elif err == 2:  # ERROR_FILE_NOT_FOUND: server instance not created yet
            time.sleep(0.05)
        else:
            raise RuntimeError("CreateFileW failed: %d" % err)
    if handle in (None, -1, 0xFFFFFFFFFFFFFFFF):
        raise RuntimeError("CreateFileW timed out")
    buf = {"data": b""}

    def send(data):
        raw = data.encode("utf-8")
        written = wt.DWORD(0)
        if not k32.WriteFile(handle, raw, len(raw), ctypes.byref(written), None):
            raise RuntimeError("WriteFile failed: %d" % ctypes.get_last_error())

    def recv_line(timeout):
        deadline = time.time() + timeout
        while b"\n" not in buf["data"]:
            avail = wt.DWORD(0)
            if not k32.PeekNamedPipe(handle, None, 0, None, ctypes.byref(avail), None):
                raise RuntimeError("PeekNamedPipe failed: %d" % ctypes.get_last_error())
            if avail.value == 0:
                if time.time() > deadline:
                    return None
                time.sleep(0.005)
                continue
            chunk = ctypes.create_string_buffer(min(avail.value, 65536))
            read = wt.DWORD(0)
            if not k32.ReadFile(handle, chunk, len(chunk), ctypes.byref(read), None):
                raise RuntimeError("ReadFile failed: %d" % ctypes.get_last_error())
            buf["data"] += chunk.raw[:read.value]
        line, buf["data"] = buf["data"].split(b"\n", 1)
        return line.decode("utf-8")

    client = LineClient(send, recv_line)
    client._close = lambda: k32.CloseHandle(handle)
    return client


def flow_socket(stdio_out):
    print("== C: socket flow ==")
    runtime_dir = tempfile.mkdtemp(prefix="wmf-rt-")
    proc = subprocess.Popen([EXE, "--socket", "--runtime-dir", runtime_dir, "--step-delay-ms", "10"],
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, encoding="utf-8")
    try:
        first = proc.stdout.readline()
        info = json.loads(first)
        endpoint, token = info["endpoint"], info["token"]
        check("socket.endpoint_announced", bool(endpoint) and bool(token))
        # Unauthenticated hello is denied.
        anon = make_socket_client(endpoint)
        check("socket.token_required", err_code(anon.hello()) == "permission_denied")
        anon._close()
        # Authenticated flow.
        c = make_socket_client(endpoint)
        check("socket.hello", "result" in c.hello(token=token))
        c.call("event.subscribe", {"topics": ["task.progress", "asset.changed"]})
        proj = os.path.join(WORK, "socket.wmfproj")
        glb = os.path.join(WORK, "socket.glb")
        out = business_flow(c, proj, glb)
        # Dual-transport business-result equality.
        check("dual.task_state", out["task_state"] == stdio_out["task_state"])
        check("dual.project_hash", out["project_hash"] == stdio_out["project_hash"],
              out["project_hash"] + " vs " + stdio_out["project_hash"])
        check("dual.asset_hash", out["asset_hash"] == stdio_out["asset_hash"])
        # Events arrived over the socket.
        time.sleep(0.3)
        c.call("project.info")  # flush any pending event lines
        kinds = [e.get("method") for e in c.events]
        check("socket.events", "task.progress" in kinds and "asset.changed" in kinds, str(kinds))
        c._close()
    finally:
        proc.kill()
        proc.wait(timeout=10)
        shutil.rmtree(runtime_dir, ignore_errors=True)


def flow_registry():
    print("== D: registry ==")
    registry = os.path.join(WORK, "registry")
    out = subprocess.run([EXE, "--register", "--registry-dir", registry], capture_output=True, text=True)
    check("registry.register", json.loads(out.stdout).get("registered") is True, out.stdout + out.stderr)
    out = subprocess.run([EXE, "--discover", "--registry-dir", registry], capture_output=True, text=True)
    entries = json.loads(out.stdout)
    check("registry.discover_available",
          any(e["lab_id"] == "weft.model.forge" and e["state"] == "available" for e in entries), out.stdout)
    out = subprocess.run([EXE, "--discover", "--registry-dir", registry,
                          "--client-min", "2.0.0", "--client-max", "2.0.0"], capture_output=True, text=True)
    entries = json.loads(out.stdout)
    check("registry.discover_incompatible",
          any(e["lab_id"] == "weft.model.forge" and e["state"] == "incompatible" for e in entries), out.stdout)


def main():
    # Idempotent across CTest reruns: clear artifacts from previous runs.
    for name in os.listdir(WORK):
        p = os.path.join(WORK, name)
        if os.path.isdir(p):
            shutil.rmtree(p, ignore_errors=True)
        else:
            os.remove(p)
    stdio_out = flow_stdio()
    flow_crash()
    flow_socket(stdio_out)
    flow_registry()
    EVIDENCE["dual_transport"] = stdio_out
    with open(os.path.join(WORK, "p201_process_evidence.json"), "w", encoding="utf-8") as f:
        json.dump(EVIDENCE, f, indent=2)
    print("P2-01 PROCESS DRIVER: ALL PASS (%d checks)" % len(EVIDENCE["checks"]))


if __name__ == "__main__":
    main()
