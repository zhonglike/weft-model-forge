// P2-01 protocol foundation tests.
//
// EVIDENCE LABEL: PREPARATORY / mock_engine (WF-LAB-001 P2-03B freeze).
// The client below is a protocol test double
// speaking weft.lab.protocol v1 in-process; it is NOT a real WEFTFORGE
// engine integration (real_engine_integration requires P2-03 + engine-side
// Workshop/IPC, coordinated deferment). Assertions target the P2-01
// acceptance semantics: negotiation consistency, failure executes nothing,
// unnegotiated capabilities are uncallable, idempotency, timeout-retry
// safety, disconnect status queryability, unauthorized requests never
// enter the Command Layer, restart recovery, dual-transport equality.
#include "wmf/protocol.hpp"
#include "wmf/project_io.hpp"
#include <catch2/catch_amalgamated.hpp>
#include <nlohmann/json.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace wmf;
using namespace wmf::protocol;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

std::string temp_dir(const std::string& tag) {
  static int counter = 0;
  fs::path dir = fs::temp_directory_path() / ("wmf-p201-" + tag + "-" + std::to_string(++counter));
  fs::remove_all(dir);
  fs::create_directories(dir);
  return dir.generic_string();
}

// mock_engine client: an in-process protocol peer used only for testing.
struct MockEngineClient {
  ProtocolServer& server;
  std::string transport = "in_process";
  std::string session_id;
  std::string actor_id = "mock-engine-1";
  std::string actor_kind = "engine";
  std::string connection_token;
  int seq = 0;

  json raw(const json& envelope) {
    std::string resp = server.handle_message(envelope.dump(), transport, connection_token);
    return json::parse(resp);
  }
  json call(const std::string& method, json params = json::object(), const std::string& idem = "") {
    ++seq;
    json env;
    env["protocol_version"] = "1.0.0";
    env["message_id"] = "msg-" + std::to_string(seq);
    env["kind"] = "request";
    env["method"] = method;
    env["actor"] = {{"kind", actor_kind}, {"id", actor_id}};
    env["request_id"] = "req-" + std::to_string(seq);
    if (!session_id.empty()) env["session_id"] = session_id;
    env["params"] = params;
    if (!idem.empty()) env["idempotency_key"] = idem;
    json resp = raw(env);
    if (resp.contains("result") && resp["result"].is_object() && resp["result"].contains("session_id"))
      session_id = resp["result"].value("session_id", session_id);
    return resp;
  }
  json hello(json capabilities, const std::string& ceiling = "edit", const std::string& pmin = "1.0.0",
             const std::string& pmax = "1.0.0") {
    json params = {{"product", "mock_engine"},
                   {"product_version", "0.0.0-test"},
                   {"protocol_min", pmin},
                   {"protocol_max", pmax},
                   {"capabilities", capabilities},
                   {"platform", {{"os", "test"}}},
                   {"session_permission_ceiling", ceiling}};
    if (!connection_token.empty()) params["connection_token"] = connection_token;
    return call("protocol.hello", params);
  }
  json hello_all(const std::string& ceiling = "edit") {
    json caps = json::array();
    for (const auto& c : server_capabilities()) caps.push_back(capability_string(c));
    return hello(caps, ceiling);
  }
};

json result_of(const json& resp) { return resp.value("result", json::object()); }
std::string error_code_of(const json& resp) {
  return resp.contains("error") ? resp["error"].value("code", "") : std::string();
}
bool ok(const json& resp) { return resp.contains("result") && !resp.contains("error"); }

json wait_task(MockEngineClient& c, const std::string& task_id, int timeout_ms = 60000) {
  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    json r = c.call("task.status", {{"task_id", task_id}});
    REQUIRE(ok(r));
    std::string state = result_of(r).value("state", "");
    if (state == "succeeded" || state == "failed" || state == "rejected" || state == "cancelled" ||
        state == "not_executed")
      return result_of(r);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  FAIL("task did not reach a terminal state in time");
  return json::object();
}

json box_task(const std::string& name = "crate") {
  return {{"task_type", "create_primitive_asset"},
          {"permission", "edit"},
          {"parameters",
           {{"kind", "box"},
            {"name", name},
            {"sx", 1.2},
            {"sy", 0.8},
            {"sz", 1.0},
            {"material", {{"name", "painted_metal"}, {"metallic", 0.1}, {"roughness", 0.4}, {"license_spdx", "CC0-1.0"}}}}}};
}

std::string project_hash(MockEngineClient& c) { return result_of(c.call("project.info")).value("content_hash", ""); }

size_t audit_count(MockEngineClient& c, const std::string& command, const std::string& outcome) {
  json r = c.call("audit.query", {{"scope", "project"}, {"limit", 1000}});
  REQUIRE(ok(r));
  size_t n = 0;
  for (const auto& rec : result_of(r).value("records", json::array()))
    if (rec.value("command", "") == command && rec.value("outcome", "") == outcome) ++n;
  return n;
}

}  // namespace

