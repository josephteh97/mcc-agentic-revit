#include "agent/vlm_client.hpp"

#include <httplib.h>

#include <cctype>
#include <format>
#include <thread>

#include "mcp/base64.hpp"

namespace mcc::agent {

using nlohmann::json;

VlmConfig VlmConfig::from_json(const json& j) {
  VlmConfig c;
  if (!j.is_object()) return c;
  c.base_url = j.value("base_url", c.base_url);
  c.model = j.value("model", c.model);
  c.api_key = j.value("api_key", c.api_key);
  c.timeout = std::chrono::seconds(j.value("timeout_s", int(c.timeout.count())));
  c.temperature = j.value("temperature", c.temperature);
  c.think = j.value("think", c.think);
  c.num_ctx = j.value("num_ctx", c.num_ctx);
  return c;
}

std::string strip_thinking(const std::string& text) {
  std::string out = text;
  for (;;) {
    auto b = out.find("<think>");
    if (b == std::string::npos) break;
    auto e = out.find("</think>", b);
    if (e == std::string::npos) {
      out.erase(b);  // unterminated: drop the rest
      break;
    }
    out.erase(b, e + 8 - b);
  }
  // a closing tag without an opening one (server stripped the opener)
  if (auto e = out.find("</think>"); e != std::string::npos) out.erase(0, e + 8);
  auto first = out.find_first_not_of(" \t\r\n");
  if (first == std::string::npos) return {};
  auto last = out.find_last_not_of(" \t\r\n");
  return out.substr(first, last - first + 1);
}

json openai_tools_from_mcp(const json& mcp_tools) {
  json out = json::array();
  for (const auto& t : mcp_tools)
    out.push_back({{"type", "function"},
                   {"function", {{"name", t.at("name")}, {"description", t.value("description", "")}, {"parameters", t.value("inputSchema", json{{"type", "object"}})}}}});
  return out;
}

VlmClient::VlmClient(VlmConfig cfg) : cfg_(std::move(cfg)) {
  const std::string& u = cfg_.base_url;
  auto scheme_end = u.find("://");
  if (scheme_end == std::string::npos) throw VlmError(VlmError::Kind::Protocol, "base_url must start with http://");
  auto path_start = u.find('/', scheme_end + 3);
  endpoint_.scheme_host_port = u.substr(0, path_start);
  // "localhost" can resolve to ::1 first, while Ollama listens on 127.0.0.1 only.
  if (auto h = endpoint_.scheme_host_port.find("://localhost"); h != std::string::npos)
    endpoint_.scheme_host_port.replace(h + 3, 9, "127.0.0.1");
  endpoint_.path_prefix = path_start == std::string::npos ? "" : u.substr(path_start);
  while (!endpoint_.path_prefix.empty() && endpoint_.path_prefix.back() == '/') endpoint_.path_prefix.pop_back();
}

json VlmClient::build_request(const std::vector<ChatMessage>& messages, const ChatRequestOptions& opts) const {
  json msgs = json::array();
  for (const auto& m : messages) {
    json j = {{"role", m.role}};
    if (!m.images_png.empty()) {
      json parts = json::array();
      if (!m.content.empty()) parts.push_back({{"type", "text"}, {"text", m.content}});
      for (const auto& png : m.images_png)
        parts.push_back({{"type", "image_url"}, {"image_url", {{"url", "data:image/png;base64," + mcp::base64_encode(png)}}}});
      j["content"] = parts;
    } else {
      j["content"] = m.content;
    }
    if (!m.tool_calls.empty()) {
      json calls = json::array();
      for (const auto& c : m.tool_calls)
        calls.push_back({{"id", c.id},
                         {"type", "function"},
                         {"function", {{"name", c.name}, {"arguments", c.arguments_valid_json ? c.arguments.dump() : c.arguments_raw}}}});
      j["tool_calls"] = calls;
    }
    if (m.role == "tool") {
      j["tool_call_id"] = m.tool_call_id;
      if (!m.name.empty()) j["name"] = m.name;
    }
    msgs.push_back(std::move(j));
  }
  json body = {{"model", cfg_.request_model()}, {"messages", msgs}, {"stream", false}, {"temperature", cfg_.temperature}};
  // Thinking models otherwise spend the token budget on hidden reasoning. Servers with an API key
  // (hosted SEA-LION, vLLM) switch it through the chat template. Ollama's /v1 endpoint ignores
  // "think": false but honours reasoning_effort "none" (measured: 0.4 s vs 13 s for one word).
  if (!cfg_.api_key.empty()) {
    body["chat_template_kwargs"] = {{"enable_thinking", cfg_.think}};
  } else if (!cfg_.think) {
    body["reasoning_effort"] = "none";
    body["think"] = false;
  }
  if (!opts.tools.empty()) body["tools"] = opts.tools;
  if (opts.json_mode) body["response_format"] = {{"type", "json_object"}};
  if (opts.max_tokens) body["max_tokens"] = *opts.max_tokens;
  return body;
}

ChatResponse VlmClient::parse_response(const json& body) {
  if (!body.contains("choices") || !body["choices"].is_array() || body["choices"].empty())
    throw VlmError(VlmError::Kind::Protocol, "response has no choices: " + body.dump().substr(0, 300));
  const json& choice = body["choices"][0];
  const json& msg = choice.value("message", json::object());
  ChatResponse r;
  std::string content = msg.contains("content") && msg["content"].is_string() ? msg["content"].get<std::string>() : "";
  auto open = content.find("<think>");
  auto close = content.find("</think>");
  if (open != std::string::npos && close != std::string::npos && close > open) r.reasoning = content.substr(open + 7, close - open - 7);
  r.content = strip_thinking(content);
  for (const char* key : {"reasoning", "reasoning_content"})  // the field name depends on the server
    if (msg.contains(key) && msg[key].is_string()) r.reasoning = msg[key];
  r.finish_reason = choice.value("finish_reason", "");
  r.usage = body.value("usage", json::object());
  if (msg.contains("tool_calls") && msg["tool_calls"].is_array()) {
    int n = 0;
    for (const auto& tc : msg["tool_calls"]) {
      ToolCall c;
      c.id = tc.value("id", std::format("call_{}", n++));
      const json& fn = tc.value("function", json::object());
      c.name = fn.value("name", "");
      const json& args = fn.contains("arguments") ? fn["arguments"] : json::object();
      if (args.is_string()) {
        c.arguments_raw = args.get<std::string>();
        json parsed = json::parse(c.arguments_raw.empty() ? std::string("{}") : c.arguments_raw, nullptr, false);
        c.arguments_valid_json = !parsed.is_discarded();
        c.arguments = c.arguments_valid_json ? parsed : json::object();
      } else {
        c.arguments = args;
        c.arguments_raw = args.dump();
      }
      r.tool_calls.push_back(std::move(c));
    }
  }
  return r;
}

namespace {

httplib::Headers headers_for(const VlmConfig& cfg) {
  httplib::Headers h;
  if (!cfg.api_key.empty()) h.emplace("Authorization", "Bearer " + cfg.api_key);
  return h;
}

void check(const httplib::Result& res, const std::string& what) {
  if (!res) {
    auto err = res.error();
    if (err == httplib::Error::Read || err == httplib::Error::Write)
      throw VlmError(VlmError::Kind::Timeout, std::format("{}: no response in time ({})", what, httplib::to_string(err)));
    throw VlmError(VlmError::Kind::Unreachable, std::format("{}: {}", what, httplib::to_string(err)));
  }
  if (res->status < 200 || res->status >= 300)
    throw VlmError(VlmError::Kind::Http, std::format("{}: HTTP {} {}", what, res->status, res->body.substr(0, 400)));
}

}  // namespace

ChatResponse VlmClient::chat(const std::vector<ChatMessage>& messages, const ChatRequestOptions& opts) const {
  httplib::Client cli(endpoint_.scheme_host_port);
  cli.set_connection_timeout(std::chrono::seconds(5));
  cli.set_read_timeout(cfg_.timeout);
  cli.set_write_timeout(std::chrono::seconds(60));
  const auto t0 = std::chrono::steady_clock::now();
  const std::string body_text = build_request(messages, opts).dump();
  auto post = [&] { return cli.Post(endpoint_.path_prefix + "/chat/completions", headers_for(cfg_), body_text, "application/json"); };
  auto res = post();
  // The hosted API allows a few requests per minute: wait for the next slot instead of failing the build.
  for (int i = 0; i < 6 && res && res->status == 429; ++i) {
    std::this_thread::sleep_for(cfg_.rate_limit_wait);
    res = post();
  }
  check(res, "chat/completions");
  json body = json::parse(res->body, nullptr, false);
  if (body.is_discarded()) throw VlmError(VlmError::Kind::Protocol, "chat/completions returned invalid JSON");
  ChatResponse r = parse_response(body);
  r.latency = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0);
  return r;
}

