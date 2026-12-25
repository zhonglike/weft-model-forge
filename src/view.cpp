// WEFT MODEL FORGE — viewport layering (P1-C7). See wmf/view.hpp for the
// tier contract and red lines. CPU software path only; the backend string
// in every RenderStats is "cpu_software" and must never be reported as a
// GPU/Vulkan result.
#include "wmf/view.hpp"
#include "wmf/hash.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <utility>

namespace wmf {
namespace {

constexpr double kPi = 3.14159265358979323846;

void append_bytes(std::vector<uint8_t>& out, const void* data, size_t n) {
  const uint8_t* b = static_cast<const uint8_t*>(data);
  out.insert(out.end(), b, b + n);
}
template <typename T>
void append_pod(std::vector<uint8_t>& out, const T& v) { append_bytes(out, &v, sizeof(T)); }

double clampd(double v, double lo, double hi) { return std::max(lo, std::min(hi, v)); }

std::array<double, 3> to_arr(const Vec3& v) { return {v.x, v.y, v.z}; }

ViewMeshSnapshot build_mesh_snapshot(const Project& p, size_t mesh_index, const Mesh& m,
                                     const std::string& hash) {
  ViewMeshSnapshot s;
  s.mesh_index = uint32_t(mesh_index);
  s.name = m.name;
  s.content_hash = hash;
  s.positions.reserve(m.positions.size());
  for (auto& v : m.positions) s.positions.push_back({float(v.x), float(v.y), float(v.z)});
  s.normals.reserve(m.normals.size());
  for (auto& v : m.normals) s.normals.push_back({float(v.x), float(v.y), float(v.z)});
  s.uvs.reserve(m.uvs.size());
  for (auto& v : m.uvs) s.uvs.push_back({float(v.x), float(v.y)});
  s.indices = m.indices;
  // Unique undirected edges from the triangle list (sorted endpoints).
  std::map<std::pair<uint32_t, uint32_t>, bool> seen;
  for (size_t f = 0; f + 2 < m.indices.size(); f += 3) {
    for (int e = 0; e < 3; ++e) {
      uint32_t a = m.indices[f + size_t(e)];
      uint32_t b = m.indices[f + size_t((e + 1) % 3)];
      if (a == b) continue;
      auto key = std::minmax(a, b);
      if (seen.emplace(key, true).second) s.edges.push_back({key.first, key.second});
    }
  }
  if (!m.positions.empty()) {
    Vec3 mn = m.positions[0], mx = m.positions[0];
    for (auto& v : m.positions) {
      mn.x = std::min(mn.x, v.x); mn.y = std::min(mn.y, v.y); mn.z = std::min(mn.z, v.z);
      mx.x = std::max(mx.x, v.x); mx.y = std::max(mx.y, v.y); mx.z = std::max(mx.z, v.z);
    }
    s.bounds_min = to_arr(mn);
    s.bounds_max = to_arr(mx);
    Vec3 c{(mn.x + mx.x) / 2, (mn.y + mx.y) / 2, (mn.z + mx.z) / 2};
    s.bounds_center = to_arr(c);
    double r = 0;
    for (auto& v : m.positions) r = std::max(r, length(v - c));
    s.bounds_radius = r;
  }
  if (m.material_index >= 0 && size_t(m.material_index) < p.materials.size()) {
    const Vec4& bc = p.materials[size_t(m.material_index)].base_color_factor;
    s.base_color = {bc.x, bc.y, bc.z, bc.w};
  }
  return s;
}

Error validate_mesh_indices(const Mesh& m) {
  if (m.indices.size() % 3 != 0)
    return {ErrorCode::CorruptData, "view snapshot: index count not a multiple of 3 in mesh '" + m.name + "'"};
  for (uint32_t idx : m.indices)
    if (idx >= m.positions.size())
      return {ErrorCode::CorruptData, "view snapshot: out-of-range index in mesh '" + m.name + "'"};
  return {};
}

std::string snapshot_hash_of(const ViewSnapshot& s) {
  std::string acc = s.project_hash;
  for (auto& m : s.meshes) acc += ":" + m.content_hash;
  return sha256_hex(acc);
}

void finish_snapshot(ViewSnapshot& s) {
  s.total_vertices = 0;
  s.total_faces = 0;
  bool first = true;
  Vec3 mn{}, mx{};
  for (auto& m : s.meshes) {
    s.total_vertices += m.vertex_count();
    s.total_faces += m.face_count();
    if (m.vertex_count() == 0) continue;
    Vec3 a{m.bounds_min[0], m.bounds_min[1], m.bounds_min[2]};
    Vec3 b{m.bounds_max[0], m.bounds_max[1], m.bounds_max[2]};
    if (first) { mn = a; mx = b; first = false; }
    else {
      mn.x = std::min(mn.x, a.x); mn.y = std::min(mn.y, a.y); mn.z = std::min(mn.z, a.z);
      mx.x = std::max(mx.x, b.x); mx.y = std::max(mx.y, b.y); mx.z = std::max(mx.z, b.z);
    }
  }
  if (!first) {
    Vec3 c{(mn.x + mx.x) / 2, (mn.y + mx.y) / 2, (mn.z + mx.z) / 2};
    s.bounds_center = to_arr(c);
    double r = 0;
    for (auto& m : s.meshes) {
      Vec3 mc{m.bounds_center[0], m.bounds_center[1], m.bounds_center[2]};
      r = std::max(r, length(mc - c) + m.bounds_radius);
    }
    s.bounds_radius = std::max(r, 1e-6);
  }
  s.snapshot_hash = snapshot_hash_of(s);
}

uint8_t to_byte(double v) { return uint8_t(clampd(v, 0.0, 1.0) * 255.0 + 0.5); }

}  // namespace

// ---------------- hashes / snapshot ----------------

std::string view_mesh_content_hash(const Mesh& m) {
  std::vector<uint8_t> buf;
  buf.reserve(m.positions.size() * 24 + m.indices.size() * 4 + 64);
  append_pod<uint64_t>(buf, uint64_t(m.positions.size()));
  for (auto& v : m.positions) { append_pod(buf, v.x); append_pod(buf, v.y); append_pod(buf, v.z); }
  append_pod<uint64_t>(buf, uint64_t(m.normals.size()));
  for (auto& v : m.normals) { append_pod(buf, v.x); append_pod(buf, v.y); append_pod(buf, v.z); }
  append_pod<uint64_t>(buf, uint64_t(m.uvs.size()));
  for (auto& v : m.uvs) { append_pod(buf, v.x); append_pod(buf, v.y); }
  append_pod<uint64_t>(buf, uint64_t(m.indices.size()));
  for (uint32_t i : m.indices) append_pod(buf, i);
  append_pod<int32_t>(buf, m.material_index);
  return sha256_hex(buf);
}

size_t ViewMeshSnapshot::byte_size() const {
  return positions.size() * sizeof(positions[0]) + normals.size() * sizeof(normals[0]) +
         uvs.size() * sizeof(uvs[0]) + indices.size() * sizeof(uint32_t) +
         edges.size() * sizeof(edges[0]) + name.size() + content_hash.size() + 128;
}

size_t ViewSnapshot::byte_size() const {
  size_t total = 256;
  for (auto& m : meshes) total += m.byte_size();
  return total;
}

std::string ViewSnapshot::to_json() const {
  std::string out = "{\n";
  char buf[512];
  std::snprintf(buf, sizeof(buf),
                "  \"snapshot_version\": \"wmf.view-snapshot.v1\",\n"
                "  \"project_hash\": \"%s\",\n  \"snapshot_hash\": \"%s\",\n"
                "  \"total_vertices\": %zu,\n  \"total_faces\": %zu,\n"
                "  \"snapshot_bytes\": %zu,\n  \"bounds_center\": [%g, %g, %g],\n"
                "  \"bounds_radius\": %g,\n  \"meshes\": [\n",
                project_hash.c_str(), snapshot_hash.c_str(), total_vertices, total_faces,
                byte_size(), bounds_center[0], bounds_center[1], bounds_center[2], bounds_radius);
  out += buf;
  for (size_t i = 0; i < meshes.size(); ++i) {
    const auto& m = meshes[i];
    std::snprintf(buf, sizeof(buf),
                  "    {\"mesh_index\": %u, \"name\": \"%s\", \"vertices\": %zu, \"faces\": %zu, "
                  "\"edges\": %zu, \"has_normals\": %s, \"has_uvs\": %s, \"bytes\": %zu, "
                  "\"content_hash\": \"%s\"}%s\n",
                  m.mesh_index, m.name.c_str(), m.vertex_count(), m.face_count(), m.edges.size(),
                  m.normals.empty() ? "false" : "true", m.uvs.empty() ? "false" : "true",
                  m.byte_size(), m.content_hash.c_str(), i + 1 < meshes.size() ? "," : "");
    out += buf;
  }
  out += "  ]\n}\n";
  return out;
}

Result<ViewSnapshot> build_view_snapshot(const Project& p) {
  ViewSnapshot s;
  s.project_hash = project_content_hash(p);
  for (size_t i = 0; i < p.meshes.size(); ++i) {
    Error e = validate_mesh_indices(p.meshes[i]);
    if (!e.ok()) return {std::nullopt, e};
    s.meshes.push_back(build_mesh_snapshot(p, i, p.meshes[i], view_mesh_content_hash(p.meshes[i])));
  }
  finish_snapshot(s);
  return {std::move(s), {}};
}

// ---------------- camera ----------------

Vec3 OrbitCamera::eye() const {
  double yaw = yaw_deg * kPi / 180.0;
  double pitch = pitch_deg * kPi / 180.0;
  Vec3 dir{std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw)};
  return target + dir * distance;
}

