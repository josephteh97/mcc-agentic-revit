// Screenshot-guided edits (task 12.8): id-buffer resolution, proposal before change, one-step undo,
// evidence and attachment stored, the external-screenshot path with a mock model, and the lesson offer.
#include <gtest/gtest.h>

#include <filesystem>
#include <format>

#include <SQLiteCpp/Database.h>

#include "agent/screenshot_edit.hpp"
#include "drawing/image.hpp"
#include "mcp/model_tools.hpp"
#include "mcp/server.hpp"
#include "mock_vlm.hpp"
#include "model/demo.hpp"
#include "model/project_file.hpp"
#include "model/serialize.hpp"

using namespace mcc;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

// A 100x80 "capture" with three columns side by side (ids 41, 42, 43) and one far away (44).
agent::Attachment capture_with_columns() {
  agent::Attachment a;
  a.source = "capture_3d";
  a.width = 100;
  a.height = 80;
  a.png = drawing::encode_png({100, 80, std::vector<std::uint8_t>(100 * 80 * 4, 200)});
  a.id_buffer.assign(100 * 80, 0);
  auto fill = [&](std::uint32_t id, int x0, int y0, int x1, int y1) {
    for (int y = y0; y < y1; ++y)
      for (int x = x0; x < x1; ++x) a.id_buffer[std::size_t(y) * 100 + x] = id;
  };
  fill(41, 10, 10, 20, 30);
  fill(42, 30, 10, 40, 30);
  fill(43, 50, 10, 60, 30);
  fill(44, 85, 60, 95, 75);
  return a;
}

model::ElementId id_of(const model::Document& d, const std::string& step, const std::string& key) {
  auto id = d.find_by_key(step, key);
  EXPECT_TRUE(id) << step << "/" << key;
  return id.value_or(0);
}

std::string type_of(const model::Document& d, model::ElementId id) {
  json j;
  model::to_json(j, d.find(id)->data);
  return j.value("type", std::string{});
}

struct EditFixture : ::testing::Test {
  void SetUp() override {
    model::build_demo_storey(doc);
    mcp::register_model_tools(server, doc);
    cols = {id_of(doc, "demo-L2", "col-A1"), id_of(doc, "demo-L2", "col-B1"), id_of(doc, "demo-L2", "col-C1")};
  }
  model::Document doc;
  mcp::McpServer server{"test", "0"};
  std::vector<model::ElementId> cols;
};

}  // namespace

TEST(ScreenshotMarks, RectangleOverIdBufferGivesExactlyTheMarkedElements) {
  auto a = capture_with_columns();
  a.marks.push_back({"rect", {{5, 5}, {65, 35}}});
  EXPECT_EQ(agent::ids_under_marks(a), (std::vector<model::ElementId>{41, 42, 43}));
}

TEST(ScreenshotMarks, RingAndSliverRules) {
  auto a = capture_with_columns();
  // freehand ring around 42 only
  a.marks.push_back({"ring", {{28, 5}, {42, 5}, {44, 20}, {42, 35}, {28, 35}, {26, 20}}});
  EXPECT_EQ(agent::ids_under_marks(a), (std::vector<model::ElementId>{42}));
  // a rectangle that only grazes 41's edge (2 pixels wide, 1 tall) does not count it
  a.marks = {{"rect", {{19, 29}, {20.4f, 29.6f}}}};
  EXPECT_TRUE(agent::ids_under_marks(a).empty());
  // no id buffer (external screenshot): nothing is resolved without the agent
  auto ext = capture_with_columns();
  ext.source = "external";
  ext.marks.push_back({"rect", {{0, 0}, {100, 80}}});
  EXPECT_TRUE(agent::ids_under_marks(ext).empty());
}

