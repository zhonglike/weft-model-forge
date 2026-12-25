#!/usr/bin/env python3
"""T-08 independent GLB verification.

Parses an exported .glb with a from-scratch Python reader (struct + json
only, no WEFT MODEL FORGE code) and cross-checks it against the Asset
Manifest: GLB header/chunk structure, JSON validity, mesh/primitive
counts, POSITION accessor counts and min/max sanity, index accessor
counts vs manifest triangle_count, and content_hash recomputation.

Usage: glb_independent_check.py <file.glb> <manifest.json>
Exit 0 = PASS, 1 = FAIL (reasons printed).
"""
import hashlib
import json
import struct
import sys


def fail(msg):
    print(f"FAIL: {msg}")
    return 1


def main():
    if len(sys.argv) != 3:
        print("usage: glb_independent_check.py <file.glb> <manifest.json>")
        return 2
    glb_path, manifest_path = sys.argv[1], sys.argv[2]
    data = open(glb_path, "rb").read()
    manifest = json.load(open(manifest_path, encoding="utf-8"))

    if len(data) < 20:
        return fail("file too short for GLB header")
    magic, version, length = struct.unpack_from("<III", data, 0)
    if magic != 0x46546C67:
        return fail(f"bad magic {magic:#x} (expected 'glTF')")
    if version != 2:
        return fail(f"unsupported GLB version {version}")
    if length != len(data):
        return fail(f"header length {length} != file size {len(data)}")

    # Walk chunks.
    offset = 12
    json_chunk = None
    bin_chunk = None
    while offset + 8 <= len(data):
        clen, ctype = struct.unpack_from("<II", data, offset)
        body = data[offset + 8: offset + 8 + clen]
        if len(body) != clen:
            return fail("truncated chunk body")
        if ctype == 0x4E4F534A:  # JSON
            json_chunk = body
        elif ctype == 0x004E4942:  # BIN\0
            bin_chunk = body
        offset += 8 + clen
    if offset != len(data):
        return fail(f"chunk walk ended at {offset}, file size {len(data)}")
    if json_chunk is None:
        return fail("missing JSON chunk")
    if bin_chunk is None:
        return fail("missing BIN chunk")

    gltf = json.loads(json_chunk.decode("utf-8"))
    if gltf.get("asset", {}).get("version") != "2.0":
        return fail("asset.version != 2.0")

    accessors = gltf.get("accessors", [])
    meshes = gltf.get("meshes", [])
    if not meshes:
        return fail("no meshes in glTF")

    total_tris = 0
    total_verts = 0
    for mi, mesh in enumerate(meshes):
        for prim in mesh.get("primitives", []):
            attrs = prim.get("attributes", {})
            if "POSITION" not in attrs:
                return fail(f"mesh {mi}: primitive missing POSITION")
            pos = accessors[attrs["POSITION"]]
            if pos.get("type") != "VEC3" or pos.get("componentType") != 5126:
                return fail(f"mesh {mi}: POSITION accessor not float VEC3")
            if "min" not in pos or "max" not in pos:
                return fail(f"mesh {mi}: POSITION accessor missing min/max")
            for axis in range(3):
                if pos["min"][axis] > pos["max"][axis]:
                    return fail(f"mesh {mi}: POSITION min>max on axis {axis}")
            total_verts += pos["count"]
            if "indices" in prim:
                idx = accessors[prim["indices"]]
                if idx["count"] % 3 != 0:
                    return fail(f"mesh {mi}: index count {idx['count']} not multiple of 3")
                total_tris += idx["count"] // 3
            else:
                total_tris += pos["count"] // 3

    man_tris = manifest.get("triangle_count")
    if man_tris != total_tris:
        return fail(f"triangle count mismatch: manifest={man_tris} glb={total_tris}")

    digest = hashlib.sha256(data).hexdigest()
    if manifest.get("content_hash") != digest:
        return fail(f"content_hash mismatch: manifest={manifest.get('content_hash')} sha256={digest}")

    per_mesh = manifest.get("triangle_budget", {}).get("per_mesh", [])
    if per_mesh and len(per_mesh) != len(meshes):
        return fail(f"per_mesh count {len(per_mesh)} != glb meshes {len(meshes)}")

    print(f"PASS: meshes={len(meshes)} verts={total_verts} tris={total_tris} "
          f"bytes={len(data)} sha256={digest[:16]}... validation_status={manifest.get('validation_status')}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
