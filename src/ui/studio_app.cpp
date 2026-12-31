#include "ui/studio_app.hpp"
#include "agent/missing_drawings.hpp"
#include "ui/theme.hpp"

#include <glad/glad.h>
// glad must precede GLFW
#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>
#include <imgui_internal.h>

#include <windows.h>
#include <commdlg.h>

#include <format>
#include <set>
#include <utility>

#include <glm/gtc/matrix_transform.hpp>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <SQLiteCpp/Statement.h>

#include "app/version.hpp"
#include "core/named_view.hpp"
#include "core/utf8.hpp"
#include "export/ifc_export.hpp"
#include "mcp/drawing_tools.hpp"
#include "model/grid_ops.hpp"
#include "mcp/model_tools.hpp"
#include "model/demo.hpp"
#include "model/geometry.hpp"
#include "model/project_file.hpp"
#include "model/serialize.hpp"

#include <SQLiteCpp/Database.h>

namespace mcc::ui {

namespace fs = std::filesystem;
using model::Category;

namespace {

constexpr const char* kViewport = "3D View";
constexpr const char* kTraining = "Visual training";
constexpr const char* kProperties = "Properties";
constexpr const char* kDrawings = "Drawings";
constexpr const char* kChat = "Chat";
constexpr const char* kProgress = "Progress";
constexpr const char* kUncertain = "Uncertainties";
constexpr const char* kMemory = "Memory";
constexpr const char* kLog = "Log";

}  // namespace

std::optional<fs::path> file_dialog(bool save) {
  wchar_t buf[MAX_PATH] = L"";
  OPENFILENAMEW ofn{};
  ofn.lStructSize = sizeof ofn;
  ofn.lpstrFilter = L"MCC BIM project (*.mccbim)\0*.mccbim\0All files\0*.*\0";
  ofn.lpstrFile = buf;
  ofn.nMaxFile = MAX_PATH;
  ofn.lpstrDefExt = L"mccbim";
  ofn.Flags = OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
  BOOL ok = save ? GetSaveFileNameW(&ofn) : GetOpenFileNameW(&ofn);
  if (!ok) return std::nullopt;
  return fs::path(buf);
}

std::vector<fs::path> pdf_dialog() {
  std::vector<wchar_t> buf(64 * 1024, L'\0');
  OPENFILENAMEW ofn{};
  ofn.lStructSize = sizeof ofn;
  ofn.lpstrFilter = L"PDF drawings (*.pdf)\0*.pdf\0All files\0*.*\0";
  ofn.lpstrFile = buf.data();
  ofn.nMaxFile = DWORD(buf.size());
  ofn.Flags = OFN_NOCHANGEDIR | OFN_FILEMUSTEXIST | OFN_ALLOWMULTISELECT | OFN_EXPLORER;
  if (!GetOpenFileNameW(&ofn)) return {};
  // Either "C:\\dir\\file.pdf\0\0" or "C:\\dir\0a.pdf\0b.pdf\0\0"
  std::vector<std::wstring> parts;
  for (const wchar_t* p = buf.data(); *p; p += wcslen(p) + 1) parts.emplace_back(p);
  if (parts.size() == 1) return {fs::path(parts[0])};
  std::vector<fs::path> out;
  for (std::size_t i = 1; i < parts.size(); ++i) out.push_back(fs::path(parts[0]) / parts[i]);
  return out;
}

namespace {

const char* level_of(const model::Element& e) {
  if (auto* c = std::get_if<model::Column>(&e.data)) return c->base_level.c_str();
  if (auto* b = std::get_if<model::Beam>(&e.data)) return b->level.c_str();
  if (auto* s = std::get_if<model::Slab>(&e.data)) return s->level.c_str();
  if (auto* w = std::get_if<model::Wall>(&e.data)) return w->base_level.c_str();
  return "";
}

}  // namespace

// ---------------- lifecycle ----------------

bool StudioApp::init_window(bool visible) {
  if (!glfwInit()) return false;
  glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
  glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
  glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
  glfwWindowHint(GLFW_VISIBLE, visible ? GLFW_TRUE : GLFW_FALSE);
  glfwWindowHint(GLFW_MAXIMIZED, visible ? GLFW_TRUE : GLFW_FALSE);
  window_ = glfwCreateWindow(1600, 950, std::format("MCC BIM Studio {}", version()).c_str(), nullptr, nullptr);
  if (!window_) return false;
  glfwMakeContextCurrent(window_);
  glfwSwapInterval(1);
  if (!gladLoadGLLoader(reinterpret_cast<GLADloadproc>(glfwGetProcAddress))) return false;

  std::string err;
  if (!renderer_.init(&err)) {
    spdlog::error("renderer init failed: {}", err);
    return false;
  }
  if (visible) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_NavEnableKeyboard;
    float scale = 1, unused = 1;
    glfwGetWindowContentScale(window_, &scale, &unused);
    apply_theme(scale);
    ImGui_ImplGlfw_InitForOpenGL(window_, true);
    ImGui_ImplOpenGL3_Init("#version 330 core");
    glfwSetWindowUserPointer(window_, this);
    glfwSetDropCallback(window_, [](GLFWwindow* w, int n, const char** paths) {
      auto* app = static_cast<StudioApp*>(glfwGetWindowUserPointer(w));
      for (int i = 0; i < n; ++i) app->dropped_.emplace_back(paths[i]);  // GLFW gives UTF-8
    });
  }
  return true;
}

void StudioApp::shutdown() {
  pause_ = true;  // the agent stops after its current model call
  if (pipe_) pipe_->stop();
  dispatcher_.stop();
  if (agent_thread_.joinable()) {
    spdlog::info("waiting for the agent to finish its current step...");
    agent_thread_.join();
  }
  if (detect_thread_.joinable()) {
    spdlog::info("waiting for grid detection to finish...");
    detect_thread_.join();
  }
  rvt_cancel_ = true;  // stop waiting for Revit; the conversion itself carries on inside Revit
  if (rvt_thread_.joinable()) rvt_thread_.join();
  if (probe_thread_.joinable()) probe_thread_.join();  // bounded by the VLM timeout
  viewer_.release();
  release_memory_thumbs();
  training_.release();
  release_attachment_textures();
  if (ImGui::GetCurrentContext()) {
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
  }
  renderer_.shutdown();
  viewport_target_.release();
  if (window_) glfwDestroyWindow(window_);
  glfwTerminate();
}