void OrbitCamera::orbit(double delta_yaw_deg, double delta_pitch_deg) {
  yaw_deg += delta_yaw_deg;
  pitch_deg = clampd(pitch_deg + delta_pitch_deg, -89.0, 89.0);
}

void OrbitCamera::pan(double right, double up) {
  Vec3 fwd = normalize(target - eye());
  Vec3 r = normalize(cross(fwd, Vec3{0, 1, 0}));
  Vec3 u = cross(r, fwd);
  target = target + r * right + u * up;
}

void OrbitCamera::zoom(double factor) {
  if (factor <= 0) return;
  distance = clampd(distance / factor, 0.05, 1e6);
}

void OrbitCamera::frame_bounds(Vec3 center, double radius) {
  target = center;
  double half_fov = fov_y_deg * kPi / 360.0;
  distance = std::max(radius / std::tan(half_fov) * 1.15, 0.1);
}

// ---------------- framebuffer ----------------

void Framebuffer::resize(int w, int h) {
  width = std::max(w, 0);
  height = std::max(h, 0);
  rgb.assign(size_t(width) * size_t(height) * 3, 0);
  depth.assign(size_t(width) * size_t(height), std::numeric_limits<float>::infinity());
  face_mesh.assign(size_t(width) * size_t(height), -1);
  face_index.assign(size_t(width) * size_t(height), -1);
}

