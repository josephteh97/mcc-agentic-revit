#include <gtest/gtest.h>

#include <fpdf_edit.h>
#include <fpdf_save.h>

#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>

#include "agent/agent_loop.hpp"
#include "agent/job_runner.hpp"
#include "agent/job_store.hpp"
#include "agent/job_tools.hpp"
#include "agent/memory_store.hpp"
#include "agent/memory_tools.hpp"
#include "agent/teaching.hpp"
#include "core/utf8.hpp"
#include "drawing/image.hpp"
#include "mcp/drawing_tools.hpp"
#include "mcp/model_tools.hpp"
#include "mock_vlm.hpp"

using namespace mcc;
using namespace mcc::agent;
using namespace mcc_test;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

fs::path fresh_dir(const char* name) {
  fs::path p = fs::temp_directory_path() / name;
  std::error_code ec;
  fs::remove_all(p, ec);
  fs::create_directories(p);
  return p;
}

// --- synthetic symbols ---------------------------------------------------------------------------

drawing::Image blank(int w, int h) { return {w, h, std::vector<std::uint8_t>(std::size_t(w) * h * 4, 255)}; }

void ink(drawing::Image& im, int x, int y) {
  if (x < 0 || y < 0 || x >= im.width || y >= im.height) return;
  auto* p = &im.rgba[(std::size_t(y) * im.width + x) * 4];
  p[0] = p[1] = p[2] = 0;
}

void line(drawing::Image& im, double x0, double y0, double x1, double y1, int thick) {
  int n = int(std::max(std::abs(x1 - x0), std::abs(y1 - y0))) + 1;
  for (int i = 0; i <= n; ++i) {
    double t = double(i) / n, x = x0 + (x1 - x0) * t, y = y0 + (y1 - y0) * t;
    for (int dx = -thick; dx <= thick; ++dx)
      for (int dy = -thick; dy <= thick; ++dy) ink(im, int(x) + dx, int(y) + dy);
  }
}

// a diamond with a cross inside, centred at (cx, cy) with half-size r
void diamond(drawing::Image& im, double cx, double cy, double r, int thick) {
  line(im, cx, cy - r, cx + r, cy, thick);
  line(im, cx + r, cy, cx, cy + r, thick);
  line(im, cx, cy + r, cx - r, cy, thick);
  line(im, cx - r, cy, cx, cy - r, thick);
  line(im, cx - r / 2, cy, cx + r / 2, cy, thick);
  line(im, cx, cy - r / 2, cx, cy + r / 2, thick);
}

// a square with one diagonal
void boxed(drawing::Image& im, double cx, double cy, double r, int thick) {
  line(im, cx - r, cy - r, cx + r, cy - r, thick);
  line(im, cx + r, cy - r, cx + r, cy + r, thick);
  line(im, cx + r, cy + r, cx - r, cy + r, thick);
  line(im, cx - r, cy + r, cx - r, cy - r, thick);
  line(im, cx - r, cy - r, cx + r, cy + r, thick);
}

// --- a two-page PDF with the diamond on both pages (different size and place) and a square ----------

struct Writer : FPDF_FILEWRITE {
  std::string data;
};

void pdf_line(FPDF_PAGE page, double x0, double y0, double x1, double y1) {
  FPDF_PAGEOBJECT p = FPDFPageObj_CreateNewPath(float(x0), float(y0));
  FPDFPath_LineTo(p, float(x1), float(y1));
  FPDFPath_SetDrawMode(p, FPDF_FILLMODE_NONE, 1);
  FPDFPageObj_SetStrokeColor(p, 0, 0, 0, 255);
  FPDFPageObj_SetStrokeWidth(p, 1.5f);
  FPDFPage_InsertObject(page, p);
}

void pdf_diamond(FPDF_PAGE page, double cx, double cy, double r) {
  pdf_line(page, cx, cy - r, cx + r, cy);
  pdf_line(page, cx + r, cy, cx, cy + r);
  pdf_line(page, cx, cy + r, cx - r, cy);
  pdf_line(page, cx - r, cy, cx, cy - r);
  pdf_line(page, cx - r / 2, cy, cx + r / 2, cy);
  pdf_line(page, cx, cy - r / 2, cx, cy + r / 2);
}

