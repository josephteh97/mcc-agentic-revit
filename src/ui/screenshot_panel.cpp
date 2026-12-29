// Screenshot-guided edits (design D12): attach a screenshot to a chat message (Capture view in the 3D
// view or the Drawings panel, Ctrl+V of a clipboard image, or a PNG/JPG dropped on the window), mark
// what to change, say how. Nothing changes in the model until the user presses Apply.
#include <glad/glad.h>
#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <format>
#include <fstream>
#include <sstream>

#include <SQLiteCpp/Database.h>
#include <spdlog/spdlog.h>

#include "core/utf8.hpp"
#include "drawing/image.hpp"
#include "ui/clipboard.hpp"
#include "ui/studio_app.hpp"
#include "ui/theme.hpp"

namespace mcc::ui {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr const char* kChat = "Chat";
constexpr std::size_t kMaxAttachments = 4;

unsigned make_texture(const drawing::Image& img) {
  unsigned tex = 0;
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, img.width, img.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, img.rgba.data());
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  return tex;
}

unsigned texture_from_png(const std::string& png) {
  auto img = drawing::decode_png(png);
  return img ? make_texture(*img) : 0;
}

void free_texture(unsigned& tex) {
  if (tex) glDeleteTextures(1, &tex);
  tex = 0;
}

std::string now_text() {
  return std::format("{:%Y-%m-%d %H:%M:%S}", std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
}

ImTextureRef tex_ref(unsigned tex) { return ImTextureRef(ImTextureID(std::uintptr_t(tex))); }

// Draws the marks of an attachment over an image shown at `origin` with `scale` screen px per image px.
void draw_marks(ImDrawList* dl, const std::vector<agent::Mark>& marks, ImVec2 origin, float scale, ImU32 colour) {
  auto to_screen = [&](const std::array<float, 2>& p) { return ImVec2(origin.x + p[0] * scale, origin.y + p[1] * scale); };
  for (const auto& m : marks) {
    if (m.kind == "rect" && m.points.size() >= 2) {
      ImVec2 a = to_screen(m.points[0]), b = to_screen(m.points[1]);
      dl->AddRect(ImVec2(std::min(a.x, b.x), std::min(a.y, b.y)), ImVec2(std::max(a.x, b.x), std::max(a.y, b.y)), colour, 0, 0, 2.5f);
    } else if (m.points.size() >= 2) {
      std::vector<ImVec2> pts;
      for (const auto& p : m.points) pts.push_back(to_screen(p));
      dl->AddPolyline(pts.data(), int(pts.size()), colour, ImDrawFlags_Closed, 2.5f);
    }
  }
}

}  // namespace

// ---------------- attaching ----------------

void StudioApp::attach(agent::Attachment a) {
  if (composing_.size() >= kMaxAttachments) {
    post_chat("system", std::format("At most {} screenshots per message.", kMaxAttachments));
    return;
  }
  Composing c;
  c.tex = texture_from_png(a.png);
  c.a = std::move(a);
  composing_.push_back(std::move(c));
  log(std::format("Screenshot attached ({}x{}, {}). Click it to mark what to change.", composing_.back().a.width,
                  composing_.back().a.height, composing_.back().a.source));
  ImGui::SetWindowFocus(kChat);
}

void StudioApp::capture_3d(int w, int h) {
  if (w < 8 || h < 8) return;
  RenderOptions ro = render_opts_;
  ro.highlighted.clear();
  ro.also_selected.clear();
  ro.selected = 0;  // the selection colour would hide the element's own colour
  RenderTarget t;
  t.resize(w, h);
  t.bind();
  renderer_.render(camera_, w, h, ro);
  auto px = t.read_rgba();
  for (std::size_t i = 3; i < px.size(); i += 4) px[i] = 255;
  agent::Attachment a;
  a.id_buffer = renderer_.render_ids(camera_, w, h, ro);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  t.release();
  a.png = encode_png(w, h, px);
  a.width = w;
  a.height = h;
  a.source = "capture_3d";
  a.camera = {{"target", {camera_.target.x, camera_.target.y, camera_.target.z}},
              {"yaw", camera_.yaw},
              {"pitch", camera_.pitch},
              {"distance", camera_.distance},
              {"plan", camera_.plan},
              {"level", render_opts_.level_filter}};
  attach(std::move(a));
}

