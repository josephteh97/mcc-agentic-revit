#pragma once
// export_rvt: writes the IFC, then asks the MccRvtConverter add-in in Revit 2023 to save it as .rvt.
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "export/rvt_client.hpp"
#include "mcp/dispatcher.hpp"
#include "mcp/server.hpp"
#include "model/document.hpp"

namespace mcc::mcp {

struct RvtToolContext {
  model::Document* doc = nullptr;
  Dispatcher* dispatcher = nullptr;  // the model is read on its thread; the conversion waits off it
  std::wstring pipe = exporter::kConverterPipe;
  int timeout_s = 1800;
  const std::atomic<bool>* cancel = nullptr;  // set when the app closes: stop waiting for Revit
  std::function<std::vector<exporter::RevitProcess>()> list_revit = exporter::list_revit_processes;
  std::function<std::filesystem::path()> default_ifc_path;
  std::function<std::filesystem::path()> default_glb_path;  // glTF render fallback target (else derived from the IFC path)
  std::function<std::string()> project_name;
  // Called (on the calling thread) with the mismatch lines when elements landed in the wrong category,
  // so the app can record an uncertainty.
  std::function<void(const std::vector<std::string>& flags, const nlohmann::json& result)> on_mismatch;
};

// Runs the whole conversion (guard, IFC export, health check, convert, category check). Throws ToolError.
nlohmann::json export_rvt(RvtToolContext& ctx, const nlohmann::json& args);

void register_rvt_tools(McpServer& server, RvtToolContext& ctx);

}  // namespace mcc::mcp
