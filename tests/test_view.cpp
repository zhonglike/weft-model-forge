// P1-C7 viewport layering tests: V0 snapshot value semantics, V1 selection
// and picking, V2 incremental updates / tiers / on-demand rendering.
// Red lines under test: the view layer never mutates the project, view
// state never pollutes the project hash, degradation never drops geometry.
#include <catch2/catch_amalgamated.hpp>
#include "wmf/commands.hpp"
#include "wmf/geometry.hpp"
#include "wmf/view.hpp"
#include <chrono>
#include <cmath>

using namespace wmf;

namespace {
Project sample_project() {
  Project p;
  p.name = "c7-test";
  Mesh box = make_box(2.0, 2.0, 2.0);
  box.name = "box";
  Mesh sphere = make_sphere(1.0, 16, 24);
  sphere.name = "sphere";
  for (auto& v : sphere.positions) v.x += 3.2;
  Material m;
  m.name = "m";
  m.base_color_factor = {0.8, 0.5, 0.25, 1.0};
  m.color_space_marked = true;
  m.license_spdx = "Apache-2.0";
  p.materials.push_back(m);
  box.material_index = 0;
  sphere.material_index = 0;
  p.meshes.push_back(box);
  p.meshes.push_back(sphere);
  return p;
}
}  // namespace

TEST_CASE("c7 v0 snapshot is value-semantics and headless", "[c7][view]") {
  Project p = sample_project();
  auto snap = build_view_snapshot(p);
  REQUIRE(snap.ok());
  CHECK(snap.value->meshes.size() == 2);
  CHECK(snap.value->total_faces == p.meshes[0].face_count() + p.meshes[1].face_count());
  CHECK(snap.value->project_hash == project_content_hash(p));
  CHECK_FALSE(snap.value->snapshot_hash.empty());
  CHECK_FALSE(snap.value->meshes[0].edges.empty());
  CHECK(snap.value->byte_size() > 0);

  // Mutating the project afterwards must not change the snapshot.
  std::string hash_before = snap.value->snapshot_hash;
  size_t faces_before = snap.value->total_faces;
  float x_before = snap.value->meshes[0].positions[0][0];
  move_vertex(p.meshes[0], 0, {5.0, 0.0, 0.0});
  CHECK(snap.value->snapshot_hash == hash_before);
  CHECK(snap.value->total_faces == faces_before);
  CHECK(snap.value->meshes[0].positions[0][0] == x_before);

  // Rebuilding from the mutated project reflects the change.
  auto snap2 = build_view_snapshot(p);
  REQUIRE(snap2.ok());
  CHECK(snap2.value->snapshot_hash != hash_before);
}

TEST_CASE("c7 v0 snapshot rejects structurally invalid meshes", "[c7][view]") {
  Project p;
  Mesh bad = make_box(1, 1, 1);
  bad.indices[0] = 99999;
  p.meshes.push_back(bad);
  auto snap = build_view_snapshot(p);
  CHECK_FALSE(snap.ok());
  CHECK(snap.error.code == ErrorCode::CorruptData);
}

TEST_CASE("c7 view operations never pollute the project hash", "[c7][view]") {
  Project p = sample_project();
  std::string hash_before = project_content_hash(p);
  ViewportAdapter adapter;
  RefreshReport rep;
  REQUIRE(adapter.refresh_from_project(p, rep).ok());
  RenderStats st;
  adapter.render_now(st);
  adapter.orbit(30, 10);
  adapter.zoom(1.5);
  adapter.pan(0.2, -0.1);
  adapter.set_mode(ViewDisplayMode::Wireframe);
  REQUIRE(adapter.select_face(0, 0).ok());
  REQUIRE(adapter.select_vertex(0, 1).ok());
  REQUIRE(adapter.select_edge(0, adapter.snapshot().meshes[0].edges[0][0],
                               adapter.snapshot().meshes[0].edges[0][1]).ok());
  adapter.clear_selection();
  adapter.render_if_dirty(st);
  CHECK(project_content_hash(p) == hash_before);
  CHECK(adapter.snapshot().project_hash == hash_before);
}

