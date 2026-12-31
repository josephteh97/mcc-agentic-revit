#pragma once
// Changes asked for in chat. The agent calls the ordinary model tools, but they run on a copy of the model; what comes out
// is an EditProposal that repeats the same calls on the real model when the user presses Apply.
#include <map>
#include <optional>
#include <set>
#include <string>

#include "agent/screenshot_edit.hpp"
#include "agent/tool_caller.hpp"
#include "mcp/server.hpp"
#include "model/document.hpp"

namespace mcc::agent {

class DraftEdits {
 public:
  // The model tools that change the model and may be used in chat.
  static const std::set<std::string>& change_tools();

  DraftEdits(const model::Document& doc, double confidence_threshold);  // copies doc
  DraftEdits(const DraftEdits&) = delete;
  DraftEdits& operator=(const DraftEdits&) = delete;

  // Runs a model tool on the copy. nullopt: not one of ours (drawings, memory, pictures), or nothing is drafted yet and
  // it only reads: the real server answers.
  std::optional<nlohmann::json> call(const ToolCall& c);
  bool changed() const { return !calls_.empty(); }
  std::size_t changes() const { return calls_.size(); }
  // What the calls come to, for the card. Empty when they cancel out.
  EditProposal proposal(const std::string& user_text) const;

 private:
  model::Document base_, copy_;
  mcp::McpServer server_{"draft", "1"};
  std::string step_id_;
  nlohmann::json calls_ = nlohmann::json::array();
  std::set<model::ElementId> direct_;  // changed by a call that was about them, not by a level taking a new name
};

}  // namespace mcc::agent
