// wmf-protocol — WEFT MODEL FORGE protocol server (P2-01).
//
// Transports share one wmf::protocol::ProtocolServer, so stdio and local
// socket carry identical semantics (WFM-P2-00 condition 1). The socket
// transport is not trusted by default: per-startup random token, endpoint
// file with owner-only permissions, POSIX socket dir 0700 / Windows pipe
// SDDL owner-only, handshake deadline, stale-endpoint cleanup.
//
// Usage:
//   wmf-protocol --stdio
//   wmf-protocol --socket [--runtime-dir DIR]
//   wmf-protocol --register [--registry-dir DIR]
//   wmf-protocol --discover [--registry-dir DIR] [--client-min V --client-max V]
//   [--step-delay-ms N]  test hook: delay between task steps
#include "wmf/gltf_io.hpp"
#include "wmf/hash.hpp"
#include "wmf/protocol.hpp"
#include "wmf/types.hpp"
#include <nlohmann/json.hpp>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>
#else
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace {
using nlohmann::json;
namespace fs = std::filesystem;
using namespace wmf::protocol;

std::atomic<bool> g_stop{false};

std::string make_token() {
  std::random_device rd;
  std::string seed = std::to_string(rd()) + std::to_string(rd()) + std::to_string(current_pid()) +
                     std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
  return wmf::sha256_hex(seed).substr(0, 32);
}

std::string session_of_response(const std::string& response) {
  json j = json::parse(response, nullptr, false);
  if (j.is_discarded() || !j.is_object()) return {};
  if (j.contains("session_id")) return j.value("session_id", "");
  if (j.contains("result") && j["result"].is_object()) return j["result"].value("session_id", "");
  return {};
}

bool write_line(std::ostream& out, const std::string& line) {
  out << line << "\n";
  out.flush();
  return bool(out);
}

// ---------------- stdio transport ----------------
int run_stdio(ProtocolServer& server) {
  std::string line;
  std::string session_id;
  while (!g_stop && std::getline(std::cin, line)) {
    if (line.empty()) continue;
    std::string response = server.handle_message(line, "stdio");
    if (!write_line(std::cout, response)) break;
    std::string sid = session_of_response(response);
    if (!sid.empty()) session_id = sid;
    if (!session_id.empty())
      for (const auto& ev : server.poll_events(session_id))
        if (!write_line(std::cout, ev)) break;
  }
  server.shutdown();
  return 0;
}

// ---------------- socket transport (POSIX) ----------------
#ifndef _WIN32
bool send_all(int fd, const std::string& data) {
  size_t off = 0;
  while (off < data.size()) {
    ssize_t n = ::send(fd, data.data() + off, data.size() - off, MSG_NOSIGNAL);
    if (n <= 0) return false;
    off += size_t(n);
  }
  return true;
}

void connection_thread(ProtocolServer& server, int fd, int handshake_deadline_s) {
  std::string buffer;
  std::string session_id;
  auto start = std::chrono::steady_clock::now();
  bool handshaken = false;
  while (!g_stop) {
    pollfd pfd{fd, POLLIN, 0};
    int timeout_ms = handshaken ? 100 : 200;
    int pr = ::poll(&pfd, 1, timeout_ms);
    if (pr < 0) break;
    if (!handshaken && std::chrono::steady_clock::now() - start > std::chrono::seconds(handshake_deadline_s)) break;
    if (pr > 0 && (pfd.revents & POLLIN)) {
      char chunk[16384];
      ssize_t n = ::recv(fd, chunk, sizeof(chunk), 0);
      if (n <= 0) break;
      buffer.append(chunk, size_t(n));
      size_t pos;
      while ((pos = buffer.find('\n')) != std::string::npos) {
        std::string line = buffer.substr(0, pos);
        buffer.erase(0, pos + 1);
        if (line.empty()) continue;
        std::string response = server.handle_message(line, "socket");
        if (!send_all(fd, response + "\n")) goto done;
        std::string sid = session_of_response(response);
        if (!sid.empty()) { session_id = sid; handshaken = true; }
      }
    }
    if (!session_id.empty())
      for (const auto& ev : server.poll_events(session_id))
        if (!send_all(fd, ev + "\n")) goto done;
  }
done:
  ::close(fd);
}

int run_socket(ProtocolServer& server, const std::string& runtime_dir, int handshake_deadline_s) {
  std::error_code ec;
  fs::create_directories(runtime_dir, ec);
  ::chmod(runtime_dir.c_str(), 0700);
  discover_endpoints(runtime_dir, true);  // stale cleanup on startup
  std::string token = make_token();
  server.set_connection_token(token);
  std::string sock_path = runtime_dir + "/wmf-" + std::to_string(current_pid()) + ".sock";
  ::unlink(sock_path.c_str());
  int listener = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (listener < 0) { std::perror("socket"); return 1; }
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  if (sock_path.size() >= sizeof(addr.sun_path)) { std::fprintf(stderr, "socket path too long\n"); return 1; }
  std::strncpy(addr.sun_path, sock_path.c_str(), sizeof(addr.sun_path) - 1);
  if (::bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) { std::perror("bind"); return 1; }
  ::chmod(sock_path.c_str(), 0600);
  if (::listen(listener, 16) != 0) { std::perror("listen"); return 1; }
  std::string endpoint_file = runtime_dir + "/endpoint-" + std::to_string(current_pid()) + ".json";
  {
    json ep = {{"endpoint", sock_path}, {"transport", "socket"}, {"pid", current_pid()}, {"token", token},
               {"protocol_min", kProtocolMinVersion}, {"protocol_max", kProtocolMaxVersion}};
    std::string tmp = endpoint_file + ".tmp";
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    f << ep.dump(2);
    f.flush();
    f.close();
    ::chmod(tmp.c_str(), 0600);
    fs::rename(tmp, endpoint_file, ec);
  }
  std::cout << json{{"endpoint", sock_path}, {"token", token}, {"pid", current_pid()}}.dump() << "\n";
  std::cout.flush();
  while (!g_stop) {
    pollfd pfd{listener, POLLIN, 0};
    int pr = ::poll(&pfd, 1, 200);
    if (pr <= 0) continue;
    int fd = ::accept(listener, nullptr, nullptr);
    if (fd < 0) continue;
    std::thread(connection_thread, std::ref(server), fd, handshake_deadline_s).detach();
  }
  ::close(listener);
  ::unlink(sock_path.c_str());
  fs::remove(endpoint_file, ec);
  server.shutdown();
  return 0;
}
#else
// ---------------- socket transport (Windows named pipe) ----------------
bool pipe_write_all(HANDLE h, const std::string& data) {
  DWORD written = 0;
  return WriteFile(h, data.data(), DWORD(data.size()), &written, nullptr) && written == data.size();
}

void pipe_connection_thread(ProtocolServer& server, HANDLE pipe, int handshake_deadline_s) {
  std::string buffer;
  std::string session_id;
  auto start = std::chrono::steady_clock::now();
  bool handshaken = false;
  char chunk[16384];
  while (!g_stop) {
    DWORD available = 0;
    if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) break;
    if (!handshaken && std::chrono::steady_clock::now() - start > std::chrono::seconds(handshake_deadline_s)) break;
    if (available > 0) {
      DWORD read = 0;
      if (!ReadFile(pipe, chunk, sizeof(chunk), &read, nullptr) || read == 0) break;
      buffer.append(chunk, read);
      size_t pos;
      while ((pos = buffer.find('\n')) != std::string::npos) {
        std::string line = buffer.substr(0, pos);
        buffer.erase(0, pos + 1);
        if (line.empty()) continue;
        std::string response = server.handle_message(line, "socket");
        if (!pipe_write_all(pipe, response + "\n")) goto done;
        std::string sid = session_of_response(response);
        if (!sid.empty()) { session_id = sid; handshaken = true; }
      }
    } else {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (!session_id.empty())
      for (const auto& ev : server.poll_events(session_id))
        if (!pipe_write_all(pipe, ev + "\n")) goto done;
  }
done:
  FlushFileBuffers(pipe);
  DisconnectNamedPipe(pipe);
  CloseHandle(pipe);
}

int run_socket(ProtocolServer& server, const std::string& runtime_dir, int handshake_deadline_s) {
  std::error_code ec;
  fs::create_directories(runtime_dir, ec);
  discover_endpoints(runtime_dir, true);
  std::string token = make_token();
  server.set_connection_token(token);
  std::string pipe_name = "\\\\.\\pipe\\weft-model-forge-" + std::to_string(current_pid());
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  PSECURITY_DESCRIPTOR sd = nullptr;
  // Owner-only access (D:P(A;;GA;;;OW)): the pipe is not world-accessible.
  if (ConvertStringSecurityDescriptorToSecurityDescriptorA("D:P(A;;GA;;;OW)", SDDL_REVISION_1, &sd, nullptr))
    sa.lpSecurityDescriptor = sd;
  auto make_pipe = [&]() -> HANDLE {
    return CreateNamedPipeA(pipe_name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                            PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, &sa);
  };
  // Create the first pipe instance before announcing the endpoint so a
  // client that connects immediately never races instance creation.
  HANDLE pipe = make_pipe();
  if (pipe == INVALID_HANDLE_VALUE) {
    std::fprintf(stderr, "CreateNamedPipe failed: %lu\n", GetLastError());
    if (sd) LocalFree(sd);
    return 1;
  }
  std::string endpoint_file = runtime_dir + "/endpoint-" + std::to_string(current_pid()) + ".json";
  {
    json ep = {{"endpoint", pipe_name}, {"transport", "socket"}, {"pid", current_pid()}, {"token", token},
               {"protocol_min", kProtocolMinVersion}, {"protocol_max", kProtocolMaxVersion}};
    std::string tmp = endpoint_file + ".tmp";
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    f << ep.dump(2);
    f.flush();
    f.close();
    fs::rename(tmp, endpoint_file, ec);
  }
  std::cout << json{{"endpoint", pipe_name}, {"token", token}, {"pid", current_pid()}}.dump() << "\n";
  std::cout.flush();
  while (!g_stop) {
    BOOL connected = ConnectNamedPipe(pipe, nullptr) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
    if (!connected) {
      CloseHandle(pipe);
      pipe = make_pipe();
      if (pipe == INVALID_HANDLE_VALUE) break;
      continue;
    }
    std::thread(pipe_connection_thread, std::ref(server), pipe, handshake_deadline_s).detach();
    pipe = make_pipe();
    if (pipe == INVALID_HANDLE_VALUE) break;
  }
  if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
  if (sd) LocalFree(sd);
  fs::remove(endpoint_file, ec);
  server.shutdown();
  return 0;
}
#endif

json registration_entry(const std::string& exe_path) {
  json caps = json::array();
  for (const auto& c : server_capabilities()) caps.push_back(capability_string(c));
  return {{"registration_version", "1.0.0"},
          {"lab_id", kLabId},
          {"name", "WEFT MODEL FORGE"},
          {"version", "0.1.0"},
          {"entrypoint",
           {{"protocol_executable", exe_path},
            {"stdio_args", json::array({"--stdio"})},
            {"socket_args", json::array({"--socket"})}}},
          {"transports", json::array({"stdio", "socket"})},
          {"protocol_min", kProtocolMinVersion},
          {"protocol_max", kProtocolMaxVersion},
          {"capabilities", caps},
          {"asset_formats", json::array({"glb"})},
          {"asset_exchange_version", "1.0.0"},
          {"knowledge_version", wmf::kKnowledgeVersion},
          {"vrules_version", wmf::kValidationRulesVersion},
          {"tolerance_version", wmf::kToleranceVersion},
          {"install_path", fs::path(exe_path).parent_path().generic_string()}};
}

}  // namespace

