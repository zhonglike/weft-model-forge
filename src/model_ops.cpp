#include "wmf/model_ops.hpp"
#include "wmf/geometry.hpp"
#include "wmf/gltf_io.hpp"
#include "wmf/hash.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <utility>

namespace wmf {
namespace fs = std::filesystem;
using nlohmann::json;

static Error err(ErrorCode c, const std::string& m) { return {c, m}; }

// ---------------- OBJ import ----------------
static bool parse_double(const std::string& s, double& v) {
  try { size_t n = 0; v = std::stod(s, &n); return n == s.size() && std::isfinite(v); }
  catch (...) { return false; }
}
static bool parse_long(const std::string& s, long& v) {
  try { size_t n = 0; v = std::stol(s, &n); return n == s.size(); }
  catch (...) { return false; }
}

ObjResult import_obj(const std::string& text, const std::string& project_name) {
  ObjResult res;
  Project p;
  p.name = project_name;
  std::vector<Vec3> pos, nrm;
  std::vector<Vec2> uv;
  std::map<std::string, int32_t> mat_index;
  Mesh* cur = nullptr;
  // Per-mesh vertex dedup: key (pos,uv,nrm) -> local index.
  std::map<std::array<long, 3>, uint32_t> dedup;
  auto new_mesh = [&](const std::string& name) {
    p.meshes.push_back(Mesh{});
    cur = &p.meshes.back();
    cur->name = name.empty() ? ("mesh_" + std::to_string(p.meshes.size() - 1)) : name;
    dedup.clear();
  };
  std::istringstream in(text);
  std::string line;
  size_t lineno = 0;
  auto fail = [&](const std::string& m) {
    res.error = err(ErrorCode::CorruptData,
                    "obj_parse_error line " + std::to_string(lineno) + ": " + m);
    res.project.reset();
    return res;
  };
  while (std::getline(in, line)) {
    ++lineno;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::istringstream ls(line);
    std::string tag;
    if (!(ls >> tag) || tag[0] == '#') continue;
    if (tag == "v" || tag == "vn") {
      std::string a, b, c;
      double x, y, z;
      if (!(ls >> a >> b >> c) || !parse_double(a, x) || !parse_double(b, y) ||
          !parse_double(c, z))
        return fail("bad " + tag);
      (tag == "v" ? pos : nrm).push_back({x, y, z});
    } else if (tag == "vt") {
      std::string a, b;
      double x, y;
      if (!(ls >> a >> b) || !parse_double(a, x) || !parse_double(b, y))
        return fail("bad vt");
      uv.push_back({x, y});
    } else if (tag == "o" || tag == "g") {
      std::string name;
      ls >> name;
      if (!cur || !cur->indices.empty()) new_mesh(name);
      else if (!name.empty()) cur->name = name;
    } else if (tag == "usemtl") {
      std::string name;
      ls >> name;
      if (!cur) new_mesh("");
      if (!name.empty()) {
        auto it = mat_index.find(name);
        if (it == mat_index.end()) {
          Material m;
          m.name = name;
          p.materials.push_back(m);
          it = mat_index.emplace(name, int32_t(p.materials.size()) - 1).first;
        }
        cur->material_index = it->second;
      }
    } else if (tag == "mtllib") {
      res.notes.push_back("mtllib not loaded (material names only): line " +
                          std::to_string(lineno));
    } else if (tag == "f") {
      if (!cur) new_mesh("");
      std::vector<uint32_t> face;
      std::string tok;
      while (ls >> tok) {
        // forms: v, v/vt, v//vn, v/vt/vn ; negative = relative
        std::array<long, 3> key{-1, -1, -1};
        size_t start = 0;
        for (int part = 0; part < 3; ++part) {
          size_t slash = tok.find('/', start);
          std::string piece = tok.substr(start, slash == std::string::npos
                                                    ? std::string::npos
                                                    : slash - start);
          if (!piece.empty()) {
            long v;
            if (!parse_long(piece, v) || v == 0) return fail("bad face index '" + tok + "'");
            long count = long(part == 0 ? pos.size() : part == 1 ? uv.size() : nrm.size());
            long idx = v > 0 ? v - 1 : count + v;
            if (idx < 0 || idx >= count)
              return fail("face index out of range '" + tok + "'");
            key[size_t(part)] = idx;
          }
          if (slash == std::string::npos) break;
          start = slash + 1;
        }
        if (key[0] < 0) return fail("face vertex without position '" + tok + "'");
        auto it = dedup.find(key);
        if (it == dedup.end()) {
          uint32_t id = uint32_t(cur->positions.size());
          cur->positions.push_back(pos[size_t(key[0])]);
          if (key[1] >= 0) {
            if (cur->uvs.size() < cur->positions.size() - 1)
              cur->uvs.resize(cur->positions.size() - 1, {0, 0});
            cur->uvs.push_back(uv[size_t(key[1])]);
          }
          if (key[2] >= 0) {
            if (cur->normals.size() < cur->positions.size() - 1)
              cur->normals.resize(cur->positions.size() - 1, {0, 1, 0});
            cur->normals.push_back(normalize(nrm[size_t(key[2])]));
          }
          it = dedup.emplace(key, id).first;
        }
        face.push_back(it->second);
      }
      if (face.size() < 3) return fail("face with fewer than 3 vertices");
      for (size_t i = 1; i + 1 < face.size(); ++i) {  // fan triangulation
        cur->indices.push_back(face[0]);
        cur->indices.push_back(face[i]);
        cur->indices.push_back(face[i + 1]);
      }
    }
    // s, l, p and unknown tags: ignored (not geometry in scope)
  }
  p.meshes.erase(std::remove_if(p.meshes.begin(), p.meshes.end(),
                                [](const Mesh& m) { return m.indices.empty(); }),
                 p.meshes.end());
  if (p.meshes.empty())
    return fail("no faces in OBJ");
  for (auto& m : p.meshes) {
    if (!m.uvs.empty() && m.uvs.size() != m.positions.size())
      m.uvs.resize(m.positions.size(), {0, 0});
    if (m.normals.size() != m.positions.size()) compute_vertex_normals(m);
  }
  res.project = std::move(p);
  return res;
}

ObjResult import_obj_file(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    ObjResult r;
    r.error = err(ErrorCode::IoError, "cannot open " + path);
    return r;
  }
  std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  std::string name = fs::path(path).stem().string();
  return import_obj(text, name);
}