TEST(ScreenshotMarks, DrawingCaptureMapsMarksToSheetPoints) {
  agent::Attachment a;
  a.source = "capture_drawing";
  a.width = 200;
  a.height = 100;
  a.sheet_id = "S1";
  a.sheet_region = std::array<double, 4>{1000, 500, 1400, 700};  // 2 sheet pt per pixel
  a.marks.push_back({"rect", {{50, 20}, {100, 60}}});
  auto r = agent::marked_sheet_region(a);
  ASSERT_TRUE(r);
  EXPECT_DOUBLE_EQ((*r)[0], 1100);
  EXPECT_DOUBLE_EQ((*r)[1], 540);
  EXPECT_DOUBLE_EQ((*r)[2], 1200);
  EXPECT_DOUBLE_EQ((*r)[3], 620);
}

TEST(ScreenshotAttach, OnlyPngAndJpegAreAccepted) {
  std::string png = drawing::encode_png({4, 3, std::vector<std::uint8_t>(4 * 3 * 4, 128)});
  auto a = agent::attachment_from_file_bytes(png);
  ASSERT_TRUE(a);
  EXPECT_EQ(a->width, 4);
  EXPECT_EQ(a->source, "external");
  EXPECT_FALSE(agent::attachment_from_file_bytes("GIF89a not an accepted image"));
  EXPECT_FALSE(agent::attachment_from_file_bytes("%PDF-1.7 ..."));
  // marks are burnt in red for the model; the result is still a PNG of the same size
  std::string burnt = agent::burn_marks(png, {{"rect", {{0, 0}, {3, 2}}}});
  auto img = drawing::decode_png(burnt);
  ASSERT_TRUE(img);
  EXPECT_EQ(img->width, 4);
  EXPECT_EQ(img->rgba[0], 255);
  EXPECT_EQ(img->rgba[1], 0);
}

TEST_F(EditFixture, ProposalChangesNothingUntilApplied) {
  const auto rev = doc.revision();
  auto p = agent::rule_based_edit(doc, "make these 900x900", cols);
  ASSERT_FALSE(p.empty());
  EXPECT_EQ(doc.revision(), rev);  // drafting (and Cancel = dropping the proposal) leaves the model alone
  int sets = 0, defs = 0;
  for (const auto& op : p.ops) {
    sets += op.op == "set";
    defs += op.op == "define_type";
  }
  EXPECT_EQ(sets, 3);
  EXPECT_EQ(defs, 1);
  EXPECT_NE(p.render().find("\"C1 800x800\" -> \"C1 900x900\""), std::string::npos) << p.render();
  for (auto id : cols) EXPECT_EQ(type_of(doc, id), "C1 800x800");
}

TEST_F(EditFixture, SizeEditIgnoresTheSlabBehindTheMarkedColumns) {
  auto targets = cols;
  targets.push_back(id_of(doc, "demo-L2", "slab"));
  auto p = agent::rule_based_edit(doc, "make these 900x900", targets);
  int sets = 0;
  for (const auto& op : p.ops) sets += op.op == "set";
  EXPECT_EQ(sets, 3);
  EXPECT_EQ(p.elements, cols);
  // columns and beams together: which one is meant is not clear, so the model is asked
  targets.push_back(id_of(doc, "demo-L2", "bx-A0"));
  EXPECT_TRUE(agent::rule_based_edit(doc, "make these 900x900", targets).empty());
}

