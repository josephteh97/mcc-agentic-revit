#include <gtest/gtest.h>

#include <fpdf_edit.h>
#include <fpdf_save.h>
#include <fpdfview.h>

#include <atomic>
#include <filesystem>
#include <fstream>

#include "agent/agent_loop.hpp"
#include "agent/ingest.hpp"
#include "agent/job_runner.hpp"
#include "agent/job_store.hpp"
#include "agent/job_tools.hpp"
#include "agent/draft_edits.hpp"
#include "agent/grid_request.hpp"
#include "agent/missing_drawings.hpp"
#include "agent/planner.hpp"
#include "agent/questions.hpp"
#include "agent/sheet_digest.hpp"
#include "agent/teaching.hpp"
#include "agent/visual_training.hpp"
#include "core/config.hpp"
#include "core/utf8.hpp"
#include "model/properties.hpp"
#include "mcp/drawing_tools.hpp"
#include "mcp/model_tools.hpp"
#include "mock_vlm.hpp"

using namespace mcc;
using namespace mcc::agent;
using namespace mcc_test;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

fs::path temp_db(const char* name) {
  fs::path p = fs::temp_directory_path() / name;
  for (auto ext : {"", "-wal", "-shm"}) fs::remove(p.string() + ext);
  return p;
}

CapabilityReport online_caps(bool vision = false) {
  CapabilityReport c;
  c.model = "test-model";
  c.reachable = c.model_present = c.text_ok = c.tools_ok = true;
  c.vision_ok = vision;
  c.mode = ToolMode::ToolCalling;
  return c;
}

// A model, MCP server (model + drawing + job tools) and job store wired like the app.
struct Rig {
  model::Document doc;
  mcp::McpServer server{"mcc-bim-studio", "test"};
  mcp::DrawingContext drawings;
  JobToolContext jobs_ctx;
  std::unique_ptr<JobStore> store;
  std::vector<std::string> logs;

  explicit Rig(const char* db_name) {
    mcp::ModelToolHooks hooks;
    hooks.confidence_threshold = 0.7;
    mcp::register_model_tools(server, doc, hooks);
    mcp::register_drawing_tools(server, drawings);
    register_job_tools(server, jobs_ctx);
    store = std::make_unique<JobStore>(temp_db(db_name));
    jobs_ctx.store = store.get();
    doc.begin_step("setup");
    doc.upsert("L1", model::Level{"L1", 0});
    doc.upsert("L2", model::Level{"L2", 4500});
    doc.upsert("L3", model::Level{"L3", 9000});
    doc.upsert("gA", model::Grid{"A", {0, -1000}, {0, 9400}});
    doc.upsert("gB", model::Grid{"B", {8400, -1000}, {8400, 9400}});
    doc.upsert("g1", model::Grid{"1", {-1000, 0}, {9400, 0}});
    doc.upsert("g2", model::Grid{"2", {-1000, 8400}, {9400, 8400}});
    doc.define_type({"C1 800x800", model::Category::Column, {model::ProfileKind::Rectangle, 800, 800}});
    doc.define_type({"W1 300", model::Category::Wall, {model::ProfileKind::Thickness, 0, 0, 0, 300}});
    doc.commit_step();
  }

  JobRunner runner(const VlmClient* client, CapabilityReport caps) {
    RunnerHooks h;
    h.log = [this](const std::string& m) { logs.push_back(m); };
    return JobRunner(server, jobs_ctx, *store, client, std::move(caps), RunnerConfig{.max_steps_per_item = 6}, h);
  }

  std::int64_t job_with(std::vector<std::string> categories, const std::string& storey = "L2") {
    auto id = store->create_job(json::object());
    std::vector<WorkItem> items;
    for (const auto& c : categories) {
      WorkItem w;
      w.kind = "elements";
      w.storey = storey;
      w.category = c;
      w.sheet_id = "S1";
      w.key = storey + ":" + c + ":S1";
      w.title = "Build " + storey + " " + c + " from S1";
      items.push_back(w);
    }
    store->add_items(id, items);
    return id;
  }

  int count(model::Category c) { return int(doc.elements(c).size()); }
};

std::string columns_call(const std::string& key) {
  json args = {{"step_id", key},
               {"columns",
                {{{"type", "C1 800x800"}, {"base_level", "L2"}, {"top_level", "L3"}, {"at_grid", {"A", "1"}}, {"key", "col-L2-A1"}, {"confidence", 0.9},
                  {"evidence", {{{"sheet_id", "S1"}, {"quote", "C1 800x800"}}}}},
                 {{"type", "C1 800x800"}, {"base_level", "L2"}, {"top_level", "L3"}, {"at_grid", {"B", "1"}}, {"key", "col-L2-B1"}, {"confidence", 0.5},
                  {"status", "Verified"}}}}};
  return args.dump();
}

// Scripted model: decides by the work item named in the task and whether it just got tool results.
json scripted(const json& req) {
  const std::string task = first_user_text(req);
  const bool after_tools = last_role(req) == "tool";
  if (task.find("L2:Column:S1") != std::string::npos)
    return after_tools ? reply_text("Placed 2 columns; B1 size unclear.") : reply_tool("place_columns", columns_call("L2:Column:S1"));
  if (task.find("L2:Beam:S1") != std::string::npos) return reply_tool("fly_drone", "{}");  // invalid every time
  if (task.find("L2:Slab:S1") != std::string::npos) return reply_text("This sheet shows no slabs.");
  if (task.find("L2:Wall:S1") != std::string::npos) {
    json args = {{"step_id", "L2:Wall:S1"},
                 {"walls", {{{"type", "W1 300"}, {"base_level", "L2"}, {"top_level", "L3"}, {"start", {0, 4000}}, {"end", {4000, 4000}}, {"key", "wall-L2-1"},
                                {"evidence", {{{"sheet_id", "S1"}, {"quote", "W1"}}}}}}}};
    return after_tools ? reply_text("Built 1 wall.") : reply_tool("create_walls", args.dump());
  }
  return reply_text("nothing to do");
}

}  // namespace

TEST(Planner, OrderKeysAndQuestions) {
  json infos = {{"S1", {{"kind", "plan"}, {"storey", "L2"}}},
                {"S2", {{"kind", "plan"}, {"storey", "L1"}}},
                {"S3", {{"kind", "section"}, {"storey", nullptr}}},
                {"S4", {{"kind", "plan"}, {"storey", nullptr}}}};
  PlanResult p = plan_job(infos, json::object(), {});
  ASSERT_GE(p.items.size(), 2u + 2 * 8);
  EXPECT_EQ(p.items[0].key, "levels");
  EXPECT_EQ(p.items[0].evidence[0]["sheet_id"], "S3");
  EXPECT_EQ(p.items[1].key, "grids:S2");  // lowest storey's plan
  EXPECT_EQ(p.items[2].key, "L1:Column:S2");
  EXPECT_EQ(p.items[3].key, "check:L1:Column");
  EXPECT_EQ(p.items[4].key, "L1:Wall:S2");
  EXPECT_EQ(p.items.back().key, "check:L2:Slab");
  ASSERT_EQ(p.questions.size(), 1u);
  EXPECT_NE(p.questions[0].find("S4"), std::string::npos);

  // existing levels and grids: neither item is planned again
  json summary = {{"levels", {{{"name", "L1"}}, {{"name", "L2"}}}}, {"counts", {{"Grid", {{"", 4}}}}}};
  PlanResult q = plan_job(infos, summary, {.storeys = {"L2"}, .self_check = false});
  ASSERT_EQ(q.items.size(), 4u);
  EXPECT_EQ(q.items[0].key, "L2:Column:S1");
  EXPECT_TRUE(storey_less("B2", "B1") && storey_less("B1", "L1") && storey_less("L2", "L10") && storey_less("L10", "RF"));
}

TEST(Ingest, TitleBlockHeuristic) {
  auto i = classify_from_text({"STRUCTURAL", "LEVEL 2 FRAMING PLAN", "DRAWING NO.", "MRS-326-CJY-CS-RRC6-SHD-2003", "SCALE 1:100"}, "x");
  EXPECT_EQ(i.kind, "plan");
  EXPECT_EQ(i.storey, "L2");
  EXPECT_EQ(i.drawing_number, "MRS-326-CJY-CS-RRC6-SHD-2003");
  EXPECT_EQ(i.title, "LEVEL 2 FRAMING PLAN");
  EXPECT_EQ(classify_from_text({"SECTION A-A", "KEY PLAN"}, "s").kind, "section");
  EXPECT_EQ(normalise_storey("2ND STOREY PLAN"), "L2");
  EXPECT_EQ(normalise_storey("L03"), "L3");
  EXPECT_EQ(normalise_storey("BASEMENT PLAN"), "B1");
  EXPECT_EQ(normalise_storey("ROOF PLAN"), "RF");
  EXPECT_EQ(normalise_storey("GENERAL NOTES"), "");
}

TEST(AgentLoop, StepLimitAndReadOnlyTools) {
  Rig rig("mcc_job_loop.mccbim");
  MockServer srv([](const json&) { return reply_tool("get_model_summary", "{}"); });
  VlmClient client(srv.config());
  AgentLoop loop(rig.server, client, ToolMode::ToolCalling);
  json ro = loop.tools_for(Purpose::Answer);
  for (const auto& t : ro) EXPECT_NE(t["name"], "place_columns");
  EXPECT_GT(ro.size(), 4u);
  std::vector<ChatMessage> h{ChatMessage::system("s"), ChatMessage::user("loop forever")};
  int calls = 0;
  LoopResult r = loop.run(h, ro, 3, nullptr, {.on_tool = [&](const ToolCall&, const json&) { ++calls; }});
  EXPECT_EQ(r.status, LoopResult::Status::StepLimit);
  EXPECT_EQ(calls, 3);
}