size_t Framebuffer::non_background_pixels() const {
  size_t n = 0;
  for (int32_t v : face_mesh) if (v >= 0) ++n;
  return n;
}

bool Framebuffer::write_ppm(const std::string& path) const {
  std::ofstream f(path, std::ios::binary | std::ios::trunc);
  if (!f) return false;
  char hdr[64];
  std::snprintf(hdr, sizeof(hdr), "P6\n%d %d\n255\n", width, height);
  f << hdr;
  f.write(reinterpret_cast<const char*>(rgb.data()), std::streamsize(rgb.size()));
  return bool(f);
}

bool Framebuffer::write_bmp(const std::string& path) const {
  if (width <= 0 || height <= 0) return false;
  int row = width * 3;
  int padded = (row + 3) & ~3;
  uint32_t img_size = uint32_t(padded * height);
  uint32_t file_size = 54 + img_size;
  std::ofstream f(path, std::ios::binary | std::ios::trunc);
  if (!f) return false;
  auto w16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
  auto w32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
  f << "BM";
  w32(file_size); w16(0); w16(0); w32(54);
  w32(40); w32(uint32_t(width)); w32(uint32_t(height)); w16(1); w16(24);
  w32(0); w32(img_size); w32(2835); w32(2835); w32(0); w32(0);
  std::vector<uint8_t> line(size_t(padded), 0);
  for (int y = height - 1; y >= 0; --y) {  // BMP is bottom-up
    for (int x = 0; x < width; ++x) {
      size_t src = (size_t(y) * size_t(width) + size_t(x)) * 3;
      line[size_t(x) * 3 + 0] = rgb[src + 2];
      line[size_t(x) * 3 + 1] = rgb[src + 1];
      line[size_t(x) * 3 + 2] = rgb[src + 0];
    }
    f.write(reinterpret_cast<const char*>(line.data()), padded);
  }
  return bool(f);
}

