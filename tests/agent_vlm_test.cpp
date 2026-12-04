#include <gtest/gtest.h>

#include <httplib.h>

#include <atomic>
#include <functional>
#include <mutex>
#include <thread>

#include "agent/probe.hpp"
#include "agent/prompts.hpp"
#include "agent/tool_caller.hpp"
#include "agent/vlm_client.hpp"

using namespace mcc::agent;
using nlohmann::json;

namespace {

// In-process OpenAI-compatible server for tests (loopback only, test process only).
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
  VlmConfig config(const std::string& model = "test-model") const {
    VlmConfig c;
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

json reply_text(const std::string& text) {
  return {{"choices", {{{"index", 0}, {"message", {{"role", "assistant"}, {"content", text}}}, {"finish_reason", "stop"}}}}};
}

json reply_tool(const std::string& name, const std::string& args_json) {
  json call = {{"id", "call_1"}, {"type", "function"}, {"function", {{"name", name}, {"arguments", args_json}}}};
  return {{"choices", {{{"index", 0}, {"message", {{"role", "assistant"}, {"content", ""}, {"tool_calls", {call}}}}, {"finish_reason", "tool_calls"}}}}};
}

// A loopback port with nothing listening: bind an ephemeral port, read it back, close the socket.
// (httplib::Server keeps its bound socket open if it never listened, so it cannot be used for this.)
int dead_port() {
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

bool has_image(const json& req) {
  for (const auto& m : req["messages"])
    if (m["content"].is_array())
      for (const auto& p : m["content"])
        if (p.value("type", "") == "image_url") return true;
  return false;
}

json mcp_tools() {
  return json::array({{{"name", "place_columns"},
                       {"description", "Place columns."},
                       {"inputSchema",
                        {{"type", "object"},
                         {"properties", {{"columns", {{"type", "array"}, {"minItems", 1}}}}},
                         {"required", {"columns"}},
                         {"additionalProperties", false}}}},
                      {{"name", "get_model_summary"}, {"description", "Summary."}, {"inputSchema", {{"type", "object"}}}}});
}

}  // namespace

TEST(VlmClient, RequestFormat) {
  VlmConfig cfg;
  cfg.model = "m";
  VlmClient c(cfg);
  ChatRequestOptions o;
  o.tools = openai_tools_from_mcp(mcp_tools());
  o.json_mode = true;
  json body = c.build_request({ChatMessage::system("sys"), ChatMessage::user("look", {std::string("\x89PNG", 4)})}, o);
  EXPECT_EQ(body["model"], "m");
  EXPECT_EQ(body["stream"], false);
  EXPECT_EQ(body["think"], false);
  EXPECT_EQ(body["reasoning_effort"], "none");
  EXPECT_EQ(body["messages"][0]["content"], "sys");
  const auto& parts = body["messages"][1]["content"];
  ASSERT_TRUE(parts.is_array());
  EXPECT_EQ(parts[0]["text"], "look");
  EXPECT_EQ(parts[1]["image_url"]["url"].get<std::string>().rfind("data:image/png;base64,", 0), 0u);
  EXPECT_EQ(body["tools"][0]["function"]["name"], "place_columns");
  EXPECT_EQ(body["tools"][0]["function"]["parameters"]["required"][0], "columns");
  EXPECT_EQ(body["response_format"]["type"], "json_object");
  EXPECT_THROW(VlmClient(VlmConfig{.base_url = "https://example.com/v1"}), VlmError);
}

TEST(VlmClient, ParseResponse) {
  auto r = VlmClient::parse_response(reply_text("<think>hmm, columns</think>\n\nC1 is 800x800."));
  EXPECT_EQ(r.content, "C1 is 800x800.");
  EXPECT_EQ(r.reasoning, "hmm, columns");
  auto t = VlmClient::parse_response(reply_tool("place_columns", "{\"columns\": [1]}"));
  ASSERT_EQ(t.tool_calls.size(), 1u);
  EXPECT_EQ(t.tool_calls[0].arguments["columns"][0], 1);
  auto bad = VlmClient::parse_response(reply_tool("place_columns", "{columns: oops"));
  EXPECT_FALSE(bad.tool_calls[0].arguments_valid_json);
  EXPECT_EQ(strip_thinking("<think>never closed"), "");
  EXPECT_EQ(strip_thinking("reasoning...</think>answer"), "answer");
  EXPECT_THROW(VlmClient::parse_response(json{{"error", "x"}}), VlmError);
}

TEST(VlmClient, RoundTripAgainstMock) {
  MockServer srv([](const json& req) { return reply_text("echo:" + req["messages"].back()["content"].get<std::string>()); });
  VlmClient c(srv.config());
  auto r = c.chat({ChatMessage::user("hello")});
  EXPECT_EQ(r.content, "echo:hello");
  EXPECT_EQ(c.list_models(), std::vector<std::string>{"test-model"});
}

TEST(Probe, OfflineEndpoint) {
  VlmConfig cfg;
  cfg.base_url = "http://127.0.0.1:" + std::to_string(dead_port()) + "/v1";
  const auto t0 = std::chrono::steady_clock::now();
  auto r = probe_capabilities(VlmClient(cfg));
  EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(10));  // refused, not timed out
  EXPECT_FALSE(r.reachable);
  EXPECT_FALSE(r.online());
  EXPECT_NE(r.summary().find("offline"), std::string::npos);
}

TEST(Probe, ModelMissing) {
  MockServer srv([](const json&) { return reply_text("READY"); }, {"other-model"});
  auto r = probe_capabilities(VlmClient(srv.config("test-model")));
  EXPECT_TRUE(r.reachable);
  EXPECT_FALSE(r.model_present);
  EXPECT_NE(r.summary().find("ollama pull test-model"), std::string::npos);
}

TEST(Probe, FullCapabilities) {
  MockServer srv([](const json& req) {
    if (req.contains("tools")) return reply_tool("record_value", "{\"value\": 42}");
    if (has_image(req)) return reply_text("Blue.");
    return reply_text("READY");
  });
  auto r = probe_capabilities(VlmClient(srv.config()));
  EXPECT_TRUE(r.online());
  EXPECT_TRUE(r.vision_ok);
  EXPECT_TRUE(r.tools_ok);
  EXPECT_EQ(r.mode, ToolMode::ToolCalling);
  // the vision request really carried the blue-square PNG
  bool sent_image = false;
  for (const auto& q : srv.requests) sent_image = sent_image || has_image(q);
  EXPECT_TRUE(sent_image);
}

TEST(Probe, NoToolCallingFallsBackToJson) {
  MockServer srv([](const json& req) {
    if (req.contains("tools")) return reply_text("I would call record_value(42).");
    if (has_image(req)) return reply_text("It is red.");
    return reply_text("ready");
  });
  auto r = probe_capabilities(VlmClient(srv.config()));
  EXPECT_TRUE(r.online());
  EXPECT_FALSE(r.vision_ok);
  EXPECT_FALSE(r.tools_ok);
  EXPECT_EQ(r.mode, ToolMode::StructuredJson);
  EXPECT_NE(r.summary().find("vision NO"), std::string::npos);
}

TEST(ToolCaller, JsonModeRetriesOnceThenSucceeds) {
  std::atomic<int> n{0};
  MockServer srv([&](const json& req) {
    EXPECT_EQ(req["response_format"]["type"], "json_object");
    return ++n == 1 ? reply_text("Sure! I'll place the columns.")
                    : reply_text("```json\n{\"action\":\"call_tools\",\"calls\":[{\"tool\":\"place_columns\",\"arguments\":{\"columns\":[{\"x\":1}]}}]}\n```");
  });
  VlmClient client(srv.config());
  ToolCaller caller(client, ToolMode::StructuredJson);
  std::vector<ChatMessage> history{ChatMessage::system("s"), ChatMessage::user("place C1")};
  AgentAction a = caller.next(history, mcp_tools());
  ASSERT_EQ(a.kind, AgentAction::Kind::ToolCalls);
  EXPECT_EQ(a.attempts, 2);
  EXPECT_EQ(a.calls[0].name, "place_columns");
  EXPECT_NE(history.back().content.find("not a JSON object"), std::string::npos);  // correction the model saw

  caller.record_results(history, a, {"{\"ok_count\":1}"});
  EXPECT_EQ(history.back().role, "user");
  EXPECT_NE(history.back().content.find("ok_count"), std::string::npos);
}

TEST(ToolCaller, JsonModeFinalAnswer) {
  auto a = ToolCaller::parse_json_reply("{\"action\":\"final\",\"answer\":\"C3 is 800x800 (S-201: 'C3 800x800')\"}");
  EXPECT_EQ(a.kind, AgentAction::Kind::Final);
  EXPECT_THROW(ToolCaller::parse_json_reply("{\"action\":\"call_tools\"}"), std::runtime_error);
}

TEST(ToolCaller, NativeInvalidArgumentsTwiceFails) {
  MockServer srv([](const json&) { return reply_tool("place_columns", "{\"columns\": []}"); });  // violates minItems
  VlmClient client(srv.config());
  ToolCaller caller(client, ToolMode::ToolCalling);
  std::vector<ChatMessage> history{ChatMessage::system("s"), ChatMessage::user("go")};
  AgentAction a = caller.next(history, mcp_tools());
  EXPECT_EQ(a.kind, AgentAction::Kind::Failed);
  EXPECT_EQ(a.attempts, 2);
  EXPECT_NE(a.error.find("at least 1"), std::string::npos) << a.error;
  // the second request carried the error back to the model as a tool result
  ASSERT_EQ(srv.requests.size(), 2u);
  std::string second = srv.requests[1]["messages"].dump();
  EXPECT_NE(second.find("\"role\":\"tool\""), std::string::npos);
  EXPECT_NE(second.find("invalid arguments"), std::string::npos);
}

TEST(ToolCaller, NativeUnknownToolThenFinal) {
  std::atomic<int> n{0};
  MockServer srv([&](const json&) { return ++n == 1 ? reply_tool("make_coffee", "{}") : reply_text("Done."); });
  VlmClient client(srv.config());
  ToolCaller caller(client, ToolMode::ToolCalling);
  std::vector<ChatMessage> history{ChatMessage::system("s"), ChatMessage::user("go")};
  AgentAction a = caller.next(history, mcp_tools());
  EXPECT_EQ(a.kind, AgentAction::Kind::Final);
  EXPECT_EQ(a.text, "Done.");
}

TEST(ToolCaller, TransportErrorsPropagate) {
  VlmConfig cfg;
  cfg.base_url = "http://127.0.0.1:" + std::to_string(dead_port()) + "/v1";
  VlmClient client(cfg);
  ToolCaller caller(client, ToolMode::ToolCalling);
  std::vector<ChatMessage> history{ChatMessage::system("s"), ChatMessage::user("go")};
  EXPECT_THROW(caller.next(history, mcp_tools()), VlmError);
}

TEST(Prompts, RulesLessonsAndJsonMode) {
  PromptContext ctx;
  ctx.purpose = Purpose::Build;
  ctx.lessons = {"Type mark C1 is 800x800 on all levels (project)."};
  ctx.mcp_tools = mcp_tools();
  std::string p = system_prompt(ctx);
  EXPECT_NE(p.find("FIGURED TEXT"), std::string::npos);
  EXPECT_NE(p.find("case-sensitive"), std::string::npos);
  EXPECT_NE(p.find("do not invent a grid"), std::string::npos);
  EXPECT_NE(p.find("C1 is 800x800"), std::string::npos);
  EXPECT_NE(p.find("BUILD"), std::string::npos);
  EXPECT_EQ(p.find("## How to reply"), std::string::npos);  // native mode: no JSON instructions
  ctx.mode = ToolMode::StructuredJson;
  std::string j = system_prompt(ctx);
  EXPECT_NE(j.find("## How to reply"), std::string::npos);
  EXPECT_NE(j.find("place_columns"), std::string::npos);
}