std::vector<std::vector<float>> VlmClient::embed(const std::vector<std::string>& texts, const std::string& model) const {
  httplib::Client cli(endpoint_.scheme_host_port);
  cli.set_connection_timeout(std::chrono::seconds(5));
  cli.set_read_timeout(std::chrono::seconds(120));
  json body = {{"model", model}, {"input", texts}};
  auto res = cli.Post(endpoint_.path_prefix + "/embeddings", headers_for(cfg_), body.dump(), "application/json");
  check(res, "embeddings");
  json j = json::parse(res->body, nullptr, false);
  if (j.is_discarded() || !j.contains("data")) throw VlmError(VlmError::Kind::Protocol, "embeddings: unexpected response");
  std::vector<std::vector<float>> out(texts.size());
  for (const auto& d : j["data"]) {
    std::size_t i = d.value("index", std::size_t(0));
    if (i < out.size()) out[i] = d.at("embedding").get<std::vector<float>>();
  }
  return out;
}

std::vector<std::string> VlmClient::list_models() const {
  httplib::Client cli(endpoint_.scheme_host_port);
  cli.set_connection_timeout(std::chrono::seconds(5));
  cli.set_read_timeout(std::chrono::seconds(20));
  auto res = cli.Get(endpoint_.path_prefix + "/models", headers_for(cfg_));
  check(res, "models");
  json body = json::parse(res->body, nullptr, false);
  std::vector<std::string> ids;
  if (!body.is_discarded() && body.contains("data"))
    for (const auto& m : body["data"]) ids.push_back(m.value("id", ""));
  return ids;
}