TEST_F(EditFixture, ApplyIsOneStepWithEvidenceAndOneUndoRevertsIt) {
  auto p = agent::rule_based_edit(doc, "make these 900x900", cols);
  auto r = agent::apply_edit(server, doc, p, "edit-7", 7);
  EXPECT_EQ(r.step_id, "edit-7");
  EXPECT_EQ(r.touched.size(), 3u);
  ASSERT_NE(doc.find_type("C1 900x900"), nullptr);
  for (auto id : cols) {
    EXPECT_EQ(type_of(doc, id), "C1 900x900");
    const auto& pv = doc.find(id)->provenance;
    EXPECT_EQ(pv.status, model::Status::Verified);
    ASSERT_FALSE(pv.evidence.empty());
    EXPECT_EQ(pv.evidence.back().sheet_id, "user-screenshot");
    EXPECT_EQ(pv.evidence.back().quote, "make these 900x900");
    EXPECT_EQ(pv.evidence.back().attachment_id, 7);
  }
  // other C1 columns are untouched
  EXPECT_EQ(type_of(doc, id_of(doc, "demo-L2", "col-D1")), "C1 800x800");

  doc.undo();  // one undo reverts the whole edit
  for (auto id : cols) {
    EXPECT_EQ(type_of(doc, id), "C1 800x800");
    EXPECT_TRUE(doc.find(id)->provenance.evidence.empty() || doc.find(id)->provenance.evidence.back().sheet_id != "user-screenshot");
  }
  EXPECT_EQ(doc.find_type("C1 900x900"), nullptr);
}

TEST_F(EditFixture, FailedApplyLeavesTheModelUnchanged) {
  agent::EditProposal p;
  p.user_text = "delete these and rename";
  p.ops.push_back({"set", cols[0], {{"type", "C1 900x900"}}, {{"type", "C1 800x800"}}, "c"});  // type does not exist
  const auto rev = doc.revision();
  EXPECT_THROW(agent::apply_edit(server, doc, p, "edit-1", 1), std::runtime_error);
  EXPECT_FALSE(doc.in_step());
  EXPECT_EQ(type_of(doc, cols[0]), "C1 800x800");
  EXPECT_FALSE(doc.can_redo());
  (void)rev;
}

TEST_F(EditFixture, DeleteByWordsAndModelEditsAreLimitedToTheMarkedElements) {
  auto del = agent::rule_based_edit(doc, "please delete this", {cols[0]});
  ASSERT_EQ(del.ops.size(), 1u);
  EXPECT_EQ(del.ops[0].op, "delete");

  json reply = {{"summary", "Move one column, delete another"},
                {"edits",
                 {{{"op", "set"}, {"element_id", cols[0]}, {"data", {{"rotation_deg", 45}}}},
                  {{"op", "set"}, {"element_id", cols[1]}, {"data", {{"colour", "red"}}}},          // unknown field
                  {{"op", "delete"}, {"element_id", id_of(doc, "demo-L2", "col-D4")}},            // not marked
                  {{"op", "set"}, {"element_id", cols[2]}, {"data", {{"type", "C9 does-not-exist"}}}},
                  {{"op", "add"}, {"tool", "create_beams"}, {"item", {{"type", "B1 400x700"}, {"level", "L2"}, {"start", {0, 0}}, {"end", {0, 4000}}}}}}}};
  auto p = agent::parse_edit(reply, "fix these", doc, cols);
  ASSERT_EQ(p.ops.size(), 2u) << p.render();
  EXPECT_EQ(p.ops[0].op, "set");
  EXPECT_EQ(p.ops[0].before["rotation_deg"], 0.0);
  EXPECT_EQ(p.ops[1].op, "add");
  EXPECT_NE(p.summary.find("left out 3"), std::string::npos) << p.summary;

  auto r = agent::apply_edit(server, doc, p, "edit-2", 2);
  EXPECT_EQ(r.touched.size(), 2u);
  const auto* added = doc.find(r.touched[1]);
  ASSERT_NE(added, nullptr);
  EXPECT_EQ(added->provenance.evidence.at(0).attachment_id, 2);
}

