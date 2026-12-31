#pragma once
// The agent's tool-calling loop over the in-process MCP server: ask the VLM for its next action,
// run the tool calls, feed the results (text and images) back, repeat until a final answer, a
// failure, the step limit, or cancellation.
#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "agent/prompts.hpp"
#include "agent/tool_caller.hpp"
#include "mcp/server.hpp"

namespace mcc::agent {

struct LoopEvents {
  std::function<void(const ToolCall&, const nlohmann::json& result)> on_tool;  // after each call
  // Takes a call instead of the server (nullopt: the server runs it as usual).
  std::function<std::optional<nlohmann::json>(const ToolCall&)> run_instead;
  std::function<void(const std::string&)> on_note;                              // model text between calls
  // Steering (both optional; a non-empty return is sent to the model as a user message and the loop goes on):
  // on_final: the model gave a final answer; return a nudge to send it back to work (at most max_nudges times).
  std::function<std::string(const std::string& final_text)> on_final;
  // on_round: before tool round `step` (0-based) of `max_steps`.
  std::function<std::string(int step, int max_steps)> on_round;
  int max_nudges = 1;
  // made_progress: after each tool round; a round that returns true does not count toward max_steps
  // (a model that keeps building is not stopped), up to max_total_rounds (0 = max_steps) in all.
  std::function<bool()> made_progress;
  int max_total_rounds = 0;
  // Context: on_context gets the tokens in use after each reply (0 after a compaction, until the next reply).
  // From compact_at tokens on (0 = never), the conversation is summarised before the next request; the message
  // at keep_message (the task) stays word for word.
  std::function<void(int tokens)> on_context;
  int compact_at = 0;
  std::size_t keep_message = 1;
};

struct LoopResult {
  enum class Status { Answered, Failed, StepLimit, Cancelled };
  Status status = Status::Failed;
  std::string text;  // final answer, or why it stopped
  int steps = 0;
  std::vector<std::string> tools_used;
};
const char* to_string(LoopResult::Status s);

class AgentLoop {
 public:
  AgentLoop(mcp::McpServer& server, const VlmClient& client, ToolMode mode) : server_(server), client_(client), caller_(client, mode) {}

  // `history` starts with the system prompt and the user's request; it grows with the conversation.
  // Throws VlmError when the model endpoint fails (offline / timeout), so callers can pause.
  LoopResult run(std::vector<ChatMessage>& history, const nlohmann::json& tools, int max_steps,
                 const std::atomic<bool>* cancel = nullptr, const LoopEvents& events = {});

  // The MCP tools offered for a purpose: everything for Build, read-only tools for Answer. with_edits: also those that
  // change the model, for a caller that runs them on a draft (LoopEvents::run_instead).
  nlohmann::json tools_for(Purpose purpose, bool with_edits = false) const;

  ToolMode mode() const { return caller_.mode(); }
  void set_max_tokens(int n) { caller_.set_max_tokens(n); }

  // Tool result -> text for the model (truncated) and the PNG images it carried.
  static std::string result_text(const nlohmann::json& result, std::size_t limit = 8000);
  static std::vector<std::string> result_images(const nlohmann::json& result);

 private:
  mcp::McpServer& server_;
  const VlmClient& client_;
  ToolCaller caller_;
};

}  // namespace mcc::agent
