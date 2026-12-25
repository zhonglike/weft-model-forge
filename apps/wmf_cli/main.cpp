// wmf-cli: Direct entry (P2-02 three-entry unification).
//
// Every project operation goes through wmf::entry::UnifiedEntryAdapter ->
// ProtocolServer -> C5 Command Layer: capability negotiation, permission
// ceiling, idempotency, single-writer lock, validation gate and
// hash-chained audit all live in the protocol layer. This file only parses
// arguments and renders the NormalizedResult (human lines below, or
// normalized_json() with --json). Read-only exceptions, declared as such:
// view-snapshot/view-render read the latest committed project file state
// and never write; `hash` falls back to a read-only .bak recovery probe
// when the protocol open reports a corrupt/torn main file (T-14 semantics);
// `audit <project> <path>` with an explicit sidecar path verifies that
// file read-only. None of these mutate project state.
#include "wmf/entry_adapter.hpp"
#include "wmf/commands.hpp"
#include "wmf/gltf_io.hpp"
#include "wmf/project_io.hpp"
#include "wmf/protocol.hpp"
#include "wmf/validation.hpp"
#include "wmf/view.hpp"
#include "wmf/geometry.hpp"
#include "wmf/model_ops.hpp"
#include <nlohmann/json.hpp>
#include <chrono>
#include <cstdio>
#include <thread>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

using namespace wmf;
using nlohmann::json;
namespace fs = std::filesystem;
using entry::NormalizedResult;
using entry::UnifiedEntryAdapter;

static int usage() {
  printf("wmf-cli %s\nusage:\n"
         "  new <project.wmfproj> [--idempotency-key <k>] [--json]\n"
         "  add <project.wmfproj> <box|plane|sphere|cylinder|cone> [--idempotency-key <k>] [--json]\n"
         "  validate <project.wmfproj> [--json]\n"
         "  info <project.wmfproj> [--json]\n"
         "  hash <project.wmfproj> [--json]\n"
         "  exec <project.wmfproj> <command> <params-json> [--actor <id>] [--actor-kind <human|ai|system|engine>] [--permission <read_only|edit|admin>] [--explicit-admin] [--dry-run] [--request-id <id>] [--idempotency-key <k>] [--json]\n"
         "  audit <project.wmfproj> [audit-path] [--json]\n"
         "  export <project.wmfproj> <out.glb> [manifest.json] [--test] [--idempotency-key <k>] [--json]\n"
         "  import <in.glb> <project.wmfproj> [--idempotency-key <k>] [--json]\n"
         "  roundtrip <project.wmfproj> <out.glb>\n"
         "  commands [--json]\n"
         "  protocol-schemas\n"
         "  ai-plan <project.wmfproj> <task.json> [--json]\n"
         "  ai-dry-run <project.wmfproj> <task.json> [--json]\n"
         "  ai-exec <project.wmfproj> <task.json> [--idempotency-key <k>] [--json]\n"
         "  task-status <project.wmfproj> <task-id> [--json]\n"
         "  task-cancel <project.wmfproj> <task-id> [--json]\n"
         "  view-snapshot <project.wmfproj>\n"
         "  view-render <project.wmfproj> <out.ppm> [width height] [solid|wireframe|normals|uv]\n"
         "  view-bench\n"
         "  convert <in.glb|in.obj|in.wmfproj> <out.glb|out.obj|out.wmfproj> [--json]\n"
         "  lod <in> <out> --ratio <0..1> [--json]\n"
         "  pack <in.glb|in.obj|in.wmfproj> <library-dir> [--json]\n"
         "  pack-rollback <library-dir> <source-asset-id> <engine-asset-id> [--json]\n",
         kProductVersion);
  return 2;
}

static bool read_text(const std::string& path, std::string& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return true;
}

static json result_of(const NormalizedResult& r) {
  json j = json::parse(r.result_json, nullptr, false);
  return j.is_discarded() ? json::object() : j;
}

static int fail_result(const NormalizedResult& r, bool json_mode) {
  if (json_mode) printf("%s\n", r.normalized_json().c_str());
  else printf("error: %s\n", r.error_message.c_str());
  return 1;
}

