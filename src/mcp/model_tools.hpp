#pragma once
// MCP tools that read and edit the live structural model.
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

#include "mcp/server.hpp"
#include "model/document.hpp"

namespace mcc::mcp {

struct SnapshotParams {
  std::string level;  // empty = all
  bool plan = false;
  int width = 1280, height = 800;
  std::string view;  // view cube name ("front", "top-front-left", "home"...); empty = default 3D / plan
};

struct ModelToolHooks {
  // Renders the model and returns PNG bytes (UI app only). Absent in headless use.
  std::function<std::optional<std::string>(const SnapshotParams&, std::string* error)> snapshot_png;
  // Called after any tool changed the document (e.g. to mark the project dirty).
  std::function<void()> on_change;
  // Default IFC output path and project name when export_ifc is called without them.
  std::function<std::filesystem::path()> default_ifc_path;
  std::function<std::string()> project_name;
  // Elements created or updated with a confidence below this are stored as Unverified.
  double confidence_threshold = 0.0;
  // When it returns a step id, set_properties / delete_elements may only touch elements of that step
  // (a build work item edits its own work, never someone else's). Empty = no restriction.
  std::function<std::string()> edit_scope;
};

// Registers: begin_step, commit_step, rollback_step, create_levels, create_grids, define_type,
// place_columns, create_beams, create_slabs, create_walls, set_properties, query_elements,
// delete_elements, snapshot_view, get_model_summary, export_ifc, extend_grids, delete_grids, and those of edit_tools.hpp.
void register_model_tools(McpServer& server, model::Document& doc, ModelToolHooks hooks = {});

}  // namespace mcc::mcp
