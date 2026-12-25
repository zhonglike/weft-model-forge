#pragma once
// WEFT MODEL FORGE — unified Lab protocol foundation (P2-01).
//
// weft.lab.protocol v1.0.0: the single versioned channel through which
// MCP / Skill / Direct / engine clients reach the C5 command capability
// layer. The protocol engine is transport-agnostic: stdio and local-socket
// transports share identical semantics, error structures, permission rules
// and audit association (WFM-P2-00 verdict condition 1). All mutations go
// through CommandLayer; the protocol layer adds sessions, capability
// negotiation, async tasks with step-boundary cancellation, idempotency
// (30-day terminal retention), single-writer project locking and restart
// recovery. Design baseline: docs/design/P2_01_PROTOCOL_FOUNDATION.md.
#include "wmf/ai_access.hpp"
#include "wmf/commands.hpp"
#include "wmf/types.hpp"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace wmf::protocol {

inline constexpr const char* kProtocolName = "weft.lab.protocol";
inline constexpr const char* kProtocolVersion = "1.0.0";
inline constexpr const char* kProtocolMinVersion = "1.0.0";
inline constexpr const char* kProtocolMaxVersion = "1.0.0";
inline constexpr const char* kLabId = "weft.model.forge";
inline constexpr int kIdempotencyRetentionDays = 30;

// ---- version & capability negotiation (protocol version and capability
// versions are governed separately; P2-00 verdict governance rule 1) ----
struct SemVer {
  int major = 0, minor = 0, patch = 0;
};
bool parse_semver(const std::string& text, SemVer& out);
int compare_semver(const SemVer& a, const SemVer& b);
// Highest version in the intersection of [cmin,cmax] and [smin,smax];
// false when the intersection is empty or a bound is unparseable.
bool negotiate_version(const std::string& cmin, const std::string& cmax, const std::string& smin,
                       const std::string& smax, std::string& out);

struct Capability {
  std::string name;
  int version = 1;
};
// Parses "name@N" or "name" (version 1). Returns false on malformed input.
bool parse_capability(const std::string& text, Capability& out);
std::string capability_string(const Capability& c);
std::vector<Capability> server_capabilities();

// Single source of truth for entry surfaces (P2-02): generates the method
// parameter schemas (from the protocol method table), the C5 command
// registry schemas and the C6 AI task schema into one canonical document.
// MCP tools/list inputSchemas, `wmf-cli protocol-schemas` and the Skill's
// method_schemas.json all derive from this output; a CTest byte-compares
// the committed Skill file against it (anti-drift). The returned string
// ends with a newline so files written from it compare byte-identical.
std::string method_schemas_json();

// ---- Lab registration discovery (file registry, P2-01 first stage) ----
struct RegistrationEntry {
  std::string lab_id;
  std::string state;  // available | incompatible | broken
  std::string reason;
  std::string entry_json;  // canonical entry document when parseable
};
// Atomic (tmp+rename) registration write; validates the entry first.
bool write_registration(const std::string& registry_dir, const std::string& entry_json, std::string* error);
// Scans a registry directory and classifies entries against the caller's
// protocol range. Path-unsafe or incomplete entries classify broken.
std::vector<RegistrationEntry> discover_labs(const std::string& registry_dir, const std::string& client_min,
                                             const std::string& client_max);
std::string default_registry_dir();
std::string default_runtime_dir();

// ---- runtime endpoint discovery (socket transport) ----
struct EndpointInfo {
  std::string endpoint_path;  // socket path or pipe name
  std::string transport;      // socket
  int64_t pid = 0;
  std::string token;
  std::string protocol_min;
  std::string protocol_max;
  std::string file_path;
};
// Lists live endpoints; when cleanup_stale is true, endpoint files whose
// owner process is dead are removed (abnormal-exit cleanup).
std::vector<EndpointInfo> discover_endpoints(const std::string& runtime_dir, bool cleanup_stale);
bool process_alive(int64_t pid);
int64_t current_pid();

struct ServerConfig {
  std::string registry_dir;  // may be empty (discovery disabled)
  int step_delay_ms = 0;     // test hook: delay between task steps
  int session_idle_timeout_s = 300;
  int handshake_deadline_s = 10;
  int shutdown_wait_s = 120;
  std::function<int64_t()> now_unix;  // injectable clock (tests); default system UTC
};

// Transport-agnostic protocol server. handle_message consumes one envelope
// JSON document and returns the response envelope JSON. Events (task
// progress, asset changes) are queued per session and drained by the
// transport via poll_events. Thread-safe: transports may call from
// multiple connection threads.
class ProtocolServer {
 public:
  explicit ProtocolServer(ServerConfig cfg = {});
  ~ProtocolServer();
  ProtocolServer(const ProtocolServer&) = delete;
  ProtocolServer& operator=(const ProtocolServer&) = delete;

  // transport: "stdio" | "socket" | "in_process". connection_token is the
  // token presented by the client (required on socket transport when a
  // server token is set; ignored on stdio).
  std::string handle_message(const std::string& envelope_json, const std::string& transport,
                             const std::string& connection_token = "");
  std::vector<std::string> poll_events(const std::string& session_id);

  void set_connection_token(std::string token);
  std::string connection_token() const;

  // Stop accepting work, let executing tasks reach a terminal state
  // (bounded by shutdown_wait_s), persist, stop the worker thread.
  void shutdown();
  // Test hook: stop the worker abruptly without finishing tasks, leaving
  // persisted state exactly as a crashed process would (for recovery tests).
  void simulate_crash();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace wmf::protocol
