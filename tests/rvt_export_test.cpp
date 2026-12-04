// export_rvt: single-Revit guard, pipe client, category check, and the tool against a fake converter.
#include <gtest/gtest.h>

#include <windows.h>

#include <atomic>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>
#include <thread>

#include "export/ifc_export.hpp"
#include "export/rvt_client.hpp"
#include "mcp/rvt_tools.hpp"
#include "mcp/server.hpp"
#include "model/demo.hpp"

using namespace mcc;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

std::wstring unique_pipe() {
  static std::atomic<int> n{0};
  return std::format(L"\\\\.\\pipe\\mcc-rvt-test-{}-{}", GetCurrentProcessId(), ++n);
}

// Serves the converter protocol (one JSON line in, one out) like the Revit add-in, without Revit.
class FakeConverter {
 public:
  FakeConverter(std::wstring pipe, std::function<json(const json&)> handler) : pipe_(std::move(pipe)), handler_(std::move(handler)) {
    thread_ = std::thread([this] { loop(); });
    while (!listening_) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ~FakeConverter() {
    stop_ = true;
    while (!done_) {  // unblock ConnectNamedPipe (the next pipe instance may not exist yet)
      HANDLE h = CreateFileW(pipe_.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
      if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    thread_.join();
  }
  std::vector<json> requests;  // read after the client is done

 private:
  void loop() {
    struct Done { std::atomic<bool>& d; ~Done() { d = true; } } mark{done_};
    while (!stop_) {
      HANDLE h = CreateNamedPipeW(pipe_.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 65536, 65536, 0, nullptr);
      listening_ = true;
      if (h == INVALID_HANDLE_VALUE) return;
      BOOL ok = ConnectNamedPipe(h, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED;
      std::string buf;
      char chunk[4096];
      DWORD n = 0;
      while (ok && !stop_ && ReadFile(h, chunk, sizeof chunk, &n, nullptr) && n > 0) {
        buf.append(chunk, n);
        for (auto nl = buf.find('\n'); nl != std::string::npos; nl = buf.find('\n')) {
          json req = json::parse(buf.substr(0, nl));
          buf.erase(0, nl + 1);
          requests.push_back(req);
          std::string out = handler_(req).dump() + "\n";
          DWORD w = 0;
          WriteFile(h, out.data(), DWORD(out.size()), &w, nullptr);
        }
      }
      DisconnectNamedPipe(h);
      CloseHandle(h);
    }
  }
  std::wstring pipe_;
  std::function<json(const json&)> handler_;
  std::thread thread_;
  std::atomic<bool> stop_{false}, listening_{false}, done_{false};
};

// Counts IFC entity instances the way Revit's category report would see them; `generic` classes are
// reported as Generic Models instead (simulating a bad import mapping).
json fake_revit(const json& req, const std::set<std::string>& generic = {}, const std::string& version = "2023") {
  if (req["op"] == "health") return {{"ok", true}, {"revit_version", version}, {"addin_version", "test"}};
  std::ifstream in(fs::path(req["ifc"].get<std::string>()), std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  const std::string text = ss.str();
  std::ofstream(fs::path(req["rvt"].get<std::string>()), std::ios::binary) << "fake rvt";
  json counts = {{"Generic Models", 0}};
  json listed = json::array();
  for (const auto& [cls, category] : exporter::expected_categories()) {
    std::string upper = cls;
    for (auto& c : upper) c = char(toupper(c));
    int n = 0;
    for (auto p = text.find("=" + upper + "('"); p != std::string::npos; p = text.find("=" + upper + "('", p + 1)) ++n;
    if (generic.contains(cls)) {
      counts[category] = 0;
      counts["Generic Models"] = counts["Generic Models"].get<int>() + n;
      for (int i = 0; i < n; ++i) listed.push_back({{"revit_id", 100 + i}, {"ifc_class", cls}, {"element_key", ""}, {"step_id", ""}});
    } else {
      counts[category] = n;
    }
  }
  return {{"ok", true}, {"rvt", req["rvt"]}, {"revit_version", "2023"}, {"template", "test template"},
          {"counts", counts}, {"generic_models", listed}, {"seconds", 1.5}};
}

exporter::RevitProcess revit(unsigned pid, std::string year) { return {pid, "C:\\Program Files\\Autodesk\\Revit " + year + "\\Revit.exe", year}; }

struct ToolFixture : ::testing::Test {
  void SetUp() override {
    model::build_demo_storey(doc);
    dir = fs::temp_directory_path() / std::format("mcc-rvt-test-{}", GetCurrentProcessId());
    fs::create_directories(dir);
    ctx.doc = &doc;
    ctx.pipe = unique_pipe();
    ctx.timeout_s = 20;
    ctx.list_revit = [this] { return running; };
    ctx.on_mismatch = [this](const std::vector<std::string>& f, const json&) { mismatches.push_back(f); };
    mcp::register_rvt_tools(server, ctx);
  }
  void TearDown() override { fs::remove_all(dir); }
  json call(const json& args) { return server.call_tool("export_rvt", args); }
  json paths() { return {{"ifc_path", (dir / "m.ifc").string()}, {"rvt_path", (dir / "m.rvt").string()}}; }
  static std::string text(const json& r) { return r["content"][0].value("text", std::string{}); }

  model::Document doc;
  mcp::McpServer server{"test", "0"};
  mcp::RvtToolContext ctx;
  std::vector<exporter::RevitProcess> running = {revit(4242, "2023")};
  std::vector<std::vector<std::string>> mismatches;
  fs::path dir;
};

}  // namespace

TEST(RvtGuard, RequiresExactlyOneRevit2023) {
  EXPECT_NE(exporter::revit_guard_error({})->find("not running"), std::string::npos);
  auto two = exporter::revit_guard_error({revit(1, "2023"), revit(2, "2024")});
  ASSERT_TRUE(two);
  EXPECT_NE(two->find("2 Revit instances"), std::string::npos);
  EXPECT_NE(two->find("only one Revit 2023"), std::string::npos);
  auto other = exporter::revit_guard_error({revit(7, "2024")});
  ASSERT_TRUE(other);
  EXPECT_NE(other->find("Revit 2024, not Revit 2023"), std::string::npos);
  EXPECT_FALSE(exporter::revit_guard_error({revit(9, "2023")}));
}

TEST(RvtGuard, YearFromFileVersionOrFolder) {
  EXPECT_EQ(exporter::revit_year("D:\\Apps\\Revit.exe", 23), "2023");
  EXPECT_EQ(exporter::revit_year("C:\\Program Files\\Autodesk\\Revit 2024\\Revit.exe", 0), "2024");
  EXPECT_EQ(exporter::revit_year("D:\\Apps\\Revit.exe", 0), "");
  // Whatever is running on this PC, every entry has a pid (smoke test of the process scan).
  for (const auto& p : exporter::list_revit_processes()) EXPECT_GT(p.pid, 0u);
}

TEST(RvtMapping, FlagsElementsThatBecameGenericModels) {
  std::map<std::string, int> exported = {{"IfcColumn", 6}, {"IfcBeam", 4}, {"IfcGridAxis", 8}};
  json report = {{"counts", {{"Structural Columns", 6}, {"Structural Framing", 0}, {"Grids", 8}, {"Generic Models", 4}}},
                 {"generic_models", json::array({{{"ifc_class", "IfcBeam"}}, {{"ifc_class", "IfcBeam"}}, {{"ifc_class", "IFCBEAM"}}, {{"ifc_class", "IfcBeam"}}})}};
  auto flags = exporter::check_category_mapping(exported, report);
  ASSERT_EQ(flags.size(), 2u);
  EXPECT_NE(flags[0].find("4 of 4 IfcBeam did not land in Structural Framing"), std::string::npos) << flags[0];
  EXPECT_NE(flags[0].find("became Generic Models"), std::string::npos) << flags[0];
  EXPECT_NE(flags[1].find("4 elements imported as Generic Models"), std::string::npos) << flags[1];

  json clean = {{"counts", {{"Structural Columns", 6}, {"Structural Framing", 4}, {"Grids", 8}, {"Generic Models", 0}}}};
  EXPECT_TRUE(exporter::check_category_mapping(exported, clean).empty());
}

TEST(RvtClient, MissingPipeIsConverterUnavailable) {
  EXPECT_THROW(exporter::converter_request(unique_pipe(), {{"op", "health"}}, 2000), exporter::ConverterUnavailable);
}

TEST_F(ToolFixture, NoConverterKeepsTheIfcAndSaysWhatIsNeeded) {
  json r = call(paths());
  ASSERT_TRUE(r.value("isError", false));
  EXPECT_NE(text(r).find("MccRvtConverter"), std::string::npos) << text(r);
  EXPECT_NE(text(r).find("Revit 2023"), std::string::npos) << text(r);
  EXPECT_TRUE(fs::exists(dir / "m.ifc"));
  EXPECT_FALSE(fs::exists(dir / "m.rvt"));
}

TEST_F(ToolFixture, TwoRevitsAreRefusedBeforeAnythingIsWritten) {
  running = {revit(1, "2023"), revit(2, "2023")};
  FakeConverter fake(ctx.pipe, [](const json& q) { return fake_revit(q); });
  json r = call(paths());
  ASSERT_TRUE(r.value("isError", false));
  EXPECT_NE(text(r).find("Keep only one Revit 2023 open"), std::string::npos) << text(r);
  EXPECT_FALSE(fs::exists(dir / "m.ifc"));
  EXPECT_TRUE(fake.requests.empty());
}

TEST_F(ToolFixture, ConvertsAndReportsCategories) {
  FakeConverter fake(ctx.pipe, [](const json& q) { return fake_revit(q); });
  json r = call(paths());
  ASSERT_FALSE(r.value("isError", false)) << text(r);
  const json& sc = r["structuredContent"];
  EXPECT_TRUE(sc["mapping_ok"].get<bool>()) << sc.dump();
  EXPECT_TRUE(fs::exists(dir / "m.rvt"));
  EXPECT_GT(sc["counts"]["Structural Columns"].get<int>(), 0);
  EXPECT_EQ(sc["counts"]["Structural Columns"], sc["expected"]["Structural Columns"]);
  EXPECT_TRUE(mismatches.empty());
  ASSERT_EQ(fake.requests.size(), 2u);
  EXPECT_EQ(fake.requests[0]["op"], "health");
  EXPECT_EQ(fake.requests[1]["op"], "convert");
  EXPECT_EQ(fs::path(fake.requests[1]["rvt"].get<std::string>()), fs::absolute(dir / "m.rvt"));
}

TEST_F(ToolFixture, BeamsAsGenericModelsAreFlaggedAndReported) {
  ASSERT_FALSE(doc.elements(model::Category::Beam).empty()) << "the demo storey needs beams for this test";
  FakeConverter fake(ctx.pipe, [](const json& q) { return fake_revit(q, {"IfcBeam"}); });
  json r = call(paths());
  ASSERT_FALSE(r.value("isError", false)) << text(r);
  const json& sc = r["structuredContent"];
  EXPECT_FALSE(sc["mapping_ok"].get<bool>());
  ASSERT_EQ(mismatches.size(), 1u);
  EXPECT_NE(mismatches[0][0].find("IfcBeam did not land in Structural Framing"), std::string::npos) << mismatches[0][0];
  EXPECT_NE(sc["summary"].get<std::string>().find("Mismatch"), std::string::npos);
}

TEST_F(ToolFixture, ConverterInsideAnotherRevitVersionIsRefused) {
  FakeConverter fake(ctx.pipe, [](const json& q) { return fake_revit(q, {}, "2024"); });
  json r = call(paths());
  ASSERT_TRUE(r.value("isError", false));
  EXPECT_NE(text(r).find("not Revit 2023"), std::string::npos) << text(r);
  EXPECT_EQ(fake.requests.size(), 1u);  // health only, no convert
}

TEST_F(ToolFixture, ConversionErrorIsReported) {
  FakeConverter fake(ctx.pipe, [](const json& q) -> json {
    if (q["op"] == "health") return {{"ok", true}, {"revit_version", "2023"}};
    return {{"ok", false}, {"error", "conversion failed: the file is read-only"}};
  });
  json r = call(paths());
  ASSERT_TRUE(r.value("isError", false));
  EXPECT_NE(text(r).find("read-only"), std::string::npos) << text(r);
}

// Cross-language check: the C++ client against the add-in's own C# PipeServer (hosted by FakeRevitHost,
// built with `dotnet build -c Release addin/FakeRevitHost`). Skipped when the host is not built.
TEST(RvtClient, TalksToTheAddinPipeServer) {
  const fs::path exe = fs::path(MCC_SOURCE_DIR) / "addin" / "FakeRevitHost" / "bin" / "Release" / "FakeRevitHost.exe";
  if (!fs::exists(exe)) GTEST_SKIP() << "FakeRevitHost not built: " << exe.string();
  const std::wstring name = std::format(L"mcc-rvt-xtest-{}", GetCurrentProcessId());
  const std::wstring pipe = L"\\\\.\\pipe\\" + name;
  std::wstring cmd = L"\"" + exe.wstring() + L"\" --pipe " + name + L" --generic IfcBeam";
  STARTUPINFOW si{sizeof si};
  PROCESS_INFORMATION pi{};
  ASSERT_TRUE(CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi));
  struct Kill { PROCESS_INFORMATION& p; ~Kill() { TerminateProcess(p.hProcess, 0); WaitForSingleObject(p.hProcess, 5000); CloseHandle(p.hProcess); CloseHandle(p.hThread); } } kill{pi};

  json health;
  for (int i = 0; i < 100 && health.is_null(); ++i) {
    try {
      health = exporter::converter_request(pipe, {{"op", "health"}}, 5000);
    } catch (const exporter::ConverterUnavailable&) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }
  ASSERT_TRUE(health.value("ok", false)) << health.dump();
  EXPECT_EQ(health["revit_version"], "2023");

  model::Document doc;
  model::build_demo_storey(doc);
  const fs::path dir = fs::temp_directory_path() / std::format("mcc-rvt-xtest-{}", GetCurrentProcessId());
  fs::create_directories(dir);
  auto exported = exporter::export_ifc_file(doc, dir / "x.ifc");
  json report = exporter::converter_request(pipe, {{"op", "convert"}, {"ifc", (dir / "x.ifc").string()}, {"rvt", (dir / "x.rvt").string()}}, 20000);
  ASSERT_TRUE(report.value("ok", false)) << report.dump();
  EXPECT_TRUE(fs::exists(dir / "x.rvt"));
  EXPECT_EQ(report["counts"]["Structural Columns"].get<int>(), exported.counts["IfcColumn"]);
  auto flags = exporter::check_category_mapping(exported.counts, report);
  ASSERT_FALSE(flags.empty());
  EXPECT_NE(flags[0].find("IfcBeam did not land in Structural Framing"), std::string::npos) << flags[0];

  json bad = exporter::converter_request(pipe, {{"op", "nope"}}, 5000);  // errors come back as replies
  EXPECT_FALSE(bad.value("ok", true));
  fs::remove_all(dir);
}