TEST_CASE("c7 v1 picking and selection kinds", "[c7][view]") {
  Project p = sample_project();
  ViewportAdapter adapter;
  RefreshReport rep;
  REQUIRE(adapter.refresh_from_project(p, rep).ok());
  RenderStats st;
  adapter.render_now(st);
  CHECK(st.rendered);
  CHECK(st.backend == "cpu_software");
  CHECK(st.triangles_drawn > 0);
  CHECK(st.pixels_covered > 100);

  // Find a hit pixel and verify pick consistency.
  PickResult pick;
  for (int y = 0; y < adapter.framebuffer().height && !pick.hit; y += 5)
    for (int x = 0; x < adapter.framebuffer().width && !pick.hit; x += 5)
      pick = adapter.pick(x, y);
  REQUIRE(pick.hit);
  CHECK(pick.mesh_index < adapter.snapshot().meshes.size());
  CHECK(pick.face < adapter.snapshot().meshes[pick.mesh_index].face_count());
  CHECK(pick.nearest_vertex < adapter.snapshot().meshes[pick.mesh_index].vertex_count());

  REQUIRE(adapter.select_face(pick.mesh_index, pick.face).ok());
  CHECK(adapter.selection().kind == SelectionKind::Face);
  REQUIRE(adapter.select_vertex(pick.mesh_index, pick.nearest_vertex).ok());
  CHECK(adapter.selection().kind == SelectionKind::Vertex);
  REQUIRE(adapter.select_edge(pick.mesh_index, pick.nearest_edge[0], pick.nearest_edge[1]).ok());
  CHECK(adapter.selection().kind == SelectionKind::Edge);

  // Invalid selections are named errors, never silent remaps.
  CHECK_FALSE(adapter.select_face(0, 999999).ok());
  CHECK_FALSE(adapter.select_vertex(99, 0).ok());
  CHECK_FALSE(adapter.select_edge(0, 0, 0).ok());
  // Selection survives a render and highlights (frame changes).
  adapter.render_if_dirty(st);
  CHECK(st.rendered);
}

TEST_CASE("c7 display modes render distinct frames", "[c7][view]") {
  Project p = sample_project();
  ViewportAdapter adapter;
  RefreshReport rep;
  REQUIRE(adapter.refresh_from_project(p, rep).ok());
  RenderStats st;
  adapter.set_mode(ViewDisplayMode::Solid);
  adapter.render_now(st);
  std::vector<uint8_t> solid = adapter.framebuffer().rgb;
  adapter.set_mode(ViewDisplayMode::Normals);
  adapter.render_if_dirty(st);
  CHECK(adapter.framebuffer().rgb != solid);
  adapter.set_mode(ViewDisplayMode::UvChecker);
  adapter.render_if_dirty(st);
  CHECK(adapter.framebuffer().rgb != solid);
  adapter.set_mode(ViewDisplayMode::Wireframe);
  adapter.render_if_dirty(st);
  CHECK(adapter.framebuffer().rgb != solid);
  CHECK(adapter.framebuffer().non_background_pixels() > 100);
}

TEST_CASE("c7 v2 incremental refresh rebuilds only dirty meshes", "[c7][view]") {
  Project p = sample_project();
  ViewportAdapter adapter;
  RefreshReport rep;
  REQUIRE(adapter.refresh_from_project(p, rep).ok());
  CHECK(rep.meshes_rebuilt == 2);
  CHECK(rep.meshes_reused == 0);

  // No change: everything reused.
  REQUIRE(adapter.refresh_from_project(p, rep).ok());
  CHECK(rep.meshes_rebuilt == 0);
  CHECK(rep.meshes_reused == 2);
  CHECK(rep.bytes_rebuilt == 0);

  // Change one mesh through the command layer (the only legal edit path),
  // then refresh: exactly that mesh is rebuilt.
  CommandLayer layer;
  CommandRequest req;
  req.command = "move_vertex";
  req.params_json = "{\"mesh\":1,\"vertex\":0,\"delta\":[0.05,0.0,0.0]}";
  req.actor = {"c7-test", ActorKind::Human, PermissionLevel::Admin, ""};
  CommandResult r = layer.execute_request(p, req);
  REQUIRE(r.ok());
  REQUIRE(adapter.refresh_from_project(p, rep).ok());
  CHECK(rep.meshes_rebuilt == 1);
  CHECK(rep.meshes_reused == 1);
  CHECK(rep.bytes_rebuilt > 0);
  CHECK(rep.bytes_rebuilt < rep.bytes_total);
  CHECK(adapter.snapshot().project_hash == project_content_hash(p));
}

