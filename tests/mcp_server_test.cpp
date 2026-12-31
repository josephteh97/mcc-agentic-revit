#include <gtest/gtest.h>

#include <filesystem>
#include <set>

#include "mcp/model_tools.hpp"
#include "mcp/server.hpp"
#include "model/demo.hpp"
#include "model/properties.hpp"

using namespace mcc;
using nlohmann::json;

namespace {

json rpc(mcp::McpServer& s, const std::string& method, json params = json::object(), int id = 1) {
  auto r = s.handle({{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}});
  return r ? *r : json(nullptr);
}

json call(mcp::McpServer& s, const std::string& tool, json args) {
  return rpc(s, "tools/call", {{"name", tool}, {"arguments", args}})["result"];
}

struct Fixture : ::testing::Test {
  model::Document doc;
  mcp::McpServer server{"mcc-bim-studio", "test"};
  void SetUp() override {
    mcp::register_model_tools(server, doc);
    model::build_demo_storey(doc);  // levels L1..L3, grids A-D / 1-4, types
  }
};

// The demo storey already has elements where some tests want to build.
void clear(model::Document& doc, model::Category c) {
  std::vector<model::ElementId> ids;
  for (const auto* e : doc.elements(c)) ids.push_back(e->id);
  model::delete_elements(doc, ids);
}

}  // namespace

