#include "mcp/pipe_server.hpp"

#include <windows.h>
#include <sddl.h>

#include <format>
#include <vector>

#include <spdlog/spdlog.h>

namespace mcc::mcp {

namespace {

constexpr DWORD kBufSize = 64 * 1024;

std::string last_error(const char* what) {
  return std::format("{} failed (Win32 error {})", what, GetLastError());
}

// "D:P(A;;GA;;;<current user SID>)(A;;GA;;;SY)": protected DACL, current user + SYSTEM only.
void* make_owner_only_sd(std::string* error) {
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
    *error = last_error("OpenProcessToken");
    return nullptr;
  }
  DWORD len = 0;
  GetTokenInformation(token, TokenUser, nullptr, 0, &len);
  std::vector<BYTE> buf(len);
  if (!GetTokenInformation(token, TokenUser, buf.data(), len, &len)) {
    *error = last_error("GetTokenInformation");
    CloseHandle(token);
    return nullptr;
  }
  CloseHandle(token);
  LPWSTR sid = nullptr;
  if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buf.data())->User.Sid, &sid)) {
    *error = last_error("ConvertSidToStringSid");
    return nullptr;
  }
  std::wstring sddl = std::wstring(L"D:P(A;;GA;;;") + sid + L")(A;;GA;;;SY)";
  LocalFree(sid);
  PSECURITY_DESCRIPTOR sd = nullptr;
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
    *error = last_error("ConvertStringSecurityDescriptorToSecurityDescriptor");
    return nullptr;
  }
  return sd;
}

HANDLE create_instance(const std::wstring& name, void* sd, bool first) {
  SECURITY_ATTRIBUTES sa{sizeof sa, sd, FALSE};
  DWORD open_mode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0);
  return CreateNamedPipeW(name.c_str(), open_mode, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                          PIPE_UNLIMITED_INSTANCES, kBufSize, kBufSize, 0, &sa);
}

// Waits for an overlapped operation or the stop event. Returns false when stopping or on error.
bool wait_io(HANDLE h, OVERLAPPED& ov, HANDLE stop, DWORD& transferred) {
  HANDLE evs[2] = {ov.hEvent, stop};
  DWORD w = WaitForMultipleObjects(2, evs, FALSE, INFINITE);
  if (w != WAIT_OBJECT_0) {
    CancelIoEx(h, &ov);
    GetOverlappedResult(h, &ov, &transferred, TRUE);
    return false;
  }
  return GetOverlappedResult(h, &ov, &transferred, FALSE) != 0;
}

bool write_all(HANDLE h, const std::string& data, HANDLE stop) {
  OVERLAPPED ov{};
  ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  std::size_t off = 0;
  bool ok = true;
  while (ok && off < data.size()) {
    ResetEvent(ov.hEvent);
    DWORD n = 0;
    if (!WriteFile(h, data.data() + off, DWORD(data.size() - off), nullptr, &ov) && GetLastError() != ERROR_IO_PENDING) {
      ok = false;
      break;
    }
    ok = wait_io(h, ov, stop, n);
    off += n;
  }
  CloseHandle(ov.hEvent);
  return ok;
}

}  // namespace

PipeServer::PipeServer(std::wstring pipe_name, McpServer& server) : name_(std::move(pipe_name)), server_(server) {}

PipeServer::~PipeServer() { stop(); }

bool PipeServer::start(std::string* error) {
  if (running_) return true;
  std::string err;
  security_descriptor_ = make_owner_only_sd(&err);
  if (!security_descriptor_) {
    if (error) *error = err;
    return false;
  }
  HANDLE first = create_instance(name_, security_descriptor_, true);
  if (first == INVALID_HANDLE_VALUE) {
    if (error)
      *error = GetLastError() == ERROR_ACCESS_DENIED
                   ? "the MCP pipe is already in use (is another MCC BIM Studio running?)"
                   : last_error("CreateNamedPipe");
    LocalFree(security_descriptor_);
    security_descriptor_ = nullptr;
    return false;
  }
  stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  running_ = true;
  acceptor_ = std::thread([this, first] { accept_loop(first); });
  return true;
}

void PipeServer::stop() {
  if (!running_.exchange(false)) return;
  SetEvent(static_cast<HANDLE>(stop_event_));
  if (acceptor_.joinable()) acceptor_.join();
  std::list<std::thread> threads;
  {
    std::lock_guard lk(threads_mu_);
    threads.swap(client_threads_);
  }
  for (auto& t : threads)
    if (t.joinable()) t.join();
  CloseHandle(static_cast<HANDLE>(stop_event_));
  stop_event_ = nullptr;
  LocalFree(security_descriptor_);
  security_descriptor_ = nullptr;
}

void PipeServer::accept_loop(void* first_instance) {
  HANDLE stop = static_cast<HANDLE>(stop_event_);
  HANDLE pipe = static_cast<HANDLE>(first_instance);
  while (running_) {
    if (pipe == INVALID_HANDLE_VALUE) {
      pipe = create_instance(name_, security_descriptor_, false);
      if (pipe == INVALID_HANDLE_VALUE) {
        spdlog::error("MCP pipe: {}", last_error("CreateNamedPipe"));
        WaitForSingleObject(stop, 1000);
        continue;
      }
    }
    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool connected = ConnectNamedPipe(pipe, &ov) != 0;
    DWORD err = GetLastError();
    if (!connected) {
      if (err == ERROR_PIPE_CONNECTED) connected = true;
      else if (err == ERROR_IO_PENDING) {
        DWORD n;
        connected = wait_io(pipe, ov, stop, n);
      }
    }
    CloseHandle(ov.hEvent);
    if (!connected) {
      CloseHandle(pipe);
      pipe = INVALID_HANDLE_VALUE;
      continue;
    }
    std::lock_guard lk(threads_mu_);
    client_threads_.emplace_back([this, pipe] { client_loop(pipe); });
    pipe = INVALID_HANDLE_VALUE;
  }
  if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
}

void PipeServer::client_loop(void* pipe_handle) {
  HANDLE pipe = static_cast<HANDLE>(pipe_handle);
  HANDLE stop = static_cast<HANDLE>(stop_event_);
  ++clients_;
  spdlog::info("MCP client connected ({} active)", clients_.load());
  std::string pending;
  std::vector<char> buf(kBufSize);
  OVERLAPPED ov{};
  ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  while (running_) {
    ResetEvent(ov.hEvent);
    DWORD n = 0;
    if (!ReadFile(pipe, buf.data(), DWORD(buf.size()), nullptr, &ov) && GetLastError() != ERROR_IO_PENDING) break;
    if (!wait_io(pipe, ov, stop, n) || n == 0) break;
    pending.append(buf.data(), n);
    std::size_t nl;
    bool alive = true;
    while (alive && (nl = pending.find('\n')) != std::string::npos) {
      std::string line = pending.substr(0, nl);
      pending.erase(0, nl + 1);
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.find_first_not_of(" \t") == std::string::npos) continue;
      if (auto reply = server_.handle_line(line)) alive = write_all(pipe, *reply + "\n", stop);
    }
    if (!alive) break;
  }
  CloseHandle(ov.hEvent);
  FlushFileBuffers(pipe);
  DisconnectNamedPipe(pipe);
  CloseHandle(pipe);
  --clients_;
  spdlog::info("MCP client disconnected ({} active)", clients_.load());
}

}  // namespace mcc::mcp
