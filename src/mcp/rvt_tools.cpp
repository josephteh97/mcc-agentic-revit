#include "mcp/rvt_tools.hpp"

#include <format>

#include "core/utf8.hpp"
#include "export/ifc_export.hpp"

namespace mcc::mcp {

using nlohmann::json;
namespace fs = std::filesystem;

json export_rvt(RvtToolContext& ctx, const json& args) {
  if (auto why = exporter::revit_guard_error(ctx.list_revit())) throw ToolError(*why);

  fs::path ifc;
  if (args.contains("ifc_path")) ifc = core::from_utf8(args["ifc_path"].get<std::string>());
  else if (ctx.default_ifc_path) ifc = ctx.default_ifc_path();
  else throw ToolError("give ifc_path for the intermediate IFC file");
  ifc = fs::absolute(ifc);
  fs::path rvt = args.contains("rvt_path") ? fs::absolute(core::from_utf8(args["rvt_path"].get<std::string>()))
                                           : fs::path(ifc).replace_extension(".rvt");
  if (rvt.extension() != ".rvt" && rvt.extension() != ".RVT") throw ToolError("rvt_path must end in .rvt");

  // 1. IFC from the live model, read on the model thread.
  auto write_ifc = [&] {
    if (ctx.doc->in_step()) throw ToolError("commit or roll back the open step before exporting");
    exporter::IfcExportOptions o;
    o.project_name = args.value("project_name", ctx.project_name ? ctx.project_name() : o.project_name);
    fs::create_directories(ifc.parent_path());
    return exporter::export_ifc_file(*ctx.doc, ifc, o);
  };
  exporter::IfcExportResult exported = ctx.dispatcher ? ctx.dispatcher->call_sync(write_ifc) : write_ifc();

  // 2. Is the add-in there, and inside Revit 2023?
  json health;
  try {
    health = exporter::converter_request(ctx.pipe, {{"op", "health"}}, 10000, ctx.cancel);
  } catch (const std::exception& ex) {
    throw ToolError(std::string(ex.what()) + std::format(" (IFC written to {})", core::to_utf8(ifc)));
  }
  if (!health.value("ok", false)) throw ToolError("RVT converter health check failed: " + health.value("error", std::string("no reason given")));
  const std::string version = health.value("revit_version", std::string{});
  if (!version.starts_with("2023"))
    throw ToolError(std::format("the RVT converter runs in Revit {}, not Revit 2023", version.empty() ? "(unknown)" : version));

  // 3. Convert. Revit may take minutes on a large model.
  json report;
  try {
    report = exporter::converter_request(
        ctx.pipe, {{"op", "convert"}, {"ifc", core::to_utf8(ifc)}, {"rvt", core::to_utf8(rvt)}, {"timeout_s", ctx.timeout_s}},
        (ctx.timeout_s + 30) * 1000, ctx.cancel);
  } catch (const std::exception& ex) {
    throw ToolError(std::string(ex.what()) + std::format(" (IFC written to {})", core::to_utf8(ifc)));
  }
  if (!report.value("ok", false))
    throw ToolError("Revit could not convert the IFC: " + report.value("error", std::string("no reason given")) +
                    std::format(" (IFC written to {})", core::to_utf8(ifc)));

  // 4. Category check.
  auto flags = exporter::check_category_mapping(exported.counts, report);
  json expected = json::object();
  for (const auto& [cls, category] : exporter::expected_categories()) {
    auto it = exported.counts.find(cls);
    if (it != exported.counts.end() && it->second > 0) expected[category] = it->second;
  }
  json result = {{"ifc", core::to_utf8(ifc)},
                 {"rvt", report.value("rvt", core::to_utf8(rvt))},
                 {"revit_version", report.value("revit_version", version)},
                 {"template", report.value("template", std::string{})},
                 {"counts", report.value("counts", json::object())},
                 {"expected", expected},
                 {"mapping_ok", flags.empty()},
                 {"flags", flags},
                 {"generic_models", report.value("generic_models", json::array())},
                 {"seconds", report.value("seconds", 0.0)}};
  std::string summary = std::format("Saved {}.", result["rvt"].get<std::string>());
  if (flags.empty()) summary += " Every column, beam, slab, wall and grid landed in its Revit category.";
  else for (const auto& f : flags) summary += " Mismatch: " + f + ".";
  result["summary"] = summary;
  if (!flags.empty() && ctx.on_mismatch) ctx.on_mismatch(flags, result);
  return result;
}

void register_rvt_tools(McpServer& server, RvtToolContext& ctx) {
  server.add_tool({"export_rvt",
                   "Export the model to IFC and convert it to a Revit .rvt file with the MccRvtConverter add-in "
                   "(needs exactly one Revit 2023 running). Reports element counts per Revit category and flags "
                   "elements that landed as Generic Models. Slow: Revit may take minutes.",
                   {{"type", "object"},
                    {"properties",
                     {{"ifc_path", {{"type", "string"}, {"minLength", 1}}},
                      {"rvt_path", {{"type", "string"}, {"minLength", 1}}},
                      {"project_name", {{"type", "string"}}}}},
                    {"additionalProperties", false}},
                   [&ctx](const json& a) { return ToolOutput{export_rvt(ctx, a)}; },
                   /*model_thread=*/false});
}

}  // namespace mcc::mcp
