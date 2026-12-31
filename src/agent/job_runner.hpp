#pragma once
// Runs a build job to completion: ingest -> plan -> work items one by one until none are pending.
//   - each item starts from a clean slate (elements of its step are removed first), so re-runs and
//     crash recovery never duplicate anything
//   - one item failing never stops the job: it becomes "uncertain" with a question for the user
//   - grids come straight from detect_grids (no model guesswork); levels and elements are built by the
//     agent loop; "check" items compare a top view of the model with the plan sheet
//   - the project is checkpointed after every item; pause takes effect between items
#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

#include "agent/agent_loop.hpp"
#include "agent/job_store.hpp"
#include "agent/job_tools.hpp"
#include "agent/memory_store.hpp"
#include "agent/planner.hpp"
#include "agent/probe.hpp"
#include "agent/sheet_check.hpp"

namespace mcc::agent {

class VisualStore;

struct RunnerConfig {
  int max_steps_per_item = 14;
  int compact_at = 0;  // summarise an item's conversation from this many context tokens on (0 = never)
  int max_tokens_per_turn = 1024;  // one model turn; ~6 min at 2.7 tokens/s on CPU with a long prompt (0 = no cap)
  double confidence_threshold = 0.7;
  std::string project_name;
  std::vector<std::string> lessons;  // injected into every system prompt (learn-and-do)
  MemoryStore* memory = nullptr;     // lessons + dictionary entries relevant to each item are added too
  const VisualStore* visual = nullptr;  // pictures the user boxed and named (visual training)
  EmbedFn embed;                     // text -> vector for memory retrieval (empty: keywords only)
  // Incomplete drawings (design D14): a level the drawings do not give is built at this storey height
  // (Unverified, with a question) so the rest of the storey can still be built.
  double assumed_storey_height_mm = 4000;
};

struct LevelGuess {
  std::string name;
  double elevation_mm = 0;
};
// Elevations for the missing storeys (and the level above the highest storey, if none exists), guessed
// from the existing levels and a typical storey height: L<n> is spaced from a known L<m>, else (n-1) x h;
// B<n> is -n x h; other names stack above the highest level. Exposed for tests.
std::vector<LevelGuess> guess_levels(const std::vector<std::pair<std::string, double>>& existing,
                                     const std::vector<std::string>& storeys, double storey_height_mm);

// The JSON object in a model reply that may wrap it in prose or a code fence; null if there is none.
nlohmann::json json_object_in(const std::string& text);

struct RunnerHooks {
  std::function<void(const std::string&)> log;
  std::function<void()> checkpoint;  // persist the model (+ queue) after each item
  std::function<void(const WorkItem&)> item_changed;
  std::function<void(const ToolCall&, const nlohmann::json&)> on_tool;
  std::function<void(int tokens)> on_context;  // context in use after each model reply
};

class JobRunner {
 public:
  enum class Outcome { Finished, Paused, Offline };

  JobRunner(mcp::McpServer& server, JobToolContext& tools_ctx, JobStore& store, const VlmClient* client, CapabilityReport caps,
            RunnerConfig cfg, RunnerHooks hooks);

  // Classifies sheets, plans the work and stores it. Returns the job id.
  std::int64_t start(const PlanOptions& opts);
  // Puts items left "running" by a crash back to pending (their partial elements are removed when they rerun).
  std::vector<WorkItem> recover(std::int64_t job_id);
  // Processes pending items until none remain, `pause` is set, or the model endpoint fails.
  Outcome run(std::int64_t job_id, const std::atomic<bool>& pause);

  nlohmann::json report(std::int64_t job_id);
  static std::string report_text(const nlohmann::json& report);

 private:
  struct ItemOutcome {
    std::string status;
    nlohmann::json result = nlohmann::json::object();
  };
  ItemOutcome execute(const WorkItem& item, const std::atomic<bool>& pause);
  ItemOutcome run_grids(const WorkItem& item, const std::atomic<bool>& pause);
  // The detector found nothing usable: the agent reads the grid off the plan itself. Asks `question` when it cannot either.
  ItemOutcome read_grids(const WorkItem& item, const std::string& why, const std::string& question, const std::atomic<bool>& pause);
  ItemOutcome run_agent_item(const WorkItem& item, const std::string& instructions, const std::atomic<bool>& pause);
  ItemOutcome run_check(const WorkItem& item);
  std::string level_instructions(const WorkItem& item);
  std::string element_instructions(const WorkItem& item, std::string* blocker);
  // Text that marks/sizes the item's category on its sheet, placed on the grid (see sheet_digest.hpp).
  std::string sheet_evidence(const WorkItem& item);
  // The item's sheet against the model, measured. nullopt when the sheet has no usable grid or shows nothing measurable.
  std::optional<SheetCheck> measured_check(const WorkItem& item);
  // Places the columns the agent left out where their type is known, and moves those beside their drawn place.
  void place_left_out_columns(const WorkItem& item, const SheetCheck& check);
  std::vector<std::string> loaded_drawings();  // sheet ids and drawing numbers
  void ask_for_missing_drawings();
  // Closes the open questions of items that `redone` accepts; they are asked again if they still hold.
  void close_questions(const std::function<bool(const WorkItem&)>& redone, const std::string& note, bool reviews = true);

  void clear_step(const std::string& step_id);
  void close_open_step();
  void ask(const WorkItem& item, const std::string& question, const nlohmann::json& element_ids = nlohmann::json::array(),
           const std::string& best_guess = "", const std::string& kind = "question");
  nlohmann::json tool(const std::string& name, const nlohmann::json& args);
  void log(const std::string& msg) const {
    if (hooks_.log) hooks_.log(msg);
  }

  mcp::McpServer& server_;
  JobToolContext& tools_ctx_;
  JobStore& store_;
  const VlmClient* client_;
  CapabilityReport caps_;
  RunnerConfig cfg_;
  RunnerHooks hooks_;
  std::int64_t job_id_ = 0;
};

}  // namespace mcc::agent
