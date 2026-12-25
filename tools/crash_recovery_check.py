#!/usr/bin/env python3
"""T-14 crash-recovery verification.

Starts `wmf-cli checkpoint-loop` (mutate via command layer + atomic save,
printing each checkpoint hash), forcibly kills it mid-loop, then reopens
the project with `wmf-cli hash` and asserts the recovered content hash is
exactly one of the printed checkpoints (never a torn/partial state).
Also corrupts the main project file afterwards and asserts recovery from
the .bak checkpoint with recovered=true.

Usage: crash_recovery_check.py <path-to-wmf-cli> <workdir>
Exit 0 = PASS, 1 = FAIL.
"""
import os
import subprocess
import sys
import time


def run_hash(cli, project):
    r = subprocess.run([cli, "hash", project], capture_output=True, text=True, timeout=60)
    if r.returncode != 0:
        return None, r.stdout + r.stderr
    for tok in r.stdout.split():
        if tok.startswith("hash="):
            return tok[5:], r.stdout.strip()
    return None, r.stdout


def main():
    if len(sys.argv) != 3:
        print("usage: crash_recovery_check.py <wmf-cli> <workdir>")
        return 2
    cli, workdir = sys.argv[1], sys.argv[2]
    os.makedirs(workdir, exist_ok=True)
    project = os.path.join(workdir, "crash_probe.wmfproj")
    for suffix in ("", ".bak", ".audit.json"):
        p = project + suffix
        if os.path.exists(p):
            os.remove(p)

    proc = subprocess.Popen([cli, "checkpoint-loop", project, "200"],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    checkpoints = []
    deadline = time.time() + 120
    try:
        while len(checkpoints) < 4 and time.time() < deadline:
            line = proc.stdout.readline()
            if not line:
                break
            parts = line.split()
            if len(parts) == 3 and parts[0] == "CHECKPOINT":
                checkpoints.append(parts[2])
    finally:
        proc.kill()  # SIGKILL / TerminateProcess: forced termination
        proc.wait(timeout=30)

    if len(checkpoints) < 4:
        print(f"FAIL: only {len(checkpoints)} checkpoints before kill")
        return 1
    print(f"killed after {len(checkpoints)} checkpoints")

    got, out = run_hash(cli, project)
    print(f"reopen: {out}")
    if got is None:
        print("FAIL: project did not reopen after forced kill")
        return 1
    if got not in checkpoints:
        print(f"FAIL: reopened hash {got} not in checkpoints {checkpoints}")
        return 1
    print("PASS: reopened state equals a printed checkpoint (no torn save)")

    # Corrupt the main file: recovery must fall back to .bak explicitly.
    with open(project, "r+b") as f:
        f.write(b"\x00\x00\x00\x00")
    got2, out2 = run_hash(cli, project)
    print(f"corrupt-main reopen: {out2}")
    if got2 is None or "recovered=true" not in out2:
        print("FAIL: corrupt main file did not recover from .bak")
        return 1
    if got2 not in checkpoints:
        print(f"FAIL: .bak hash {got2} not a checkpoint")
        return 1
    print("PASS: corrupt main file recovered from .bak checkpoint")
    return 0


if __name__ == "__main__":
    sys.exit(main())
