#include "wmf/geometry.hpp"
#include <algorithm>
#include <cmath>
#include <map>
#include <set>

namespace wmf {
namespace {
constexpr double kPi = 3.14159265358979323846;

void quad(Mesh& m, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
  m.indices.insert(m.indices.end(), {a, b, c, a, c, d});
}
}  // namespace

Mesh make_box(double sx, double sy, double sz) {
  Mesh m; m.name = "box"; m.closed_use = true;
  double x = sx / 2, y = sy / 2, z = sz / 2;
  // 24 verts (per-face) for crisp normals; welded topology shares positions.
  // Faces: +Z, -Z, +X, -X, +Y, -Y with outward winding.
  struct F { Vec3 n; Vec3 c[4]; };
  F faces[6] = {
      {{0,0,1},  {{-x,-y,z},{x,-y,z},{x,y,z},{-x,y,z}}},
      {{0,0,-1}, {{x,-y,-z},{-x,-y,-z},{-x,y,-z},{x,y,-z}}},
      {{1,0,0},  {{x,-y,z},{x,-y,-z},{x,y,-z},{x,y,z}}},
      {{-1,0,0}, {{-x,-y,-z},{-x,-y,z},{-x,y,z},{-x,y,-z}}},
      {{0,1,0},  {{-x,y,z},{x,y,z},{x,y,-z},{-x,y,-z}}},
      {{0,-1,0}, {{-x,-y,-z},{x,-y,-z},{x,-y,z},{-x,-y,z}}},
  };
  for (int fi = 0; fi < 6; ++fi) {
    auto& f = faces[fi];
    uint32_t base = uint32_t(m.positions.size());
    // Atlas layout 3x2 so face UV islands never overlap (V-UV-02).
    double u0 = (fi % 3) / 3.0, v0 = (fi / 3) / 2.0;
    Vec2 uv[4] = {{u0, v0}, {u0 + 1.0 / 3, v0}, {u0 + 1.0 / 3, v0 + 0.5}, {u0, v0 + 0.5}};
    for (int i = 0; i < 4; ++i) { m.positions.push_back(f.c[i]); m.normals.push_back(f.n); m.uvs.push_back(uv[i]); }
    quad(m, base, base + 1, base + 2, base + 3);
  }
  return m;
}

Mesh make_plane(double sx, double sz, int seg_x, int seg_z) {
  Mesh m; m.name = "plane";
  for (int j = 0; j <= seg_z; ++j)
    for (int i = 0; i <= seg_x; ++i) {
      double u = double(i) / seg_x, v = double(j) / seg_z;
      m.positions.push_back({(u - 0.5) * sx, 0, (v - 0.5) * sz});
      m.normals.push_back({0, 1, 0});
      m.uvs.push_back({u, v});
    }
  int w = seg_x + 1;
  for (int j = 0; j < seg_z; ++j)
    for (int i = 0; i < seg_x; ++i) {
      uint32_t a = j * w + i, b = a + 1, c = a + w, d = c + 1;
      m.indices.insert(m.indices.end(), {a, c, b, b, c, d});
    }
  return m;
}

Mesh make_sphere(double radius, int rings, int sectors) {
  Mesh m; m.name = "sphere"; m.closed_use = true;
  // Interior rings with duplicated seam column; per-sector pole vertices so
  // UV pole fans stay disjoint and no vertex is isolated.
  auto ring_vert = [&](int r, int s) -> uint32_t {
    double phi = kPi * r / rings;
    double theta = 2 * kPi * s / sectors;
    Vec3 p{radius * std::sin(phi) * std::cos(theta), radius * std::cos(phi),
           radius * std::sin(phi) * std::sin(theta)};
    uint32_t id = uint32_t(m.positions.size());
    m.positions.push_back(p);
    m.normals.push_back(normalize(p));
    m.uvs.push_back({double(s) / sectors, double(r) / rings});
    return id;
  };
  std::vector<std::vector<uint32_t>> ring_ids;
  for (int r = 1; r < rings; ++r) {
    std::vector<uint32_t> row;
    for (int s = 0; s <= sectors; ++s) row.push_back(ring_vert(r, s));
    ring_ids.push_back(row);
  }
  // Top pole fans
  for (int s = 0; s < sectors; ++s) {
    uint32_t pole = uint32_t(m.positions.size());
    m.positions.push_back({0, radius, 0});
    m.normals.push_back({0, 1, 0});
    m.uvs.push_back({(s + 0.5) / sectors, 0});
    m.indices.insert(m.indices.end(), {pole, ring_ids[0][s + 1], ring_ids[0][s]});
  }
  // Interior quads
  for (size_t r = 0; r + 1 < ring_ids.size(); ++r)
    for (int s = 0; s < sectors; ++s) {
      uint32_t a = ring_ids[r][s], b = ring_ids[r][s + 1], c = ring_ids[r + 1][s], d = ring_ids[r + 1][s + 1];
      m.indices.insert(m.indices.end(), {a, b, c, b, d, c});
    }
  // Bottom pole fans
  auto& last = ring_ids.back();
  for (int s = 0; s < sectors; ++s) {
    uint32_t pole = uint32_t(m.positions.size());
    m.positions.push_back({0, -radius, 0});
    m.normals.push_back({0, -1, 0});
    m.uvs.push_back({(s + 0.5) / sectors, 1});
    m.indices.insert(m.indices.end(), {pole, last[s], last[s + 1]});
  }
  return m;
}

Mesh make_cylinder(double radius, double height, int sectors) {
  Mesh m; m.name = "cylinder"; m.closed_use = true;
  double h = height / 2;
  // side
  for (int s = 0; s <= sectors; ++s) {
    double t = 2 * kPi * s / sectors;
    Vec3 n{std::cos(t), 0, std::sin(t)};
    m.positions.push_back({radius * n.x, -h, radius * n.z});
    m.positions.push_back({radius * n.x, h, radius * n.z});
    m.normals.push_back(n); m.normals.push_back(n);
    // UV layout: side strip v in [0.01,0.49]; caps get separate discs
    // above it so no UV islands overlap (V-UV-02).
    m.uvs.push_back({double(s) / sectors, 0.01}); m.uvs.push_back({double(s) / sectors, 0.49});
  }
  for (int s = 0; s < sectors; ++s) {
    uint32_t a = s * 2, b = a + 1, c = a + 2, d = a + 3;
    // Outward winding (matches radial vertex normals). The previous
    // {a,c,b,b,c,d} order faced inward, contradicting the normals.
    m.indices.insert(m.indices.end(), {a, b, c, b, d, c});
  }
  // caps (fans) with dedicated ring vertices: cap normals and disc UVs.
  // Reusing side vertices here collapses cap UVs onto the v=0/1 lines
  // (V-UV-02 overlap) and mixes radial normals into cap faces (V-NORM-01).
  auto cap = [&](double y, Vec3 n, bool top) {
    // Top disc centered (0.25,0.75), bottom disc (0.75,0.75), radius 0.24:
    // disjoint from each other and from the side strip.
    double cu = top ? 0.25 : 0.75, cv = 0.75, cr = 0.24;
    uint32_t center = uint32_t(m.positions.size());
    m.positions.push_back({0, y, 0}); m.normals.push_back(n); m.uvs.push_back({cu, cv});
    uint32_t ring0 = uint32_t(m.positions.size());
    for (int s = 0; s <= sectors; ++s) {
      double t = 2 * kPi * s / sectors;
      m.positions.push_back({radius * std::cos(t), y, radius * std::sin(t)});
      m.normals.push_back(n);
      m.uvs.push_back({cu + cr * std::cos(t), cv + cr * std::sin(t)});
    }
    for (int s = 0; s < sectors; ++s) {
      uint32_t a = ring0 + s, b = ring0 + s + 1;
      if (top) m.indices.insert(m.indices.end(), {center, b, a});
      else m.indices.insert(m.indices.end(), {center, a, b});
    }
  };
  cap(h, {0, 1, 0}, true);
  cap(-h, {0, -1, 0}, false);
  return m;
}

Mesh make_cone(double radius, double height, int sectors) {
  Mesh m; m.name = "cone"; m.closed_use = true;
  double h = height / 2;
  for (int s = 0; s <= sectors; ++s) {
    double t = 2 * kPi * s / sectors;
    Vec3 base{radius * std::cos(t), -h, radius * std::sin(t)};
    Vec3 n = normalize(Vec3{std::cos(t), radius / height, std::sin(t)});
    m.positions.push_back(base);
    m.positions.push_back({0, h, 0});
    m.normals.push_back(n); m.normals.push_back(n);
    // Side strip v in [0.01,0.49]; bottom cap disc above it (V-UV-02).
    m.uvs.push_back({double(s) / sectors, 0.01}); m.uvs.push_back({double(s) / sectors, 0.49});
  }
  for (int s = 0; s < sectors; ++s) {
    uint32_t a = s * 2, b = a + 1, c = a + 2;
    // Outward winding, same fix as the cylinder side.
    m.indices.insert(m.indices.end(), {a, b, c});
  }
  // bottom cap with dedicated ring vertices (cap normals + disc UVs),
  // same reasoning as the cylinder caps.
  uint32_t bot_c = uint32_t(m.positions.size());
  m.positions.push_back({0, -h, 0}); m.normals.push_back({0, -1, 0}); m.uvs.push_back({0.5, 0.75});
  uint32_t ring0 = uint32_t(m.positions.size());
  for (int s = 0; s <= sectors; ++s) {
    double t = 2 * kPi * s / sectors;
    m.positions.push_back({radius * std::cos(t), -h, radius * std::sin(t)});
    m.normals.push_back({0, -1, 0});
    m.uvs.push_back({0.5 + 0.24 * std::cos(t), 0.75 + 0.24 * std::sin(t)});
  }
  for (int s = 0; s < sectors; ++s) {
    uint32_t a = ring0 + s, b = ring0 + s + 1;
    m.indices.insert(m.indices.end(), {bot_c, a, b});
  }
  return m;
}

Vec3 face_normal(const Mesh& m, size_t face) {
  uint32_t a = m.indices[face * 3], b = m.indices[face * 3 + 1], c = m.indices[face * 3 + 2];
  if (a >= m.positions.size() || b >= m.positions.size() || c >= m.positions.size()) return {0, 0, 0};
  return cross(m.positions[b] - m.positions[a], m.positions[c] - m.positions[a]);
}

void compute_vertex_normals(Mesh& m) {
  m.normals.assign(m.positions.size(), {0, 0, 0});
  for (size_t f = 0; f < m.face_count(); ++f) {
    Vec3 n = face_normal(m, f);
    for (int i = 0; i < 3; ++i) {
      uint32_t v = m.indices[f * 3 + i];
      if (v < m.normals.size()) m.normals[v] = m.normals[v] + n;
    }
  }
  for (auto& n : m.normals) n = normalize(n);
}

void flip_normals(Mesh& m) {
  for (size_t f = 0; f < m.face_count(); ++f) std::swap(m.indices[f * 3 + 1], m.indices[f * 3 + 2]);
  for (auto& n : m.normals) n = n * -1.0;
  for (auto& t : m.tangents) t.w = -t.w;
}

TopologyReport analyze_topology(const Mesh& m) {
  TopologyReport rep;
  rep.face_count = m.face_count();
  // Position-welded vertex ids: split vertices at identical positions (hard
  // normals, UV seams, sphere poles) are one topological vertex. Edge and
  // fan analysis runs on welded ids; degeneracy stays index/area based.
  std::vector<uint32_t> weld(m.positions.size());
  {
    std::map<std::array<long long, 3>, uint32_t> ids;
    for (size_t i = 0; i < m.positions.size(); ++i) {
      std::array<long long, 3> key{llround(m.positions[i].x * 1e9), llround(m.positions[i].y * 1e9),
                                   llround(m.positions[i].z * 1e9)};
      auto [it, inserted] = ids.try_emplace(key, uint32_t(ids.size()));
      weld[i] = it->second;
    }
  }
  auto wid = [&](uint32_t v) { return weld[v]; };
  // Build half-edges keyed by directed edge (origin -> dest) on welded ids.
  std::map<std::pair<uint32_t, uint32_t>, std::vector<uint32_t>> directed;
  std::map<std::pair<uint32_t, uint32_t>, std::vector<uint32_t>> undirected;
  std::vector<char> used(m.positions.size(), 0);
  for (size_t f = 0; f < m.face_count(); ++f) {
    uint32_t idx[3] = {m.indices[f * 3], m.indices[f * 3 + 1], m.indices[f * 3 + 2]};
    bool oor = false;
    for (int i = 0; i < 3; ++i) if (idx[i] >= m.positions.size()) oor = true;
    if (oor) { rep.out_of_range_faces.push_back(uint32_t(f)); continue; }
    for (int i = 0; i < 3; ++i) used[idx[i]] = 1;
    bool repeated = idx[0] == idx[1] || idx[1] == idx[2] || idx[2] == idx[0];
    double area2 = length(face_normal(m, f));
    if (repeated || area2 <= 1e-14) rep.degenerate_faces.push_back(uint32_t(f));
    for (int i = 0; i < 3; ++i) {
      uint32_t a = wid(idx[i]), b = wid(idx[(i + 1) % 3]);
      if (a == b) continue;  // welded self-edge (pole fan), not a surface edge
      directed[{a, b}].push_back(uint32_t(f));
      undirected[{std::min(a, b), std::max(a, b)}].push_back(uint32_t(f));
    }
  }
  rep.edge_count = undirected.size();
  for (auto& [e, faces] : undirected) {
    if (faces.size() > 2) rep.nonmanifold_edges.push_back(e);
    else if (faces.size() == 1) rep.boundary_edges.push_back(e);
  }
  // Inconsistent winding: same directed edge used by 2 faces.
  std::set<uint32_t> inconsistent;
  for (auto& [e, faces] : directed)
    if (faces.size() >= 2) for (uint32_t f : faces) inconsistent.insert(f);
  rep.inconsistent_faces.assign(inconsistent.begin(), inconsistent.end());
  // Non-manifold vertex: incident faces around vertex form >1 fan.
  // Fan connectivity via edges incident to the vertex.
  std::map<uint32_t, std::vector<uint32_t>> vertex_faces;
  for (size_t f = 0; f < m.face_count(); ++f) {
    bool oor = false;
    for (int i = 0; i < 3; ++i) if (m.indices[f * 3 + i] >= m.positions.size()) oor = true;
    if (oor) continue;
    std::set<uint32_t> wset;
    for (int i = 0; i < 3; ++i) wset.insert(wid(m.indices[f * 3 + i]));
    for (uint32_t w : wset) vertex_faces[w].push_back(uint32_t(f));
  }
  for (auto& [v, faces] : vertex_faces) {
    if (faces.size() < 2) continue;
    // Build adjacency between faces sharing an edge that includes v.
    std::map<uint32_t, std::set<uint32_t>> adj;
    std::map<std::pair<uint32_t, uint32_t>, std::vector<uint32_t>> edge_faces;
    for (uint32_t f : faces) {
      for (int i = 0; i < 3; ++i) {
        uint32_t a = wid(m.indices[f * 3 + i]), b = wid(m.indices[f * 3 + (i + 1) % 3]);
        if (a == b) continue;
        if (a == v || b == v) edge_faces[{std::min(a, b), std::max(a, b)}].push_back(f);
      }
    }
    for (auto& [e, fs] : edge_faces)
      for (size_t i = 0; i < fs.size(); ++i)
        for (size_t j = i + 1; j < fs.size(); ++j) { adj[fs[i]].insert(fs[j]); adj[fs[j]].insert(fs[i]); }
    std::set<uint32_t> seen;
    std::vector<uint32_t> stack{faces[0]};
    seen.insert(faces[0]);
    while (!stack.empty()) {
      uint32_t cur = stack.back(); stack.pop_back();
      for (uint32_t nb : adj[cur]) if (!seen.count(nb)) { seen.insert(nb); stack.push_back(nb); }
    }
    if (seen.size() != faces.size()) rep.nonmanifold_vertices.push_back(v);
  }
  for (size_t i = 0; i < m.positions.size(); ++i)
    if (!used[i]) rep.isolated_vertices.push_back(uint32_t(i));
  return rep;
}

Error weld_vertices(Mesh& m, double tolerance, size_t& merged_count) {
  merged_count = 0;
  std::vector<uint32_t> remap(m.positions.size());
  std::vector<Vec3> new_pos;
  std::vector<uint32_t> first_of;
  for (size_t i = 0; i < m.positions.size(); ++i) {
    uint32_t found = UINT32_MAX;
    for (size_t j = 0; j < new_pos.size(); ++j)
      if (length(m.positions[i] - new_pos[j]) <= tolerance) { found = uint32_t(j); break; }
    if (found == UINT32_MAX) {
      found = uint32_t(new_pos.size());
      new_pos.push_back(m.positions[i]);
      first_of.push_back(uint32_t(i));
    } else merged_count++;
    remap[i] = found;
  }
  auto remap_attr = [&](auto& attr) {
    if (attr.size() != m.positions.size()) return;
    auto old = attr;
    attr.assign(new_pos.size(), typename std::decay<decltype(attr)>::type::value_type{});
    for (size_t j = 0; j < new_pos.size(); ++j) attr[j] = old[first_of[j]];
  };
  remap_attr(m.normals);
  remap_attr(m.tangents);
  remap_attr(m.uvs);
  remap_attr(m.joints);
  remap_attr(m.weights);
  m.positions = new_pos;
  for (auto& ix : m.indices) ix = remap[ix];
  // Drop faces that became degenerate through welding.
  std::vector<uint32_t> kept;
  for (size_t f = 0; f < m.face_count(); ++f) {
    uint32_t a = m.indices[f * 3], b = m.indices[f * 3 + 1], c = m.indices[f * 3 + 2];
    if (a != b && b != c && c != a) kept.insert(kept.end(), {a, b, c});
  }
  m.indices = kept;
  return {};
}

Error extrude_face(Mesh& m, uint32_t face, double distance) {
  if (face >= m.face_count()) return {ErrorCode::InvalidArgument, "face index out of range"};
  uint32_t idx[3] = {m.indices[face * 3], m.indices[face * 3 + 1], m.indices[face * 3 + 2]};
  Vec3 n = normalize(face_normal(m, face));
  if (length(n) == 0) return {ErrorCode::InvalidArgument, "cannot extrude degenerate face"};
  uint32_t nv[3];
  for (int i = 0; i < 3; ++i) {
    nv[i] = uint32_t(m.positions.size());
    m.positions.push_back(m.positions[idx[i]] + n * distance);
    if (!m.normals.empty()) m.normals.push_back(n);
    if (!m.uvs.empty()) m.uvs.push_back(m.uvs[idx[i]]);
    if (!m.tangents.empty()) m.tangents.push_back(m.tangents[idx[i]]);
    if (!m.joints.empty()) m.joints.push_back(m.joints[idx[i]]);
    if (!m.weights.empty()) m.weights.push_back(m.weights[idx[i]]);
  }
  // Replace original face with raised face, add 3 side quads.
  m.indices[face * 3] = nv[0]; m.indices[face * 3 + 1] = nv[1]; m.indices[face * 3 + 2] = nv[2];
  for (int i = 0; i < 3; ++i) {
    uint32_t a = idx[i], b = idx[(i + 1) % 3], na = nv[i], nb = nv[(i + 1) % 3];
    m.indices.insert(m.indices.end(), {a, b, nb, a, nb, na});
  }
  return {};
}

Error move_vertex(Mesh& m, uint32_t vertex, Vec3 delta) {
  if (vertex >= m.positions.size()) return {ErrorCode::InvalidArgument, "vertex index out of range"};
  m.positions[vertex] = m.positions[vertex] + delta;
  return {};
}

void translate_mesh(Mesh& m, Vec3 delta) {
  for (auto& pos : m.positions) pos = pos + delta;
}

Error normalize_weights(Mesh& m) {
  for (auto& w : m.weights) {
    double s = w.x + w.y + w.z + w.w;
    if (s <= 0) return {ErrorCode::InvalidArgument, "zero-sum skin weights cannot be normalized"};
    w = {w.x / s, w.y / s, w.z / s, w.w / s};
  }
  return {};
}

void compute_tangents(Mesh& m) {
  if (m.uvs.size() != m.positions.size() || m.normals.size() != m.positions.size()) return;
  std::vector<Vec3> tan(m.positions.size(), {0, 0, 0});
  std::vector<Vec3> bitan(m.positions.size(), {0, 0, 0});
  for (size_t f = 0; f < m.face_count(); ++f) {
    uint32_t a = m.indices[f * 3], b = m.indices[f * 3 + 1], c = m.indices[f * 3 + 2];
    Vec3 e1 = m.positions[b] - m.positions[a], e2 = m.positions[c] - m.positions[a];
    double du1 = m.uvs[b].x - m.uvs[a].x, dv1 = m.uvs[b].y - m.uvs[a].y;
    double du2 = m.uvs[c].x - m.uvs[a].x, dv2 = m.uvs[c].y - m.uvs[a].y;
    double det = du1 * dv2 - du2 * dv1;
    if (std::abs(det) < 1e-12) continue;
    double r = 1.0 / det;
    Vec3 t = (e1 * dv2 - e2 * dv1) * r;
    Vec3 bt = (e2 * du1 - e1 * du2) * r;
    for (uint32_t v : {a, b, c}) { tan[v] = tan[v] + t; bitan[v] = bitan[v] + bt; }
  }
  m.tangents.assign(m.positions.size(), {1, 0, 0, 1});
  for (size_t i = 0; i < m.positions.size(); ++i) {
    Vec3 n = m.normals[i];
    Vec3 t = tan[i] - n * dot(n, tan[i]);
    if (length(t) < 1e-9) continue;
    t = normalize(t);
    double handed = dot(cross(n, t), bitan[i]) < 0 ? -1.0 : 1.0;
    m.tangents[i] = {t.x, t.y, t.z, handed};
  }
}

}  // namespace wmf