void pdf_box(FPDF_PAGE page, double cx, double cy, double r) {
  pdf_line(page, cx - r, cy - r, cx + r, cy - r);
  pdf_line(page, cx + r, cy - r, cx + r, cy + r);
  pdf_line(page, cx + r, cy + r, cx - r, cy + r);
  pdf_line(page, cx - r, cy + r, cx - r, cy - r);
  pdf_line(page, cx - r, cy - r, cx + r, cy + r);
}

fs::path symbols_pdf() {
  drawing::DrawingSet init;  // PDFium initialised
  FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
  FPDF_PAGE p1 = FPDFPage_New(doc, 0, 400, 300);
  pdf_diamond(p1, 100, 200, 20);  // display (y down): centre (100, 100)
  pdf_box(p1, 300, 200, 20);      // display centre (300, 100)
  FPDFPage_GenerateContent(p1);
  FPDF_ClosePage(p1);
  FPDF_PAGE p2 = FPDFPage_New(doc, 1, 400, 300);
  pdf_diamond(p2, 250, 100, 32);  // display centre (250, 200), larger
  FPDFPage_GenerateContent(p2);
  FPDF_ClosePage(p2);
  Writer w;
  w.version = 1;
  w.WriteBlock = [](FPDF_FILEWRITE* self, const void* data, unsigned long size) -> int {
    static_cast<Writer*>(self)->data.append(static_cast<const char*>(data), size);
    return 1;
  };
  FPDF_SaveAsCopy(doc, &w, 0);
  FPDF_CloseDocument(doc);
  fs::path p = fs::temp_directory_path() / "mcc_symbols.pdf";
  std::ofstream(p, std::ios::binary) << w.data;
  return p;
}

// --- rig: model + MCP (model, drawing, job, memory tools) + job store + memory ------------------------

struct Rig {
  model::Document doc;
  mcp::McpServer server{"mcc-bim-studio", "test"};
  mcp::DrawingContext drawings;
  JobToolContext jobs_ctx;
  MemoryToolContext mem_ctx;
  std::unique_ptr<JobStore> jobs;
  std::unique_ptr<MemoryStore> memory;

  explicit Rig(const char* name) {
    mcp::ModelToolHooks hooks;
    hooks.confidence_threshold = 0.7;
    mcp::register_model_tools(server, doc, hooks);
    mcp::register_drawing_tools(server, drawings);
    register_job_tools(server, jobs_ctx);
    fs::path dir = fresh_dir(name);
    jobs = std::make_unique<JobStore>(dir / "project.mccbim");
    memory = std::make_unique<MemoryStore>(dir / "memory");
    jobs_ctx.store = jobs.get();
    mem_ctx.store = memory.get();
    mem_ctx.drawings = &drawings;
    mem_ctx.project = "P1";
    register_memory_tools(server, mem_ctx);
    doc.begin_step("setup");
    doc.upsert("L1", model::Level{"L1", 0});
    doc.upsert("L2", model::Level{"L2", 4500});
    doc.define_type({"C1 800x800", model::Category::Column, {model::ProfileKind::Rectangle, 800, 800}});
    doc.commit_step();
  }

  ConfirmContext confirm_ctx(const VlmClient* client, std::int64_t job) {
    ConfirmContext c;
    c.memory = memory.get();
    c.jobs = jobs.get();
    c.job_id = job;
    c.server = &server;
    c.drawings = &drawings;
    c.client = client;
    c.caps.model = "test-model";
    c.caps.reachable = c.caps.model_present = c.caps.text_ok = c.caps.tools_ok = true;
    c.caps.mode = ToolMode::ToolCalling;
    c.project = "P1";
    return c;
  }
};

