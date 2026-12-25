#!/usr/bin/env python3
"""MCP smoke test for wmf-mcp (P1-C6 evidence; P2-02 normalized-result contract).

Drives the real MCP server over stdio JSON-RPC: initialize -> tools/list ->
plan -> dry-run -> execute -> validate -> audit -> rejected injection.
Exits non-zero on any failed assertion. Usage:
  python3 tools/mcp_smoke.py <build-dir> <work-dir>
"""
import json
import subprocess
import sys
from pathlib import Path


def main() -> int:
    build = Path(sys.argv[1])
    work = Path(sys.argv[2])
    work.mkdir(parents=True, exist_ok=True)
    project = work / "mcp_smoke.wmfproj"
    import shutil
    for p in [project, Path(str(project) + ".audit.json"), Path(str(project) + ".bak")]:
        if p.exists():
            p.unlink()
    proto_dir = Path(str(project) + ".protocol")
    if proto_dir.exists():
        shutil.rmtree(proto_dir)
    r = subprocess.run([str(build / "wmf-cli"), "new", str(project)],
                       capture_output=True, text=True)
    assert r.returncode == 0, r.stdout + r.stderr
    print("cli new:", r.stdout.strip())

    proc = subprocess.Popen([str(build / "wmf-mcp"), str(project)],
                            stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    seq = 0

    def call(method, params=None, notify=False):
        nonlocal seq
        seq += 1
        msg = {"jsonrpc": "2.0", "method": method}
        if not notify:
            msg["id"] = seq
        if params is not None:
            msg["params"] = params
        proc.stdin.write(json.dumps(msg) + "\n")
        proc.stdin.flush()
        if notify:
            return None
        line = proc.stdout.readline()
        assert line, f"no response for {method}"
        resp = json.loads(line)
        assert resp.get("id") == seq, resp
        return resp

    def tool(name, args=None):
        resp = call("tools/call", {"name": name, "arguments": args or {}})
        result = resp["result"]
        text = result["content"][0]["text"]
        return result["isError"], text

    init = call("initialize", {"protocolVersion": "2024-11-05", "capabilities": {},
                               "clientInfo": {"name": "mcp-smoke", "version": "1.0"}})
    print("initialize:", init["result"]["serverInfo"])
    call("notifications/initialized", notify=True)

    tools = call("tools/list")["result"]["tools"]
    names = [t["name"] for t in tools]
    print("tools:", names)
    for expected in ["wmf_list_commands", "wmf_plan_task", "wmf_dry_run_task",
                     "wmf_execute_task", "wmf_validate", "wmf_get_audit",
                     "wmf_task_status", "wmf_task_cancel", "wmf_execute_command",
                     "wmf_project_info", "wmf_export_asset", "wmf_import_asset",
                     "wmf_list_assets"]:
        assert expected in names, expected

    err, text = tool("wmf_list_commands")
    assert not err and "create_primitive" in text
    assert json.loads(text)["meta"]["entry"] == "mcp", text
    print("list_commands: ok")

    task = {
        "ai_request_id": "ai-req-mcp-001",
        "actor_id": "mcp-smoke-agent",
        "permission": "edit",
        "task_type": "create_primitive_asset",
        "params": {"kind": "box", "name": "mcp_crate",
                   "material": {"name": "painted_metal", "metallic": 0.1,
                                "roughness": 0.4, "license_spdx": "CC0-1.0"}},
    }
    err, text = tool("wmf_plan_task", {"task": task})
    plan = json.loads(text)["result"]["plan"]
    assert not err and plan["valid"] and len(plan["steps"]) == 5, text
    print("plan_task: valid, steps =", len(plan["steps"]))

    err, text = tool("wmf_dry_run_task", {"task": task})
    rep = json.loads(text)["result"]
    assert not err and rep["dry_run_outcome"] == "not_executed", text
    assert rep["project_hash_before"] == rep["project_hash_after"], text
    simulated_hash = rep["simulated_final_hash"]
    print("dry_run_task: not_executed, hash unchanged")

    err, text = tool("wmf_execute_task", {"task": task, "idempotency_key": "smoke-exec-1"})
    rep = json.loads(text)["result"]
    assert not err and rep["state"] == "succeeded", text
    assert rep["project_hash_after"] == simulated_hash, text
    # Same idempotency key replays the original task without re-executing.
    err, text = tool("wmf_execute_task", {"task": task, "idempotency_key": "smoke-exec-1"})
    replay = json.loads(text)
    assert not err and replay["meta"]["deduplicated"] is True, text
    assert replay["result"]["project_hash_after"] == simulated_hash, text
    print("execute_task: succeeded, hash matches simulation")

    err, text = tool("wmf_validate")
    val = json.loads(text)["result"]
    assert not err and val["qualified"], text
    print("validate: qualified")

    err, text = tool("wmf_get_audit")
    audit = json.loads(text)["result"]
    assert not err and audit["record_count"] > 0, text
    ai_records = [r for r in audit["records"] if r["actor"]["kind"] == "ai"]
    assert ai_records and all(r.get("plan_id") for r in ai_records), text
    print("get_audit: records =", audit["record_count"], "ai records =", len(ai_records))

    bad_task = {"ai_request_id": "ai-req-mcp-002", "actor_id": "mcp-smoke-agent",
                "task_type": "command_plan",
                "params": {"steps": [{"command": "delete_everything", "params": {}}]}}
    err, text = tool("wmf_execute_task", {"task": bad_task})
    rep = json.loads(text)["result"]
    assert err and rep["state"] == "rejected", text
    assert rep["project_hash_before"] == rep["project_hash_after"], text
    print("injection/unregistered: rejected, hash unchanged")

    proc.stdin.close()
    proc.wait(timeout=10)
    assert proc.returncode == 0, proc.returncode
    print("MCP SMOKE PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