TEST_CASE("P2-01 negotiation: effective capabilities are the intersection on both sides", "[p201]") {
  ProtocolServer server;
  MockEngineClient c{server};
  json r = c.hello(json::array({"lab.capabilities@1", "project.lifecycle@1", "project.query@1", "task.execute@7",
                                "asset.export.glb@99", "future.thing@3"}));
  REQUIRE(ok(r));
  json res = result_of(r);
  REQUIRE(res.value("negotiated_version", "") == "1.0.0");
  // Unknown capability dropped; versions clamped to min(client, server).
  REQUIRE(res["capability_versions"].value("task.execute", 0) == 1);
  REQUIRE(res["capability_versions"].value("asset.export.glb", 0) == 1);
  REQUIRE(!res["capability_versions"].contains("future.thing"));
  json caps = result_of(c.call("lab.capabilities"));
  REQUIRE(caps["effective_capabilities"] == res["capabilities"]);
  REQUIRE(caps["commands"]["commands"].size() == 15);
}

TEST_CASE("P2-01 negotiation failure: incompatible range creates no session and executes nothing", "[p201]") {
  ProtocolServer server;
  MockEngineClient good{server};
  REQUIRE(ok(good.hello_all()));
  std::string dir = temp_dir("negfail");
  REQUIRE(ok(good.call("project.create", {{"path", dir + "/p.wmfproj"}, {"name", "negfail"}}, "create-1")));
  std::string hash_before = project_hash(good);
  size_t audit_before = result_of(good.call("project.info")).value("audit_record_count", size_t{0});

  MockEngineClient bad{server};
  json r = bad.hello_all();
  // Re-hello with an incompatible range on a fresh client identity.
  MockEngineClient bad2{server};
  bad2.actor_id = "mock-engine-2";
  json r2 = bad2.hello(json::array({"lab.capabilities@1"}), "edit", "2.0.0", "2.1.0");
  REQUIRE(error_code_of(r2) == "incompatible_protocol");
  REQUIRE(r2["error"]["details"]["protocol_range_local"] == json::array({"1.0.0", "1.0.0"}));
  // No session: any follow-up request is rejected before dispatch.
  REQUIRE(error_code_of(bad2.call("project.info")) == "precondition_failed");
  REQUIRE(project_hash(good) == hash_before);
  REQUIRE(result_of(good.call("project.info")).value("audit_record_count", size_t{0}) == audit_before);
}

TEST_CASE("P2-01 capability_not_negotiated: unnegotiated capability is rejected and audited, never executed",
          "[p201]") {
  ProtocolServer server;
  MockEngineClient c{server};
  // Negotiate without task.execute.
  REQUIRE(ok(c.hello(json::array({"lab.capabilities@1", "project.lifecycle@1", "project.query@1", "audit.query@1"}))));
  std::string dir = temp_dir("capneg");
  REQUIRE(ok(c.call("project.create", {{"path", dir + "/p.wmfproj"}}, "create-1")));
  std::string hash_before = project_hash(c);
  json r = c.call("task.execute", {{"task", box_task()}}, "exec-1");
  REQUIRE(error_code_of(r) == "capability_not_negotiated");
  REQUIRE(r["error"]["details"].value("capability", "") == "task.execute");
  REQUIRE(r["error"]["details"].contains("negotiated_capabilities"));
  REQUIRE(project_hash(c) == hash_before);
  // Rejection is audited; no execution record exists.
  REQUIRE(audit_count(c, "protocol.task.execute", "rejected") == 1);
  REQUIRE(audit_count(c, "ai_plan_submit", "succeeded") == 0);
  REQUIRE(result_of(c.call("project.info")).value("mesh_count", size_t{9}) == 0);
}

TEST_CASE("P2-01 envelope and schema strictness", "[p201]") {
  ProtocolServer server;
  MockEngineClient c{server};
  REQUIRE(ok(c.hello_all()));
  std::string dir = temp_dir("schema");
  REQUIRE(ok(c.call("project.create", {{"path", dir + "/p.wmfproj"}}, "create-1")));
  // Unknown params field.
  REQUIRE(error_code_of(c.call("project.info", {{"bogus", 1}})) == "schema_violation");
  // Missing idempotency key on a write method.
  REQUIRE(error_code_of(c.call("task.execute", {{"task", box_task()}})) == "schema_violation");
  // Unknown method.
  REQUIRE(error_code_of(c.call("task.explode")) == "unknown_method");
  // Malformed envelope.
  std::string resp = server.handle_message("{not json", "in_process");
  REQUIRE(error_code_of(json::parse(resp)) == "schema_violation");
  // Actor mismatch against the session actor.
  MockEngineClient other{server};
  other.session_id = c.session_id;
  other.actor_id = "someone-else";
  REQUIRE(error_code_of(other.call("project.info")) == "permission_denied");
  // No session at all.
  MockEngineClient anon{server};
  REQUIRE(error_code_of(anon.call("project.info")) == "precondition_failed");
}

