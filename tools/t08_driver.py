#!/usr/bin/env python3
"""T-08 driver: build a sample project through the CLI, export it, then
verify the GLB with the independent Python parser and re-import it.

Usage: t08_driver.py <path-to-wmf-cli> <workdir>
Exit 0 = PASS.
"""
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import glb_independent_check


def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    print("$ " + " ".join(cmd))
    print(r.stdout.strip())
    if r.returncode != 0:
        print(r.stderr.strip())
        raise SystemExit(f"FAIL: command exited {r.returncode}")
    return r.stdout


def main():
    if len(sys.argv) != 3:
        print("usage: t08_driver.py <wmf-cli> <workdir>")
        return 2
    cli, workdir = sys.argv[1], sys.argv[2]
    # P2-02: `wmf-cli new` conflicts on an existing project instead of
    # silently overwriting, so the driver starts from a clean workdir.
    import shutil
    shutil.rmtree(workdir, ignore_errors=True)
    os.makedirs(workdir, exist_ok=True)
    project = os.path.join(workdir, "t08_sample.wmfproj")
    glb = os.path.join(workdir, "t08_sample.glb")
    manifest = os.path.join(workdir, "t08_sample.manifest.json")
    reimported = os.path.join(workdir, "t08_reimported.wmfproj")

    run([cli, "new", project])
    run([cli, "add", project, "box"])
    run([cli, "add", project, "sphere"])
    run([cli, "exec", project, "translate_mesh", '{"mesh":1,"delta":[1.5,0.5,0]}'])
    run([cli, "exec", project, "generate_collision_proxies", "{}"])
    run([cli, "export", project, glb, manifest])

    sys.argv = ["glb_independent_check.py", glb, manifest]
    rc = glb_independent_check.main()
    if rc != 0:
        return rc

    out = run([cli, "import", glb, reimported])
    if "meshes=2" not in out:
        print("FAIL: reimport did not yield 2 meshes")
        return 1
    run([cli, "validate", reimported])
    print("PASS: T-08 export -> independent parse -> reimport -> validate")
    return 0


if __name__ == "__main__":
    sys.exit(main())