// A change asked for in chat reaches the draft, never the model.
TEST(AgentLoop, ChatChangesRunOnTheDraft) {
  Rig rig("mcc_job_draft.mccbim");
  int round = 0;
  MockServer srv([&](const json&) { return round++ ? reply_text("Prepared.") : reply_tool("create_levels", R"({"levels":[{"name":"L9","elevation":99000}]})"); });
  VlmClient client(srv.config());
  AgentLoop loop(rig.server, client, ToolMode::ToolCalling);
  DraftEdits draft(rig.doc, 0.7);
  std::vector<ChatMessage> h{ChatMessage::system("s"), ChatMessage::user("add level L9")};
  LoopEvents ev;
  ev.run_instead = [&](const ToolCall& c) { return draft.call(c); };
  EXPECT_EQ(loop.run(h, loop.tools_for(Purpose::Answer, true), 5, nullptr, ev).status, LoopResult::Status::Answered);
  EXPECT_FALSE(rig.doc.find_level("L9"));
  EXPECT_EQ(draft.changes(), 1u);
  apply_edit(rig.server, rig.doc, draft.proposal("add level L9"), "", 0);
  EXPECT_TRUE(rig.doc.find_level("L9"));
  for (const auto& t : loop.tools_for(Purpose::Build)) EXPECT_NE(t["name"], "undo");
}

TEST(JobRunner, OneBadItemDoesNotStopTheJob) {
  Rig rig("mcc_job_run.mccbim");
  MockServer srv(scripted);
  VlmClient client(srv.config());
  auto job = rig.job_with({"Column", "Beam", "Slab", "Wall"});
  JobRunner runner = rig.runner(&client, online_caps());
  std::atomic<bool> pause{false};
  EXPECT_EQ(runner.run(job, pause), JobRunner::Outcome::Finished);

  auto items = rig.store->items(job);
  ASSERT_EQ(items.size(), 4u);
  EXPECT_EQ(items[0].status, "done");
  EXPECT_EQ(items[1].status, "uncertain");  // invalid tool calls twice
  EXPECT_EQ(items[2].status, "skipped");    // nothing on the sheet
  EXPECT_EQ(items[3].status, "done");       // the job kept going after the failure
  EXPECT_EQ(rig.count(model::Category::Column), 2);
  EXPECT_EQ(rig.count(model::Category::Wall), 1);

  // confidence 0.5 < 0.7: stored Unverified although the model said Verified
  int unverified = 0;
  for (const auto* e : rig.doc.elements(model::Category::Column)) unverified += e->provenance.status == model::Status::Unverified;
  EXPECT_EQ(unverified, 1);

  auto open = rig.store->uncertainties(job, "open");
  ASSERT_EQ(open.size(), 2u);  // the unverified column, and the failed beam item
  EXPECT_EQ(open[0].element_ids.size(), 1u);
  EXPECT_NE(open[1].question.find("could not finish"), std::string::npos);

  json rep = runner.report(job);
  EXPECT_EQ(rep["item_counts"]["done"], 2);
  std::string text = JobRunner::report_text(rep);
  EXPECT_NE(text.find("2 open question(s)"), std::string::npos) << text;
  EXPECT_EQ(rig.store->job(job)->status, "done");
}

TEST(JobRunner, ResumeAfterCrashDoesNotDuplicate) {
  Rig rig("mcc_job_resume.mccbim");
  MockServer srv(scripted);
  VlmClient client(srv.config());
  auto job = rig.job_with({"Column"});
  // Simulate a crash mid-item: the item is "running" and left three partial columns behind.
  auto item = rig.store->next_pending(job);
  rig.store->set_item_status(item->id, "running");
  json partial = {{"step_id", item->key},
                  {"columns", {{{"type", "C1 800x800"}, {"base_level", "L2"}, {"top_level", "L3"}, {"x", 3000}, {"y", 0}, {"key", "old-1"}},
                               {{"type", "C1 800x800"}, {"base_level", "L2"}, {"top_level", "L3"}, {"x", 5000}, {"y", 0}, {"key", "old-2"}},
                               {{"type", "C1 800x800"}, {"base_level", "L2"}, {"top_level", "L3"}, {"at_grid", {"A", "1"}}, {"key", "col-L2-A1"}}}}};
  rig.server.call_tool("place_columns", partial);
  ASSERT_EQ(rig.count(model::Category::Column), 3);

  JobRunner runner = rig.runner(&client, online_caps());
  auto recovered = runner.recover(job);
  ASSERT_EQ(recovered.size(), 1u);
  std::atomic<bool> pause{false};
  runner.run(job, pause);
  EXPECT_EQ(rig.count(model::Category::Column), 2);  // partial work cleared, then rebuilt once
  for (const auto* e : rig.doc.elements(model::Category::Column)) EXPECT_EQ(e->key.rfind("old-", 0), std::string::npos);
  EXPECT_EQ(rig.store->items(job)[0].status, "done");
  EXPECT_EQ(rig.store->items(job)[0].attempts, 1);
}

TEST(JobRunner, PauseBetweenItems) {
  Rig rig("mcc_job_pause.mccbim");
  MockServer srv(scripted);
  VlmClient client(srv.config());
  auto job = rig.job_with({"Column", "Wall"});
  std::atomic<bool> pause{true};
  JobRunner runner = rig.runner(&client, online_caps());
  EXPECT_EQ(runner.run(job, pause), JobRunner::Outcome::Paused);
  EXPECT_EQ(rig.store->status_counts(job)["pending"], 2);

  RunnerHooks h;
  h.item_changed = [&](const WorkItem& w) {
    if (w.status == "done") pause = true;  // pause right after the first item completes
  };
  pause = false;
  JobRunner r2(rig.server, rig.jobs_ctx, *rig.store, &client, online_caps(), {}, h);
  EXPECT_EQ(r2.run(job, pause), JobRunner::Outcome::Paused);
  EXPECT_EQ(rig.store->status_counts(job)["done"], 1);
  EXPECT_EQ(rig.store->status_counts(job)["pending"], 1);
  EXPECT_EQ(rig.store->job(job)->status, "paused");
  pause = false;
  JobRunner r3 = rig.runner(&client, online_caps());
  EXPECT_EQ(r3.run(job, pause), JobRunner::Outcome::Finished);
  EXPECT_EQ(rig.store->status_counts(job)["done"], 2);
}

TEST(JobRunner, OfflineModelPausesWithoutLosingTheItem) {
  Rig rig("mcc_job_offline.mccbim");
  VlmConfig cfg;
  cfg.base_url = "http://127.0.0.1:" + std::to_string(dead_port()) + "/v1";
  VlmClient client(cfg);
  auto job = rig.job_with({"Column"});
  JobRunner runner = rig.runner(&client, online_caps());  // probe said online; the endpoint has gone away since
  std::atomic<bool> pause{false};
  EXPECT_EQ(runner.run(job, pause), JobRunner::Outcome::Offline);
  EXPECT_EQ(rig.store->items(job)[0].status, "pending");
  EXPECT_TRUE(rig.store->uncertainties(job).empty());
}

TEST(JobRunner, MissingLevelBecomesAQuestionWithoutCallingTheModel) {
  Rig rig("mcc_job_level.mccbim");
  MockServer srv(scripted);
  VlmClient client(srv.config());
  auto job = rig.job_with({"Column"}, "L9");
  JobRunner runner = rig.runner(&client, online_caps());
  std::atomic<bool> pause{false};
  runner.run(job, pause);
  EXPECT_EQ(rig.store->items(job)[0].status, "uncertain");
  EXPECT_TRUE(srv.requests.empty());
  auto open = rig.store->uncertainties(job, "open");
  ASSERT_EQ(open.size(), 1u);
  EXPECT_NE(open[0].question.find("L9"), std::string::npos);
}

// Live run, qwen3.5:4b: the model opened a step and never committed it, which blocked later tools.
TEST(JobRunner, StepsAreTheRunnersNotTheAgents) {
  Rig rig("mcc_job_steps.mccbim");
  MockServer srv(scripted);
  VlmClient client(srv.config());
  AgentLoop loop(rig.server, client, ToolMode::ToolCalling);
  for (const auto& t : loop.tools_for(Purpose::Build)) {
    EXPECT_NE(t["name"], "begin_step");
    EXPECT_NE(t["name"], "commit_step");
  }
  // a stray open step (e.g. from an external MCP client) is closed before work starts
  rig.server.call_tool("begin_step", {{"step_id", "stray"}});
  ASSERT_TRUE(rig.doc.in_step());
  auto job = rig.job_with({"Column"});
  JobRunner runner = rig.runner(&client, online_caps());
  std::atomic<bool> pause{false};
  runner.run(job, pause);
  EXPECT_FALSE(rig.doc.in_step());
  EXPECT_EQ(rig.store->items(job)[0].status, "done");
  EXPECT_EQ(rig.count(model::Category::Column), 2);
}