// ---------------- tiers ----------------

int view_tier_for_faces(size_t total_faces) {
  if (total_faces <= 50000) return 0;
  if (total_faces <= 200000) return 1;
  if (total_faces <= 1000000) return 2;
  return 3;
}

double view_tier_resolution_scale(int tier) {
  switch (tier) {
    case 0: return 1.0;
    case 1: return 0.75;
    case 2: return 0.5;
    default: return 0.35;
  }
}

std::vector<std::string> view_tier_degradation_notes(int tier) {
  std::vector<std::string> notes;
  if (tier <= 0) return notes;
  char buf[96];
  std::snprintf(buf, sizeof(buf), "render resolution scale %.2f (presentation only)", view_tier_resolution_scale(tier));
  notes.emplace_back(buf);
  if (tier >= 2) notes.emplace_back("edge overlay disabled in solid mode (presentation only)");
  if (tier >= 3) notes.emplace_back("flat shading only; per-vertex normal interpolation disabled (presentation only)");
  notes.emplace_back("geometry unchanged: all faces still rasterized, validation standards unchanged");
  return notes;
}

// ---------------- adapter ----------------

ViewportAdapter::ViewportAdapter(ViewportConfig config) : config_(config) {
  fb_.resize(config_.width, config_.height);
}

Error ViewportAdapter::refresh_from_project(const Project& p, RefreshReport& report) {
  auto t0 = std::chrono::steady_clock::now();
  report = RefreshReport{};
  report.meshes_total = p.meshes.size();
  ViewSnapshot next;
  next.project_hash = project_content_hash(p);
  bool same_shape = has_snapshot_ && snapshot_.meshes.size() == p.meshes.size();
  report.full_rebuild = !same_shape;
  for (size_t i = 0; i < p.meshes.size(); ++i) {
    Error e = validate_mesh_indices(p.meshes[i]);
    if (!e.ok()) return e;
    std::string hash = view_mesh_content_hash(p.meshes[i]);
    if (same_shape && snapshot_.meshes[i].content_hash == hash) {
      next.meshes.push_back(snapshot_.meshes[i]);  // value copy, byte-identical reuse
      ++report.meshes_reused;
    } else {
      next.meshes.push_back(build_mesh_snapshot(p, i, p.meshes[i], hash));
      ++report.meshes_rebuilt;
      report.bytes_rebuilt += next.meshes.back().byte_size();
    }
  }
  finish_snapshot(next);
  report.bytes_total = next.byte_size();
  bool first = !has_snapshot_;
  snapshot_ = std::move(next);
  has_snapshot_ = true;
  tier_ = config_.forced_tier >= 0 ? config_.forced_tier
          : (config_.auto_tier ? view_tier_for_faces(snapshot_.total_faces) : 0);
  if (first) {
    Vec3 c{snapshot_.bounds_center[0], snapshot_.bounds_center[1], snapshot_.bounds_center[2]};
    camera_.frame_bounds(c, snapshot_.bounds_radius);
  }
  // Selection may reference meshes/faces that no longer exist: drop it
  // rather than pointing at wrong geometry (visible, never silent remap).
  if (!selection_.empty()) {
    bool valid = selection_.mesh_index < snapshot_.meshes.size();
    if (valid) {
      const auto& m = snapshot_.meshes[selection_.mesh_index];
      if (selection_.kind == SelectionKind::Face) valid = selection_.face < m.face_count();
      if (selection_.kind == SelectionKind::Vertex) valid = selection_.vertex < m.vertex_count();
      if (selection_.kind == SelectionKind::Edge)
        valid = selection_.edge[0] < m.vertex_count() && selection_.edge[1] < m.vertex_count();
    }
    if (!valid) selection_ = ViewSelection{};
  }
  auto t1 = std::chrono::steady_clock::now();
  report.build_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
  mark_dirty();
  return {};
}