Error export_obj(const Project& p, std::string& out_text, std::vector<std::string>* notes) {
  std::ostringstream o;
  o << "# WEFT MODEL FORGE OBJ export\n# project: " << p.name << "\n";
  size_t base = 1;
  bool noted_skin = false, noted_pbr = false;
  char buf[256];
  for (auto& m : p.meshes) {
    o << "o " << (m.name.empty() ? "mesh" : m.name) << "\n";
    for (auto& v : m.positions) {
      std::snprintf(buf, sizeof buf, "v %.9g %.9g %.9g\n", v.x, v.y, v.z);
      o << buf;
    }
    bool has_uv = m.uvs.size() == m.positions.size();
    bool has_n = m.normals.size() == m.positions.size();
    if (has_uv)
      for (auto& t : m.uvs) {
        std::snprintf(buf, sizeof buf, "vt %.9g %.9g\n", t.x, t.y);
        o << buf;
      }
    if (has_n)
      for (auto& n : m.normals) {
        std::snprintf(buf, sizeof buf, "vn %.9g %.9g %.9g\n", n.x, n.y, n.z);
        o << buf;
      }
    if (m.material_index >= 0 && m.material_index < int32_t(p.materials.size())) {
      o << "usemtl " << p.materials[size_t(m.material_index)].name << "\n";
      if (!noted_pbr) {
        noted_pbr = true;
        if (notes) notes->push_back("material PBR factors/textures not representable in OBJ; names only");
      }
    }
    if (!m.joints.empty() && !noted_skin) {
      noted_skin = true;
      if (notes) notes->push_back("skinning (joints/weights) not representable in OBJ; dropped");
    }
    for (size_t f = 0; f + 2 < m.indices.size(); f += 3) {
      o << "f";
      for (int k = 0; k < 3; ++k) {
        size_t id = base + m.indices[f + size_t(k)];
        o << " " << id;
        if (has_uv && has_n) o << "/" << id << "/" << id;
        else if (has_uv) o << "/" << id;
        else if (has_n) o << "//" << id;
      }
      o << "\n";
    }
    base += m.positions.size();
  }
  out_text = o.str();
  return {};
}