int main(int argc, char** argv) {
  std::string mode;
  std::string runtime_dir = default_runtime_dir();
  std::string registry_dir = default_registry_dir();
  std::string client_min = kProtocolMinVersion, client_max = kProtocolMaxVersion;
  int step_delay_ms = 0;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&](std::string& dst) { if (i + 1 < argc) dst = argv[++i]; };
    if (a == "--stdio") mode = "stdio";
    else if (a == "--socket") mode = "socket";
    else if (a == "--register") mode = "register";
    else if (a == "--discover") mode = "discover";
    else if (a == "--runtime-dir") next(runtime_dir);
    else if (a == "--registry-dir") next(registry_dir);
    else if (a == "--client-min") next(client_min);
    else if (a == "--client-max") next(client_max);
    else if (a == "--step-delay-ms") { std::string v; next(v); step_delay_ms = std::stoi(v); }
    else { std::fprintf(stderr, "unknown argument: %s\n", a.c_str()); return 2; }
  }
  if (mode.empty()) {
    std::fprintf(stderr, "usage: wmf-protocol --stdio|--socket|--register|--discover [options]\n");
    return 2;
  }
  if (mode == "register") {
    std::error_code ec;
    std::string exe = fs::canonical(fs::path(argv[0]), ec).generic_string();
    if (ec) exe = fs::absolute(fs::path(argv[0]), ec).generic_string();
    std::string error;
    if (!write_registration(registry_dir, registration_entry(exe).dump(), &error)) {
      std::cout << json{{"registered", false}, {"error", error}}.dump() << "\n";
      return 1;
    }
    std::cout << json{{"registered", true}, {"lab_id", kLabId}, {"registry_dir", registry_dir}}.dump() << "\n";
    return 0;
  }
  if (mode == "discover") {
    json out = json::array();
    for (const auto& e : discover_labs(registry_dir, client_min, client_max))
      out.push_back({{"lab_id", e.lab_id}, {"state", e.state}, {"reason", e.reason}});
    std::cout << out.dump(2) << "\n";
    return 0;
  }
  ServerConfig cfg;
  cfg.registry_dir = registry_dir;
  cfg.step_delay_ms = step_delay_ms;
  ProtocolServer server(cfg);
  if (mode == "stdio") return run_stdio(server);
  return run_socket(server, runtime_dir, cfg.handshake_deadline_s);
}