static UnifiedEntryAdapter make_adapter(const std::string& actor_id, const std::string& actor_kind,
                                        const std::string& ceiling) {
  entry::EntryConfig cfg;
  cfg.entry = entry::EntryKind::Cli;
  cfg.actor_id = actor_id;
  cfg.actor_kind = actor_kind;
  cfg.permission_ceiling = ceiling;
  return UnifiedEntryAdapter(cfg);
}

static std::string abs_path(const std::string& p) {
  std::error_code ec;
  return fs::weakly_canonical(fs::absolute(fs::path(p), ec), ec).generic_string();
}

// Extract `--idempotency-key <v>` from args (removing both tokens).
static std::string take_idem_key(std::vector<std::string>& args) {
  for (size_t i = 0; i + 1 < args.size(); ++i) {
    if (args[i] == "--idempotency-key") {
      std::string v = args[i + 1];
      args.erase(args.begin() + long(i), args.begin() + long(i) + 2);
      return v;
    }
  }
  return "";
}

static int run_view_bench() {
  // V2 measurement: snapshot build / first render / incremental update /
  // interaction render across mesh scales. CPU software path only.
  printf("{\n  \"backend\": \"cpu_software\",\n  \"scales\": [\n");
  const int grids[] = {8, 32, 100, 224, 500};
  bool first = true;
  for (int g : grids) {
    Project bp;
    bp.name = "bench";
    Mesh grid = make_plane(10.0, 10.0, g, g);
    grid.name = "grid";
    bp.meshes.push_back(grid);
    Mesh other = make_box(1.0, 1.0, 1.0);
    other.name = "other";
    bp.meshes.push_back(other);
    ViewportAdapter adapter;
    RefreshReport rep;
    Error e = adapter.refresh_from_project(bp, rep);
    if (!e.ok()) { printf("error: %s\n", e.message.c_str()); return 1; }
    RenderStats st;
    adapter.render_now(st);
    double first_ms = st.frame_ms;
    double worst = 0, total = 0;
    for (int i = 0; i < 10; ++i) {
      adapter.orbit(3.0, 0.5);
      adapter.render_if_dirty(st);
      worst = std::max(worst, st.frame_ms);
      total += st.frame_ms;
    }
    Project bp2 = bp;
    move_vertex(bp2.meshes[1], 0, {0.01, 0.0, 0.0});
    RefreshReport rep2;
    adapter.refresh_from_project(bp2, rep2);
    RenderStats st2;
    adapter.render_if_dirty(st2);
    printf("%s    {\"grid\": %d, \"faces\": %zu, \"vertices\": %zu, \"snapshot_bytes\": %zu, "
           "\"build_ms\": %.3f, \"first_render_ms\": %.3f, \"interaction_avg_ms\": %.3f, "
           "\"interaction_worst_ms\": %.3f, \"incremental_build_ms\": %.3f, "
           "\"meshes_rebuilt\": %zu, \"meshes_reused\": %zu, \"bytes_rebuilt\": %zu, "
           "\"bytes_total\": %zu, \"tier\": %d, \"resolution_scale\": %.2f}",
           first ? "" : ",\n", g, adapter.snapshot().total_faces,
           adapter.snapshot().total_vertices, adapter.snapshot().byte_size(), rep.build_ms,
           first_ms, total / 10.0, worst, rep2.build_ms, rep2.meshes_rebuilt,
           rep2.meshes_reused, rep2.bytes_rebuilt, rep2.bytes_total, st.tier,
           st.resolution_scale);
    first = false;
  }
  printf("\n  ]\n}\n");
  return 0;
}

