#include "mcp/server.hpp"

#include <format>

#include "mcp/base64.hpp"
#include "mcp/json_schema.hpp"

namespace mcc::mcp {

using nlohmann::json;

namespace {
constexpr int kParseError = -32700, kInvalidRequest = -32600, kMethodNotFound = -32601, kInvalidParams = -32602,
              kInternalError = -32603;

json tool_error_result(const std::string& msg) {
  return {{"content", json::array({{{"type", "text"}, {"text", msg}}})}, {"isError", true}};
}
}  // namespace

json jsonrpc_error(const json& id, int code, const std::string& message) {
  return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}

McpServer::McpServer(std::string name, std::string version, Dispatcher* dispatcher)
    : name_(std::move(name)), version_(std::move(version)), dispatcher_(dispatcher) {}

void McpServer::add_tool(ToolSpec spec) {
  if (!spec.input_schema.is_object()) spec.input_schema = {{"type", "object"}};
  if (!spec.input_schema.contains("type")) spec.input_schema["type"] = "object";
  std::string name = spec.name;
  tools_[name] = std::move(spec);
}

json McpServer::tool_list() const {
  json arr = json::array();
  for (const auto& [name, t] : tools_)
    arr.push_back({{"name", name}, {"description", t.description}, {"inputSchema", t.input_schema}});
  return arr;
}

json McpServer::run_tool(const std::string& name, const json& args_in) {
  const ToolSpec& t = tools_.at(name);
  json args = args_in.is_null() ? json::object() : args_in;
  if (auto err = validate_schema(t.input_schema, args)) return tool_error_result("invalid arguments: " + *err);
  auto invoke = [&]() -> json {
    try {
      ToolOutput out = t.handler(args);
      json content = json::array({{{"type", "text"}, {"text", out.data.dump()}}});
      if (out.png) content.push_back({{"type", "image"}, {"data", base64_encode(*out.png)}, {"mimeType", "image/png"}});
      json result = {{"content", content}, {"isError", false}};
      if (out.data.is_object()) result["structuredContent"] = out.data;
      return result;
    } catch (const DispatcherStopped&) {
      throw;
    } catch (const std::exception& ex) {
      return tool_error_result(ex.what());
    }
  };
  if (t.model_thread && dispatcher_) {
    try {
      return dispatcher_->call_sync(invoke);
    } catch (const std::future_error&) {
      throw DispatcherStopped();
    }
  }
  return invoke();
}

json McpServer::call_tool(const std::string& name, const json& args) {
  if (!has_tool(name)) return tool_error_result(std::format("unknown tool '{}'", name));
  return run_tool(name, args);
}

std::optional<json> McpServer::handle(const json& msg) {
  if (!msg.is_object() || msg.value("jsonrpc", "") != "2.0" || !msg.contains("method") || !msg["method"].is_string())
    return jsonrpc_error(msg.is_object() && msg.contains("id") ? msg["id"] : json(nullptr), kInvalidRequest,
                         "invalid JSON-RPC 2.0 request");
  const std::string method = msg["method"];
  const bool is_notification = !msg.contains("id");
  const json id = is_notification ? json(nullptr) : msg["id"];
  const json params = msg.value("params", json::object());

  auto ok = [&](json result) -> std::optional<json> {
    if (is_notification) return std::nullopt;
    return json{{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}};
  };
  auto fail = [&](int code, const std::string& m) -> std::optional<json> {
    if (is_notification) return std::nullopt;
    return jsonrpc_error(id, code, m);
  };

  try {
    if (method == "initialize") {
      return ok({{"protocolVersion", kProtocolVersion},
                 {"capabilities", {{"tools", {{"listChanged", false}}}}},
                 {"serverInfo", {{"name", name_}, {"version", version_}}},
                 {"instructions",
                  "MCC BIM Studio live structural model. Lengths are millimetres. Group changes in steps "
                  "(begin_step/commit_step) and give every item a stable key so re-runs update instead of duplicating."}});
    }
    if (method.starts_with("notifications/")) return std::nullopt;
    if (method == "ping") return ok(json::object());
    if (method == "tools/list") return ok({{"tools", tool_list()}});
    if (method == "tools/call") {
      if (!params.contains("name") || !params["name"].is_string()) return fail(kInvalidParams, "tools/call needs a tool name");
      const std::string name = params["name"];
      if (!has_tool(name)) return fail(kInvalidParams, std::format("unknown tool '{}'", name));
      return ok(run_tool(name, params.value("arguments", json::object())));
    }
    return fail(kMethodNotFound, std::format("method '{}' not found", method));
  } catch (const DispatcherStopped& ex) {
    return fail(kInternalError, ex.what());
  } catch (const std::exception& ex) {
    return fail(kInternalError, ex.what());
  }
}

std::optional<std::string> McpServer::handle_line(const std::string& line) {
  json msg;
  try {
    msg = json::parse(line);
  } catch (const json::parse_error& ex) {
    return jsonrpc_error(nullptr, kParseError, std::string("parse error: ") + ex.what()).dump();
  }
  if (msg.is_array()) return jsonrpc_error(nullptr, kInvalidRequest, "JSON-RPC batches are not supported").dump();
  auto r = handle(msg);
  if (!r) return std::nullopt;
  return r->dump();
}

}  // namespace mcc::mcp