// Live run, qwen3.5:4b on a plan-only set: the levels item ended without levels and without a question.
// Since D14 (incomplete drawings) the levels are built on an assumed storey height and the build goes on.
TEST(JobRunner, MissingLevelsAreAssumedAskedForOnceAndTheBuildContinues) {
  Rig rig("mcc_job_levels.mccbim");
  MockServer srv([](const json&) { return reply_text("Here is an overview of the grid on this sheet..."); });  // never creates levels
  VlmClient client(srv.config());
  auto job = rig.store->create_job(json::object());
  WorkItem lv;
  lv.kind = "levels";
  lv.key = "levels";
  lv.category = "Level";
  lv.title = "Create levels L5";
  std::vector<WorkItem> items{lv};
  for (const char* c : {"Column", "Beam"}) {
    WorkItem w;
    w.kind = "elements";
    w.storey = "L5";
    w.category = c;
    w.sheet_id = "S1";
    w.key = std::string("L5:") + c + ":S1";
    w.title = std::string("Build L5 ") + c;
    items.push_back(w);
  }
  rig.store->add_items(job, items);
  JobRunner runner = rig.runner(&client, online_caps());
  std::atomic<bool> pause{false};
  runner.run(job, pause);
  auto all = rig.store->items(job);
  EXPECT_EQ(all[0].status, "done");
  EXPECT_NE(all[1].status, "uncertain");  // not blocked: the element items ran (this mock model builds nothing)
  EXPECT_NE(all[2].status, "uncertain");
  const model::Level* l5 = rig.doc.find_level("L5");
  const model::Level* l6 = rig.doc.find_level("L6");
  ASSERT_TRUE(l5 && l6);
  EXPECT_DOUBLE_EQ(l5->elevation, 17000);  // the rig has L3 at 9000: + 2 x 4000
  EXPECT_DOUBLE_EQ(l6->elevation, 21000);  // the level above
  for (const char* n : {"L5", "L6"}) {
    auto q = rig.server.call_tool("query_elements", {{"category", "Level"}, {"status", "Unverified"}})["structuredContent"];
    EXPECT_EQ(q.value("count", 0), 2) << n;
  }
  auto open = rig.store->uncertainties(job, "open");
  ASSERT_EQ(open.size(), 1u) << open[0].question;  // one question naming the guess
  EXPECT_NE(open[0].question.find("L5"), std::string::npos);
  EXPECT_NE(open[0].question.find("17000"), std::string::npos);
  EXPECT_EQ(open[0].element_ids.size(), 2u);

  // the user's answer corrects the guess in place (no "level already exists")
  std::string done = create_stated_levels(rig.server, extract_levels("L5 is at 18000 mm, L6 at 22500 mm"), "lesson-1", "L5 is at 18000 mm, L6 at 22500 mm");
  EXPECT_NE(done.find("corrected"), std::string::npos) << done;
  EXPECT_DOUBLE_EQ(rig.doc.find_level("L5")->elevation, 18000);
  EXPECT_DOUBLE_EQ(rig.doc.find_level("L6")->elevation, 22500);
  auto q = rig.server.call_tool("query_elements", {{"category", "Level"}, {"status", "Unverified"}})["structuredContent"];
  EXPECT_EQ(q.value("count", -1), 0);
}

TEST(JobRunner, LevelMovedAboveAWallTopFlagsTheWall) {
  // Live run, Gemma: a wall L2 -> RF built while L2 was a guess at 550 mm and RF at 875; the answer moved L2 to 4500.
  Rig rig("mcc_job_inverted.mccbim");
  rig.server.call_tool("create_levels", {{"step_id", "levels"},
                                         {"levels", json::array({{{"name", "L7"}, {"elevation", 30000}, {"confidence", 0.3}},
                                                                 {{"name", "L8"}, {"elevation", 30500}, {"confidence", 0.3}}})}});
  rig.server.call_tool("define_type", {{"types", json::array({{{"name", "W9 200"}, {"category", "Wall"}, {"profile", {{"kind", "thickness"}, {"thickness", 200}}}}})}});
  json w = rig.server.call_tool("create_walls", {{"step_id", "walls"}, {"confidence", 0.9}, {"evidence", json::array({{{"sheet_id", "S"}, {"quote", "RC WALL"}}})},
                                                 {"walls", json::array({{{"type", "W9 200"}, {"base_level", "L7"}, {"top_level", "L8"}, {"start", {0, 0}}, {"end", {3000, 0}}}})}});
  ASSERT_EQ(w["structuredContent"]["ok_count"], 1) << w.dump();
  const auto wall_id = w["structuredContent"]["results"][0]["element_id"].get<std::int64_t>();
  EXPECT_TRUE(elements_not_above_base(rig.server).empty());

  std::string done = create_stated_levels(rig.server, extract_levels("L7 is at 34500 mm"), "lesson-1", "L7 is at 34500 mm");
  EXPECT_NE(done.find("top level at or below their base"), std::string::npos) << done;
  EXPECT_EQ(elements_not_above_base(rig.server), std::vector<std::int64_t>{wall_id});
  EXPECT_EQ(rig.doc.find(wall_id)->provenance.status, model::Status::Unverified);
}

TEST(JobRunner, CannotAnswerKeepsTheGuessAsAssumed) {
  Rig rig("mcc_job_assumed.mccbim");
  rig.server.call_tool("create_levels", {{"step_id", "levels"},
                                         {"levels", json::array({{{"name", "L9"}, {"elevation", 40000}, {"confidence", 0.3}, {"status", "Unverified"}}})}});
  auto created = rig.server.call_tool("query_elements", {{"category", "Level"}, {"status", "Unverified"}})["structuredContent"]["elements"];
  ASSERT_EQ(created.size(), 1u);
  const model::ElementId id = created[0]["id"];
  EXPECT_EQ(mark_assumed(rig.server, json::array({id}), "assume-1"), 1);
  const auto* e = rig.doc.find(id);
  EXPECT_EQ(e->provenance.status, model::Status::Assumed);  // stays Assumed although confidence 0.3 < threshold
  EXPECT_DOUBLE_EQ(std::get<model::Level>(e->data).elevation, 40000);
  json s = rig.server.call_tool("get_model_summary", json::object())["structuredContent"];
  EXPECT_EQ(s.value("assumed", 0), 1);
  EXPECT_EQ(s.value("unverified", 0), 0);
}

TEST(Incomplete, LevelGuessesFollowKnownLevels) {
  auto g = guess_levels({{"L1", 0}, {"L2", 4500}}, {"L2", "L3", "L4"}, 4000);
  ASSERT_EQ(g.size(), 3u);  // L3, L4 and the level above (L5)
  EXPECT_EQ(g[0].name, "L3");
  EXPECT_DOUBLE_EQ(g[0].elevation_mm, 8500);
  EXPECT_DOUBLE_EQ(g[1].elevation_mm, 12500);
  EXPECT_EQ(g[2].name, "L5");
  EXPECT_DOUBLE_EQ(g[2].elevation_mm, 16500);
  auto b = guess_levels({}, {"B1"}, 3500);
  ASSERT_EQ(b.size(), 2u);
  EXPECT_DOUBLE_EQ(b[0].elevation_mm, -3500);
  EXPECT_EQ(b[1].name, "RF");
  EXPECT_DOUBLE_EQ(b[1].elevation_mm, 0);
  EXPECT_TRUE(guess_levels({{"L2", 4000}, {"L3", 8000}}, {"L2"}, 4000).empty());  // nothing missing
}

TEST(Incomplete, CannotAnswerPhrases) {
  for (const char* t : {"I don't know", "dont know", "No idea", "not sure", "can't tell from the drawings", "Not available", "unknown", "N/A",
                        "I don\xE2\x80\x99t know"})
    EXPECT_TRUE(is_cannot_answer(t)) << t;
  for (const char* t : {"L2 is at 4500 mm", "not sure, about 4500", "C1 is 800x800", "yes"}) EXPECT_FALSE(is_cannot_answer(t)) << t;
}

// Live run, qwen3.5:4b: work items called set_properties on elements they had not built (a grid line).
TEST(JobRunner, WorkItemMayOnlyEditItsOwnElements) {
  model::Document doc;
  mcp::McpServer server("t", "1");
  JobToolContext ctx;
  mcp::ModelToolHooks hooks;
  hooks.edit_scope = [&] {
    std::lock_guard lk(ctx.mu);
    return ctx.item_key;
  };
  mcp::register_model_tools(server, doc, hooks);
  server.call_tool("create_levels", {{"step_id", "setup"}, {"levels", {{{"name", "L1"}, {"elevation", 0}}}}});
  json g = server.call_tool("create_grids", {{"step_id", "grids:S1"}, {"grids", {{{"label", "A"}, {"start", {0, 0}}, {"end", {0, 9000}}}}}});
  auto grid_id = g["structuredContent"]["results"][0]["element_id"];
  {
    std::lock_guard lk(ctx.mu);
    ctx.item_key = "L1:Column:S1";  // a column work item is running
  }
  json edit = server.call_tool("set_properties", {{"updates", {{{"element_id", grid_id}, {"data", {{"label", "Z"}}}}}}});
  EXPECT_EQ(edit["structuredContent"]["error_count"], 1);
  EXPECT_NE(edit["structuredContent"]["results"][0]["error"].get<std::string>().find("not built in this work item"), std::string::npos);
  EXPECT_EQ(server.call_tool("delete_elements", {{"ids", {grid_id}}})["structuredContent"]["error_count"], 1);
  EXPECT_EQ(std::get<model::Grid>(doc.find(grid_id.get<model::ElementId>())->data).label, "A");
  {
    std::lock_guard lk(ctx.mu);
    ctx.item_key.clear();  // outside a work item (e.g. applying a confirmed lesson): allowed
  }
  EXPECT_EQ(server.call_tool("set_properties", {{"updates", {{{"element_id", grid_id}, {"status", "Verified"}}}}})["structuredContent"]["ok_count"], 1);
}

