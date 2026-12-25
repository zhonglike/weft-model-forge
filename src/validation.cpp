#include "wmf/validation.hpp"
#include "wmf/geometry.hpp"
#include <nlohmann/json.hpp>
#include <cmath>
#include <set>

namespace wmf {
namespace {
using nlohmann::json;

Finding F(const char* rule, Severity sev, std::string loc, std::string msg,
          const char* kref, const char* fix) {
  return {rule, sev, std::move(loc), std::move(msg), kref, fix};
}

bool seg_intersect(Vec2 p1, Vec2 p2, Vec2 p3, Vec2 p4) {
  // Proper interior crossing only: touching at endpoints/edges is not overlap.
  auto cr = [](Vec2 a, Vec2 b, Vec2 c) {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
  };
  const double eps = 1e-12;
  double d1 = cr(p3, p4, p1), d2 = cr(p3, p4, p2), d3 = cr(p1, p2, p3), d4 = cr(p1, p2, p4);
  return ((d1 > eps && d2 < -eps) || (d1 < -eps && d2 > eps)) &&
         ((d3 > eps && d4 < -eps) || (d3 < -eps && d4 > eps));
}

bool point_in_tri(Vec2 p, Vec2 a, Vec2 b, Vec2 c) {
  // Strict interior only (boundary does not count as overlap).
  auto cr = [](Vec2 u, Vec2 v, Vec2 w) { return (v.x - u.x) * (w.y - u.y) - (v.y - u.y) * (w.x - u.x); };
  const double eps = 1e-12;
  double d1 = cr(a, b, p), d2 = cr(b, c, p), d3 = cr(c, a, p);
  return (d1 > eps && d2 > eps && d3 > eps) || (d1 < -eps && d2 < -eps && d3 < -eps);
}

bool tri_overlap(Vec2 a[3], Vec2 b[3]) {
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      if (seg_intersect(a[i], a[(i + 1) % 3], b[j], b[(j + 1) % 3])) return true;
  return point_in_tri(a[0], b[0], b[1], b[2]) || point_in_tri(b[0], a[0], a[1], a[2]);
}

}  // namespace

double uv_triangle_area(const Mesh& m, size_t face) {
  if (m.uvs.size() != m.positions.size()) return 0;
  if (m.indices[face * 3] >= m.uvs.size() || m.indices[face * 3 + 1] >= m.uvs.size() ||
      m.indices[face * 3 + 2] >= m.uvs.size()) return 0;
  Vec2 a = m.uvs[m.indices[face * 3]], b = m.uvs[m.indices[face * 3 + 1]], c = m.uvs[m.indices[face * 3 + 2]];
  return std::abs((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)) / 2;
}

size_t count_uv_overlaps(const Mesh& m, size_t pair_cap) {
  if (m.uvs.size() != m.positions.size()) return 0;
  size_t overlaps = 0, pairs = 0;
  for (size_t i = 0; i < m.face_count(); ++i) {
    if (uv_triangle_area(m, i) <= 0) continue;
    Vec2 a[3] = {m.uvs[m.indices[i * 3]], m.uvs[m.indices[i * 3 + 1]], m.uvs[m.indices[i * 3 + 2]]};
    for (size_t j = i + 1; j < m.face_count(); ++j) {
      if (++pairs > pair_cap) return overlaps;
      // Skip triangles sharing a vertex (adjacent UV triangles touch legitimately).
      bool shared = false;
      for (int x = 0; x < 3; ++x)
        for (int y = 0; y < 3; ++y)
          if (m.indices[i * 3 + x] == m.indices[j * 3 + y]) shared = true;
      if (shared) continue;
      if (uv_triangle_area(m, j) <= 0) continue;
      Vec2 b[3] = {m.uvs[m.indices[j * 3]], m.uvs[m.indices[j * 3 + 1]], m.uvs[m.indices[j * 3 + 2]]};
      if (tri_overlap(a, b)) overlaps++;
    }
  }
  return overlaps;
}

UvMetrics uv_metrics(const Mesh& m, double reference_texture_px) {
  UvMetrics out;
  out.overlap_pairs = count_uv_overlaps(m);
  if (m.uvs.size() != m.positions.size() || m.positions.empty()) return out;
  double min_ratio = 1e300, max_ratio = 0, sum_ratio = 0;
  double min_td = 1e300, max_td = 0, sum_td = 0;
  for (size_t f = 0; f < m.face_count(); ++f) {
    if (m.indices[f * 3] >= m.positions.size() || m.indices[f * 3 + 1] >= m.positions.size() ||
        m.indices[f * 3 + 2] >= m.positions.size()) continue;
    double a3 = length(face_normal(m, f)) / 2;
    double auv = uv_triangle_area(m, f);
    if (a3 <= 0 || auv <= 0) continue;
    double ratio = a3 / auv;
    double td = std::sqrt(auv / a3) * reference_texture_px;
    min_ratio = std::min(min_ratio, ratio);
    max_ratio = std::max(max_ratio, ratio);
    sum_ratio += ratio;
    min_td = std::min(min_td, td);
    max_td = std::max(max_td, td);
    sum_td += td;
    out.measured_faces++;
  }
  if (out.measured_faces > 0) {
    out.min_area_ratio = min_ratio;
    out.max_area_ratio = max_ratio;
    out.mean_area_ratio = sum_ratio / double(out.measured_faces);
    out.variance_ratio = min_ratio > 0 ? max_ratio / min_ratio : 1.0;
    out.min_texel_density = min_td;
    out.max_texel_density = max_td;
    out.mean_texel_density = sum_td / double(out.measured_faces);
  }
  return out;
}

size_t ValidationReport::blocker_count() const {
  size_t n = 0;
  for (auto& f : findings) if (f.severity == Severity::Blocker) n++;
  return n;
}
size_t ValidationReport::warning_count() const {
  size_t n = 0;
  for (auto& f : findings) if (f.severity == Severity::Warning) n++;
  return n;
}
std::string ValidationReport::status() const {
  if (blocker_count() > 0) return "failed";
  if (warning_count() > 0) return "passed_with_warnings";
  return "passed";
}

const std::vector<RuleInfo>& rule_registry() {
  static const std::vector<RuleInfo> rules = {
      {"V-MESH-01", Severity::Blocker, false, "KB-TOPO-01", "", ""},
      {"V-MESH-02", Severity::Blocker, false, "KB-TOPO-02", "", ""},
      {"V-MESH-04", Severity::Warning, false, "KB-TOPO-02", "", ""},
      {"V-TOPO-01", Severity::Blocker, false, "KB-TOPO-03", "", ""},
      {"V-TOPO-02", Severity::Blocker, false, "KB-TOPO-03", "", ""},
      {"V-TOPO-03", Severity::Warning, false, "KB-TOPO-04", "", ""},
      {"V-TOPO-04", Severity::Blocker, false, "KB-TOPO-05", "", ""},
      {"V-TOPO-05", Severity::Blocker, true, "KB-TOPO-06",
       "self-intersection / coplanar-overlap detection needs spatial acceleration not yet in the kernel",
       "positive + negative samples and regression tests; must land before claiming complete topology validation"},
      {"V-NORM-01", Severity::Blocker, false, "KB-NORM-01", "", ""},
      {"V-NORM-02", Severity::Blocker, false, "KB-NORM-02", "", ""},
      {"V-UV-01", Severity::Blocker, false, "KB-UV-01", "", ""},
      {"V-UV-02", Severity::Blocker, false, "KB-UV-02", "", ""},
      {"V-UV-03", Severity::Warning, false, "KB-UV-03", "", ""},
      {"V-MAT-02", Severity::Warning, false, "KB-PBR-02", "", ""},
      {"V-MAT-03", Severity::Blocker, false, "KB-PBR-01", "", ""},
      {"V-SKIN-01", Severity::Blocker, false, "KB-SKIN-01", "", ""},
      {"V-SKIN-03", Severity::Blocker, false, "KB-SKIN-01", "", ""},
      {"V-SKIN-04", Severity::Blocker, false, "KB-SKIN-02", "", ""},
      {"V-LOD-01", Severity::Blocker, true, "KB-LOD-01",
       "LOD chain data model not in Phase 1 scope",
       "LOD hierarchy/degeneration/error-bound/import-export consistency checks with failure samples, before LOD enters the production path"},
      {"V-LIC-01", Severity::Blocker, false, "KB-LIC-01", "", ""},
  };
  return rules;
}

std::string ValidationReport::to_json() const {
  json j;
  j["validation_rules_version"] = validation_rules_version;
  j["knowledge_version"] = knowledge_version;
  j["status"] = status();
  j["qualified"] = qualified();
  j["blocker_count"] = blocker_count();
  j["warning_count"] = warning_count();
  json cov;
  cov["rule_set"] = validation_rules_version;
  cov["implemented"] = implemented_rules;
  cov["deferred"] = deferred_rules;
  cov["executed"] = executed_rules;
  cov["not_applicable"] = not_applicable_rules;
  cov["execution_result"] = status();
  cov["note"] = "PASS covers only executed applicable implemented rules; deferred rules are not passed";
  j["rule_coverage"] = cov;
  j["findings"] = json::array();
  for (auto& f : findings) {
    j["findings"].push_back({
        {"rule_id", f.rule_id},
        {"severity", f.severity == Severity::Blocker ? "blocker" : f.severity == Severity::Warning ? "warning" : "info"},
        {"location", f.location}, {"message", f.message},
        {"knowledge_ref", f.knowledge_ref}, {"fix_suggestion", f.fix_suggestion}});
  }
  return j.dump(2);
}

ValidationReport validate_project(const Project& p) {
  ValidationReport rep;
  auto& out = rep.findings;

  // Rule coverage tracking (verdict §B): applicable rules are "executed";
  // implemented-but-inapplicable rules are listed, never silently passed.
  std::set<std::string> applicable;
  auto mark = [&](const char* id) { applicable.insert(id); };
  for (auto& r : rule_registry()) {
    (r.deferred ? rep.deferred_rules : rep.implemented_rules).push_back(r.id);
  }
  mark("V-LIC-01");
  if (!p.materials.empty()) { mark("V-MAT-02"); mark("V-MAT-03"); }
  if (!p.skeleton.empty()) mark("V-SKIN-04");
  for (auto& m : p.meshes) {
    if (!m.positions.empty() && !m.indices.empty()) {
      mark("V-MESH-01"); mark("V-MESH-02"); mark("V-MESH-04");
      mark("V-TOPO-01"); mark("V-TOPO-02"); mark("V-TOPO-03"); mark("V-TOPO-04");
      mark("V-NORM-01");
    } else {
      mark("V-MESH-01");
    }
    bool mat_ok = m.material_index >= 0 && m.material_index < int32_t(p.materials.size());
    if (mat_ok && !p.materials[m.material_index].normal_texture.empty()) mark("V-NORM-02");
    if (mat_ok && (!p.materials[m.material_index].base_color_texture.empty() ||
                   !p.materials[m.material_index].normal_texture.empty())) mark("V-UV-01");
    if (m.uvs.size() == m.positions.size() && !m.positions.empty()) { mark("V-UV-02"); mark("V-UV-03"); }
    if (!m.weights.empty()) { mark("V-SKIN-01"); mark("V-SKIN-03"); }
  }
  for (auto& id : rep.implemented_rules)
    (applicable.count(id) ? rep.executed_rules : rep.not_applicable_rules).push_back(id);

  // V-LIC-01 license gate (HF-03)
  if (p.license_spdx.empty() || p.license_commercial_use == "unverified")
    out.push_back(F("V-LIC-01", Severity::Blocker, "project.license",
                    "project license record missing or unverified", "KB-LIC-01", "complete license review"));
  for (auto& u : p.unreviewed_assets)
    out.push_back(F("V-LIC-01", Severity::Blocker, "project.unreviewed_assets",
                    "unreviewed third-party asset: " + u, "KB-LIC-01", "review license or remove asset"));

  // Material rules
  for (size_t i = 0; i < p.materials.size(); ++i) {
    auto& m = p.materials[i];
    std::string loc = "material[" + std::to_string(i) + "]";
    if (m.metallic < 0 || m.metallic > 1 || m.roughness < 0 || m.roughness > 1)
      out.push_back(F("V-MAT-03", Severity::Blocker, loc, "PBR parameter out of [0,1] range", "KB-PBR-01", "clamp parameters"));
    if ((!m.base_color_texture.empty() || !m.normal_texture.empty()) && !m.color_space_marked)
      out.push_back(F("V-MAT-02", Severity::Warning, loc, "texture color space not marked", "KB-PBR-02", "mark sRGB/linear per channel"));
    if (m.license_spdx.empty() && (!m.base_color_texture.empty() || !m.normal_texture.empty() || !m.metallic_roughness_texture.empty()))
      out.push_back(F("V-LIC-01", Severity::Blocker, loc, "textured material without license record", "KB-LIC-01", "record texture license"));
  }

  // Skeleton rules
  for (size_t i = 0; i < p.skeleton.size(); ++i) {
    auto& b = p.skeleton[i];
    if (b.parent >= int32_t(p.skeleton.size()) || b.parent == int32_t(i))
      out.push_back(F("V-SKIN-04", Severity::Blocker, "skeleton[" + std::to_string(i) + "]",
                      "invalid bone parent", "KB-SKIN-02", "fix hierarchy"));
    // cycle check
    std::set<int32_t> seen;
    int32_t cur = int32_t(i);
    while (cur >= 0 && cur < int32_t(p.skeleton.size())) {
      if (!seen.insert(cur).second) {
        out.push_back(F("V-SKIN-04", Severity::Blocker, "skeleton[" + std::to_string(i) + "]",
                        "bone hierarchy cycle", "KB-SKIN-02", "fix hierarchy"));
        break;
      }
      cur = p.skeleton[cur].parent;
    }
  }

  for (size_t mi = 0; mi < p.meshes.size(); ++mi) {
    const Mesh& m = p.meshes[mi];
    std::string base = "mesh[" + std::to_string(mi) + "]";
    if (m.positions.empty() || m.indices.empty()) {
      out.push_back(F("V-MESH-01", Severity::Blocker, base, "empty mesh", "KB-TOPO-01", "remove or populate mesh"));
      continue;
    }
    TopologyReport topo = analyze_topology(m);
    for (uint32_t f : topo.out_of_range_faces)
      out.push_back(F("V-MESH-01", Severity::Blocker, base + ".face[" + std::to_string(f) + "]",
                      "index out of range", "KB-TOPO-01", "fix indices"));
    for (uint32_t f : topo.degenerate_faces)
      out.push_back(F("V-MESH-02", Severity::Blocker, base + ".face[" + std::to_string(f) + "]",
                      "degenerate face (zero area or repeated index)", "KB-TOPO-02", "delete degenerate face"));
    for (auto& e : topo.nonmanifold_edges)
      out.push_back(F("V-TOPO-01", Severity::Blocker,
                      base + ".edge(" + std::to_string(e.first) + "," + std::to_string(e.second) + ")",
                      "non-manifold edge shared by >2 faces", "KB-TOPO-03", "split or retopologize"));
    for (uint32_t v : topo.nonmanifold_vertices)
      out.push_back(F("V-TOPO-02", Severity::Blocker, base + ".vertex[" + std::to_string(v) + "]",
                      "non-manifold vertex (disconnected face fan)", "KB-TOPO-03", "split vertex"));
    if (!topo.boundary_edges.empty())
      out.push_back(F("V-TOPO-03", m.closed_use ? Severity::Blocker : Severity::Warning, base,
                      std::to_string(topo.boundary_edges.size()) + " boundary edges (open mesh)",
                      "KB-TOPO-04", "close holes or mark open use"));
    for (uint32_t f : topo.inconsistent_faces)
      out.push_back(F("V-TOPO-04", Severity::Blocker, base + ".face[" + std::to_string(f) + "]",
                      "inconsistent winding on shared edge", "KB-TOPO-05", "unify winding per connected region"));
    for (uint32_t v : topo.isolated_vertices)
      out.push_back(F("V-MESH-04", Severity::Warning, base + ".vertex[" + std::to_string(v) + "]",
                      "isolated vertex", "KB-TOPO-02", "delete or keep marked"));

    // Normals
    if (m.normals.size() != m.positions.size()) {
      out.push_back(F("V-NORM-01", Severity::Blocker, base, "vertex normals missing", "KB-NORM-01", "recompute normals"));
    } else {
      size_t bad = 0;
      for (size_t f = 0; f < m.face_count(); ++f) {
        if (m.indices[f * 3] >= m.positions.size() || m.indices[f * 3 + 1] >= m.positions.size() ||
            m.indices[f * 3 + 2] >= m.positions.size()) continue;
        Vec3 fn = face_normal(m, f);
        if (length(fn) <= 1e-14) continue;
        for (int i = 0; i < 3; ++i) {
          if (dot(normalize(fn), m.normals[m.indices[f * 3 + i]]) < -0.5) { bad++; break; }
        }
      }
      if (bad > 0)
        out.push_back(F("V-NORM-01", Severity::Blocker, base,
                        std::to_string(bad) + " faces contradict vertex normals", "KB-NORM-01", "recompute normals or flip winding"));
    }
    bool has_normal_tex = m.material_index >= 0 && m.material_index < int32_t(p.materials.size()) &&
                          !p.materials[m.material_index].normal_texture.empty();
    if (has_normal_tex && m.tangents.size() != m.positions.size())
      out.push_back(F("V-NORM-02", Severity::Blocker, base, "normal map present but tangents not computable/present",
                      "KB-NORM-02", "compute tangents or remove normal map"));

    // UV
    bool textured = m.material_index >= 0 && m.material_index < int32_t(p.materials.size()) &&
                    (!p.materials[m.material_index].base_color_texture.empty() ||
                     !p.materials[m.material_index].normal_texture.empty());
    if (textured && m.uvs.size() != m.positions.size()) {
      out.push_back(F("V-UV-01", Severity::Blocker, base, "UV set missing for textured material", "KB-UV-01", "generate base unwrap"));
    } else if (m.uvs.size() == m.positions.size()) {
      size_t overlaps = count_uv_overlaps(m);
      if (overlaps > 0)
        out.push_back(F("V-UV-02", Severity::Blocker, base,
                        std::to_string(overlaps) + " overlapping UV triangle pairs", "KB-UV-02", "repack UV islands"));
      // Stretch / texel-density variance via the shared metrics API (T-05).
      UvMetrics uvm = uv_metrics(m);
      if (uvm.measured_faces > 0 && uvm.variance_ratio > 16.0)
        out.push_back(F("V-UV-03", Severity::Warning, base,
                        "texel density variance ratio " + std::to_string(uvm.variance_ratio) + " > 16",
                        "KB-UV-03", "rescale UV islands to target density"));
    }

    // Skin weights
    if (!m.weights.empty()) {
      if (m.weights.size() != m.positions.size() || m.joints.size() != m.positions.size()) {
        out.push_back(F("V-SKIN-01", Severity::Blocker, base, "skin attribute count mismatch", "KB-SKIN-01", "fix attribute counts"));
      } else {
        for (size_t i = 0; i < m.weights.size(); ++i) {
          auto& w = m.weights[i];
          double s = w.x + w.y + w.z + w.w;
          std::string loc = base + ".vertex[" + std::to_string(i) + "]";
          if (s <= 0)
            out.push_back(F("V-SKIN-03", Severity::Blocker, loc, "unbound vertex (zero weights)", "KB-SKIN-01", "assign nearest bone"));
          else if (std::abs(s - 1.0) > 1e-4)
            out.push_back(F("V-SKIN-01", Severity::Blocker, loc, "weights not normalized (sum=" + std::to_string(s) + ")", "KB-SKIN-01", "normalize weights"));
          for (int k = 0; k < 4; ++k) {
            double wk = k == 0 ? w.x : k == 1 ? w.y : k == 2 ? w.z : w.w;
            if (wk > 0 && m.joints[i][k] >= p.skeleton.size())
              out.push_back(F("V-SKIN-03", Severity::Blocker, loc, "joint index out of skeleton range", "KB-SKIN-01", "fix joint assignment"));
          }
        }
      }
    }
  }
  return rep;
}

}  // namespace wmf
