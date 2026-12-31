#include "agent/job_runner.hpp"

#include <algorithm>
#include <format>
#include <cctype>
#include <cmath>
#include <map>
#include <regex>
#include <set>

#include "agent/ingest.hpp"
#include "agent/missing_drawings.hpp"
#include "agent/questions.hpp"
#include "agent/sheet_digest.hpp"
#include "agent/teaching.hpp"
#include "agent/visual_training.hpp"

namespace mcc::agent {

using nlohmann::json;

namespace {

// The level over a storey: "" when it is the top one, nullopt when the storey is not in the model.
std::optional<std::string> level_above(const json& model_summary, const std::string& storey) {
  std::vector<std::pair<double, std::string>> levels;
  for (const auto& l : model_summary.value("levels", json::array())) levels.push_back({l.value("elevation", 0.0), l.value("name", "")});
  std::sort(levels.begin(), levels.end());
  const auto here = std::find_if(levels.begin(), levels.end(), [&](const auto& l) { return l.second == storey; });
  if (here == levels.end()) return std::nullopt;
  return here + 1 == levels.end() ? std::string{} : (here + 1)->second;
}

struct StoreyName {
  std::string prefix;
  int number = -1;  // -1: no number
};
StoreyName split_storey(const std::string& name) {
  static const std::regex re(R"(^([A-Za-z]*)(\d+)$)");
  std::smatch m;
  if (std::regex_match(name, m, re)) return {m[1].str(), std::stoi(m[2].str())};
  return {name, -1};
}

}  // namespace

// The JSON object in a model reply that may wrap it in prose or a code fence: from the first '{' to the last '}'.
json json_object_in(const std::string& text) {
  auto a = text.find('{'), b = text.rfind('}');
  if (a == std::string::npos || b == std::string::npos || b < a) return nullptr;
  json j = json::parse(text.substr(a, b - a + 1), nullptr, false);
  return j.is_object() ? j : json(nullptr);
}

namespace {

// One short, valid call for a build item: small models copy the shape they are shown, so show the compact one
// (provenance once at the top, grid references, no per-element evidence or keys).
std::string build_example(const WorkItem& item, const std::string& above) {
  json el;
  auto at = [](const char* v, const char* h) { return json{{"grid", {v, h}}}; };
  const char* field = "columns";
  if (item.category == "Column") {
    el = {{"type", "<type name>"}, {"base_level", item.storey}, {"top_level", above}, {"at_grid", {"<grid>", "<grid>"}}};
  } else if (item.category == "Wall") {
    field = "walls";
    el = {{"type", "<type name>"}, {"base_level", item.storey}, {"top_level", above}, {"start", at("<grid>", "<grid>")}, {"end", at("<grid>", "<grid>")}};
  } else if (item.category == "Beam") {
    field = "beams";
    el = {{"type", "<type name>"}, {"level", item.storey}, {"start", at("<grid>", "<grid>")}, {"end", at("<grid>", "<other grid>")}};
  } else {
    field = "slabs";
    el = {{"type", "<type name>"}, {"level", item.storey},
          {"boundary", {at("<grid>", "<grid>"), at("<grid>", "<grid>"), at("<grid>", "<grid>"), at("<grid>", "<grid>")}}};
  }
  json args = {{"step_id", item.key},
               {"confidence", 0.8},
               {"evidence", {{{"sheet_id", item.sheet_id}, {"quote", "<the text you read>"}}}},
               {field, {el}}};
  return args.dump();
}

}  // namespace

JobRunner::JobRunner(mcp::McpServer& server, JobToolContext& tools_ctx, JobStore& store, const VlmClient* client,
                     CapabilityReport caps, RunnerConfig cfg, RunnerHooks hooks)
    : server_(server), tools_ctx_(tools_ctx), store_(store), client_(client), caps_(std::move(caps)), cfg_(std::move(cfg)), hooks_(std::move(hooks)) {}

json JobRunner::tool(const std::string& name, const json& args) { return server_.call_tool(name, args); }

void JobRunner::clear_step(const std::string& step_id) {
  json q = tool("query_elements", {{"step_id", step_id}, {"limit", 2000}});
  json ids = json::array();
  for (const auto& e : q.value("structuredContent", json::object()).value("elements", json::array())) {
    // What the user edited or confirmed stays; the create tools then leave it alone.
    const json evidence = e.value("provenance", json::object()).value("evidence", json::array());
    if (std::none_of(evidence.begin(), evidence.end(), [](const json& ev) { return ev.value("sheet_id", "") == "user"; })) ids.push_back(e["id"]);
  }
  if (!ids.empty()) {
    tool("delete_elements", {{"ids", ids}});
    log(std::format("  cleared {} element(s) left by an earlier run of {}", ids.size(), step_id));
  }
}

void JobRunner::ask(const WorkItem& item, const std::string& question, const json& element_ids, const std::string& best_guess,
                    const std::string& kind) {
  for (const auto& old : store_.uncertainties(item.job_id))
    if (old.status != "resolved" && old.question == question) return;  // one root cause, one question; dismissed stays dismissed
  Uncertainty u;
  u.job_id = item.job_id;
  u.item_id = item.id;
  u.question = question;
  u.element_ids = element_ids;
  u.best_guess = best_guess;
  u.evidence = item.evidence;
  u.kind = kind;
  store_.add_uncertainty(u);
  log("  question for you: " + question);
}

void JobRunner::close_questions(const std::function<bool(const WorkItem&)>& redone, const std::string& note, bool reviews) {
  for (const auto& u : store_.uncertainties(std::nullopt, "open")) {
    if (!reviews && u.kind == kReviewKind) continue;  // shared by several items; review_elements replaces this one's part
    const auto w = u.item_id ? store_.item(u.item_id) : std::nullopt;
    if (w && redone(*w)) store_.resolve_uncertainty(u.id, "resolved", note);
  }
}

std::vector<std::string> JobRunner::loaded_drawings() {
  std::vector<std::string> out;
  for (const auto& s : tool("list_sheets", json::object()).value("structuredContent", json::object()).value("sheets", json::array())) {
    out.push_back(s.value("sheet_id", ""));
    const json info = s.value("info", json::object());
    if (info.is_object() && info.contains("drawing_number") && info["drawing_number"].is_string()) out.push_back(info["drawing_number"]);
  }
  return out;
}

void JobRunner::ask_for_missing_drawings() {
  json r = tool("search_text", {{"pattern", kDrawingNumberPattern}, {"regex", true}, {"limit", 2000}});
  if (r.value("isError", false)) return;
  for (const auto& m : find_missing_drawings(r["structuredContent"].value("hits", json::array()), loaded_drawings())) {
    ask_for_drawing(store_, job_id_, m);
    log(std::format("  drawing {} is referred to but not loaded", m.number));
  }
}

std::int64_t JobRunner::start(const PlanOptions& opts) {
  log("Reading the attached sheets...");
  json infos = ingest_sheets(server_, client_, &caps_, /*force=*/false, hooks_.log);
  json summary = tool("get_model_summary", json::object()).value("structuredContent", json::object());
  PlanResult plan = plan_job(infos, summary, opts);
  job_id_ = store_.create_job({{"storeys", opts.storeys}, {"self_check", opts.self_check}, {"model", caps_.model}});
  store_.add_items(job_id_, plan.items);
  // A new build replaces the earlier ones: their questions about the same work would only pile up.
  std::set<std::string> keys;
  for (const auto& w : plan.items) keys.insert(w.key);
  close_questions([&](const WorkItem& w) { return w.job_id != job_id_ && w.kind != "levels" && keys.contains(w.key); }, "replaced by a new build");
  for (const auto& u : store_.uncertainties(std::nullopt, "open"))
    if (u.kind == kDrawingKind && u.job_id != job_id_) store_.resolve_uncertainty(u.id, "resolved", "replaced by a new build");
  ask_for_missing_drawings();
  for (const auto& q : plan.questions) {
    Uncertainty u;
    u.job_id = job_id_;
    u.question = q;
    store_.add_uncertainty(u);
  }
  log(std::format("Job {} planned: {} work items, {} open question(s)", job_id_, plan.items.size(), plan.questions.size()));
  if (hooks_.checkpoint) hooks_.checkpoint();
  return job_id_;
}

std::vector<WorkItem> JobRunner::recover(std::int64_t job_id) {
  auto items = store_.recover_running(job_id);
  for (const auto& w : items) log("Recovered interrupted item " + w.key + " (it will be redone from a clean slate)");
  return items;
}

JobRunner::Outcome JobRunner::run(std::int64_t job_id, const std::atomic<bool>& pause) {
  job_id_ = job_id;
  {
    std::lock_guard lk(tools_ctx_.mu);
    tools_ctx_.job_id = job_id;
  }
  store_.set_job_status(job_id, "running");
  if (const auto arrived = drawings_arrived(store_, loaded_drawings()); !arrived.numbers.empty())
    log(std::format("{} drawing(s) asked for are loaded now; {} work item(s) will be done again", arrived.numbers.size(), arrived.redo.size()));
  Outcome outcome = Outcome::Finished;
  while (true) {
    if (pause.load()) {
      outcome = Outcome::Paused;
      break;
    }
    auto next = store_.next_pending(job_id);
    if (!next) break;
    WorkItem item = *next;
    store_.set_item_status(item.id, item_status::kRunning, nullptr, /*count_attempt=*/true);
    item.status = item_status::kRunning;
    if (hooks_.item_changed) hooks_.item_changed(item);
    log(std::format("[{}] {}", item.seq, item.title));
    {
      std::lock_guard lk(tools_ctx_.mu);
      tools_ctx_.item_id = item.id;
      tools_ctx_.item_key = item.key;
    }
    ItemOutcome out;
    try {
      out = execute(item, pause);
    } catch (const VlmError& ex) {
      // The model endpoint is gone (offline / timeout): put the item back and stop; nothing is lost.
      store_.set_item_status(item.id, item_status::kPending, json{{"interrupted", ex.what()}});
      log(std::string("The model is not responding; job paused: ") + ex.what());
      outcome = Outcome::Offline;
      break;
    } catch (const std::exception& ex) {
      out = {item_status::kUncertain, {{"error", ex.what()}}};
      ask(item, std::format("Could not complete '{}': {}", item.title, ex.what()));
    }
    {
      std::lock_guard lk(tools_ctx_.mu);
      tools_ctx_.item_id = 0;
      tools_ctx_.item_key.clear();
    }
    if (out.status == item_status::kPending) {  // cancelled mid-item by pause
      store_.set_item_status(item.id, item_status::kPending, out.result);
      outcome = Outcome::Paused;
      break;
    }
    if (fold_into_drawing_questions(store_, item)) out.result["waits_for_drawing"] = true;
    store_.set_item_status(item.id, out.status, out.result);
    item.status = out.status;
    item.result = out.result;
    if (hooks_.item_changed) hooks_.item_changed(item);
    log(std::format("  -> {}{}", out.status, out.result.contains("summary") ? ": " + out.result["summary"].get<std::string>() : ""));
    if (hooks_.checkpoint) hooks_.checkpoint();
  }
  if (outcome == Outcome::Finished) {
    json rep = report(job_id);
    store_.set_job_status(job_id, "done", rep);
  } else {
    store_.set_job_status(job_id, "paused");
  }
  {
    std::lock_guard lk(tools_ctx_.mu);
    tools_ctx_.job_id = job_id;
  }
  return outcome;
}

void JobRunner::close_open_step() {
  json s = tool("get_model_summary", json::object()).value("structuredContent", json::object());
  if (s.contains("open_step") && s["open_step"].is_string()) {
    tool("commit_step", json::object());
    log("  committed a step left open: " + s["open_step"].get<std::string>());
  }
}

JobRunner::ItemOutcome JobRunner::execute(const WorkItem& item, const std::atomic<bool>& pause) {
  close_open_step();  // e.g. an external MCP client left one open; it would block every tool call
  struct Closer {
    JobRunner* r;
    ~Closer() {
      try {
        r->close_open_step();
      } catch (...) {
      }
    }
  } closer{this};
  if (item.kind != "levels") close_questions([&](const WorkItem& w) { return w.id == item.id; }, "the item was done again", /*reviews=*/false);
  if (item.kind == "elements") {
    // What changes here has to be counted again afterwards.
    for (const auto& w : store_.items(item.job_id))
      if (w.kind == "check" && w.storey == item.storey && w.category == item.category && w.status != item_status::kPending)
        store_.set_item_status(w.id, item_status::kPending, w.result);
  }
  if (item.kind == "grids") return run_grids(item, pause);
  if (item.kind == "check") return run_check(item);
  if (!client_ || !caps_.online()) {
    ask(item, std::format("'{}' needs the model, which is offline ({}).", item.title, caps_.summary()), json::array(), "", "blocker");
    return {item_status::kUncertain, {{"summary", "model offline"}}};
  }
  if (item.kind == "levels") {
    // Levels the user has stated (in a confirmed lesson) are created directly: they are facts, and a
    // small model asked to do it may not (live run: qwen3.5:4b edited a grid line instead).
    if (cfg_.memory) {
      std::string stated;
      std::vector<std::int64_t> used;
      for (const auto& l : cfg_.memory->relevant_lessons(cfg_.project_name, "level levels elevation storey")) {
        stated += l.rule + "\n";
        used.push_back(l.id);
      }
      auto facts = extract_levels(stated);
      std::set<std::string> have;
      for (const auto& f : facts) have.insert(f.name);
      std::vector<std::string> needed;
      double top_needed = -1e18;
      for (const auto& w : store_.items(item.job_id))
        if (!w.storey.empty() && std::find(needed.begin(), needed.end(), w.storey) == needed.end()) needed.push_back(w.storey);
      bool covered = !needed.empty();
      for (const auto& n : needed) {
        auto it = std::find_if(facts.begin(), facts.end(), [&](const LevelFact& f) { return f.name == n; });
        if (it == facts.end()) covered = false;
        else top_needed = std::max(top_needed, it->elevation_mm);
      }
      const bool has_above = std::any_of(facts.begin(), facts.end(), [&](const LevelFact& f) { return f.elevation_mm > top_needed; });
      if (covered && has_above) {
        // creates the missing levels and corrects any built on an assumed elevation
        std::string done = create_stated_levels(server_, facts, item.key, "as the user taught (lessons " + json(used).dump() + ")");
        cfg_.memory->note_used(used, {});
        return {item_status::kDone, {{"summary", done + " (from what you taught)"}}};
      }
    }
    ItemOutcome out = run_agent_item(item, level_instructions(item), pause);
    if (out.status == item_status::kPending) return out;
    // Whatever the model said, the item is only done if the levels exist now.
    json summary = tool("get_model_summary", json::object()).value("structuredContent", json::object());
    std::set<std::string> have;
    for (const auto& l : summary.value("levels", json::array())) have.insert(l.value("name", ""));
    std::vector<std::string> storeys;
    for (const auto& w : store_.items(item.job_id))
      if (!w.storey.empty() && !have.contains(w.storey) && std::find(storeys.begin(), storeys.end(), w.storey) == storeys.end()) storeys.push_back(w.storey);
    std::sort(storeys.begin(), storeys.end(), storey_less);
    // the level above the highest storey is needed too (columns and walls run up to it)
    std::vector<std::pair<std::string, double>> existing;
    for (const auto& l : summary.value("levels", json::array())) existing.push_back({l.value("name", ""), l.value("elevation", 0.0)});
    std::vector<std::string> all_storeys;
    for (const auto& w : store_.items(item.job_id))
      if (!w.storey.empty() && std::find(all_storeys.begin(), all_storeys.end(), w.storey) == all_storeys.end()) all_storeys.push_back(w.storey);
    std::vector<LevelGuess> guesses = guess_levels(existing, all_storeys, cfg_.assumed_storey_height_mm);
    if (!guesses.empty()) {
      // Incomplete drawings (D14): build on an assumed elevation, ask, and carry on with the storey.
      const double h = cfg_.assumed_storey_height_mm;
      json levels = json::array();
      std::string names, guess_text;
      for (const auto& g : guesses) {
        levels.push_back({{"name", g.name},
                          {"elevation", g.elevation_mm},
                          {"key", "level:" + g.name},
                          {"confidence", 0.3},
                          {"status", "Unverified"},
                          {"evidence", json::array({{{"sheet_id", "assumed"},
                                                     {"quote", std::format("not on the drawings; assumed from a typical storey height of {:.0f} mm", h)}}})}});
        names += (names.empty() ? "" : ", ") + g.name;
        guess_text += std::format("{}{} at {:.0f} mm", guess_text.empty() ? "" : ", ", g.name, g.elevation_mm);
      }
      json r = tool("create_levels", {{"step_id", item.key}, {"levels", levels}});
      json ids = json::array();
      for (const auto& x : r.value("structuredContent", json::object()).value("results", json::array()))
        if (x.value("ok", false)) ids.push_back(x["element_id"]);
      if (ids.empty()) {
        ask(item, std::format("The level elevation(s) for {} are not in the drawings and could not be assumed ({}). Please give each elevation in mm.",
                              names, AgentLoop::result_text(r).substr(0, 200)));
        out.status = item_status::kUncertain;
        out.result["missing_levels"] = storeys;
        return out;
      }
      ask(item,
          std::format("The drawings do not give the elevations of {}. So the rest could be built, I assumed {} (typical storey height "
                      "{:.0f} mm; orange in the 3D view). Please give the real elevations in mm (e.g. \"L2 is at 4500 mm\"), or press "
                      "Can't answer to keep the guess.",
                      names, guess_text, h),
          ids, guess_text);
      // the model's failure on this item is superseded by the assumption (one question per root cause)
      for (const auto& u : store_.uncertainties(item.job_id, "open"))
        if (u.item_id == item.id && u.question.starts_with("The agent could not finish"))
          store_.resolve_uncertainty(u.id, "resolved", "levels built on assumed elevations");
      out.status = item_status::kDone;
      out.result["summary"] = "built on assumed elevations: " + guess_text + " (question asked)";
      out.result["assumed_levels"] = names;
    } else if (out.status == item_status::kSkipped) {
      out.status = item_status::kDone;  // the levels already existed
    }
    return out;
  }
  std::string blocker;
  std::string instr = element_instructions(item, &blocker);
  if (!blocker.empty()) {
    ask(item, blocker, json::array(), "", "blocker");
    return {item_status::kUncertain, {{"summary", blocker}}};
  }
  return run_agent_item(item, instr, pause);
}

JobRunner::ItemOutcome JobRunner::read_grids(const WorkItem& item, const std::string& why, const std::string& question, const std::atomic<bool>& pause) {
  auto give_up = [&](const std::string& summary) {
    ask(item, question);
    return ItemOutcome{item_status::kUncertain, {{"summary", summary}}};
  };
  if (!client_ || !caps_.online() || !caps_.vision_ok) return give_up(why);
  log("    grid-detector: " + why + "; the agent reads the grid from the plan");
  ItemOutcome out = run_agent_item(item,
                                   std::format("Work item '{}': {}.\n\n"
                                               "The grid detector could not read plan sheet {} ({}). Read the structural grid from that plan yourself and nothing else.\n"
                                               "- Look at the whole sheet with render_sheet, then at its edges with crop_region: grid lines end in labelled bubbles. Keep the labels "
                                               "exactly as written (e.g. 'RD7'). The sheet may lie on its side: read the text direction first.\n"
                                               "- Take the bay sizes from the figured dimensions between the bubbles (search_text and read_text help). A long figure can cover "
                                               "several bays: do not give it to one bay. If a bay is not figured, compare it with its neighbours and use confidence 0.3.\n"
                                               "- Every line runs the whole length of the grid, across all lines of the other direction, not only where columns stand.\n"
                                               "- Call create_grids with step_id \"{}\" for all lines of both directions, in mm from one common origin, with evidence.\n"
                                               "- Use this plan only, no section or elevation. If you cannot read a grid, reply exactly: NONE: <why>.\n"
                                               "When done, reply with a one-line summary.",
                                               item.key, item.title, item.sheet_id, why, item.key),
                                   pause);
  if (out.status == item_status::kPending) return out;
  for (const auto& u : store_.uncertainties(item.job_id, "open"))  // one question about the lines is enough; the agent's own ones stay
    if (u.item_id == item.id && asks_to_review(u)) store_.resolve_uncertainty(u.id, "resolved", "asked in one question");
  json lines = tool("query_elements", {{"category", "Grid"}, {"limit", 400}}).value("structuredContent", json::object()).value("elements", json::array());
  if (lines.empty()) return give_up(why + "; the agent could not read the grid either");
  json longer = tool("extend_grids", {{"step_id", item.key}});
  if (longer.value("isError", false)) log("    could not lengthen the grid lines: " + AgentLoop::result_text(longer));
  json ids = json::array();
  for (const auto& e : lines) ids.push_back(e["id"]);
  ask(item, std::format("The agent read the grid of {} by eye because the detector could not ({}). Please check the {} grid lines and their spacing before the elements.",
                        item.sheet_id, why, lines.size()), ids);
  out.status = item_status::kDone;
  out.result["summary"] = std::format("{} grid lines read by the agent, not measured: please check them", lines.size());
  return out;
}

JobRunner::ItemOutcome JobRunner::run_grids(const WorkItem& item, const std::atomic<bool>& pause) {
  json r = tool("detect_grids", {{"sheet_id", item.sheet_id}});
  if (r.value("isError", false)) {
    const std::string err = AgentLoop::result_text(r);
    return read_grids(item, err.substr(0, 200), std::format("Grid detection failed on {}: {}. Please provide the grid (labels and spacing).", item.sheet_id, err), pause);
  }
  json g = r["structuredContent"];
  if (g.value("refused", false)) {
    const std::string reason = g.value("reason", "");
    return read_grids(item, "detector refused: " + reason.substr(0, 200),
                      std::format("grid-detector found no defensible grid on {} ({}). Please provide the grid.", item.sheet_id, reason), pause);
  }
  const json model = g.value("model_grids", json::array());
  if (model.empty()) {
    std::string notes;
    for (const auto& n : g.value("notes", json::array())) notes += n.get<std::string>() + "; ";
    return read_grids(item, "positions not established", std::format("Grid lines were found on {} but their spacing is not figured: {}Please give the bay dimensions.", item.sheet_id, notes),
                      pause);
  }
  clear_step(item.key);
  // evidence per line: the drawn line on the sheet
  std::map<std::string, json> line_bbox;
  for (const auto& l : g.value("lines", json::array())) {
    double p = l["position_pt"], e0 = l["extent_pt"][0], e1 = l["extent_pt"][1];
    line_bbox[l["label"]] = l["axis"] == "V" ? json{p - 5, std::min(e0, e1), p + 5, std::max(e0, e1)} : json{std::min(e0, e1), p - 5, std::max(e0, e1), p + 5};
  }
  json grids = json::array();
  json estimated = json::array();
  for (const auto& m : model) {
    bool est = m.value("position_estimated", false);
    json ev = {{"sheet_id", item.sheet_id}, {"quote", "grid " + m["label"].get<std::string>() + (est ? " (spacing scaled, not figured)" : " (figured bays)")}};
    if (line_bbox.contains(m["label"])) ev["bbox"] = line_bbox[m["label"]];
    grids.push_back({{"label", m["label"]}, {"start", m["start"]}, {"end", m["end"]}, {"key", "grid:" + m["label"].get<std::string>()},
                     {"confidence", est ? 0.5 : 0.95}, {"status", est ? "Unverified" : "Verified"}, {"evidence", json::array({ev})}});
    if (est) estimated.push_back(m["label"]);
  }
  json res = tool("create_grids", {{"step_id", item.key}, {"grids", grids}});
  json sc = res.value("structuredContent", json::object());
  if (res.value("isError", false) || sc.value("ok_count", 0) == 0) {
    std::string why = res.value("isError", false) ? AgentLoop::result_text(res) : sc.value("results", json::array()).dump().substr(0, 300);
    ask(item, std::format("The grid from {} could not be created: {}", item.sheet_id, why));
    return {item_status::kUncertain, {{"summary", "create_grids failed: " + why}}};
  }
  if (!estimated.empty()) {
    json ids = json::array();
    for (const auto& x : sc.value("results", json::array()))
      if (x.value("ok", false)) ids.push_back(x["element_id"]);
    std::string misread;
    const json tables = g.value("detector_bays", json::object());
    for (const char* axis : {"v", "h"})
      for (const auto& b : tables.value(axis, json::array()))
        if (b.contains("misread"))
          misread += std::format("\n- bay {} to {}: I read {:.0f}, but it is drawn as {:.0f}. I used {:.0f}.", b["from"].get<std::string>(), b["to"].get<std::string>(),
                                 b["misread"].get<double>(), b["mm"].get<double>(), b["mm"].get<double>());
    ask(item,
        misread.empty() ? std::format("Grid lines {} on {} depend on a bay that is not figured on the sheet (spacing was scaled). Please confirm the spacing.",
                                      estimated.dump(), item.sheet_id)
                        : std::format("Some grid dimensions on {} do not fit the drawing. Please check:{}", item.sheet_id, misread),
        ids);
  }
  return {item_status::kDone,
          {{"summary", std::format("{} grid lines created ({} V x {} H)", sc.value("ok_count", 0), g.value("v_count", 0), g.value("h_count", 0))},
           {"created", sc.value("ok_count", 0)},
           {"errors", sc.value("error_count", 0)}}};
}

std::string JobRunner::level_instructions(const WorkItem& item) {
  json sheets = tool("list_sheets", json::object()).value("structuredContent", json::object()).value("sheets", json::array());
  std::vector<std::string> storeys;
  for (const auto& w : store_.items(item.job_id))
    if (!w.storey.empty() && std::find(storeys.begin(), storeys.end(), w.storey) == storeys.end()) storeys.push_back(w.storey);
  std::sort(storeys.begin(), storeys.end(), storey_less);
  std::string sheet_list;
  for (const auto& s : sheets) {
    const json info = s.value("info", json::object());
    sheet_list += std::format("- {} ({}{})\n", s.value("sheet_id", ""), info.is_object() ? info.value("kind", "?") : "?",
                              info.is_object() && info.contains("title") && info["title"].is_string() ? ", " + info["title"].get<std::string>() : "");
  }
  std::string names;
  for (const auto& s : storeys) names += (names.empty() ? "" : ", ") + s;
  return std::format(
      "Work item '{}': {}.\n\n"
      "Create the levels (storeys) the build needs, named exactly: {} — plus the level directly above the highest one "
      "(the next L<n>, or RF if the drawings show a roof level). Columns and walls run from their level up to the next.\n"
      "Find each level's elevation in millimetres from figured text: section and elevation sheets, level markers "
      "(e.g. 'FFL', 'SSL', 'TOS', '+12.600', 'LEVEL 2'), or a level schedule. Use search_text and read_text.\n"
      "Call create_levels with step_id \"{}\" and evidence for each level. If an elevation is not figured anywhere, give your "
      "best estimate with confidence 0.3 and call record_uncertainty asking for it.\n"
      "Sheets:\n{}\nWhen done, reply with a one-line summary.",
      item.key, item.title, names, item.key, sheet_list);
}

std::string JobRunner::element_instructions(const WorkItem& item, std::string* blocker) {
  json summary = tool("get_model_summary", json::object()).value("structuredContent", json::object());
  const std::optional<std::string> next = level_above(summary, item.storey);
  if (!next) {
    *blocker = std::format("Level '{}' does not exist, so nothing on {} can be built yet. Please give its elevation (mm).", item.storey, item.storey);
    return {};
  }
  const std::string& above = *next;
  const bool vertical = item.category == "Column" || item.category == "Wall";
  if (vertical && above.empty()) {
    *blocker = std::format("There is no level above {} for its columns and walls to reach. Please give the next level's name and elevation (mm).", item.storey);
    return {};
  }
  json types = json::array();
  for (const auto& t : summary.value("types", json::array()))
    if (t.value("category", "") == item.category) types.push_back(t.value("name", ""));
  json grid_q = tool("query_elements", {{"category", "Grid"}, {"limit", 400}}).value("structuredContent", json::object());
  std::string grid_labels;
  for (const auto& g : grid_q.value("elements", json::array())) grid_labels += (grid_labels.empty() ? "" : " ") + g["data"].value("label", "");

  const std::string digest = sheet_evidence(item);
  // About 100 tokens per element, two calls per reply; small caps (local models) keep the old 5.
  const int per_call = cfg_.max_tokens_per_turn > 0 ? std::clamp(cfg_.max_tokens_per_turn / 200, 5, 20) : 20;
  const std::string wall_rules =
      item.category != "Wall" ? ""
                              : "What counts as a wall: a solid or hatched band with two edges, one wall thickness apart, usually short and around "
                                "lifts, stairs and shafts. These are NOT walls: grid lines (thin, ending in a labelled bubble), beams (they carry "
                                "beam marks) and slab edges. A general note such as 'all walls 250 thk' gives the thickness, not a position. Look "
                                "at each wall with crop_region before you build it. Never guess walls: a wall left out is easier to fix than one "
                                "that is not there. Many plans show none.\n\n";
  std::string not_loaded;
  for (const auto& u : store_.uncertainties(item.job_id, "open"))
    if (const std::string n = drawing_asked_for(u); !n.empty()) not_loaded += std::format("- {}: \"{}\"\n", n, u.evidence[0].value("quote", ""));
  if (!not_loaded.empty())
    not_loaded = "These drawings are not loaded; the user has been asked to add them:\n" + not_loaded +
                 "Do not guess a size or detail that only they give. Leave those elements out and call record_uncertainty once, naming the "
                 "drawing number and what is left out: this work item is done again when the drawing arrives.\n\n";
  const std::string tool_name = item.category == "Column" ? "place_columns" : item.category == "Beam" ? "create_beams" : item.category == "Slab" ? "create_slabs" : "create_walls";
  std::string where = vertical ? std::format("base level {} and top level {}", item.storey, above)
                               : std::format("level {} (top of {} at the level unless the drawing gives an offset)", item.storey, item.category == "Beam" ? "beam" : "slab");
  return std::format(
      "Work item '{}': {}.\n\n"
      "Build every {} shown on plan sheet {} for storey {}, with {}.\n"
      "Grid lines in the model: {}.\n"
      "Other sheets may show the same area. Build every one you see here anyway: one that already stands at the same place is "
      "updated, not doubled.\n"
      "{} types already defined: {}.\n\n"
      "{}{}"
      "Steps:\n"
      "1. Find the {} on {}{}. Sizes must come from figured text.\n"
      "2. define_type once for each new type (name verbatim from the drawing, e.g. 'C1 800x800').\n"
      "3. Call {} with step_id \"{}\". At most {} elements per call: make several calls, one or two per reply. Give confidence "
      "and evidence ONCE per call, at the top level; elements carry only their own fields. Use grid intersections where "
      "the element sits on the grid. Example (replace the <...>):\n{}\n"
      "4. Confidence below {:.2f} means Unverified; for anything you cannot establish call record_uncertainty with your best guess.\n"
      "5. When done, reply with a one-line summary: how many you built and what was unclear. If the sheet shows no {}, reply NONE: <why>.",
      item.key, item.title, plural(item.category), item.sheet_id, item.storey, where, grid_labels.empty() ? "(none)" : grid_labels,
      item.category, types.empty() ? "(none)" : types.dump(),
      wall_rules + not_loaded, digest.empty() ? std::string{} : "Already read from " + item.sheet_id + " for you:\n" + digest + "\n",
      plural(item.category), item.sheet_id,
      digest.empty() ? ": search_text for their marks (e.g. type marks like C1, B2, W1, or 'COLUMN', 'BEAM'), read_text the legend "
                       "or schedule, and crop_region at 200 DPI to read sizes and positions"
                     : ": start from the text above (it is already placed on the grid); search or crop only for what it leaves "
                       "unclear, and build as soon as you can",
      tool_name, item.key, per_call, build_example(item, above), cfg_.confidence_threshold, plural(item.category));
}

std::string JobRunner::sheet_evidence(const WorkItem& item) {
  const std::string pattern = category_text_pattern(item.category);
  if (pattern.empty() || item.sheet_id.empty()) return {};
  json hits_res = tool("search_text", {{"pattern", pattern}, {"regex", true}, {"sheet_id", item.sheet_id}, {"limit", 600}});
  json hits = hits_res.value("isError", false) ? json::array() : hits_res.value("structuredContent", json::object()).value("hits", json::array());
  json grid = tool("detect_grids", {{"sheet_id", item.sheet_id}});
  GridFrame frame = grid.value("isError", false) ? GridFrame{} : grid_frame(grid.value("structuredContent", json::object()));
  std::string measured;
  if (frame.ok() && item.category != "Slab") {
    json located = tool("locate_elements", {{"sheet_id", item.sheet_id}, {"category", item.category}, {"limit", 1000}});
    if (!located.value("isError", false)) measured = measured_digest(located.value("structuredContent", json::object()));
    if (!measured.empty()) log(std::format("    measured {} {} on the drawing's lines", located["structuredContent"].value("count", 0), plural(item.category)));
  }
  // With measured positions the text is only needed for names and sizes.
  return measured + sheet_digest(hits, frame, 40, measured.empty() ? 400 : 3);
}

std::optional<SheetCheck> JobRunner::measured_check(const WorkItem& item) {
  if (item.sheet_id.empty() || (item.category != "Column" && item.category != "Beam" && item.category != "Wall")) return std::nullopt;
  json located = tool("locate_elements", {{"sheet_id", item.sheet_id}, {"category", item.category}, {"limit", 2000}});
  if (located.value("isError", false)) return std::nullopt;
  auto elements = [&](const json& args) { return tool("query_elements", args).value("structuredContent", json::object()).value("elements", json::array()); };
  SheetCheck c = check_against_model(item.category, located["structuredContent"], elements({{"category", "Grid"}, {"limit", 400}}),
                                     elements({{"category", item.category}, {"level", item.storey}, {"limit", 2000}}));
  if (c.drawn == 0) return std::nullopt;
  return c;
}

void JobRunner::place_left_out_columns(const WorkItem& item, const SheetCheck& check) {
  const json summary = tool("get_model_summary", json::object()).value("structuredContent", json::object());
  const std::string above = level_above(summary, item.storey).value_or("");
  if (above.empty()) return;
  const json columns = columns_to_place(check, summary.value("types", json::array()), item.sheet_id, item.storey, above);
  if (columns.empty()) return;
  json r = tool("place_columns", {{"step_id", item.key}, {"columns", columns}});
  if (r.value("isError", false)) log("    could not place the left-out columns: " + AgentLoop::result_text(r).substr(0, 200));
  else log(std::format("    {} column(s) left out or beside their place: placed from the measured drawing", r["structuredContent"].value("ok_count", 0)));
}

JobRunner::ItemOutcome JobRunner::run_agent_item(const WorkItem& item, const std::string& instructions, const std::atomic<bool>& pause) {
  clear_step(item.key);  // clean slate: a rerun or recovery never duplicates
  if (const auto c = measured_check(item); c && c->complete() && c->moved.empty()) {
    // An enlarged part plan of what the overall plan already gave. Doubtful elements are worth a second look, though.
    json doubt = tool("query_elements", {{"category", item.category}, {"level", item.storey}, {"status", "Unverified"}, {"limit", 1}});
    if (doubt.value("structuredContent", json::object()).value("count", 1) == 0)
      return {item_status::kDone, {{"summary", std::format("all {} {} on this sheet are already built", c->drawn, plural(item.category))}, {"built", c->built}}};
  }
  AgentLoop loop(server_, *client_, caps_.mode);
  loop.set_max_tokens(cfg_.max_tokens_per_turn);
  PromptContext pc;
  pc.purpose = Purpose::Build;
  pc.mode = caps_.mode;
  pc.project_name = cfg_.project_name;
  pc.lessons = cfg_.lessons;
  if (cfg_.memory) {
    // what the user has taught that bears on this item
    const std::string query = item.title + " (" + item.category + ", storey " + item.storey + ")";
    MemoryContext mc = memory_context(*cfg_.memory, cfg_.project_name, query, item.sheet_id + " " + instructions, cfg_.embed);
    pc.lessons.insert(pc.lessons.end(), mc.lines.begin(), mc.lines.end());
    if (!mc.lines.empty()) {
      cfg_.memory->note_used(mc.lesson_ids, mc.entry_ids);
      log(std::format("    using {} lesson(s) and {} memory entr{} the user taught", mc.lesson_ids.size(), mc.entry_ids.size(),
                      mc.entry_ids.size() == 1 ? "y" : "ies"));
    }
  }
  pc.confidence_threshold = cfg_.confidence_threshold;
  json tools = loop.tools_for(Purpose::Build);
  pc.mcp_tools = tools;
  std::vector<ChatMessage> history{ChatMessage::system(system_prompt(pc)), ChatMessage::user(instructions)};
  if (cfg_.visual && caps_.vision_ok && item.kind == "elements") {
    if (const ExampleSheet s = examples_for_building(*cfg_.visual, item.category); !s.png.empty()) {
      history[1].content += "\n\n" + s.text;
      history[1].images_png.push_back(s.png);
      log(std::format("    showing {} example(s) from visual training", s.count));
    }
  }
  LoopEvents ev;
  const std::string build_tool = item.category == "Column" ? "place_columns"
                                 : item.category == "Beam" ? "create_beams"
                                 : item.category == "Slab" ? "create_slabs"
                                 : item.category == "Wall" ? "create_walls"
                                 : item.category == "Grid" ? "create_grids"
                                                           : "";
  bool tried_build = false;
  std::set<std::int64_t> placed;  // built by this item, or found already built at the same place
  std::size_t placed_before = 0, checked_at = 0, placed_at_progress = 0;
  int idle_at_progress = 0;
  bool told_complete = false, told_idle = false;
  ev.max_total_rounds = 3 * cfg_.max_steps_per_item;
  ev.on_context = hooks_.on_context;
  ev.compact_at = cfg_.compact_at;
  if (!build_tool.empty())
    ev.made_progress = [&] {  // a round that placed more elements does not use up the round limit
      const bool more = placed.size() > placed_before;
      placed_before = placed.size();
      return more;
    };
  ev.on_tool = [&](const ToolCall& c, const json& res) {
    log(std::format("    {}{}", c.name, res.value("isError", false) ? " (error)" : ""));
    if (c.name == build_tool) {
      tried_build = true;
      for (const auto& row : res.value("structuredContent", json::object()).value("results", json::array()))
        if (row.value("ok", false)) placed.insert(row.value("element_id", std::int64_t{0}));
    }
    if (hooks_.on_tool) hooks_.on_tool(c, res);
  };
  if (!build_tool.empty()) {
    // Small models stop after announcing the work ("Now let's create the slabs"), or search until the
    // round limit. Send them back once to build with what they have; a guess is fine (it is Unverified).
    ev.max_nudges = 1;
    ev.on_final = [&, build_tool](const std::string& text) -> std::string {
      std::string head = text.substr(0, std::min<std::size_t>(text.size(), 12));
      std::transform(head.begin(), head.end(), head.begin(), [](unsigned char c) { return char(std::toupper(c)); });
      if (head.find("NONE") != std::string::npos || !placed.empty()) return {};
      log("    (nudged: nothing built yet)");
      if (item.category == "Wall")
        return std::format("You have not built any walls. If you saw walls drawn on sheet {}, call create_walls now with step_id \"{}\" for "
                           "those only, with evidence. Do not guess walls and do not put walls on grid lines. If the sheet shows none, "
                           "reply exactly: NONE: <why>.",
                           item.sheet_id, item.key);
      return std::format(
          "You have not built any {} yet. If sheet {} shows {}, call {} NOW with step_id \"{}\" using what you already know "
          "(the text and grid positions in the first message). Give guesses confidence 0.3 so they are marked Unverified for "
          "the user. If the sheet really shows no {}, reply exactly: NONE: <why>.",
          plural(item.category), item.sheet_id, plural(item.category), build_tool, item.key, plural(item.category));
    };
    ev.on_round = [&, build_tool](int step, int max_steps) -> std::string {
      if (placed.size() > placed_at_progress) placed_at_progress = placed.size(), idle_at_progress = step, told_idle = false;
      if (!told_complete && placed.size() > checked_at) {
        checked_at = placed.size();
        if (const auto c = measured_check(item); c && c->complete()) {
          told_complete = true;
          log(std::format("    all {} measured {} are built", c->drawn, plural(item.category)));
          return std::format("All {} {} measured on sheet {} are now in the model. Do not search further. Reply with a one-line summary.", c->drawn,
                             plural(item.category), item.sheet_id);
        }
      }
      // Built something, then several rounds without anything new: it is done or lost. Ask which, instead of letting it
      // search until the limit and reporting finished work as unfinished.
      if (!told_idle && !told_complete && !placed.empty() && step - idle_at_progress >= 4) {
        told_idle = true;
        return std::format("You have placed {} {} and nothing new in the last rounds. If any on sheet {} are still missing, place them now. "
                           "If not, stop searching and reply with a one-line summary.", placed.size(), plural(item.category), item.sheet_id);
      }
      if (step != std::max(1, max_steps - 4) || tried_build || !placed.empty()) return {};
      log("    (nudged: rounds running out)");
      if (item.category == "Wall")
        return std::format("You have used {} of {} tool rounds and built nothing. Stop searching. Call create_walls now with step_id \"{}\" for "
                           "the walls you saw drawn, if any. Do not guess walls. If you saw none, reply exactly: NONE: <why>.",
                           step, max_steps, item.key);
      return std::format(
          "You have used {} of {} tool rounds and built nothing. Stop searching. Call {} now with step_id \"{}\" for the "
          "{} you can place (confidence 0.3 for guesses), then reply with a one-line summary.",
          step, max_steps, build_tool, item.key, plural(item.category));
    };
  }
  LoopResult lr = loop.run(history, tools, cfg_.max_steps_per_item, &pause, ev);

  // What is really there decides, not whether the model said it was done.
  std::optional<SheetCheck> check = lr.status == LoopResult::Status::Cancelled ? std::nullopt : measured_check(item);
  if (check && item.category == "Column" && !(check->missing.empty() && check->moved.empty())) {
    place_left_out_columns(item, *check);
    check = measured_check(item);
  }
  const bool complete = check && check->complete();

  json q = tool("query_elements", {{"step_id", item.key}, {"limit", 2000}}).value("structuredContent", json::object());
  json unverified = json::array();
  json demote = json::array();
  int built = 0;
  const bool unfinished = lr.status != LoopResult::Status::Answered && lr.status != LoopResult::Status::Cancelled && !complete;
  for (const auto& e : q.value("elements", json::array())) {
    ++built;
    const std::string st = e["provenance"].value("status", "");
    if (unfinished && !check && st == "Verified") {  // where the drawing can be measured, the check says exactly what is missing
      // The agent never said it was done: what it built so far is not checked, whatever confidence it claimed.
      demote.push_back({{"element_id", e["id"]}, {"status", "Unverified"}});
      unverified.push_back(e["id"]);
    } else if (st == "Unverified") unverified.push_back(e["id"]);
  }
  built = std::max(built, int(placed.size()));  // those another sheet had already built count too
  if (!demote.empty()) {
    json r = tool("set_properties", {{"step_id", item.key}, {"updates", demote}});
    if (r.value("isError", false)) log("    could not mark the unfinished item's elements Unverified: " + AgentLoop::result_text(r));
    else log(std::format("    {} element(s) of the unfinished item marked Unverified", demote.size()));
  }
  json result = {{"summary", lr.text.substr(0, 400)}, {"loop", to_string(lr.status)}, {"steps", lr.steps}, {"built", built}, {"unverified", unverified.size()}};

  if (lr.status == LoopResult::Status::Cancelled) return {item_status::kPending, result};
  if (check) {
    result["drawn"] = check->drawn;
    result["missing"] = check->missing.size();
    if (complete && lr.status != LoopResult::Status::Answered) result["summary"] = std::format("all {} {} on the drawing are built", check->drawn, plural(item.category));
  }
  if (item.kind != "elements") {
    if (unfinished) {
      ask(item, std::format("The agent could not finish '{}' ({}). {} element(s) were built before it stopped.", item.title, lr.text, built), unverified);
      return {item_status::kUncertain, result};
    }
    if (!unverified.empty())
      ask(item, std::format("{} {} for '{}' are Unverified: please confirm their sizes/positions.", unverified.size(), plural(item.category), item.title),
          unverified, result.value("summary", "").substr(0, 300));
    return {built == 0 ? item_status::kSkipped : item_status::kDone, result};
  }
  // One question per storey and category, whatever the number of sheets. What is missing is asked by the check item,
  // after the storey's last sheet: a part plan often brings what the overall plan lacked.
  review_elements(store_, item, unverified, unfinished);
  if (unfinished && built == 0) {
    ask(item, std::format("The agent could not finish '{}' ({}). Nothing was built from this sheet.", item.title, lr.text));
    return {item_status::kUncertain, result};
  }
  if (unfinished) {
    result["summary"] = std::format("{} built; the agent stopped before it said it was done", built);
    if (check || !unverified.empty()) return {item_status::kUncertain, result};
  }
  if (built == 0) return {item_status::kSkipped, result};
  return {item_status::kDone, result};
}

JobRunner::ItemOutcome JobRunner::run_check(const WorkItem& item) {
  json q = tool("query_elements", {{"category", item.category}, {"level", item.storey}, {"limit", 1}}).value("structuredContent", json::object());
  const int built = q.value("count", 0);

  // Where the plans can be measured, count instead of comparing two pictures: a model looking at a whole plan in one
  // small image reports columns as missing that are there. Every sheet of the storey is looked at again, because a
  // later sheet often builds what an earlier one lacked.
  bool measured = false;
  std::vector<json> missing;
  json evidence = json::array();
  for (const auto& w : store_.items(item.job_id)) {
    if (w.kind != "elements" || w.storey != item.storey || w.category != item.category) continue;
    const auto c = measured_check(w);
    if (!c) continue;
    measured = true;
    if (!c->missing.empty()) evidence.push_back({{"sheet_id", w.sheet_id}, {"item_id", w.id}});
    for (const auto& e : c->missing)
      if (std::none_of(missing.begin(), missing.end(), [&](const json& m) { return same_drawn(m, e); }))  // the overall and the part plans show the same element
        missing.push_back(e);
  }
  if (measured) {
    if (missing.empty()) return {item_status::kDone, {{"summary", std::format("all measured {} on the drawings are in the model", plural(item.category))}, {"ok", true}}};
    WorkItem from = item;
    from.evidence = evidence;
    ask(from, std::format("{} {}: {} drawn but not in the model: {}.", item.storey, plural(item.category), missing.size(), missing_text(missing)), json::array(), "", kMissingKind);
    return {item_status::kDone, {{"summary", std::format("{} drawn {} not in the model (see Uncertainties)", missing.size(), plural(item.category))}, {"ok", false}}};
  }
  if (built == 0) return {item_status::kSkipped, {{"summary", "nothing built to check"}}};
  if (!client_ || !caps_.online() || !caps_.vision_ok) return {item_status::kSkipped, {{"summary", "the model cannot compare images"}}};
  json snap = tool("snapshot_view", {{"level", item.storey}, {"plan", true}, {"width", 1024}, {"height", 1024}});
  if (snap.value("isError", false)) return {item_status::kSkipped, {{"summary", AgentLoop::result_text(snap)}}};
  json sheet = tool("render_sheet", {{"sheet_id", item.sheet_id}, {"dpi", 40}});
  std::vector<std::string> images = AgentLoop::result_images(sheet);
  for (auto& i : AgentLoop::result_images(snap)) images.push_back(std::move(i));
  if (images.size() < 2) return {item_status::kSkipped, {{"summary", "could not render both views"}}};

  std::string prompt = std::format(
      "Image 1 is structural plan sheet {} (storey {}). Image 2 is a top view of the 3D model built so far for storey {} "
      "(grid lines in red). The model has {} of these {} on this storey; on a large plan each may be only a few pixels, so do not "
      "say that all are missing. Compare only the {}. List {} that appear on the drawing but are missing from the model, and model "
      "elements that are not on the drawing. Reply with one JSON object: {{\"ok\": true|false, \"missing\": [\"description with grid "
      "location\"], \"extra\": [\"...\"]}}",
      item.sheet_id, item.storey, item.storey, built, plural(item.category), plural(item.category), plural(item.category));
  auto res = client_->chat({ChatMessage::user(prompt, images)}, {.json_mode = true, .max_tokens = 600});
  json j = json_object_in(res.content);
  if (!j.is_object()) {
    // Larger models often describe the comparison in prose first: ask once more, for the JSON alone.
    log("    (self-check reply was not JSON; asking again)");
    std::vector<ChatMessage> retry{ChatMessage::user(prompt, images), ChatMessage{"assistant", res.content.substr(0, 2000)},
                                   ChatMessage::user("Reply again with ONLY the JSON object {\"ok\": ..., \"missing\": [...], \"extra\": [...]}: "
                                                     "no prose, no code fence. Keep each description under 15 words.")};
    j = json_object_in(client_->chat(retry, {.json_mode = true, .max_tokens = 600}).content);
  }
  if (!j.is_object()) return {item_status::kSkipped, {{"summary", "the comparison reply was not JSON (asked twice)"}}};
  int asked = 0;
  std::string found;
  for (const char* field : {"missing", "extra"})
    for (const auto& d : j.value(field, json::array())) {
      if (asked >= 6 || !d.is_string()) break;
      found += std::format("\n- {}: {}", std::string(field) == "missing" ? "possibly missing in the model" : "possibly not on the drawing", d.get<std::string>());
      ++asked;
    }
  if (asked) ask(item, std::format("Self-check of {} {} (the model compared two pictures, so it can be wrong):{}", item.storey, plural(item.category), found));
  return {item_status::kDone, {{"summary", asked ? std::format("{} discrepancy(ies) noted", asked) : "model matches the drawing"}, {"ok", j.value("ok", asked == 0)}}};
}

json JobRunner::report(std::int64_t job_id) {
  json summary = tool("get_model_summary", json::object()).value("structuredContent", json::object());
  json items = json::array();
  for (const auto& w : store_.items(job_id)) items.push_back({{"key", w.key}, {"title", w.title}, {"status", w.status}, {"summary", w.result.value("summary", "")}});
  json open = json::array();
  for (const auto& u : store_.uncertainties(job_id, "open")) open.push_back({{"id", u.id}, {"question", u.question}});
  json per_category = json::object();
  const json counts = summary.value("counts", json::object());  // keep alive: items() refers into it
  for (const auto& [cat, by_level] : counts.items()) {
    int n = 0;
    for (const auto& [lv, c] : by_level.items()) n += c.get<int>();
    per_category[cat] = n;
  }
  return {{"job_id", job_id},
          {"item_counts", store_.status_counts(job_id)},
          {"elements", per_category},
          {"unverified", summary.value("unverified", 0)},
          {"assumed", summary.value("assumed", 0)},
          {"open_questions", open},
          {"items", items}};
}

std::string JobRunner::report_text(const json& r) {
  std::string s = std::format("Build job {} finished.\n", r.value("job_id", 0));
  s += "Work items:";
  const json item_counts = r.value("item_counts", json::object()), elements = r.value("elements", json::object());
  for (const auto& [k, v] : item_counts.items()) s += std::format(" {} {}", v.get<int>(), k);
  s += "\nModel:";
  for (const auto& [k, v] : elements.items()) s += std::format(" {} {}", v.get<int>(), k);
  s += std::format(" ({} Unverified, {} Assumed)\n", r.value("unverified", 0), r.value("assumed", 0));
  const auto& open = r.value("open_questions", json::array());
  if (open.empty()) s += "No open questions.";
  else {
    s += std::format("{} open question(s):\n", open.size());
    int n = 0;
    for (const auto& q : open) {
      if (++n > 12) {
        s += std::format("  ... and {} more (see Uncertainties)\n", open.size() - 12);
        break;
      }
      s += std::format("  #{} {}\n", q.value("id", 0), q.value("question", ""));
    }
  }
  return s;
}

}  // namespace mcc::agent