TEST_F(EditFixture, LessonIsOfferedOnlyForASystematicCorrection) {
  EXPECT_FALSE(agent::lesson_from_edit(doc, agent::rule_based_edit(doc, "make these 900x900", cols)));  // 3 of 24: a one-off

  std::vector<model::ElementId> all_c1;
  for (const auto* e : doc.elements(model::Category::Column))
    if (type_of(doc, e->id) == "C1 800x800") all_c1.push_back(e->id);
  ASSERT_EQ(all_c1.size(), 24u);
  auto p = agent::rule_based_edit(doc, "make these 900x900", all_c1);
  auto lesson = agent::lesson_from_edit(doc, p);
  ASSERT_TRUE(lesson);
  EXPECT_TRUE(lesson->teaching);
  ASSERT_EQ(lesson->lessons.size(), 1u);
  EXPECT_NE(lesson->lessons[0].rule.find("Type C1 columns are 900x900, not 800x800"), std::string::npos) << lesson->lessons[0].rule;
  EXPECT_EQ(lesson->lessons[0].trigger, "C1");
}

TEST_F(EditFixture, ExternalScreenshotIdentifiesThenProposesWithMockModel) {
  const auto beam = id_of(doc, "demo-L2", "bx-A0");
  int calls = 0;
  mcc_test::MockServer vlm([&](const json& req) {
    ++calls;
    EXPECT_TRUE(mcc_test::has_image(req));
    std::string task = mcc_test::first_user_text(req);
    if (task.find("OUTSIDE this app") != std::string::npos)
      return mcc_test::reply_text(json{{"element_ids", {beam, 999999}}, {"reason", "the marked beam is on grid A between 1 and 2"}}.dump());
    return mcc_test::reply_text(json{{"summary", "Lift the beam 200 mm"}, {"edits", {{{"op", "set"}, {"element_id", beam}, {"data", {{"top_offset", 200}}}}}}}.dump());
  });
  agent::VlmClient client(vlm.config());
  auto shot = agent::attachment_from_file_bytes(drawing::encode_png({20, 10, std::vector<std::uint8_t>(20 * 10 * 4, 90)}));
  ASSERT_TRUE(shot);
  shot->marks.push_back({"rect", {{2, 2}, {8, 8}}});

  auto c = agent::identify_elements(client, *shot, "this beam should be 200 higher", doc, std::nullopt);
  EXPECT_EQ(c.ids, std::vector<model::ElementId>{beam});  // unknown id dropped
  EXPECT_FALSE(c.reason.empty());
  // (the app highlights c.ids and waits for the user to confirm before proposing)
  const auto rev = doc.revision();
  auto p = agent::propose_edit(client, *shot, "this beam should be 200 higher", doc, c.ids);
  EXPECT_EQ(doc.revision(), rev);
  ASSERT_EQ(p.ops.size(), 1u);
  EXPECT_EQ(p.ops[0].data["top_offset"], 200);
  EXPECT_EQ(calls, 2);

  json none = {{"element_ids", json::array()}, {"reason", "this is a photo of a cat"}};
  EXPECT_TRUE(agent::parse_candidates(none, doc).ids.empty());
}

TEST(ScreenshotStore, AttachmentRoundTripsThroughTheProjectFile) {
  const fs::path file = fs::temp_directory_path() / std::format("mcc-attach-{}.mccbim", GetCurrentProcessId());
  fs::remove(file);
  auto a = capture_with_columns();
  a.id = 3;
  a.user_text = "make these 900x900";
  a.camera = {{"yaw", 30}};
  a.marks.push_back({"rect", {{5, 5}, {65, 35}}});
  {
    model::ProjectFile pf(file);
    agent::save_attachment(pf.db(), a);
    EXPECT_EQ(agent::max_attachment_id(pf.db()), 3);
  }
  {
    model::ProjectFile pf(file);
    auto b = agent::load_attachment(pf.db(), 3);
    ASSERT_TRUE(b);
    EXPECT_EQ(b->png, a.png);
    EXPECT_EQ(b->user_text, a.user_text);
    EXPECT_EQ(b->source, "capture_3d");
    ASSERT_EQ(b->marks.size(), 1u);
    EXPECT_EQ(b->marks[0].points[1][0], 65.f);
    EXPECT_FALSE(agent::load_attachment(pf.db(), 4));
  }
  fs::remove(file);
}