void ViewportAdapter::orbit(double dyaw, double dpitch) { camera_.orbit(dyaw, dpitch); mark_dirty(); }
void ViewportAdapter::pan(double right, double up) { camera_.pan(right, up); mark_dirty(); }
void ViewportAdapter::zoom(double factor) { camera_.zoom(factor); mark_dirty(); }
void ViewportAdapter::set_mode(ViewDisplayMode mode) { config_.mode = mode; mark_dirty(); }

void ViewportAdapter::resize(int width, int height) {
  config_.width = std::max(width, 1);
  config_.height = std::max(height, 1);
  mark_dirty();
}

Error ViewportAdapter::select_face(uint32_t mesh_index, uint32_t face) {
  if (!has_snapshot_ || mesh_index >= snapshot_.meshes.size())
    return {ErrorCode::NotFound, "select_face: mesh index out of range"};
  if (face >= snapshot_.meshes[mesh_index].face_count())
    return {ErrorCode::NotFound, "select_face: face index out of range"};
  selection_ = ViewSelection{};
  selection_.kind = SelectionKind::Face;
  selection_.mesh_index = mesh_index;
  selection_.face = face;
  mark_dirty();
  return {};
}

Error ViewportAdapter::select_vertex(uint32_t mesh_index, uint32_t vertex) {
  if (!has_snapshot_ || mesh_index >= snapshot_.meshes.size())
    return {ErrorCode::NotFound, "select_vertex: mesh index out of range"};
  if (vertex >= snapshot_.meshes[mesh_index].vertex_count())
    return {ErrorCode::NotFound, "select_vertex: vertex index out of range"};
  selection_ = ViewSelection{};
  selection_.kind = SelectionKind::Vertex;
  selection_.mesh_index = mesh_index;
  selection_.vertex = vertex;
  mark_dirty();
  return {};
}

Error ViewportAdapter::select_edge(uint32_t mesh_index, uint32_t a, uint32_t b) {
  if (!has_snapshot_ || mesh_index >= snapshot_.meshes.size())
    return {ErrorCode::NotFound, "select_edge: mesh index out of range"};
  const auto& m = snapshot_.meshes[mesh_index];
  if (a >= m.vertex_count() || b >= m.vertex_count() || a == b)
    return {ErrorCode::NotFound, "select_edge: endpoint out of range"};
  auto key = std::minmax(a, b);
  bool exists = false;
  for (auto& e : m.edges) if (e[0] == key.first && e[1] == key.second) exists = true;
  if (!exists) return {ErrorCode::NotFound, "select_edge: no such edge in mesh topology"};
  selection_ = ViewSelection{};
  selection_.kind = SelectionKind::Edge;
  selection_.mesh_index = mesh_index;
  selection_.edge = {key.first, key.second};
  mark_dirty();
  return {};
}

void ViewportAdapter::clear_selection() { selection_ = ViewSelection{}; mark_dirty(); }