Error export_obj_file(const Project& p, const std::string& path,
                      std::vector<std::string>* notes) {
  std::string text;
  Error e = export_obj(p, text, notes);
  if (!e.ok()) return e;
  std::ofstream f(path, std::ios::binary);
  if (!f) return err(ErrorCode::IoError, "cannot write " + path);
  f << text;
  return f.good() ? Error{} : err(ErrorCode::IoError, "write failed " + path);
}

// ---------------- LOD: quadric error metric edge collapse ----------------
namespace {
// Symmetric 4x4 quadric stored as 10 coefficients.
struct Quadric {
  double q[10] = {};
  void add_plane(Vec3 n, double d, double w) {
    double v[4] = {n.x, n.y, n.z, d};
    int idx = 0;
    for (int i = 0; i < 4; ++i)
      for (int j = i; j < 4; ++j) q[idx++] += w * v[i] * v[j];
  }
  void add(const Quadric& o) { for (int i = 0; i < 10; ++i) q[i] += o.q[i]; }
  double eval(Vec3 p) const {
    double v[4] = {p.x, p.y, p.z, 1.0};
    double s = 0;
    int idx = 0;
    for (int i = 0; i < 4; ++i)
      for (int j = i; j < 4; ++j) s += (i == j ? 1.0 : 2.0) * q[idx++] * v[i] * v[j];
    return s;
  }
};

double point_tri_dist2(Vec3 p, Vec3 a, Vec3 b, Vec3 c) {
  // Ericson closest-point-on-triangle.
  Vec3 ab = b - a, ac = c - a, ap = p - a;
  double d1 = dot(ab, ap), d2 = dot(ac, ap);
  Vec3 closest;
  if (d1 <= 0 && d2 <= 0) closest = a;
  else {
    Vec3 bp = p - b;
    double d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0 && d4 <= d3) closest = b;
    else {
      double vc = d1 * d4 - d3 * d2;
      if (vc <= 0 && d1 >= 0 && d3 <= 0) {
        double t = d1 / (d1 - d3);
        closest = a + ab * t;
      } else {
        Vec3 cp = p - c;
        double d5 = dot(ab, cp), d6 = dot(ac, cp);
        if (d6 >= 0 && d5 <= d6) closest = c;
        else {
          double vb = d5 * d2 - d1 * d6;
          if (vb <= 0 && d2 >= 0 && d6 <= 0) {
            double t = d2 / (d2 - d6);
            closest = a + ac * t;
          } else {
            double va = d3 * d6 - d5 * d4;
            if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) {
              double t = (d4 - d3) / ((d4 - d3) + (d5 - d6));
              closest = b + (c - b) * t;
            } else {
              double denom = 1.0 / (va + vb + vc);
              closest = a + ab * (vb * denom) + ac * (vc * denom);
            }
          }
        }
      }
    }
  }
  Vec3 d = p - closest;
  return dot(d, d);
}