int StudioApp::run(const Options& opts) {
  const bool headless = opts.snapshot.has_value();
  if (!init_window(!headless)) {
    spdlog::error("could not create an OpenGL 3.3 window");
    return 2;
  }
  config_ = core::load_config(core::find_app_root());
  drawings_.grid_cfg.python = config_.path("/grid_detector/python"_json_pointer, "vendor/.venv-grid/Scripts/python.exe");
  drawings_.grid_cfg.script = config_.path("/grid_detector/script"_json_pointer, "scripts/grid_detect_json.py");
  drawings_.dispatcher = &dispatcher_;
  vlm_cfg_ = agent::VlmConfig::from_json(config_.raw.value("vlm", nlohmann::json::object()));
  if (opts.model_override) vlm_cfg_.model = *opts.model_override;
  try {
    memory_ = std::make_unique<agent::MemoryStore>(opts.memory_dir ? *opts.memory_dir
                                                                   : config_.path("/paths/memory_dir"_json_pointer, "data/memory"));
    visual_ = std::make_unique<agent::VisualStore>(memory_->dir());
  } catch (const std::exception& ex) {
    log(std::string("memory store unavailable: ") + ex.what());
  }
  drawings_.on_change = [this] { dirty_ = true; };
  try {
    if (opts.project) open_project(*opts.project);
    if (opts.demo) {
      model::build_demo_storey(doc_);
      dirty_ = true;
      log("Built demo storey");
    }
  } catch (const std::exception& ex) {
    spdlog::error("{}", ex.what());
    shutdown();
    return 1;
  }

  int rc = 0;
  if (headless) {
    std::string err;
    if (!snapshot(*opts.snapshot, &err)) {
      spdlog::error("snapshot failed: {}", err);
      rc = 1;
    } else {
      spdlog::info("snapshot written: {}", opts.snapshot->output.string());
    }
  } else {
    ui_capture_ = opts.ui_capture;
    start_mcp(opts.pipe_name);
    if (opts.probe_agent) probe_agent_async();
    add_drawings(opts.drawings);
    if (opts.save_as) {
      try {
        save_project(*opts.save_as);
      } catch (const std::exception& ex) {
        log(std::string("could not save: ") + ex.what());
      }
    }
    build_on_start_ = opts.build;
    ask_on_start_ = opts.ask;
    auto_confirm_ = opts.confirm_teaching;
    resume_on_start_ = opts.resume;
    attach_on_start_ = opts.attach_image;
    attach_mark_on_start_ = opts.attach_mark;
    attach_message_on_start_ = opts.attach_message.value_or("");
    auto_apply_ = opts.apply_edit;
    start_view_ = opts.start_view;
    if (opts.detect_grids && !drawings_.sheets.sheets().empty()) detect_grids_async(drawings_.sheets.sheets().front().id);
    if (opts.export_rvt) export_rvt_async(*opts.export_rvt);
    if (opts.new_project_window) open_new_project_window();
    while (!glfwWindowShouldClose(window_)) frame();
  }
  shutdown();
  return rc;
}

void StudioApp::log(std::string msg) {
  spdlog::info("{}", msg);
  log_.push_back(std::move(msg));
  while (log_.size() > 500) log_.pop_front();
}

void StudioApp::sync_scene() {
  if (doc_.revision() == uploaded_revision_) return;
  auto scene = model::build_scene(doc_);
  for (const auto& w : scene.warnings) log("geometry: " + w);
  if (!renderer_.scene().bounds.valid() && scene.bounds.valid()) fit_pending_ = true;  // first elements appeared
  renderer_.upload(scene);
  uploaded_revision_ = doc_.revision();
  select(selection());  // drop what no longer exists
}

std::optional<std::string> StudioApp::render_png(const SnapshotRequest& req, std::string* error) {
  sync_scene();
  OrbitCamera cam = camera_;
  cam.plan = req.plan;
  if (!req.view.empty()) {
    auto dir = core::named_view_direction(req.view);
    if (!dir) {
      if (error) *error = "unknown view '" + req.view + "'";
      return std::nullopt;
    }
    cam.plan = false;
    core::view_angles(*dir, cam.yaw, cam.pitch);
  }
  RenderOptions ro;
  ro.level_filter = req.level;
  // Fit to what is visible.
  model::Aabb box;
  for (const auto& m : renderer_.scene().meshes)
    if (renderer_.visible(m, ro)) {
      box.add(m.bounds.min);
      box.add(m.bounds.max);
    }
  for (const auto& g : renderer_.scene().grids) {
    box.add(g.a);
    box.add(g.b);
  }
  if (!box.valid()) {
    if (error) *error = req.level.empty() ? "the model is empty" : "nothing on level '" + req.level + "'";
    return std::nullopt;
  }
  cam.fit(box);
  RenderTarget target;
  target.resize(req.width, req.height);
  target.bind();
  renderer_.render(cam, req.width, req.height, ro);
  auto px = target.read_rgba();
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  return encode_png(req.width, req.height, px);
}

bool StudioApp::snapshot(const SnapshotRequest& req, std::string* error) {
  auto png = render_png(req, error);
  if (!png) return false;
  FILE* f = _wfopen(req.output.c_str(), L"wb");
  if (!f || std::fwrite(png->data(), 1, png->size(), f) != png->size()) {
    if (f) std::fclose(f);
    if (error) *error = "could not write " + req.output.string();
    return false;
  }
  std::fclose(f);
  return true;
}

void StudioApp::start_mcp(const std::wstring& pipe_name) {
  dispatcher_.set_owner_thread();
  mcp_ = std::make_unique<mcp::McpServer>("mcc-bim-studio", std::string(version()), &dispatcher_);
  mcp::ModelToolHooks hooks;
  hooks.on_change = [this] { dirty_ = true; };
  hooks.confidence_threshold = config_.get<double>("/agent/confidence_threshold"_json_pointer, 0.7);
  hooks.edit_scope = [this] {
    std::lock_guard lk(job_ctx_.mu);
    return job_ctx_.item_key;
  };
  hooks.project_name = [this] { return path_ ? core::to_utf8(path_->stem()) : std::string("MCC BIM Studio project"); };
  hooks.default_ifc_path = [this] {
    if (path_) return fs::path(*path_).replace_extension(".ifc");
    return config_.root / "data" / "exports" / "model.ifc";
  };
  hooks.snapshot_png = [this](const mcp::SnapshotParams& p, std::string* err) {
    SnapshotRequest r;
    r.level = p.level;
    r.plan = p.plan;
    r.width = p.width;
    r.height = p.height;
    r.view = p.view;
    return render_png(r, err);
  };
  mcp::register_model_tools(*mcp_, doc_, hooks);
  mcp::register_drawing_tools(*mcp_, drawings_);
  agent::register_job_tools(*mcp_, job_ctx_);
  rvt_ctx_.doc = &doc_;
  rvt_ctx_.dispatcher = &dispatcher_;
  rvt_ctx_.cancel = &rvt_cancel_;
  rvt_ctx_.timeout_s = config_.get<int>("/revit/timeout_s"_json_pointer, 1800);
  if (auto pipe = config_.get<std::string>("/revit/converter_pipe"_json_pointer, ""); !pipe.empty())
    rvt_ctx_.pipe = core::from_utf8(pipe).wstring();
  rvt_ctx_.default_ifc_path = hooks.default_ifc_path;
  rvt_ctx_.default_glb_path = [this] {
    if (path_) return fs::path(*path_).replace_extension(".glb");
    return config_.root / "data" / "exports" / "model.glb";
  };
  rvt_ctx_.project_name = hooks.project_name;
  rvt_ctx_.on_mismatch = [this](const std::vector<std::string>& flags, const nlohmann::json& r) { record_rvt_mismatch(flags, r); };
  mcp::register_rvt_tools(*mcp_, rvt_ctx_);
  {
    std::lock_guard lk(mem_ctx_.mu);
    mem_ctx_.store = memory_.get();
    mem_ctx_.drawings = &drawings_;
    mem_ctx_.project = project_name();
    mem_ctx_.embed = [this](const std::string& t) { return embed_text(t); };
  }
  agent::register_memory_tools(*mcp_, mem_ctx_);
  pipe_ =std::make_unique<mcp::PipeServer>(pipe_name, *mcp_);
  std::string err;
  int len = WideCharToMultiByte(CP_UTF8, 0, pipe_name.c_str(), -1, nullptr, 0, nullptr, nullptr);
  std::string pipe_utf8(len > 0 ? len - 1 : 0, '\0');
  WideCharToMultiByte(CP_UTF8, 0, pipe_name.c_str(), -1, pipe_utf8.data(), len, nullptr, nullptr);
  if (pipe_->start(&err)) {
    mcp_status_ = "MCP: " + pipe_utf8;
    log("MCP server listening on " + pipe_utf8 + " (current user only, no network)");
  } else {
    mcp_status_ = "MCP: unavailable";
    log("MCP pipe not started: " + err);
    pipe_.reset();
  }
}

