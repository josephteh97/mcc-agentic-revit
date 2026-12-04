#include <gtest/gtest.h>

#include <fpdf_edit.h>
#include <fpdf_save.h>
#include <fpdfview.h>

#include <filesystem>
#include <fstream>

#include "core/utf8.hpp"
#include "core/config.hpp"
#include "drawing/drawing_set.hpp"
#include "drawing/grid_detect.hpp"
#include "mcp/drawing_tools.hpp"

using namespace mcc;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

struct Writer : FPDF_FILEWRITE {
  std::string data;
};

// Two pages: 400x300 pt upright, and the same content with /Rotate 90.
fs::path make_test_pdf() {
  drawing::DrawingSet init;  // ensures PDFium is initialised
  FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
  for (int i = 0; i < 2; ++i) {
    FPDF_PAGE page = FPDFPage_New(doc, i, 400, 300);
    FPDF_FONT font = FPDFText_LoadStandardFont(doc, "Helvetica");
    auto add = [&](const wchar_t* text, double x, double y) {
      FPDF_PAGEOBJECT t = FPDFPageObj_CreateTextObj(doc, font, 12);
      FPDFText_SetText(t, reinterpret_cast<FPDF_WIDESTRING>(text));
      FPDFPageObj_Transform(t, 1, 0, 0, 1, x, y);
      FPDFPage_InsertObject(page, t);
    };
    add(L"C1 800x800", 50, 250);  // near the top-left
    add(L"5700", 300, 40);        // near the bottom-right
    if (i == 1) FPDFPage_SetRotation(page, 1);
    FPDFPage_GenerateContent(page);
    FPDF_ClosePage(page);
  }
  Writer w;
  w.version = 1;
  w.WriteBlock = [](FPDF_FILEWRITE* self, const void* data, unsigned long size) -> int {
    static_cast<Writer*>(self)->data.append(static_cast<const char*>(data), size);
    return 1;
  };
  FPDF_SaveAsCopy(doc, &w, 0);
  FPDF_CloseDocument(doc);
  fs::path p = fs::temp_directory_path() / "mcc_test_sheet.pdf";
  std::ofstream(p, std::ios::binary) << w.data;
  return p;
}

const drawing::TextSpan* span(const drawing::Sheet& s, const std::string& text) {
  for (const auto& sp : s.spans)
    if (sp.text == text) return &sp;
  return nullptr;
}

fs::path source_dir() { return core::from_utf8(MCC_SOURCE_DIR); }

}  // namespace

TEST(DrawingSet, SheetsSpansAndRotation) {
  drawing::DrawingSet ds;
  auto ids = ds.add_file(make_test_pdf());
  ASSERT_EQ(ids.size(), 2u);
  EXPECT_EQ(ids[0], "mcc_test_sheet#p1");
  EXPECT_EQ(ds.add_file(fs::temp_directory_path() / "mcc_test_sheet.pdf").size(), 2u);  // re-add is a no-op
  EXPECT_EQ(ds.sheets().size(), 2u);

  const auto& up = ds.at(ids[0]);
  EXPECT_DOUBLE_EQ(up.width_pt, 400);
  EXPECT_DOUBLE_EQ(up.height_pt, 300);
  EXPECT_FALSE(up.raster);
  const auto* c1 = span(up, "C1 800x800");
  ASSERT_NE(c1, nullptr);
  // baseline at PDF y=250 (y up) -> display y = 50 (y down); text sits just above it
  EXPECT_NEAR(c1->bbox[0], 50, 2);
  EXPECT_NEAR(c1->bbox[3], 50, 3);
  EXPECT_LT(c1->bbox[1], c1->bbox[3]);

  const auto& rot = ds.at(ids[1]);
  EXPECT_EQ(rot.rotation, 90);
  EXPECT_DOUBLE_EQ(rot.width_pt, 300);  // display orientation
  EXPECT_DOUBLE_EQ(rot.height_pt, 400);
  const auto* r1 = span(rot, "C1 800x800");
  ASSERT_NE(r1, nullptr);
  // rotated 90 deg clockwise: upright display point (x, y) maps to (300 - y, x); the text's
  // baseline (upright y = 50) becomes the left edge x = 250, and its start (x = 50) the top y = 50
  EXPECT_NEAR(r1->bbox[0], 250, 3);
  EXPECT_NEAR(r1->bbox[1], 50, 3);
}