PickResult ViewportAdapter::pick(int x, int y) const {
  PickResult r;
  if (x < 0 || y < 0 || x >= fb_.width || y >= fb_.height) return r;
  size_t idx = size_t(y) * size_t(fb_.width) + size_t(x);
  if (fb_.face_mesh[idx] < 0) return r;
  r.hit = true;
  r.mesh_index = uint32_t(fb_.face_mesh[idx]);
  r.depth = fb_.depth[idx];
  if (fb_.face_index[idx] >= 0) {
    r.face = uint32_t(fb_.face_index[idx]);
  } else {
    // Pixel was written by the edge overlay (no face id). Resolve to the
    // nearest face pixel of the same mesh within a small radius so picking
    // on an edge still identifies its face.
    bool found = false;
    for (int rad = 1; rad <= 8 && !found; ++rad) {
      for (int dy = -rad; dy <= rad && !found; ++dy) {
        for (int dx = -rad; dx <= rad && !found; ++dx) {
          int nx = x + dx, ny = y + dy;
          if (nx < 0 || ny < 0 || nx >= fb_.width || ny >= fb_.height) continue;
          size_t ni = size_t(ny) * size_t(fb_.width) + size_t(nx);
          if (fb_.face_mesh[ni] == int32_t(r.mesh_index) && fb_.face_index[ni] >= 0) {
            r.face = uint32_t(fb_.face_index[ni]);
            found = true;
          }
        }
      }
    }
    if (!found) { r.hit = false; return r; }
  }
  if (r.mesh_index < projected_.size()) {
    const auto& proj = projected_[r.mesh_index];
    const auto& mesh = snapshot_.meshes[r.mesh_index];
    double best_v = 1e30, best_e = 1e30;
    for (size_t v = 0; v < proj.size(); ++v) {
      if (!proj[v].visible) continue;
      double d = std::hypot(proj[v].x - x, proj[v].y - y);
      if (d < best_v) { best_v = d; r.nearest_vertex = uint32_t(v); }
    }
    auto seg_dist = [](double px, double py, double ax, double ay, double bx, double by) {
      double dx = bx - ax, dy = by - ay;
      double len2 = dx * dx + dy * dy;
      double t = len2 > 0 ? clampd(((px - ax) * dx + (py - ay) * dy) / len2, 0.0, 1.0) : 0.0;
      return std::hypot(px - (ax + t * dx), py - (ay + t * dy));
    };
    for (auto& e : mesh.edges) {
      if (!proj[e[0]].visible || !proj[e[1]].visible) continue;
      double d = seg_dist(x, y, proj[e[0]].x, proj[e[0]].y, proj[e[1]].x, proj[e[1]].y);
      if (d < best_e) { best_e = d; r.nearest_edge = e; }
    }
  }
  return r;
}

bool ViewportAdapter::render_if_dirty(RenderStats& stats) {
  if (!dirty_) { stats = RenderStats{}; stats.tier = tier_; return false; }
  return render_internal(stats);
}

bool ViewportAdapter::render_now(RenderStats& stats) { return render_internal(stats); }