void StudioApp::add_drawings(const std::vector<fs::path>& files) {
  for (const auto& f : files) {
    try {
      auto ids = drawings_.sheets.add_file(f);
      log(std::format("Added {} ({} sheet{})", core::to_utf8(f.filename()), ids.size(), ids.size() == 1 ? "" : "s"));
      if (!ids.empty()) viewer_.show(ids.front());
      dirty_ = true;
    } catch (const std::exception& ex) {
      log(std::string("error: ") + ex.what());
    }
  }
  if (!files.empty()) check_missing_drawings();
}

// Says which drawings the loaded ones refer to that are not here, and picks up the work that waited for one.
void StudioApp::check_missing_drawings() {
  std::vector<std::string> loaded;
  for (const auto& s : drawings_.sheets.sheets()) loaded.push_back(s.id);
  for (const auto& [id, info] : drawings_.sheet_info)
    if (info.is_object() && info.contains("drawing_number") && info["drawing_number"].is_string()) loaded.push_back(info["drawing_number"]);
  try {
    if (jobs_) {
      const auto arrived = agent::drawings_arrived(*jobs_, loaded);
      cache_time_ = -1;
      if (!arrived.numbers.empty())
        post_chat("system", std::format("Thank you: {} is loaded now.{}", arrived.numbers.size() == 1 ? arrived.numbers[0] : std::format("{} drawings asked for", arrived.numbers.size()),
                                        arrived.redo.empty() ? "" : std::format(" {} work item(s) waited for it. Press Resume in the Progress panel to do them again.", arrived.redo.size())));
    }
    nlohmann::json hits = nlohmann::json::array();
    for (const auto& h : drawings_.sheets.search(agent::kDrawingNumberPattern, true, false, "", 2000)) hits.push_back({{"sheet_id", h.sheet_id}, {"text", h.span.text}, {"bbox", h.span.bbox}});
    const std::string message = agent::missing_drawings_message(agent::find_missing_drawings(hits, loaded));
    if (!message.empty() && message != missing_drawings_said_) post_chat("agent", message);
    missing_drawings_said_ = message;
  } catch (const std::exception& ex) {
    log(std::string("could not look for missing drawings: ") + ex.what());
  }
}

void StudioApp::probe_agent_async() {
  if (probing_) return;
  if (probe_thread_.joinable()) probe_thread_.join();
  probing_ = true;
  log("Probing agent model " + vlm_cfg_.model + " at " + vlm_cfg_.base_url + " ...");
  std::string tool_mode = agent::tool_mode_for(config_.raw.value("agent", nlohmann::json::object()).value("tool_mode", nlohmann::json("auto")), vlm_cfg_.model);
  probe_thread_ = std::thread([this, cfg = vlm_cfg_, tool_mode]() mutable {
    agent::CapabilityReport report;
    std::string ctx_note;
    try {
      cfg.served_model = agent::VlmClient(cfg).ensure_context_variant();
      if (cfg.served_model != cfg.model) ctx_note = std::format("requests go to {} (same model, {}-token context)", cfg.served_model, cfg.num_ctx);
    } catch (const std::exception& ex) {
      cfg.served_model.clear();
      ctx_note = std::string("could not set the context size, using the server default: ") + ex.what();
    }
    try {
      report = agent::probe_capabilities(agent::VlmClient(cfg));
    } catch (const std::exception& ex) {  // e.g. a malformed base_url
      report.model = cfg.model;
      report.notes.push_back(ex.what());
    }
    agent::apply_tool_mode_setting(report, tool_mode);
    try {
      dispatcher_.call_sync([&] {
        if (cfg.model != vlm_cfg_.model) {  // the user picked another model while this one was being checked
          log("Discarded the check of " + cfg.model + ": the model was changed to " + vlm_cfg_.model);
          reprobe_ = true;
          return 0;
        }
        capabilities_ = report;
        vlm_cfg_.served_model = cfg.served_model;
        if (!ctx_note.empty()) log("  " + ctx_note);
        log(report.summary() + std::format(" [{:.1f} s]", report.elapsed.count() / 1000.0));
        for (const auto& n : report.notes) log("  probe: " + n);
        return 0;
      });
    } catch (...) {
    }
    probing_ = false;
  });
}

void StudioApp::detect_grids_async(const std::string& sheet_id) {
  if (detecting_ || !mcp_) return;
  if (detect_thread_.joinable()) detect_thread_.join();
  detecting_ = true;
  log("Detecting grids on " + sheet_id + " ...");
  detect_thread_ = std::thread([this, sheet_id] {
    // Same path the agent uses: the MCP tool (runs the detector off the UI thread).
    nlohmann::json r = mcp_->call_tool("detect_grids", {{"sheet_id", sheet_id}});
    std::string msg;
    if (r.value("isError", false)) msg = "detect_grids failed: " + r["content"][0].value("text", std::string{});
    else {
      const auto& sc = r["structuredContent"];
      msg = sc.value("refused", false) ? "grid-detector refused " + sheet_id + ": " + sc.value("reason", std::string{})
                                       : std::format("Grids on {}: {} V x {} H", sheet_id, sc.value("v_count", 0), sc.value("h_count", 0));
    }
    try {
      dispatcher_.call_sync([&] {
        log(msg);
        return 0;
      });
    } catch (...) {
    }
    detecting_ = false;
  });
}

