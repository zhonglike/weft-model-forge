#include <catch2/catch_amalgamated.hpp>
#include "wmf/geometry.hpp"
#include "wmf/validation.hpp"
#include <cmath>

using namespace wmf;

TEST_CASE("T-02 primitives are manifold with consistent normals", "[c2][t02]") {
  for (Mesh m : {make_box(1, 1, 1), make_sphere(0.5, 12, 18), make_cylinder(0.5, 1, 16), make_cone(0.5, 1, 16)}) {
    auto topo = analyze_topology(m);
    INFO(m.name);
    REQUIRE(topo.nonmanifold_edges.empty());
    REQUIRE(topo.nonmanifold_vertices.empty());
    REQUIRE(topo.inconsistent_faces.empty());
    REQUIRE(topo.degenerate_faces.empty());
    REQUIRE(topo.out_of_range_faces.empty());
  }
  // Box analytic expectation: 12 triangles; sphere: 2 pole fans + (rings-2)*sectors*2.
  REQUIRE(make_box(1, 1, 1).face_count() == 12);
  REQUIRE(make_sphere(1, 4, 6).face_count() == 6 * 2 + (4 - 2) * 6 * 2);
  REQUIRE(make_plane(2, 2, 2, 2).face_count() == 8);
}

TEST_CASE("vertex normals point outward on sphere", "[c2]") {
  Mesh m = make_sphere(1, 8, 12);
  compute_vertex_normals(m);
  for (size_t i = 0; i < m.positions.size(); ++i) {
    if (length(m.positions[i]) < 1e-9) continue;
    REQUIRE(dot(normalize(m.positions[i]), m.normals[i]) > 0.9);
  }
}

TEST_CASE("T-04 non-manifold edge detected and located", "[c2][t04]") {
  Mesh m = make_box(1, 1, 1);
  // Add a third face sharing edge (0,1) of face 0 -> non-manifold edge.
  uint32_t extra = uint32_t(m.positions.size());
  m.positions.push_back({0, 0, 2});
  m.normals.push_back({0, 0, 1});
  m.uvs.push_back({0.5, 0.5});
  m.indices.insert(m.indices.end(), {m.indices[0], m.indices[1], extra});
  auto topo = analyze_topology(m);
  REQUIRE(!topo.nonmanifold_edges.empty());
  bool located = false;
  for (auto& e : topo.nonmanifold_edges)
    if ((e.first == m.indices[0] && e.second == m.indices[1]) ||
        (e.first == m.indices[1] && e.second == m.indices[0])) located = true;
  REQUIRE(located);
}

TEST_CASE("weld merges duplicated box corners", "[c2]") {
  Mesh m = make_box(1, 1, 1);
  REQUIRE(m.positions.size() == 24);
  size_t merged = 0;
  REQUIRE(weld_vertices(m, 1e-6, merged).ok());
  REQUIRE(merged == 16);
  REQUIRE(m.positions.size() == 8);
  auto topo = analyze_topology(m);
  REQUIRE(topo.watertight());
  REQUIRE(topo.nonmanifold_edges.empty());
}

TEST_CASE("extrude keeps mesh valid and grows volume", "[c2]") {
  Mesh m = make_box(1, 1, 1);
  size_t faces_before = m.face_count();
  REQUIRE(extrude_face(m, 0, 0.5).ok());
  REQUIRE(m.face_count() == faces_before + 6);
  auto topo = analyze_topology(m);
  REQUIRE(topo.nonmanifold_edges.empty());
  REQUIRE(topo.inconsistent_faces.empty());
  REQUIRE(!extrude_face(m, 9999, 0.5).ok());
}

TEST_CASE("flip normals reverses winding", "[c2]") {
  Mesh m = make_box(1, 1, 1);
  Vec3 before = face_normal(m, 0);
  flip_normals(m);
  Vec3 after = face_normal(m, 0);
  REQUIRE(dot(before, after) < 0);
  auto topo = analyze_topology(m);
  REQUIRE(topo.inconsistent_faces.empty());
}

TEST_CASE("tangents computed with handedness", "[c2]") {
  Mesh m = make_plane(1, 1, 1, 1);
  compute_tangents(m);
  REQUIRE(m.tangents.size() == m.positions.size());
  for (auto& t : m.tangents) {
    double l = std::sqrt(t.x * t.x + t.y * t.y + t.z * t.z);
    REQUIRE(l == Catch::Approx(1.0).margin(1e-6));
    REQUIRE(std::abs(t.w) == 1.0);
  }
}

TEST_CASE("all primitives pass the full validation engine (cap UV/normal regression)", "[c6][regression]") {
  // C6 evidence generation exposed that cylinder/cone caps reused side
  // vertices: cap UVs collapsed onto the v=0/1 lines (V-UV-02) and cap
  // faces carried radial normals (V-NORM-01), so create_primitive was
  // rejected by its own validation gate. Topology-only checks (T-02)
  // could not see this; full validation can.
  for (Mesh m : {make_box(1, 1, 1), make_plane(1, 1, 1, 1), make_sphere(0.5, 12, 18),
                 make_cylinder(0.5, 1, 16), make_cone(0.5, 1, 16)}) {
    Project p;
    p.meshes.push_back(m);
    auto rep = validate_project(p);
    INFO(m.name);
    REQUIRE(rep.blocker_count() == 0);
    REQUIRE(rep.qualified());
  }
}