CapabilityReport online_caps() {
  CapabilityReport c;
  c.model = "test-model";
  c.reachable = c.model_present = c.text_ok = c.tools_ok = true;
  c.mode = ToolMode::ToolCalling;
  return c;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------

TEST(InkHash, SameSymbolAnySizeAndPaddingDifferentSymbolFar) {
  auto a = blank(200, 200);
  diamond(a, 100, 100, 40, 1);
  auto b = blank(500, 300);  // same symbol, 2.2x bigger, off-centre, more paper around it
  diamond(b, 320, 140, 88, 2);
  auto c = blank(200, 200);
  boxed(c, 100, 100, 40, 1);
  const auto ha = drawing::ink_dhash(a), hb = drawing::ink_dhash(b), hc = drawing::ink_dhash(c);
  EXPECT_LE(drawing::hamming(ha, hb), 8);
  EXPECT_GE(drawing::hamming(ha, hc), 14);
  EXPECT_EQ(drawing::ink_dhash(blank(50, 50)), 0u);
  auto png = drawing::encode_png(a);
  auto back = drawing::decode_png(png);
  ASSERT_TRUE(back);
  EXPECT_EQ(drawing::ink_dhash(*back), ha);
}

TEST(MemoryStore, ScopesTriggersAndDisabled) {
  MemoryStore m(fresh_dir("mcc_mem_scopes"));
  auto a = m.add_lesson({.scope = "project", .project = "P1", .rule = "Type C1 is 800x800 on every level"});
  auto b = m.add_lesson({.scope = "project", .project = "P2", .rule = "other project's rule"});
  auto c = m.add_lesson({.scope = "global", .trigger = "beam schedule", .rule = "Beam sizes come from the beam schedule, width x depth"});
  m.add_lesson({.scope = "drawing_family", .trigger = "MRS", .rule = "MRS sheets letter grids RRC6 1..n"});

  auto ids = [](const std::vector<Lesson>& v) {
    std::vector<std::int64_t> out;
    for (const auto& l : v) out.push_back(l.id);
    return out;
  };
  auto plain = ids(m.relevant_lessons("P1", "Build L2 columns"));
  EXPECT_EQ(plain, std::vector<std::int64_t>{a});  // c needs its trigger, the family rule needs 'MRS'
  auto beams = ids(m.relevant_lessons("P1", "read the BEAM SCHEDULE on S-301"));
  EXPECT_EQ(beams.size(), 2u);
  EXPECT_TRUE(std::find(beams.begin(), beams.end(), c) != beams.end());
  EXPECT_EQ(m.relevant_lessons("P1", "sheet MRS-326 plan").size(), 2u);
  for (auto id : ids(m.relevant_lessons("P2", "anything"))) EXPECT_EQ(id, b);

  m.set_lesson_enabled(a, false);  // a disabled lesson is not retrieved
  EXPECT_TRUE(m.relevant_lessons("P1", "Build L2 columns").empty());
}

TEST(MemoryStore, TermLookupWordsAndEmbeddings) {
  MemoryStore m(fresh_dir("mcc_mem_terms"));
  DictEntry cj;
  cj.term = "construction joint";
  cj.meaning = "a dashed line where pours stop; columns either side are a back-to-back pair";
  cj.embedding = {1, 0, 0};
  auto id = m.add_entry(cj, "");
  DictEntry other;
  other.term = "drop panel";
  other.meaning = "thickened slab around a column head";
  other.embedding = {0, 1, 0};
  m.add_entry(other, "");
  auto hits = m.lookup_term("joint", {});
  ASSERT_FALSE(hits.empty());
  EXPECT_EQ(hits[0].entry.id, id);
  auto sem = m.lookup_term("pour break", {0.9f, 0.1f, 0});  // no shared words: embeddings decide
  ASSERT_FALSE(sem.empty());
  EXPECT_EQ(sem[0].entry.id, id);
  EXPECT_TRUE(m.lookup_term("staircase", {}).empty());
}

TEST(Teaching, DetectionAndRegions) {
  EXPECT_TRUE(looks_like_teaching("Answer to question #4 (\"...\"): L2 is at 4500 mm", false));
  EXPECT_TRUE(looks_like_teaching("[region S1 10,20,30,40] this symbol means a construction joint", false));
  EXPECT_TRUE(looks_like_teaching("No, C1 should be 900x900", true));
  EXPECT_FALSE(looks_like_teaching("How many columns are on L2?", true));
  // an order is carried out, not remembered
  for (const char* order : {"delete the grid lines between RDM and RDD, they are wrong", "the grid is wrong, please delete RDD to RDM and recreate it with the correct positions",
                            "RDG is not correct. Move it 500 mm to the right", "can you make C1 900x900 instead", "these are wrong please remove"})
    EXPECT_FALSE(looks_like_teaching(order, true)) << order;
  for (const char* lesson : {"always delete walls on grid lines, they are wrong", "Answer to question #4: delete it, it is wrong", "the columns you move should be 800x800", "this is the wrong way to add beams"})
    EXPECT_TRUE(looks_like_teaching(lesson, true)) << lesson;
  auto r = parse_regions("see [region MRS-326 - RRC6-00 10,20.5,30,40] and [region S2 1,2,3,4]");
  ASSERT_EQ(r.size(), 2u);
  EXPECT_EQ(r[0].sheet_id, "MRS-326 - RRC6-00");
  EXPECT_DOUBLE_EQ(r[0].bbox[1], 20.5);
  EXPECT_EQ(region_tag("S2", {1, 2, 3, 4}), "[region S2 1,2,3,4]");
}

// Nothing is saved before the user confirms; confirming saves, resolves, applies to N elements and requeues.
TEST(Teaching, ConfirmSavesResolvesAppliesAndRequeues) {
  Rig rig("mcc_teach_confirm");
  // three unverified columns and the open question about them, on an "uncertain" work item
  json cols = json::array();
  for (int i = 0; i < 3; ++i)
    cols.push_back({{"type", "C1 800x800"}, {"base_level", "L1"}, {"top_level", "L2"}, {"x", i * 8400}, {"y", 0}, {"key", "c" + std::to_string(i)}, {"confidence", 0.4}});
  auto placed = rig.server.call_tool("place_columns", {{"step_id", "L1:Column:S1"}, {"columns", cols}})["structuredContent"]["results"];
  json ids = json::array();
  for (const auto& r : placed) ids.push_back(r["element_id"]);
  auto job = rig.jobs->create_job(json::object());
  WorkItem w;
  w.kind = "elements";
  w.key = "L1:Column:S1";
  w.title = "Build L1 columns";
  w.storey = "L1";
  w.category = "Column";
  rig.jobs->add_items(job, {w});
  auto item = rig.jobs->items(job)[0];
  rig.jobs->set_item_status(item.id, "uncertain");
  Uncertainty u;
  u.job_id = job;
  u.item_id = item.id;
  u.question = "3 columns for 'Build L1 columns' are Unverified: please confirm their sizes";
  u.element_ids = ids;
  auto qid = rig.jobs->add_uncertainty(u);
  // a second item held only by a precondition blocker (e.g. a missing level): retried after teaching
  WorkItem w2 = w;
  w2.key = "L1:Beam:S1";
  w2.title = "Build L1 beams";
  w2.category = "Beam";
  rig.jobs->add_items(job, {w2});
  auto item2 = rig.jobs->items(job)[1];
  rig.jobs->set_item_status(item2.id, "uncertain");
  Uncertainty blk;
  blk.job_id = job;
  blk.item_id = item2.id;
  blk.question = "Level 'L1' does not exist, so nothing on L1 can be built yet.";
  blk.kind = "blocker";
  rig.jobs->add_uncertainty(blk);

  MockServer srv([&](const json& req) {
    std::string first = first_user_text(req);
    if (first.find("is teaching you") != std::string::npos) {
      json p = {{"teaching", true},
                {"summary", "Columns marked C1 on this project are 800x800 and verified."},
                {"scope", "project"},
                {"lessons", {{{"rule", "C1 columns are 800x800 on every level of this project"}, {"trigger", ""}, {"scope", "project"}}}},
                {"dictionary", json::array()},
                {"resolves", {qid}},
                {"apply", "mark the three C1 columns as Verified"}};
      return reply_text(p.dump());
    }
    if (first.find("The user just taught you") != std::string::npos) {
      if (last_role(req) == "tool") return reply_text("Marked 3 columns Verified.");
      json updates = json::array();
      for (const auto& id : ids) updates.push_back({{"element_id", id}, {"status", "Verified"}, {"confidence", 0.95}});
      return reply_tool("set_properties", json{{"step_id", "lesson-1"}, {"updates", updates}}.dump());
    }
    return reply_text("?");
  });
  VlmClient client(srv.config());

  TeachingProposal p = propose_teaching(client, "Yes, C1 is 800x800, they are right.", rig.jobs->uncertainties(job, "open"), "");
  ASSERT_TRUE(p.teaching);
  EXPECT_EQ(p.resolves, std::vector<std::int64_t>{qid});
  EXPECT_NE(p.render().find("800x800"), std::string::npos);
  // nothing saved yet
  EXPECT_TRUE(rig.memory->lessons().empty());
  EXPECT_TRUE(rig.memory->summaries().empty());
  EXPECT_EQ(rig.jobs->uncertainties(job, "open").size(), 2u);

  auto ctx = rig.confirm_ctx(&client, job);
  ConfirmResult r = confirm_teaching(p, ctx);
  EXPECT_EQ(r.lesson_ids.size(), 1u);
  EXPECT_EQ(r.resolved, 1);
  EXPECT_EQ(r.requeued, 2);  // the answered item, and the one held only by a blocker
  EXPECT_EQ(rig.memory->summaries().size(), 1u);
  EXPECT_TRUE(rig.jobs->uncertainties(job, "open").empty());
  EXPECT_EQ(rig.jobs->items(job)[0].status, "pending");
  EXPECT_EQ(rig.jobs->items(job)[1].status, "pending");
  int verified = 0;
  for (const auto* e : rig.doc.elements(model::Category::Column)) verified += e->provenance.status == model::Status::Verified;
  EXPECT_EQ(verified, 3);  // the lesson fixed all three
  EXPECT_NE(r.text().find("Resume"), std::string::npos);
}

// Live run, qwen3.5:4b: the model called an explicit answer "not teaching". The user's answer wins.
TEST(Teaching, ExplicitAnswerCannotBeVetoedByTheModel) {
  MockServer srv([](const json&) { return reply_text("{\"teaching\": false}"); });
  VlmClient client(srv.config());
  Uncertainty u;
  u.id = 7;
  u.question = "The level elevation(s) for L2 were not found";
  TeachingProposal p = propose_teaching(client, "Answer to question #7 (\"The level elevation(s) for L2 were not found\"): L2 is at 4500 mm, L3 at 9000 mm.", {u}, "");
  EXPECT_TRUE(p.teaching);
  EXPECT_EQ(p.resolves, std::vector<std::int64_t>{7});
  ASSERT_EQ(p.lessons.size(), 1u);
  EXPECT_EQ(p.lessons[0].rule, "L2 is at 4500 mm, L3 at 9000 mm.");
  EXPECT_NE(p.apply.find("L2 is at 4500 mm"), std::string::npos);
  EXPECT_NE(p.summary.find("4500"), std::string::npos);
  // a question that is not open does not count, and an ordinary question stays an ordinary question
  EXPECT_FALSE(propose_teaching(client, "Answer to question #99: something", {u}, "").teaching);
  EXPECT_FALSE(propose_teaching(client, "How many columns are there?", {u}, "").teaching);
}

TEST(Teaching, LevelFactsFromPlainWords) {
  auto f = extract_levels("Answer to question #1: L2 is at elevation 4500 mm. The level above it is L3 at elevation 9000 mm.");
  ASSERT_EQ(f.size(), 2u);
  EXPECT_EQ(f[0].name, "L2");
  EXPECT_DOUBLE_EQ(f[0].elevation_mm, 4500);
  EXPECT_EQ(f[1].name, "L3");
  EXPECT_DOUBLE_EQ(f[1].elevation_mm, 9000);
  auto g = extract_levels("Level 3 +12.600, B1 at -3,500mm, roof 15.9 m, L4: 16000");
  ASSERT_EQ(g.size(), 4u);
  EXPECT_DOUBLE_EQ(g[0].elevation_mm, 12600);  // "+12.600" is metres
  EXPECT_EQ(g[1].name, "B1");
  EXPECT_DOUBLE_EQ(g[1].elevation_mm, -3500);
  EXPECT_EQ(g[2].name, "RF");
  EXPECT_DOUBLE_EQ(g[2].elevation_mm, 15900);
  EXPECT_DOUBLE_EQ(g[3].elevation_mm, 16000);
  EXPECT_TRUE(extract_levels("LEVEL 2 FRAMING PLAN, scale 1:100").empty());
  EXPECT_TRUE(extract_levels("C1 is 800x800").empty());
}

// Live run, qwen3.5:4b: a lesson stating the levels was ignored by the model. The runner now builds them.
TEST(Teaching, LevelsItemUsesTaughtElevationsWithoutTheModel) {
  Rig rig("mcc_teach_levels");
  rig.memory->add_lesson({.scope = "project", .project = "P1", .rule = "L5 is at elevation 18000 mm. The level above it is L6 at 22500 mm."});
  MockServer srv([](const json&) { return reply_tool("set_properties", "{\"updates\": [{\"element_id\": 1, \"data\": {}}]}"); });  // misbehaves if asked
  VlmClient client(srv.config());
  auto job = rig.jobs->create_job(json::object());
  WorkItem lv;
  lv.kind = "levels";
  lv.key = "levels";
  lv.category = "Level";
  lv.title = "Create levels L5";
  WorkItem col;
  col.kind = "elements";
  col.key = "L5:Column:S1";
  col.storey = "L5";
  col.category = "Column";
  col.title = "Build L5 columns";
  rig.jobs->add_items(job, {lv, col});
  RunnerConfig cfg;
  cfg.project_name = "P1";
  cfg.memory = rig.memory.get();
  cfg.max_steps_per_item = 2;
  std::atomic<bool> pause{false};  // paused right after the levels item: only that item runs
  JobRunner one(rig.server, rig.jobs_ctx, *rig.jobs, &client, online_caps(), cfg,
                {.item_changed = [&](const WorkItem& w) {
                  if (w.key == "levels" && w.status != "running") pause = true;
                }});
  one.run(job, pause);
  EXPECT_EQ(rig.jobs->items(job)[0].status, "done");
  EXPECT_TRUE(srv.requests.empty());  // no model call for facts the user stated
  const model::Level* l5 = rig.doc.find_level("L5");
  const model::Level* l6 = rig.doc.find_level("L6");
  ASSERT_NE(l5, nullptr);
  ASSERT_NE(l6, nullptr);
  EXPECT_DOUBLE_EQ(l5->elevation, 18000);
  EXPECT_DOUBLE_EQ(l6->elevation, 22500);
}

// A symbol taught on one sheet is recalled by image on another sheet, at another size.
TEST(Teaching, TaughtSymbolRecalledByImageOnANewSheet) {
  Rig rig("mcc_teach_symbol");
  auto ids = rig.drawings.sheets.add_file(symbols_pdf());
  ASSERT_EQ(ids.size(), 2u);
  TeachingProposal p;
  p.teaching = true;
  p.user_text = region_tag(ids[0], {75, 75, 125, 125}) + " this symbol marks a construction joint";
  p.summary = "The diamond-with-cross symbol marks a construction joint.";
  p.entries.push_back({"construction joint", "the diamond with a cross marks a construction joint", "", "project", ids[0], std::array<double, 4>{75, 75, 125, 125}});
  auto ctx = rig.confirm_ctx(nullptr, 0);
  ConfirmResult r = confirm_teaching(p, ctx);
  ASSERT_EQ(r.entry_ids.size(), 1u);
  auto e = rig.memory->entry(r.entry_ids[0]);
  ASSERT_TRUE(e);
  EXPECT_NE(e->phash, 0u);
  EXPECT_TRUE(rig.memory->image_png(*e).has_value());

  // page 2: the same symbol, bigger and elsewhere
  json hit = rig.server.call_tool("memory_lookup_image", {{"sheet_id", ids[1]}, {"bbox", {205, 155, 295, 245}}});
  ASSERT_FALSE(hit["isError"]) << hit.dump();
  ASSERT_GE(hit["structuredContent"]["count"].get<int>(), 1) << hit.dump();
  EXPECT_EQ(hit["structuredContent"]["matches"][0]["term"], "construction joint");
  EXPECT_EQ(hit["content"].back()["type"], "image");  // the stored crop comes back for side-by-side comparison
  // page 1: a different symbol does not match
  json miss = rig.server.call_tool("memory_lookup_image", {{"sheet_id", ids[0]}, {"bbox", {275, 75, 325, 125}}});
  EXPECT_EQ(miss["structuredContent"]["count"], 0) << miss.dump();
  // and by word
  json term = rig.server.call_tool("memory_lookup_term", {{"term", "joint"}});
  EXPECT_EQ(term["structuredContent"]["matches"][0]["term"], "construction joint");
}

// A new build job's prompt carries the lesson; a disabled lesson does not appear.
TEST(Teaching, NewJobReusesLessonsDisabledOnesAreLeftOut) {
  Rig rig("mcc_teach_reuse");
  auto on = rig.memory->add_lesson({.scope = "project", .project = "P1", .rule = "Columns on L1 always reach L2"});
  auto off = rig.memory->add_lesson({.scope = "project", .project = "P1", .rule = "Ignore dashed outlines"});
  rig.memory->set_lesson_enabled(off, false);
  MockServer srv([](const json&) { return reply_text("No columns on this sheet."); });
  VlmClient client(srv.config());
  auto job = rig.jobs->create_job(json::object());
  WorkItem w;
  w.kind = "elements";
  w.key = "L1:Column:S1";
  w.title = "Build L1 columns from S1";
  w.storey = "L1";
  w.category = "Column";
  w.sheet_id = "S1";
  rig.jobs->add_items(job, {w});
  RunnerConfig cfg;
  cfg.project_name = "P1";
  cfg.memory = rig.memory.get();
  JobRunner runner(rig.server, rig.jobs_ctx, *rig.jobs, &client, online_caps(), cfg, {});
  std::atomic<bool> pause{false};
  runner.run(job, pause);
  ASSERT_FALSE(srv.requests.empty());
  const std::string system = srv.requests[0]["messages"][0]["content"];
  EXPECT_NE(system.find(std::format("L{}: Columns on L1 always reach L2", on)), std::string::npos) << system.substr(0, 400);
  EXPECT_EQ(system.find("Ignore dashed outlines"), std::string::npos);
  EXPECT_EQ(rig.memory->lessons()[0].use_count, 1);
}

TEST(Teaching, BuildAgentCannotWriteMemoryDirectly) {
  Rig rig("mcc_teach_tools");
  MockServer srv([](const json&) { return reply_text("x"); });
  VlmClient client(srv.config());
  AgentLoop loop(rig.server, client, ToolMode::ToolCalling);
  for (const auto& t : loop.tools_for(Purpose::Build)) EXPECT_NE(t["name"], "memory_add");
  bool lookup = false;
  for (const auto& t : loop.tools_for(Purpose::Answer)) lookup = lookup || t["name"] == "memory_lookup_image";
  EXPECT_TRUE(lookup);
}

TEST(MemorySearch, PinnedRankedSemanticAndCached) {
  MemoryStore m(fresh_dir("mcc_mem_search"));
  auto always = m.add_lesson({.scope = "project", .project = "P1", .rule = "Type C1 is 800x800 on every level"});
  auto beams = m.add_lesson({.scope = "global", .trigger = "beam schedule", .rule = "Beam sizes come from the beam schedule, width x depth"});
  m.add_lesson({.scope = "project", .project = "P2", .rule = "other project's rule about beams"});
  DictEntry cj;
  cj.term = "construction joint";
  cj.meaning = "a dashed line where pours stop";
  cj.scope = "global";
  auto joint = m.add_entry(cj, "");
  TeachingSummary s;
  s.text = "Levels on this project: L2 at 4500 mm, L3 at 9000 mm.";
  s.scope = "project";
  s.project = "P1";
  auto sum = m.add_summary(s);

  int calls = 0;
  EmbedFn embed = [&](const std::string& t) -> std::vector<float> {  // three made-up concepts
    ++calls;
    std::string l = t;
    std::transform(l.begin(), l.end(), l.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (l.find("joint") != std::string::npos || l.find("pour") != std::string::npos) return {1, 0, 0};
    if (l.find("beam") != std::string::npos) return {0, 1, 0};
    return {0, 0, 1};
  };
  auto refs = [](const std::vector<MemoryHit>& v) {
    std::vector<std::string> out;
    for (const auto& h : v) out.push_back(std::format("{}{}", h.kind, h.id));
    return out;
  };
  auto has = [](const std::vector<std::string>& v, const std::string& r) { return std::find(v.begin(), v.end(), r) != v.end(); };

  // keywords only: the untriggered project lesson is pinned; the beam lesson ranks on "beam sizes"; P2's rule never shows
  auto k = refs(m.search("P1", "what beam sizes are used", {}, {}));
  EXPECT_EQ(k.front(), std::format("L{}", always));
  EXPECT_TRUE(has(k, std::format("L{}", beams)));
  for (const auto& r : k) EXPECT_TRUE(r[0] != 'L' || r == std::format("L{}", always) || r == std::format("L{}", beams));

  // a small memory uses keywords only: no embedding calls
  m.search("P1", "where does the pour break", {}, embed);
  EXPECT_EQ(calls, 0);

  // no shared words: the embedding finds the construction joint; the levels summary ranks on its words
  MemorySearchOptions emb;
  emb.min_items_for_embeddings = 0;
  auto sem = refs(m.search("P1", "where does the pour break", {}, embed, emb));
  EXPECT_TRUE(has(sem, std::format("M{}", joint)));
  EXPECT_FALSE(has(sem, std::format("L{}", beams)));
  EXPECT_TRUE(has(refs(m.search("P1", "L3 levels elevation", {}, {})), std::format("S{}", sum)));

  // item vectors are cached: the same search again embeds nothing new
  int before = calls;
  m.search("P1", "where does the pour break", {}, embed, emb);
  EXPECT_EQ(calls, before);

  // the prompt budget holds
  MemorySearchOptions tight = emb;
  tight.max_chars = 40;
  std::size_t chars = 0;
  for (const auto& h : m.search("P1", "beam schedule construction joint levels", {}, embed, tight)) chars += h.text.size();
  EXPECT_LE(chars, 40u);
}

TEST(MemorySearch, ToolRanksOnTheQueryAlone) {
  MemoryStore m(fresh_dir("mcc_mem_tool"));
  m.add_lesson({.scope = "project", .project = "P1", .rule = "Type C1 is 800x800 on every level"});
  auto beams = m.add_lesson({.scope = "project", .project = "P1", .trigger = "beam", .rule = "Beam B1 is 300x600"});
  mcp::McpServer server{"t", "1"};
  MemoryToolContext ctx;
  ctx.store = &m;
  ctx.project = "P1";
  register_memory_tools(server, ctx);
  json r = server.call_tool("memory_search", {{"query", "beam B1 size"}});
  auto matches = r["structuredContent"]["matches"];
  ASSERT_FALSE(matches.empty()) << r.dump();
  EXPECT_EQ(matches[0]["ref"], std::format("L{}", beams));  // not the pinned C1 rule first
  EXPECT_TRUE(server.call_tool("memory_search", {{"query", "staircase handrail"}})["structuredContent"]["matches"].empty());
}