TEST(JobTools, RecordUncertaintyAndJobState) {
  Rig rig("mcc_job_tools.mccbim");
  auto job = rig.job_with({"Column"});
  rig.jobs_ctx.job_id = job;
  json r = rig.server.call_tool("record_uncertainty", {{"question", "Is C3 800x800 or 900x900?"}, {"best_guess", "800x800"}});
  EXPECT_FALSE(r["isError"]);
  json state = rig.server.call_tool("get_job_state", json::object())["structuredContent"];
  EXPECT_EQ(state["job"]["id"], job);
  EXPECT_EQ(state["open_questions"].size(), 1u);
  EXPECT_EQ(state["open_questions"][0]["best_guess"], "800x800");
}

TEST(JobRunner, GridItemFromReferenceSheet) {
  const fs::path root = core::from_utf8(MCC_SOURCE_DIR);
  const fs::path pdf = root / "data" / "test-plan" / "MRS-326-CJY-CS-RRC6-SHD-2003 - RRC6-00.pdf";
  auto cfgf = core::load_config(root);
  Rig rig("mcc_job_grid.mccbim");
  rig.drawings.grid_cfg = {cfgf.path("/grid_detector/python"_json_pointer, "vendor/.venv-grid/Scripts/python.exe"),
                           cfgf.path("/grid_detector/script"_json_pointer, "scripts/grid_detect_json.py")};
  if (!fs::exists(pdf) || !fs::exists(rig.drawings.grid_cfg.python)) GTEST_SKIP() << "reference sheet or grid venv missing";
  // a model without the rig's sample grid
  rig.doc.begin_step("rm");
  for (auto* g : rig.doc.elements(model::Category::Grid)) rig.doc.remove(g->id);
  rig.doc.commit_step();

  auto sheet = rig.drawings.sheets.add_file(pdf).at(0);
  auto job = rig.store->create_job(json::object());
  WorkItem w;
  w.kind = "grids";
  w.category = "Grid";
  w.sheet_id = sheet;
  w.key = "grids:" + sheet;
  w.title = "grid";
  rig.store->add_items(job, {w});
  JobRunner runner = rig.runner(nullptr, CapabilityReport{});  // grids need no model at all
  std::atomic<bool> pause{false};
  runner.run(job, pause);
  EXPECT_EQ(rig.store->items(job)[0].status, "done");
  EXPECT_EQ(rig.count(model::Category::Grid), 11);
  for (const auto* g : rig.doc.elements(model::Category::Grid)) {
    EXPECT_EQ(g->provenance.status, model::Status::Verified);
    EXPECT_EQ(g->provenance.evidence.at(0).sheet_id, sheet);
  }
  EXPECT_TRUE(rig.store->uncertainties(job, "open").empty());

  // The sheet digest a column item gets: sizes on the plan placed at grid intersections (detect_grids is cached now).
  json grid = rig.server.call_tool("detect_grids", {{"sheet_id", sheet}})["structuredContent"];
  GridFrame frame = grid_frame(grid);
  ASSERT_TRUE(frame.ok());
  json hits = rig.server.call_tool("search_text", {{"pattern", category_text_pattern("Column")}, {"regex", true}, {"sheet_id", sheet}, {"limit", 600}})
                  ["structuredContent"]["hits"];
  std::string digest = sheet_digest(hits, frame);
  EXPECT_NE(digest.find("\"400x400\""), std::string::npos) << digest;
  EXPECT_NE(digest.find("nearest grid intersection"), std::string::npos) << digest;
}

TEST(SheetDigest, TextIsPlacedOnTheGrid) {
  // Two V lines 100 pt apart = 8400 mm; two H lines (sheet y grows downward, model y upward).
  json grid = {{"lines", {{{"label", "A"}, {"axis", "V"}, {"position_pt", 100}},
                          {{"label", "B"}, {"axis", "V"}, {"position_pt", 200}},
                          {{"label", "1"}, {"axis", "H"}, {"position_pt", 500}},
                          {{"label", "2"}, {"axis", "H"}, {"position_pt", 400}}}},
               {"model_grids", {{{"label", "A"}, {"axis", "V"}, {"start", {0, -1000}}},
                                {{"label", "B"}, {"axis", "V"}, {"start", {8400, -1000}}},
                                {{"label", "1"}, {"axis", "H"}, {"start", {-1000, 0}}},
                                {{"label", "2"}, {"axis", "H"}, {"start", {-1000, 8400}}}}}};
  GridFrame f = grid_frame(grid);
  ASSERT_TRUE(f.ok());
  auto mm = f.to_mm(200, 400);
  ASSERT_TRUE(mm);
  EXPECT_NEAR((*mm)[0], 8400, 1e-6);
  EXPECT_NEAR((*mm)[1], 8400, 1e-6);
  json hits = {{{"text", "C1 400x400"}, {"bbox", {101, 498, 103, 500}}},   // beside A/1
               {{"text", "C1 400x400"}, {"bbox", {199, 401, 201, 403}}},   // beside B/2
               {{"text", "C1 = 400x400 RC COLUMN"}, {"bbox", {900, 900, 950, 910}}}};  // the legend, far off the grid
  std::string d = sheet_digest(hits, f);
  EXPECT_NE(d.find("\"C1 400x400\" x2: [\"A\",\"1\"]"), std::string::npos) << d;
  EXPECT_NE(d.find("[\"B\",\"2\"]"), std::string::npos) << d;
  EXPECT_NE(d.find("elsewhere on the sheet"), std::string::npos) << d;
  EXPECT_NE(d.find("RC COLUMN"), std::string::npos) << d;
  EXPECT_TRUE(sheet_digest(json::array(), f).empty());
  EXPECT_FALSE(grid_frame(json{{"refused", true}}).ok());
}

TEST(Provenance, VerifiedWithoutEvidenceIsStoredUnverified) {
  // Live run, Gemma-SEA-LION 4B: it created L2 at 550 mm "Verified", confidence 1.0, with no evidence at all.
  Rig rig("mcc_job_prov.mccbim");
  json r = rig.server.call_tool("create_levels", {{"levels", {{{"name", "L7"}, {"elevation", 30000}},
                                                               {{"name", "L8"}, {"elevation", 34000}, {"evidence", {{{"sheet_id", "S1"}, {"quote", "L8 +34.000"}}}}}}}});
  ASSERT_EQ(r["structuredContent"]["ok_count"], 2);
  auto status_of = [&](const char* name) {
    for (const auto* e : rig.doc.elements(model::Category::Level))
      if (std::get<model::Level>(e->data).name == name) return e->provenance.status;
    return model::Status::Assumed;
  };
  EXPECT_EQ(status_of("L7"), model::Status::Unverified);
  EXPECT_EQ(status_of("L8"), model::Status::Verified);
}

namespace {
std::string last_user_text(const json& req) {
  const auto& m = req["messages"];
  for (auto it = m.rbegin(); it != m.rend(); ++it)
    if ((*it).value("role", "") == "user") {
      const auto& c = (*it)["content"];
      return c.is_string() ? c.get<std::string>() : c.dump();
    }
  return {};
}
json wall_args(const std::string& step) {
  return {{"step_id", step},
          {"walls", {{{"type", "W1 300"}, {"base_level", "L2"}, {"top_level", "L3"}, {"start", {0, 4000}}, {"end", {4000, 4000}}, {"key", "wall-L2-1"},
                      {"evidence", {{{"sheet_id", "S1"}, {"quote", "W1"}}}}}}}};
}
}  // namespace

TEST(Steering, ToolCallWrittenAsTextIsRun) {
  // Live run, Gemma-SEA-LION 4B: "Here's the corrected call: ```{"name": "place_columns", ...}```" and no tool call.
  Rig rig("mcc_job_textcall.mccbim");
  MockServer srv([](const json& req) {
    if (last_role(req) == "tool") return reply_text("Built 1 wall.");
    return reply_text("I apologize. Here's the corrected call:\n```\n{\"name\": \"create_walls\", \"arguments\": " + wall_args("L2:Wall:S1").dump() +
                      "}\n```");
  });
  VlmClient client(srv.config());
  auto job = rig.job_with({"Wall"});
  JobRunner runner = rig.runner(&client, online_caps());
  std::atomic<bool> pause{false};
  runner.run(job, pause);
  EXPECT_EQ(rig.store->items(job)[0].status, "done");
  EXPECT_EQ(rig.count(model::Category::Wall), 1);

  json tools = json::array({{{"name", "create_walls"}, {"inputSchema", {{"type", "object"}}}}});
  EXPECT_TRUE(ToolCaller::tool_calls_in_text("The grid is {\"A\": 1}. No calls here.", tools).empty());
  auto calls = ToolCaller::tool_calls_in_text("{\"function\": {\"name\": \"create_walls\", \"arguments\": \"{\\\"walls\\\": []}\"}}", tools);
  ASSERT_EQ(calls.size(), 1u);
  EXPECT_TRUE(calls[0].arguments.contains("walls"));
}

