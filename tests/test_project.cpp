#include <catch2/catch_amalgamated.hpp>
#include "wmf/geometry.hpp"
#include "wmf/hash.hpp"
#include "wmf/project_io.hpp"
#include <filesystem>
#include <fstream>

using namespace wmf;
namespace fs = std::filesystem;

static std::string tmp_path(const std::string& name) {
  auto dir = fs::temp_directory_path() / "wmf_tests";
  fs::create_directories(dir);
  return (dir / name).string();
}

TEST_CASE("hash known vectors", "[c1]") {
  REQUIRE(sha256_hex(std::string("abc")) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  REQUIRE(sha256_hex(std::string("")) ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

TEST_CASE("T-01 project roundtrip hash consistent", "[c1][t01]") {
  Project p;
  p.name = "roundtrip";
  p.meshes.push_back(make_box(1, 2, 3));
  p.meshes.push_back(make_sphere(0.5, 8, 12));
  Material mat; mat.name = "mat"; mat.metallic = 0.25; mat.roughness = 0.75;
  p.materials.push_back(mat);
  p.meshes[0].material_index = 0;
  p.skeleton.push_back({"root", -1, {0, 0, 0}});
  p.knowledge_refs.push_back({"KB-TOPO-01", "1"});
  std::string before = project_content_hash(p);
  std::string path = tmp_path("roundtrip.wmfproj");
  REQUIRE(project_save(p, path).ok());
  auto loaded = project_load(path);
  REQUIRE(loaded.ok());
  REQUIRE(project_content_hash(*loaded.value) == before);
  REQUIRE(loaded.value->meshes.size() == 2);
  REQUIRE(loaded.value->meshes[0].positions.size() == 24);
}

TEST_CASE("T-01 corrupted file errors explicitly, recovery from backup", "[c1][t01]") {
  Project p;
  p.meshes.push_back(make_box(1, 1, 1));
  std::string path = tmp_path("corrupt.wmfproj");
  REQUIRE(project_save(p, path).ok());
  p.name = "v2";
  REQUIRE(project_save(p, path).ok());  // .bak now holds v1
  // Corrupt main file
  {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f << "not a zip at all";
  }
  auto bad = project_load(path);
  REQUIRE(!bad.ok());
  REQUIRE(bad.error.code == ErrorCode::CorruptData);
  bool recovered = false;
  auto rec = project_load_recover(path, recovered);
  REQUIRE(rec.ok());
  REQUIRE(recovered);
  REQUIRE(rec.value->name == "untitled");  // v1 backup, explicit recovery
}

TEST_CASE("schema validation rejects malformed projects", "[c1]") {
  auto errs = validate_project_schema("{\"name\": 42}");
  REQUIRE(errs.size() >= 3);
  auto r = project_from_json("{\"schema_version\":\"wmf.project.v1\",\"name\":\"x\",\"meshes\":[{\"name\":\"m\",\"positions\":[],\"indices\":[0,1]}],\"materials\":[]}");
  REQUIRE(!r.ok());
  REQUIRE(r.error.code == ErrorCode::SchemaViolation);
}

TEST_CASE("atomic save leaves no tmp file", "[c1]") {
  Project p;
  std::string path = tmp_path("atomic.wmfproj");
  REQUIRE(project_save(p, path).ok());
  REQUIRE(!fs::exists(path + ".tmp"));
  REQUIRE(fs::exists(path));
}
