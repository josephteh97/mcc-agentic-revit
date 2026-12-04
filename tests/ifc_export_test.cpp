#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>

#include "core/config.hpp"
#include "core/process.hpp"
#include "core/utf8.hpp"
#include "export/ifc_export.hpp"
#include "export/step_writer.hpp"
#include "model/demo.hpp"

using namespace mcc;
using namespace mcc::model;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

fs::path source_dir() { return core::from_utf8(MCC_SOURCE_DIR); }

// Small, readable model used for the golden file and the IfcOpenShell checks.
Document small_model() {
  Document d;
  d.begin_step("setup");
  d.upsert("L1", Level{"L1", 0});
  d.upsert("L2", Level{"L2", 4000});
  d.upsert("gA", Grid{"A", {0, -1000}, {0, 9400}});
  d.upsert("gB", Grid{"B", {8400, -1000}, {8400, 9400}});
  d.upsert("g1", Grid{"1", {-1000, 0}, {9400, 0}});
  d.upsert("g2", Grid{"2", {-1000, 8400}, {9400, 8400}});
  d.define_type({"C1 800x600", Category::Column, {ProfileKind::Rectangle, 800, 600}});
  d.define_type({"C2 D900", Category::Column, {ProfileKind::Circle, 0, 0, 900}});
  d.define_type({"B1 400x700", Category::Beam, {ProfileKind::Rectangle, 400, 700}});
  d.define_type({"S1 250", Category::Slab, {ProfileKind::Thickness, 0, 0, 0, 250}});
  d.define_type({"W1 300", Category::Wall, {ProfileKind::Thickness, 0, 0, 0, 300}, "Concrete C40"});
  d.commit_step();
  d.begin_step("L1-frame");
  Provenance p;
  p.confidence = 0.55;
  p.status = Status::Unverified;
  p.evidence.push_back({"S-200", std::array<double, 4>{10, 20, 30, 40}, "C1 800x600 'typ.'", {"mem-7"}});
  d.upsert("col-A1", Column{"C1 800x600", "L1", "L2", {0, 0}}, p);
  d.upsert("col-B2", Column{"C2 D900", "L1", "L2", {8400, 8400}});
  d.upsert("col-B1", Column{"C1 800x600", "L1", "L2", {8400, 0}, 90});
  d.upsert("beam-A1-B1", Beam{"B1 400x700", "L2", {0, 0}, {8400, 0}});
  d.upsert("beam-B1-B2", Beam{"B1 400x700", "L2", {8400, 0}, {8400, 8400}, -50});
  d.upsert("slab-L2", Slab{"S1 250", "L2", {{0, 0}, {8400, 0}, {8400, 8400}, {0, 8400}}});
  d.upsert("wall-1", Wall{"W1 300", "L1", "L2", {2000, 2000}, {6000, 2000}});
  d.commit_step();
  return d;
}

exporter::IfcExportOptions fixed_opts() {
  exporter::IfcExportOptions o;
  o.project_name = "Golden";
  o.file_name = "small_model.ifc";
  o.timestamp = "2026-12-04T00:00:00";
  return o;
}

}  // namespace

TEST(StepWriter, Escaping) {
  using S = exporter::StepWriter;
  EXPECT_EQ(S::str("C1 'typ.'"), "'C1 ''typ.'''");
  EXPECT_EQ(S::str("a\\b"), "'a\\\\b'");
  EXPECT_EQ(S::str("\xC3\xA9t\xC3\xA9"), "'\\X2\\00E9\\X0\\t\\X2\\00E9\\X0\\'");  // "été"
  EXPECT_EQ(S::str("\xE6\x9F\xB1"), "'\\X2\\67F1\\X0\\'");                       // "柱"
}

TEST(StepWriter, Reals) {
  using S = exporter::StepWriter;
  EXPECT_EQ(S::real(0), "0.");
  EXPECT_EQ(S::real(-0.0), "0.");
  EXPECT_EQ(S::real(4500), "4500.");
  EXPECT_EQ(S::real(-12.25), "-12.25");
  EXPECT_EQ(S::real(0.55), "0.55");
  EXPECT_NE(S::real(1e-7).find('E'), std::string::npos);
}

TEST(StepWriter, GuidsAreValidAndDeterministic) {
  const std::string alphabet = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_$";
  std::set<std::string> seen;
  for (int i = 0; i < 2000; ++i) {
    std::string g = exporter::ifc_guid("seed-" + std::to_string(i));
    ASSERT_EQ(g.size(), 22u);
    EXPECT_LT(alphabet.find(g[0]), 4u);
    for (char ch : g) EXPECT_NE(alphabet.find(ch), std::string::npos);
    seen.insert(g);
  }
  EXPECT_EQ(seen.size(), 2000u);
  EXPECT_EQ(exporter::ifc_guid("x"), exporter::ifc_guid("x"));
}

TEST(IfcExport, DemoCounts) {
  Document d;
  build_demo_storey(d);
  auto r = exporter::export_ifc(d, fixed_opts());
  EXPECT_TRUE(r.warnings.empty());
  EXPECT_EQ(r.counts["IfcBuildingStorey"], 3);
  EXPECT_EQ(r.counts["IfcColumn"], 32);
  EXPECT_EQ(r.counts["IfcBeam"], 48);
  EXPECT_EQ(r.counts["IfcSlab"], 2);
  EXPECT_EQ(r.counts["IfcWall"], 2);
  EXPECT_EQ(r.counts["IfcGridAxis"], 8);
  EXPECT_EQ(r.text.rfind("ISO-10303-21;", 0), 0u);
  EXPECT_NE(r.text.find("FILE_SCHEMA(('IFC4'));"), std::string::npos);
  EXPECT_NE(r.text.find("IFCSIUNIT(*,.LENGTHUNIT.,.MILLI.,.METRE.)"), std::string::npos);
}