TEST(Steering, AnnouncedWorkIsSentBackOnceToBuild) {
  // Live run, Gemma-SEA-LION 4B: "Now, let's create the slabs." as its final reply, nothing built.
  Rig rig("mcc_job_nudge.mccbim");
  MockServer srv([](const json& req) {
    if (last_role(req) == "tool") return reply_text("Built 1 wall.");
    if (last_user_text(req).find("NONE") != std::string::npos) return reply_tool("create_walls", wall_args("L2:Wall:S1").dump());
    return reply_text("I defined the wall types. Now, let's create the walls.");
  });
  VlmClient client(srv.config());
  auto job = rig.job_with({"Wall"});
  JobRunner runner = rig.runner(&client, online_caps());
  std::atomic<bool> pause{false};
  runner.run(job, pause);
  EXPECT_EQ(rig.store->items(job)[0].status, "done");
  EXPECT_EQ(rig.count(model::Category::Wall), 1);
}

TEST(Steering, NoneMeansNoneAndIsNotNudged) {
  Rig rig("mcc_job_none.mccbim");
  MockServer srv([](const json&) { return reply_text("NONE: the sheet shows no walls."); });
  VlmClient client(srv.config());
  auto job = rig.job_with({"Wall"});
  JobRunner runner = rig.runner(&client, online_caps());
  std::atomic<bool> pause{false};
  runner.run(job, pause);
  EXPECT_EQ(rig.store->items(job)[0].status, "skipped");
  EXPECT_EQ(srv.requests.size(), 1u);
}

TEST(Steering, SearchingUntilTheLimitIsToldToBuild) {
  // Live run, qwen3.5:4b: search_text for 12 rounds, never a build tool.
  Rig rig("mcc_job_rounds.mccbim");
  MockServer srv([](const json& req) {
    if (last_role(req) == "tool" && first_user_text(req) != last_user_text(req) && last_user_text(req).find("Stop searching") != std::string::npos)
      return reply_text("Built 1 wall.");
    if (last_user_text(req).find("Stop searching") != std::string::npos) return reply_tool("create_walls", wall_args("L2:Wall:S1").dump());
    return reply_tool("get_model_summary", "{}");
  });
  VlmClient client(srv.config());
  auto job = rig.job_with({"Wall"});
  JobRunner runner = rig.runner(&client, online_caps());  // 6 rounds: told at round 2
  std::atomic<bool> pause{false};
  runner.run(job, pause);
  EXPECT_EQ(rig.count(model::Category::Wall), 1);
  EXPECT_EQ(rig.store->items(job)[0].status, "done");
}

TEST(Provenance, CallLevelEvidenceAppliesToEveryElement) {
  // Live run, Gemma-SEA-LION 4B: per-element evidence made every turn run past the token cap.
  Rig rig("mcc_job_calllevel.mccbim");
  json r = rig.server.call_tool("place_columns",
                                {{"step_id", "L2:Column:S1"},
                                 {"confidence", 0.9},
                                 {"evidence", {{{"sheet_id", "S1"}, {"quote", "C1 800x800"}}}},
                                 {"columns", {{{"type", "C1 800x800"}, {"base_level", "L2"}, {"top_level", "L3"}, {"at_grid", {"A", "1"}}},
                                              {{"type", "C1 800x800"}, {"base_level", "L2"}, {"top_level", "L3"}, {"at_grid", {"B", "1"}}, {"confidence", 0.4}}}}});
  ASSERT_EQ(r["structuredContent"]["ok_count"], 2) << r.dump();
  int verified = 0, unverified = 0;
  for (const auto* e : rig.doc.elements(model::Category::Column)) {
    EXPECT_EQ(e->provenance.evidence.at(0).quote, "C1 800x800");
    (e->provenance.status == model::Status::Verified ? verified : unverified)++;
  }
  EXPECT_EQ(verified, 1);
  EXPECT_EQ(unverified, 1);  // its own 0.4 wins over the call's 0.9
}

TEST(AgentLoop, RoundsThatMakeProgressDoNotCount) {
  Rig rig("mcc_job_progress.mccbim");
  MockServer srv([](const json&) { return reply_tool("get_model_summary", "{}"); });
  VlmClient client(srv.config());
  AgentLoop loop(rig.server, client, ToolMode::ToolCalling);
  std::vector<ChatMessage> h{ChatMessage::system("s"), ChatMessage::user("loop forever")};
  int calls = 0;
  LoopEvents ev;
  ev.on_tool = [&](const ToolCall&, const json&) { ++calls; };
  ev.made_progress = [&] { return calls <= 4; };  // the first 4 rounds build something
  ev.max_total_rounds = 20;
  LoopResult r = loop.run(h, loop.tools_for(Purpose::Answer), 3, nullptr, ev);
  EXPECT_EQ(r.status, LoopResult::Status::StepLimit);
  EXPECT_EQ(calls, 7);  // 4 with progress + 3 without
  EXPECT_NE(r.text.find("without progress"), std::string::npos) << r.text;

  // a model that builds every round still stops at the overall cap
  calls = 0;
  ev.made_progress = [] { return true; };
  ev.max_total_rounds = 5;
  std::vector<ChatMessage> h2{ChatMessage::system("s"), ChatMessage::user("loop forever")};
  r = loop.run(h2, loop.tools_for(Purpose::Answer), 3, nullptr, ev);
  EXPECT_EQ(calls, 5);
  EXPECT_NE(r.text.find("in all"), std::string::npos) << r.text;
}

TEST(JobRunner, UnfinishedItemLeavesItsElementsUnverified) {
  Rig rig("mcc_job_unfinished.mccbim");
  // Builds one more well-evidenced wall every round and never says it is done.
  MockServer srv([](const json& req) {
    int n = int(req["messages"].size());
    json args = {{"step_id", "L2:Wall:S1"},
                 {"confidence", 0.9},
                 {"evidence", {{{"sheet_id", "S1"}, {"quote", "W1"}}}},
                 {"walls", {{{"type", "W1 300"}, {"base_level", "L2"}, {"top_level", "L3"}, {"start", {0, 100.0 * n}}, {"end", {4000, 100.0 * n}}}}}};
    return reply_tool("create_walls", args.dump());
  });
  VlmClient client(srv.config());
  auto job = rig.job_with({"Wall"});
  JobRunner runner = rig.runner(&client, online_caps());  // 6 idle rounds, 18 in all
  std::atomic<bool> pause{false};
  runner.run(job, pause);
  EXPECT_EQ(rig.store->items(job)[0].status, "uncertain");
  EXPECT_GT(rig.count(model::Category::Wall), 6);  // building rounds did not use up the limit
  for (const auto* e : rig.doc.elements(model::Category::Wall)) EXPECT_EQ(e->provenance.status, model::Status::Unverified);
}

TEST(JobRunner, JsonObjectInProseOrFence) {
  EXPECT_EQ(json_object_in("Comparing the two images...\n```json\n{\"ok\": false, \"missing\": [\"C at A-1\"]}\n```")["missing"][0], "C at A-1");
  EXPECT_TRUE(json_object_in("The model matches the drawing.").is_null());
  EXPECT_TRUE(json_object_in("{not json}").is_null());
}

TEST(ModelTools, DiagonalBeamIsMarkedUnverified) {
  Rig rig("mcc_job_beams.mccbim");
  rig.server.call_tool("define_type", {{"types", {{{"name", "B1 300x600"}, {"category", "Beam"}, {"profile", {{"kind", "rectangle"}, {"width", 300}, {"depth", 600}}}}}}});
  json r = rig.server.call_tool(
      "create_beams",
      {{"confidence", 0.9},
       {"evidence", {{{"sheet_id", "S1"}, {"quote", "B1"}}}},
       {"beams",
        {{{"type", "B1 300x600"}, {"level", "L2"}, {"start", {{"grid", {"A", "1"}}}}, {"end", {{"grid", {"A", "2"}}}}},
         {{"type", "B1 300x600"}, {"level", "L2"}, {"start", {{"grid", {"A", "1"}}}}, {"end", {{"grid", {"B", "2"}}}}}}}});
  auto rows = r["structuredContent"]["results"];
  ASSERT_EQ(rows.size(), 2u);
  EXPECT_FALSE(rows[0].contains("note"));
  EXPECT_NE(rows[1].value("note", "").find("not parallel"), std::string::npos);
  auto status = [&](int i) { return rig.doc.find(rows[i]["element_id"].get<model::ElementId>())->provenance.status; };
  EXPECT_EQ(status(0), model::Status::Verified);
  EXPECT_EQ(status(1), model::Status::Unverified);
}

TEST(JobRunner, WallsLeaveTheColumnsAlone) {
  Rig rig("mcc_job_columns_stay.mccbim");
  MockServer srv(scripted);
  VlmClient client(srv.config());
  auto job = rig.job_with({"Column", "Wall"});
  JobRunner runner = rig.runner(&client, online_caps());
  std::atomic<bool> pause{false};
  runner.run(job, pause);
  EXPECT_EQ(rig.count(model::Category::Column), 2);
  EXPECT_EQ(rig.count(model::Category::Wall), 1);
}

TEST(JobRunner, RerunKeepsWhatTheUserEdited) {
  Rig rig("mcc_job_user_edit.mccbim");
  MockServer srv(scripted);
  rig.server.call_tool("place_columns", json::parse(columns_call("L2:Column:S1")));  // an earlier run of the same item
  auto before = rig.doc.elements(model::Category::Column);
  ASSERT_EQ(before.size(), 2u);
  const auto id = before[0]->id;
  model::set_property(rig.doc, {id}, "rotation_deg", "15");
  VlmClient client(srv.config());
  auto job = rig.job_with({"Column"});
  JobRunner runner = rig.runner(&client, online_caps());
  std::atomic<bool> pause{false};
  runner.run(job, pause);
  EXPECT_EQ(rig.count(model::Category::Column), 2);
  ASSERT_NE(rig.doc.find(id), nullptr);
  EXPECT_DOUBLE_EQ(std::get<model::Column>(rig.doc.find(id)->data).rotation_deg, 15);
}

