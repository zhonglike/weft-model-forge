#!/usr/bin/env python3
"""P2-02 E9 process-level entry-unification acceptance driver.

EVIDENCE LABEL: mock_engine. Drives the real wmf-cli and wmf-mcp processes
against shared project files and proves cross-process entry consistency:
cross-process idempotency, terminal-state query after an entry process is
killed, hash/audit agreement between entries, identical normalized error
structure, the CLI machine-readable contract, and the Skill workflow
(capabilities -> plan -> dry_run -> execute -> validate -> export) executed
through the CLI entry. No real WEFTFORGE engine integration is claimed.

Usage: p202_entry_driver.py <build-dir> <workdir>
Exit 0 = PASS. Writes p202_evidence.json into the workdir.
"""
import json
import os
import shutil
import signal
import subprocess
import sys
from pathlib import Path

BUILD = Path(sys.argv[1])
WORK = Path(sys.argv[2])
CLI = str(BUILD / "wmf-cli")
MCP = str(BUILD / "wmf-mcp")
EVIDENCE = {"label": "mock_engine", "checks": []}


def check(name, cond, detail=""):
    EVIDENCE["checks"].append({"name": name, "pass": bool(cond), "detail": detail})
    print(("PASS " if cond else "FAIL ") + name + ((" :: " + detail) if detail else ""))
    if not cond:
        raise AssertionError(name + " " + detail)


def cli(*args, expect=0):
    r = subprocess.run([CLI, *args], capture_output=True, text=True, timeout=120)
    if expect is not None and r.returncode != expect:
        raise AssertionError(f"cli {' '.join(args)} exited {r.returncode}, expected {expect}\n{r.stdout}\n{r.stderr}")
    return r


def cli_json(*args, expect=0):
    r = cli(*args, "--json", expect=expect)
    return json.loads(r.stdout)


class Mcp:
    def __init__(self, project, actor):
        env = dict(os.environ, WMF_ACTOR_ID=actor)
        self.proc = subprocess.Popen([MCP, str(project)], stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, text=True, env=env)
        self.seq = 0
        self.call("initialize", {"protocolVersion": "2024-11-05", "capabilities": {},
                                 "clientInfo": {"name": "p202-driver", "version": "1.0"}})
        self.call("notifications/initialized", notify=True)

    def call(self, method, params=None, notify=False):
        self.seq += 1
        msg = {"jsonrpc": "2.0", "method": method}
        if not notify:
            msg["id"] = self.seq
        if params is not None:
            msg["params"] = params
        self.proc.stdin.write(json.dumps(msg) + "\n")
        self.proc.stdin.flush()
        if notify:
            return None
        line = self.proc.stdout.readline()
        assert line, f"no MCP response for {method}"
        resp = json.loads(line)
        assert resp.get("id") == self.seq, resp
        return resp

    def tool(self, name, args=None):
        resp = self.call("tools/call", {"name": name, "arguments": args or {}})
        result = resp["result"]
        return result["isError"], json.loads(result["content"][0]["text"])

    def kill(self):
        # Abrupt entry-process death: SIGKILL on POSIX, TerminateProcess
        # on Windows (Popen.kill maps to both).
        self.proc.kill()
        self.proc.wait(timeout=10)


AI_TASK = {
    "ai_request_id": "ai-req-p202-proc",
    "actor_id": "shared-actor",
    "permission": "edit",
    "task_type": "create_primitive_asset",
    "params": {"kind": "box", "name": "proc_crate",
               "material": {"name": "painted_metal", "metallic": 0.1,
                            "roughness": 0.4, "license_spdx": "CC0-1.0"}},
}