Mesh decimate_mesh(const Mesh& src, size_t target_faces, size_t& collapses) {
  Mesh m = src;
  collapses = 0;
  if (m.face_count() <= target_faces) return m;
  size_t n = m.positions.size();
  std::vector<Quadric> quad(n);
  for (size_t f = 0; f < m.face_count(); ++f) {
    uint32_t ia = m.indices[f * 3], ib = m.indices[f * 3 + 1], ic = m.indices[f * 3 + 2];
    if (ia >= n || ib >= n || ic >= n) continue;
    Vec3 a = m.positions[ia], b = m.positions[ib], c = m.positions[ic];
    Vec3 cr = cross(b - a, c - a);
    double area2 = length(cr);
    if (area2 < 1e-14) continue;
    Vec3 nrm = cr * (1.0 / area2);
    double d = -dot(nrm, a);
    for (uint32_t id : {ia, ib, ic}) quad[id].add_plane(nrm, d, area2 * 0.5);
  }
  std::vector<char> alive_v(n, 1);
  std::vector<std::array<uint32_t, 3>> faces;
  for (size_t f = 0; f < m.face_count(); ++f)
    faces.push_back({m.indices[f * 3], m.indices[f * 3 + 1], m.indices[f * 3 + 2]});
  auto live_faces = [&] {
    size_t c = 0;
    for (auto& f : faces)
      if (f[0] != f[1] && f[1] != f[2] && f[0] != f[2]) ++c;
    return c;
  };
  bool has_uv = m.uvs.size() == n;
  while (live_faces() > target_faces) {
    // Collect candidate edges from live faces; pick min QEM cost.
    std::set<std::pair<uint32_t, uint32_t>> edges;
    for (auto& f : faces) {
      if (f[0] == f[1] || f[1] == f[2] || f[0] == f[2]) continue;
      for (int k = 0; k < 3; ++k) {
        uint32_t a = f[size_t(k)], b = f[size_t((k + 1) % 3)];
        if (a > b) std::swap(a, b);
        edges.emplace(a, b);
      }
    }
    if (edges.empty()) break;
    double best_cost = 1e300;
    uint32_t best_a = 0, best_b = 0;
    Vec3 best_p{};
    for (auto& e : edges) {
      Quadric q = quad[e.first];
      q.add(quad[e.second]);
      // Candidate placements: midpoint and both endpoints (stable subset
      // of the full QEM optimum; cost is the true quadric value).
      Vec3 cands[3] = {(m.positions[e.first] + m.positions[e.second]) * 0.5,
                       m.positions[e.first], m.positions[e.second]};
      for (auto& cp : cands) {
        double cost = q.eval(cp);
        if (cost < best_cost) {
          best_cost = cost;
          best_a = e.first;
          best_b = e.second;
          best_p = cp;
        }
      }
    }
    // Collapse best_b into best_a at best_p.
    if (has_uv)
      m.uvs[best_a] = {(m.uvs[best_a].x + m.uvs[best_b].x) * 0.5,
                       (m.uvs[best_a].y + m.uvs[best_b].y) * 0.5};
    m.positions[best_a] = best_p;
    quad[best_a].add(quad[best_b]);
    alive_v[best_b] = 0;
    for (auto& f : faces)
      for (auto& id : f)
        if (id == best_b) id = best_a;
    ++collapses;
  }
  // Compact: drop dead/isolated vertices, remap, drop degenerate faces.
  std::vector<char> used(n, 0);
  for (auto& f : faces)
    if (f[0] != f[1] && f[1] != f[2] && f[0] != f[2])
      for (auto id : f) used[id] = 1;
  std::vector<uint32_t> remap(n, UINT32_MAX);
  Mesh out;
  out.name = m.name;
  out.material_index = m.material_index;
  out.closed_use = m.closed_use;
  bool has_joints = m.joints.size() == n && m.weights.size() == n;
  for (size_t i = 0; i < n; ++i) {
    if (!used[i]) continue;
    remap[i] = uint32_t(out.positions.size());
    out.positions.push_back(m.positions[i]);
    if (has_uv) out.uvs.push_back(m.uvs[i]);
    if (has_joints) {
      out.joints.push_back(m.joints[i]);
      out.weights.push_back(m.weights[i]);
    }
  }
  for (auto& f : faces) {
    if (f[0] == f[1] || f[1] == f[2] || f[0] == f[2]) continue;
    out.indices.push_back(remap[f[0]]);
    out.indices.push_back(remap[f[1]]);
    out.indices.push_back(remap[f[2]]);
  }
  compute_vertex_normals(out);
  return out;
}
}  // namespace