TEST(JobRunner, SheetShowingWhatIsAlreadyBuiltIsDoneNotNudged) {
  Rig rig("mcc_job_overlap.mccbim");
  MockServer srv(scripted);
  rig.server.call_tool("place_columns", json::parse(columns_call("L2:Column:S0")));  // an overall plan built them first
  VlmClient client(srv.config());
  auto job = rig.job_with({"Column"});
  JobRunner runner = rig.runner(&client, online_caps());
  std::atomic<bool> pause{false};
  runner.run(job, pause);
  EXPECT_EQ(rig.count(model::Category::Column), 2);
  EXPECT_EQ(rig.store->items(job)[0].status, "done");
  for (const auto& l : rig.logs) EXPECT_EQ(l.find("nudged"), std::string::npos) << l;
}

// ---- the measured check: a plan with grid A/B x 1/2 at 100 mm per point and marked columns ----

namespace {

struct DrawnColumn {
  float x, y;  // PDF points: A = 100, B = 184; 1 = 110, 2 = 194 (up)
  const char* mark = "C1";
};

std::string add_plan(Rig& rig, const std::string& name, const std::vector<DrawnColumn>& columns) {
  drawing::DrawingSet init;  // ensures PDFium is initialised
  FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
  FPDF_PAGE page = FPDFPage_New(doc, 0, 400, 300);
  auto line = [&](float x0, float y0, float x1, float y1) {
    FPDF_PAGEOBJECT p = FPDFPageObj_CreateNewPath(x0, y0);
    FPDFPath_LineTo(p, x1, y1);
    FPDFPath_SetDrawMode(p, FPDF_FILLMODE_NONE, 1);
    FPDFPage_InsertObject(page, p);
  };
  for (float x : {100.f, 184.f}) line(x, 80, x, 220);
  for (float y : {110.f, 194.f}) line(80, y, 210, y);
  FPDF_FONT font = FPDFText_LoadStandardFont(doc, "Helvetica");
  for (const auto& c : columns) {
    FPDF_PAGEOBJECT p = FPDFPageObj_CreateNewRect(c.x - 4, c.y - 4, 8, 8);
    FPDFPath_SetDrawMode(p, FPDF_FILLMODE_WINDING, 1);
    FPDFPage_InsertObject(page, p);
    std::vector<unsigned short> u(c.mark, c.mark + std::string(c.mark).size());
    u.push_back(0);
    FPDF_PAGEOBJECT t = FPDFPageObj_CreateTextObj(doc, font, 4);
    FPDFText_SetText(t, u.data());
    FPDFPageObj_Transform(t, 1, 0, 0, 1, c.x + 6, c.y + 6);
    FPDFPage_InsertObject(page, t);
  }
  FPDFPage_GenerateContent(page);
  FPDF_ClosePage(page);
  struct Writer : FPDF_FILEWRITE {
    std::string data;
  } w;
  w.version = 1;
  w.WriteBlock = [](FPDF_FILEWRITE* self, const void* data, unsigned long size) -> int {
    static_cast<Writer*>(self)->data.append(static_cast<const char*>(data), size);
    return 1;
  };
  FPDF_SaveAsCopy(doc, &w, 0);
  FPDF_CloseDocument(doc);
  const fs::path file = fs::temp_directory_path() / (name + ".pdf");
  std::ofstream(file, std::ios::binary) << w.data;
  const std::string id = rig.drawings.sheets.add_file(file).at(0);
  drawing::GridResult g;
  auto add = [&](const char* label, char axis, double pt, double mm) {
    drawing::DetectedLine l;
    l.label = label, l.axis = axis, l.pos_pt = pt, l.ext0_pt = 80, l.ext1_pt = 210;
    g.lines.push_back(l);
    drawing::ModelGridLine m;
    m.label = label, m.axis = axis;
    (axis == 'V' ? m.start[0] : m.start[1]) = mm;
    (axis == 'V' ? m.end[0] : m.end[1]) = mm;
    g.model.push_back(m);
  };
  add("A", 'V', 100, 0), add("B", 'V', 184, 8400), add("2", 'H', 106, 8400), add("1", 'H', 190, 0);
  rig.drawings.grids[id] = g;
  return id;
}

WorkItem plan_item(const std::string& sheet, const std::string& kind = "elements") {
  WorkItem w;
  w.kind = kind, w.storey = "L2", w.category = "Column", w.sheet_id = sheet;
  w.key = kind + ":L2:Column:" + sheet;
  w.title = "Build L2 columns from " + sheet;
  return w;
}

// Builds A/1 and B/1 on its first turn, then only searches, as in the live run that left 62 questions.
json builds_two_then_wanders(const json& req) {
  for (const auto& m : req["messages"])
    if (m["role"] == "tool") return reply_tool("get_model_summary", "{}");
  return reply_tool("place_columns", json{{"columns",
                                           {{{"type", "C1 800x800"}, {"base_level", "L2"}, {"top_level", "L3"}, {"at_grid", {"A", "1"}}},
                                            {{"type", "C1 800x800"}, {"base_level", "L2"}, {"top_level", "L3"}, {"at_grid", {"B", "1"}}}}},
                                          {"confidence", 0.9},
                                          {"evidence", {{{"sheet_id", "S"}, {"quote", "C1"}}}}}
                                         .dump());
}

}  // namespace

TEST(MeasuredCheck, EverythingBuiltMeansNoQuestionThoughTheAgentNeverSaidSo) {
  Rig rig("mcc_job_measured1.mccbim");
  MockServer srv(builds_two_then_wanders);
  const auto s = add_plan(rig, "mcc_plan_a", {{100, 110}, {184, 110}});
  VlmClient client(srv.config());
  auto job = rig.store->create_job(json::object());
  rig.store->add_items(job, {plan_item(s), plan_item(s, "check")});
  JobRunner runner = rig.runner(&client, online_caps());
  std::atomic<bool> pause{false};
  runner.run(job, pause);
  EXPECT_EQ(rig.count(model::Category::Column), 2);
  EXPECT_TRUE(rig.store->uncertainties(job, "open").empty()) << rig.store->uncertainties(job, "open")[0].question;
  for (const auto& w : rig.store->items(job)) EXPECT_EQ(w.status, "done") << w.key << w.result.dump();
  for (const auto* e : rig.doc.elements(model::Category::Column)) EXPECT_EQ(e->provenance.status, model::Status::Verified);
}

TEST(MeasuredCheck, LeftOutColumnsArePlacedAndUnknownOnesAskedForOnce) {
  Rig rig("mcc_job_measured2.mccbim");
  MockServer srv(builds_two_then_wanders);
  // C1 at A/2 is 170 mm below the line; C7 has no type; B/1 is drawn 120 mm to the right of where the agent puts it
  const auto s = add_plan(rig, "mcc_plan_b", {{100, 110}, {185.2f, 110}, {100, 192.3f}, {184, 194, "C7"}});
  VlmClient client(srv.config());
  auto job = rig.store->create_job(json::object());
  rig.store->add_items(job, {plan_item(s), plan_item(s, "check")});
  JobRunner runner = rig.runner(&client, online_caps());
  std::atomic<bool> pause{false};
  runner.run(job, pause);
  auto columns = rig.doc.elements(model::Category::Column);
  ASSERT_EQ(columns.size(), 3u);
  auto at = [&](double x, double y) {
    return std::any_of(columns.begin(), columns.end(), [&](const model::Element* e) {
      const auto p = std::get<model::Column>(e->data).position;
      return std::hypot(p.x - x, p.y - y) < 15;
    });
  };
  EXPECT_TRUE(at(0, 8230));
  EXPECT_TRUE(at(8520, 0));
  auto open = rig.store->uncertainties(job, "open");
  ASSERT_EQ(open.size(), 1u);
  EXPECT_NE(open[0].question.find("L2 columns: 1 drawn but not in the model"), std::string::npos) << open[0].question;
  EXPECT_NE(open[0].question.find("C7 at B/2"), std::string::npos) << open[0].question;
}

TEST(MeasuredCheck, APartPlanOfWhatStandsAlreadyCostsNoModelCall) {
  Rig rig("mcc_job_measured3.mccbim");
  int calls = 0;
  MockServer srv([&](const json& req) { ++calls; return builds_two_then_wanders(req); });
  const auto s0 = add_plan(rig, "mcc_plan_c0", {{100, 110}, {184, 110}});
  const auto s1 = add_plan(rig, "mcc_plan_c1", {{184, 110}});
  VlmClient client(srv.config());
  auto job = rig.store->create_job(json::object());
  rig.store->add_items(job, {plan_item(s0)});
  JobRunner runner = rig.runner(&client, online_caps());
  std::atomic<bool> pause{false};
  runner.run(job, pause);
  const int before = calls;
  rig.store->add_items(job, {plan_item(s1)});
  runner.run(job, pause);
  EXPECT_EQ(calls, before);
  EXPECT_EQ(rig.count(model::Category::Column), 2);
}