void StudioApp::capture_drawing() {
  auto c = viewer_.take_capture();
  if (!c) return;
  const auto& [sheet, r] = *c;
  const double wpt = std::max(r[2] - r[0], 1.0);
  const double dpi = std::clamp(72.0 * 1600.0 / wpt, 36.0, 400.0);
  try {
    drawing::RenderResult rr = drawings_.sheets.render(sheet, dpi, r);
    agent::Attachment a;
    a.png = encode_png(rr.image.width, rr.image.height, rr.image.rgba);
    a.width = rr.image.width;
    a.height = rr.image.height;
    a.source = "capture_drawing";
    a.sheet_id = sheet;
    a.sheet_region = rr.region;
    attach(std::move(a));
  } catch (const std::exception& ex) {
    log(std::string("Capture failed: ") + ex.what());
  }
}

void StudioApp::handle_drops() {
  if (dropped_.empty()) return;
  std::vector<std::string> files = std::exchange(dropped_, {});
  std::vector<fs::path> pdfs;
  for (const auto& f : files) {
    fs::path p = core::from_utf8(f);
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
    if (ext == ".pdf") {
      pdfs.push_back(p);
    } else if (ext == ".png" || ext == ".jpg" || ext == ".jpeg") {
      std::ifstream in(p, std::ios::binary);
      std::stringstream ss;
      ss << in.rdbuf();
      if (auto a = agent::attachment_from_file_bytes(ss.str())) {
        attach(std::move(*a));
      } else {
        post_chat("system", "Could not read the image " + p.filename().string() + ".");
      }
    } else {
      post_chat("system", "Only PNG and JPG images can be attached (" + p.filename().string() + ").");
    }
  }
  if (!pdfs.empty() && np_.open) {  // dropped on the New Project window: they go into the new project
    for (auto& p : pdfs) np_.drawings.push_back(std::move(p));
  } else if (!pdfs.empty()) {
    add_drawings(pdfs);
  }
}

void StudioApp::paste_image() {
  auto img = clipboard_image();
  if (!img) return;  // plain text: ImGui pastes it into the input itself
  agent::Attachment a;
  a.png = encode_png(img->width, img->height, img->rgba);
  a.width = img->width;
  a.height = img->height;
  a.source = "external";
  attach(std::move(a));
}

std::int64_t StudioApp::store_attachment(agent::Attachment& a) {
  a.id = next_attachment_id_++;
  if (a.created.empty()) a.created = now_text();
  attachments_[a.id] = a;
  if (path_) {
    try {
      SQLite::Database db(core::to_utf8(*path_), SQLite::OPEN_READWRITE);
      agent::ensure_attachment_table(db);
      agent::save_attachment(db, a);
    } catch (const std::exception& ex) {
      log(std::string("could not store the screenshot in the project: ") + ex.what());
    }
  } else {
    dirty_ = true;  // kept in memory until the project is saved
  }
  return a.id;
}

void StudioApp::release_attachment_textures() {
  for (auto& c : composing_) free_texture(c.tex);
  free_texture(viewing_tex_);
}

// ---------------- sending ----------------