void StudioApp::export_rvt_async(const fs::path& rvt) {
  if (rvt_busy_ || !mcp_) return;
  if (rvt_thread_.joinable()) rvt_thread_.join();
  rvt_busy_ = true;
  log("Converting to RVT through Revit 2023: " + core::to_utf8(rvt) + " ...");
  rvt_thread_ = std::thread([this, rvt] {
    // Same path an MCP client uses: the export_rvt tool.
    nlohmann::json args = {{"rvt_path", core::to_utf8(rvt)}, {"ifc_path", core::to_utf8(fs::path(rvt).replace_extension(".ifc"))}};
    nlohmann::json r = mcp_->call_tool("export_rvt", args);
    std::vector<std::string> lines;
    if (r.value("isError", false)) {
      lines.push_back("RVT export failed: " + r["content"][0].value("text", std::string{}));
    } else {
      const auto& sc = r["structuredContent"];
      lines.push_back(sc.value("summary", std::string{}));
      if (sc.value("fallback", false)) {
        lines.push_back("glTF: " + sc.value("gltf", std::string{}) + "   IFC: " + sc.value("ifc", std::string{}));
      } else {
        std::string counts;
        for (const auto& [k, v] : sc["counts"].items()) counts += std::format(" {}={}", k, v.dump());
        lines.push_back(std::format("Revit categories:{} ({:.0f} s)", counts, sc.value("seconds", 0.0)));
      }
    }
    try {
      dispatcher_.call_sync([&] {
        for (const auto& l : lines) log(l);
        post_chat("agent", lines.front());
        return 0;
      });
    } catch (...) {
    }
    rvt_busy_ = false;
  });
}

void StudioApp::record_rvt_mismatch(const std::vector<std::string>& flags, const nlohmann::json& result) {
  // Point the question at our elements that Revit mis-mapped (generic models carry our ElementKey/StepId).
  nlohmann::json ids = nlohmann::json::array();
  std::vector<std::pair<std::string, std::string>> keys;
  for (const auto& g : result.value("generic_models", nlohmann::json::array()))
    keys.emplace_back(g.value("step_id", std::string{}), g.value("element_key", std::string{}));
  try {
    dispatcher_.call_sync([&] {
      for (const auto& [step, key] : keys)
        if (auto id = doc_.find_by_key(step, key)) ids.push_back(*id);
      return 0;
    });
  } catch (...) {
  }
  std::string question = "After converting to RVT, some elements are not in the Revit category they should be: ";
  for (std::size_t i = 0; i < flags.size(); ++i) question += (i ? "; " : "") + flags[i];
  question += ". Should they be re-exported differently, or fixed in Revit?";
  if (jobs_) {
    agent::Uncertainty u;
    u.job_id = current_job_;
    u.element_ids = ids;
    u.question = question;
    u.best_guess = "Check the IFC import category mapping in Revit (" + result.value("template", std::string{}) + ")";
    u.evidence = nlohmann::json::array({{{"source", "export_rvt"}, {"rvt", result.value("rvt", std::string{})}, {"flags", flags}}});
    try {
      jobs_->add_uncertainty(u);
    } catch (const std::exception& ex) {
      spdlog::warn("could not record the RVT mismatch: {}", ex.what());
    }
  } else {
    spdlog::warn("RVT mismatch not recorded (no project file open): {}", question);
  }
}

// ---------------- file ----------------

void StudioApp::new_project() {
  if (agent_busy_) throw std::runtime_error("the agent is working: pause it and wait for it to stop first");
  doc_ = model::Document{};
  drawings_.sheets.clear();
  drawings_.grids.clear();
  drawings_.sheet_info.clear();
  path_.reset();
  open_job_store();
  chat_.clear();
  qa_history_.clear();
  chat_note_.clear();
  chat_context_ = 0;
  build_context_ = 0;
  release_attachment_textures();
  composing_.clear();
  attachments_.clear();
  next_attachment_id_ = 1;
  pending_edit_.reset();
  pending_identify_.reset();
  viewing_attachment_ = 0;
  dirty_ = false;
  fit_pending_ = true;
  render_opts_ = {};
  log("New project");
}

void StudioApp::open_project(const fs::path& p) {
  if (agent_busy_) throw std::runtime_error("the agent is working: pause it and wait for it to stop first");
  model::Document d;
  std::vector<fs::path> drawing_files;
  nlohmann::json sheet_info = nlohmann::json::object();
  std::int64_t max_att = 0;
  {
    model::ProjectFile pf(p);
    pf.load(d);
    agent::ensure_attachment_table(pf.db());
    max_att = agent::max_attachment_id(pf.db());
    SQLite::Statement q(pf.db(), "SELECT key, value FROM meta WHERE key IN ('drawings', 'sheet_info')");
    while (q.executeStep()) {
      nlohmann::json v = nlohmann::json::parse(q.getColumn(1).getString(), nullptr, false);
      if (q.getColumn(0).getString() == "drawings" && v.is_array()) {
        for (const auto& f : v)
          if (f.is_string()) drawing_files.push_back(core::from_utf8(f.get<std::string>()));
      } else if (v.is_object()) {
        sheet_info = v;
      }
    }
  }
  doc_ = std::move(d);
  drawings_.sheets.clear();
  drawings_.grids.clear();
  drawings_.sheet_info.clear();
  add_drawings(drawing_files);
  for (const auto& [id, info] : sheet_info.items())
    if (drawings_.sheets.find(id)) drawings_.sheet_info[id] = info;
  path_ = p;
  dirty_ = false;
  fit_pending_ = true;
  render_opts_ = {};
  chat_.clear();
  qa_history_.clear();
  chat_note_.clear();
  chat_context_ = 0;
  build_context_ = 0;
  release_attachment_textures();
  composing_.clear();
  attachments_.clear();
  next_attachment_id_ = max_att + 1;
  pending_edit_.reset();
  pending_identify_.reset();
  viewing_attachment_ = 0;
  log(std::format("Opened {} ({} elements)", p.string(), doc_.size()));
  open_job_store();
}

void StudioApp::save_project(const fs::path& p) {
  {
    model::ProjectFile pf(p);
    pf.save(doc_);
    nlohmann::json files = nlohmann::json::array();
    for (const auto& f : drawings_.sheets.files()) files.push_back(core::to_utf8(f));
    SQLite::Statement up(pf.db(), "INSERT INTO meta(key, value) VALUES('drawings', ?) "
                                  "ON CONFLICT(key) DO UPDATE SET value = excluded.value");
    up.bind(1, files.dump());
    up.exec();
    nlohmann::json info = nlohmann::json::object();
    for (const auto& [id, i] : drawings_.sheet_info) info[id] = i;
    up.reset();
    SQLite::Statement up2(pf.db(), "INSERT INTO meta(key, value) VALUES('sheet_info', ?) "
                                   "ON CONFLICT(key) DO UPDATE SET value = excluded.value");
    up2.bind(1, info.dump());
    up2.exec();
    agent::ensure_attachment_table(pf.db());
    for (const auto& [id, a] : attachments_) agent::save_attachment(pf.db(), a);
  }
  const bool moved = !path_ || *path_ != p;
  path_ = p;
  dirty_ = false;
  log("Saved " + p.string());
  if (moved) open_job_store();  // jobs live in the project file
}

