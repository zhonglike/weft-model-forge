#include "wmf/project_io.hpp"
#include "wmf/hash.hpp"
#include "wmf/zip.hpp"
#include <nlohmann/json.hpp>
#include <cstdio>
#include <filesystem>

namespace wmf {
namespace {
using nlohmann::json;
namespace fs = std::filesystem;

json v2(const Vec2& v) { return {v.x, v.y}; }
json v3(const Vec3& v) { return {v.x, v.y, v.z}; }
json v4(const Vec4& v) { return {v.x, v.y, v.z, v.w}; }
Vec2 to2(const json& j) { return {j.at(0).get<double>(), j.at(1).get<double>()}; }
Vec3 to3(const json& j) { return {j.at(0).get<double>(), j.at(1).get<double>(), j.at(2).get<double>()}; }
Vec4 to4(const json& j) { return {j.at(0).get<double>(), j.at(1).get<double>(), j.at(2).get<double>(), j.at(3).get<double>()}; }

}  // namespace

std::string project_to_json(const Project& p) {
  json j;
  j["schema_version"] = p.schema_version;
  j["name"] = p.name;
  j["license"] = {{"spdx", p.license_spdx}, {"commercial_use", p.license_commercial_use}};
  j["knowledge_refs"] = json::array();
  for (auto& k : p.knowledge_refs) j["knowledge_refs"].push_back({{"id", k.id}, {"version", k.version}});
  j["unreviewed_assets"] = p.unreviewed_assets;
  j["collision_proxies"] = json::array();
  for (auto& c : p.collision_proxies)
    j["collision_proxies"].push_back({{"mesh_index", c.mesh_index}, {"kind", c.kind},
                                      {"center", v3(c.center)}, {"extents", v3(c.extents)}});
  j["materials"] = json::array();
  for (auto& m : p.materials) {
    j["materials"].push_back({
        {"name", m.name}, {"base_color_factor", v4(m.base_color_factor)},
        {"metallic", m.metallic}, {"roughness", m.roughness},
        {"base_color_texture", m.base_color_texture},
        {"metallic_roughness_texture", m.metallic_roughness_texture},
        {"normal_texture", m.normal_texture},
        {"color_space_marked", m.color_space_marked}, {"license_spdx", m.license_spdx}});
  }
  j["skeleton"] = json::array();
  for (auto& b : p.skeleton) j["skeleton"].push_back({{"name", b.name}, {"parent", b.parent}, {"translation", v3(b.translation)}});
  j["meshes"] = json::array();
  for (auto& m : p.meshes) {
    json mj;
    mj["name"] = m.name;
    mj["material_index"] = m.material_index;
    mj["closed_use"] = m.closed_use;
    mj["positions"] = json::array(); for (auto& v : m.positions) mj["positions"].push_back(v3(v));
    mj["normals"] = json::array(); for (auto& v : m.normals) mj["normals"].push_back(v3(v));
    mj["tangents"] = json::array(); for (auto& v : m.tangents) mj["tangents"].push_back(v4(v));
    mj["uvs"] = json::array(); for (auto& v : m.uvs) mj["uvs"].push_back(v2(v));
    mj["joints"] = json::array();
    for (auto& jt : m.joints) mj["joints"].push_back({jt[0], jt[1], jt[2], jt[3]});
    mj["weights"] = json::array(); for (auto& v : m.weights) mj["weights"].push_back(v4(v));
    mj["indices"] = m.indices;
    j["meshes"].push_back(std::move(mj));
  }
  return j.dump();
}

std::vector<std::string> validate_project_schema(const std::string& json_text) {
  std::vector<std::string> errs;
  json j = json::parse(json_text, nullptr, false);
  if (j.is_discarded()) { errs.push_back("invalid JSON"); return errs; }
  auto req = [&](const char* key, json::value_t t) {
    if (!j.contains(key)) errs.push_back(std::string("missing field: ") + key);
    else if (j[key].type() != t) errs.push_back(std::string("field type mismatch: ") + key);
  };
  req("schema_version", json::value_t::string);
  req("name", json::value_t::string);
  req("meshes", json::value_t::array);
  req("materials", json::value_t::array);
  if (j.contains("schema_version") && j["schema_version"].is_string() &&
      j["schema_version"].get<std::string>() != kProjectSchemaVersion)
    errs.push_back("unsupported schema_version: " + j["schema_version"].get<std::string>());
  if (j.contains("meshes") && j["meshes"].is_array()) {
    for (size_t i = 0; i < j["meshes"].size(); ++i) {
      auto& m = j["meshes"][i];
      for (const char* k : {"name", "positions", "indices"})
        if (!m.contains(k)) errs.push_back("meshes[" + std::to_string(i) + "] missing " + k);
      if (m.contains("indices") && m["indices"].is_array() && m["indices"].size() % 3 != 0)
        errs.push_back("meshes[" + std::to_string(i) + "] indices not multiple of 3");
    }
  }
  return errs;
}

Result<Project> project_from_json(const std::string& text) {
  Result<Project> r;
  auto errs = validate_project_schema(text);
  if (!errs.empty()) { r.error = {ErrorCode::SchemaViolation, errs.front()}; return r; }
  json j = json::parse(text);
  Project p;
  try {
    p.schema_version = j["schema_version"].get<std::string>();
    p.name = j["name"].get<std::string>();
    if (j.contains("license")) {
      p.license_spdx = j["license"].value("spdx", p.license_spdx);
      p.license_commercial_use = j["license"].value("commercial_use", p.license_commercial_use);
    }
    if (j.contains("knowledge_refs"))
      for (auto& k : j["knowledge_refs"]) p.knowledge_refs.push_back({k.value("id", ""), k.value("version", "")});
    if (j.contains("unreviewed_assets"))
      for (auto& u : j["unreviewed_assets"]) p.unreviewed_assets.push_back(u.get<std::string>());
    if (j.contains("collision_proxies"))
      for (auto& c : j["collision_proxies"]) {
        CollisionProxy cp;
        cp.mesh_index = c.value("mesh_index", -1);
        cp.kind = c.value("kind", std::string("box"));
        if (c.contains("center")) cp.center = to3(c["center"]);
        if (c.contains("extents")) cp.extents = to3(c["extents"]);
        p.collision_proxies.push_back(cp);
      }
    for (auto& m : j["materials"]) {
      Material mat;
      mat.name = m.value("name", "");
      if (m.contains("base_color_factor")) mat.base_color_factor = to4(m["base_color_factor"]);
      mat.metallic = m.value("metallic", 0.0);
      mat.roughness = m.value("roughness", 1.0);
      mat.base_color_texture = m.value("base_color_texture", "");
      mat.metallic_roughness_texture = m.value("metallic_roughness_texture", "");
      mat.normal_texture = m.value("normal_texture", "");
      mat.color_space_marked = m.value("color_space_marked", false);
      mat.license_spdx = m.value("license_spdx", "");
      p.materials.push_back(mat);
    }
    if (j.contains("skeleton"))
      for (auto& b : j["skeleton"]) {
        Bone bone; bone.name = b.value("name", ""); bone.parent = b.value("parent", -1);
        if (b.contains("translation")) bone.translation = to3(b["translation"]);
        p.skeleton.push_back(bone);
      }
    for (auto& m : j["meshes"]) {
      Mesh mesh;
      mesh.name = m.value("name", "");
      mesh.material_index = m.value("material_index", -1);
      mesh.closed_use = m.value("closed_use", false);
      for (auto& v : m["positions"]) mesh.positions.push_back(to3(v));
      if (m.contains("normals")) for (auto& v : m["normals"]) mesh.normals.push_back(to3(v));
      if (m.contains("tangents")) for (auto& v : m["tangents"]) mesh.tangents.push_back(to4(v));
      if (m.contains("uvs")) for (auto& v : m["uvs"]) mesh.uvs.push_back(to2(v));
      if (m.contains("joints"))
        for (auto& jt : m["joints"]) mesh.joints.push_back({uint16_t(jt.at(0).get<int>()), uint16_t(jt.at(1).get<int>()), uint16_t(jt.at(2).get<int>()), uint16_t(jt.at(3).get<int>())});
      if (m.contains("weights")) for (auto& v : m["weights"]) mesh.weights.push_back(to4(v));
      for (auto& ix : m["indices"]) mesh.indices.push_back(ix.get<uint32_t>());
      p.meshes.push_back(std::move(mesh));
    }
  } catch (const std::exception& e) {
    r.error = {ErrorCode::SchemaViolation, std::string("project parse: ") + e.what()};
    return r;
  }
  r.value = std::move(p);
  return r;
}

std::string project_content_hash(const Project& p) { return sha256_hex(project_to_json(p)); }

Error project_save(const Project& p, const std::string& path) {
  std::string body = project_to_json(p);
  json manifest;
  manifest["format"] = "wmfproj";
  manifest["schema_version"] = p.schema_version;
  manifest["project_name"] = p.name;
  manifest["content_sha256"] = sha256_hex(body);
  manifest["producer"] = {{"name", "WEFT MODEL FORGE"}, {"version", kProductVersion}};
  manifest["versions"] = {{"knowledge_version", kKnowledgeVersion},
                          {"skill_version", kSkillVersion},
                          {"validation_rules_version", kValidationRulesVersion}};
  std::map<std::string, std::vector<uint8_t>> entries;
  entries["project.json"] = std::vector<uint8_t>(body.begin(), body.end());
  std::string ms = manifest.dump();
  entries["manifest.json"] = std::vector<uint8_t>(ms.begin(), ms.end());

  fs::path target(path);
  fs::path tmp = target;
  tmp += ".tmp";
  fs::path bak = target;
  bak += ".bak";
  Error e = zip_write(tmp.string(), entries);
  if (!e.ok()) return e;
  std::error_code ec;
  if (fs::exists(target)) {
    fs::remove(bak, ec);
    fs::rename(target, bak, ec);
    if (ec) { fs::remove(tmp, ec); return {ErrorCode::IoError, "backup rotation failed: " + ec.message()}; }
  }
  fs::rename(tmp, target, ec);
  if (ec) return {ErrorCode::IoError, "atomic rename failed: " + ec.message()};
  return {};
}

Result<Project> project_load(const std::string& path) {
  Result<Project> r;
  auto z = zip_read(path);
  if (!z.ok()) { r.error = z.error; return r; }
  auto it = z.value->find("project.json");
  if (it == z.value->end()) { r.error = {ErrorCode::CorruptData, "project.json missing in " + path}; return r; }
  std::string body(it->second.begin(), it->second.end());
  auto mit = z.value->find("manifest.json");
  if (mit != z.value->end()) {
    json m = json::parse(std::string(mit->second.begin(), mit->second.end()), nullptr, false);
    if (!m.is_discarded() && m.contains("content_sha256") &&
        m["content_sha256"].get<std::string>() != sha256_hex(body)) {
      r.error = {ErrorCode::CorruptData, "content hash mismatch in " + path};
      return r;
    }
  }
  return project_from_json(body);
}

Result<Project> project_load_recover(const std::string& path, bool& recovered) {
  recovered = false;
  auto r = project_load(path);
  if (r.ok()) return r;
  auto bak = project_load(path + ".bak");
  if (bak.ok()) { recovered = true; return bak; }
  return r;
}

}  // namespace wmf
