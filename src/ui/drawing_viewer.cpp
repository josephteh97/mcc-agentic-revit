#include "ui/drawing_viewer.hpp"
#include "ui/theme.hpp"

#include <glad/glad.h>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <format>

namespace mcc::ui {

namespace {
constexpr double kBaseMaxPx = 4096;  // overview texture size cap (longest side)
ImU32 kGridV = IM_COL32(60, 120, 255, 220), kGridH = IM_COL32(235, 60, 60, 220);
}  // namespace

void DrawingViewer::Tex::free() {
  if (id) glDeleteTextures(1, &id);
  id = 0;
  sheet.clear();
}

DrawingViewer::~DrawingViewer() = default;  // textures are released explicitly via release()

void DrawingViewer::release() {
  base_.free();
  detail_.free();
}

void DrawingViewer::upload(Tex& t, const drawing::RenderResult& r, const std::string& sheet) {
  if (!t.id) glGenTextures(1, &t.id);
  glBindTexture(GL_TEXTURE_2D, t.id);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, r.image.width, r.image.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, r.image.rgba.data());
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  t.sheet = sheet;
  t.region = r.region;
  t.px_per_pt = r.px_per_pt;
}

void DrawingViewer::show(const std::string& sheet_id, std::optional<drawing::Rect> highlight) {
  if (sheet_id != sheet_) fit_pending_ = auto_fit_ = true;
  sheet_ = sheet_id;
  highlight_ = highlight;
  frame_highlight_ = highlight.has_value();
}

void DrawingViewer::fit(const drawing::Sheet& s, float w, float h) {
  zoom_ = std::min(w / s.width_pt, h / s.height_pt) * 0.98;
  pan_x_ = (s.width_pt - w / zoom_) / 2;
  pan_y_ = (s.height_pt - h / zoom_) / 2;
}