std::string LodReport::to_json() const {
  json j = {{"faces_before", faces_before},
            {"faces_after", faces_after},
            {"vertices_before", vertices_before},
            {"vertices_after", vertices_after},
            {"collapses", collapses},
            {"target_ratio", target_ratio},
            {"error_mean", error_mean},
            {"error_max", error_max},
            {"error_samples", error_samples},
            {"error_metric", "sampled original vertices to simplified surface, world units"}};
  return j.dump(2);
}

Result<Project> generate_lod(const Project& p, double ratio, LodReport* report) {
  Result<Project> res;
  if (!(ratio > 0.0) || ratio > 1.0) {
    res.error = err(ErrorCode::InvalidArgument, "lod_ratio_out_of_range: ratio must be in (0,1]");
    return res;
  }
  Project out = p;
  LodReport rep;
  rep.target_ratio = ratio;
  double err_sum = 0;
  for (size_t mi = 0; mi < p.meshes.size(); ++mi) {
    const Mesh& src = p.meshes[mi];
    rep.faces_before += src.face_count();
    rep.vertices_before += src.vertex_count();
    size_t target = std::max<size_t>(4, size_t(std::llround(double(src.face_count()) * ratio)));
    size_t collapses = 0;
    Mesh dec = (ratio >= 1.0) ? src : decimate_mesh(src, target, collapses);
    rep.collapses += collapses;
    rep.faces_after += dec.face_count();
    rep.vertices_after += dec.vertex_count();
    // Measured error: sampled original vertices -> simplified surface.
    if (!dec.indices.empty() && !src.positions.empty()) {
      size_t stride = std::max<size_t>(1, src.positions.size() / 2000);
      for (size_t vi = 0; vi < src.positions.size(); vi += stride) {
        double best = 1e300;
        for (size_t f = 0; f < dec.face_count(); ++f) {
          double d2 = point_tri_dist2(src.positions[vi], dec.positions[dec.indices[f * 3]],
                                      dec.positions[dec.indices[f * 3 + 1]],
                                      dec.positions[dec.indices[f * 3 + 2]]);
          if (d2 < best) best = d2;
        }
        double d = std::sqrt(best);
        err_sum += d;
        rep.error_max = std::max(rep.error_max, d);
        ++rep.error_samples;
      }
    }
    out.meshes[mi] = std::move(dec);
  }
  rep.error_mean = rep.error_samples ? err_sum / double(rep.error_samples) : 0;
  if (report) *report = rep;
  res.value = std::move(out);
  return res;
}

// ---------------- Engine pack: contract five steps, local library ----------------
namespace {
std::string utc_now_iso() {
  std::time_t t = std::time(nullptr);
  std::tm tm{};
  gmtime_r(&t, &tm);
  char buf[32];
  std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
  return buf;
}
std::string uuid_from_hex(const std::string& hex) {
  std::string h = hex.size() >= 32 ? hex.substr(0, 32) : hex;
  while (h.size() < 32) h += "0";
  return h.substr(0, 8) + "-" + h.substr(8, 4) + "-4" + h.substr(13, 3) + "-a" +
         h.substr(17, 3) + "-" + h.substr(20, 12);
}
bool write_bytes_atomic(const fs::path& path, const void* data, size_t size) {
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  fs::path tmp = path;
  tmp += ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(data), std::streamsize(size));
    f.flush();
    if (!f.good()) return false;
  }
  fs::rename(tmp, path, ec);
  return !ec;
}
bool write_text_atomic2(const fs::path& path, const std::string& text) {
  return write_bytes_atomic(path, text.data(), text.size());
}
json read_json_file(const fs::path& path, bool& ok) {
  std::ifstream f(path, std::ios::binary);
  if (!f) { ok = false; return json::object(); }
  std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  json j = json::parse(text, nullptr, false);
  ok = !j.is_discarded();
  return ok ? j : json::object();
}
void append_audit(const fs::path& lib, const json& rec) {
  std::error_code ec;
  fs::create_directories(lib, ec);
  std::ofstream f(lib / "audit.jsonl", std::ios::app);
  if (f) f << rec.dump() << "\n";
}
}  // namespace

