#pragma once
// Test helpers: an in-process OpenAI-compatible server (loopback, test process only) and reply builders.
#include <httplib.h>

#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "agent/vlm_client.hpp"

namespace mcc_test {

using nlohmann::json;

class MockServer {
 public:
  using Handler = std::function<json(const json& request)>;
  explicit MockServer(Handler h, std::vector<std::string> models = {"test-model"}) : handler_(std::move(h)), models_(std::move(models)) {
    srv_.Get("/v1/models", [this](const httplib::Request&, httplib::Response& res) {
      json data = json::array();
      for (const auto& m : models_) data.push_back({{"id", m}, {"object", "model"}});
      res.set_content(json{{"object", "list"}, {"data", data}}.dump(), "application/json");
    });
    srv_.Post("/v1/chat/completions", [this](const httplib::Request& req, httplib::Response& res) {
      json body = json::parse(req.body);
      {
        std::lock_guard lk(mu_);
        requests.push_back(body);
      }
      res.set_content(handler_(body).dump(), "application/json");
    });
    port_ = srv_.bind_to_any_port("127.0.0.1");
    thread_ = std::thread([this] { srv_.listen_after_bind(); });
    srv_.wait_until_ready();
  }
  ~MockServer() {
    srv_.stop();
    thread_.join();
  }
  mcc::agent::VlmConfig config(const std::string& model = "test-model") const {
    mcc::agent::VlmConfig c;
    c.base_url = "http://127.0.0.1:" + std::to_string(port_) + "/v1";
    c.model = model;
    c.timeout = std::chrono::seconds(10);
    return c;
  }
  std::vector<json> requests;

 private:
  httplib::Server srv_;
  Handler handler_;
  std::vector<std::string> models_;
  int port_ = 0;
  std::thread thread_;
  std::mutex mu_;
};

inline json reply_text(const std::string& text) {
  return {{"choices", {{{"index", 0}, {"message", {{"role", "assistant"}, {"content", text}}}, {"finish_reason", "stop"}}}}};
}

inline json reply_tool(const std::string& name, const std::string& args_json) {
  json call = {{"id", "call_1"}, {"type", "function"}, {"function", {{"name", name}, {"arguments", args_json}}}};
  return {{"choices", {{{"index", 0}, {"message", {{"role", "assistant"}, {"content", ""}, {"tool_calls", {call}}}}, {"finish_reason", "tool_calls"}}}}};
}

// A loopback port with nothing listening: bind an ephemeral port, read it back, close the socket.
// (httplib::Server keeps its bound socket open if it never listened, so it cannot be used for this.)
inline int dead_port() {
  WSADATA wsa;
  WSAStartup(MAKEWORD(2, 2), &wsa);
  SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
  int len = sizeof addr;
  getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len);
  closesocket(s);
  return ntohs(addr.sin_port);
}

inline bool has_image(const json& req) {
  for (const auto& m : req["messages"])
    if (m["content"].is_array())
      for (const auto& p : m["content"])
        if (p.value("type", "") == "image_url") return true;
  return false;
}

// Text of the first user message (the task) and the role of the last message in a request.
inline std::string first_user_text(const json& req) {
  for (const auto& m : req["messages"])
    if (m.value("role", "") == "user") return m["content"].is_string() ? m["content"].get<std::string>() : m["content"].dump();
  return {};
}
inline std::string last_role(const json& req) { return req["messages"].back().value("role", ""); }

}  // namespace mcc_test
