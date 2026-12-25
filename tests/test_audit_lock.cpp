// P1-C7 cross-process audit lock hardening tests (GPT WFM-P1-C6 verdict
// follow-up): lock contention, stale-lock recovery after process crash,
// missing-owner grace handling, token-safe release, and audit chain
// recovery after an abnormal exit.
#include <catch2/catch_amalgamated.hpp>
#include "../apps/common/audit_lock.hpp"
#include "wmf/commands.hpp"
#include "wmf/geometry.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace wmf;
namespace fs = std::filesystem;

namespace {
fs::path make_temp_dir(const std::string& tag) {
  fs::path dir = fs::temp_directory_path() / ("wmf-lock-test-" + tag);
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir, ec);
  return dir;
}

void write_owner(const fs::path& lock_dir, int64_t pid, const std::string& token) {
  std::ofstream f(lock_dir / "owner.txt", std::ios::binary | std::ios::trunc);
  f << "pid=" << pid << "\ntoken=" << token << "\nacquired_unix=0\n";
}

// A pid that cannot be alive: far above any plausible pid_max assignment in
// the test environment, verified dead before use.
int64_t dead_pid() {
  for (int64_t pid = 4000000; pid < 4001000; ++pid)
    if (!wmf_app::process_alive(pid)) return pid;
  return -1;
}
}  // namespace

TEST_CASE("c7 lock contention: second holder times out fail-closed", "[c7][lock]") {
  fs::path dir = make_temp_dir("contention");
  std::string audit = (dir / "p.wmfproj.audit.json").string();
  wmf_app::AuditLock first(audit);
  REQUIRE(first.acquire(1000));
  wmf_app::AuditLock second(audit);
  CHECK_FALSE(second.acquire(300));  // live owner: never stolen
  CHECK_FALSE(second.held());
  first.release();
  CHECK(second.acquire(1000));
  second.release();
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("c7 lock recovery: stale lock from crashed process is broken", "[c7][lock]") {
  fs::path dir = make_temp_dir("stale");
  std::string audit = (dir / "p.wmfproj.audit.json").string();
  // Simulate a crashed holder: lockdir + owner record with a dead pid.
  fs::path lock_dir = audit + ".lockdir";
  fs::create_directories(lock_dir);
  int64_t pid = dead_pid();
  REQUIRE(pid > 0);
  write_owner(lock_dir, pid, "crashed-owner");
  wmf_app::AuditLock lock(audit);
  REQUIRE(lock.acquire(2000));  // breaks the stale lock and acquires
  CHECK(lock.held());
  CHECK(wmf_app::AuditLock::owner_alive(lock_dir));
  lock.release();
  CHECK_FALSE(fs::exists(lock_dir));
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("c7 lock recovery: ownerless lock breaks only after grace period", "[c7][lock]") {
  fs::path dir = make_temp_dir("ownerless");
  std::string audit = (dir / "p.wmfproj.audit.json").string();
  fs::path lock_dir = audit + ".lockdir";
  fs::create_directories(lock_dir);  // crashed between mkdir and owner write
  wmf_app::AuditLock lock(audit);
  // Fresh ownerless lock: within grace period, must not be stolen.
  CHECK_FALSE(lock.acquire(300));
  // Age the directory beyond the grace period: now it is stale.
  auto old = fs::file_time_type::clock::now() - std::chrono::seconds(120);
  std::error_code ec;
  fs::last_write_time(lock_dir, old, ec);
  REQUIRE(lock.acquire(2000));
  lock.release();
  fs::remove_all(dir, ec);
}

TEST_CASE("c7 lock release is token-safe after stale break", "[c7][lock]") {
  fs::path dir = make_temp_dir("token");
  std::string audit = (dir / "p.wmfproj.audit.json").string();
  fs::path lock_dir = audit + ".lockdir";
  fs::create_directories(lock_dir);
  write_owner(lock_dir, dead_pid(), "old-owner");
  wmf_app::AuditLock successor(audit);
  REQUIRE(successor.acquire(2000));
  // The old owner's late release must not delete the successor's lock:
  // simulate by writing a mismatched token check through a second lock
  // object that believes it holds the old token.
  std::string token_before = successor.token();
  // Overwrite owner token externally (as if yet another steal happened):
  // successor.release() must then leave the directory in place.
  write_owner(lock_dir, wmf_app::current_pid(), "someone-else");
  successor.release();
  CHECK(fs::exists(lock_dir));
  CHECK(token_before != "someone-else");
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("c7 chain recovery after abnormal exit", "[c7][lock]") {
  fs::path dir = make_temp_dir("chain");
  std::string audit = (dir / "p.wmfproj.audit.json").string();
  Project p;
  p.meshes.push_back(make_box(1, 1, 1));
  std::string chain_json;
  {
    CommandLayer layer;
    CommandRequest req;
    req.command = "move_vertex";
    req.params_json = "{\"mesh\":0,\"vertex\":0,\"delta\":[0.01,0.0,0.0]}";
    req.actor = {"c7-test", ActorKind::Human, PermissionLevel::Admin, ""};
    CommandResult r = layer.execute_request(p, req);
    REQUIRE(r.ok());
    chain_json = layer.audit_json();
    std::ofstream f(audit, std::ios::binary | std::ios::trunc);
    f << chain_json;
  }
  // Abnormal exit: holder died holding the lock (dead pid owner record).
  fs::path lock_dir = audit + ".lockdir";
  fs::create_directories(lock_dir);
  write_owner(lock_dir, dead_pid(), "crashed-holder");
  // Next process recovers the lock, then verifies the chain fail-closed.
  wmf_app::AuditLock lock(audit);
  REQUIRE(lock.acquire(2000));
  std::ifstream in(audit, std::ios::binary);
  std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  CommandLayer recovered;
  Error e = recovered.load_audit_json(text);
  CHECK(e.ok());
  CHECK(recovered.verify_audit_chain());
  CHECK(recovered.audit_chain_head() != std::string(64, '0'));
  lock.release();
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("c7 lock competition across threads is exclusive", "[c7][lock]") {
  fs::path dir = make_temp_dir("threads");
  std::string audit = (dir / "p.wmfproj.audit.json").string();
  std::atomic<int> holders{0};
  std::atomic<int> max_holders{0};
  std::atomic<int> completed{0};
  // Exclusivity is the property under test, not throughput: generous
  // acquire timeout and no artificial hold time, so the test stays valid
  // on heavily loaded CI hosts where scheduling latency is seconds.
  auto worker = [&]() {
    for (int i = 0; i < 10; ++i) {
      wmf_app::AuditLock lock(audit);
      if (!lock.acquire(60000)) continue;
      int cur = ++holders;
      int prev = max_holders.load();
      while (cur > prev && !max_holders.compare_exchange_weak(prev, cur)) {}
      --holders;
      ++completed;
      lock.release();
    }
  };
  std::thread a(worker), b(worker);
  a.join();
  b.join();
  CHECK(max_holders.load() == 1);
  CHECK(completed.load() == 20);
  std::error_code ec;
  fs::remove_all(dir, ec);
}