def main():
    shutil.rmtree(WORK, ignore_errors=True)
    WORK.mkdir(parents=True)
    project = WORK / "proc.wmfproj"

    # 1. CLI creates the project; normalized contract shape is stable.
    created = cli_json("new", str(project))
    check("cli new ok", created["ok"] and created["meta"]["entry"] == "cli")
    check("cli new normalized shape",
          set(created.keys()) == {"ok", "error", "result", "meta"} and
          set(created["meta"].keys()) == {"entry", "method", "request_id", "task_id",
                                           "deduplicated", "project_hash_after",
                                           "audit_seq", "audit_chain_head"})

    # 2. CLI executes a command under an explicit actor + idempotency key.
    #    Permission is part of the request fingerprint, so the same logical
    #    request must carry the same permission at every entry (MCP's
    #    execute_command default is edit).
    r1 = cli_json("exec", str(project), "create_primitive", '{"kind":"box"}',
                  "--actor", "shared-actor", "--actor-kind", "ai", "--permission", "edit",
                  "--idempotency-key", "proc-k1")
    check("cli exec ok", r1["ok"] and not r1["meta"]["deduplicated"])
    h1 = r1["meta"]["project_hash_after"]
    check("cli exec hash present", len(h1) == 64)

    # 3. MCP process, same actor + key + content: deduplicated replay,
    #    identical hash, no second mesh.
    mcp = Mcp(project, "shared-actor")
    tools = mcp.call("tools/list")["result"]["tools"]
    ec = next(t for t in tools if t["name"] == "wmf_execute_command")
    check("mcp inputSchema derived from method schemas",
          "command" in ec["inputSchema"]["properties"] and
          "idempotency_key" in ec["inputSchema"]["properties"])
    err, replay = mcp.tool("wmf_execute_command",
                           {"command": "create_primitive", "params": {"kind": "box"},
                            "idempotency_key": "proc-k1"})
    check("mcp cross-process replay deduplicated",
          not err and replay["meta"]["deduplicated"] is True)
    check("mcp replay hash equals cli hash", replay["meta"]["project_hash_after"] == h1)
    err, info = mcp.tool("wmf_project_info")
    check("no duplicate execution", info["result"]["mesh_count"] == 1)

    # 4. MCP runs an AI task; terminal hash equals the dry-run simulation.
    err, dry = mcp.tool("wmf_dry_run_task", {"task": AI_TASK})
    check("mcp dry-run not executed", dry["result"]["dry_run_outcome"] == "not_executed")
    simulated = dry["result"]["simulated_final_hash"]
    err, exe = mcp.tool("wmf_execute_task", {"task": AI_TASK, "idempotency_key": "proc-t1"})
    check("mcp task succeeded", not err and exe["result"]["state"] == "succeeded")
    check("mcp task hash equals simulation", exe["meta"]["project_hash_after"] == simulated)
    task_id = exe["meta"]["task_id"]
    check("mcp task id present", bool(task_id))
    h2 = exe["meta"]["project_hash_after"]

    # 5. Kill the MCP entry process; the CLI entry still queries the
    #    task's terminal state and observes the same project hash/audit.
    mcp.kill()
    status = cli_json("task-status", str(project), task_id)
    check("cli queries terminal state after mcp kill",
          status["ok"] and status["result"]["state"] == "succeeded")
    h = cli_json("hash", str(project))
    check("cli hash equals mcp-reported hash",
          h["result"]["content_hash"] == h2 or h["meta"]["project_hash_after"] == h2)
    audit = cli_json("audit", str(project))
    check("cli audit ok", audit["ok"] and audit["result"]["record_count"] > 0)
    actors = {rec["actor"]["id"] for rec in audit["result"]["records"]}
    check("audit contains cross-entry records", "shared-actor" in actors)

    # 6. Identical normalized error structure across entries.
    bad_cli = cli_json("exec", str(project), "create_primitive", '{"kind":"bogus"}',
                       "--actor", "shared-actor", "--actor-kind", "ai",
                       "--idempotency-key", "proc-bad-cli", expect=1)
    mcp2 = Mcp(project, "shared-actor")
    err, bad_mcp = mcp2.tool("wmf_execute_command",
                             {"command": "create_primitive", "params": {"kind": "bogus"},
                              "idempotency_key": "proc-bad-mcp"})
    check("error code identical across entries",
          err and bad_cli["error"]["code"] == bad_mcp["error"]["code"],
          f"cli={bad_cli['error']['code']} mcp={bad_mcp['error']['code']}")
    check("error shape identical across entries",
          set(bad_cli["error"].keys()) == set(bad_mcp["error"].keys()) ==
          {"code", "message", "retryable", "details"})
    mcp2.kill()

    # 7. CLI machine contract: create conflict on existing project,
    #    protocol-schemas parse, validate exit code.
    conflict = cli_json("new", str(project), expect=1)
    check("cli new on existing project conflicts",
          conflict["error"]["code"] == "precondition_failed")
    schemas = cli_json("protocol-schemas")
    check("cli protocol-schemas document",
          schemas["format"] == "wmf.method_schemas.v1" and len(schemas["methods"]) >= 10)
    cli("validate", str(project), expect=0)
    check("cli validate exit 0 on qualified project", True)

    # 8. Skill workflow end to end through the CLI entry.
    skill_project = WORK / "skill.wmfproj"
    task_file = WORK / "skill_task.json"
    task_file.write_text(json.dumps(AI_TASK))
    cli_json("new", str(skill_project))
    caps = cli_json("commands")
    check("skill workflow capabilities",
          "commands" in caps and "create_primitive" in json.dumps(caps))
    plan = cli_json("ai-plan", str(skill_project), str(task_file))
    check("skill workflow plan valid", plan["result"]["plan"]["valid"])
    sdry = cli_json("ai-dry-run", str(skill_project), str(task_file))
    sexec = cli_json("ai-exec", str(skill_project), str(task_file),
                     "--idempotency-key", "skill-exec-1")
    check("skill workflow execute hash equals simulation",
          sexec["result"]["project_hash_after"] == sdry["result"]["simulated_final_hash"])
    cli("validate", str(skill_project), expect=0)
    out_glb = WORK / "skill_out.glb"
    cli_json("export", str(skill_project), str(out_glb), str(WORK / "skill_manifest.json"))
    check("skill workflow export produced GLB", out_glb.exists() and out_glb.stat().st_size > 0)

    (WORK / "p202_evidence.json").write_text(json.dumps(EVIDENCE, indent=2))
    print(f"P2-02 E9 process driver: ALL {len(EVIDENCE['checks'])} CHECKS PASS (mock_engine)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
