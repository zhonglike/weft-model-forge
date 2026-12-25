#pragma once
// WEFT MODEL FORGE — viewport layering (P1-C7).
//
// Layered, low-promise, measurable viewport tiers (GPT WFM-P1-C6 verdict):
//   V0 Headless  — stable value-semantics Mesh View Snapshots built from a
//                  Project state; no window/GPU/GUI dependency; automatable.
//   V1 Preview   — basic mesh display + vertex/edge/face selection + orbit
//                  camera on the CPU software path (labeled as such; never
//                  presented as a Vulkan GPU path).
//   V2 Tiered    — mesh-scale display tiers, incremental (per-mesh dirty)
//                  snapshot updates, on-demand rendering, measured costs.
//   V3 Real low-spec hardware conclusions: NOT VERIFIED (no real GPU in
//                  any current evidence environment).
//
// Red lines enforced by construction and locked by tests:
//   - The view layer takes `const Project&` everywhere; it cannot modify
//     the project, bypass the C5 command layer, or act as an AI write
//     entry. Model edits happen only through registered commands, after
//     which the host calls refresh_from_project().
//   - Snapshots are value copies: mutating a Project afterwards does not
//     change an existing snapshot, and selection/camera/display state
//     lives only in the adapter, never in the project or its hash.
//   - Degradation changes presentation cost only (render resolution,
//     shading simplification, overlay toggles). It never drops faces,
//     alters normals, or lowers validation standards; every degradation
//     is recorded in RenderStats::degradation_notes (visible degradation).
#include "wmf/types.hpp"
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace wmf {

// ---------------- V0: view snapshot (value semantics) ----------------

struct ViewMeshSnapshot {
  uint32_t mesh_index = 0;
  std::string name;
  std::vector<std::array<float, 3>> positions;
  std::vector<std::array<float, 3>> normals;   // empty when source has none
  std::vector<std::array<float, 2>> uvs;       // empty when source has none
  std::vector<uint32_t> indices;               // triangle list
  std::vector<std::array<uint32_t, 2>> edges;  // unique undirected edges
  std::array<double, 3> bounds_min{0, 0, 0};
  std::array<double, 3> bounds_max{0, 0, 0};
  std::array<double, 3> bounds_center{0, 0, 0};
  double bounds_radius = 0.0;
  std::array<double, 4> base_color{1, 1, 1, 1};  // from material, display only
  std::string content_hash;  // sha256 over canonical source-mesh bytes

  size_t vertex_count() const { return positions.size(); }
  size_t face_count() const { return indices.size() / 3; }
  size_t byte_size() const;
};

struct ViewSnapshot {
  std::string project_hash;   // project_content_hash at build time
  std::string snapshot_hash;  // sha256(project_hash + per-mesh hashes)
  std::vector<ViewMeshSnapshot> meshes;
  size_t total_vertices = 0;
  size_t total_faces = 0;
  std::array<double, 3> bounds_center{0, 0, 0};
  double bounds_radius = 1.0;

  size_t byte_size() const;
  std::string to_json() const;
};

// Canonical per-mesh content hash used for incremental-update detection.
std::string view_mesh_content_hash(const Mesh& m);

// Build a snapshot from a project state. Fails (named error) on structurally
// invalid meshes (out-of-range indices); never fabricates geometry.
Result<ViewSnapshot> build_view_snapshot(const Project& p);

// ---------------- Camera / selection (adapter-local state) ----------------

struct OrbitCamera {
  Vec3 target{0, 0, 0};
  double yaw_deg = 35.0;
  double pitch_deg = 25.0;
  double distance = 6.0;
  double fov_y_deg = 50.0;

  Vec3 eye() const;
  void orbit(double delta_yaw_deg, double delta_pitch_deg);
  void pan(double right, double up);
  void zoom(double factor);  // >1 moves closer
  void frame_bounds(Vec3 center, double radius);
};

enum class ViewDisplayMode { Solid, Wireframe, Normals, UvChecker };
enum class SelectionKind { None, Vertex, Edge, Face };

struct ViewSelection {
  SelectionKind kind = SelectionKind::None;
  uint32_t mesh_index = 0;
  uint32_t vertex = 0;                    // Vertex
  std::array<uint32_t, 2> edge{0, 0};     // Edge (sorted endpoints)
  uint32_t face = 0;                      // Face
  bool empty() const { return kind == SelectionKind::None; }
};

struct PickResult {
  bool hit = false;
  uint32_t mesh_index = 0;
  uint32_t face = 0;
  uint32_t nearest_vertex = 0;
  std::array<uint32_t, 2> nearest_edge{0, 0};
  double depth = 0.0;
};

// ---------------- Framebuffer + CPU software path ----------------

struct Framebuffer {
  int width = 0;
  int height = 0;
  std::vector<uint8_t> rgb;              // 3 bytes per pixel
  std::vector<float> depth;              // view-space distance, +inf = empty
  std::vector<int32_t> face_mesh;        // -1 = background
  std::vector<int32_t> face_index;       // -1 = background
  void resize(int w, int h);
  bool write_ppm(const std::string& path) const;
  bool write_bmp(const std::string& path) const;
  size_t non_background_pixels() const;
};

struct RefreshReport {
  size_t meshes_total = 0;
  size_t meshes_rebuilt = 0;
  size_t meshes_reused = 0;
  size_t bytes_rebuilt = 0;
  size_t bytes_total = 0;
  bool full_rebuild = false;
  double build_ms = 0.0;
};

struct RenderStats {
  bool rendered = false;
  double frame_ms = 0.0;
  size_t triangles_drawn = 0;
  size_t triangles_culled = 0;   // behind near plane / fully off-screen
  size_t pixels_covered = 0;
  int tier = 0;
  double resolution_scale = 1.0;
  int render_width = 0;
  int render_height = 0;
  std::string backend = "cpu_software";  // never a GPU claim
  std::vector<std::string> degradation_notes;
  size_t snapshot_bytes = 0;
};

struct ViewportConfig {
  int width = 640;
  int height = 480;
  ViewDisplayMode mode = ViewDisplayMode::Solid;
  bool auto_tier = true;
  int forced_tier = -1;  // -1 = auto by mesh scale
};

// Tier policy (V2): display cost tiers by total face count. Degradation is
// presentation-only and always recorded; geometry is never reduced.
int view_tier_for_faces(size_t total_faces);
double view_tier_resolution_scale(int tier);
std::vector<std::string> view_tier_degradation_notes(int tier);

class ViewportAdapter {
 public:
  explicit ViewportAdapter(ViewportConfig config = {});

  // V0/V2: (re)build the snapshot from a project state. Incremental: meshes
  // whose content hash is unchanged are reused byte-for-byte; only dirty
  // meshes are rebuilt (reported in RefreshReport).
  Error refresh_from_project(const Project& p, RefreshReport& report);
  const ViewSnapshot& snapshot() const { return snapshot_; }
  bool has_snapshot() const { return has_snapshot_; }

  // Camera + selection: adapter-local only; never touches the project.
  OrbitCamera& camera() { return camera_; }
  const OrbitCamera& camera() const { return camera_; }
  void orbit(double dyaw, double dpitch);
  void pan(double right, double up);
  void zoom(double factor);
  void set_mode(ViewDisplayMode mode);
  ViewDisplayMode mode() const { return config_.mode; }
  void resize(int width, int height);

  Error select_face(uint32_t mesh_index, uint32_t face);
  Error select_vertex(uint32_t mesh_index, uint32_t vertex);
  Error select_edge(uint32_t mesh_index, uint32_t a, uint32_t b);
  void clear_selection();
  const ViewSelection& selection() const { return selection_; }

  // Picking against the last rendered frame (face id buffer + projected
  // vertex/edge proximity). Requires a prior render.
  PickResult pick(int x, int y) const;

  // On-demand rendering: returns false (and does no work) when nothing is
  // dirty. Idle/minimized hosts therefore consume no sustained CPU.
  bool render_if_dirty(RenderStats& stats);
  // Force a render regardless of dirty state (benchmarks, evidence frames).
  bool render_now(RenderStats& stats);
  const Framebuffer& framebuffer() const { return fb_; }
  uint64_t redraw_count() const { return redraw_count_; }
  bool dirty() const { return dirty_; }
  int tier() const { return tier_; }

 private:
  ViewportConfig config_;
  ViewSnapshot snapshot_;
  bool has_snapshot_ = false;
  OrbitCamera camera_;
  ViewSelection selection_;
  Framebuffer fb_;
  bool dirty_ = true;
  uint64_t redraw_count_ = 0;
  int tier_ = 0;
  // Projected vertex cache from the last render, for picking.
  struct ProjectedVertex { float x = 0, y = 0, depth = 0; bool visible = false; };
  std::vector<std::vector<ProjectedVertex>> projected_;

  void mark_dirty() { dirty_ = true; }
  bool render_internal(RenderStats& stats);
};

const char* to_string(ViewDisplayMode m);
const char* to_string(SelectionKind k);

}  // namespace wmf
