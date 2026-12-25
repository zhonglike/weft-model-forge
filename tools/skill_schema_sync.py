#!/usr/bin/env python3
"""Skill schema anti-drift check (P2-02 E10).

The Skill's method_schemas.json must be byte-identical to the generated
single source of truth (`wmf-cli protocol-schemas`, i.e.
protocol::method_schemas_json()). Any drift fails the build's test suite
instead of silently desynchronizing the Skill from the protocol.

Usage: skill_schema_sync.py <path-to-wmf-cli> <method_schemas.json>
Exit 0 = PASS (identical), 1 = FAIL (drift).
"""
import subprocess
import sys


def main():
    if len(sys.argv) != 3:
        print("usage: skill_schema_sync.py <wmf-cli> <method_schemas.json>")
        return 2
    cli, schema_path = sys.argv[1], sys.argv[2]
    r = subprocess.run([cli, "protocol-schemas"], capture_output=True, timeout=60)
    if r.returncode != 0:
        print(f"FAIL: protocol-schemas exited {r.returncode}: {r.stderr.decode(errors='replace')}")
        return 1
    with open(schema_path, "rb") as f:
        committed = f.read()
    if committed == r.stdout:
        print(f"PASS: {schema_path} is byte-identical to generated method schemas ({len(committed)} bytes)")
        return 0
    print(f"FAIL: {schema_path} drifted from generated method schemas "
          f"(committed {len(committed)} bytes, generated {len(r.stdout)} bytes); "
          f"regenerate with: wmf-cli protocol-schemas > {schema_path}")
    return 1


if __name__ == "__main__":
    sys.exit(main())
