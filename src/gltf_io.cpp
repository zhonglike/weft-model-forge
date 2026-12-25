#include "wmf/gltf_io.hpp"
#include "wmf/hash.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <set>

namespace wmf {
namespace {
using nlohmann::json;

constexpr uint32_t kGlbMagic = 0x46546C67;   // "glTF"
constexpr uint32_t kChunkJson = 0x4E4F534A;  // "JSON"
constexpr uint32_t kChunkBin = 0x004E4942;   // "BIN\0"

struct Fail {
  ImportErrorKind kind;
  std::string message;
};

uint32_t read_u32(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return v;
}
void append_u32(std::vector<uint8_t>& b, uint32_t v) {
  uint8_t t[4];
  std::memcpy(t, &v, 4);
  b.insert(b.end(), t, t + 4);
}
void pad4(std::vector<uint8_t>& b, uint8_t fill) {
  while (b.size() % 4 != 0) b.push_back(fill);
}

int component_size(int ct) {
  switch (ct) {
    case 5120: case 5121: return 1;
    case 5122: case 5123: return 2;
    case 5125: case 5126: return 4;
    default: return 0;
  }
}
int type_components(const std::string& t) {
  if (t == "SCALAR") return 1;
  if (t == "VEC2") return 2;
  if (t == "VEC3") return 3;
  if (t == "VEC4") return 4;
  if (t == "MAT4") return 16;
  return 0;
}

// Read one accessor element component as double (handles normalized ints).
bool read_component(const uint8_t* base, int ct, bool normalized, double& out) {
  switch (ct) {
    case 5120: { int8_t v; std::memcpy(&v, base, 1); out = normalized ? std::max(v / 127.0, -1.0) : v; return true; }
    case 5121: { uint8_t v; std::memcpy(&v, base, 1); out = normalized ? v / 255.0 : v; return true; }
    case 5122: { int16_t v; std::memcpy(&v, base, 2); out = normalized ? std::max(v / 32767.0, -1.0) : v; return true; }
    case 5123: { uint16_t v; std::memcpy(&v, base, 2); out = normalized ? v / 65535.0 : v; return true; }
    case 5125: { uint32_t v; std::memcpy(&v, base, 4); out = double(v); return true; }
    case 5126: { float v; std::memcpy(&v, base, 4); out = v; return true; }
    default: return false;
  }
}

struct AccessorView {
  const uint8_t* data = nullptr;
  size_t count = 0;
  int components = 0;
  int component_type = 0;
  size_t stride = 0;
  bool normalized = false;
  double at(size_t i, int c) const {
    double v = 0;
    read_component(data + i * stride + size_t(c) * component_size(component_type), component_type, normalized, v);
    return v;
  }
};

struct GlbDoc {
  json root;
  std::vector<uint8_t> bin;
};

Result<GlbDoc> parse_glb(const std::vector<uint8_t>& bytes, ImportReport& rep) {
  auto fail = [&](ImportErrorKind k, std::string m) {
    rep.kind = k; rep.message = std::move(m);
    return Result<GlbDoc>{};
  };
  if (bytes.size() < 12) return fail(ImportErrorKind::CorruptData, "file too small for GLB header");
  if (read_u32(bytes.data()) != kGlbMagic) return fail(ImportErrorKind::CorruptData, "bad GLB magic");
  if (read_u32(bytes.data() + 4) != 2) return fail(ImportErrorKind::UnsupportedFeature, "only glTF binary version 2 supported");
  uint32_t total = read_u32(bytes.data() + 8);
  if (total > bytes.size()) return fail(ImportErrorKind::CorruptData, "GLB declared length exceeds file size (truncated)");
  size_t off = 12;
  bool have_json = false;
  GlbDoc doc;
  while (off + 8 <= total) {
    uint32_t len = read_u32(bytes.data() + off);
    uint32_t type = read_u32(bytes.data() + off + 4);
    if (off + 8 + len > total) return fail(ImportErrorKind::CorruptData, "chunk exceeds GLB length (truncated)");
    const uint8_t* payload = bytes.data() + off + 8;
    if (type == kChunkJson) {
      if (have_json) return fail(ImportErrorKind::CorruptData, "duplicate JSON chunk");
      have_json = true;
      try {
        doc.root = json::parse(std::string(reinterpret_cast<const char*>(payload), len));
      } catch (const std::exception& e) {
        return fail(ImportErrorKind::CorruptData, std::string("JSON parse error: ") + e.what());
      }
    } else if (type == kChunkBin) {
      doc.bin.assign(payload, payload + len);
    }
    off += 8 + len;
  }
  if (!have_json) return fail(ImportErrorKind::CorruptData, "missing JSON chunk");
  if (doc.root.value("asset", json{}).value("version", "") != "2.0")
    return fail(ImportErrorKind::UnsupportedFeature, "only glTF 2.0 assets supported");
  // Extension gate (ADR-0002): Phase 1 supports no required extensions.
  if (doc.root.contains("extensionsRequired")) {
    for (auto& e : doc.root["extensionsRequired"]) {
      rep.rejected_extensions.push_back(e.get<std::string>());
    }
    if (!rep.rejected_extensions.empty()) {
      std::string names;
      for (auto& n : rep.rejected_extensions) names += (names.empty() ? "" : ", ") + n;
      return fail(ImportErrorKind::UnsupportedExtension,
                  "unknown required extension(s) rejected: " + names);
    }
  }
  if (doc.root.contains("extensionsUsed")) {
    for (auto& e : doc.root["extensionsUsed"]) {
      std::string name = e.get<std::string>();
      if (std::find(rep.rejected_extensions.begin(), rep.rejected_extensions.end(), name) == rep.rejected_extensions.end())
        rep.ignored_extensions.push_back(name);
    }
    if (!rep.ignored_extensions.empty())
      rep.notes.push_back("non-required extensions ignored and recorded; their semantics are not preserved in Phase 1");
  }
  return {doc, {}};
}

bool get_accessor(const GlbDoc& doc, int idx, AccessorView& out, ImportReport& rep, const std::string& what) {
  auto fail = [&](ImportErrorKind k, std::string m) { rep.kind = k; rep.message = std::move(m); return false; };
  if (!doc.root.contains("accessors") || idx < 0 || idx >= int(doc.root["accessors"].size()))
    return fail(ImportErrorKind::InvalidIndex, what + ": accessor index out of range");
  const json& acc = doc.root["accessors"][idx];
  if (acc.contains("sparse")) return fail(ImportErrorKind::UnsupportedFeature, what + ": sparse accessors not supported in Phase 1");
  int bv_idx = acc.value("bufferView", -1);
  if (bv_idx < 0 || !doc.root.contains("bufferViews") || bv_idx >= int(doc.root["bufferViews"].size()))
    return fail(ImportErrorKind::InvalidIndex, what + ": bufferView index out of range");
  const json& bv = doc.root["bufferViews"][bv_idx];
  if (bv.value("buffer", 0) != 0) return fail(ImportErrorKind::UnsupportedFeature, what + ": external buffers not supported in GLB import");
  int ct = acc.value("componentType", 0);
  int comp = type_components(acc.value("type", ""));
  int cs = component_size(ct);
  if (comp == 0 || cs == 0) return fail(ImportErrorKind::UnsupportedFeature, what + ": unsupported accessor type/componentType");
  size_t count = acc.value("count", size_t(0));
  size_t elem = size_t(comp) * cs;
  size_t stride = bv.value("byteStride", elem);
  if (stride < elem) return fail(ImportErrorKind::CorruptData, what + ": byteStride smaller than element size");
  size_t start = bv.value("byteOffset", size_t(0)) + acc.value("byteOffset", size_t(0));
  size_t need = count == 0 ? 0 : start + (count - 1) * stride + elem;
  if (need > doc.bin.size()) return fail(ImportErrorKind::CorruptData, what + ": accessor range exceeds BIN chunk");
  out.data = doc.bin.data() + start;
  out.count = count;
  out.components = comp;
  out.component_type = ct;
  out.stride = stride;
  out.normalized = acc.value("normalized", false);
  return true;
}

bool check_finite(const AccessorView& av, ImportReport& rep, const std::string& what) {
  if (av.component_type != 5126) return true;
  for (size_t i = 0; i < av.count; ++i)
    for (int c = 0; c < av.components; ++c)
      if (!std::isfinite(av.at(i, c))) {
        rep.kind = ImportErrorKind::NonFiniteData;
        rep.message = what + ": NaN/Inf at element " + std::to_string(i);
        return false;
      }
  return true;
}

// Minimal 4x4 for node transform baking (column-major, glTF convention).
struct Mat4 {
  double m[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
};
Mat4 mul(const Mat4& a, const Mat4& b) {
  Mat4 r{};
  for (int c = 0; c < 4; ++c)
    for (int row = 0; row < 4; ++row) {
      double s = 0;
      for (int k = 0; k < 4; ++k) s += a.m[k * 4 + row] * b.m[c * 4 + k];
      r.m[c * 4 + row] = s;
    }
  return r;
}
Vec3 xform_point(const Mat4& m, const Vec3& p) {
  return {m.m[0]*p.x + m.m[4]*p.y + m.m[8]*p.z + m.m[12],
          m.m[1]*p.x + m.m[5]*p.y + m.m[9]*p.z + m.m[13],
          m.m[2]*p.x + m.m[6]*p.y + m.m[10]*p.z + m.m[14]};
}
Vec3 xform_dir(const Mat4& m, const Vec3& p) {
  return {m.m[0]*p.x + m.m[4]*p.y + m.m[8]*p.z,
          m.m[1]*p.x + m.m[5]*p.y + m.m[9]*p.z,
          m.m[2]*p.x + m.m[6]*p.y + m.m[10]*p.z};
}
bool mat_is_identity(const Mat4& m) {
  const double id[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
  for (int i = 0; i < 16; ++i) if (std::abs(m.m[i] - id[i]) > 1e-12) return false;
  return true;
}
Mat4 node_local(const json& node) {
  Mat4 m;
  if (node.contains("matrix")) {
    for (int i = 0; i < 16 && i < int(node["matrix"].size()); ++i) m.m[i] = node["matrix"][i].get<double>();
    return m;
  }
  Vec3 t{0,0,0}, s{1,1,1};
  double q[4] = {0,0,0,1};
  if (node.contains("translation")) { auto& a = node["translation"]; t = {a[0].get<double>(), a[1].get<double>(), a[2].get<double>()}; }
  if (node.contains("scale")) { auto& a = node["scale"]; s = {a[0].get<double>(), a[1].get<double>(), a[2].get<double>()}; }
  if (node.contains("rotation")) { auto& a = node["rotation"]; for (int i = 0; i < 4; ++i) q[i] = a[i].get<double>(); }
  double x=q[0], y=q[1], z=q[2], w=q[3];
  Mat4 r;
  r.m[0]=1-2*(y*y+z*z); r.m[1]=2*(x*y+z*w);   r.m[2]=2*(x*z-y*w);
  r.m[4]=2*(x*y-z*w);   r.m[5]=1-2*(x*x+z*z); r.m[6]=2*(y*z+x*w);
  r.m[8]=2*(x*z+y*w);   r.m[9]=2*(y*z-x*w);   r.m[10]=1-2*(x*x+y*y);
  Mat4 sm; sm.m[0]=s.x; sm.m[5]=s.y; sm.m[10]=s.z;
  Mat4 out = mul(r, sm);
  out.m[12]=t.x; out.m[13]=t.y; out.m[14]=t.z;
  return out;
}

std::string image_ref_name(const GlbDoc& doc, int texture_idx) {
  if (!doc.root.contains("textures") || texture_idx < 0 || texture_idx >= int(doc.root["textures"].size())) return "";
  int src = doc.root["textures"][texture_idx].value("source", -1);
  if (!doc.root.contains("images") || src < 0 || src >= int(doc.root["images"].size())) return "";
  const json& img = doc.root["images"][src];
  if (img.contains("uri")) {
    std::string uri = img["uri"].get<std::string>();
    auto pos = uri.find_last_of('/');
    return pos == std::string::npos ? uri : uri.substr(pos + 1);
  }
  if (img.contains("name")) return img["name"].get<std::string>();
  return "embedded_image_" + std::to_string(src);
}

}  // namespace

ImportResult import_glb(const std::vector<uint8_t>& bytes, const std::string& project_name) {
  ImportResult res;
  auto parsed = parse_glb(bytes, res.report);
  if (!parsed.ok()) return res;
  const GlbDoc& doc = *parsed.value;
  const json& root = doc.root;
  auto fail = [&](ImportErrorKind k, std::string m) {
    res.report.kind = k; res.report.message = std::move(m);
    res.project.reset();
    return res;
  };

  Project p;
  p.name = project_name;
  if (root.contains("animations") && !root["animations"].empty())
    res.report.notes.push_back("animations present: ignored in Phase 1 (static skeleton imported), recorded here");
  // License provenance: our own exports carry it in asset.extras.wmf;
  // external assets without it stay unverified (V-LIC-01), never assumed.
  bool own_asset = false;
  if (root.contains("asset") && root["asset"].contains("extras") && root["asset"]["extras"].contains("wmf")) {
    auto& w = root["asset"]["extras"]["wmf"];
    p.license_spdx = w.value("license_spdx", "Apache-2.0");
    p.license_commercial_use = w.value("license_commercial_use", "unverified");
    own_asset = p.license_commercial_use != "unverified";
  }
  if (!own_asset) {
    p.license_spdx = "Apache-2.0";
    p.license_commercial_use = "unverified";
    p.unreviewed_assets.push_back("gltf_import:" + project_name);
  }

  // Materials
  if (root.contains("materials")) {
    for (auto& mj : root["materials"]) {
      Material m;
      m.name = mj.value("name", "material");
      if (mj.contains("pbrMetallicRoughness")) {
        auto& pbr = mj["pbrMetallicRoughness"];
        if (pbr.contains("baseColorFactor")) {
          auto& f = pbr["baseColorFactor"];
          m.base_color_factor = {f[0].get<double>(), f[1].get<double>(), f[2].get<double>(), f[3].get<double>()};
        }
        m.metallic = pbr.value("metallicFactor", 1.0);
        m.roughness = pbr.value("roughnessFactor", 1.0);
        if (pbr.contains("baseColorTexture")) m.base_color_texture = image_ref_name(doc, pbr["baseColorTexture"].value("index", -1));
        if (pbr.contains("metallicRoughnessTexture")) m.metallic_roughness_texture = image_ref_name(doc, pbr["metallicRoughnessTexture"].value("index", -1));
      }
      if (mj.contains("normalTexture")) m.normal_texture = image_ref_name(doc, mj["normalTexture"].value("index", -1));
      // glTF fixes color spaces by spec (baseColor sRGB, MR/normal linear).
      m.color_space_marked = true;
      if (mj.contains("extras") && mj["extras"].contains("wmf"))
        m.license_spdx = mj["extras"]["wmf"].value("license_spdx", "");
      p.materials.push_back(m);
    }
  }

  // Skin: Phase 1 skeleton is translation-only joints (core Bone model).
  std::map<int, int> joint_node_to_bone;  // glTF node index -> bone index
  int skin_idx = -1;
  if (root.contains("skins") && !root["skins"].empty()) skin_idx = 0;
  if (skin_idx >= 0) {
    auto& skin = root["skins"][skin_idx];
    std::vector<int> joints;
    for (auto& j : skin["joints"]) joints.push_back(j.get<int>());
    std::map<int, int> parent_of;
    if (root.contains("nodes")) {
      for (int i = 0; i < int(root["nodes"].size()); ++i) {
        if (root["nodes"][i].contains("children"))
          for (auto& c : root["nodes"][i]["children"]) parent_of[c.get<int>()] = i;
      }
    }
    for (int bi = 0; bi < int(joints.size()); ++bi) {
      int node_idx = joints[bi];
      if (!root.contains("nodes") || node_idx < 0 || node_idx >= int(root["nodes"].size()))
        return fail(ImportErrorKind::InvalidIndex, "skin joint node index out of range");
      const json& node = root["nodes"][node_idx];
      // Reject rotated/scaled joints: core Bone is translation-only (Phase 1 scope).
      bool rotated = false;
      if (node.contains("rotation")) {
        auto& r = node["rotation"];
        rotated = std::abs(r[0].get<double>()) > 1e-9 || std::abs(r[1].get<double>()) > 1e-9 ||
                  std::abs(r[2].get<double>()) > 1e-9 || std::abs(std::abs(r[3].get<double>()) - 1.0) > 1e-9;
      }
      if (node.contains("matrix") || rotated)
        return fail(ImportErrorKind::UnsupportedFeature,
                    "rotated/matrix joint nodes outside Phase 1 translation-only skeleton scope");
      Bone b;
      b.name = node.value("name", "bone_" + std::to_string(bi));
      if (node.contains("translation")) {
        auto& t = node["translation"];
        b.translation = {t[0].get<double>(), t[1].get<double>(), t[2].get<double>()};
      }
      joint_node_to_bone[node_idx] = bi;
      p.skeleton.push_back(b);
    }
    for (int bi = 0; bi < int(joints.size()); ++bi) {
      auto it = parent_of.find(joints[bi]);
      if (it != parent_of.end()) {
        auto jt = joint_node_to_bone.find(it->second);
        p.skeleton[bi].parent = jt == joint_node_to_bone.end() ? -1 : jt->second;
      }
    }
    res.report.notes.push_back("inverseBindMatrices not stored (translation-only skeleton); recomputed on export");
  }

  // Meshes via scene node walk with transform baking for unskinned meshes.
  std::vector<std::pair<int, Mat4>> mesh_nodes;  // (node idx, world matrix)
  std::function<bool(int, const Mat4&)> walk = [&](int node_idx, const Mat4& parent) -> bool {
    if (!root.contains("nodes") || node_idx < 0 || node_idx >= int(root["nodes"].size())) {
      res.report.kind = ImportErrorKind::InvalidIndex;
      res.report.message = "scene node index out of range";
      return false;
    }
    const json& node = root["nodes"][node_idx];
    Mat4 world = mul(parent, node_local(node));
    if (node.contains("mesh")) mesh_nodes.push_back({node_idx, world});
    if (node.contains("children"))
      for (auto& c : node["children"]) if (!walk(c.get<int>(), world)) return false;
    return true;
  };
  if (root.contains("scenes") && !root["scenes"].empty()) {
    int scene_idx = root.value("scene", 0);
    if (scene_idx < 0 || scene_idx >= int(root["scenes"].size()))
      return fail(ImportErrorKind::InvalidIndex, "scene index out of range");
    for (auto& n : root["scenes"][scene_idx]["nodes"]) if (!walk(n.get<int>(), Mat4{})) return res;
  } else if (root.contains("meshes")) {
    for (int i = 0; i < int(root["meshes"].size()); ++i) mesh_nodes.push_back({-1 - i, Mat4{}});
  }
  if (mesh_nodes.empty()) return fail(ImportErrorKind::MissingAttribute, "no meshes found in scene");

  for (auto& [node_idx, world] : mesh_nodes) {
    int mesh_idx;
    bool skinned = false;
    if (node_idx >= 0) {
      mesh_idx = root["nodes"][node_idx].value("mesh", -1);
      skinned = root["nodes"][node_idx].contains("skin");
    } else {
      mesh_idx = -1 - node_idx;
    }
    if (!root.contains("meshes") || mesh_idx < 0 || mesh_idx >= int(root["meshes"].size()))
      return fail(ImportErrorKind::InvalidIndex, "node mesh index out of range");
    if (skinned && !mat_is_identity(world))
      return fail(ImportErrorKind::UnsupportedFeature, "transformed skinned node outside Phase 1 scope");
    const json& meshj = root["meshes"][mesh_idx];
    std::string mesh_name = meshj.value("name", "mesh_" + std::to_string(mesh_idx));
    int prim_no = 0;
    for (auto& prim : meshj["primitives"]) {
      if (prim.value("mode", 4) != 4)
        return fail(ImportErrorKind::UnsupportedFeature, "only TRIANGLES primitives supported in Phase 1");
      Mesh m;
      m.name = meshj["primitives"].size() > 1 ? mesh_name + "#" + std::to_string(prim_no) : mesh_name;
      prim_no++;
      m.material_index = prim.value("material", -1);
      if (m.material_index >= int(p.materials.size()))
        return fail(ImportErrorKind::InvalidIndex, "primitive material index out of range");
      auto& attrs = prim["attributes"];
      if (!attrs.contains("POSITION"))
        return fail(ImportErrorKind::MissingAttribute, "primitive missing POSITION attribute");
      AccessorView pos;
      if (!get_accessor(doc, attrs["POSITION"].get<int>(), pos, res.report, "POSITION")) return res;
      if (pos.components != 3) return fail(ImportErrorKind::UnsupportedFeature, "POSITION must be VEC3");
      if (!check_finite(pos, res.report, "POSITION")) return res;
      m.positions.resize(pos.count);
      for (size_t i = 0; i < pos.count; ++i) {
        Vec3 v{pos.at(i, 0), pos.at(i, 1), pos.at(i, 2)};
        m.positions[i] = skinned ? v : xform_point(world, v);
      }
      if (attrs.contains("NORMAL")) {
        AccessorView av;
        if (!get_accessor(doc, attrs["NORMAL"].get<int>(), av, res.report, "NORMAL")) return res;
        if (av.count != pos.count || av.components != 3) return fail(ImportErrorKind::CorruptData, "NORMAL count/type mismatch");
        if (!check_finite(av, res.report, "NORMAL")) return res;
        m.normals.resize(av.count);
        for (size_t i = 0; i < av.count; ++i) {
          Vec3 v{av.at(i, 0), av.at(i, 1), av.at(i, 2)};
          m.normals[i] = normalize(skinned ? v : xform_dir(world, v));
        }
      }
      if (attrs.contains("TANGENT")) {
        AccessorView av;
        if (!get_accessor(doc, attrs["TANGENT"].get<int>(), av, res.report, "TANGENT")) return res;
        if (av.count != pos.count || av.components != 4) return fail(ImportErrorKind::CorruptData, "TANGENT count/type mismatch");
        if (!check_finite(av, res.report, "TANGENT")) return res;
        m.tangents.resize(av.count);
        for (size_t i = 0; i < av.count; ++i) {
          Vec3 v = normalize(skinned ? Vec3{av.at(i,0), av.at(i,1), av.at(i,2)}
                                     : xform_dir(world, {av.at(i,0), av.at(i,1), av.at(i,2)}));
          double w = av.at(i, 3);
          m.tangents[i] = {v.x, v.y, v.z, w < 0 ? -1.0 : 1.0};
        }
      }
      if (attrs.contains("TEXCOORD_0")) {
        AccessorView av;
        if (!get_accessor(doc, attrs["TEXCOORD_0"].get<int>(), av, res.report, "TEXCOORD_0")) return res;
        if (av.count != pos.count || av.components != 2) return fail(ImportErrorKind::CorruptData, "TEXCOORD_0 count/type mismatch");
        if (!check_finite(av, res.report, "TEXCOORD_0")) return res;
        m.uvs.resize(av.count);
        for (size_t i = 0; i < av.count; ++i) m.uvs[i] = {av.at(i, 0), av.at(i, 1)};
      }
      if (attrs.contains("JOINTS_0") && attrs.contains("WEIGHTS_0")) {
        AccessorView jv, wv;
        if (!get_accessor(doc, attrs["JOINTS_0"].get<int>(), jv, res.report, "JOINTS_0")) return res;
        if (!get_accessor(doc, attrs["WEIGHTS_0"].get<int>(), wv, res.report, "WEIGHTS_0")) return res;
        if (jv.count != pos.count || wv.count != pos.count || jv.components != 4 || wv.components != 4)
          return fail(ImportErrorKind::CorruptData, "JOINTS_0/WEIGHTS_0 count/type mismatch");
        if (!check_finite(wv, res.report, "WEIGHTS_0")) return res;
        m.joints.resize(jv.count);
        m.weights.resize(wv.count);
        for (size_t i = 0; i < jv.count; ++i) {
          for (int c = 0; c < 4; ++c) {
            double j = jv.at(i, c);
            if (j < 0 || j > 65535) return fail(ImportErrorKind::InvalidIndex, "joint index out of uint16 range");
            m.joints[i][c] = uint16_t(j);
          }
          m.weights[i] = {wv.at(i, 0), wv.at(i, 1), wv.at(i, 2), wv.at(i, 3)};
        }
      }
      if (prim.contains("indices")) {
        AccessorView iv;
        if (!get_accessor(doc, prim["indices"].get<int>(), iv, res.report, "indices")) return res;
        if (iv.components != 1) return fail(ImportErrorKind::CorruptData, "indices must be SCALAR");
        if (iv.count % 3 != 0) return fail(ImportErrorKind::CorruptData, "index count not a multiple of 3");
        m.indices.resize(iv.count);
        for (size_t i = 0; i < iv.count; ++i) {
          double v = iv.at(i, 0);
          if (v < 0 || v >= double(pos.count))
            return fail(ImportErrorKind::InvalidIndex, "vertex index out of range: " + std::to_string(uint32_t(v)));
          m.indices[i] = uint32_t(v);
        }
      } else {
        if (pos.count % 3 != 0) return fail(ImportErrorKind::CorruptData, "non-indexed vertex count not a multiple of 3");
        m.indices.resize(pos.count);
        for (size_t i = 0; i < pos.count; ++i) m.indices[i] = uint32_t(i);
      }
      p.meshes.push_back(std::move(m));
    }
  }
  if (p.meshes.empty()) return fail(ImportErrorKind::MissingAttribute, "no mesh primitives imported");
  res.project = std::move(p);
  return res;
}

ImportResult import_glb_file(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  ImportResult res;
  if (!in) {
    res.report.kind = ImportErrorKind::CorruptData;
    res.report.message = "cannot open file: " + path;
    return res;
  }
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  std::string name = path;
  auto slash = name.find_last_of('/');
  if (slash != std::string::npos) name = name.substr(slash + 1);
  auto dot = name.find_last_of('.');
  if (dot != std::string::npos) name = name.substr(0, dot);
  return import_glb(bytes, name);
}

namespace {

std::string utc_now() {
  std::time_t t = std::time(nullptr);
  std::tm tmv{};
#if defined(_WIN32)
  gmtime_s(&tmv, &t);
#else
  gmtime_r(&t, &tmv);
#endif
  char buf[32];
  std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tmv);
  return buf;
}

std::string uuid_from_hash(const std::string& hex) {
  // Deterministic UUID-shaped id derived from content hash (v4 layout bits).
  std::string h = hex.substr(0, 32);
  h[12] = '4';
  h[16] = '8';
  return h.substr(0, 8) + "-" + h.substr(8, 4) + "-" + h.substr(12, 4) + "-" + h.substr(16, 4) + "-" + h.substr(20, 12);
}

struct BinBuilder {
  std::vector<uint8_t> bin;
  json buffer_views = json::array();
  json accessors = json::array();
  int add_view(const void* data, size_t size, int target) {
    while (bin.size() % 4 != 0) bin.push_back(0);
    json bv;
    bv["buffer"] = 0;
    bv["byteOffset"] = bin.size();
    bv["byteLength"] = size;
    if (target) bv["target"] = target;
    const uint8_t* p = static_cast<const uint8_t*>(data);
    bin.insert(bin.end(), p, p + size);
    buffer_views.push_back(bv);
    return int(buffer_views.size()) - 1;
  }
  int add_accessor(int view, int component_type, size_t count, const char* type,
                   const std::vector<double>& mn = {}, const std::vector<double>& mx = {}) {
    json acc;
    acc["bufferView"] = view;
    acc["componentType"] = component_type;
    acc["count"] = count;
    acc["type"] = type;
    if (!mn.empty()) acc["min"] = mn;
    if (!mx.empty()) acc["max"] = mx;
    accessors.push_back(acc);
    return int(accessors.size()) - 1;
  }
};

std::vector<float> flatten3(const std::vector<Vec3>& v) {
  std::vector<float> out;
  out.reserve(v.size() * 3);
  for (auto& p : v) { out.push_back(float(p.x)); out.push_back(float(p.y)); out.push_back(float(p.z)); }
  return out;
}

}  // namespace

ExportResult export_glb(const Project& p, std::vector<uint8_t>& out_bytes, bool test_export) {
  ExportResult res;
  res.validation = validate_project(p);  // ADR-0003: no bypass path

  BinBuilder bb;
  json root;
  root["asset"] = {{"version", "2.0"}, {"generator", std::string("WEFT MODEL FORGE ") + kProductVersion},
                   {"extras", {{"wmf", {{"license_spdx", p.license_spdx},
                                        {"license_commercial_use", p.license_commercial_use},
                                        {"producer_version", kProductVersion}}}}}};
  json meshes = json::array(), nodes = json::array(), materials = json::array();
  json images = json::array(), textures = json::array();
  std::map<std::string, int> image_index;

  auto texture_ref = [&](const std::string& path) -> int {
    if (path.empty()) return -1;
    auto it = image_index.find(path);
    if (it != image_index.end()) return it->second;
    json img;
    img["uri"] = path;
    img["name"] = path;
    images.push_back(img);
    json tex;
    tex["source"] = int(images.size()) - 1;
    textures.push_back(tex);
    int idx = int(textures.size()) - 1;
    image_index[path] = idx;
    return idx;
  };

  for (auto& m : p.materials) {
    json mj;
    mj["name"] = m.name;
    json pbr;
    pbr["baseColorFactor"] = {m.base_color_factor.x, m.base_color_factor.y, m.base_color_factor.z, m.base_color_factor.w};
    pbr["metallicFactor"] = m.metallic;
    pbr["roughnessFactor"] = m.roughness;
    int bc = texture_ref(m.base_color_texture);
    if (bc >= 0) pbr["baseColorTexture"] = {{"index", bc}};
    int mr = texture_ref(m.metallic_roughness_texture);
    if (mr >= 0) pbr["metallicRoughnessTexture"] = {{"index", mr}};
    mj["pbrMetallicRoughness"] = pbr;
    int nt = texture_ref(m.normal_texture);
    if (nt >= 0) mj["normalTexture"] = {{"index", nt}};
    if (!m.license_spdx.empty()) mj["extras"] = {{"wmf", {{"license_spdx", m.license_spdx}}}};
    materials.push_back(mj);
  }

  // Skeleton nodes first (joint node indices recorded for skin).
  std::vector<int> bone_node(p.skeleton.size(), -1);
  for (size_t i = 0; i < p.skeleton.size(); ++i) {
    json n;
    n["name"] = p.skeleton[i].name;
    n["translation"] = {p.skeleton[i].translation.x, p.skeleton[i].translation.y, p.skeleton[i].translation.z};
    bone_node[i] = int(nodes.size());
    nodes.push_back(n);
  }
  for (size_t i = 0; i < p.skeleton.size(); ++i) {
    int par = p.skeleton[i].parent;
    if (par >= 0 && par < int(p.skeleton.size())) {
      auto& pn = nodes[bone_node[par]];
      if (!pn.contains("children")) pn["children"] = json::array();
      pn["children"].push_back(bone_node[i]);
    }
  }

  json scene_nodes = json::array();
  for (size_t i = 0; i < p.skeleton.size(); ++i)
    if (p.skeleton[i].parent < 0) scene_nodes.push_back(bone_node[i]);

  bool any_skin = false;
  for (auto& m : p.meshes) if (!m.joints.empty() && !p.skeleton.empty()) any_skin = true;
  int skin_index = -1;
  if (any_skin) {
    // Inverse bind matrices for translation-only skeleton: inverse of
    // accumulated translation chain.
    std::vector<float> ibm;
    for (size_t i = 0; i < p.skeleton.size(); ++i) {
      Vec3 acc{0, 0, 0};
      int cur = int(i);
      std::set<int> seen;
      while (cur >= 0 && cur < int(p.skeleton.size()) && seen.insert(cur).second) {
        acc = acc + p.skeleton[cur].translation;
        cur = p.skeleton[cur].parent;
      }
      float mat[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, float(-acc.x), float(-acc.y), float(-acc.z), 1};
      ibm.insert(ibm.end(), mat, mat + 16);
    }
    int view = bb.add_view(ibm.data(), ibm.size() * 4, 0);
    int acc = bb.add_accessor(view, 5126, p.skeleton.size(), "MAT4");
    json skin;
    skin["inverseBindMatrices"] = acc;
    skin["joints"] = json::array();
    for (int bn : bone_node) skin["joints"].push_back(bn);
    skin["skeleton"] = bone_node.empty() ? 0 : bone_node[0];
    root["skins"] = json::array({skin});
    skin_index = 0;
  }

  for (auto& m : p.meshes) {
    json prim;
    json attrs;
    {
      auto flat = flatten3(m.positions);
      int view = bb.add_view(flat.data(), flat.size() * 4, 34962);
      std::vector<double> mn(3, 1e300), mx(3, -1e300);
      for (auto& v : m.positions) {
        mn[0] = std::min(mn[0], v.x); mn[1] = std::min(mn[1], v.y); mn[2] = std::min(mn[2], v.z);
        mx[0] = std::max(mx[0], v.x); mx[1] = std::max(mx[1], v.y); mx[2] = std::max(mx[2], v.z);
      }
      if (m.positions.empty()) { mn = {0, 0, 0}; mx = {0, 0, 0}; }
      attrs["POSITION"] = bb.add_accessor(view, 5126, m.positions.size(), "VEC3", mn, mx);
    }
    if (m.normals.size() == m.positions.size() && !m.normals.empty()) {
      std::vector<Vec3> nrm;
      for (auto& n : m.normals) nrm.push_back(normalize(n));
      auto flat = flatten3(nrm);
      int view = bb.add_view(flat.data(), flat.size() * 4, 34962);
      attrs["NORMAL"] = bb.add_accessor(view, 5126, nrm.size(), "VEC3");
    }
    if (m.tangents.size() == m.positions.size() && !m.tangents.empty()) {
      std::vector<float> flat;
      for (auto& t : m.tangents) {
        Vec3 n = normalize({t.x, t.y, t.z});
        flat.push_back(float(n.x)); flat.push_back(float(n.y)); flat.push_back(float(n.z));
        flat.push_back(t.w < 0 ? -1.0f : 1.0f);
      }
      int view = bb.add_view(flat.data(), flat.size() * 4, 34962);
      attrs["TANGENT"] = bb.add_accessor(view, 5126, m.tangents.size(), "VEC4");
    }
    if (m.uvs.size() == m.positions.size() && !m.uvs.empty()) {
      std::vector<float> flat;
      for (auto& uv : m.uvs) { flat.push_back(float(uv.x)); flat.push_back(float(uv.y)); }
      int view = bb.add_view(flat.data(), flat.size() * 4, 34962);
      attrs["TEXCOORD_0"] = bb.add_accessor(view, 5126, m.uvs.size(), "VEC2");
    }
    if (!m.joints.empty() && m.joints.size() == m.positions.size() && !p.skeleton.empty()) {
      uint16_t jmax = 0;
      for (auto& j : m.joints) for (int c = 0; c < 4; ++c) jmax = std::max(jmax, j[c]);
      if (jmax < 256) {
        std::vector<uint8_t> flat;
        for (auto& j : m.joints) for (int c = 0; c < 4; ++c) flat.push_back(uint8_t(j[c]));
        int view = bb.add_view(flat.data(), flat.size(), 34962);
        attrs["JOINTS_0"] = bb.add_accessor(view, 5121, m.joints.size(), "VEC4");
      } else {
        std::vector<uint16_t> flat;
        for (auto& j : m.joints) for (int c = 0; c < 4; ++c) flat.push_back(j[c]);
        int view = bb.add_view(flat.data(), flat.size() * 2, 34962);
        attrs["JOINTS_0"] = bb.add_accessor(view, 5123, m.joints.size(), "VEC4");
      }
      std::vector<float> flat;
      for (auto& w : m.weights) {
        flat.push_back(float(w.x)); flat.push_back(float(w.y)); flat.push_back(float(w.z)); flat.push_back(float(w.w));
      }
      int view = bb.add_view(flat.data(), flat.size() * 4, 34962);
      attrs["WEIGHTS_0"] = bb.add_accessor(view, 5126, m.weights.size(), "VEC4");
    }
    prim["attributes"] = attrs;
    {
      int view = bb.add_view(m.indices.data(), m.indices.size() * 4, 34963);
      prim["indices"] = bb.add_accessor(view, 5125, m.indices.size(), "SCALAR");
    }
    if (m.material_index >= 0 && m.material_index < int(p.materials.size())) prim["material"] = m.material_index;
    json meshj;
    meshj["name"] = m.name;
    meshj["primitives"] = json::array({prim});
    int mesh_idx = int(meshes.size());
    meshes.push_back(meshj);
    json node;
    node["name"] = m.name;
    node["mesh"] = mesh_idx;
    if (skin_index >= 0 && !m.joints.empty()) node["skin"] = skin_index;
    scene_nodes.push_back(int(nodes.size()));
    nodes.push_back(node);
  }

  root["meshes"] = meshes;
  root["nodes"] = nodes;
  if (!materials.empty()) root["materials"] = materials;
  if (!images.empty()) { root["images"] = images; root["textures"] = textures; }
  root["scenes"] = json::array({json{{"nodes", scene_nodes}}});
  root["scene"] = 0;
  root["buffers"] = json::array({json{{"byteLength", bb.bin.size()}}});
  root["bufferViews"] = bb.buffer_views;
  root["accessors"] = bb.accessors;

  std::string json_text = root.dump();
  std::vector<uint8_t> json_chunk(json_text.begin(), json_text.end());
  pad4(json_chunk, 0x20);
  std::vector<uint8_t> bin_chunk = bb.bin;
  pad4(bin_chunk, 0x00);
  out_bytes.clear();
  append_u32(out_bytes, kGlbMagic);
  append_u32(out_bytes, 2);
  append_u32(out_bytes, uint32_t(12 + 8 + json_chunk.size() + 8 + bin_chunk.size()));
  append_u32(out_bytes, uint32_t(json_chunk.size()));
  append_u32(out_bytes, kChunkJson);
  out_bytes.insert(out_bytes.end(), json_chunk.begin(), json_chunk.end());
  append_u32(out_bytes, uint32_t(bin_chunk.size()));
  append_u32(out_bytes, kChunkBin);
  out_bytes.insert(out_bytes.end(), bin_chunk.begin(), bin_chunk.end());

  res.content_hash = sha256_hex(out_bytes);
  size_t tris = 0;
  for (auto& m : p.meshes) tris += m.face_count();
  json man;
  man["asset_id"] = uuid_from_hash(res.content_hash);
  man["asset_type"] = "model";
  man["name"] = p.name;
  man["format"] = "gltf-binary";
  man["format_version"] = "2.0";
  man["producer"] = {{"name", "WEFT MODEL FORGE"}, {"version", kProductVersion}};
  man["created_at"] = utc_now();
  man["license"] = {{"spdx_or_custom", p.license_spdx}, {"commercial_use", p.license_commercial_use}};
  man["validation_status"] = res.validation.status();
  man["qualified"] = res.validation.qualified() && !test_export;
  man["validation_report_ref"] = "validation_report.json";
  man["dependencies"] = json::array();
  man["compatibility"] = {{"asset_exchange_version", kAssetExchangeVersion}, {"api_version_range", ">=1.0 <2.0"}};
  man["content_hash"] = res.content_hash;
  man["triangle_count"] = tris;
  man["knowledge_version"] = kKnowledgeVersion;
  man["skill_version"] = kSkillVersion;
  man["validation_rules_version"] = kValidationRulesVersion;
  man["tolerance_version"] = kToleranceVersion;
  man["tolerance_status"] = kToleranceStatus;
  man["knowledge_refs"] = json::array();
  for (auto& k : p.knowledge_refs) man["knowledge_refs"].push_back({{"id", k.id}, {"version", k.version}});
  man["collision_proxies"] = json::array();
  for (auto& c : p.collision_proxies)
    man["collision_proxies"].push_back(
        {{"mesh_index", c.mesh_index},
         {"mesh_name", c.mesh_index >= 0 && c.mesh_index < int32_t(p.meshes.size()) ? p.meshes[size_t(c.mesh_index)].name : ""},
         {"kind", c.kind},
         {"center", {c.center.x, c.center.y, c.center.z}},
         {"extents", {c.extents.x, c.extents.y, c.extents.z}}});
  man["triangle_budget"] = {{"total_triangles", tris},
                            {"per_mesh", [&] {
                               json arr = json::array();
                               for (auto& m : p.meshes) arr.push_back({{"name", m.name}, {"triangles", m.face_count()}});
                               return arr;
                             }()},
                            {"lod_status", "deferred (V-LOD-01); budget report only"}};
  man["export_settings"] = {{"test_export", test_export}};
  man["provenance"] = {{"origin", "human_edited"}, {"toolchain", json::array({"weft-model-forge"})}};
  res.manifest_json = man.dump(2);
  return res;
}

ExportResult export_glb_file(const Project& p, const std::string& glb_path,
                             const std::string& manifest_path, bool test_export) {
  std::vector<uint8_t> bytes;
  ExportResult res = export_glb(p, bytes, test_export);
  std::ofstream out(glb_path, std::ios::binary);
  if (!out) { res.error = {ErrorCode::IoError, "cannot write " + glb_path}; return res; }
  out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
  out.close();
  if (!manifest_path.empty()) {
    std::ofstream mf(manifest_path);
    if (!mf) { res.error = {ErrorCode::IoError, "cannot write " + manifest_path}; return res; }
    mf << res.manifest_json;
    // validation report next to manifest (manifest.validation_report_ref)
    std::string dir = manifest_path;
    auto slash = dir.find_last_of('/');
    std::string report_path = (slash == std::string::npos ? "" : dir.substr(0, slash + 1)) + "validation_report.json";
    std::ofstream rf(report_path);
    if (rf) rf << res.validation.to_json();
  }
  return res;
}

// ---------------- semantic comparison ----------------
CompareReport compare_projects(const Project& a, const Project& b) {
  CompareReport rep;
  const ToleranceSet& T = tolerances();
  auto exact = [&](const std::string& field, bool ok, std::string detail = "") {
    rep.fields.push_back({field, true, ok, 0.0, 0.0, std::move(detail)});
  };
  auto numeric = [&](const std::string& field, double max_err, double tol, std::string detail = "") {
    rep.fields.push_back({field, false, max_err <= tol, max_err, tol, std::move(detail)});
  };

  exact("mesh_count", a.meshes.size() == b.meshes.size(),
        std::to_string(a.meshes.size()) + " vs " + std::to_string(b.meshes.size()));
  exact("material_count", a.materials.size() == b.materials.size());
  exact("skeleton_count", a.skeleton.size() == b.skeleton.size());

  size_t nm = std::min(a.meshes.size(), b.meshes.size());
  for (size_t i = 0; i < nm; ++i) {
    const Mesh& x = a.meshes[i];
    const Mesh& y = b.meshes[i];
    std::string base = "mesh[" + std::to_string(i) + "]";
    exact(base + ".vertex_count", x.positions.size() == y.positions.size());
    exact(base + ".index_topology", x.indices == y.indices);
    exact(base + ".material_index", x.material_index == y.material_index);
    size_t nv = std::min(x.positions.size(), y.positions.size());
    double pe = 0;
    for (size_t v = 0; v < nv; ++v) {
      pe = std::max({pe, std::abs(x.positions[v].x - y.positions[v].x),
                     std::abs(x.positions[v].y - y.positions[v].y),
                     std::abs(x.positions[v].z - y.positions[v].z)});
    }
    numeric(base + ".position", pe, T.position_abs);
    if (x.normals.size() == x.positions.size() && y.normals.size() == y.positions.size() && nv > 0) {
      double ne = 0, ang = 0;
      for (size_t v = 0; v < nv; ++v) {
        Vec3 nx = normalize(x.normals[v]), ny = normalize(y.normals[v]);
        ne = std::max({ne, std::abs(nx.x - ny.x), std::abs(nx.y - ny.y), std::abs(nx.z - ny.z)});
        double d = std::clamp(dot(nx, ny), -1.0, 1.0);
        ang = std::max(ang, std::acos(d) * 180.0 / 3.141592653589793);
      }
      numeric(base + ".normal", ne, T.normal_abs);
      numeric(base + ".normal_angle_deg", ang, T.normal_angle_deg);
    }
    if (x.tangents.size() == x.positions.size() && y.tangents.size() == y.positions.size() && nv > 0) {
      double te = 0;
      bool sign_ok = true;
      for (size_t v = 0; v < nv; ++v) {
        Vec3 tx = normalize({x.tangents[v].x, x.tangents[v].y, x.tangents[v].z});
        Vec3 ty = normalize({y.tangents[v].x, y.tangents[v].y, y.tangents[v].z});
        te = std::max({te, std::abs(tx.x - ty.x), std::abs(tx.y - ty.y), std::abs(tx.z - ty.z)});
        if ((x.tangents[v].w < 0) != (y.tangents[v].w < 0)) sign_ok = false;
      }
      numeric(base + ".tangent", te, T.tangent_abs);
      exact(base + ".tangent_w_sign", sign_ok);
    }
    if (x.uvs.size() == x.positions.size() && y.uvs.size() == y.positions.size() && nv > 0) {
      double ue = 0;
      for (size_t v = 0; v < nv; ++v)
        ue = std::max({ue, std::abs(x.uvs[v].x - y.uvs[v].x), std::abs(x.uvs[v].y - y.uvs[v].y)});
      numeric(base + ".uv", ue, T.uv_abs);
    }
    if (!x.joints.empty() || !y.joints.empty()) {
      exact(base + ".joints", x.joints == y.joints);
      double we = 0;
      size_t nw = std::min(x.weights.size(), y.weights.size());
      for (size_t v = 0; v < nw; ++v) {
        we = std::max({we, std::abs(x.weights[v].x - y.weights[v].x), std::abs(x.weights[v].y - y.weights[v].y),
                       std::abs(x.weights[v].z - y.weights[v].z), std::abs(x.weights[v].w - y.weights[v].w)});
      }
      numeric(base + ".weights", we, T.weight_abs);
    }
  }

  size_t nmat = std::min(a.materials.size(), b.materials.size());
  for (size_t i = 0; i < nmat; ++i) {
    const Material& x = a.materials[i];
    const Material& y = b.materials[i];
    std::string base = "material[" + std::to_string(i) + "]";
    double me = std::max({std::abs(x.metallic - y.metallic), std::abs(x.roughness - y.roughness),
                          std::abs(x.base_color_factor.x - y.base_color_factor.x),
                          std::abs(x.base_color_factor.y - y.base_color_factor.y),
                          std::abs(x.base_color_factor.z - y.base_color_factor.z),
                          std::abs(x.base_color_factor.w - y.base_color_factor.w)});
    numeric(base + ".pbr_scalars", me, T.material_abs);
    exact(base + ".texture_refs",
          x.base_color_texture == y.base_color_texture &&
          x.metallic_roughness_texture == y.metallic_roughness_texture &&
          x.normal_texture == y.normal_texture,
          x.base_color_texture + "|" + x.metallic_roughness_texture + "|" + x.normal_texture + " vs " +
          y.base_color_texture + "|" + y.metallic_roughness_texture + "|" + y.normal_texture);
  }

  size_t nb = std::min(a.skeleton.size(), b.skeleton.size());
  bool hier_ok = a.skeleton.size() == b.skeleton.size();
  double be = 0;
  for (size_t i = 0; i < nb; ++i) {
    if (a.skeleton[i].name != b.skeleton[i].name || a.skeleton[i].parent != b.skeleton[i].parent) hier_ok = false;
    be = std::max({be, std::abs(a.skeleton[i].translation.x - b.skeleton[i].translation.x),
                   std::abs(a.skeleton[i].translation.y - b.skeleton[i].translation.y),
                   std::abs(a.skeleton[i].translation.z - b.skeleton[i].translation.z)});
  }
  exact("skeleton_hierarchy", hier_ok);
  if (nb > 0) numeric("skeleton_translation", be, T.bone_translation_abs);

  auto va = validate_project(a);
  auto vb = validate_project(b);
  exact("validation_status", va.status() == vb.status(), va.status() + " vs " + vb.status());
  return rep;
}

std::string CompareReport::to_json() const {
  json j;
  j["tolerance_version"] = tolerance_version;
  j["tolerance_status"] = kToleranceStatus;
  j["passed"] = passed();
  j["fields"] = json::array();
  for (auto& f : fields) {
    j["fields"].push_back({{"field", f.field}, {"exact_required", f.exact_required},
                           {"passed", f.passed}, {"max_error", f.max_error},
                           {"tolerance", f.tolerance}, {"detail", f.detail}});
  }
  return j.dump(2);
}

}  // namespace wmf