void StudioApp::send_screenshot_message(const std::string& text) {
  if (text.find_first_not_of(" \t\r\n") == std::string::npos) {
    post_chat("system", "Say what to change (for example \"make these 900x900\"), then Send.");
    return;
  }
  if (agent_busy_) {
    post_chat("system", "The agent is busy. Pause it first, or wait for it to finish; your screenshot stays attached.");
    return;
  }
  if (pending_edit_ || pending_identify_) {
    post_chat("system", "Answer the open edit card first (Apply / Cancel, or Yes / No).");
    return;
  }
  std::vector<Composing> items = std::exchange(composing_, {});
  marking_ = -1;
  std::vector<agent::Attachment> sent;
  std::string tags;
  for (auto& c : items) {
    free_texture(c.tex);
    c.a.user_text = text;
    store_attachment(c.a);
    tags += std::format(" [screenshot #{}]", c.a.id);
    sent.push_back(c.a);
  }
  agent::Attachment a = sent.front();  // the first screenshot drives the edit; the others are kept with the message
  if (sent.size() > 1) log(std::format("{} screenshots sent; the first one is used to find the elements", sent.size()));

  if (a.source == "capture_drawing") {
    // A drawing region: the question/teaching path, which already understands regions of sheets.
    auto region = agent::marked_sheet_region(a);
    std::string msg = text;
    if (region) msg += " " + agent::region_tag(a.sheet_id, *region);
    send_chat(msg + tags);
    return;
  }
  post_chat("you", text + tags);

  if (a.source == "capture_3d") {
    std::vector<model::ElementId> ids = agent::ids_under_marks(a);
    if (a.marks.empty() && render_opts_.selected) ids = {render_opts_.selected};
    if (ids.empty()) {
      post_chat("system", a.marks.empty() ? "Mark the elements on the screenshot (click its thumbnail before sending), or select one in the 3D view."
                                          : "There are no elements under your marks. Capture the view again and mark the elements themselves.");
      return;
    }
    draft_edit(a, ids, text);
    return;
  }

  // External screenshot: the agent works out which elements it shows; the user confirms.
  if (!capabilities_ || !capabilities_->online()) {
    post_chat("system", "Without the model I cannot match an outside screenshot to the model. Use Capture view in the 3D view and mark the elements there.");
    return;
  }
  std::optional<std::string> render;
  try {
    SnapshotRequest req;
    req.level = render_opts_.level_filter;
    req.width = 1200;
    req.height = 800;
    std::string err;
    render = render_png(req, &err);
  } catch (const std::exception& ex) {
    log(std::string("model render failed: ") + ex.what());
  }
  if (agent_thread_.joinable()) agent_thread_.join();
  agent_busy_ = true;
  pause_ = false;
  post_chat("system", "Looking for the elements in your screenshot...");
  agent_thread_ = std::thread([this, a, text, render, doc = doc_, vlm = vlm_cfg_] {
    try {
      agent::VlmClient client(vlm);
      agent::Candidates c = agent::identify_elements(client, a, text, doc, render);
      std::vector<std::string> lines;
      for (auto id : c.ids) lines.push_back(agent::describe_element(doc, id));
      dispatcher_.call_sync([&] {
        if (c.ids.empty()) {
          post_chat("agent", "I could not match the screenshot to elements in the model" + (c.reason.empty() ? "" : " (" + c.reason + ")") +
                                 ". Use Capture view in the 3D view and mark the elements there.");
        } else {
          std::string card = c.reason.empty() ? "I think you mean these (highlighted in pink):" : c.reason + "\nHighlighted in pink:";
          for (const auto& l : lines) card += "\n- " + l;
          card += "\nIs this what you meant?";
          pending_identify_ = Identify{a, c.ids};
          render_opts_.highlighted = {c.ids.begin(), c.ids.end()};
          post_chat("identify", card);
        }
        return 0;
      });
    } catch (const std::exception& ex) {
      post_chat_async("system", std::string("Could not look at the screenshot: ") + ex.what());
    }
    agent_busy_ = false;
  });
}

void StudioApp::confirm_identified(bool yes) {
  if (!pending_identify_) return;
  Identify idf = std::move(*pending_identify_);
  pending_identify_.reset();
  if (!yes) {
    render_opts_.highlighted.clear();
    post_chat("system", "Then use Capture view in the 3D view and mark the elements there: those are matched exactly.");
    return;
  }
  draft_edit(idf.a, idf.ids, idf.a.user_text);
}

void StudioApp::draft_edit(agent::Attachment a, std::vector<model::ElementId> ids, const std::string& text) {
  render_opts_.highlighted = {ids.begin(), ids.end()};
  agent::EditProposal p = agent::rule_based_edit(doc_, text, ids);
  if (!p.empty()) {
    render_opts_.highlighted = {p.elements.begin(), p.elements.end()};
    pending_edit_ = p;
    pending_edit_attachment_ = a.id;
    post_chat("edit", p.render());
    return;
  }
  if (!capabilities_ || !capabilities_->online()) {
    post_chat("system", "Without the model I can only do \"make these 900x900\" or \"delete these\". " +
                            (capabilities_ ? capabilities_->summary() : std::string("The model has not been checked yet.")));
    render_opts_.highlighted.clear();
    return;
  }
  if (agent_thread_.joinable()) agent_thread_.join();
  agent_busy_ = true;
  pause_ = false;
  post_chat("system", std::format("Drafting the edit for {} element(s)...", ids.size()));
  agent_thread_ = std::thread([this, a, ids, text, doc = doc_, vlm = vlm_cfg_] {
    try {
      agent::VlmClient client(vlm);
      agent::EditProposal p = agent::propose_edit(client, a, text, doc, ids);
      dispatcher_.call_sync([&] {
        if (p.empty()) {
          post_chat("agent", "I could not turn that into an edit of the marked elements" + (p.summary.empty() ? "" : " (" + p.summary + ")") +
                                 ". The model is unchanged; try saying it another way.");
          render_opts_.highlighted.clear();
        } else {
          pending_edit_ = p;
          pending_edit_attachment_ = a.id;
          post_chat("edit", p.render());
        }
        return 0;
      });
    } catch (const std::exception& ex) {
      post_chat_async("system", std::string("Could not draft the edit: ") + ex.what());
    }
    agent_busy_ = false;
  });
}

