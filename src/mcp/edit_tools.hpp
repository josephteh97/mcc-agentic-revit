#pragma once
#include <memory>

#include "mcp/model_tools.hpp"

namespace mcc::mcp {

// Registers: list_grids, check_model (read only); move_grids, rename_grid, move_elements, copy_to_levels, snap_to_grid,
// rename_level, undo, redo (refused while a build runs). Called by register_model_tools.
void register_edit_tools(McpServer& server, model::Document& doc, std::shared_ptr<ModelToolHooks> hooks);

}  // namespace mcc::mcp
