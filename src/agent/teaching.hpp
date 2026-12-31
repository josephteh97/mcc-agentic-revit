#pragma once
// Learn-and-do: turn the user's chat corrections into a teaching summary the user confirms, then save it
// (lessons + visual dictionary entries), resolve the questions it answers, apply it to the model, and
// put work items it unblocked back in the queue.
//
//   propose_teaching()  -> TeachingProposal (nothing is saved)
//   user: Confirm / Edit (revise with a correction) / Reject
//   confirm_teaching()  -> saved, applied, requeued
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "agent/job_store.hpp"
#include "agent/memory_store.hpp"
#include "agent/probe.hpp"
#include "agent/vlm_client.hpp"
#include "mcp/drawing_tools.hpp"
#include "mcp/server.hpp"

namespace mcc::agent {

struct LessonDraft {
  std::string rule, trigger, scope = "project", example;
};

struct EntryDraft {
  std::string term, meaning, rule, scope = "project", sheet_id;
  std::optional<std::array<double, 4>> bbox;  // the region the user pointed at
};

struct TeachingProposal {
  bool teaching = false;
  std::string user_text;  // what the user wrote (kept as the answer to resolved questions)
  std::string summary;    // the agent's own words
  std::string scope = "project";
  std::vector<LessonDraft> lessons;
  std::vector<EntryDraft> entries;
  std::vector<std::int64_t> resolves;  // uncertainty ids this answers
  std::string apply;                   // what to change in the model now ("" = nothing)

  // The card shown in chat for the user to confirm.
  std::string render() const;
  nlohmann::json to_json() const;
};

// Cheap pre-check before asking the model: corrections, definitions, answers, or a pointed-at region.
bool looks_like_teaching(const std::string& text, bool has_open_questions);

// "delete ...", "the spacing is wrong, move RDG 500 to the right": something to do now, not something to remember.
// Words that make it a rule ("always", "from now on") or an answer to a question keep it teaching.
bool asks_for_change(const std::string& text);

// Regions the user pointed at, written in chat as "[region <sheet_id> x0,y0,x1,y1]".
struct RegionRef {
  std::string sheet_id;
  std::array<double, 4> bbox{};
};
std::vector<RegionRef> parse_regions(const std::string& text);
std::string region_tag(const std::string& sheet_id, const std::array<double, 4>& bbox);

// Asks the model to summarise what the user taught. `previous` + the user's text revise an earlier draft.
// Throws VlmError when the model is unreachable.
TeachingProposal propose_teaching(const VlmClient& client, const std::string& user_text, const std::vector<Uncertainty>& open_questions,
                                  const std::string& recent_chat, const TeachingProposal* previous = nullptr);

// Parses the model's JSON reply into a proposal (exposed for tests).
TeachingProposal parse_proposal(const nlohmann::json& j, const std::string& user_text);

struct ConfirmContext {
  MemoryStore* memory = nullptr;
  JobStore* jobs = nullptr;  // may be null (no project file)
  std::int64_t job_id = 0;
  mcp::McpServer* server = nullptr;
  mcp::DrawingContext* drawings = nullptr;
  const VlmClient* client = nullptr;  // null/offline: saved and resolved, but not applied to the model
  CapabilityReport caps;
  std::string project;
  double confidence_threshold = 0.7;
  std::function<std::vector<float>(const std::string&)> embed;
  std::function<void(const std::string&)> log;
};

struct ConfirmResult {
  std::int64_t summary_id = 0;
  std::vector<std::int64_t> lesson_ids, entry_ids;
  int resolved = 0;
  int requeued = 0;
  std::string applied;  // what the agent did to the model ("" = nothing applied)
  std::string text() const;
};

ConfirmResult confirm_teaching(const TeachingProposal& p, ConfirmContext& ctx);

// Level facts stated in plain words ("L2 is at elevation 4500 mm", "L3 at 9000mm", "level 3 +12.600 m",
// "RF 15000"). Deterministic: level elevations are simple facts and need no model. Names normalised
// to L<n>/B<n>/RF; elevations in mm.
struct LevelFact {
  std::string name;
  double elevation_mm = 0;
};
std::vector<LevelFact> extract_levels(const std::string& text);

// Incomplete drawings (D14). A short answer that says the user cannot answer ("I don't know", "not
// available", "can't tell", "no info"...).
bool is_cannot_answer(const std::string& answer);
// The user cannot answer a question: its elements keep their best guess with status Assumed (one step
// `step`). Returns how many elements were marked. Resolving the ledger entry is the caller's job.
int mark_assumed(mcp::McpServer& server, const nlohmann::json& element_ids, const std::string& step);
// Creates the stated levels (Verified, evidence = the user's words) in step `step`. Returns a description.
// Columns and walls whose top level is at or below their base level (e.g. after a level was moved).
std::vector<std::int64_t> elements_not_above_base(mcp::McpServer& server);
std::string create_stated_levels(mcp::McpServer& server, const std::vector<LevelFact>& facts, const std::string& step, const std::string& quote);

// Prompt lines for what the user taught that bears on the task (MemoryStore::search: pinned items, then
// the best-ranked lessons, dictionary entries and summaries within a small budget), and the ids, so callers
// can record use. `query` is the short task ("Build L2 columns"), `context` the longer text around it.
// Lines are prefixed L<id> / M<id> / S<id>.
struct MemoryContext {
  std::vector<std::string> lines;
  std::vector<std::int64_t> lesson_ids, entry_ids;
};
MemoryContext memory_context(const MemoryStore& store, const std::string& project, const std::string& query,
                             const std::string& context = {}, const EmbedFn& embed = {});

}  // namespace mcc::agent