TEST_CASE("P2-01 permissions: unauthorized requests never enter the Command Layer", "[p201]") {
  ProtocolServer server;
  std::string dir = temp_dir("perm");
  MockEngineClient admin{server};
  REQUIRE(ok(admin.hello_all("admin")));
  REQUIRE(ok(admin.call("project.create", {{"path", dir + "/p.wmfproj"}}, "create-1")));
  std::string hash_before = project_hash(admin);

  MockEngineClient reader{server};
  reader.actor_id = "reader-1";
  REQUIRE(ok(reader.hello_all("read_only")));
  REQUIRE(ok(reader.call("project.open", {{"path", dir + "/p.wmfproj"}, {"mode", "read_only"}})));
  json r = reader.call("command.execute", {{"command", "create_primitive"}, {"params", {{"kind", "box"}}}}, "cmd-1");
  REQUIRE(error_code_of(r) == "permission_denied");
  REQUIRE(project_hash(admin) == hash_before);
  REQUIRE(audit_count(admin, "create_primitive", "succeeded") == 0);
  REQUIRE(audit_count(admin, "protocol.command.execute", "rejected") == 1);

  // Admin command requires admin ceiling AND explicit authorization.
  json lic = {{"command", "set_project_license"},
              {"params", {{"license_spdx", "CC0-1.0"}, {"commercial_use", "allowed"}, {"evidence_ref", "review-1"}}}};
  REQUIRE(error_code_of(admin.call("command.execute", lic, "lic-1")) == "permission_denied");
  lic["explicit_admin_authorization"] = true;
  REQUIRE(ok(admin.call("command.execute", lic, "lic-2")));
  REQUIRE(audit_count(admin, "set_project_license", "succeeded") == 1);
}

TEST_CASE("P2-01 task lifecycle: plan, dry-run, execute, status, audit association", "[p201]") {
  ProtocolServer server;
  MockEngineClient c{server};
  REQUIRE(ok(c.hello_all()));
  std::string dir = temp_dir("life");
  REQUIRE(ok(c.call("project.create", {{"path", dir + "/p.wmfproj"}}, "create-1")));
  std::string hash0 = project_hash(c);

  json plan = result_of(c.call("task.plan", {{"task", box_task()}}));
  REQUIRE(plan.value("state", "") == "not_executed");
  REQUIRE(plan["plan"].value("valid", false));
  REQUIRE(project_hash(c) == hash0);

  json dry = result_of(c.call("task.dry_run", {{"task", box_task()}}));
  REQUIRE(dry.value("state", "") == "not_executed");
  REQUIRE(project_hash(c) == hash0);

  json exec = result_of(c.call("task.execute", {{"task", box_task()}}, "exec-1"));
  REQUIRE(exec.value("state", "") == "accepted");
  json done = wait_task(c, exec.value("task_id", ""));
  REQUIRE(done.value("state", "") == "succeeded");
  REQUIRE(done.value("project_hash_after", "") != hash0);
  REQUIRE(result_of(c.call("project.info")).value("mesh_count", size_t{0}) == 1);
  REQUIRE(audit_count(c, "ai_plan_complete", "succeeded") == 1);
  // Audit association by task id resolves through the plan id.
  json aq = result_of(c.call("audit.query", {{"scope", "project"}, {"task_id", exec.value("task_id", "")}}));
  REQUIRE(aq.value("chain_verified", false));
  REQUIRE(aq["records"].size() >= 3);
  for (const auto& rec : aq["records"]) REQUIRE(rec.value("plan_id", "") == done.value("plan_id", ""));
}

