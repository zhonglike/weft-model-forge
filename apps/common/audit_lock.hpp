#pragma once
// Cross-process advisory lock for the audit sidecar critical section
// (load project+audit -> execute -> persist). Implemented as an atomic
// directory creation next to the audit file; bounded retry, fail-closed.
//
// C7 hardening (GPT WFM-P1-C6 verdict follow-up: cover process crash,
// stale locks, lock contention and post-crash chain recovery):
//   - The holder writes an owner record (pid, unique token, UTC timestamp)
//     inside the lock directory immediately after acquiring.
//   - A contender that finds the lock held checks the owner pid: if the
//     owner process is dead, the stale lock is broken atomically (rename
//     to a unique trash name; only one contender wins the rename) and
//     acquisition retries. If the owner record is missing (holder crashed
//     between mkdir and owner write), the lock is treated as stale only
//     after a grace period based on directory mtime.
//   - release() removes the lock only when the owner token still matches
//     this instance, so a holder whose lock was broken as stale can never
//     delete a successor's lock.
//   - Stale breaking never touches the audit sidecar itself; chain
//     integrity is still verified by CommandLayer::load_audit_json after
//     acquisition (fail-closed), so a crash mid-write is detected there.
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#include <unistd.h>
#endif

namespace wmf_app {

inline int64_t current_pid() {
#ifdef _WIN32
  return int64_t(GetCurrentProcessId());
#else
  return int64_t(getpid());
#endif
}

inline bool process_alive(int64_t pid) {
  if (pid <= 0) return false;
#ifdef _WIN32
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
  if (!h) return false;
  DWORD code = 0;
  bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
  CloseHandle(h);
  return alive;
#else
  if (kill(pid_t(pid), 0) == 0) return true;
  return errno == EPERM;  // exists but owned by someone else
#endif
}

class AuditLock {
 public:
  explicit AuditLock(std::string audit_path) : dir_(audit_path + ".lockdir") {}
  AuditLock(const AuditLock&) = delete;
  AuditLock& operator=(const AuditLock&) = delete;
  ~AuditLock() { release(); }

  bool acquire(int timeout_ms = 5000) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    std::error_code ec;
    while (true) {
      if (std::filesystem::create_directory(dir_, ec)) {
        token_ = make_token();
        if (!write_owner()) {  // cannot prove ownership: back out, fail closed
          std::filesystem::remove_all(dir_, ec);
          return false;
        }
        held_ = true;
        return true;
      }
      if (try_break_stale()) continue;  // stale lock removed: retry immediately
      if (std::chrono::steady_clock::now() >= deadline) return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
  }

  void release() {
    if (!held_) return;
    held_ = false;
    std::error_code ec;
    // Only remove the lock if it is still ours (token match); a successor
    // may have broken our lock as stale and re-acquired it.
    if (read_owner_token() == token_) std::filesystem::remove_all(dir_, ec);
  }

  bool held() const { return held_; }
  const std::string& token() const { return token_; }

  // Test/inspection helpers.
  std::filesystem::path lock_dir() const { return dir_; }
  static bool owner_alive(const std::filesystem::path& lock_dir) {
    int64_t pid = read_owner_pid(lock_dir);
    return pid > 0 && process_alive(pid);
  }

 private:
  std::filesystem::path dir_;
  bool held_ = false;
  std::string token_;

  static std::string make_token() {
    auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::to_string(current_pid()) + "-" + std::to_string(now);
  }

  bool write_owner() {
    std::ofstream f(dir_ / "owner.txt", std::ios::binary | std::ios::trunc);
    if (!f) return false;
    auto now = std::chrono::system_clock::now().time_since_epoch();
    int64_t secs = std::chrono::duration_cast<std::chrono::seconds>(now).count();
    f << "pid=" << current_pid() << "\ntoken=" << token_ << "\nacquired_unix=" << secs << "\n";
    f.flush();
    return bool(f);
  }

  static std::string read_owner_field(const std::filesystem::path& lock_dir, const std::string& key) {
    std::ifstream f(lock_dir / "owner.txt", std::ios::binary);
    if (!f) return {};
    std::string line;
    std::string prefix = key + "=";
    while (std::getline(f, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.rfind(prefix, 0) == 0) return line.substr(prefix.size());
    }
    return {};
  }

  static int64_t read_owner_pid(const std::filesystem::path& lock_dir) {
    std::string v = read_owner_field(lock_dir, "pid");
    if (v.empty()) return -1;
    try { return std::stoll(v); } catch (...) { return -1; }
  }

  std::string read_owner_token() const { return read_owner_field(dir_, "token"); }

  // Returns true when a stale lock was removed and acquisition should retry.
  bool try_break_stale() {
    std::error_code ec;
    if (!std::filesystem::exists(dir_, ec)) return true;  // vanished: retry mkdir
    int64_t pid = read_owner_pid(dir_);
    bool stale = false;
    if (pid > 0) {
      stale = !process_alive(pid);
    } else {
      // No owner record: holder may be between mkdir and owner write.
      // Only treat as stale after a grace period on directory mtime.
      // 30 s: on heavily loaded hosts a live holder can be descheduled
      // between mkdir and the owner write; breaking its lock would break
      // exclusivity. Dead-pid stale locks still break immediately.
      auto mtime = std::filesystem::last_write_time(dir_, ec);
      if (!ec) {
        auto age = std::filesystem::file_time_type::clock::now() - mtime;
        stale = age > std::chrono::seconds(30);
      }
    }
    if (!stale) return false;
    // Atomic break: rename wins for exactly one contender.
    std::filesystem::path trash = dir_;
    trash += ".stale." + make_token();
    std::filesystem::rename(dir_, trash, ec);
    if (ec) return false;  // another contender won or holder released
    std::filesystem::remove_all(trash, ec);
    return true;
  }
};

}  // namespace wmf_app