bool ViewportAdapter::render_internal(RenderStats& stats) {
  auto t0 = std::chrono::steady_clock::now();
  stats = RenderStats{};
  stats.tier = tier_;
  stats.resolution_scale = view_tier_resolution_scale(tier_);
  stats.degradation_notes = view_tier_degradation_notes(tier_);
  int rw = std::max(1, int(std::lround(config_.width * stats.resolution_scale)));
  int rh = std::max(1, int(std::lround(config_.height * stats.resolution_scale)));
  stats.render_width = rw;
  stats.render_height = rh;
  fb_.resize(rw, rh);
  // Background: dark slate.
  for (size_t i = 0; i + 2 < fb_.rgb.size(); i += 3) {
    fb_.rgb[i] = 24; fb_.rgb[i + 1] = 28; fb_.rgb[i + 2] = 36;
  }
  stats.snapshot_bytes = snapshot_.byte_size();
  if (!has_snapshot_) {
    stats.rendered = true;
    dirty_ = false;
    ++redraw_count_;
    stats.frame_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return true;
  }

  // Camera basis (right-handed, looking down -Z in view space).
  Vec3 eye = camera_.eye();
  Vec3 fwd = normalize(camera_.target - eye);
  Vec3 right = normalize(cross(fwd, Vec3{0, 1, 0}));
  Vec3 up = cross(right, fwd);
  double aspect = double(rw) / double(rh);
  double tan_half = std::tan(camera_.fov_y_deg * kPi / 360.0);
  const double kNear = 0.01;
  Vec3 light = normalize(Vec3{0.4, 0.8, 0.35});

  struct ScreenVert { float x = 0, y = 0, depth = 0; bool behind = true; };
  projected_.assign(snapshot_.meshes.size(), {});
  std::vector<std::vector<ScreenVert>> screen(snapshot_.meshes.size());

  for (size_t mi = 0; mi < snapshot_.meshes.size(); ++mi) {
    const auto& mesh = snapshot_.meshes[mi];
    screen[mi].resize(mesh.vertex_count());
    projected_[mi].resize(mesh.vertex_count());
    for (size_t v = 0; v < mesh.vertex_count(); ++v) {
      Vec3 p{mesh.positions[v][0], mesh.positions[v][1], mesh.positions[v][2]};
      Vec3 d = p - eye;
      double vx = dot(d, right), vy = dot(d, up), vz = dot(d, fwd);
      ScreenVert sv;
      sv.depth = float(vz);
      sv.behind = vz <= kNear;
      if (!sv.behind) {
        double ndc_x = vx / (vz * tan_half * aspect);
        double ndc_y = vy / (vz * tan_half);
        sv.x = float((ndc_x * 0.5 + 0.5) * (rw - 1));
        sv.y = float((0.5 - ndc_y * 0.5) * (rh - 1));
      }
      screen[mi][v] = sv;
      projected_[mi][v] = {sv.x, sv.y, sv.depth, !sv.behind};
    }
  }

  auto plot = [&](int x, int y, float depth, uint8_t r, uint8_t g, uint8_t b,
                  int32_t fm, int32_t fi) {
    if (x < 0 || y < 0 || x >= rw || y >= rh) return;
    size_t idx = size_t(y) * size_t(rw) + size_t(x);
    if (depth < fb_.depth[idx]) {
      fb_.depth[idx] = depth;
      fb_.rgb[idx * 3] = r; fb_.rgb[idx * 3 + 1] = g; fb_.rgb[idx * 3 + 2] = b;
      fb_.face_mesh[idx] = fm;
      fb_.face_index[idx] = fi;
    }
  };

  auto draw_line = [&](float x0, float y0, float d0, float x1, float y1, float d1,
                       uint8_t r, uint8_t g, uint8_t b, int32_t fm, int32_t fi) {
    int steps = int(std::max(std::fabs(x1 - x0), std::fabs(y1 - y0))) + 1;
    steps = std::min(steps, 4096);
    for (int i = 0; i <= steps; ++i) {
      float t = steps == 0 ? 0.0f : float(i) / float(steps);
      plot(int(std::lround(x0 + (x1 - x0) * t)), int(std::lround(y0 + (y1 - y0) * t)),
           d0 + (d1 - d0) * t, r, g, b, fm, fi);
    }
  };

  for (size_t mi = 0; mi < snapshot_.meshes.size(); ++mi) {
    const auto& mesh = snapshot_.meshes[mi];
    const auto& sv = screen[mi];
    for (size_t f = 0; f < mesh.face_count(); ++f) {
      uint32_t ia = mesh.indices[f * 3], ib = mesh.indices[f * 3 + 1], ic = mesh.indices[f * 3 + 2];
      const auto& A = sv[ia]; const auto& B = sv[ib]; const auto& C = sv[ic];
      if (A.behind || B.behind || C.behind) { ++stats.triangles_culled; continue; }
      double minx = std::min({A.x, B.x, C.x}), maxx = std::max({A.x, B.x, C.x});
      double miny = std::min({A.y, B.y, C.y}), maxy = std::max({A.y, B.y, C.y});
      if (maxx < 0 || maxy < 0 || minx >= rw || miny >= rh) { ++stats.triangles_culled; continue; }

      // Face color by display mode.
      Vec3 pa{mesh.positions[ia][0], mesh.positions[ia][1], mesh.positions[ia][2]};
      Vec3 pb{mesh.positions[ib][0], mesh.positions[ib][1], mesh.positions[ib][2]};
      Vec3 pc{mesh.positions[ic][0], mesh.positions[ic][1], mesh.positions[ic][2]};
      Vec3 fn = normalize(cross(pb - pa, pc - pa));
      uint8_t cr = 200, cg = 200, cb = 200;
      bool selected_face = selection_.kind == SelectionKind::Face &&
                           selection_.mesh_index == mi && selection_.face == f;
      switch (config_.mode) {
        case ViewDisplayMode::Solid: {
          double diff = std::max(0.0, dot(fn, light));
          double inten = 0.25 + 0.75 * diff;
          cr = to_byte(mesh.base_color[0] * inten);
          cg = to_byte(mesh.base_color[1] * inten);
          cb = to_byte(mesh.base_color[2] * inten);
          break;
        }
        case ViewDisplayMode::Normals:
          cr = to_byte(fn.x * 0.5 + 0.5); cg = to_byte(fn.y * 0.5 + 0.5); cb = to_byte(fn.z * 0.5 + 0.5);
          break;
        case ViewDisplayMode::UvChecker: {
          if (!mesh.uvs.empty()) {
            double u = (mesh.uvs[ia][0] + mesh.uvs[ib][0] + mesh.uvs[ic][0]) / 3.0;
            double v = (mesh.uvs[ia][1] + mesh.uvs[ib][1] + mesh.uvs[ic][1]) / 3.0;
            int cell = (int(std::floor(u * 8)) + int(std::floor(v * 8))) & 1;
            cr = cell ? 220 : 60; cg = cell ? 220 : 60; cb = cell ? 230 : 90;
          } else { cr = 90; cg = 90; cb = 90; }
          break;
        }
        case ViewDisplayMode::Wireframe:
          cr = 40; cg = 48; cb = 60;  // faint fill so picking/depth still work
          break;
      }
      if (selected_face) { cr = 255; cg = 170; cb = 40; }

      // Barycentric rasterization with perspective-correct depth interp
      // approximated by 1/z interpolation.
      double denom = (B.y - C.y) * (A.x - C.x) + (C.x - B.x) * (A.y - C.y);
      if (std::fabs(denom) < 1e-12) { ++stats.triangles_culled; continue; }
      int x0 = std::max(0, int(std::floor(minx))), x1 = std::min(rw - 1, int(std::ceil(maxx)));
      int y0 = std::max(0, int(std::floor(miny))), y1 = std::min(rh - 1, int(std::ceil(maxy)));
      double iza = 1.0 / A.depth, izb = 1.0 / B.depth, izc = 1.0 / C.depth;
      for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
          double w0 = ((B.y - C.y) * (x - C.x) + (C.x - B.x) * (y - C.y)) / denom;
          double w1 = ((C.y - A.y) * (x - C.x) + (A.x - C.x) * (y - C.y)) / denom;
          double w2 = 1.0 - w0 - w1;
          if (w0 < -1e-9 || w1 < -1e-9 || w2 < -1e-9) continue;
          float depth = float(1.0 / (w0 * iza + w1 * izb + w2 * izc));
          plot(x, y, depth, cr, cg, cb, int32_t(mi), int32_t(f));
        }
      }
      ++stats.triangles_drawn;
    }
    // Wireframe overlay (always in Wireframe mode; in Solid mode only at
    // tier 0/1 — tier>=2 disables it as a recorded presentation degradation).
    bool overlay = config_.mode == ViewDisplayMode::Wireframe || tier_ < 2;
    if (overlay) {
      for (auto& e : mesh.edges) {
        const auto& A = sv[e[0]]; const auto& B = sv[e[1]];
        if (A.behind || B.behind) continue;
        bool sel = selection_.kind == SelectionKind::Edge && selection_.mesh_index == mi &&
                   selection_.edge == e;
        uint8_t r = sel ? 255 : 120, g = sel ? 170 : 200, b = sel ? 40 : 255;
        draw_line(A.x, A.y, A.depth, B.x, B.y, B.depth, r, g, b, int32_t(mi), -1);
        if (sel)  // second offset pass for visibility
          draw_line(A.x + 1, A.y, A.depth, B.x + 1, B.y, B.depth, r, g, b, int32_t(mi), -1);
      }
    }
    if (selection_.kind == SelectionKind::Vertex && selection_.mesh_index == mi &&
        selection_.vertex < sv.size() && !sv[selection_.vertex].behind) {
      const auto& V = sv[selection_.vertex];
      for (int dy = -2; dy <= 2; ++dy)
        for (int dx = -2; dx <= 2; ++dx)
          plot(int(std::lround(V.x)) + dx, int(std::lround(V.y)) + dy, V.depth - 1e-4f,
               255, 170, 40, int32_t(mi), -1);
    }
  }

  stats.pixels_covered = fb_.non_background_pixels();
  stats.rendered = true;
  dirty_ = false;
  ++redraw_count_;
  stats.frame_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  return true;
}

const char* to_string(ViewDisplayMode m) {
  switch (m) {
    case ViewDisplayMode::Solid: return "solid";
    case ViewDisplayMode::Wireframe: return "wireframe";
    case ViewDisplayMode::Normals: return "normals";
    case ViewDisplayMode::UvChecker: return "uv_checker";
  }
  return "unknown";
}

const char* to_string(SelectionKind k) {
  switch (k) {
    case SelectionKind::None: return "none";
    case SelectionKind::Vertex: return "vertex";
    case SelectionKind::Edge: return "edge";
    case SelectionKind::Face: return "face";
  }
  return "unknown";
}

}  // namespace wmf