// ---- model_ops file-level commands (convert/lod/pack): read-only on the
// source file; pack writes only inside the target library directory. ----
static std::string lower_ext(const std::string& path) {
  std::string e = fs::path(path).extension().string();
  for (auto& c : e) c = char(std::tolower((unsigned char)c));
  return e;
}
static bool load_any(const std::string& path, Project& out, std::string& error) {
  std::string e = lower_ext(path);
  if (e == ".glb") {
    auto r = import_glb_file(path);
    if (!r.ok()) { error = r.report.message; return false; }
    out = *r.project; return true;
  }
  if (e == ".obj") {
    auto r = import_obj_file(path);
    if (!r.ok()) { error = r.error.message; return false; }
    out = *r.project; return true;
  }
  if (e == ".wmfproj") {
    auto r = project_load(path);
    if (!r.ok()) { error = r.error.message; return false; }
    out = *r.value; return true;
  }
  error = "unsupported_input_format: " + e + " (expected .glb/.obj/.wmfproj)";
  return false;
}
static bool save_any(const Project& p, const std::string& path, std::string& error,
                     std::vector<std::string>* notes) {
  std::string e = lower_ext(path);
  if (e == ".glb") {
    std::string manifest = path + ".manifest.json";
    auto r = export_glb_file(p, path, manifest, false);
    if (!r.ok()) { error = r.error.message; return false; }
    if (notes) notes->push_back("manifest: " + manifest +
                                 " validation=" + r.validation.status());
    return true;
  }
  if (e == ".obj") {
    Error er = export_obj_file(p, path, notes);
    if (!er.ok()) { error = er.message; return false; }
    return true;
  }
  if (e == ".wmfproj") {
    Error er = project_save(p, path);
    if (!er.ok()) { error = er.message; return false; }
    return true;
  }
  error = "unsupported_output_format: " + e + " (expected .glb/.obj/.wmfproj)";
  return false;
}
static size_t total_faces(const Project& p) {
  size_t n = 0;
  for (auto& m : p.meshes) n += m.face_count();
  return n;
}