void StudioApp::apply_pending_edit() {
  if (!pending_edit_ || agent_busy_) return;
  agent::EditProposal p = std::move(*pending_edit_);
  pending_edit_.reset();
  const std::int64_t att = pending_edit_attachment_;
  std::optional<agent::TeachingProposal> lesson = agent::lesson_from_edit(doc_, p);  // reads the old state
  try {
    agent::ApplyResult r = agent::apply_edit(*mcp_, doc_, p, std::format("edit-{}", att), att);
    dirty_ = true;
    render_opts_.highlighted.clear();
    post_chat("agent", r.text());
    log("Applied " + r.step_id + " (Edit > Undo reverts it)");
  } catch (const std::exception& ex) {
    post_chat("system", std::string("Could not apply the edit: ") + ex.what() + ". The model is unchanged.");
    return;
  }
  if (lesson && memory_ && !pending_proposal_) {
    pending_proposal_ = *lesson;
    post_chat("proposal", lesson->render() + "\nRemember this for later jobs?");
  }
}

void StudioApp::cancel_pending_edit() {
  if (!pending_edit_) return;
  pending_edit_.reset();
  render_opts_.highlighted.clear();
  post_chat("system", "Cancelled: the model is unchanged.");
}

// ---------------- panels ----------------

void StudioApp::draw_attachments_bar() {
  if (composing_.empty()) {
    ImGui::TextDisabled("Screenshot: Capture view (3D or Drawings), Ctrl+V, or drop a PNG/JPG here.");
    ImGui::SameLine();
    if (ImGui::SmallButton("Paste image")) {
      paste_image();
      if (composing_.empty()) post_chat("system", "There is no image on the clipboard.");
    }
    return;
  }
  const float th = 56;
  int remove = -1;
  for (std::size_t i = 0; i < composing_.size(); ++i) {
    auto& c = composing_[i];
    ImGui::PushID(int(i));
    if (i) ImGui::SameLine();
    ImGui::BeginGroup();
    const float tw = c.a.height ? th * float(c.a.width) / float(c.a.height) : th;
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    if (c.tex ? ImGui::ImageButton("##thumb", tex_ref(c.tex), ImVec2(std::min(tw, 140.0f), th)) : ImGui::Button("image", ImVec2(th, th))) {
      marking_ = int(i);
      mark_points_.clear();
    }
    if (c.tex) {
      const float s = std::min(tw, 140.0f) / float(std::max(c.a.width, 1));
      ImVec2 o(p0.x + ImGui::GetStyle().FramePadding.x, p0.y + ImGui::GetStyle().FramePadding.y);
      draw_marks(ImGui::GetWindowDrawList(), c.a.marks, o, s, IM_COL32(255, 60, 60, 255));
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click to mark what to change");
    ImGui::TextDisabled("%zu mark(s)", c.a.marks.size());
    ImGui::SameLine();
    if (ImGui::SmallButton("x")) remove = int(i);
    ImGui::EndGroup();
    ImGui::PopID();
  }
  if (remove >= 0) {
    free_texture(composing_[remove].tex);
    composing_.erase(composing_.begin() + remove);
    marking_ = -1;
  }
}

void StudioApp::draw_mark_editor() {
  if (marking_ < 0 || marking_ >= int(composing_.size())) {
    marking_ = -1;
    return;
  }
  auto& c = composing_[marking_];
  bool open = true;
  ImGui::SetNextWindowSize(ImVec2(px(960), px(720)), ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("Mark screenshot", &open)) {
    ImGui::End();
    if (!open) marking_ = -1;
    return;
  }
  ImGui::RadioButton("Rectangle", &mark_tool_, 0);
  ImGui::SameLine();
  ImGui::RadioButton("Freehand ring", &mark_tool_, 1);
  ImGui::SameLine();
  if (ImGui::Button("Undo mark") && !c.a.marks.empty()) c.a.marks.pop_back();
  ImGui::SameLine();
  if (ImGui::Button("Clear")) c.a.marks.clear();
  ImGui::SameLine();
  if (ImGui::Button("Done")) open = false;
  ImGui::SameLine();
  ImGui::TextDisabled("Drag around the elements to change.");

  ImVec2 avail = ImGui::GetContentRegionAvail();
  const float scale = std::min(avail.x / float(std::max(c.a.width, 1)), avail.y / float(std::max(c.a.height, 1)));
  if (scale > 0 && c.tex) {
    ImVec2 size(c.a.width * scale, c.a.height * scale);
    ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::Image(tex_ref(c.tex), size);
    ImGui::SetCursorScreenPos(origin);
    ImGui::InvisibleButton("##canvas", size);
    ImGuiIO& io = ImGui::GetIO();
    auto to_img = [&](ImVec2 s) {
      return std::array<float, 2>{std::clamp((s.x - origin.x) / scale, 0.0f, float(c.a.width)),
                                  std::clamp((s.y - origin.y) / scale, 0.0f, float(c.a.height))};
    };
    if (ImGui::IsItemActivated()) mark_points_ = {to_img(io.MousePos)};
    if (ImGui::IsItemActive() && !mark_points_.empty()) {
      auto p = to_img(io.MousePos);
      if (mark_tool_ == 0) {
        if (mark_points_.size() < 2) mark_points_.push_back(p);
        else mark_points_[1] = p;
      } else {
        const auto& last = mark_points_.back();
        if (std::hypot(p[0] - last[0], p[1] - last[1]) * scale > 3) mark_points_.push_back(p);
      }
    }
    if (ImGui::IsItemDeactivated() && !mark_points_.empty()) {
      agent::Mark m;
      m.kind = mark_tool_ == 0 ? "rect" : "ring";
      m.points = mark_points_;
      auto b = m.bounds();
      if ((b[2] - b[0]) * scale > 4 && (b[3] - b[1]) * scale > 4 && (m.kind == "rect" || m.points.size() >= 3)) c.a.marks.push_back(m);
      mark_points_.clear();
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    draw_marks(dl, c.a.marks, origin, scale, IM_COL32(255, 50, 50, 255));
    if (!mark_points_.empty()) {
      agent::Mark cur;
      cur.kind = mark_tool_ == 0 ? "rect" : "ring";
      cur.points = mark_points_;
      draw_marks(dl, {cur}, origin, scale, IM_COL32(255, 220, 60, 255));
    }
  }
  ImGui::End();
  if (!open) marking_ = -1;
}

void StudioApp::view_attachment(std::int64_t id) {
  if (id <= 0) return;
  if (!attachments_.count(id) && path_) {
    try {
      SQLite::Database db(core::to_utf8(*path_), SQLite::OPEN_READWRITE);
      agent::ensure_attachment_table(db);
      if (auto a = agent::load_attachment(db, id)) attachments_[id] = std::move(*a);
    } catch (const std::exception& ex) {
      log(std::string("could not read the screenshot: ") + ex.what());
    }
  }
  if (!attachments_.count(id)) {
    log(std::format("Screenshot #{} is not in this project", id));
    return;
  }
  free_texture(viewing_tex_);
  viewing_tex_ = texture_from_png(attachments_[id].png);
  viewing_attachment_ = id;
}

void StudioApp::draw_attachment_viewer() {
  if (!viewing_attachment_) return;
  auto it = attachments_.find(viewing_attachment_);
  if (it == attachments_.end()) {
    viewing_attachment_ = 0;
    return;
  }
  const auto& a = it->second;
  bool open = true;
  ImGui::SetNextWindowSize(ImVec2(px(900), px(680)), ImGuiCond_FirstUseEver);
  if (ImGui::Begin(std::format("Screenshot #{}###shotviewer", a.id).c_str(), &open)) {
    ImGui::TextDisabled("%s  |  %s  |  %s", a.created.c_str(), a.source.c_str(), a.sheet_id.c_str());
    ImGui::PushTextWrapPos(0);
    ImGui::Text("\"%s\"", a.user_text.c_str());
    ImGui::PopTextWrapPos();
    ImVec2 avail = ImGui::GetContentRegionAvail();
    const float scale = std::min(avail.x / float(std::max(a.width, 1)), avail.y / float(std::max(a.height, 1)));
    if (viewing_tex_ && scale > 0) {
      ImVec2 origin = ImGui::GetCursorScreenPos();
      ImGui::Image(tex_ref(viewing_tex_), ImVec2(a.width * scale, a.height * scale));
      draw_marks(ImGui::GetWindowDrawList(), a.marks, origin, scale, IM_COL32(255, 50, 50, 255));
    }
  }
  ImGui::End();
  if (!open) {
    viewing_attachment_ = 0;
    free_texture(viewing_tex_);
  }
}

}  // namespace mcc::ui
