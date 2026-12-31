// Edits of several elements at once, the checks, their MCP tools, and changes asked for in chat.
#include <gtest/gtest.h>

#include "agent/draft_edits.hpp"
#include "mcp/model_tools.hpp"
#include "model/edit_ops.hpp"

using namespace mcc;
using namespace mcc::model;
using nlohmann::json;

namespace {

// 3 x 2 grid at 9 m x 6 m, levels L1..L3, a column on every intersection of L1-L2 and beams along A.
struct EditOps : ::testing::Test {
  void SetUp() override {
    d.begin_step("s");
    d.upsert("L1", Level{"L1", 0});
    d.upsert("L2", Level{"L2", 4000});
    d.upsert("L3", Level{"L3", 8000});
    d.define_type({"C1", Category::Column, {ProfileKind::Rectangle, 800, 800}});
    d.define_type({"B1", Category::Beam, {ProfileKind::Rectangle, 300, 600}});
    for (int i = 0; i < 3; ++i) grid[std::to_string(i + 1)] = d.upsert("g" + std::to_string(i), Grid{std::to_string(i + 1), {i * 9000.0, -2000}, {i * 9000.0, 8000}});
    for (int j = 0; j < 2; ++j) grid[std::string(1, char('A' + j))] = d.upsert("h" + std::to_string(j), Grid{std::string(1, char('A' + j)), {-2000, j * 6000.0}, {20000, j * 6000.0}});
    for (int i = 0; i < 3; ++i)
      for (int j = 0; j < 2; ++j) col[i][j] = d.upsert("c" + std::to_string(i) + std::to_string(j), Column{"C1", "L1", "L2", {i * 9000.0, j * 6000.0}});
    beam = d.upsert("b", Beam{"B1", "L2", {0, 0}, {9000, 0}});
    d.commit_step();
    mcp::register_model_tools(server, d, {.edit_scope = [this] { return scope; }});
  }
  Vec2 at(ElementId id) { return std::get<Column>(d.find(id)->data).position; }
  json call(const char* tool, const json& args = json::object()) { return server.call_tool(tool, args); }

  Document d;
  mcp::McpServer server{"t", "1"};
  std::string scope;
  std::map<std::string, ElementId> grid;
  ElementId col[3][2], beam;
};

}  // namespace

TEST_F(EditOps, ListsGridsInOrderWithSpacings) {
  const json out = call("list_grids")["structuredContent"]["directions"];
  ASSERT_EQ(out.size(), 2u);
  EXPECT_EQ(out[0]["direction"], "vertical");
  EXPECT_EQ(out[0]["lines"][1]["label"], "2");
  EXPECT_EQ(out[0]["lines"][1]["to_next"], 9000.0);
  EXPECT_EQ(out[0]["overall"], 18000.0);
  EXPECT_EQ(out[1]["direction"], "horizontal");
  EXPECT_EQ(out[1]["lines"][0]["label"], "A");
}

TEST_F(EditOps, MovedGridLineTakesWhatStandsOnIt) {
  EXPECT_TRUE(call("move_grids", {{"labels", {"2", "9"}}, {"by_mm", {500, 0}}, {"with_elements", true}})["isError"]);
  const json r = call("move_grids", {{"labels", {"2"}}, {"by_mm", {500, 0}}, {"with_elements", true}});
  EXPECT_EQ(r["structuredContent"]["moved_elements"], 3);  // two columns and the end of the beam
  EXPECT_EQ(at(col[1][0]), (Vec2{9500, 0}));
  EXPECT_EQ(at(col[2][0]), (Vec2{18000, 0}));
  EXPECT_EQ(std::get<Beam>(d.find(beam)->data).start, (Vec2{0, 0}));
  EXPECT_EQ(std::get<Beam>(d.find(beam)->data).end, (Vec2{9500, 0}));
  EXPECT_FALSE(call("undo")["isError"]);
  EXPECT_EQ(at(col[1][0]), (Vec2{9000, 0}));
  EXPECT_FALSE(call("redo")["isError"]);
  EXPECT_EQ(at(col[1][0]), (Vec2{9500, 0}));
}

TEST_F(EditOps, RenamesKeepWhatRefersToThem) {
  EXPECT_FALSE(call("rename_level", {{"name", "L2"}, {"new_name", "2ND"}})["isError"]);
  EXPECT_FALSE(d.find_level("L2"));
  EXPECT_EQ(std::get<Column>(d.find(col[0][0])->data).top_level, "2ND");
  EXPECT_EQ(std::get<Beam>(d.find(beam)->data).level, "2ND");
  EXPECT_TRUE(call("rename_level", {{"name", "L1"}, {"new_name", "L3"}})["isError"]);
  EXPECT_FALSE(call("rename_grid", {{"label", "2"}, {"new_label", "2a"}})["isError"]);
  EXPECT_TRUE(call("rename_grid", {{"label", "3"}, {"new_label", "A"}})["isError"]);
}

