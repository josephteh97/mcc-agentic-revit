#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>

#include "agent/agent_loop.hpp"
#include "agent/ingest.hpp"
#include "agent/job_runner.hpp"
#include "agent/job_store.hpp"
#include "agent/job_tools.hpp"
#include "agent/planner.hpp"
#include "agent/sheet_digest.hpp"
#include "agent/teaching.hpp"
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