// ---------------- frame ----------------

void StudioApp::frame() {
  glfwPollEvents();
  dispatcher_.run_pending();  // MCP tool calls run here, on the model thread
  sync_scene();
  if (reprobe_ && !probing_) {
    reprobe_ = false;
    probe_agent_async();
  }
  if (build_on_start_ && !probing_ && capabilities_) {
    build_on_start_ = false;
    start_build(false);
  }
  if (ask_on_start_ && !probing_ && capabilities_ && !agent_busy_ && !build_on_start_) {
    std::string q = *ask_on_start_;
    ask_on_start_.reset();
    send_chat(q);
  }
  if (auto_confirm_ && pending_proposal_ && !agent_busy_) {  // test-only switch
    auto_confirm_ = false;
    log("TEST: confirming the teaching proposal unattended (--confirm-teaching)");
    confirm_proposal();
  }
  const bool waiting_for_proposal = auto_confirm_ && ask_on_start_.has_value();
  attach_test_step();
  if (auto_apply_ && !agent_busy_ && pending_identify_) {  // test-only switch
    log("TEST: answering Yes to 'is this what you meant?' unattended (--apply-edit)");
    confirm_identified(true);
  }
  if (auto_apply_ && !agent_busy_ && pending_edit_) {  // test-only switch
    auto_apply_ = false;
    log("TEST: pressing Apply on the edit proposal unattended (--apply-edit)");
    apply_pending_edit();
  }
  handle_drops();
  if (resume_on_start_ && !probing_ && capabilities_ && !agent_busy_ && !ask_on_start_ && !waiting_for_proposal &&
      !(auto_confirm_ && pending_proposal_)) {
    resume_on_start_ = false;
    refresh_agent_cache(true);
    start_build(true);
  }
  ImGui_ImplOpenGL3_NewFrame();
  ImGui_ImplGlfw_NewFrame();
  ImGui::NewFrame();

  ImGuiID dock = ImGui::DockSpaceOverViewport(0, ImGui::GetMainViewport());
  if (!layout_built_) {
    layout_built_ = true;
    if (std::exchange(reset_layout_, false) || !ImGui::DockBuilderGetNode(dock) || ImGui::DockBuilderGetNode(dock)->IsLeafNode()) {
      ImGui::DockBuilderRemoveNode(dock);
      ImGui::DockBuilderAddNode(dock, ImGuiDockNodeFlags_DockSpace);
      ImGui::DockBuilderSetNodeSize(dock, ImGui::GetMainViewport()->WorkSize);
      ImGuiID left, right, center, bottom, right_bottom;
      ImGui::DockBuilderSplitNode(dock, ImGuiDir_Left, 0.30f, &left, &center);
      ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.28f, &right, &center);
      ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.22f, &bottom, &center);
      ImGui::DockBuilderSplitNode(right, ImGuiDir_Down, 0.45f, &right_bottom, &right);
      ImGui::DockBuilderDockWindow(kDrawings, left);
      ImGui::DockBuilderDockWindow(kViewport, center);
      ImGui::DockBuilderDockWindow(kTraining, center);
      ImGui::DockBuilderDockWindow(kChat, right);
      ImGui::DockBuilderDockWindow(kMemory, right);
      ImGui::DockBuilderDockWindow(kProperties, right_bottom);
      ImGui::DockBuilderDockWindow(kUncertain, right_bottom);
      ImGui::DockBuilderDockWindow(kProgress, bottom);
      ImGui::DockBuilderDockWindow(kLog, bottom);
      ImGui::DockBuilderFinish(dock);
    }
  }

  draw_menu();
  draw_viewport();
  // Layouts saved before this tab existed: put it beside the 3D view the first time.
  if (const ImGuiWindow* view = ImGui::FindWindowByName(kViewport); view && view->DockId) ImGui::SetNextWindowDockID(view->DockId, ImGuiCond_FirstUseEver);
  if (ImGui::Begin(kTraining)) draw_training();
  ImGui::End();
  draw_properties();
  viewer_.draw(
      kDrawings, drawings_, [this](const std::string& id) { detect_grids_async(id); }, detecting_.load(),
      [this](const std::string& sheet, const drawing::Rect& r) {
        // Point at a symbol to teach it: the region goes into the chat box for the user to describe.
        std::string tag = agent::region_tag(sheet, r) + " ";
        std::string cur = chat_input_;
        cur += (cur.empty() || cur.back() == ' ' ? "" : " ") + tag;
        std::snprintf(chat_input_, sizeof chat_input_, "%s", cur.c_str());
        ImGui::SetWindowFocus(kChat);
        log("Region added to the chat box: describe what it is, then Send.");
      });
  draw_chat();
  refresh_agent_cache();
  draw_progress();
  draw_uncertainties();
  draw_memory();
  draw_log();
  capture_drawing();
  draw_mark_editor();
  draw_attachment_viewer();
  draw_new_project();

  ImGui::Render();
  int w, h;
  glfwGetFramebufferSize(window_, &w, &h);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, w, h);
  glClearColor(0.1f, 0.1f, 0.11f, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
  ++frame_count_;
  if (ui_capture_ && frame_count_ > 90 && !detecting_ && !rvt_busy_ && !probing_ && !agent_busy_ && !build_on_start_ && !ask_on_start_ &&
      !resume_on_start_ && !(auto_confirm_ && pending_proposal_) && !attach_on_start_ && !(auto_apply_ && (pending_edit_ || pending_identify_))) {
    std::vector<std::uint8_t> px(std::size_t(w) * h * 4), flipped(px.size());
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadBuffer(GL_BACK);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    const std::size_t row = std::size_t(w) * 4;
    for (int y = 0; y < h; ++y) std::copy_n(&px[std::size_t(h - 1 - y) * row], row, &flipped[std::size_t(y) * row]);
    for (std::size_t i = 3; i < flipped.size(); i += 4) flipped[i] = 255;
    log(write_png(core::to_utf8(*ui_capture_), w, h, flipped) ? "UI captured" : "UI capture failed");
    ui_capture_.reset();
    glfwSetWindowShouldClose(window_, 1);
  }
  glfwSwapBuffers(window_);

  std::string title = std::format("MCC BIM Studio {} - {}{}", version(),
                                  path_ ? path_->filename().string() : std::string("untitled"), dirty_ ? " *" : "");
  glfwSetWindowTitle(window_, title.c_str());
}

