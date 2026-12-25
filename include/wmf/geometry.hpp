#pragma once
#include "wmf/types.hpp"
#include <map>
#include <utility>
#include <vector>

namespace wmf {

// ---- Primitives (P1-C2 / T-02). All produce indexed triangle meshes with
// outward-consistent winding; normals/UVs generated. ----
Mesh make_box(double sx, double sy, double sz);
Mesh make_plane(double sx, double sz, int seg_x = 1, int seg_z = 1);
Mesh make_sphere(double radius, int rings = 16, int sectors = 24);
Mesh make_cylinder(double radius, double height, int sectors = 24);
Mesh make_cone(double radius, double height, int sectors = 24);

// ---- Normals ----
Vec3 face_normal(const Mesh& m, size_t face);
void compute_vertex_normals(Mesh& m);  // area-weighted smooth normals
void flip_normals(Mesh& m);            // reverse winding + negate normals

// ---- Half-edge topology analysis ----
struct HalfEdge {
  uint32_t origin = 0;
  uint32_t twin = UINT32_MAX;
  uint32_t next = 0;
  uint32_t face = 0;
};

struct TopologyReport {
  size_t face_count = 0;
  size_t edge_count = 0;
  std::vector<std::pair<uint32_t, uint32_t>> nonmanifold_edges;  // >2 faces
  std::vector<uint32_t> nonmanifold_vertices;                    // disconnected fan
  std::vector<std::pair<uint32_t, uint32_t>> boundary_edges;     // 1 face
  std::vector<uint32_t> degenerate_faces;                        // zero area / repeated index
  std::vector<uint32_t> inconsistent_faces;                      // shared edge same direction
  std::vector<uint32_t> isolated_vertices;
  std::vector<uint32_t> out_of_range_faces;
  bool watertight() const { return boundary_edges.empty() && nonmanifold_edges.empty(); }
};

TopologyReport analyze_topology(const Mesh& m);

// ---- Editing operations (used by command layer) ----
Error weld_vertices(Mesh& m, double tolerance, size_t& merged_count);
Error extrude_face(Mesh& m, uint32_t face, double distance);
Error move_vertex(Mesh& m, uint32_t vertex, Vec3 delta);
void translate_mesh(Mesh& m, Vec3 delta);  // rigid translation of all positions
Error normalize_weights(Mesh& m);
void compute_tangents(Mesh& m);  // per-vertex tangents from UV+normals (MikkTSpace-style handedness)

}  // namespace wmf
