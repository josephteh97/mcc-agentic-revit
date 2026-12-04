#pragma once
// MCP server core: JSON-RPC 2.0 message handling for initialize / ping / tools/list / tools/call.
// Transport-agnostic: in-process callers use handle(); the named-pipe transport feeds handle_line().
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

#include "mcp/dispatcher.hpp"

namespace mcc::mcp {

struct ToolOutput {
  nlohmann::json data;             // returned as text + structuredContent
  std::optional<std::string> png;  // optional PNG bytes, returned as image content
};

using ToolHandler = std::function<ToolOutput(const nlohmann::json& args)>;

struct ToolSpec {
  std::string name;
  std::string description;
  nlohmann::json input_schema;  // JSON Schema (object)
  ToolHandler handler;
  bool model_thread = true;  // run via the Dispatcher on the model thread
};

// Thrown by handlers for expected failures; becomes a tool result with isError=true.
class ToolError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

class McpServer {
 public:
  static constexpr const char* kProtocolVersion = "2025-06-18";

  McpServer(std::string name, std::string version, Dispatcher* dispatcher = nullptr);

  void add_tool(ToolSpec spec);
  bool has_tool(const std::string& name) const { return tools_.contains(name); }
  nlohmann::json tool_list() const;

  // Handles one JSON-RPC message. Returns the response, or nullopt for notifications.
  std::optional<nlohmann::json> handle(const nlohmann::json& message);
  // Same, for one newline-delimited text frame. Malformed JSON yields a parse-error response.
  std::optional<std::string> handle_line(const std::string& line);

  // Convenience for in-process callers (the built-in agent): runs tools/call, returns its result object.
  nlohmann::json call_tool(const std::string& name, const nlohmann::json& args);

 private:
  nlohmann::json run_tool(const std::string& name, const nlohmann::json& args);

  std::string name_, version_;
  Dispatcher* dispatcher_;
  std::map<std::string, ToolSpec> tools_;
};

nlohmann::json jsonrpc_error(const nlohmann::json& id, int code, const std::string& message);

}  // namespace mcc::mcp