void StudioApp::draw_menu() {
  ImGuiIO& io = ImGui::GetIO();
  bool ctrl = io.KeyCtrl;
  auto guarded = [&](auto&& fn) {
    try {
      fn();
    } catch (const std::exception& ex) {
      log(std::string("error: ") + ex.what());
    }
  };
  auto undo = [&] { if (!agent_busy_ && doc_.can_undo()) { doc_.undo(); dirty_ = true; } };
  auto redo = [&] { if (!agent_busy_ && doc_.can_redo()) { doc_.redo(); dirty_ = true; } };
  if (!io.WantTextInput) {
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_Z)) guarded(undo);
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_Y)) guarded(redo);
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup)) delete_selected();
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_N)) guarded([&] { open_new_project_window(); });
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_S)) guarded([&] {
      if (path_) save_project(*path_);
      else if (auto p = file_dialog(true)) save_project(*p);
    });
  }

  if (!ImGui::BeginMainMenuBar()) return;
  if (ImGui::BeginMenu("File")) {
    if (ImGui::MenuItem("New project...", "Ctrl+N")) guarded([&] { open_new_project_window(); });
    if (ImGui::MenuItem("New (empty)")) guarded([&] { new_project(); });
    if (ImGui::MenuItem("Open...")) guarded([&] { if (auto p = file_dialog(false)) open_project(*p); });
    if (ImGui::MenuItem("Save", "Ctrl+S")) guarded([&] {
      if (path_) save_project(*path_);
      else if (auto p = file_dialog(true)) save_project(*p);
    });
    if (ImGui::MenuItem("Save As...")) guarded([&] { if (auto p = file_dialog(true)) save_project(*p); });
    ImGui::Separator();
    if (ImGui::MenuItem("Add drawings...")) guarded([&] { add_drawings(pdf_dialog()); });
    if (ImGui::MenuItem("Export IFC...", nullptr, false, !doc_.in_step())) guarded([&] {
      wchar_t buf[MAX_PATH] = L"";
      std::wstring def = path_ ? fs::path(*path_).replace_extension(".ifc").filename().wstring() : L"model.ifc";
      wcsncpy_s(buf, def.c_str(), _TRUNCATE);
      OPENFILENAMEW ofn{};
      ofn.lStructSize = sizeof ofn;
      ofn.lpstrFilter = L"IFC4 (*.ifc)\0*.ifc\0";
      ofn.lpstrFile = buf;
      ofn.nMaxFile = MAX_PATH;
      ofn.lpstrDefExt = L"ifc";
      ofn.Flags = OFN_NOCHANGEDIR | OFN_OVERWRITEPROMPT;
      if (!GetSaveFileNameW(&ofn)) return;
      exporter::IfcExportOptions o;
      o.project_name = path_ ? core::to_utf8(path_->stem()) : o.project_name;
      o.app_version = std::string(version());
      auto r = exporter::export_ifc_file(doc_, fs::path(buf), o);
      std::string counts;
      for (const auto& [k, v] : r.counts) counts += std::format(" {}={}", k, v);
      log("Exported IFC " + core::to_utf8(fs::path(buf)) + ":" + counts);
      for (const auto& w : r.warnings) log("IFC warning: " + w);
    });
    if (ImGui::MenuItem("Export RVT (Revit 2023)...", nullptr, false, !doc_.in_step() && !rvt_busy_)) guarded([&] {
      wchar_t buf[MAX_PATH] = L"";
      std::wstring def = path_ ? fs::path(*path_).replace_extension(".rvt").filename().wstring() : L"model.rvt";
      wcsncpy_s(buf, def.c_str(), _TRUNCATE);
      OPENFILENAMEW ofn{};
      ofn.lStructSize = sizeof ofn;
      ofn.lpstrFilter = L"Revit project (*.rvt)\0*.rvt\0";
      ofn.lpstrFile = buf;
      ofn.nMaxFile = MAX_PATH;
      ofn.lpstrDefExt = L"rvt";
      ofn.Flags = OFN_NOCHANGEDIR | OFN_OVERWRITEPROMPT;
      if (GetSaveFileNameW(&ofn)) export_rvt_async(fs::path(buf));
    });
    ImGui::Separator();
    if (ImGui::MenuItem("Exit")) glfwSetWindowShouldClose(window_, 1);
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("Edit")) {
    if (ImGui::MenuItem("Undo step", "Ctrl+Z", false, !agent_busy_ && doc_.can_undo())) guarded(undo);
    if (ImGui::MenuItem("Redo step", "Ctrl+Y", false, !agent_busy_ && doc_.can_redo())) guarded(redo);
    if (ImGui::MenuItem("Delete selected", "Del", false, render_opts_.selected && !agent_busy_)) delete_selected();
    ImGui::Separator();
    if (ImGui::MenuItem("Extend grid lines to the full grid", nullptr, false, !agent_busy_)) extend_grid_lines();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Each line then crosses all the others. With grid lines selected, only those.");
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("View")) {
    if (ImGui::MenuItem("Fit to model", "F")) fit_pending_ = true;
    ImGui::MenuItem("Plan view", nullptr, &camera_.plan);
    ImGui::MenuItem("Show grids", nullptr, &render_opts_.show_grids);
    ImGui::Separator();
    if (ImGui::MenuItem("Reset window layout")) reset_layout_ = true, layout_built_ = false;  // rebuilt at the next frame
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("Demo")) {
    if (ImGui::MenuItem("Build sample storey")) guarded([&] {
      model::build_demo_storey(doc_);
      dirty_ = true;
      fit_pending_ = true;
      log("Built demo storey");
    });
    ImGui::EndMenu();
  }
  ImGui::TextDisabled("  |  %zu elements  |  %s%s  |  %s", doc_.size(), mcp_status_.c_str(),
                      pipe_ ? std::format(" ({} client{})", pipe_->client_count(), pipe_->client_count() == 1 ? "" : "s").c_str() : "",
                      probing_ ? "Agent: checking..." : capabilities_ ? capabilities_->summary().c_str() : "Agent: not checked");
  ImGui::EndMainMenuBar();
}