TEST(IfcExport, StableAcrossRuns) {
  auto a = exporter::export_ifc(small_model(), fixed_opts());
  auto b = exporter::export_ifc(small_model(), fixed_opts());
  EXPECT_EQ(a.text, b.text);
}

TEST(IfcExport, GoldenFile) {
  const fs::path golden = source_dir() / "tests" / "golden" / "small_model.ifc";
  const std::string text = exporter::export_ifc(small_model(), fixed_opts()).text;
  if (!fs::exists(golden) || std::getenv("MCC_UPDATE_GOLDEN")) {
    std::ofstream(golden, std::ios::binary) << text;
    GTEST_SKIP() << "golden file written: " << golden.string() << " (review it, then commit)";
  }
  std::ifstream f(golden, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  EXPECT_EQ(ss.str(), text) << "IFC output changed; if intended, rerun with MCC_UPDATE_GOLDEN=1 and review the diff";
}

TEST(IfcExport, NoGridWithoutBothDirections) {
  Document d;
  d.begin_step("s");
  d.upsert("L1", Level{"L1", 0});
  d.upsert("g", Grid{"A", {0, 0}, {0, 1000}});
  d.commit_step();
  auto r = exporter::export_ifc(d, fixed_opts());
  EXPECT_EQ(r.counts["IfcGrid"], 0);
  ASSERT_EQ(r.warnings.size(), 1u);
}

// IfcOpenShell: schema validation, placements and geometry within 0.5 mm.
TEST(IfcExport, IfcOpenShellValidatesAndPlacementsHold) {
  const fs::path py = source_dir() / "vendor" / ".venv-tools" / "Scripts" / "python.exe";
  if (!fs::exists(py)) GTEST_SKIP() << "run scripts/setup-tools-venv.ps1";
  const fs::path out = fs::temp_directory_path() / "mcc_small_model.ifc";
  exporter::export_ifc_file(small_model(), out, fixed_opts());
  auto pr = core::run_process(py, {L"-I", (source_dir() / "scripts" / "ifc_check.py").wstring(), out.wstring()}, std::chrono::minutes(2));
  ASSERT_TRUE(pr.started) << pr.error;
  ASSERT_EQ(pr.exit_code, 0u) << pr.err;
  json r = json::parse(pr.out);
  EXPECT_EQ(r["schema"], "IFC4");
  EXPECT_TRUE(r["errors"].empty()) << r["errors"].dump(2);
  EXPECT_EQ(r["counts"]["IfcColumn"], 3);
  EXPECT_EQ(r["counts"]["IfcBeam"], 2);
  EXPECT_EQ(r["counts"]["IfcGridAxis"], 4);
  EXPECT_EQ(r["counts"]["IfcColumnType"], 2);

  auto near = [](const json& bbox, std::array<double, 6> want) {
    for (int i = 0; i < 6; ++i)
      if (std::abs(bbox[i].get<double>() - want[i]) > 0.5) return testing::AssertionFailure() << bbox.dump() << " i=" << i;
    return testing::AssertionSuccess();
  };
  const auto& el = r["elements"];
  // rectangular column 800 (x) by 600 (y) centred at the origin, L1 0 -> L2 4000
  EXPECT_TRUE(near(el["col-A1"]["bbox_mm"], {-400, -300, 0, 400, 300, 4000}));
  // rotated 90 degrees: 800 now runs along y
  EXPECT_TRUE(near(el["col-B1"]["bbox_mm"], {8400 - 300, -400, 0, 8400 + 300, 400, 4000}));
  // round column D900
  EXPECT_TRUE(near(el["col-B2"]["bbox_mm"], {8400 - 450, 8400 - 450, 0, 8400 + 450, 8400 + 450, 4000}));
  // beam 400 wide, 700 deep, top at L2 (4000)
  EXPECT_TRUE(near(el["beam-A1-B1"]["bbox_mm"], {0, -200, 3300, 8400, 200, 4000}));
  // beam with top_offset -50, running along y
  EXPECT_TRUE(near(el["beam-B1-B2"]["bbox_mm"], {8200, 0, 3250, 8600, 8400, 3950}));
  // slab 250 thick, top at L2
  EXPECT_TRUE(near(el["slab-L2"]["bbox_mm"], {0, 0, 3750, 8400, 8400, 4000}));
  // wall 300 thick from (2000,2000) to (6000,2000), L1 -> L2
  EXPECT_TRUE(near(el["wall-1"]["bbox_mm"], {2000, 1850, 0, 6000, 2150, 4000}));

  // provenance and classification
  const auto& c = el["col-A1"];
  EXPECT_EQ(c["storey"], "L1");
  EXPECT_EQ(c["type"], "C1 800x600");
  EXPECT_EQ(c["psets"]["Pset_MCC_Agent"]["Status"], "Unverified");
  EXPECT_NEAR(c["psets"]["Pset_MCC_Agent"]["Confidence"].get<double>(), 0.55, 1e-9);
  EXPECT_EQ(c["psets"]["Pset_MCC_Agent"]["StepId"], "L1-frame");
  EXPECT_NE(c["psets"]["Pset_MCC_Agent"]["Evidence"].get<std::string>().find("C1 800x600 'typ.'"), std::string::npos);
  EXPECT_EQ(c["psets"]["Pset_ColumnCommon"]["LoadBearing"], true);
  EXPECT_EQ(el["beam-A1-B1"]["storey"], "L2");
}