TEST(MeasuredCheck, BeamsMatchHoweverTheyAreSplit) {
  json grids = {{{"data", {{"label", "A"}, {"start", {0, 0}}, {"end", {0, 9000}}}}}, {{"data", {{"label", "B"}, {"start", {8400, 0}}, {"end", {8400, 9000}}}}},
                {{"data", {{"label", "1"}, {"start", {0, 0}}, {"end", {9000, 0}}}}}, {{"data", {{"label", "2"}, {"start", {0, 8400}}, {"end", {9000, 8400}}}}}};
  auto beam = [](const char* v0, const char* h0, const char* v1, const char* h1) {
    return json{{"mark", "B1"}, {"start", {{"grid", {v0, h0}}}}, {"end", {{"grid", {v1, h1}}}}, {"bbox", {0, 0, 1, 1}}, {"measured_mm", {{"length", 8400}}}};
  };
  json located = {{"elements", {beam("A", "1", "B", "1"), beam("A", "2", "B", "2"), beam("A", "1", "A", "2")}}};
  json built = {{{"data", {{"start", {-400, 100}}, {"end", {4300, 100}}}}}, {{"data", {{"start", {0, 8400}}, {"end", {16800, 8400}}}}}};
  const auto c = check_against_model("Beam", located, grids, built);
  EXPECT_EQ(c.drawn, 3);
  EXPECT_EQ(c.built, 2);
  ASSERT_EQ(c.missing.size(), 1u);
  EXPECT_EQ(missing_text(c.missing), "B1 at A/1 to A/2");
  json other = c.missing[0];
  other["start"]["offset_mm"] = {40, 0};  // the same beam on a part plan at another scale
  EXPECT_TRUE(same_drawn(c.missing[0], other));
  other["start"]["offset_mm"] = {900, 0};
  EXPECT_FALSE(same_drawn(c.missing[0], other));
}

TEST(JobRunner, ANewBuildClosesTheOldQuestionsAboutTheSameWork) {
  Rig rig("mcc_job_superseded.mccbim");
  auto old = rig.store->create_job(json::object());
  WorkItem w = plan_item("P"), other = plan_item("Q"), levels = plan_item("P");
  w.key = "L2:Column:P", other.key = "L9:Column:Q", levels.key = "levels", levels.kind = "levels";
  rig.store->add_items(old, {w, other, levels});
  for (const auto& i : rig.store->items(old)) {
    Uncertainty u;
    u.job_id = old, u.item_id = i.id, u.question = i.key;
    rig.store->add_uncertainty(u);
  }
  add_plan(rig, "P", {{100, 110}});
  rig.drawings.sheet_info["P"] = {{"kind", "plan"}, {"storey", "L2"}};
  JobRunner runner = rig.runner(nullptr, {});
  runner.start({});
  auto open = rig.store->uncertainties(old, "open");
  ASSERT_EQ(open.size(), 2u);
  EXPECT_EQ(open[0].question, "L9:Column:Q");
  EXPECT_EQ(open[1].question, "levels");
}

// ---- drawings that are referred to but not loaded ----

TEST(MissingDrawings, FoundInTheNotesOfTheLoadedSheets) {
  // The notes of TGCH-TD-S-200-L3-00.
  json hits = {{{"sheet_id", "TGCH-TD-S-200-L3-00"}, {"text", "4. ALL CONCRETE GRADE SHALL REFER TO TGCH-TD-S-100-RD-01 DRAWING."}, {"bbox", {0, 0, 1, 1}}},
               {{"sheet_id", "TGCH-TD-S-200-L3-00"}, {"text", "11. ALL RS1 & WS1 SHALL REFER TO TGCH-TD-S-100-SD-06 DRAWING."}, {"bbox", {0, 0, 1, 1}}},
               {{"sheet_id", "TGCH-TD-S-200-L3-01"}, {"text", "11. ALL RS1 & WS1 SHALL REFER TO TGCH-TD-S-100-SD-06 DRAWING."}, {"bbox", {0, 0, 1, 1}}},
               {{"sheet_id", "TGCH-TD-S-200-L3-00"}, {"text", "TGCH-TD-S-200-L3-00"}, {"bbox", {0, 0, 1, 1}}},
               {{"sheet_id", "TGCH-TD-S-200-L3-00"}, {"text", "SS-EN-1992-1-1"}, {"bbox", {0, 0, 1, 1}}}};
  std::vector<std::string> loaded{"TGCH-TD-S-200-L3-00", "TGCH-TD-S-200-L3-01"};
  auto m = find_missing_drawings(hits, loaded);
  ASSERT_EQ(m.size(), 2u);
  EXPECT_EQ(m[0].number, "TGCH-TD-S-100-RD-01");
  EXPECT_EQ(m[1].number, "TGCH-TD-S-100-SD-06");
  EXPECT_EQ(m[1].refs.size(), 2u);
  loaded.push_back("tgch-td-s-100-sd-06_rev A");
  EXPECT_EQ(find_missing_drawings(hits, loaded).size(), 1u);
  EXPECT_FALSE(is_loaded("TGCH-TD-S-100-SD-0", {"TGCH-TD-S-100-SD-06"}));
  EXPECT_TRUE(is_loaded("TGCH-TD-S-100-SD-06-A", {"TGCH-TD-S-100-SD-06"}));  // its revision
  EXPECT_FALSE(is_loaded("TGCH-TD-S-100-SD-06-07", {"TGCH-TD-S-100-SD-06"}));
}

TEST(MissingDrawings, OneQuestionPerDrawingThatClosesWhenItArrives) {
  Rig rig("mcc_job_missing_drawing.mccbim");
  auto job = rig.store->create_job(json::object());
  rig.store->add_items(job, {plan_item("P1"), plan_item("P2")});
  MissingDrawing m{"TGCH-TD-S-100-SD-06", {{{"sheet_id", "P1"}, {"quote", "ALL RS1 SHALL REFER TO TGCH-TD-S-100-SD-06"}, {"bbox", {0, 0, 1, 1}}}}};
  ask_for_drawing(*rig.store, job, m);
  ask_for_drawing(*rig.store, job, m);
  ASSERT_EQ(rig.store->uncertainties(job, "open").size(), 1u);
  for (const auto& w : rig.store->items(job)) {
    Uncertainty u;
    u.job_id = job, u.item_id = w.id;
    u.question = "What is the thickness of RS1 slab? The drawing refers to TGCH-TD-S-100-SD-06 which is not loaded.";
    rig.store->add_uncertainty(u);
    EXPECT_EQ(fold_into_drawing_questions(*rig.store, w), 1);
    rig.store->set_item_status(w.id, item_status::kDone, json::object());
  }
  auto open = rig.store->uncertainties(job, "open");
  ASSERT_EQ(open.size(), 1u);
  EXPECT_TRUE(open[0].question.starts_with("Please add drawing TGCH-TD-S-100-SD-06")) << open[0].question;
  EXPECT_NE(open[0].question.find("Build L2 columns from P2"), std::string::npos) << open[0].question;

  EXPECT_TRUE(drawings_arrived(*rig.store, {"P1", "P2"}).numbers.empty());
  const auto a = drawings_arrived(*rig.store, {"P1", "P2", "TGCH-TD-S-100-SD-06"});
  EXPECT_EQ(a.numbers.size(), 1u);
  EXPECT_EQ(a.redo.size(), 2u);
  EXPECT_TRUE(rig.store->uncertainties(job, "open").empty());
  for (const auto& w : rig.store->items(job)) EXPECT_EQ(w.status, "pending");
}

// ---- one question, not one per sheet ----

TEST(Questions, SeveralSlabSheetsGiveOneReviewThatClosesOnceChecked) {
  Rig rig("mcc_job_review.mccbim");
  // Each slab sheet gives one uncertain slab, after which the model only searches.
  MockServer srv([](const json& req) {
    int tools = 0;
    for (const auto& m : req["messages"]) tools += m["role"] == "tool";
    if (tools) return reply_tool("get_model_summary", "{}");
    const bool second = first_user_text(req).find("slabs from P2") != std::string::npos;
    const double x = second ? 20000 : 0;
    return reply_tool("create_slabs", json{{"step_id", second ? "L2:Slab:P2" : "L2:Slab:P1"}, {"confidence", 0.4}, {"slabs", {{{"type", "S1 250"}, {"level", "L2"}, {"boundary", {{x, 0}, {x + 8000, 0}, {x + 8000, 8000}, {x, 8000}}}}}}}.dump());
  });
  rig.doc.begin_step("t");
  rig.doc.define_type({"S1 250", model::Category::Slab, {model::ProfileKind::Thickness, 0, 0, 0, 250}});
  rig.doc.commit_step();
  VlmClient client(srv.config());
  auto job = rig.store->create_job(json::object());
  std::vector<WorkItem> items;
  for (const char* sheet : {"P1", "P2"}) {
    auto w = plan_item(sheet);
    w.category = "Slab", w.key = std::string("L2:Slab:") + sheet, w.title = std::string("Build L2 slabs from ") + sheet;
    items.push_back(w);
  }
  rig.store->add_items(job, items);
  JobRunner runner = rig.runner(&client, online_caps());
  std::atomic<bool> pause{false};
  runner.run(job, pause);
  ASSERT_EQ(rig.count(model::Category::Slab), 2);
  auto open = rig.store->uncertainties(job, "open");
  ASSERT_EQ(open.size(), 1u);
  EXPECT_EQ(open[0].kind, kReviewKind);
  EXPECT_EQ(open[0].element_ids.size(), 2u);
  EXPECT_TRUE(open[0].question.starts_with("L2 slabs: 2 built but not certain")) << open[0].question;

  // done again: its part is replaced, not added
  rig.store->set_item_status(rig.store->items(job)[0].id, item_status::kPending);
  runner.run(job, pause);
  open = rig.store->uncertainties(job, "open");
  ASSERT_EQ(open.size(), 1u);
  EXPECT_EQ(open[0].element_ids.size(), 2u);

  auto doubtful = [&](std::int64_t id) {
    const auto* e = rig.doc.find(model::ElementId(id));
    return e && e->provenance.status == model::Status::Unverified;
  };
  EXPECT_EQ(close_settled(*rig.store, open, doubtful), 0);
  std::vector<model::ElementId> ids;
  for (const auto* e : rig.doc.elements(model::Category::Slab)) ids.push_back(e->id);
  model::set_property(rig.doc, ids, "status", "Verified");
  EXPECT_EQ(close_settled(*rig.store, open, doubtful), 1);
  EXPECT_TRUE(rig.store->uncertainties(job, "open").empty());
}