TEST_CASE("P2-01 idempotency: same key+content replays, same key+different content conflicts", "[p201]") {
  ProtocolServer server;
  MockEngineClient c{server};
  REQUIRE(ok(c.hello_all()));
  std::string dir = temp_dir("idem");
  REQUIRE(ok(c.call("project.create", {{"path", dir + "/p.wmfproj"}}, "create-1")));

  json first = result_of(c.call("task.execute", {{"task", box_task()}}, "exec-key"));
  std::string task_id = first.value("task_id", "");
  // Timeout-retry while running: same key returns the same task, no second task.
  json retry = result_of(c.call("task.execute", {{"task", box_task()}}, "exec-key"));
  REQUIRE(retry.value("task_id", "") == task_id);
  REQUIRE(retry.value("deduplicated", false));
  json done = wait_task(c, task_id);
  REQUIRE(done.value("state", "") == "succeeded");
  // Replay after terminal: original result, still one execution.
  json replay = result_of(c.call("task.execute", {{"task", box_task()}}, "exec-key"));
  REQUIRE(replay.value("task_id", "") == task_id);
  REQUIRE(replay.value("deduplicated", false));
  REQUIRE(result_of(c.call("project.info")).value("mesh_count", size_t{0}) == 1);
  REQUIRE(audit_count(c, "ai_plan_complete", "succeeded") == 1);
  // Same key, different content: conflict.
  REQUIRE(error_code_of(c.call("task.execute", {{"task", box_task("other")}}, "exec-key")) == "idempotency_conflict");
  // Synchronous command idempotency.
  json cmd = {{"command", "create_primitive"}, {"params", {{"kind", "sphere"}, {"name", "ball"}}}};
  REQUIRE(ok(c.call("command.execute", cmd, "cmd-key")));
  json cmd2 = result_of(c.call("command.execute", cmd, "cmd-key"));
  REQUIRE(cmd2.value("deduplicated", false));
  REQUIRE(result_of(c.call("project.info")).value("mesh_count", size_t{0}) == 2);
}

TEST_CASE("P2-01 disconnect: task state stays queryable and no second task is created", "[p201]") {
  ServerConfig cfg;
  cfg.step_delay_ms = 30;
  ProtocolServer server(cfg);
  std::string dir = temp_dir("disc");
  std::string task_id;
  {
    MockEngineClient a{server};
    REQUIRE(ok(a.hello_all()));
    REQUIRE(ok(a.call("project.create", {{"path", dir + "/p.wmfproj"}}, "create-1")));
    json exec = result_of(a.call("task.execute", {{"task", {{"task_type", "build_table_asset"}, {"parameters", json::object()}}}}, "exec-1"));
    task_id = exec.value("task_id", "");
    // Client A "disconnects" (session abandoned) while the task runs.
  }
  MockEngineClient b{server};
  b.actor_id = "mock-engine-1";  // same caller identity reconnects
  REQUIRE(ok(b.hello_all()));
  // Write binding is still held by the abandoned session until expiry/close;
  // read-only status query works immediately.
  REQUIRE(ok(b.call("project.open", {{"path", dir + "/p.wmfproj"}, {"mode", "read_only"}})));
  json st = result_of(b.call("task.status", {{"task_id", task_id}}));
  REQUIRE(st.value("task_id", "") == task_id);
  json done = wait_task(b, task_id);
  REQUIRE(done.value("state", "") == "succeeded");
  REQUIRE(audit_count(b, "ai_plan_complete", "succeeded") == 1);
}