TEST_CASE("c7 v2 on-demand rendering does no idle work", "[c7][view]") {
  Project p = sample_project();
  ViewportAdapter adapter;
  RefreshReport rep;
  REQUIRE(adapter.refresh_from_project(p, rep).ok());
  RenderStats st;
  REQUIRE(adapter.render_if_dirty(st));
  uint64_t redraws = adapter.redraw_count();
  auto t0 = std::chrono::steady_clock::now();
  int renders = 0;
  for (int i = 0; i < 2000; ++i) if (adapter.render_if_dirty(st)) ++renders;
  double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  CHECK(renders == 0);
  CHECK(adapter.redraw_count() == redraws);
  CHECK(ms < 100.0);  // idle loop is pure flag checks
  adapter.orbit(1.0, 0.0);
  CHECK(adapter.dirty());
  REQUIRE(adapter.render_if_dirty(st));
  CHECK(adapter.redraw_count() == redraws + 1);
}

TEST_CASE("c7 v2 tiers degrade presentation only, never geometry", "[c7][view]") {
  CHECK(view_tier_for_faces(100) == 0);
  CHECK(view_tier_for_faces(100000) == 1);
  CHECK(view_tier_for_faces(500000) == 2);
  CHECK(view_tier_for_faces(5000000) == 3);
  CHECK(view_tier_resolution_scale(0) == 1.0);
  CHECK(view_tier_resolution_scale(3) < view_tier_resolution_scale(1));
  CHECK(view_tier_degradation_notes(0).empty());
  CHECK_FALSE(view_tier_degradation_notes(2).empty());

  // A tier-2-scale mesh still rasterizes every face (no silent face drops).
  Project p;
  Mesh grid = make_plane(10.0, 10.0, 224, 224);  // 100,352 faces -> tier 1
  grid.name = "grid";
  p.meshes.push_back(grid);
  ViewportAdapter adapter;
  RefreshReport rep;
  REQUIRE(adapter.refresh_from_project(p, rep).ok());
  CHECK(adapter.tier() == 1);
  RenderStats st;
  adapter.render_now(st);
  CHECK(st.triangles_drawn + st.triangles_culled == adapter.snapshot().total_faces);
  CHECK(st.triangles_drawn > 0);
  CHECK_FALSE(st.degradation_notes.empty());
  CHECK(st.resolution_scale == view_tier_resolution_scale(1));
  CHECK(st.render_width < 640);
}

TEST_CASE("c7 pick on an edge-overlay pixel resolves to a face", "[c7][view]") {
  // Regression: edge overlay pixels carry no face id; picking one must
  // resolve to a nearby face of the same mesh, never face = UINT32_MAX.
  Project p = sample_project();
  ViewportAdapter adapter;
  RefreshReport rep;
  REQUIRE(adapter.refresh_from_project(p, rep).ok());
  RenderStats st;
  adapter.render_now(st);
  bool saw_edge_pixel = false;
  for (int y = 0; y < adapter.framebuffer().height; ++y) {
    for (int x = 0; x < adapter.framebuffer().width; ++x) {
      size_t idx = size_t(y) * size_t(adapter.framebuffer().width) + size_t(x);
      if (adapter.framebuffer().face_mesh[idx] >= 0 && adapter.framebuffer().face_index[idx] < 0) {
        saw_edge_pixel = true;
        PickResult pick = adapter.pick(x, y);
        REQUIRE(pick.hit);
        CHECK(pick.face < adapter.snapshot().meshes[pick.mesh_index].face_count());
        REQUIRE(adapter.select_face(pick.mesh_index, pick.face).ok());
        y = adapter.framebuffer().height;
        break;
      }
    }
  }
  CHECK(saw_edge_pixel);
}

TEST_CASE("c7 stale selection is dropped on refresh, not remapped", "[c7][view]") {
  Project p = sample_project();
  ViewportAdapter adapter;
  RefreshReport rep;
  REQUIRE(adapter.refresh_from_project(p, rep).ok());
  REQUIRE(adapter.select_face(1, 10).ok());
  Project smaller;
  smaller.meshes.push_back(make_box(1, 1, 1));
  REQUIRE(adapter.refresh_from_project(smaller, rep).ok());
  CHECK(adapter.selection().empty());
}