TEST(McpProtocol, InitializeAndNotifications) {
  mcp::McpServer s("mcc-bim-studio", "0.1.0");
  json r = rpc(s, "initialize", {{"protocolVersion", "2025-06-18"}, {"capabilities", json::object()},
                                 {"clientInfo", {{"name", "t"}, {"version", "1"}}}});
  EXPECT_EQ(r["result"]["protocolVersion"], "2025-06-18");
  EXPECT_EQ(r["result"]["serverInfo"]["name"], "mcc-bim-studio");
  EXPECT_TRUE(r["result"]["capabilities"].contains("tools"));
  EXPECT_FALSE(s.handle({{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}).has_value());
  EXPECT_EQ(rpc(s, "ping")["result"], json::object());
}

TEST(McpProtocol, Errors) {
  mcp::McpServer s("x", "1");
  EXPECT_EQ(rpc(s, "nope")["error"]["code"], -32601);
  EXPECT_EQ(json::parse(*s.handle_line("{not json"))["error"]["code"], -32700);
  EXPECT_EQ(json::parse(*s.handle_line("[]"))["error"]["code"], -32600);
  EXPECT_EQ(rpc(s, "tools/call", {{"name", "missing"}})["error"]["code"], -32602);
  EXPECT_EQ((*s.handle({{"id", 3}, {"method", "ping"}}))["error"]["code"], -32600);  // no jsonrpc field
}

TEST_F(Fixture, ToolListHasCatalogue) {
  std::set<std::string> names;
  const json list = rpc(server, "tools/list");
  for (const auto& t : list["result"]["tools"]) {
    names.insert(t["name"]);
    EXPECT_EQ(t["inputSchema"]["type"], "object");
  }
  for (const char* n : {"begin_step", "commit_step", "rollback_step", "create_levels", "create_grids", "define_type",
                        "place_columns", "create_beams", "create_slabs", "create_walls", "set_properties",
                        "query_elements", "delete_elements", "snapshot_view", "get_model_summary"})
    EXPECT_TRUE(names.contains(n)) << n;
}

TEST_F(Fixture, SchemaViolationIsToolErrorAndModelUnchanged) {
  auto before = doc.size();
  json r = call(server, "place_columns", {{"columns", {{{"type", "C1 800x800"}, {"base_level", "L1"}}}}});
  EXPECT_TRUE(r["isError"]);
  EXPECT_NE(r["content"][0]["text"].get<std::string>().find("top_level"), std::string::npos);
  EXPECT_EQ(doc.size(), before);
  EXPECT_TRUE(call(server, "create_levels", {{"levels", {{{"name", "L9"}, {"elevation", 1}, {"bogus", 1}}}}})["isError"]);
}

TEST_F(Fixture, AtGridAcceptsTheShapesSmallModelsWrite) {
  // Live run, Gemma-SEA-LION 4B: "at_grid: expected array, got object".
  json r = call(server, "place_columns",
                {{"step_id", "s-grid"},
                 {"columns", {{{"type", "C1 800x800"}, {"base_level", "L1"}, {"top_level", "L2"}, {"at_grid", {"A", "1"}}},
                              {{"type", "C1 800x800"}, {"base_level", "L1"}, {"top_level", "L2"}, {"at_grid", {{"grid", {"B", "1"}}}}},
                              {{"type", "C1 800x800"}, {"base_level", "L1"}, {"top_level", "L2"}, {"at_grid", {{"v", "C"}, {"h", "1"}}}}}}});
  EXPECT_FALSE(r["isError"]);
  EXPECT_EQ(r["structuredContent"]["ok_count"], 3) << r.dump();
  json bad = call(server, "place_columns",
                  {{"columns", {{{"type", "C1 800x800"}, {"base_level", "L1"}, {"top_level", "L2"}, {"at_grid", {{"v", "C"}}}}}}});
  EXPECT_EQ(bad["structuredContent"]["error_count"], 1);
}

TEST_F(Fixture, OffsetPlacesElementsOffTheGrid) {
  clear(doc, model::Category::Column);
  clear(doc, model::Category::Beam);
  json r = call(server, "place_columns",
                {{"step_id", "off"},
                 {"columns", {{{"type", "C1 800x800"}, {"base_level", "L1"}, {"top_level", "L2"}, {"at_grid", {"A", "1"}}, {"offset_mm", {0, -170}}},
                              {{"type", "C1 800x800"}, {"base_level", "L1"}, {"top_level", "L2"}, {"at_grid", {"A", "1"}}, {"offset_mm", {3000, 500}}}}}});
  ASSERT_EQ(r["structuredContent"]["ok_count"], 2) << r.dump();
  auto columns = doc.elements(model::Category::Column);
  ASSERT_EQ(columns.size(), 2u);
  EXPECT_EQ(std::get<model::Column>(columns[0]->data).position, (model::Vec2{0, -170}));
  EXPECT_EQ(std::get<model::Column>(columns[1]->data).position, (model::Vec2{3000, 500}));
  json b = call(server, "create_beams",
                {{"beams", {{{"type", "B1 400x700"}, {"level", "L2"}, {"start", {{"grid", {"A", "1"}}, {"offset_mm", {0, 2100}}}}, {"end", {{"grid", {"B", "1"}}, {"offset_mm", {0, 2100}}}}}}}});
  ASSERT_EQ(b["structuredContent"]["ok_count"], 1) << b["structuredContent"].dump();
  EXPECT_DOUBLE_EQ(std::get<model::Beam>(doc.elements(model::Category::Beam)[0]->data).start.y, 2100);
}

TEST_F(Fixture, WallTopMustBeAboveItsBase) {
  json r = call(server, "create_walls",
                {{"walls", {{{"type", "W1 300"}, {"base_level", "L2"}, {"top_level", "L1"}, {"start", {0, 0}}, {"end", {3000, 0}}}}}});
  EXPECT_EQ(r["structuredContent"]["error_count"], 1);
  EXPECT_NE(r.dump().find("top level must be above"), std::string::npos) << r.dump();
}

TEST_F(Fixture, BatchPlacementReportsPerItemErrors) {
  clear(doc, model::Category::Column);
  json r = call(server, "place_columns",
                {{"step_id", "L1-extra"},
                 {"columns",
                  {{{"type", "C1 800x800"}, {"base_level", "L1"}, {"top_level", "L2"}, {"x", 100000}, {"y", 0}},
                   {{"type", "C9 missing"}, {"base_level", "L1"}, {"top_level", "L2"}, {"x", 101000}, {"y", 0}},
                   {{"type", "C1 800x800"}, {"base_level", "L1"}, {"top_level", "L2"}, {"at_grid", {"A", "1"}},
                    {"status", "Unverified"}, {"confidence", 0.4},
                    {"evidence", {{{"sheet_id", "S-201"}, {"quote", "C1"}}}}}}}});
  ASSERT_FALSE(r["isError"]);
  auto sc = r["structuredContent"];
  EXPECT_EQ(sc["ok_count"], 2);
  EXPECT_EQ(sc["error_count"], 1);
  EXPECT_FALSE(sc["results"][1]["ok"]);
  EXPECT_NE(sc["results"][1]["error"].get<std::string>().find("C9 missing"), std::string::npos);
  EXPECT_EQ(sc["step_id"], "L1-extra");
  EXPECT_FALSE(doc.in_step());

  // at_grid ['A','1'] is the origin in the demo
  const auto* e = doc.find(sc["results"][2]["element_id"].get<model::ElementId>());
  const auto& c = std::get<model::Column>(e->data);
  EXPECT_DOUBLE_EQ(c.position.x, 0);
  EXPECT_DOUBLE_EQ(c.position.y, 0);
  EXPECT_EQ(e->provenance.status, model::Status::Unverified);
  EXPECT_EQ(e->provenance.evidence.at(0).sheet_id, "S-201");
}

TEST_F(Fixture, RerunSameStepIsIdempotent) {
  clear(doc, model::Category::Beam);
  json args = {{"step_id", "beams-L2"},
               {"beams", {{{"type", "B1 400x700"}, {"level", "L2"}, {"start", {{"grid", {"A", "1"}}}}, {"end", {{"grid", {"B", "1"}}}}, {"key", "B-A1-B1"}}}}};
  auto before = doc.size();
  EXPECT_EQ(call(server, "create_beams", args)["structuredContent"]["results"][0]["action"], "created");
  EXPECT_EQ(call(server, "create_beams", args)["structuredContent"]["results"][0]["action"], "updated");
  EXPECT_EQ(doc.size(), before + 1);
}

TEST_F(Fixture, ExplicitStepsAndRollback) {
  auto before = doc.size();
  EXPECT_FALSE(call(server, "begin_step", {{"step_id", "trial"}})["isError"]);
  call(server, "create_walls", {{"walls", {{{"type", "W1 300"}, {"base_level", "L1"}, {"top_level", "L2"}, {"start", {0, 0}}, {"end", {3000, 0}}}}}});
  EXPECT_TRUE(doc.in_step());  // tool used the open step, did not commit it
  EXPECT_TRUE(call(server, "create_walls", {{"step_id", "other"}, {"walls", {{{"type", "W1 300"}, {"base_level", "L1"}, {"top_level", "L2"}, {"start", {0, 0}}, {"end", {1, 0}}}}}})["isError"]);
  EXPECT_FALSE(call(server, "rollback_step", json::object())["isError"]);
  EXPECT_EQ(doc.size(), before);
}

TEST_F(Fixture, SetPropertiesQueryAndDelete) {
  json q = call(server, "query_elements", {{"category", "Column"}, {"level", "L1"}, {"limit", 1}});
  auto sc = q["structuredContent"];
  EXPECT_EQ(sc["count"], 16);
  EXPECT_TRUE(sc["truncated"]);
  auto id = sc["elements"][0]["id"].get<model::ElementId>();
  EXPECT_TRUE(sc["elements"][0].contains("bbox"));

  json r = call(server, "set_properties", {{"updates", {{{"element_id", id}, {"data", {{"rotation_deg", 45}}}, {"status", "Unverified"}}}}});
  EXPECT_EQ(r["structuredContent"]["ok_count"], 1);
  EXPECT_DOUBLE_EQ(std::get<model::Column>(doc.find(id)->data).rotation_deg, 45);
  EXPECT_EQ(call(server, "query_elements", {{"status", "Unverified"}})["structuredContent"]["count"], 1);

  EXPECT_EQ(call(server, "delete_elements", {{"ids", {id}}})["structuredContent"]["results"][0]["action"], "deleted");
  EXPECT_EQ(doc.find(id), nullptr);
}

TEST_F(Fixture, DefineTypeValidatesProfile) {
  json good = {{"name", "C5 600x600"}, {"category", "Column"}, {"profile", {{"kind", "rectangle"}, {"width", 600}, {"depth", 600}}}};
  json bad = {{"name", "bad"}, {"category", "Slab"}, {"profile", {{"kind", "rectangle"}, {"width", 1}, {"depth", 1}}}};
  json r = call(server, "define_type", {{"types", json::array({good, bad})}});
  EXPECT_EQ(r["structuredContent"]["ok_count"], 1);
  EXPECT_EQ(r["structuredContent"]["error_count"], 1);
  EXPECT_NE(doc.find_type("C5 600x600"), nullptr);
}

TEST_F(Fixture, SnapshotNeedsWindow) {
  EXPECT_TRUE(call(server, "snapshot_view", json::object())["isError"]);
}

TEST_F(Fixture, CaseSensitiveGridLabels) {
  call(server, "create_grids", {{"grids", {{{"label", "a"}, {"start", {600, -1000}}, {"end", {600, 30000}}}}}});
  json col = {{"type", "C1 800x800"}, {"base_level", "L1"}, {"top_level", "L2"}, {"at_grid", {"a", "2"}}};
  json r = call(server, "place_columns", {{"columns", json::array({col})}});
  auto id = r["structuredContent"]["results"][0]["element_id"].get<model::ElementId>();
  EXPECT_DOUBLE_EQ(std::get<model::Column>(doc.find(id)->data).position.x, 600);  // 'a', not 'A'
}

TEST_F(Fixture, ExportIfcTool) {
  auto path = std::filesystem::temp_directory_path() / "mcc_tool_export.ifc";
  std::filesystem::remove(path);
  json r = call(server, "export_ifc", {{"path", path.string()}, {"project_name", "Demo"}});
  ASSERT_FALSE(r["isError"]) << r.dump();
  EXPECT_EQ(r["structuredContent"]["counts"]["IfcColumn"], 32);
  EXPECT_TRUE(std::filesystem::exists(path));
  EXPECT_TRUE(call(server, "export_ifc", json::object())["isError"]);  // no default path headless
  call(server, "begin_step", {{"step_id", "open"}});
  EXPECT_TRUE(call(server, "export_ifc", {{"path", path.string()}})["isError"]);  // step open
  call(server, "rollback_step", json::object());
}

TEST(WallGuard, AgentCannotTurnGridLinesIntoWalls) {
  model::Document doc;
  mcp::McpServer server{"mcc-bim-studio", "test"};
  mcp::ModelToolHooks hooks;
  hooks.confidence_threshold = 0.7;
  std::string scope = "L1:Wall:S1";
  hooks.edit_scope = [&] { return scope; };
  mcp::register_model_tools(server, doc, hooks);
  doc.begin_step("setup");
  doc.upsert("L1", model::Level{"L1", 0});
  doc.upsert("L2", model::Level{"L2", 4000});
  for (int i = 0; i < 5; ++i) doc.upsert("v" + std::to_string(i), model::Grid{std::to_string(i + 1), {i * 8400.0, -1000}, {i * 8400.0, 9400}});
  doc.upsert("hA", model::Grid{"A", {-1000, 0}, {34600, 0}});
  doc.define_type({"W 250", model::Category::Wall, {model::ProfileKind::Thickness, 0, 0, 0, 250}});
  doc.commit_step();
  auto wall = [&](double x0, double y, double x1, double confidence) {
    json r = call(server, "create_walls",
                  {{"step_id", "L1:Wall:S1"}, {"confidence", confidence}, {"evidence", {{{"sheet_id", "S1"}, {"quote", "RC WALL"}}}},
                   {"walls", {{{"type", "W 250"}, {"base_level", "L1"}, {"top_level", "L2"}, {"start", {x0, y}}, {"end", {x1, y}}}}}});
    return r["structuredContent"].value("ok_count", 0) == 1;
  };
  EXPECT_FALSE(wall(0, 0, 33600, 0.9));   // the whole grid line
  EXPECT_FALSE(wall(0, 0, 8400, 0.3));    // a guess on a grid line
  EXPECT_TRUE(wall(0, 0, 8400, 0.9));     // one bay, seen on the drawing
  EXPECT_TRUE(wall(2000, 3000, 5000, 0.3));  // a core wall off the grid may be a guess
  scope.clear();
  EXPECT_TRUE(wall(0, 0, 33600, 0.9));    // not the build agent: no limit
}

TEST(SamePlace, AnotherSheetOrTheUserEditsInsteadOfDoubling) {
  model::Document doc;
  mcp::McpServer server{"mcc-bim-studio", "test"};
  mcp::register_model_tools(server, doc);
  doc.begin_step("setup");
  doc.upsert("L1", model::Level{"L1", 0});
  doc.upsert("L2", model::Level{"L2", 6000});
  for (double w : {500.0, 800.0, 1000.0})
    doc.define_type({"C " + std::to_string(int(w)), model::Category::Column, {model::ProfileKind::Rectangle, w, w}});
  doc.commit_step();
  auto place = [&](const char* step, const char* type, double x, double confidence, const char* sheet) {
    json r = call(server, "place_columns",
                  {{"step_id", step}, {"confidence", confidence}, {"evidence", {{{"sheet_id", sheet}, {"quote", "C2"}}}},
                   {"columns", {{{"type", type}, {"base_level", "L1"}, {"top_level", "L2"}, {"x", x}, {"y", 0}, {"key", std::string("k-") + step}}}}});
    return r["structuredContent"]["results"][0]["action"].get<std::string>();
  };
  auto type = [&] { return std::get<model::Column>(doc.elements(model::Category::Column).at(0)->data).type; };
  EXPECT_EQ(place("sheet-00", "C 500", 0, 0.3, "S0"), "created");
  EXPECT_EQ(place("sheet-01", "C 800", 40, 0.8, "S1"), "updated");  // the enlarged plan gives the size
  EXPECT_EQ(type(), "C 800");
  EXPECT_EQ(place("sheet-02", "C 500", 0, 0.3, "S2"), "kept");      // a guess does not undo it
  EXPECT_EQ(place("lesson-1", "C 1000", 0, 0.75, "user"), "updated");  // the user knows better
  EXPECT_EQ(place("sheet-03", "C 800", 0, 1.0, "S3"), "kept");
  EXPECT_EQ(type(), "C 1000");
  EXPECT_EQ(doc.elements(model::Category::Column).size(), 1u);
  EXPECT_EQ(place("sheet-04", "C 800", 8400, 0.8, "S4"), "created");  // the next bay
}

TEST(UserType, ABuildDoesNotUndoTheSizeTheUserGave) {
  model::Document doc;
  mcp::McpServer server{"t", "1"};
  std::string scope = "L1:Column:S1";
  mcp::ModelToolHooks hooks;
  hooks.edit_scope = [&] { return scope; };
  mcp::register_model_tools(server, doc, hooks);
  auto define = [&](double width) {
    return server.call_tool("define_type", {{"types", {{{"name", "C1"}, {"category", "Column"}, {"profile", {{"kind", "rectangle"}, {"width", width}, {"depth", 800}}}}}}});
  };
  define(800);
  model::set_type_property(doc, "C1", "width", "900");
  EXPECT_FALSE(define(800)["isError"]);
  EXPECT_DOUBLE_EQ(doc.find_type("C1")->profile.width, 900);
  scope.clear();  // not a build: the user asked for it in chat
  define(1000);
  EXPECT_DOUBLE_EQ(doc.find_type("C1")->profile.width, 1000);
}

TEST(GridScope, OnlyTheGridItemSetsGridLinesDuringABuild) {
  model::Document doc;
  mcp::McpServer server{"t", "1"};
  std::string scope = "levels";  // the item that reads sections and elevations
  mcp::ModelToolHooks hooks;
  hooks.edit_scope = [&] { return scope; };
  mcp::register_model_tools(server, doc, hooks);
  const json grid = {{"grids", {{{"label", "1"}, {"start", {0, 0}}, {"end", {0, 9000}}}}}};
  EXPECT_TRUE(server.call_tool("create_grids", grid)["isError"]);
  EXPECT_EQ(doc.size(), 0u);
  scope = "grids:PLAN";
  EXPECT_FALSE(server.call_tool("create_grids", grid)["isError"]);
  scope.clear();  // asked for in chat
  EXPECT_FALSE(server.call_tool("create_grids", grid)["isError"]);
  // delete_grids: an unknown label deletes nothing; one undo brings the line back
  const std::size_t before = doc.size();  // every line called "1"
  EXPECT_TRUE(server.call_tool("delete_grids", {{"labels", {"1", "9"}}})["isError"]);
  EXPECT_EQ(doc.size(), before);
  scope = "L1:Column:S1";
  EXPECT_TRUE(server.call_tool("delete_grids", {{"labels", {"1"}}})["isError"]);
  scope.clear();
  EXPECT_EQ(server.call_tool("delete_grids", {{"labels", {"1"}}})["structuredContent"]["deleted"], before);
  EXPECT_EQ(doc.size(), 0u);
  doc.undo();
  EXPECT_EQ(doc.size(), before);
}