void StudioApp::draw_viewport() {
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  bool open = ImGui::Begin(kViewport);
  ImGui::PopStyleVar();
  if (!open) {
    ImGui::End();
    return;
  }

  // toolbar
  ImGui::SetCursorPos(ImVec2(8, ImGui::GetCursorPosY() + 4));
  std::set<std::pair<double, std::string>> levels;
  for (const auto* e : doc_.elements(Category::Level)) {
    const auto& l = std::get<model::Level>(e->data);
    levels.insert({l.elevation, l.name});
  }
  ImGui::SetNextItemWidth(px(140));
  if (ImGui::BeginCombo("Level", render_opts_.level_filter.empty() ? "All levels" : render_opts_.level_filter.c_str())) {
    if (ImGui::Selectable("All levels", render_opts_.level_filter.empty())) render_opts_.level_filter.clear();
    for (const auto& [_, name] : levels)
      if (ImGui::Selectable(name.c_str(), render_opts_.level_filter == name)) render_opts_.level_filter = name;
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  ImGui::Checkbox("Plan", &camera_.plan);
  ImGui::SameLine();
  if (ImGui::Button("Fit")) fit_pending_ = true;
  flow_line("Elements...");
  draw_category_menu();
  flow_line("Delete");
  delete_button("##view");
  flow_line("Capture view");
  if (ImGui::Button("Capture view")) capture_3d_wanted_ = true;
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Attach this view to the chat message; mark elements on it, then say what to change");
  ImGui::SameLine();
  hint({"orange = Unverified, purple = Assumed, pink = is this what you meant?   |   left-drag orbit, right/middle-drag pan, wheel zoom, click select, Ctrl+click select more, Del delete",
        "orange = Unverified, purple = Assumed", "(?)"});

  ImVec2 avail = ImGui::GetContentRegionAvail();
  int w = std::max(int(avail.x), 1), h = std::max(int(avail.y), 1);
  if (fit_pending_) {
    camera_.fit(renderer_.scene().bounds);
    fit_pending_ = false;
  }
  if (start_view_ && frame_count_ > 5 && !fit_pending_) {
    turn_camera_to(*start_view_);
    start_view_.reset();
  }
  cam_tween_.step(camera_, ImGui::GetTime());
  viewport_target_.resize(w, h);
  viewport_target_.bind();
  renderer_.render(camera_, w, h, render_opts_);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  if (capture_3d_wanted_) {
    capture_3d_wanted_ = false;
    capture_3d(w, h);
  }

  ImVec2 origin = ImGui::GetCursorScreenPos();
  ImGui::Image(ImTextureRef(ImTextureID(std::uintptr_t(viewport_target_.texture()))), ImVec2(float(w), float(h)),
               ImVec2(0, 1), ImVec2(1, 0));
  const bool image_hovered = ImGui::IsItemHovered();

  // grid labels; a click on a bubble, or on a line with no element in front, selects the grid line
  std::optional<model::ElementId> bubble_under_mouse, line_under_mouse;
  if (render_opts_.show_grids) {
    glm::mat4 vp = camera_.projection(float(w) / float(h)) * camera_.view();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const float radius = px(11);
    float nearest = px(5);
    auto on_screen = [&](const auto& p) -> std::optional<ImVec2> {
      const glm::vec4 c = vp * glm::vec4(p.x, p.y, p.z, 1);
      if (c.w <= 0) return std::nullopt;
      return ImVec2(origin.x + (c.x / c.w * 0.5f + 0.5f) * w, origin.y + (1 - (c.y / c.w * 0.5f + 0.5f)) * h);
    };
    dl->PushClipRect(origin, ImVec2(origin.x + w, origin.y + h), true);
    for (const auto& g : renderer_.scene().grids) {
      const bool chosen = g.id == render_opts_.selected || render_opts_.also_selected.contains(g.id);
      const ImU32 colour = chosen ? IM_COL32(50, 215, 255, 255) : IM_COL32(240, 90, 90, 255);
      const auto a = on_screen(g.a), b = on_screen(g.b);
      if (a && b) {
        if (chosen) dl->AddLine(*a, *b, colour, px(2));
        const float dx = b->x - a->x, dy = b->y - a->y, len2 = dx * dx + dy * dy;
        const float t = len2 > 0 ? std::clamp(((mouse.x - a->x) * dx + (mouse.y - a->y) * dy) / len2, 0.0f, 1.0f) : 0.0f;
        if (const float d = std::hypot(mouse.x - a->x - t * dx, mouse.y - a->y - t * dy); d < nearest) nearest = d, line_under_mouse = g.id;
      }
      for (const auto& p : {a, b}) {
        if (!p) continue;
        dl->AddCircleFilled(*p, radius, IM_COL32(40, 40, 45, 220));
        dl->AddCircle(*p, radius, colour);
        const ImVec2 ts = ImGui::CalcTextSize(g.label.c_str());
        dl->AddText(ImVec2(p->x - ts.x / 2, p->y - ts.y / 2), IM_COL32(255, 255, 255, 255), g.label.c_str());
        if (std::hypot(mouse.x - p->x, mouse.y - p->y) <= radius) bubble_under_mouse = g.id;
      }
    }
    dl->PopClipRect();
  }

  // view cube (top-right): click a face/edge/corner to turn the model, drag to orbit, Home
  ViewCubeResult cube = draw_view_cube(camera_, origin, ImVec2(float(w), float(h)));
  if (cube.clicked) turn_camera_to(*cube.clicked);
  if (cube.home) turn_camera_to("home");
  if (cube.drag.x != 0 || cube.drag.y != 0) {
    cam_tween_.active = false;
    camera_.plan = false;
    camera_.orbit(cube.drag.x, cube.drag.y);
  }

  // interaction
  if (image_hovered && !cube.hovered) {
    ImGuiIO& io = ImGui::GetIO();
    if (io.MouseWheel != 0 || ImGui::IsMouseDragging(ImGuiMouseButton_Left) || ImGui::IsMouseDragging(ImGuiMouseButton_Right) ||
        ImGui::IsMouseDragging(ImGuiMouseButton_Middle))
      cam_tween_.active = false;  // the user takes over
    if (io.MouseWheel != 0) camera_.zoom(io.MouseWheel);
    if (ImGui::IsMouseDragging(ImGuiMouseButton_Left)) camera_.orbit(io.MouseDelta.x, io.MouseDelta.y);
    if (ImGui::IsMouseDragging(ImGuiMouseButton_Right) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle))
      camera_.pan(io.MouseDelta.x, io.MouseDelta.y, float(h));
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) && ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0).x == 0 &&
        ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0).y == 0) {
      float nx = (io.MousePos.x - origin.x) / w * 2 - 1, ny = 1 - (io.MousePos.y - origin.y) / h * 2;
      auto hit = bubble_under_mouse ? bubble_under_mouse : renderer_.pick(camera_.ray(nx, ny, float(w) / float(h)), render_opts_);
      if (!hit) hit = line_under_mouse;
      if (!io.KeyCtrl) select(hit ? std::vector{*hit} : std::vector<model::ElementId>{});
      else if (hit) toggle_selected(*hit);
    }
    if (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F)) fit_pending_ = true;
  }
  ImGui::End();
}

std::vector<model::ElementId> StudioApp::selection() const {
  std::vector<model::ElementId> ids;
  if (render_opts_.selected) ids.push_back(render_opts_.selected);
  ids.insert(ids.end(), render_opts_.also_selected.begin(), render_opts_.also_selected.end());
  return ids;
}

void StudioApp::select(const std::vector<model::ElementId>& ids) {
  render_opts_.selected = 0;
  render_opts_.also_selected.clear();
  for (auto id : ids) {
    if (!doc_.find(id) || id == render_opts_.selected) continue;
    if (!render_opts_.selected) render_opts_.selected = id;
    else render_opts_.also_selected.insert(id);
  }
}