TEST_CASE("P2-01 cancellation: step-boundary confirmation rolls the whole plan back", "[p201]") {
  ServerConfig cfg;
  cfg.step_delay_ms = 40;
  ProtocolServer server(cfg);
  MockEngineClient c{server};
  REQUIRE(ok(c.hello_all()));
  std::string dir = temp_dir("cancel");
  REQUIRE(ok(c.call("project.create", {{"path", dir + "/p.wmfproj"}}, "create-1")));
  std::string hash0 = project_hash(c);
  json exec = result_of(c.call("task.execute", {{"task", {{"task_type", "build_table_asset"}, {"parameters", json::object()}}}}, "exec-1"));
  std::string task_id = exec.value("task_id", "");
  // Wait until executing, then cancel.
  for (int i = 0; i < 200; ++i) {
    if (result_of(c.call("task.status", {{"task_id", task_id}})).value("state", "") == "executing") break;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  json cancel = result_of(c.call("task.cancel", {{"task_id", task_id}}));
  REQUIRE(cancel.value("cancel_requested", false));
  json done = wait_task(c, task_id);
  REQUIRE(done.value("state", "") == "cancelled");
  REQUIRE(done.value("rolled_back", false));
  REQUIRE(project_hash(c) == hash0);
  REQUIRE(audit_count(c, "ai_plan_rollback", "failed") == 1);
  // Cancelling a terminal task is a no-op returning its state.
  REQUIRE(result_of(c.call("task.cancel", {{"task_id", task_id}})).value("state", "") == "cancelled");
  REQUIRE(error_code_of(c.call("task.cancel", {{"task_id", "task-nope"}})) == "task_not_found");
}

TEST_CASE("P2-01 restart recovery: executing task rolls back, accepted task re-queues, idempotency survives",
          "[p201]") {
  std::string dir = temp_dir("restart");
  std::string path = dir + "/p.wmfproj";
  std::string hash0, first_id, second_id;
  {
    ServerConfig cfg;
    cfg.step_delay_ms = 60;
    ProtocolServer server(cfg);
    MockEngineClient c{server};
    REQUIRE(ok(c.hello_all()));
    REQUIRE(ok(c.call("project.create", {{"path", path}}, "create-1")));
    hash0 = project_hash(c);
    first_id = result_of(c.call("task.execute", {{"task", {{"task_type", "build_table_asset"}, {"parameters", json::object()}}}}, "exec-1"))
                   .value("task_id", "");
    second_id = result_of(c.call("task.execute", {{"task", box_task("survivor")}}, "exec-2")).value("task_id", "");
    // Wait for the first task to be executing, then crash mid-flight.
    for (int i = 0; i < 400; ++i) {
      if (result_of(c.call("task.status", {{"task_id", first_id}})).value("state", "") == "executing") break;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    server.simulate_crash();
  }
  {
    ProtocolServer server;
    MockEngineClient c{server};
    REQUIRE(ok(c.hello_all()));
    json open = result_of(c.call("project.open", {{"path", path}, {"mode", "write"}}));
    REQUIRE(open["recovery"]["recovered_tasks"].size() == 2);
    json first = result_of(c.call("task.status", {{"task_id", first_id}}));
    REQUIRE(first.value("state", "") == "failed");
    REQUIRE(first.value("recovered", false));
    REQUIRE(first.value("rolled_back", false));
    // The accepted task was re-queued and completes exactly once.
    json second = wait_task(c, second_id);
    REQUIRE(second.value("state", "") == "succeeded");
    REQUIRE(result_of(c.call("project.info")).value("mesh_count", size_t{0}) == 1);
    REQUIRE(project_hash(c) != hash0);
    // Idempotent retry of the crashed task returns its terminal record.
    json retry = result_of(c.call("task.execute", {{"task", {{"task_type", "build_table_asset"}, {"parameters", json::object()}}}}, "exec-1"));
    REQUIRE(retry.value("task_id", "") == first_id);
    REQUIRE(retry.value("deduplicated", false));
    REQUIRE(audit_count(c, "ai_plan_complete", "succeeded") == 1);
    REQUIRE(audit_count(c, "protocol_recovery", "failed") == 1);
  }
}

TEST_CASE("P2-01 idempotency retention: terminal results replay for 30 days, then expire", "[p201]") {
  std::string dir = temp_dir("retention");
  std::string path = dir + "/p.wmfproj";
  int64_t fake_now = 1'800'000'000;
  auto make_server = [&] {
    ServerConfig cfg;
    cfg.now_unix = [&] { return fake_now; };
    cfg.session_idle_timeout_s = 10 * 86400;
    return ProtocolServer(cfg);
  };
  {
    ProtocolServer server = make_server();
    MockEngineClient c{server};
    REQUIRE(ok(c.hello_all()));
    REQUIRE(ok(c.call("project.create", {{"path", path}}, "create-1")));
    json cmd = {{"command", "create_primitive"}, {"params", {{"kind", "box"}, {"name", "a"}}}};
    REQUIRE(ok(c.call("command.execute", cmd, "cmd-key")));
    fake_now += 29 * 86400;
    // Session idle-expired during the time jump: re-hello and re-open.
    REQUIRE(error_code_of(c.call("project.info")) == "precondition_failed");
    c.session_id.clear();
    REQUIRE(ok(c.hello_all()));
    REQUIRE(ok(c.call("project.open", {{"path", path}, {"mode", "write"}})));
    json replay = result_of(c.call("command.execute", cmd, "cmd-key"));
    REQUIRE(replay.value("deduplicated", false));
    REQUIRE(result_of(c.call("project.info")).value("mesh_count", size_t{0}) == 1);
  }
  {
    fake_now += 2 * 86400;  // 31 days after terminal: record pruned on recovery
    ProtocolServer server = make_server();
    MockEngineClient c{server};
    REQUIRE(ok(c.hello_all()));
    REQUIRE(ok(c.call("project.open", {{"path", path}, {"mode", "write"}})));
    json cmd = {{"command", "create_primitive"}, {"params", {{"kind", "box"}, {"name", "a"}}}};
    json again = result_of(c.call("command.execute", cmd, "cmd-key"));
    REQUIRE(!again.value("deduplicated", true));
    REQUIRE(result_of(c.call("project.info")).value("mesh_count", size_t{0}) == 2);
  }
}

TEST_CASE("P2-01 single-writer lock: second writer is refused, readers proceed", "[p201]") {
  ProtocolServer server;
  std::string dir = temp_dir("lock");
  std::string path = dir + "/p.wmfproj";
  MockEngineClient a{server};
  REQUIRE(ok(a.hello_all()));
  REQUIRE(ok(a.call("project.create", {{"path", path}}, "create-1")));
  MockEngineClient b{server};
  b.actor_id = "mock-engine-2";
  REQUIRE(ok(b.hello_all()));
  REQUIRE(error_code_of(b.call("project.open", {{"path", path}, {"mode", "write"}})) == "project_locked");
  REQUIRE(ok(b.call("project.open", {{"path", path}, {"mode", "read_only"}})));
  REQUIRE(ok(b.call("project.info")));
  REQUIRE(error_code_of(b.call("command.execute", {{"command", "create_primitive"}, {"params", {{"kind", "box"}}}}, "k1")) ==
          "permission_denied");
  // After the writer closes, the second writer can bind.
  REQUIRE(ok(a.call("project.close")));
  REQUIRE(ok(b.call("project.open", {{"path", path}, {"mode", "write"}})));
  // A second server process (same host) is excluded by the cross-process lock.
  ProtocolServer server2;
  MockEngineClient c2{server2};
  REQUIRE(ok(c2.hello_all()));
  REQUIRE(error_code_of(c2.call("project.open", {{"path", path}, {"mode", "write"}})) == "project_locked");
  REQUIRE(ok(c2.call("project.open", {{"path", path}, {"mode", "read_only"}})));
}

TEST_CASE("P2-01 assets: export/import round-trip, validation gate, hash verification", "[p201]") {
  ProtocolServer server;
  MockEngineClient c{server};
  REQUIRE(ok(c.hello_all()));
  std::string dir = temp_dir("assets");
  REQUIRE(ok(c.call("project.create", {{"path", dir + "/a.wmfproj"}}, "create-a")));
  json exec = result_of(c.call("task.execute", {{"task", box_task()}}, "exec-1"));
  REQUIRE(wait_task(c, exec.value("task_id", "")).value("state", "") == "succeeded");

  json val = result_of(c.call("asset.validate"));
  REQUIRE(val.value("status", "") == "passed");
  json exp = result_of(c.call("asset.export", {{"glb_path", dir + "/crate.glb"}}, "exp-1"));
  std::string asset_id = exp["asset"].value("asset_id", "");
  REQUIRE(!asset_id.empty());
  REQUIRE(exp["asset"].value("qualified", false));
  REQUIRE(fs::exists(dir + "/crate.glb"));
  REQUIRE(fs::exists(dir + "/crate.glb.manifest.json"));
  // Export replay does not rewrite the file.
  auto mtime = fs::last_write_time(dir + "/crate.glb");
  json exp2 = result_of(c.call("asset.export", {{"glb_path", dir + "/crate.glb"}}, "exp-1"));
  REQUIRE(exp2.value("deduplicated", false));
  REQUIRE(fs::last_write_time(dir + "/crate.glb") == mtime);
  REQUIRE(ok(c.call("asset.get", {{"asset_id", asset_id}})));
  REQUIRE(error_code_of(c.call("asset.get", {{"asset_id", "nope"}})) == "asset_not_found");

  // Import into a second project replaces content through the command layer.
  REQUIRE(ok(c.call("project.close")));
  REQUIRE(ok(c.call("project.create", {{"path", dir + "/b.wmfproj"}}, "create-b")));
  REQUIRE(result_of(c.call("project.info")).value("mesh_count", size_t{9}) == 0);
  json imp = result_of(c.call("asset.import", {{"glb_path", dir + "/crate.glb"}}, "imp-1"));
  REQUIRE(result_of(c.call("project.info")).value("mesh_count", size_t{0}) == 1);
  // asset_id is content-derived from exported bytes; import->re-export is
  // tolerance-equal, not byte-equal, so the id may legitimately differ.
  // What must hold: the imported asset is addressable and equivalent.
  REQUIRE(imp["asset"].value("triangle_count", size_t{0}) == exp["asset"].value("triangle_count", size_t{1}));
  REQUIRE(ok(c.call("asset.get", {{"asset_id", imp["asset"].value("asset_id", "")}})));
  REQUIRE(imp["asset"].value("qualified", false));
  // Corrupt import and hash mismatch are classified, project unchanged.
  std::string hash_b = project_hash(c);
  { std::ofstream f(dir + "/bad.glb", std::ios::binary); f << "not a glb"; }
  REQUIRE(error_code_of(c.call("asset.import", {{"glb_path", dir + "/bad.glb"}}, "imp-2")) == "asset_corrupt");
  REQUIRE(error_code_of(c.call("asset.import",
                               {{"glb_path", dir + "/crate.glb"},
                                {"expected_content_hash", std::string(64, '0')}},
                               "imp-3")) == "asset_corrupt");
  REQUIRE(project_hash(c) == hash_b);
}

TEST_CASE("P2-01 export gate: unqualified project is blocked unless test_export", "[p201]") {
  // Setup via core APIs: a project file arriving from outside the command
  // layer with a degenerate face (the command gate rightly prevents
  // creating this state through protocol commands).
  std::string dir = temp_dir("gate");
  std::string path = dir + "/p.wmfproj";
  {
    Project p;
    p.name = "degenerate";
    Mesh m;
    m.name = "bad";
    m.positions = {{0, 0, 0}, {1, 0, 0}, {1, 0, 0}};
    m.normals = {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}};
    m.uvs = {{0, 0}, {1, 0}, {1, 0}};
    m.indices = {0, 1, 2};
    p.meshes.push_back(m);
    REQUIRE(project_save(p, path).ok());
    CommandLayer fresh;
    std::ofstream f(path + ".audit.json", std::ios::trunc);
    f << fresh.audit_json();
  }
  ProtocolServer server;
  MockEngineClient c{server};
  REQUIRE(ok(c.hello_all()));
  REQUIRE(ok(c.call("project.open", {{"path", path}, {"mode", "write"}})));
  json val = result_of(c.call("asset.validate"));
  REQUIRE(val.value("status", "") == "failed");
  json blocked = c.call("asset.export", {{"glb_path", dir + "/x.glb"}}, "exp-1");
  REQUIRE(error_code_of(blocked) == "validation_blocked");
  REQUIRE(blocked["error"]["details"].contains("rule_ids"));
  REQUIRE(!fs::exists(dir + "/x.glb"));
  json test_exp = result_of(c.call("asset.export", {{"glb_path", dir + "/x.glb"}, {"test_export", true}}, "exp-2"));
  REQUIRE(test_exp.value("test_export", false));
  REQUIRE(!test_exp["asset"].value("qualified", true));
  REQUIRE(fs::exists(dir + "/x.glb"));
}

TEST_CASE("P2-01 events: progress and asset-changed delivery to subscribers", "[p201]") {
  ServerConfig cfg;
  cfg.step_delay_ms = 20;
  ProtocolServer server(cfg);
  MockEngineClient c{server};
  REQUIRE(ok(c.hello_all()));
  std::string dir = temp_dir("events");
  REQUIRE(ok(c.call("project.create", {{"path", dir + "/p.wmfproj"}}, "create-1")));
  REQUIRE(ok(c.call("event.subscribe", {{"topics", json::array({"task.progress", "asset.changed"})}})));
  json exec = result_of(c.call("task.execute", {{"task", box_task()}}, "exec-1"));
  REQUIRE(wait_task(c, exec.value("task_id", "")).value("state", "") == "succeeded");
  auto events = server.poll_events(c.session_id);
  bool saw_progress = false, saw_changed = false;
  for (const auto& e : events) {
    json ev = json::parse(e);
    REQUIRE(ev.value("kind", "") == "event");
    if (ev.value("method", "") == "task.progress") saw_progress = true;
    if (ev.value("method", "") == "asset.changed") saw_changed = true;
  }
  REQUIRE(saw_progress);
  REQUIRE(saw_changed);
}

TEST_CASE("P2-01 socket authentication: token required, admin ceiling gated on auth", "[p201]") {
  ProtocolServer server;
  server.set_connection_token("secret-token-123");
  MockEngineClient anon{server};
  anon.transport = "socket";
  REQUIRE(error_code_of(anon.hello_all()) == "permission_denied");
  MockEngineClient authed{server};
  authed.transport = "socket";
  authed.connection_token = "secret-token-123";
  json r = authed.hello_all("admin");
  REQUIRE(ok(r));
  REQUIRE(result_of(r).value("session_permission_ceiling", "") == "admin");
  // stdio transport is process-local trust: no token needed.
  MockEngineClient stdio_client{server};
  stdio_client.transport = "stdio";
  REQUIRE(ok(stdio_client.hello_all()));
}

TEST_CASE("P2-01 session idle expiry", "[p201]") {
  int64_t fake_now = 1'800'000'000;
  ServerConfig cfg;
  cfg.now_unix = [&] { return fake_now; };
  cfg.session_idle_timeout_s = 60;
  ProtocolServer server(cfg);
  MockEngineClient c{server};
  REQUIRE(ok(c.hello_all()));
  fake_now += 61;
  REQUIRE(error_code_of(c.call("lab.capabilities")) == "precondition_failed");
  // Re-hello works.
  c.session_id.clear();
  REQUIRE(ok(c.hello_all()));
}

TEST_CASE("P2-01 dual-transport semantic equality (in-process labels)", "[p201]") {
  auto run_flow = [](const std::string& transport, const std::string& token) {
    ProtocolServer server;
    if (!token.empty()) server.set_connection_token(token);
    MockEngineClient c{server};
    c.transport = transport;
    c.connection_token = token;
    std::vector<std::string> trace;
    auto record = [&](const json& r) {
      trace.push_back(error_code_of(r).empty() ? result_of(r).value("state", "ok") : error_code_of(r));
    };
    record(c.hello_all());
    std::string dir = temp_dir("dual-" + transport);
    record(c.call("project.create", {{"path", dir + "/p.wmfproj"}, {"name", "dual"}}, "create-1"));
    record(c.call("task.execute", {{"task", box_task()}}, "exec-1"));
    std::string task_id = result_of(c.call("task.execute", {{"task", box_task()}}, "exec-1")).value("task_id", "");
    json done = wait_task(c, task_id);
    trace.push_back(done.value("state", ""));
    trace.push_back(done.value("project_hash_after", ""));
    record(c.call("task.execute", {{"task", box_task("x")}}, "exec-1"));  // conflict
    record(c.call("command.execute", {{"command", "create_primitive"}, {"params", {{"kind", "cone"}}}}, "cmd-1"));
    trace.push_back(project_hash(c));
    return trace;
  };
  auto stdio_trace = run_flow("stdio", "");
  auto socket_trace = run_flow("socket", "tok-1");
  REQUIRE(stdio_trace == socket_trace);
}

TEST_CASE("P2-01 registry discovery classification", "[p201]") {
  std::string dir = temp_dir("registry");
  std::string exe = dir + "/fake-wmf-protocol";
  { std::ofstream f(exe); f << "fake"; }
  auto entry = [&](const std::string& lab_id, const std::string& exe_path, const std::string& pmin = "1.0.0",
                   const std::string& pmax = "1.0.0") {
    json j = {{"registration_version", "1.0.0"},
              {"lab_id", lab_id},
              {"name", lab_id},
              {"version", "0.1.0"},
              {"entrypoint", {{"protocol_executable", exe_path}}},
              {"protocol_min", pmin},
              {"protocol_max", pmax},
              {"capabilities", json::array({"lab.capabilities@1"})}};
    return j.dump();
  };
  std::string err;
  REQUIRE(write_registration(dir, entry("weft.model.forge", exe), &err));
  REQUIRE(write_registration(dir, entry("weft.future.lab", exe, "2.0.0", "2.0.0"), &err));
  REQUIRE(write_registration(dir, entry("weft.broken.lab", dir + "/missing-exe"), &err));
  REQUIRE(write_registration(dir, entry("weft.unsafe.lab", "../relative/exe"), &err));
  REQUIRE(!write_registration(dir, "{bad json", &err));
  REQUIRE(!write_registration(dir, entry("../evil", exe), &err));
  auto found = discover_labs(dir, "1.0.0", "1.0.0");
  REQUIRE(found.size() == 4);
  std::map<std::string, std::string> states;
  for (const auto& e : found) states[e.lab_id] = e.state;
  REQUIRE(states["weft.model.forge"] == "available");
  REQUIRE(states["weft.future.lab"] == "incompatible");
  REQUIRE(states["weft.broken.lab"] == "broken");
  REQUIRE(states["weft.unsafe.lab"] == "broken");
}

TEST_CASE("P2-01 tampered audit or state fails closed on open", "[p201]") {
  std::string dir = temp_dir("tamper");
  std::string path = dir + "/p.wmfproj";
  {
    ProtocolServer server;
    MockEngineClient c{server};
    REQUIRE(ok(c.hello_all()));
    REQUIRE(ok(c.call("project.create", {{"path", path}}, "create-1")));
    REQUIRE(ok(c.call("command.execute", {{"command", "create_primitive"}, {"params", {{"kind", "box"}}}}, "cmd-1")));
    REQUIRE(ok(c.call("project.close")));
  }
  // Tamper with the audit sidecar: open must fail closed.
  std::string audit_path = path + ".audit.json";
  std::string text;
  { std::ifstream f(audit_path); text.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()); }
  auto pos = text.find("create_primitive");
  REQUIRE(pos != std::string::npos);
  text.replace(pos, 16, "create_primitivX");
  { std::ofstream f(audit_path, std::ios::trunc); f << text; }
  {
    ProtocolServer server;
    MockEngineClient c{server};
    REQUIRE(ok(c.hello_all()));
    REQUIRE(error_code_of(c.call("project.open", {{"path", path}, {"mode", "write"}})) == "precondition_failed");
  }
}

TEST_CASE("P2-01 protocol audit chain is independent and verifiable", "[p201]") {
  ProtocolServer server;
  MockEngineClient c{server};
  REQUIRE(ok(c.hello(json::array({"lab.capabilities@1", "project.lifecycle@1", "project.query@1", "audit.query@1"}))));
  std::string dir = temp_dir("paudit");
  REQUIRE(ok(c.call("project.create", {{"path", dir + "/p.wmfproj"}}, "create-1")));
  REQUIRE(error_code_of(c.call("task.execute", {{"task", box_task()}}, "exec-1")) == "capability_not_negotiated");
  json q = result_of(c.call("audit.query", {{"scope", "protocol"}}));
  REQUIRE(q.value("chain_verified", false));
  bool saw_rejection = false;
  for (const auto& rec : q["records"])
    if (rec.value("event", "") == "request_rejected" && rec.value("code", "") == "capability_not_negotiated")
      saw_rejection = true;
  REQUIRE(saw_rejection);
}