TEST_F(EditOps, CopiesATypicalFloor) {
  json r = call("copy_to_levels", {{"from_level", "L1"}, {"levels", {"L2"}}});
  EXPECT_EQ(r["structuredContent"]["created"], 6);
  r = call("copy_to_levels", {{"from_level", "L1"}, {"levels", {"L2"}}});
  EXPECT_EQ(r["structuredContent"]["created"], 0);
  EXPECT_EQ(r["structuredContent"]["already_there"], 6);
  const std::size_t n = d.size();
  EXPECT_TRUE(call("copy_to_levels", {{"from_level", "L1"}, {"levels", {"L3"}}})["isError"]);  // no level above L3 for the tops
  EXPECT_EQ(d.size(), n);
}

TEST_F(EditOps, ChecksAndSnaps) {
  EXPECT_FALSE(call("move_elements", {{"ids", {col[1][0]}}, {"by_mm", {30, -20}}})["isError"]);
  EXPECT_FALSE(call("move_elements", {{"ids", {col[1][1]}}, {"by_mm", {1200, 0}}})["isError"]);
  EXPECT_TRUE(call("move_elements", {{"ids", {grid["1"]}}, {"by_mm", {30, -20}}})["isError"]);
  d.begin_step("x");
  const ElementId loose = d.upsert("loose", Beam{"B1", "L2", {0, 6000}, {4000, 3000}});
  const ElementId floating = d.upsert("floating", Column{"C1", "L2", "L3", {4500, 6000}});
  d.commit_step();
  ModelCheck c = check_model(d);
  ASSERT_EQ(c.columns_off_grid.size(), 3u);
  EXPECT_EQ(c.beams_unsupported, std::vector{loose});
  EXPECT_EQ(c.columns_unsupported, std::vector{floating});
  EXPECT_EQ(call("snap_to_grid")["structuredContent"]["moved"], 1);  // the one 1.2 m off stays
  EXPECT_EQ(at(col[1][0]), (Vec2{9000, 0}));
  EXPECT_EQ(call("check_model")["structuredContent"]["columns_off_grid"]["count"], 2);
}

TEST_F(EditOps, NotDuringABuild) {
  scope = "L1:Column:S1";
  EXPECT_TRUE(call("move_elements", {{"ids", {col[0][0]}}, {"by_mm", {1, 1}}})["isError"]);
  EXPECT_TRUE(call("undo")["isError"]);
  EXPECT_FALSE(call("list_grids")["isError"]);
  EXPECT_FALSE(d.in_step());
}

// Asked for in chat: tried on a copy, shown on a card, and only Apply changes the model, as one step.
TEST_F(EditOps, ChatChangeWaitsForApply) {
  agent::DraftEdits draft(d, 0.7);
  auto ask = [&](const char* tool, json args) { return draft.call({"1", tool, std::move(args)}); };
  EXPECT_FALSE(ask("query_elements", json::object()));  // nothing drafted: the real model answers
  EXPECT_FALSE(ask("crop_region", json::object()));
  EXPECT_TRUE((*ask("move_elements", {{"ids", {99999}}, {"by_mm", {1, 0}}}))["isError"]);
  EXPECT_FALSE(draft.changed());
  EXPECT_FALSE((*ask("delete_grids", {{"labels", {"3"}}}))["isError"]);
  EXPECT_FALSE((*ask("create_grids", {{"grids", {{{"label", "3"}, {"start", {17000, 0}}, {"end", {17000, 9000}}}}}}))["isError"]);
  EXPECT_FALSE((*ask("move_elements", {{"ids", {col[2][0]}}, {"by_mm", {-1000, 0}}}))["isError"]);
  EXPECT_EQ((*ask("list_grids", json::object()))["structuredContent"]["directions"][0]["overall"], 17000.0);  // sees its own draft
  EXPECT_EQ(at(col[2][0]), (Vec2{18000, 0}));

  const agent::EditProposal p = draft.proposal("grid 3 is at 17000");
  EXPECT_NE(p.render().find("1 added, 1 changed, 1 deleted"), std::string::npos) << p.render();
  const agent::ApplyResult r = agent::apply_edit(server, d, p, "", 0);
  EXPECT_EQ(r.deleted, 1);
  EXPECT_EQ(at(col[2][0]), (Vec2{17000, 0}));
  EXPECT_TRUE(said_by_user(d.find(col[2][0])->provenance));
  EXPECT_FALSE(said_by_user(d.find(col[0][0])->provenance));
  EXPECT_THROW(agent::apply_edit(server, d, p, "", 0), std::runtime_error);  // the model is no longer the one it was tried on
  d.undo();
  EXPECT_EQ(at(col[2][0]), (Vec2{18000, 0}));
  EXPECT_TRUE(d.find(grid["3"]));
}
