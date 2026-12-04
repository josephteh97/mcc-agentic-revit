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
  std::function<void()> on_change;                    // drawings added / grids detected
  Dispatcher* dispatcher = nullptr;                   // for tools that work off the model thread

  template <class F>
  auto on_model(F&& f) -> decltype(f()) {
    return dispatcher ? dispatcher->call_sync(std::forward<F>(f)) : f();
  }
};

// Registers: add_drawings, list_sheets, render_sheet, crop_region, search_text, detect_grids.
void register_drawing_tools(McpServer& server, DrawingContext& ctx);

}  // namespace mcc::mcp