std::string PackResult::to_json() const {
  json j = {{"ok", ok()},
            {"engine_asset_id", engine_asset_id},
            {"source_asset_id", source_asset_id},
            {"content_hash", content_hash},
            {"manifest_ref", manifest_ref},
            {"state", state},
            {"deduplicated", deduplicated},
            {"superseded_engine_asset_id", superseded_engine_asset_id},
            {"validation_status", validation.status()}};
  if (!ok()) j["error"] = error.message;
  return j.dump(2);
}

PackResult pack_project(const Project& p, const std::string& library_dir,
                        const PackOptions& opts) {
  PackResult res;
  fs::path lib(library_dir);
  res.source_asset_id =
      uuid_from_hex(sha256_hex("weft.model.forge|asset|" + p.name + "|" + p.schema_version));
  // Export first (validation engine always runs inside export_glb).
  std::vector<uint8_t> glb;
  ExportResult ex = export_glb(p, glb, false);
  res.validation = ex.validation;
  res.content_hash = ex.content_hash;
  if (!ex.ok()) {
    res.error = ex.error;
    return res;
  }
  json manifest = json::parse(ex.manifest_json, nullptr, false);
  // Step 1: manifest pre-check (version, required fields, validation, license).
  if (manifest.is_discarded() || !manifest.contains("asset_id") ||
      !manifest.contains("content_hash") || !manifest.contains("validation_status")) {
    res.error = err(ErrorCode::SchemaViolation, "pack_step1_manifest_invalid: required field missing");
    return res;
  }
  std::string vstatus = manifest.value("validation_status", "");
  if (vstatus == "failed" || (vstatus == "passed_with_warnings" && !opts.allow_warnings)) {
    res.error = err(ErrorCode::ValidationFailed,
                    "pack_step1_validation_rejected: validation_status=" + vstatus);
    return res;
  }
  std::string license = manifest.value("license", json::object()).value("spdx_or_custom", "");
  if (license.empty()) {
    res.error = err(ErrorCode::LicenseBlocked, "pack_step1_license_unresolvable");
    return res;
  }
  // Step 2: hash check (recompute over the exact bytes to be staged).
  if (sha256_hex(glb) != res.content_hash ||
      manifest.value("content_hash", "") != res.content_hash) {
    res.error = err(ErrorCode::CorruptData, "pack_step2_asset_corrupt: content_hash mismatch");
    return res;
  }
  res.engine_asset_id =
      sha256_hex(res.content_hash + "|" + opts.kind + "|" + opts.cook_version);
  // Idempotency (import layer): same version already active -> return it.
  bool refs_ok = false;
  json refs = read_json_file(lib / "references.json", refs_ok);
  if (!refs_ok) refs = {{"records", json::array()}};
  for (auto& r : refs["records"]) {
    if (r.value("engine_asset_id", "") == res.engine_asset_id &&
        r.value("state", "") == "active") {
      res.state = "active";
      res.deduplicated = true;
      res.manifest_ref = r.value("manifest_ref", "");
      return res;
    }
    if (r.value("engine_asset_id", "") == res.engine_asset_id &&
        r.value("state", "") == "retired") {
      res.error = err(ErrorCode::ValidationFailed, "asset_retired: explicit revive required");
      return res;
    }
  }
  // Step 3: staging transaction (isolated dir, PREPARED record).
  std::string txn_id = uuid_from_hex(
      sha256_hex(res.engine_asset_id + "|" + utc_now_iso() + "|" + opts.actor_id));
  fs::path staging = lib / "staging" / txn_id;
  std::error_code ec;
  fs::create_directories(staging, ec);
  json txn = {{"txn_id", txn_id},
              {"state", "PREPARED"},
              {"source_lab_id", "weft.model.forge"},
              {"source_asset_id", res.source_asset_id},
              {"content_hash", res.content_hash},
              {"engine_asset_id", res.engine_asset_id},
              {"created_at", utc_now_iso()}};
  auto abort_txn = [&](Error e) {
    txn["state"] = "ABORTED";
    write_text_atomic2(staging / "txn.json", txn.dump(2));
    fs::remove_all(staging, ec);
    res.error = e;
    return res;
  };
  if (!write_text_atomic2(staging / "txn.json", txn.dump(2)) ||
      !write_bytes_atomic(staging / "asset.glb", glb.data(), glb.size()) ||
      !write_text_atomic2(staging / "manifest.json", ex.manifest_json) ||
      !write_text_atomic2(staging / "validation_report.json", ex.validation.to_json()))
    return abort_txn(err(ErrorCode::IoError, "pack_step3_staging_write_failed"));
  // Step 4: validate_and_register gate (re-import staged bytes + validate;
  // no bypass path).
  {
    std::ifstream f(staging / "asset.glb", std::ios::binary);
    std::vector<uint8_t> staged((std::istreambuf_iterator<char>(f)),
                                 std::istreambuf_iterator<char>());
    if (sha256_hex(staged) != res.content_hash)
      return abort_txn(err(ErrorCode::CorruptData, "pack_step4_asset_corrupt: staged hash mismatch"));
    ImportResult re = import_glb(staged, p.name);
    if (!re.ok())
      return abort_txn(err(ErrorCode::ValidationFailed,
                           "pack_step4_register_rejected: reimport " + re.report.message));
    ValidationReport vr = validate_project(*re.project);
    if (vr.blocker_count() > 0)
      return abort_txn(err(ErrorCode::ValidationFailed,
                           "pack_step4_register_rejected: blockers=" +
                               std::to_string(vr.blocker_count())));
  }
  // Step 5: persist copy + reference record, atomic switch of active.
  fs::path asset_dir = lib / "assets" / res.engine_asset_id;
  fs::create_directories(asset_dir, ec);
  if (!write_bytes_atomic(asset_dir / "asset.glb", glb.data(), glb.size()) ||
      !write_text_atomic2(asset_dir / "manifest.json", ex.manifest_json) ||
      !write_text_atomic2(asset_dir / "validation_report.json", ex.validation.to_json()))
    return abort_txn(err(ErrorCode::IoError, "pack_step5_persist_failed"));
  res.manifest_ref = "assets/" + res.engine_asset_id + "/manifest.json";
  std::string now = utc_now_iso();
  for (auto& r : refs["records"]) {
    if (r.value("source_asset_id", "") == res.source_asset_id &&
        r.value("state", "") == "active") {
      r["state"] = "superseded";
      res.superseded_engine_asset_id = r.value("engine_asset_id", "");
    }
  }
  json rec = {{"engine_asset_id", res.engine_asset_id},
              {"source_lab_id", "weft.model.forge"},
              {"source_asset_id", res.source_asset_id},
              {"source_project_id", p.name},
              {"content_hash", res.content_hash},
              {"manifest_ref", res.manifest_ref},
              {"kind", opts.kind},
              {"cook_version", opts.cook_version},
              {"validation_status", vstatus},
              {"license_id", license},
              {"ai_generated", false},
              {"commercial_isolation", false},
              {"state", "active"},
              {"supersedes", res.superseded_engine_asset_id},
              {"imported_at", now},
              {"switched_at", now},
              {"switch_reason", res.superseded_engine_asset_id.empty() ? "import" : "update"},
              {"audit_ref", {{"seq", 0}, {"chain_head", res.content_hash},
                             {"actor_id", opts.actor_id}, {"actor_kind", "human"}}},
              {"txn_id", txn_id}};
  refs["records"].push_back(rec);
  // Switch point: single atomic rename of references.json.
  if (!write_text_atomic2(lib / "references.json", refs.dump(2)))
    return abort_txn(err(ErrorCode::IoError, "pack_step5_switch_failed"));
  txn["state"] = "COMMITTED";
  write_text_atomic2(staging / "txn.json", txn.dump(2));
  fs::remove_all(staging, ec);
  append_audit(lib, {{"ts", now},
                     {"action", "pack_import"},
                     {"engine_asset_id", res.engine_asset_id},
                     {"source_asset_id", res.source_asset_id},
                     {"content_hash", res.content_hash},
                     {"switch_reason", rec["switch_reason"]},
                     {"supersedes", res.superseded_engine_asset_id},
                     {"actor_id", opts.actor_id},
                     {"txn_id", txn_id}});
  res.state = "active";
  return res;
}

