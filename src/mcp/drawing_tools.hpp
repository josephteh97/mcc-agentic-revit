#pragma once
#include <functional>
#include <map>
#include <string>

#include "drawing/drawing_set.hpp"
#include "drawing/grid_detect.hpp"
#include "mcp/dispatcher.hpp"
#include "mcp/server.hpp"

namespace mcc::mcp {

// Drawings attached to the open project plus derived results the UI overlays.
struct DrawingContext {
  drawing::DrawingSet sheets;
  drawing::GridDetectorConfig grid_cfg;
  std::map<std::string, drawing::GridResult> grids;  // by sheet id
  // Sheet classification: {kind, storey, drawing_number, title, source} by sheet id.
  std::map<std::string, nlohmann::json> sheet_info;
  std::function<void()> on_change;                    // drawings added / grids detected / info set
  Dispatcher* dispatcher = nullptr;                   // for tools that work off the model thread

  template <class F>
  auto on_model(F&& f) -> decltype(f()) {
    return dispatcher ? dispatcher->call_sync(std::forward<F>(f)) : f();
  }
};

// Registers: add_drawings, list_sheets, render_sheet, crop_region, search_text, read_text,
// set_sheet_info, detect_grids, locate_elements, measure_drawing.
void register_drawing_tools(McpServer& server, DrawingContext& ctx);

}  // namespace mcc::mcp