int main(int argc, char** argv) {
  if (argc < 2) return usage();
  std::string cmd = argv[1];
  std::vector<std::string> args;
  bool json_mode = false;
  for (int i = 2; i < argc; ++i) {
    if (std::string(argv[i]) == "--json") json_mode = true;
    else args.emplace_back(argv[i]);
  }
#ifdef _WIN32
  // Machine-readable output is a byte-stable contract (normalized JSON,
  // protocol-schemas byte-identity with the Skill file): disable the
  // CRT text-mode LF->CRLF translation for JSON output paths.
  if (json_mode || cmd == "protocol-schemas") _setmode(_fileno(stdout), _O_BINARY);
#endif
  auto arg = [&](size_t i) -> std::string { return i < args.size() ? args[i] : ""; };

  if (cmd == "protocol-schemas") {
    printf("%s", protocol::method_schemas_json().c_str());
    return 0;
  }
  if (cmd == "commands") {
    auto adapter = make_adapter("local_user", "human", "read_only");
    NormalizedResult r = adapter.call("lab.capabilities");
    if (!r.ok) return fail_result(r, json_mode);
    json registry = result_of(r).value("commands", json::object());
    if (json_mode) {
      printf("%s\n", registry.dump(2).c_str());
      return 0;
    }
    for (const auto& c : registry.value("commands", json::array()))
      printf("%s [%s] — %s\n", c.value("id", "").c_str(), c.value("minimum_permission", "?").c_str(),
             c.value("description", "").c_str());
    return 0;
  }
  if (cmd == "view-bench") return run_view_bench();
  if (cmd == "convert" || cmd == "lod" || cmd == "pack" || cmd == "pack-rollback" ||
      (cmd == "validate" && !args.empty() && lower_ext(args[0]) != ".wmfproj")) {
    if (cmd == "pack-rollback") {
      if (args.size() < 3) return usage();
      PackResult r = pack_rollback(args[0], args[1], args[2]);
      printf("%s\n", r.to_json().c_str());
      return r.ok() ? 0 : 1;
    }
    if (cmd == "validate") {
      if (args.empty()) return usage();
      Project vp; std::string ve;
      if (!load_any(args[0], vp, ve)) { printf("error: %s\n", ve.c_str()); return 1; }
      ValidationReport vr = validate_project(vp);
      printf("%s\n", vr.to_json().c_str());
      return vr.qualified() ? 0 : 1;
    }
    if (args.size() < 2) return usage();
    Project proj;
    std::string error;
    if (!load_any(args[0], proj, error)) { printf("error: %s\n", error.c_str()); return 1; }
    if (cmd == "pack") {
      PackResult r = pack_project(proj, args[1]);
      printf("%s\n", r.to_json().c_str());
      return r.ok() ? 0 : 1;
    }
    std::vector<std::string> notes;
    if (cmd == "lod") {
      double ratio = 0.5;
      for (size_t i = 2; i + 1 < args.size(); ++i)
        if (args[i] == "--ratio") ratio = std::stod(args[i + 1]);
      LodReport rep;
      auto lr = generate_lod(proj, ratio, &rep);
      if (!lr.ok()) { printf("error: %s\n", lr.error.message.c_str()); return 1; }
      if (!save_any(*lr.value, args[1], error, &notes)) {
        printf("error: %s\n", error.c_str()); return 1;
      }
      printf("%s\n", rep.to_json().c_str());
      for (auto& n : notes) printf("note: %s\n", n.c_str());
      return 0;
    }
    // convert
    ValidationReport vr = validate_project(proj);
    if (!save_any(proj, args[1], error, &notes)) {
      printf("error: %s\n", error.c_str()); return 1;
    }
    if (json_mode) {
      json j = {{"converted", args[0]}, {"to", args[1]},
                {"meshes", proj.meshes.size()}, {"faces", total_faces(proj)},
                {"validation_status", vr.status()}, {"notes", notes}};
      printf("%s\n", j.dump(2).c_str());
    } else {
      printf("converted %s -> %s meshes=%zu faces=%zu validation=%s\n", args[0].c_str(),
             args[1].c_str(), proj.meshes.size(), total_faces(proj), vr.status().c_str());
      for (auto& n : notes) printf("note: %s\n", n.c_str());
    }
    return 0;
  }
  if (args.empty()) return usage();
  std::string path = args[0];

  if (cmd == "new") {
    std::string idem = take_idem_key(args);
    auto adapter = make_adapter("local_user", "human", "admin");
    NormalizedResult r = adapter.create_project(path, "untitled", idem);
    if (!r.ok) return fail_result(r, json_mode);
    if (json_mode) printf("%s\n", r.normalized_json().c_str());
    else printf("created %s hash=%s\n", path.c_str(), result_of(r).value("content_hash", "").c_str());
    return 0;
  }
  if (cmd == "hash") {
    auto adapter = make_adapter("local_user", "human", "read_only");
    NormalizedResult open = adapter.open_project(path, false);
    if (open.ok) {
      NormalizedResult info = adapter.call("project.info");
      if (info.ok) {
        json j = result_of(info);
        if (json_mode) printf("%s\n", info.normalized_json().c_str());
        else
          printf("hash=%s recovered=false meshes=%llu\n", j.value("content_hash", "").c_str(),
                 (unsigned long long)j.value("mesh_count", uint64_t{0}));
        return 0;
      }
    }
    // Read-only recovery probe: main file corrupt/torn -> .bak checkpoint.
    bool recovered = false;
    auto lr = project_load_recover(path, recovered);
    if (!lr.ok()) { printf("error: %s\n", lr.error.message.c_str()); return 1; }
    printf("hash=%s recovered=%s meshes=%zu\n", project_content_hash(*lr.value).c_str(),
           recovered ? "true" : "false", lr.value->meshes.size());
    return 0;
  }
  if (cmd == "checkpoint-loop") {
    // T-14 crash-recovery test driver, now through the entry adapter:
    // project.create + command.execute loop; each command persists
    // atomically in the protocol layer before its CHECKPOINT line prints.
    int count = args.size() >= 2 ? std::stoi(args[1]) : 50;
    auto adapter = make_adapter("crash_probe", "system", "edit");
    std::string pid = std::to_string(protocol::current_pid());
    NormalizedResult created = adapter.create_project(path, "crash_probe", "checkpoint-create-" + pid);
    if (!created.ok) { printf("error: %s\n", created.error_message.c_str()); return 1; }
    for (int i = 0; i < count; ++i) {
      NormalizedResult r = adapter.execute_command(
          "create_primitive", "{\"kind\":\"box\",\"name\":\"probe_" + std::to_string(i) + "\"}",
          "probe-" + pid + "-" + std::to_string(i), "", false, false, "probe-" + std::to_string(i));
      if (!r.ok) { printf("error: %s\n", r.error_message.c_str()); return 1; }
      printf("CHECKPOINT %d %s\n", i, r.project_hash_after.c_str());
      fflush(stdout);
      std::this_thread::sleep_for(std::chrono::milliseconds(60));
    }
    printf("DONE %d\n", count);
    return 0;
  }
  if (cmd == "import") {
    if (args.size() < 2) return usage();
    std::string idem = take_idem_key(args);
    std::string glb = args[0], target = args[1];
    auto adapter = make_adapter("local_user", "human", "admin");
    NormalizedResult created = adapter.create_project(target, fs::path(target).stem().generic_string(),
                                                      idem.empty() ? "" : idem + ":create");
    if (!created.ok) return fail_result(created, json_mode);
    NormalizedResult r = adapter.call("asset.import", json{{"glb_path", abs_path(glb)}}.dump(),
                                      idem.empty() ? "" : idem + ":import");
    if (!r.ok) return fail_result(r, json_mode);
    NormalizedResult info = adapter.call("project.info");
    uint64_t meshes = result_of(info).value("mesh_count", uint64_t{0});
    if (json_mode) printf("%s\n", r.normalized_json().c_str());
    else printf("imported %s -> %s meshes=%llu\n", glb.c_str(), target.c_str(), (unsigned long long)meshes);
    return 0;
  }
  if (cmd == "audit") {
    if (args.size() >= 2) {
      // Explicit sidecar path: read-only verification of that file.
      std::string text;
      if (!read_text(args[1], text)) {
        printf("audit records=0 chain_head=none (no sidecar at %s)\n", args[1].c_str());
        return 0;
      }
      CommandLayer layer;
      Error e = layer.load_audit_json(text);
      if (!e.ok()) { printf("audit integrity failure: %s\n", e.message.c_str()); return 1; }
      printf("audit records=%zu chain_head=%s verified=true\n", layer.audit_log().size(),
             layer.audit_chain_head().c_str());
      if (!layer.audit_log().empty()) {
        const auto& last = layer.audit_log().back();
        printf("last seq=%llu command=%s outcome=%s actor=%s target=%s\n", (unsigned long long)last.seq,
               last.command.c_str(), to_string(last.outcome), last.actor_id.c_str(), last.target.c_str());
      }
      return 0;
    }
    auto adapter = make_adapter("local_user", "human", "read_only");
    NormalizedResult open = adapter.open_project(path, false);
    if (!open.ok) {
      if (open.error_code == "project_not_found") {
        printf("audit records=0 chain_head=none (no sidecar at %s)\n", (path + ".audit.json").c_str());
        return 0;
      }
      return fail_result(open, json_mode);
    }
    NormalizedResult r = adapter.call("audit.query", json{{"scope", "project"}, {"limit", 1000}}.dump());
    if (!r.ok) return fail_result(r, json_mode);
    json j = result_of(r);
    uint64_t total = j.value("record_count", uint64_t{0});
    json last_rec;
    if (total > 0) {
      NormalizedResult last_q =
          adapter.call("audit.query", json{{"scope", "project"}, {"from_seq", total}, {"limit", 1}}.dump());
      if (last_q.ok && !result_of(last_q).value("records", json::array()).empty())
        last_rec = result_of(last_q)["records"][0];
    }
    if (json_mode) {
      printf("%s\n", r.normalized_json().c_str());
      return 0;
    }
    printf("audit records=%llu chain_head=%s verified=%s\n", (unsigned long long)total,
           j.value("chain_head", "").c_str(), j.value("chain_verified", false) ? "true" : "false");
    if (!last_rec.is_null() && last_rec.is_object())
      printf("last seq=%llu command=%s outcome=%s actor=%s target=%s\n",
             (unsigned long long)last_rec.value("seq", uint64_t{0}), last_rec.value("command", "").c_str(),
             last_rec.value("outcome", "").c_str(),
             last_rec.contains("actor") ? last_rec["actor"].value("id", "").c_str() : "",
             last_rec.value("target", "").c_str());
    return j.value("chain_verified", false) ? 0 : 1;
  }
  if (cmd == "view-snapshot" || cmd == "view-render") {
    // Read-only presentation path: latest committed file state, no writes.
    auto loaded = project_load(path);
    if (!loaded.ok()) { printf("error: %s\n", loaded.error.message.c_str()); return 1; }
    Project p = *loaded.value;
    if (cmd == "view-snapshot") {
      auto snap = build_view_snapshot(p);
      if (!snap.ok()) { printf("error: %s\n", snap.error.message.c_str()); return 1; }
      printf("%s", snap.value->to_json().c_str());
      return 0;
    }
    if (args.size() < 2) return usage();
    ViewportConfig cfg;
    if (args.size() >= 4) { cfg.width = std::stoi(args[2]); cfg.height = std::stoi(args[3]); }
    if (args.size() >= 5) {
      std::string m = args[4];
      if (m == "solid") cfg.mode = ViewDisplayMode::Solid;
      else if (m == "wireframe") cfg.mode = ViewDisplayMode::Wireframe;
      else if (m == "normals") cfg.mode = ViewDisplayMode::Normals;
      else if (m == "uv") cfg.mode = ViewDisplayMode::UvChecker;
      else { printf("error: unknown mode %s\n", args[4].c_str()); return 2; }
    }
    ViewportAdapter adapter(cfg);
    RefreshReport rep;
    Error e = adapter.refresh_from_project(p, rep);
    if (!e.ok()) { printf("error: %s\n", e.message.c_str()); return 1; }
    RenderStats st;
    adapter.render_now(st);
    if (!adapter.framebuffer().write_ppm(args[1])) { printf("error: cannot write %s\n", args[1].c_str()); return 1; }
    printf("rendered %s backend=%s tier=%d frame_ms=%.3f triangles=%zu pixels=%zu snapshot_bytes=%zu\n",
           args[1].c_str(), st.backend.c_str(), st.tier, st.frame_ms, st.triangles_drawn,
           st.pixels_covered, st.snapshot_bytes);
    for (auto& n : st.degradation_notes) printf("degradation: %s\n", n.c_str());
    return 0;
  }
  if (cmd == "info") {
    auto adapter = make_adapter("local_user", "human", "read_only");
    NormalizedResult open = adapter.open_project(path, false);
    if (!open.ok) return fail_result(open, json_mode);
    NormalizedResult r = adapter.call("project.info");
    if (!r.ok) return fail_result(r, json_mode);
    json j = result_of(r);
    if (json_mode) printf("%s\n", r.normalized_json().c_str());
    else
      printf("project=%s meshes=%llu materials=%llu bones=%llu triangles=%llu hash=%s\n",
             j.value("name", "").c_str(), (unsigned long long)j.value("mesh_count", uint64_t{0}),
             (unsigned long long)j.value("material_count", uint64_t{0}),
             (unsigned long long)j.value("skeleton_count", uint64_t{0}),
             (unsigned long long)j.value("triangle_count", uint64_t{0}), j.value("content_hash", "").c_str());
    return 0;
  }
  if (cmd == "validate") {
    auto adapter = make_adapter("local_user", "human", "read_only");
    NormalizedResult open = adapter.open_project(path, false);
    if (!open.ok) return fail_result(open, json_mode);
    NormalizedResult r = adapter.call("asset.validate");
    if (!r.ok) return fail_result(r, json_mode);
    json j = result_of(r);
    if (json_mode) printf("%s\n", r.normalized_json().c_str());
    else printf("%s\n", j.dump(2).c_str());
    return j.value("qualified", false) ? 0 : 3;
  }
  if (cmd == "add") {
    if (args.size() < 2) return usage();
    std::string idem = take_idem_key(args);
    auto adapter = make_adapter("local_user", "human", "admin");
    NormalizedResult open = adapter.open_project(path, true);
    if (!open.ok) return fail_result(open, json_mode);
    NormalizedResult r = adapter.execute_command("create_primitive", json{{"kind", args[1]}}.dump(), idem);
    if (!r.ok) return fail_result(r, json_mode);
    NormalizedResult info = adapter.call("project.info");
    if (json_mode) printf("%s\n", r.normalized_json().c_str());
    else
      printf("added %s; meshes=%llu\n", args[1].c_str(),
             (unsigned long long)result_of(info).value("mesh_count", uint64_t{0}));
    return 0;
  }
  if (cmd == "export") {
    if (args.size() < 2) return usage();
    std::string idem = take_idem_key(args);
    bool test_export = false;
    std::string manifest;
    for (size_t i = 2; i < args.size(); ++i) {
      if (args[i] == "--test") test_export = true;
      else if (manifest.empty()) manifest = args[i];
    }
    auto adapter = make_adapter("local_user", "human", "admin");
    NormalizedResult open = adapter.open_project(path, true);
    if (!open.ok) return fail_result(open, json_mode);
    json params = {{"glb_path", abs_path(args[1])}, {"test_export", test_export}};
    if (!manifest.empty()) params["manifest_path"] = abs_path(manifest);
    NormalizedResult r = adapter.call("asset.export", params.dump(), idem);
    if (!r.ok) return fail_result(r, json_mode);
    json asset = result_of(r).value("asset", json::object());
    if (json_mode) printf("%s\n", r.normalized_json().c_str());
    else
      printf("exported %s hash=%s validation=%s qualified=%s\n", args[1].c_str(),
             asset.value("content_hash", "").c_str(), asset.value("validation_status", "").c_str(),
             asset.value("qualified", false) && !test_export ? "true" : "false");
    return 0;
  }
  if (cmd == "roundtrip") {
    if (args.size() < 2) return usage();
    auto adapter = make_adapter("local_user", "human", "admin");
    NormalizedResult open = adapter.open_project(path, true);
    if (!open.ok) return fail_result(open, json_mode);
    NormalizedResult r = adapter.call("asset.export", json{{"glb_path", abs_path(args[1])}}.dump());
    if (!r.ok) return fail_result(r, json_mode);
    adapter.shutdown();
    // Read-only reimport comparison (verification tool; source untouched).
    auto loaded = project_load(path);
    if (!loaded.ok()) { printf("error: %s\n", loaded.error.message.c_str()); return 1; }
    std::string glb_text;
    std::ifstream gf(args[1], std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(gf)), std::istreambuf_iterator<char>());
    auto im = import_glb(bytes, loaded.value->name);
    if (!im.ok()) { printf("reimport error: %s\n", im.report.message.c_str()); return 1; }
    auto cmp = compare_projects(*loaded.value, *im.project);
    printf("%s\n", cmp.to_json().c_str());
    return cmp.passed() ? 0 : 4;
  }
  if (cmd == "ai-plan" || cmd == "ai-dry-run" || cmd == "ai-exec") {
    if (args.size() < 2) return usage();
    std::string idem = take_idem_key(args);
    std::string task_text;
    if (!read_text(args[1], task_text)) { printf("error: cannot read task file %s\n", args[1].c_str()); return 1; }
    json task_doc = json::parse(task_text, nullptr, false);
    std::string actor_id = task_doc.value("actor_id", "ai");
    std::string ceiling = task_doc.value("permission", "edit");
    auto adapter = make_adapter(actor_id, "ai", ceiling);
    NormalizedResult open = adapter.open_project(path, cmd != "ai-plan");
    if (!open.ok) return fail_result(open, json_mode);
    std::string method = cmd == "ai-plan" ? "task.plan" : cmd == "ai-dry-run" ? "task.dry_run" : "task.execute";
    NormalizedResult r = adapter.call_ai_task(method, task_text, idem);
    if (!r.ok) {
      if (json_mode) printf("%s\n", r.normalized_json().c_str());
      else if (cmd == "ai-exec") printf("%s\n", result_of(r).dump(2).c_str());
      else printf("error: task rejected: %s\n", r.error_message.c_str());
      return 1;
    }
    json j = result_of(r);
    if (json_mode) {
      printf("%s\n", r.normalized_json().c_str());
      return 0;
    }
    if (cmd == "ai-plan") {
      json plan = j.value("plan", json::object());
      printf("%s\n", plan.dump(2).c_str());
      return plan.value("valid", false) ? 0 : 1;
    }
    if (cmd == "ai-dry-run") {
      json rep = {{"task_id", j.value("task_id", "")},
                  {"outcome", j.value("dry_run_outcome", "")},
                  {"simulated_final_hash", j.value("simulated_final_hash", "")},
                  {"project_hash_before", j.value("project_hash_before", "")},
                  {"project_hash_after", j.value("project_hash_after", "")},
                  {"plan", j.value("plan", json::object())}};
      printf("%s\n", rep.dump(2).c_str());
      return j.value("plan", json::object()).value("valid", false) ? 0 : 1;
    }
    printf("%s\n", j.dump(2).c_str());
    return 0;
  }
  if (cmd == "task-status" || cmd == "task-cancel") {
    if (args.size() < 2) return usage();
    auto adapter = make_adapter("local_user", "human", cmd == "task-cancel" ? "edit" : "read_only");
    NormalizedResult open = adapter.open_project(path, cmd == "task-cancel");
    if (!open.ok) return fail_result(open, json_mode);
    NormalizedResult r = adapter.call(cmd == "task-status" ? "task.status" : "task.cancel",
                                      json{{"task_id", args[1]}}.dump());
    if (!r.ok) return fail_result(r, json_mode);
    if (json_mode) printf("%s\n", r.normalized_json().c_str());
    else printf("%s\n", result_of(r).dump(2).c_str());
    return 0;
  }
  if (cmd == "exec") {
    if (args.size() < 3) return usage();
    std::string actor_id = "local_user", actor_kind = "human", permission = "admin", request_id, idem;
    bool dry_run = false, explicit_admin = false;
    for (size_t i = 3; i < args.size(); ++i) {
      std::string a = args[i];
      auto need = [&](const char* flag) -> std::string {
        if (i + 1 >= args.size()) { printf("error: %s needs a value\n", flag); return ""; }
        return args[++i];
      };
      if (a == "--dry-run") dry_run = true;
      else if (a == "--explicit-admin") explicit_admin = true;
      else if (a == "--actor") { actor_id = need("--actor"); if (actor_id.empty()) return 2; }
      else if (a == "--request-id") { request_id = need("--request-id"); if (request_id.empty()) return 2; }
      else if (a == "--idempotency-key") { idem = need("--idempotency-key"); if (idem.empty()) return 2; }
      else if (a == "--actor-kind") {
        actor_kind = need("--actor-kind");
        if (actor_kind != "human" && actor_kind != "ai" && actor_kind != "system" && actor_kind != "engine") {
          printf("error: unknown actor kind %s\n", actor_kind.c_str());
          return 2;
        }
      } else if (a == "--permission") {
        permission = need("--permission");
        if (permission != "read_only" && permission != "edit" && permission != "admin") {
          printf("error: unknown permission %s\n", permission.c_str());
          return 2;
        }
      } else { printf("error: unknown flag %s\n", a.c_str()); return 2; }
    }
    auto adapter = make_adapter(actor_id, actor_kind, permission);
    NormalizedResult open = adapter.open_project(path, true);
    if (!open.ok) return fail_result(open, json_mode);
    NormalizedResult r = adapter.execute_command(args[1], args[2], idem, permission, explicit_admin, dry_run,
                                                 request_id);
    if (!r.ok) return fail_result(r, json_mode);
    json j = result_of(r);
    if (json_mode) printf("%s\n", r.normalized_json().c_str());
    else
      printf("outcome=%s audit_seq=%llu hash=%s\n", j.value("outcome", "").c_str(),
             (unsigned long long)j.value("audit_seq", uint64_t{0}), r.project_hash_after.c_str());
    return 0;
  }
  return usage();
}