PackResult pack_rollback(const std::string& library_dir, const std::string& source_asset_id,
                         const std::string& engine_asset_id) {
  PackResult res;
  res.source_asset_id = source_asset_id;
  res.engine_asset_id = engine_asset_id;
  fs::path lib(library_dir);
  bool ok = false;
  json refs = read_json_file(lib / "references.json", ok);
  if (!ok) {
    res.error = err(ErrorCode::NotFound, "rollback_no_references: " + library_dir);
    return res;
  }
  json* target = nullptr;
  for (auto& r : refs["records"])
    if (r.value("engine_asset_id", "") == engine_asset_id &&
        r.value("source_asset_id", "") == source_asset_id)
      target = &r;
  if (!target) {
    res.error = err(ErrorCode::NotFound, "rollback_record_not_found: " + engine_asset_id);
    return res;
  }
  if ((*target).value("state", "") == "retired") {
    res.error = err(ErrorCode::ValidationFailed, "asset_retired: rollback refused");
    return res;
  }
  // Verify the copy still hashes to the record before switching.
  std::ifstream f(lib / "assets" / engine_asset_id / "asset.glb", std::ios::binary);
  if (!f) {
    res.error = err(ErrorCode::CorruptData, "rollback_copy_missing: " + engine_asset_id);
    return res;
  }
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)),
                              std::istreambuf_iterator<char>());
  res.content_hash = (*target).value("content_hash", "");
  if (sha256_hex(bytes) != res.content_hash) {
    res.error = err(ErrorCode::CorruptData, "rollback_asset_corrupt: hash mismatch");
    return res;
  }
  for (auto& r : refs["records"])
    if (r.value("source_asset_id", "") == source_asset_id &&
        r.value("state", "") == "active" &&
        r.value("engine_asset_id", "") != engine_asset_id) {
      r["state"] = "superseded";
      res.superseded_engine_asset_id = r.value("engine_asset_id", "");
    }
  (*target)["state"] = "active";
  (*target)["switched_at"] = utc_now_iso();
  (*target)["switch_reason"] = "rollback";
  res.manifest_ref = (*target).value("manifest_ref", "");
  if (!write_text_atomic2(lib / "references.json", refs.dump(2))) {
    res.error = err(ErrorCode::IoError, "rollback_switch_failed");
    return res;
  }
  append_audit(lib, {{"ts", utc_now_iso()},
                     {"action", "pack_rollback"},
                     {"engine_asset_id", engine_asset_id},
                     {"source_asset_id", source_asset_id},
                     {"switch_reason", "rollback"}});
  res.state = "active";
  return res;
}

}  // namespace wmf
