#pragma once
// Windows named-pipe transport for the MCP server: newline-delimited JSON-RPC, one thread per client.
// The pipe ACL grants access only to the current user (and SYSTEM); remote clients are rejected.
// No network sockets are opened.
#include <atomic>
#include <list>
#include <mutex>
#include <string>
#include <thread>

#include "mcp/server.hpp"

namespace mcc::mcp {

inline constexpr const wchar_t* kDefaultPipeName = L"\\\\.\\pipe\\mcc-bim-studio-mcp";

class PipeServer {
 public:
  PipeServer(std::wstring pipe_name, McpServer& server);
  ~PipeServer();
  PipeServer(const PipeServer&) = delete;
  PipeServer& operator=(const PipeServer&) = delete;

  // Creates the first pipe instance (fails if another process already owns the name) and starts accepting.
  bool start(std::string* error);
  void stop();
  int client_count() const { return clients_.load(); }
  const std::wstring& name() const { return name_; }

 private:
  void accept_loop(void* first_instance);
  void client_loop(void* pipe);

  std::wstring name_;
  McpServer& server_;
  void* stop_event_ = nullptr;
  void* security_descriptor_ = nullptr;
  std::thread acceptor_;
  std::mutex threads_mu_;
  std::list<std::thread> client_threads_;
  std::atomic<int> clients_{0};
  std::atomic<bool> running_{false};
};

}  // namespace mcc::mcp