namespace mcc::agent {

std::vector<LevelGuess> guess_levels(const std::vector<std::pair<std::string, double>>& existing, const std::vector<std::string>& storeys,
                                     double h) {
  std::map<std::string, double> known(existing.begin(), existing.end());
  std::vector<LevelGuess> out;
  std::vector<std::string> todo = storeys;
  std::sort(todo.begin(), todo.end(), storey_less);
  auto guess = [&](const std::string& name) -> double {
    StoreyName s = split_storey(name);
    if (s.number >= 0) {
      const bool below = s.prefix == "B" || s.prefix == "b";
      // nearest known level with the same prefix and a number
      int best_gap = 1 << 30;
      double best = 0;
      bool found = false;
      for (const auto& [n, e] : known) {
        StoreyName k = split_storey(n);
        if (k.number < 0 || k.prefix != s.prefix) continue;
        if (std::abs(k.number - s.number) < best_gap) {
          best_gap = std::abs(k.number - s.number);
          best = e + (below ? -1 : 1) * (s.number - k.number) * h;
          found = true;
        }
      }
      if (found) return best;
      return below ? -s.number * h : (s.number - 1) * h;
    }
    double top = 0;
    bool any = false;
    for (const auto& [_, e] : known) top = any ? std::max(top, e) : e, any = true;
    return any ? top + h : 0;
  };
  for (const auto& n : todo) {
    if (known.contains(n)) continue;
    double e = guess(n);
    known[n] = e;
    out.push_back({n, e});
  }
  // the level above the highest storey
  double top_storey = -1e18;
  std::string top_name;
  for (const auto& n : todo)
    if (known[n] > top_storey) top_storey = known[n], top_name = n;
  if (!top_name.empty()) {
    bool has_above = false;
    for (const auto& [_, e] : known) has_above = has_above || e > top_storey + 1;
    if (!has_above) {
      StoreyName s = split_storey(top_name);
      std::string name = s.number >= 0 && s.prefix != "B" && s.prefix != "b" ? s.prefix + std::to_string(s.number + 1) : "RF";
      if (known.contains(name)) name += "+";
      out.push_back({name, top_storey + h});
    }
  }
  return out;
}

}  // namespace mcc::agent
