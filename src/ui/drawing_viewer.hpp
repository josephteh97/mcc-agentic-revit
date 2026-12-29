#pragma once
// "Drawings" panel: sheet picker, pan/zoom view of a PDF sheet, grid overlays, text search and
// evidence highlights. Rendering goes through DrawingSet (PDFium); textures are cached per sheet.
#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "drawing/drawing_set.hpp"
#include "mcp/drawing_tools.hpp"

namespace mcc::ui {

class DrawingViewer {
 public:
  ~DrawingViewer();
  void release();  // frees GL textures; call with the GL context current

  // detect_grids(sheet_id) is provided by the app (it runs the MCP tool in the background).
  // on_region: Shift + drag selects a region of the sheet (e.g. a symbol to teach), reported in sheet points.
  void draw(const char* title, mcp::DrawingContext& ctx, const std::function<void(const std::string&)>& detect_grids,
            bool detecting, const std::function<void(const std::string&, const drawing::Rect&)>& on_region = {});

  // The view alone, for another window: pan, zoom, boxes on top.
  struct Overlay {
    drawing::Rect box{};
    unsigned colour = 0;  // ImU32
    std::string text;
    bool strong = false;
  };
  struct CanvasOptions {
    bool drag_selects = false;  // plain left drag draws a box; the right or middle button moves the sheet
    std::vector<Overlay> overlays;
  };
  void canvas(mcp::DrawingContext& ctx, const std::function<void(const std::string&, const drawing::Rect&)>& on_region, const CanvasOptions& options);
  void fit_sheet() { fit_pending_ = auto_fit_ = true; }
  void clear_highlight() {  // once it has been framed
    if (!frame_highlight_) highlight_.reset();
  }
  const drawing::Rect& visible() const { return visible_; }  // sheet points

  // Shows a sheet, optionally framing and highlighting a region (evidence).
  void show(const std::string& sheet_id, std::optional<drawing::Rect> highlight = std::nullopt);
  const std::string& current() const { return sheet_; }
  // The sheet and region (sheet points) shown when the user pressed "Capture view"; taken once.
  std::optional<std::pair<std::string, drawing::Rect>> take_capture() { return std::exchange(capture_, std::nullopt); }

 private:
  struct Tex {
    unsigned id = 0;
    std::string sheet;
    drawing::Rect region{};
    double px_per_pt = 0;
    void free();
  };
  void upload(Tex& t, const drawing::RenderResult& r, const std::string& sheet);
  void fit(const drawing::Sheet& s, float w, float h);

  std::string sheet_;
  Tex base_, detail_;
  double zoom_ = 0.2;      // screen px per sheet pt
  double pan_x_ = 0, pan_y_ = 0;  // sheet pt shown at the panel's top-left
  drawing::Rect visible_{};
  bool fit_pending_ = true;
  bool auto_fit_ = true;  // keep refitting to the panel until the user pans/zooms
  float fitted_w_ = 0, fitted_h_ = 0;
  std::optional<drawing::Rect> highlight_;
  bool frame_highlight_ = false;
  std::chrono::steady_clock::time_point last_motion_{};
  char search_[128] = "";
  std::vector<drawing::TextHit> hits_;
  bool show_grids_ = true;
  bool capture_wanted_ = false;
  std::optional<std::pair<std::string, drawing::Rect>> capture_;
  bool selecting_ = false;
  double sel_x0_ = 0, sel_y0_ = 0;  // selection start, sheet points
  std::string error_;
};

}  // namespace mcc::ui