std::string VlmClient::context_variant_name(const std::string& model, int num_ctx) {
  std::string n = "mcc/";
  for (char c : model) {
    unsigned char u = static_cast<unsigned char>(c);
    n += (c == '/' || c == ':') ? '-' : (std::isalnum(u) || c == '-' || c == '_' || c == '.') ? char(std::tolower(u)) : '-';
  }
  return n + std::format("-ctx{}k", num_ctx / 1024);
}

std::string VlmClient::ensure_context_variant() const {
  if (cfg_.num_ctx <= 0) return cfg_.model;
  const std::string name = context_variant_name(cfg_.model, cfg_.num_ctx);
  httplib::Client cli(endpoint_.scheme_host_port);  // Ollama's native API sits beside /v1
  cli.set_connection_timeout(std::chrono::seconds(5));
  cli.set_read_timeout(std::chrono::seconds(120));
  auto show = cli.Post("/api/show", headers_for(cfg_), json{{"model", name}}.dump(), "application/json");
  if (!show) check(show, "api/show");  // unreachable; 404 just means "not created yet"
  if (show->status == 200) return name;
  json body = {{"model", name}, {"from", cfg_.model}, {"parameters", {{"num_ctx", cfg_.num_ctx}}}, {"stream", false}};
  auto res = cli.Post("/api/create", headers_for(cfg_), body.dump(), "application/json");
  check(res, "api/create");
  return name;
}

}  // namespace mcc::agent
