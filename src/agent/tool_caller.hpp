#pragma once
// Asks the VLM for its next action — tool calls or a final answer — in either mode:
//   ToolCalling:     native OpenAI tool calls
//   StructuredJson:  the model replies with a JSON object describing the call (fallback for models
//                    without reliable tool calling)
// Every proposed call is checked (known tool, valid JSON arguments, input schema). An invalid reply is
// sent back to the model once with the error; a second invalid reply yields a Failed action.
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "agent/probe.hpp"
#include "agent/vlm_client.hpp"

namespace mcc::agent {

struct AgentAction {
  enum class Kind { ToolCalls, Final, Failed };
  Kind kind = Kind::Failed;
  std::vector<ToolCall> calls;
  std::string text;   // final answer (Final) or the model's accompanying text
  std::string error;  // why it failed (Failed)
  std::string notice; // told to the model after the results (e.g. its reply was cut off and only part of it ran)
  int attempts = 0;
  int context_tokens = 0;  // context in use after this reply (0 = the server did not say)
};

class ToolCaller {
 public:
  ToolCaller(const VlmClient& client, ToolMode mode) : client_(client), mode_(mode) {}
  ToolMode mode() const { return mode_; }
  // Cap on the tokens of one model turn (0 = none). A turn cut off at the cap counts as an invalid reply.
  void set_max_tokens(int n) { max_tokens_ = n; }

  // `history` must start with the system prompt. Validation retries are appended to it, so the
  // conversation the model saw is preserved. mcp_tools is the MCP tools/list array.
  AgentAction next(std::vector<ChatMessage>& history, const nlohmann::json& mcp_tools) const;

  // Appends the assistant turn for `action` and the tool results (same order as action.calls).
  void record_results(std::vector<ChatMessage>& history, const AgentAction& action, const std::vector<std::string>& results) const;

  // Text added to the system prompt in StructuredJson mode: the reply format and the tool list.
  static std::string json_mode_instructions(const nlohmann::json& mcp_tools);
  // A short, readable form of a tool's input schema for the model: {a, b?: [{c, d?}, ...]}.
  static std::string schema_signature(const nlohmann::json& schema, int depth = 0);

  // Validates one call against the MCP tool list. Returns an error message, or empty when valid.
  static std::string validate_call(const ToolCall& call, const nlohmann::json& mcp_tools);

  // Parses a StructuredJson reply. Throws std::runtime_error with a message meant for the model.
  static AgentAction parse_json_reply(const std::string& content);
  // Tool calls written into a reply's text ({"name": <offered tool>, "arguments": {...}}, also "tool"/"parameters"
  // and the OpenAI {"function": {...}} shape), in order. Objects naming no offered tool are ignored.
  static std::vector<ToolCall> tool_calls_in_text(const std::string& content, const nlohmann::json& mcp_tools);

 private:
  AgentAction attempt(std::vector<ChatMessage>& history, const nlohmann::json& mcp_tools, ChatResponse& raw) const;

  const VlmClient& client_;
  ToolMode mode_;
  int max_tokens_ = 0;
};

}  // namespace mcc::agent