TEST(Questions, TheAgentIsToldToFinishWhenNothingNewComes) {
  Rig rig("mcc_job_idle.mccbim");
  MockServer srv([](const json& req) {
    if (last_role(req) == "user" && req["messages"].dump().find("nothing new in the last rounds") != std::string::npos) return reply_text("Built 2 columns.");
    return builds_two_then_wanders(req);
  });
  VlmClient client(srv.config());
  auto job = rig.job_with({"Column"});  // sheet S1 has no grid here, so nothing can be measured
  JobRunner runner = rig.runner(&client, online_caps());
  std::atomic<bool> pause{false};
  runner.run(job, pause);
  EXPECT_EQ(rig.store->items(job)[0].status, "done");
  EXPECT_TRUE(rig.store->uncertainties(job, "open").empty());
}

TEST(Questions, TheSameThingIsAskedOnce) {
  EXPECT_TRUE(same_question("What is the thickness of RS1 slab? See TGCH-TD-S-200-L1-00.", "What is the thickness of the RS1 slab? See TGCH-TD-S-200-L1-03."));
  EXPECT_FALSE(same_question("What is the thickness of RS1 slab?", "What is the thickness of NSP2 slab?"));
  EXPECT_FALSE(same_question("Is the beam at P/17 one or two spans?", "Is the beam at Q/17 one or two spans?"));
  Rig rig("mcc_job_same.mccbim");
  auto job = rig.job_with({"Slab"});
  rig.jobs_ctx.job_id = job;
  json a = rig.server.call_tool("record_uncertainty", {{"question", "What is the thickness of RS1 slab?"}, {"best_guess", "250"}});
  json b = rig.server.call_tool("record_uncertainty", {{"question", "What is the thickness of the RS1 slab?"}});
  EXPECT_TRUE(a["structuredContent"]["recorded"]);
  EXPECT_FALSE(b["structuredContent"]["recorded"]);
  EXPECT_EQ(rig.store->uncertainties(job).size(), 1u);
  // put aside by the user: still not asked again
  rig.store->resolve_uncertainty(a["structuredContent"]["uncertainty_id"], "dismissed");
  rig.server.call_tool("record_uncertainty", {{"question", "What is the thickness of RS1 slab?"}});
  EXPECT_EQ(rig.store->uncertainties(job).size(), 1u);
}

TEST(VisualTraining, TheBuildSeesWhatTheUserBoxed) {
  Rig rig("mcc_job_visual.mccbim");
  const fs::path dir = fs::temp_directory_path() / "mcc_visual_build";
  fs::remove_all(dir);
  VisualStore visual(dir);
  VisualExample e;
  e.label = "Column", e.note = "solid black square";
  drawing::Image i;
  i.width = i.height = 8;
  i.rgba.assign(8 * 8 * 4, 255);
  visual.add_example(e, drawing::encode_png(i));
  std::string seen;
  MockServer srv([&](const json& req) {
    if (seen.empty()) seen = req["messages"].dump();
    return scripted(req);
  });
  VlmClient client(srv.config());
  for (const bool vision : {true, false}) {
    seen.clear();
    auto job = rig.job_with({"Column"});
    JobRunner runner(rig.server, rig.jobs_ctx, *rig.store, &client, online_caps(vision), RunnerConfig{.max_steps_per_item = 6, .visual = &visual}, {});
    std::atomic<bool> pause{false};
    runner.run(job, pause);
    EXPECT_EQ(seen.find("solid black square") != std::string::npos, vision);
    EXPECT_EQ(seen.find("image_url") != std::string::npos, vision);
  }
}

TEST(JobRunner, TheAgentReadsTheGridWhenTheDetectorRefuses) {
  for (const bool readable : {true, false}) {
    Rig rig("mcc_job_refused_grid.mccbim");
    std::vector<model::ElementId> old;
    for (const auto* e : rig.doc.elements(model::Category::Grid)) old.push_back(e->id);
    rig.doc.begin_step("clear");
    for (const auto id : old) rig.doc.remove(id);
    rig.doc.commit_step();
    MockServer srv([&](const json& req) {
      if (!readable) return reply_text("NONE: no bubbles");
      if (req["messages"].dump().find("Is bay RD2 to RD3") != std::string::npos) return reply_text("Read 4 grid lines.");
      if (last_role(req) == "tool") return reply_tool("record_uncertainty", json{{"question", "Is bay RD2 to RD3 9000 or 9500?"}, {"best_guess", "9000"}}.dump());
      EXPECT_NE(first_user_text(req).find("grids:P"), std::string::npos);
      return reply_tool("create_grids", json{{"step_id", "grids:P"},
                                             {"confidence", 0.9},
                                             {"grids",
                                              {{{"label", "RD1"}, {"start", {0, -2000}}, {"end", {0, 10000}}},
                                               {{"label", "RD2"}, {"start", {9000, -2000}}, {"end", {9000, 10000}}},
                                               {{"label", "RD3"}, {"start", {18000, -2000}}, {"end", {18000, 10000}}},
                                               {{"label", "RDD"}, {"start", {-2000, 0}}, {"end", {9000, 0}}}}}}
                                            .dump());
    });
    const std::string sheet = add_plan(rig, "P", {});
    rig.drawings.grids[sheet] = {};
    rig.drawings.grids[sheet].refused = true;
    VlmClient client(srv.config());
    auto job = rig.store->create_job(json::object());
    WorkItem w;
    w.kind = "grids", w.category = "Grid", w.sheet_id = sheet, w.key = "grids:P", w.title = "Detect the grid";
    rig.store->add_items(job, {w});
    JobRunner runner = rig.runner(&client, online_caps(/*vision=*/true));
    std::atomic<bool> pause{false};
    runner.run(job, pause);
    const auto open = rig.store->uncertainties(job, "open");
    ASSERT_EQ(open.size(), readable ? 2u : 1u);  // the agent's own question stays
    EXPECT_EQ(rig.count(model::Category::Grid), readable ? 4 : 0);
    EXPECT_EQ(rig.store->items(job)[0].status, readable ? "done" : "uncertain");
    EXPECT_NE(open.back().question.find(readable ? "by eye" : "Please provide the grid"), std::string::npos) << open[0].question;
    for (const auto* e : rig.doc.elements(model::Category::Grid))
      if (const auto& g = std::get<model::Grid>(e->data); g.label == "RDD") EXPECT_GT(g.end.x, 18000);
  }
}

TEST(GridRequest, ReadsWhichLinesToDelete) {
  model::Document d;
  d.begin_step("g");
  std::map<std::string, model::ElementId> id;
  for (int i = 0; i < 5; ++i) {
    const std::string v = "RD" + std::to_string(i + 1), h = std::string("RD") + char('D' + i);
    id[v] = d.upsert(v, model::Grid{v, {i * 9000.0, 0}, {i * 9000.0, 30000}});
    id[h] = d.upsert(h, model::Grid{h, {0, 30000 - i * 6000.0}, {40000, 30000 - i * 6000.0}});
  }
  id["A"] = d.upsert("A", model::Grid{"A", {90000, 0}, {90000, 30000}});
  d.commit_step();
  auto ask = [&](const char* text, std::vector<model::ElementId> selected = {}) { return grid_delete_request(d, text, selected); };
  using Ids = std::vector<model::ElementId>;
  EXPECT_EQ(ask("delete grid line RDG").ids, Ids{id["RDG"]});
  EXPECT_EQ(ask("Please remove gridlines rd2, RD4 and A.").ids, (Ids{id["RD2"], id["RD4"], id["A"]}));
  EXPECT_EQ(ask("delete grid lines RDD to RDF").ids.size(), 3u);
  EXPECT_EQ(ask("delete RD2-RD5 grid lines").ids.size(), 4u);
  EXPECT_EQ(ask("delete the grid lines between RDF and RDD").ids.size(), 3u);
  EXPECT_EQ(ask("delete all grid lines").ids.size(), 11u);
  EXPECT_EQ(ask("delete these grid lines", {id["RD1"]}).ids, Ids{id["RD1"]});
  d.begin_step("again");
  d.upsert("RDH2", model::Grid{"RDH", {0, 100}, {40000, 100}});
  d.commit_step();
  EXPECT_EQ(ask("delete grid line RDH").ids.size(), 2u);  // two lines with one name
  EXPECT_EQ(ask("delete grid line RDZ").unknown, std::vector<std::string>{"RDZ"});
  for (const char* other : {"delete the columns on grid RDG", "why did you delete grid line RDG", "don't delete grid line RDG", "how to delete grid lines", "delete these",
                            "delete grid lines", "delete grid RDG columns", "delete a grid line"})
    EXPECT_FALSE(ask(other).asked) << other;
}
