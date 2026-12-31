#include "agent/agent_loop.hpp"

#include <algorithm>
#include <set>

#include <spdlog/spdlog.h>

#include "agent/context.hpp"
#include "agent/draft_edits.hpp"
#include "mcp/base64.hpp"

namespace mcc::agent {

using nlohmann::json;

const char* to_string(LoopResult::Status s) {
  switch (s) {
    case LoopResult::Status::Answered: return "answered";
    case LoopResult::Status::Failed: return "failed";
    case LoopResult::Status::StepLimit: return "step-limit";
    case LoopResult::Status::Cancelled: return "cancelled";
  }
  return "?";
}

std::string AgentLoop::result_text(const json& result, std::size_t limit) {
  std::string text;
  if (result.value("isError", false)) text = "ERROR: ";
  int images = 0;
  for (const auto& c : result.value("content", json::array())) {
    if (c.value("type", "") == "text") text += c.value("text", "");
    else if (c.value("type", "") == "image") ++images;
  }
  if (text.size() > limit) text = text.substr(0, limit) + " ...(truncated)";
  if (images) text += " [" + std::to_string(images) + " image(s) attached below]";
  return text;
}

std::vector<std::string> AgentLoop::result_images(const json& result) {
  std::vector<std::string> out;
  for (const auto& c : result.value("content", json::array()))
    if (c.value("type", "") == "image" && c.value("mimeType", "") == "image/png") out.push_back(mcp::base64_decode(c.value("data", "")));
  return out;
}

json AgentLoop::tools_for(Purpose purpose, bool with_edits) const {
  json all = server_.tool_list();
  if (purpose == Purpose::Build) {
    // The runner owns steps (each work item is one step, via step_id on the batch tools); an agent
    // that opens a step and forgets to commit it blocks every later tool call. File-level tools are
    // the user's, not the agent's.
    // memory_add too: the agent saves memory only through a teaching summary the user confirmed.
    static const std::set<std::string> withheld = {"begin_step", "commit_step", "rollback_step", "export_ifc", "export_rvt", "add_drawings", "memory_add",
                                                   // edits of the finished model, not of a work item
                                                   "move_grids", "rename_grid", "move_elements", "copy_to_levels", "snap_to_grid", "rename_level", "undo", "redo"};
    json out = json::array();
    for (const auto& t : all)
      if (!withheld.contains(t.value("name", ""))) out.push_back(t);
    return out;
  }
  static const std::set<std::string> read_only = {"list_sheets",    "render_sheet",      "crop_region",       "search_text",
                                                  "read_text",      "locate_elements", "measure_drawing",
                                                  "detect_grids",      "query_elements",    "get_model_summary",
                                                  "snapshot_view",  "memory_lookup_term", "memory_lookup_image", "memory_search", "get_job_state", "list_grids", "check_model"};
  json out = json::array();
  for (const auto& t : all)
    if (const std::string name = t.value("name", ""); read_only.contains(name) || (with_edits && DraftEdits::change_tools().contains(name))) out.push_back(t);
  return out;
}

LoopResult AgentLoop::run(std::vector<ChatMessage>& history, const json& tools, int max_steps, const std::atomic<bool>* cancel,
                          const LoopEvents& events) {
  LoopResult r;
  std::set<std::string> offered;
  for (const auto& t : tools) offered.insert(t.value("name", ""));
  int nudges = 0;
  int idle = 0;  // rounds that count toward max_steps
  int context = 0;
  int compact_at = events.compact_at;
  bool just_compacted = false;
  std::size_t keep = events.keep_message;
  const int total_cap = std::max(max_steps, events.max_total_rounds);

  for (r.steps = 0; idle < max_steps && r.steps < total_cap; ++r.steps) {
    if (cancel && cancel->load()) {
      r.status = LoopResult::Status::Cancelled;
      r.text = "cancelled";
      return r;
    }
    if (compact_at > 0 && context >= compact_at) {
      try {
        compact_history(client_, history, keep);
        if (keep > 0) keep = 1;  // the task now follows the system prompt
        context = 0;
        just_compacted = true;
        if (events.on_context) events.on_context(0);
        if (events.on_note) events.on_note("(context was getting full: older messages were summarised)");
      } catch (const std::exception& ex) {
        spdlog::warn("could not compact the conversation: {}", ex.what());
        compact_at = 0;  // go on with the full conversation
      }
    }
    if (events.on_round) {
      std::string say = events.on_round(idle, max_steps);
      if (!say.empty()) history.push_back(ChatMessage::user(say));
    }
    AgentAction a = caller_.next(history, tools);  // VlmError propagates
    if (a.context_tokens > 0) {
      context = a.context_tokens;
      if (events.on_context) events.on_context(context);
      if (just_compacted && context >= compact_at) compact_at = 0;  // the task alone is that big: compacting again cannot help
      just_compacted = false;
    }
    if (a.kind == AgentAction::Kind::Final) {
      caller_.record_results(history, a, {});
      if (events.on_final && nudges < events.max_nudges) {
        std::string say = events.on_final(a.text);
        if (!say.empty()) {
          ++nudges;
          if (events.on_note) events.on_note(a.text);
          history.push_back(ChatMessage::user(say));
          continue;
        }
      }
      r.status = LoopResult::Status::Answered;
      r.text = a.text;
      return r;
    }
    if (a.kind == AgentAction::Kind::Failed) {
      r.status = LoopResult::Status::Failed;
      r.text = "the model gave invalid tool calls twice: " + a.error;
      return r;
    }
    if (!a.text.empty() && events.on_note) events.on_note(a.text);

    std::vector<std::string> results;
    std::vector<std::string> images;
    for (const auto& call : a.calls) {
      json res;
      if (!offered.contains(call.name)) {
        res = {{"content", json::array({{{"type", "text"}, {"text", "tool '" + call.name + "' is not available for this task"}}})},
               {"isError", true}};
      } else {
        auto taken = events.run_instead ? events.run_instead(call) : std::nullopt;
        res = taken ? std::move(*taken) : server_.call_tool(call.name, call.arguments);
      }
      r.tools_used.push_back(call.name);
      if (events.on_tool) events.on_tool(call, res);
      results.push_back(result_text(res));
      for (auto& img : result_images(res)) images.push_back(std::move(img));
    }
    caller_.record_results(history, a, results);
    if (!images.empty()) {
      if (images.size() > 3) images.erase(images.begin(), images.end() - 3);  // keep the request small
      history.push_back(ChatMessage::user("Images returned by the tools above:", std::move(images)));
    }
    if (!(events.made_progress && events.made_progress())) ++idle;
  }
  r.status = LoopResult::Status::StepLimit;
  r.text = idle >= max_steps ? "stopped after " + std::to_string(max_steps) + " tool rounds without progress or a final answer"
                             : "stopped after " + std::to_string(r.steps) + " tool rounds in all without a final answer";
  return r;
}

}  // namespace mcc::agent