void StudioApp::draw_category_menu() {
  if (ImGui::Button("Elements...")) ImGui::OpenPopup("##categories");
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Hide or select all columns, beams, slabs or walls");
  if (!ImGui::BeginPopup("##categories")) return;
  const std::string& level = render_opts_.level_filter;
  ImGui::TextDisabled("%s", level.empty() ? "All levels" : level.c_str());
  for (Category c : {Category::Column, Category::Beam, Category::Slab, Category::Wall}) {
    std::vector<model::ElementId> ids;
    for (const auto* e : doc_.elements(c))
      if (level.empty() || level == level_of(*e)) ids.push_back(e->id);
    ImGui::PushID(model::to_string(c));
    bool shown = !render_opts_.hidden.contains(c);
    if (ImGui::Checkbox(std::format("{} ({})###show", model::to_string(c), ids.size()).c_str(), &shown)) {
      if (shown) render_opts_.hidden.erase(c);
      else render_opts_.hidden.insert(c);
    }
    ImGui::SameLine(px(160));
    ImGui::BeginDisabled(ids.empty());
    if (ImGui::SmallButton("Select all")) {
      select(ids);
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::PopID();
  }
  ImGui::Separator();
  if (ImGui::Button("Select duplicates")) {
    const auto ids = model::duplicates(doc_);
    select(ids);
    log(ids.empty() ? "No two elements stand at the same place." : std::format("{} duplicate element(s) selected: press Delete to remove them.", ids.size()));
    ImGui::CloseCurrentPopup();
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Elements built twice at the same place. The better one of each pair is not selected.");
  ImGui::EndPopup();
}

void StudioApp::toggle_selected(model::ElementId id) {
  std::vector<model::ElementId> ids = selection();
  if (std::erase(ids, id) == 0) ids.insert(ids.begin(), id);  // the latest one is shown in Properties
  select(ids);
}

void StudioApp::delete_button(const char* id) {
  const std::size_t n = selection().size();
  ImGui::PushID(id);
  ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.6f, 0.2f, 0.2f, 1));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.75f, 0.25f, 0.25f, 1));
  ImGui::BeginDisabled(n == 0 || agent_busy_);
  if (ImGui::Button(n > 1 ? std::format("Delete ({})###delete", n).c_str() : "Delete###delete")) delete_selected();
  ImGui::EndDisabled();
  ImGui::PopStyleColor(2);
  ImGui::PopID();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("%s", agent_busy_ ? "The agent is working: press Pause in the Progress panel first."
                            : n == 0   ? "Click an element in the 3D view first (Ctrl+click for more)."
                                       : "Delete the selected elements (Del). Ctrl+Z brings them back.");
}

void StudioApp::delete_selected() {
  const std::vector<model::ElementId> ids = selection();
  if (ids.empty()) return;
  if (agent_busy_) {  // the agent may be changing the same elements
    post_chat("system", "The agent is working: press Pause in the Progress panel, then delete.");
    return;
  }
  try {
    const model::DeleteResult r = model::delete_elements(doc_, ids);
    if (r.deleted) {
      dirty_ = true;
      log(std::format("Deleted {} element(s). Ctrl+Z brings them back.", r.deleted));
    }
    if (!r.errors.empty()) post_chat("system", std::format("{} element(s) could not be deleted: {}", r.errors.size(), r.errors.front()));
  } catch (const std::exception& ex) {
    post_chat("system", std::string("Could not delete: ") + ex.what());
  }
}

void StudioApp::extend_grid_lines() {
  std::vector<model::ElementId> ids;
  for (const auto id : selection())
    if (const auto* e = doc_.find(id); e && e->category() == Category::Grid) ids.push_back(id);
  try {
    doc_.begin_step("extend-grids");
    const auto done = model::extend_grids(doc_, ids);
    doc_.commit_step();
    if (!done.empty()) dirty_ = true;
    log(done.empty() ? "Every grid line already crosses the whole grid" : std::format("Extended {} grid line(s). Ctrl+Z takes it back.", done.size()));
  } catch (const std::exception& ex) {
    if (doc_.in_step()) doc_.rollback_step();
    post_chat("system", std::string("Could not extend the grid lines: ") + ex.what());
  }
}

void StudioApp::draw_properties() {
  if (ImGui::Begin(kProperties)) {
    PropertiesActions act;
    act.locked = agent_busy_;
    act.changed = [this] { dirty_ = true; };
    act.draw_delete = [this] { delete_button("##properties"); };
    act.has_source = [this](const model::Evidence& ev) { return ev.attachment_id != 0 || drawings_.sheets.find(ev.sheet_id) != nullptr; };
    act.show_source = [this](const model::Evidence& ev) {
      if (ev.attachment_id) return view_attachment(ev.attachment_id);
      viewer_.show(ev.sheet_id, ev.bbox);
      ImGui::SetWindowFocus(kDrawings);
    };
    draw_properties_panel(doc_, selection(), properties_, act);
  }
  ImGui::End();
}

void StudioApp::draw_placeholder(const char* title, const char* text) {
  if (ImGui::Begin(title)) ImGui::TextWrapped("%s", text);
  ImGui::End();
}

void StudioApp::draw_log() {
  if (ImGui::Begin(kLog)) {
    for (const auto& line : log_) ImGui::TextUnformatted(line.c_str());
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) ImGui::SetScrollHereY(1.0f);
  }
  ImGui::End();
}

}  // namespace mcc::ui

namespace mcc::ui {

// TEST ONLY (--attach-image / --attach-mark / --attach-message): attach, mark, send, unattended.
void StudioApp::attach_test_step() {
  if (!attach_on_start_ || frame_count_ < 30 || probing_ || agent_busy_) return;
  if (!attach_requested_) {
    attach_requested_ = true;
    if (*attach_on_start_ == "capture") {
      capture_3d_wanted_ = true;  // taken while drawing the 3D view
    } else {
      dropped_.push_back(*attach_on_start_);
    }
    return;
  }
  if (composing_.empty()) {
    if (frame_count_ > 120) {
      log("TEST: nothing was attached");
      attach_on_start_.reset();
    }
    return;
  }
  auto& a = composing_.front().a;
  if (attach_mark_on_start_) {
    auto m = *attach_mark_on_start_;
    if (m[0] <= 1 && m[1] <= 1 && m[2] <= 1 && m[3] <= 1)  // fractions of the image
      m = {m[0] * a.width, m[1] * a.height, m[2] * a.width, m[3] * a.height};
    agent::Mark mk;
    mk.points = {{m[0], m[1]}, {m[2], m[3]}};
    a.marks.push_back(mk);
  }
  attach_on_start_.reset();
  log("TEST: sending the screenshot message unattended");
  send_chat(attach_message_on_start_);
}

}  // namespace mcc::ui

namespace mcc::ui {

void StudioApp::turn_camera_to(const std::string& view) {
  auto dir = core::named_view_direction(view);
  if (!dir) return;
  OrbitCamera from = camera_;
  if (from.plan) {  // the plan view looks straight down: start the turn from there
    from.plan = false;
    from.yaw = glm::radians(-90.0f);
    from.pitch = glm::radians(89.0f);
  }
  OrbitCamera to = from;
  core::view_angles(*dir, to.yaw, to.pitch);
  to.fit(renderer_.scene().bounds);  // keeps the angles; centres the model and frames it
  cam_tween_.start(from, to, ImGui::GetTime());
  camera_ = from;
}

}  // namespace mcc::ui