void DrawingViewer::draw(const char* title, mcp::DrawingContext& ctx,
                         const std::function<void(const std::string&)>& detect_grids, bool detecting,
                         const std::function<void(const std::string&, const drawing::Rect&)>& on_region) {
  if (!ImGui::Begin(title)) {
    ImGui::End();
    return;
  }
  const auto& sheets = ctx.sheets.sheets();
  if (sheets.empty()) {
    ImGui::TextWrapped("No drawings attached. Use File > Add drawings... (or the add_drawings MCP tool).");
    ImGui::End();
    return;
  }
  if (!ctx.sheets.find(sheet_)) show(sheets.front().id);
  const drawing::Sheet& s = ctx.sheets.at(sheet_);

  // ---- toolbar ----
  ImGui::SetNextItemWidth(std::max(120.0f, ImGui::GetContentRegionAvail().x * 0.45f));
  if (ImGui::BeginCombo("##sheet", sheet_.c_str())) {
    for (const auto& sh : sheets)
      if (ImGui::Selectable(sh.id.c_str(), sh.id == sheet_)) show(sh.id);
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  if (ImGui::Button("Fit")) fit_pending_ = auto_fit_ = true;
  ImGui::SameLine();
  ImGui::BeginDisabled(detecting);
  if (ImGui::Button(detecting ? "Detecting..." : "Detect grids")) detect_grids(sheet_);
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::Checkbox("Grids", &show_grids_);
  ImGui::SetNextItemWidth(px(160));
  bool searched = ImGui::InputTextWithHint("##find", "find text...", search_, sizeof search_, ImGuiInputTextFlags_EnterReturnsTrue);
  ImGui::SameLine();
  if (ImGui::Button("Find") || searched) {
    hits_ = search_[0] ? ctx.sheets.search(search_, false, false, sheet_, 500) : std::vector<drawing::TextHit>{};
  }
  ImGui::SameLine();
  if (ImGui::Button("Capture view")) capture_wanted_ = true;
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Attach what is shown here to the chat message (mark it, then say what to change)");
  ImGui::SameLine();
  ImGui::TextDisabled("%zu hits  %s%s", hits_.size(), s.raster ? "| raster sheet (no text layer)  " : "",
                      ctx.grids.contains(sheet_) ? std::format("| grid {}V x {}H", std::count_if(ctx.grids.at(sheet_).lines.begin(), ctx.grids.at(sheet_).lines.end(), [](auto& l) { return l.axis == 'V'; }),
                                                               std::count_if(ctx.grids.at(sheet_).lines.begin(), ctx.grids.at(sheet_).lines.end(), [](auto& l) { return l.axis == 'H'; })).c_str()
                                                 : "");
  if (!error_.empty()) ImGui::TextColored(ImVec4(1, 0.4f, 0.3f, 1), "%s", error_.c_str());

  canvas(ctx, on_region, {});
  ImGui::End();
}

void DrawingViewer::canvas(mcp::DrawingContext& ctx, const std::function<void(const std::string&, const drawing::Rect&)>& on_region, const CanvasOptions& options) {
  const drawing::Sheet& s = ctx.sheets.at(sheet_);
  ImVec2 origin = ImGui::GetCursorScreenPos();
  ImVec2 size = ImGui::GetContentRegionAvail();
  size.x = std::max(size.x, 50.0f);
  size.y = std::max(size.y, 50.0f);
  ImGui::InvisibleButton("##canvas", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle | ImGuiButtonFlags_MouseButtonRight);
  const bool hovered = ImGui::IsItemHovered();
  ImGuiIO& io = ImGui::GetIO();

  if (auto_fit_ && (std::abs(size.x - fitted_w_) > 1 || std::abs(size.y - fitted_h_) > 1)) fit_pending_ = true;
  if (fit_pending_) {
    fit(s, size.x, size.y);
    fitted_w_ = size.x;
    fitted_h_ = size.y;
    fit_pending_ = false;
    detail_.free();
  }
  if (frame_highlight_ && highlight_) {
    const auto& h = *highlight_;
    double w = std::max(h[2] - h[0], 20.0), hh = std::max(h[3] - h[1], 20.0);
    zoom_ = std::min(size.x / (w * 4), size.y / (hh * 4));
    pan_x_ = (h[0] + h[2]) / 2 - size.x / zoom_ / 2;
    pan_y_ = (h[1] + h[3]) / 2 - size.y / zoom_ / 2;
    frame_highlight_ = false;
    auto_fit_ = false;
    detail_.free();
  }

  if (capture_wanted_) {
    capture_wanted_ = false;
    capture_ = std::make_pair(sheet_, drawing::Rect{pan_x_, pan_y_, pan_x_ + size.x / zoom_, pan_y_ + size.y / zoom_});
  }

  const auto now = std::chrono::steady_clock::now();
  const double mouse_x = pan_x_ + (io.MousePos.x - origin.x) / zoom_, mouse_y = pan_y_ + (io.MousePos.y - origin.y) / zoom_;
  // Shift + drag: select a region (to teach a symbol); plain drag pans.
  if (on_region && hovered && (io.KeyShift || options.drag_selects) && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    selecting_ = true;
    sel_x0_ = mouse_x;
    sel_y0_ = mouse_y;
  }
  if (selecting_ && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
    selecting_ = false;
    drawing::Rect r{std::min(sel_x0_, mouse_x), std::min(sel_y0_, mouse_y), std::max(sel_x0_, mouse_x), std::max(sel_y0_, mouse_y)};
    if ((r[2] - r[0]) * zoom_ > 4 && (r[3] - r[1]) * zoom_ > 4) {  // on screen: a wall at 1:400 is under 2 pt thick
      highlight_ = r;
      on_region(sheet_, r);
    }
  }
  if (hovered && !selecting_) {
    if (io.MouseWheel != 0) {
      double mx = pan_x_ + (io.MousePos.x - origin.x) / zoom_, my = pan_y_ + (io.MousePos.y - origin.y) / zoom_;
      zoom_ = std::clamp(zoom_ * std::pow(1.2, io.MouseWheel), 0.01, 40.0);
      pan_x_ = mx - (io.MousePos.x - origin.x) / zoom_;
      pan_y_ = my - (io.MousePos.y - origin.y) / zoom_;
      last_motion_ = now;
      auto_fit_ = false;
    }
    if ((!options.drag_selects && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle) ||
        ImGui::IsMouseDragging(ImGuiMouseButton_Right)) {
      pan_x_ -= io.MouseDelta.x / zoom_;
      pan_y_ -= io.MouseDelta.y / zoom_;
      last_motion_ = now;
      auto_fit_ = false;
    }
  }

  visible_ = {std::max(0.0, pan_x_), std::max(0.0, pan_y_), std::min(s.width_pt, pan_x_ + size.x / zoom_), std::min(s.height_pt, pan_y_ + size.y / zoom_)};

  try {
    // overview texture
    if (base_.sheet != sheet_) {
      double dpi = std::min(150.0, kBaseMaxPx * 72.0 / std::max(s.width_pt, s.height_pt));
      upload(base_, ctx.sheets.render(sheet_, dpi), sheet_);
      detail_.free();
    }
    // sharp re-render of the visible area once the view has been still for a moment
    const bool zoomed_in = zoom_ > base_.px_per_pt * 1.2;
    const bool still = now - last_motion_ > std::chrono::milliseconds(250);
    if (zoomed_in && still) {
      drawing::Rect vis{pan_x_, pan_y_, pan_x_ + size.x / zoom_, pan_y_ + size.y / zoom_};
      bool covered = detail_.sheet == sheet_ && std::abs(detail_.px_per_pt - zoom_) < 1e-6 && vis[0] >= detail_.region[0] - 0.5 &&
                     vis[1] >= detail_.region[1] - 0.5 && vis[2] <= detail_.region[2] + 0.5 && vis[3] <= detail_.region[3] + 0.5;
      bool intersects = vis[2] > 0 && vis[3] > 0 && vis[0] < s.width_pt && vis[1] < s.height_pt;
      if (!covered && intersects) upload(detail_, ctx.sheets.render(sheet_, zoom_ * 72.0, vis, 16'000'000), sheet_);
    } else if (!zoomed_in) {
      detail_.free();
    }
    error_.clear();
  } catch (const std::exception& ex) {
    error_ = ex.what();
  }

  // ---- paint ----
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->PushClipRect(origin, ImVec2(origin.x + size.x, origin.y + size.y), true);
  dl->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), IM_COL32(70, 72, 78, 255));
  auto to_screen = [&](double x, double y) {
    return ImVec2(float(origin.x + (x - pan_x_) * zoom_), float(origin.y + (y - pan_y_) * zoom_));
  };
  auto paint = [&](const Tex& t) {
    if (!t.id || t.sheet != sheet_) return;
    dl->AddImage(ImTextureRef(ImTextureID(std::uintptr_t(t.id))), to_screen(t.region[0], t.region[1]),
                 to_screen(t.region[2], t.region[3]));
  };
  paint(base_);
  paint(detail_);

  if (show_grids_ && ctx.grids.contains(sheet_)) {
    for (const auto& l : ctx.grids.at(sheet_).lines) {
      ImVec2 a = l.axis == 'V' ? to_screen(l.pos_pt, l.ext0_pt) : to_screen(l.ext0_pt, l.pos_pt);
      ImVec2 b = l.axis == 'V' ? to_screen(l.pos_pt, l.ext1_pt) : to_screen(l.ext1_pt, l.pos_pt);
      ImU32 c = l.axis == 'V' ? kGridV : kGridH;
      dl->AddLine(a, b, c, 2.0f);
      ImVec2 ts = ImGui::CalcTextSize(l.label.c_str());
      ImVec2 at(a.x - ts.x / 2, a.y - ts.y - 4);
      if (l.axis == 'H') at = ImVec2(a.x - ts.x - 6, a.y - ts.y / 2);
      dl->AddRectFilled(ImVec2(at.x - 3, at.y - 1), ImVec2(at.x + ts.x + 3, at.y + ts.y + 1), IM_COL32(255, 255, 255, 230), 3);
      dl->AddText(at, c, l.label.c_str());
    }
  }
  for (const auto& h : hits_) {
    if (h.sheet_id != sheet_) continue;
    dl->AddRect(to_screen(h.span.bbox[0] - 2, h.span.bbox[1] - 2), to_screen(h.span.bbox[2] + 2, h.span.bbox[3] + 2),
                IM_COL32(255, 140, 0, 255), 0, 0, 2.0f);
  }
  for (const auto& o : options.overlays) {
    const ImVec2 a = to_screen(o.box[0], o.box[1]), b = to_screen(o.box[2], o.box[3]);
    dl->AddRectFilled(a, b, (o.colour & 0x00FFFFFF) | (o.strong ? 0x50000000 : 0x28000000));
    dl->AddRect(a, b, o.colour, 0, 0, o.strong ? 3.0f : 1.8f);
    if (o.text.empty()) continue;
    const ImVec2 ts = ImGui::CalcTextSize(o.text.c_str());
    dl->AddRectFilled(ImVec2(a.x, a.y - ts.y - 3), ImVec2(a.x + ts.x + 8, a.y), o.colour, 2);
    dl->AddText(ImVec2(a.x + 4, a.y - ts.y - 2), IM_COL32(20, 22, 26, 255), o.text.c_str());
  }
  if (selecting_) {
    ImVec2 a = to_screen(sel_x0_, sel_y0_), b = to_screen(mouse_x, mouse_y);
    dl->AddRectFilled(ImVec2(std::min(a.x, b.x), std::min(a.y, b.y)), ImVec2(std::max(a.x, b.x), std::max(a.y, b.y)), IM_COL32(0, 200, 255, 50));
    dl->AddRect(ImVec2(std::min(a.x, b.x), std::min(a.y, b.y)), ImVec2(std::max(a.x, b.x), std::max(a.y, b.y)), IM_COL32(0, 200, 255, 255), 0.0f, 0, 2.0f);
  }
  if (highlight_) {
    const auto& r = *highlight_;
    dl->AddRectFilled(to_screen(r[0], r[1]), to_screen(r[2], r[3]), IM_COL32(255, 230, 0, 60));
    dl->AddRect(to_screen(r[0], r[1]), to_screen(r[2], r[3]), IM_COL32(255, 200, 0, 255), 0, 0, 2.5f);
  }
  if (hovered) {
    double mx = pan_x_ + (io.MousePos.x - origin.x) / zoom_, my = pan_y_ + (io.MousePos.y - origin.y) / zoom_;
    std::string pos = std::format("{:.0f}, {:.0f} pt   {:.0f}%", mx, my, zoom_ * 100);
    dl->AddText(ImVec2(origin.x + 6, origin.y + size.y - 20), IM_COL32(255, 255, 255, 200), pos.c_str());
  }
  dl->PopClipRect();
}

}  // namespace mcc::ui