TEST(DrawingSet, SearchAndCrop) {
  drawing::DrawingSet ds;
  auto ids = ds.add_file(make_test_pdf());
  EXPECT_EQ(ds.search("c1 800", false, false).size(), 2u);
  EXPECT_EQ(ds.search("c1 800", false, true).size(), 0u);
  EXPECT_EQ(ds.search(R"(^\d{4}$)", true, true, ids[0]).size(), 1u);
  EXPECT_THROW(ds.search("(", true, true), std::runtime_error);

  auto r = ds.render(ids[0], 144, drawing::Rect{40, 30, 140, 80});
  EXPECT_EQ(r.image.width, 200);
  EXPECT_EQ(r.image.height, 100);
  EXPECT_DOUBLE_EQ(r.px_per_pt, 2.0);
  int dark = 0;
  for (std::size_t i = 0; i < r.image.rgba.size(); i += 4) dark += r.image.rgba[i] < 128;
  EXPECT_GT(dark, 50);  // the "C1 800x800" text is inside this crop
  EXPECT_THROW(ds.render(ids[0], 72, drawing::Rect{500, 500, 600, 600}), std::runtime_error);
  // pixel cap lowers the resolution instead of failing
  auto big = ds.render(ids[0], 600, std::nullopt, 100'000);
  EXPECT_LE(big.image.width * big.image.height, 101'000);
}

TEST(GridConvert, FiguredAndEstimatedBays) {
  // 3 V lines, 2 H lines on a 1000x500 px image of a 480x240 pt sheet (2.0833 px/pt)
  json out = {{"ok", true},
              {"result",
               {{"v_lines", {100, 400, 700}},
                {"h_lines", {100, 300}},
                {"v_labels", {"1", "2", "3"}},
                {"h_labels", {"B", "A"}},
                {"v_extents", {{50, 350}, {50, 350}, {50, 350}}},
                {"h_extents", {{60, 740}, {60, 740}}},
                {"v_twins", {nullptr, nullptr, nullptr}},
                {"h_twins", {nullptr, nullptr}},
                {"v_bays", {{{"pixel", 300}, {"mm", 6000}, {"estimated", false}}, {{"pixel", 300}, {"mm", 6100}, {"estimated", true}}}},
                {"h_bays", {{{"pixel", 200}, {"mm", 4000}, {"estimated", false}}}},
                {"px_per_mm", 0.05},
                {"scale_ratio", nullptr},
                {"image_size", {1000, 500}}}}};
  auto r = drawing::convert_grid_result(out, 480, 240);
  ASSERT_EQ(r.lines.size(), 5u);
  EXPECT_NEAR(r.lines[0].pos_pt, 48, 1e-9);
  ASSERT_EQ(r.model.size(), 5u);
  EXPECT_DOUBLE_EQ(r.model[0].start[0], 0);
  EXPECT_DOUBLE_EQ(r.model[1].start[0], 6000);
  EXPECT_DOUBLE_EQ(r.model[2].start[0], 12100);
  EXPECT_FALSE(r.model[1].position_estimated);
  EXPECT_TRUE(r.model[2].position_estimated);
  // H: 'B' is the top row (image y=100) -> model y = 4000; 'A' bottom -> 0
  EXPECT_EQ(r.model[3].label, "B");
  EXPECT_DOUBLE_EQ(r.model[3].start[1], 4000);
  EXPECT_DOUBLE_EQ(r.model[4].start[1], 0);
  // V extents 50..350 px span image y; y=300 is model 0, y=100 is 4000 -> y=350 is -1000, y=50 is 5000
  EXPECT_DOUBLE_EQ(r.model[0].start[1], -1000);
  EXPECT_DOUBLE_EQ(r.model[0].end[1], 5000);
}

TEST(GridConvert, UnfiguredBayWithoutScaleStopsModel) {
  json out = {{"ok", true},
              {"result",
               {{"v_lines", {100, 400}}, {"h_lines", {100, 300}}, {"v_labels", {"1", "2"}}, {"h_labels", {"B", "A"}},
                {"v_extents", {{50, 350}, {50, 350}}}, {"h_extents", {{60, 440}, {60, 440}}},
                {"v_bays", {{{"pixel", 300}, {"mm", nullptr}, {"estimated", false}}}},
                {"h_bays", {{{"pixel", 200}, {"mm", 4000}, {"estimated", false}}}},
                {"px_per_mm", nullptr}, {"image_size", {1000, 500}}}}};
  auto r = drawing::convert_grid_result(out, 480, 240);
  EXPECT_EQ(r.lines.size(), 4u);
  EXPECT_TRUE(r.model.empty());
  EXPECT_FALSE(r.notes.empty());
}

TEST(GridConvert, RefusalIsAnAnswer) {
  auto r = drawing::convert_grid_result({{"ok", false}, {"refused", true}, {"reason", "no axis qualified"}}, 100, 100);
  EXPECT_TRUE(r.refused);
  EXPECT_EQ(r.reason, "no axis qualified");
  EXPECT_TRUE(r.lines.empty());
}

TEST(GridDetect, MissingPythonIsNamed) {
  drawing::GridDetectorConfig cfg{source_dir() / "vendor" / "no-such-venv" / "python.exe", source_dir() / "scripts" / "grid_detect_json.py"};
  try {
    drawing::detect_grids(cfg, "x.pdf", 1, 1);
    FAIL() << "expected an error";
  } catch (const std::runtime_error& ex) {
    EXPECT_NE(std::string(ex.what()).find("setup-grid-venv.ps1"), std::string::npos) << ex.what();
  }
}

TEST(GridDetect, MrsReferenceSheet) {
  const fs::path pdf = source_dir() / "data" / "test-plan" / "MRS-326-CJY-CS-RRC6-SHD-2003 - RRC6-00.pdf";
  const auto cfg_file = core::load_config(source_dir());
  drawing::GridDetectorConfig cfg{cfg_file.path("/grid_detector/python"_json_pointer, "vendor/.venv-grid/Scripts/python.exe"),
                                  cfg_file.path("/grid_detector/script"_json_pointer, "scripts/grid_detect_json.py")};
  if (!fs::exists(pdf) || !fs::exists(cfg.python)) GTEST_SKIP() << "run scripts/setup-grid-venv.ps1 and scripts/fetch-test-sheets.ps1";

  drawing::DrawingSet ds;
  auto id = ds.add_file(pdf).at(0);
  const auto& s = ds.at(id);
  auto r = drawing::detect_grids(cfg, s.file, s.width_pt, s.height_pt);
  ASSERT_FALSE(r.refused) << r.reason;
  int v = 0, h = 0;
  for (const auto& l : r.lines) (l.axis == 'V' ? v : h)++;
  EXPECT_EQ(v, 7);
  EXPECT_EQ(h, 4);
  ASSERT_EQ(r.model.size(), 11u);
  // figured V bays 5700 x5 + 6000 -> last V line at 34500 mm; H bays 6525/2125/2800 -> top row at 11450 mm
  double max_x = 0, max_y = 0;
  for (const auto& m : r.model) {
    EXPECT_FALSE(m.position_estimated) << m.label;
    if (m.axis == 'V') max_x = std::max(max_x, m.start[0]);
    else max_y = std::max(max_y, m.start[1]);
  }
  EXPECT_DOUBLE_EQ(max_x, 34500);
  EXPECT_DOUBLE_EQ(max_y, 11450);
  // the grid labels exist in the PDF text layer where the detector put them
  EXPECT_FALSE(ds.search("RRC6", false, true, id).empty());

  // the detector's own bay table (per station, top to bottom for H): 5700 x5 + 6000, 6525 / 2125 / 2800
  json t = drawing::to_json(r);
  const json& dv = t["detector_bays"]["v"];
  const json& dh = t["detector_bays"]["h"];
  ASSERT_EQ(dv.size(), 6u);
  EXPECT_EQ(dv[0]["from"], "RRC6 1");
  EXPECT_EQ(dv[0]["mm"], 5700);
  EXPECT_EQ(dv[5]["mm"], 6000);
  EXPECT_TRUE(dv[5]["figured"]);
  ASSERT_EQ(dh.size(), 3u);
  EXPECT_EQ(dh[0]["mm"], 6525);
  EXPECT_FALSE(t.contains("px_per_mm"));

  // the bays the agent reads: in the same order as the lines (left to right, bottom to top)
  const json& vb = t["v_axis"]["bays"];
  const json& hb = t["h_axis"]["bays"];
  ASSERT_EQ(vb.size(), 6u);
  EXPECT_EQ(vb[0]["from"], "RRC6 1");
  EXPECT_EQ(vb[0]["mm"], 5700);
  EXPECT_EQ(vb[5]["to"], "RRC6 7");
  EXPECT_EQ(vb[5]["mm"], 6000);
  ASSERT_EQ(hb.size(), 3u);
  EXPECT_EQ(hb[0]["from"], "RRC6 A");
  EXPECT_EQ(hb[0]["to"], "RRC6 B");
  EXPECT_EQ(hb[0]["mm"], 2800);
  EXPECT_EQ(hb[1]["mm"], 2125);
  EXPECT_EQ(hb[2]["to"], "RRC6 D");
  EXPECT_EQ(hb[2]["mm"], 6525);

  // span between the outermost grid lines, stated outright (not the drawn line ends)
  EXPECT_DOUBLE_EQ(t["v_axis"]["span_mm"].get<double>(), 34500);
  EXPECT_DOUBLE_EQ(t["h_axis"]["span_mm"].get<double>(), 11450);
  EXPECT_TRUE(t["v_axis"]["span_figured"]);
  EXPECT_EQ(t["v_axis"]["lines"][0]["label"], "RRC6 1");
  EXPECT_DOUBLE_EQ(t["v_axis"]["lines"][6]["position_mm"].get<double>(), 34500);
  EXPECT_EQ(t["h_axis"]["lines"][0]["label"], "RRC6 A");  // bottom row at y = 0
  const std::string summary = t["summary"];
  EXPECT_NE(summary.find("span 34500 mm"), std::string::npos) << summary;
  EXPECT_NE(summary.find("span 11450 mm"), std::string::npos) << summary;
  EXPECT_NE(summary.find("not the grid span"), std::string::npos) << summary;
  EXPECT_NE(summary.find("RRC6 A-RRC6 B 2800, RRC6 B-RRC6 C 2125, RRC6 C-RRC6 D 6525"), std::string::npos) << summary;
  EXPECT_NE(summary.find("RRC6 6-RRC6 7 6000"), std::string::npos) << summary;
  // the drawn ends really do run past the outer lines (that is what misled the model)
  double max_end = 0;
  for (const auto& m : r.model) max_end = std::max({max_end, m.start[0], m.end[0]});
  EXPECT_GT(max_end, 34500 + 1000);
}

TEST(DrawingTools, McpRoundTrip) {
  mcp::McpServer server("t", "1");
  mcp::DrawingContext ctx;
  mcp::register_drawing_tools(server, ctx);
  auto call = [&](const std::string& tool, json args) {
    return *server.handle({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"}, {"params", {{"name", tool}, {"arguments", args}}}});
  };
  json add = call("add_drawings", {{"paths", {core::to_utf8(make_test_pdf()), "C:/no/such.pdf"}}});
  auto sc = add["result"]["structuredContent"];
  EXPECT_TRUE(sc["results"][0]["ok"]);
  EXPECT_FALSE(sc["results"][1]["ok"]);
  EXPECT_EQ(call("list_sheets", json::object())["result"]["structuredContent"]["count"], 2);
  json hits = call("search_text", {{"pattern", "5700"}})["result"]["structuredContent"];
  EXPECT_EQ(hits["count"], 2);
  json crop = call("crop_region", {{"sheet_id", "mcc_test_sheet#p1"}, {"bbox", {40, 30, 140, 80}}, {"dpi", 144}})["result"];
  EXPECT_FALSE(crop["isError"]);
  EXPECT_EQ(crop["content"][1]["type"], "image");
  EXPECT_EQ(crop["structuredContent"]["width_px"], 200);
  EXPECT_TRUE(call("crop_region", {{"sheet_id", "nope"}, {"bbox", {0, 0, 1, 1}}})["result"]["isError"]);
}
