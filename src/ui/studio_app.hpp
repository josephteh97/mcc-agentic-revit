#pragma once
// MCC BIM Studio desktop shell: GLFW window + Dear ImGui docking UI around one Document.
#include <deque>
#include <map>
#include <filesystem>
#include <optional>
#include <string>

#include <atomic>
#include <memory>
#include <thread>
#include <vector>

#include "agent/job_store.hpp"
#include "agent/job_tools.hpp"
#include "agent/memory_store.hpp"
#include "agent/memory_tools.hpp"
#include "agent/teaching.hpp"
#include "agent/probe.hpp"
#include "agent/screenshot_edit.hpp"
#include "agent/vlm_client.hpp"
#include "core/config.hpp"
#include "mcp/drawing_tools.hpp"
#include "ui/drawing_viewer.hpp"

#include "mcp/dispatcher.hpp"
#include "mcp/pipe_server.hpp"
#include "mcp/rvt_tools.hpp"
#include "mcp/server.hpp"
#include "model/document.hpp"
#include "ui/camera.hpp"
#include "ui/properties_panel.hpp"
#include "ui/renderer.hpp"
#include "ui/training_panel.hpp"
#include "ui/view_cube.hpp"

struct GLFWwindow;

namespace mcc::ui {

struct SnapshotRequest {
  std::filesystem::path output;
  std::string level;  // empty = all
  bool plan = false;
  std::string view;  // view cube name; empty = the default 3D view
  int width = 1600, height = 1000;
};

// Windows file pickers (studio_app.cpp): a .mccbim to open or save, and PDF drawings (several at once).
std::optional<std::filesystem::path> file_dialog(bool save);
std::vector<std::filesystem::path> pdf_dialog();

class StudioApp {
 public:
  struct Options {
    std::optional<std::filesystem::path> project;  // open on start
    bool demo = false;                             // build the demo storey on start
    std::vector<std::filesystem::path> drawings;   // PDFs to attach on start
    bool detect_grids = false;                     // run grid detection on the first attached sheet
    std::optional<std::filesystem::path> ui_capture;  // save the app window to PNG once idle, then exit
    std::optional<SnapshotRequest> snapshot;       // render, write PNG and exit (hidden window)
    std::wstring pipe_name = mcp::kDefaultPipeName;  // MCP named pipe
    bool probe_agent = true;                       // run the VLM capability probe on start
    bool new_project_window = false;               // show the New Project window on start
    std::optional<std::string> model_override;     // VLM model id instead of config/studio.json
    bool build = false;                            // start a build job once the model check is done
    std::optional<std::string> ask;                // send this chat question once the model check is done
    bool confirm_teaching = false;                 // TEST ONLY: confirm the first teaching proposal unattended
    bool resume = false;                           // resume the project's build job once idle
    std::optional<std::filesystem::path> memory_dir;  // memory store folder instead of config paths.memory_dir
    std::optional<std::filesystem::path> save_as;  // project path for the session (created if missing)
    std::optional<std::filesystem::path> export_rvt;  // convert to this .rvt through Revit 2023 once started
    // TEST ONLY: on start, attach this image (PNG/JPG) or "capture" (the 3D view) with one rectangle mark
    // (x0,y0,x1,y1 in image pixels, optional) and send the message; --apply-edit presses Apply.
    std::optional<std::string> attach_image;
    std::optional<std::array<float, 4>> attach_mark;
    std::optional<std::string> attach_message;
    bool apply_edit = false;
    std::optional<std::string> start_view;  // turn the 3D view to this view cube name once started
  };

  int run(const Options& opts);

  // Renders the current model offscreen and writes a PNG. Needs the GL context (main thread).
  bool snapshot(const SnapshotRequest& req, std::string* error);
  // Same, returning PNG bytes.
  std::optional<std::string> render_png(const SnapshotRequest& req, std::string* error);

 private:
  bool init_window(bool visible);
  void shutdown();
  void frame();
  void sync_scene();
  void log(std::string msg);
  void start_mcp(const std::wstring& pipe_name);
  void add_drawings(const std::vector<std::filesystem::path>& files);
  void check_missing_drawings();
  std::string missing_drawings_said_;  // the last message about them, so it is not repeated
  void detect_grids_async(const std::string& sheet_id);
  void probe_agent_async();
  void export_rvt_async(const std::filesystem::path& rvt);
  void record_rvt_mismatch(const std::vector<std::string>& flags, const nlohmann::json& result);  // any thread

  // agent work (agent_panels.cpp)
  void open_job_store();
  void start_build(bool resume);
  bool ask_to_delete_grids(const std::string& text);
  void send_chat(const std::string& text);
  void post_chat(const std::string& role, const std::string& text);  // UI thread
  void post_chat_async(const std::string& role, const std::string& text);  // worker threads
  void refresh_agent_cache(bool force = false);
  void draw_chat();
  int context_window() const;  // tokens; 0 = unknown
  int compact_threshold() const;
  void draw_context_meter(int used, const char* what);
  void compact_chat();
  void draw_progress();
  void draw_uncertainties();

  // learn-and-do (agent_panels.cpp / memory_panel.cpp)
  std::vector<float> embed_text(const std::string& text);  // empty when no embedding model; any thread
  void confirm_proposal();
  void cannot_answer(const agent::Uncertainty& u);  // keep the best guess as Assumed
  void draw_memory();
  // visual training (training_app.cpp)
  std::unique_ptr<agent::VisualStore> visual_;
  TrainingState training_;
  void draw_training();
  // Runs on the agent thread; `work` returns what to do on the UI thread afterwards.
  void train_async(const std::string& doing, std::function<std::function<void()>(const agent::VlmClient&)> work);
  void release_memory_thumbs();
  std::string project_name() const;

  // panels
  void draw_menu();
  void draw_dock_layout();
  void draw_viewport();
  void draw_properties();
  void select(const std::vector<model::ElementId>& ids);  // replaces the selection; ids that are gone are skipped
  void draw_category_menu();                              // show/hide and select all, per category
  void toggle_selected(model::ElementId id);              // Ctrl+click
  std::vector<model::ElementId> selection() const;
  void delete_button(const char* id);                     // disabled while the agent works
  void delete_selected();
  void extend_grid_lines();                                 // one undoable step
  void draw_placeholder(const char* title, const char* text);
  void draw_log();

  // file
  void new_project();
  void open_project(const std::filesystem::path& p);
  void save_project(const std::filesystem::path& p);

  GLFWwindow* window_ = nullptr;
  model::Document doc_;
  std::optional<std::filesystem::path> path_;
  bool dirty_ = false;
  Renderer renderer_;
  RenderTarget viewport_target_;
  OrbitCamera camera_;
  std::optional<std::string> start_view_;
  CameraTween cam_tween_;  // view cube: smooth turn to the clicked view
  void turn_camera_to(const std::string& view);  // named cube view or "home"
  RenderOptions render_opts_;
  std::uint64_t uploaded_revision_ = ~0ull;
  bool fit_pending_ = true;
  PropertiesState properties_;
  bool reset_layout_ = false;  // View > Reset window layout
  bool layout_built_ = false;
  std::deque<std::string> log_;

  mcp::Dispatcher dispatcher_;
  std::unique_ptr<mcp::McpServer> mcp_;
  std::unique_ptr<mcp::PipeServer> pipe_;
  std::string mcp_status_ = "MCP: off";

  core::Config config_;
  mcp::DrawingContext drawings_;
  DrawingViewer viewer_;
  std::thread detect_thread_;
  std::atomic<bool> detecting_{false};
  mcp::RvtToolContext rvt_ctx_;
  std::thread rvt_thread_;
  std::atomic<bool> rvt_busy_{false};
  std::atomic<bool> rvt_cancel_{false};
  std::optional<std::filesystem::path> ui_capture_;
  int frame_count_ = 0;

  // agent (VLM) status
  agent::VlmConfig vlm_cfg_;
  std::thread probe_thread_;
  std::atomic<bool> probing_{false};
  std::optional<agent::CapabilityReport> capabilities_;  // written on the UI thread only

  // agent jobs and chat
  agent::JobToolContext job_ctx_;
  std::unique_ptr<agent::JobStore> jobs_;  // opens with the project file
  std::thread agent_thread_;
  std::atomic<bool> agent_busy_{false};
  std::atomic<bool> pause_{false};
  std::int64_t current_job_ = 0;
  struct ChatLine {
    std::string role;  // you | agent | tool | system
    std::string text;
  };
  std::vector<ChatLine> chat_;
  bool chat_scroll_ = false;
  char chat_input_[4096] = "";
  std::vector<agent::ChatMessage> qa_history_;  // touched only by the agent worker (agent_busy_ guards it)
  std::atomic<int> chat_context_{0}, build_context_{0};  // context tokens in use (0 = not known yet)
  std::vector<agent::WorkItem> items_cache_;
  std::vector<agent::Uncertainty> open_cache_;
  double cache_time_ = -1;
  bool build_on_start_ = false;

  // New Project window (new_project_panel.cpp): drawings, name, folder, model, build now
  struct NewProjectForm {
    bool open = false;
    char name[128] = "";
    char folder[1024] = "";
    char model[256] = "";
    std::vector<std::filesystem::path> drawings;
    bool build_now = true;
    std::string error;
  };
  NewProjectForm np_;
  bool reprobe_ = false;  // check the model again once the running check ends (the model was changed)
  void open_new_project_window();
  void draw_new_project();
  void create_new_project();
  std::optional<std::string> ask_on_start_;
  bool auto_confirm_ = false;
  bool resume_on_start_ = false;

  // learn-and-do
  std::unique_ptr<agent::MemoryStore> memory_;
  agent::MemoryToolContext mem_ctx_;
  std::optional<agent::TeachingProposal> pending_proposal_;  // waiting for Confirm / Edit / Reject (UI thread)
  bool revising_ = false;                                    // the next chat message corrects the proposal
  std::atomic<bool> embed_disabled_{false};                  // embedding model unavailable: stop trying
  std::int64_t answering_id_ = 0;                            // uncertainty being answered in its panel
  char answer_buf_[2048] = "";
  int memory_tab_ = 0;
  char memory_filter_[128] = "";
  std::int64_t editing_lesson_ = 0, editing_entry_ = 0;
  char edit_buf_[2048] = "", edit_buf2_[512] = "", edit_buf3_[512] = "";
  std::map<std::int64_t, unsigned> memory_thumbs_;  // entry id -> GL texture
  double memory_cache_time_ = -1;
  std::vector<agent::Lesson> lessons_cache_;
  std::vector<agent::DictEntry> entries_cache_;
  std::vector<agent::TeachingSummary> summaries_cache_;

  // screenshot-guided edits (screenshot_panel.cpp)
  struct Composing {
    agent::Attachment a;
    unsigned tex = 0;  // thumbnail texture
  };
  std::vector<Composing> composing_;  // attached to the message being written
  int marking_ = -1;                  // composing_ index open in the mark editor
  int mark_tool_ = 0;                 // 0 rectangle, 1 freehand ring
  std::vector<std::array<float, 2>> mark_points_;  // the mark being drawn (image pixels)
  bool capture_3d_wanted_ = false;
  std::vector<std::string> dropped_;  // files dropped on the window (UTF-8), handled next frame
  std::map<std::int64_t, agent::Attachment> attachments_;  // sent screenshots; saved with the project
  std::int64_t next_attachment_id_ = 1;
  std::optional<agent::EditProposal> pending_edit_;  // waiting for Apply / Cancel (UI thread)
  std::int64_t pending_edit_attachment_ = 0;
  std::string chat_note_;  // what became of the last card; told to the agent with the next question
  struct Identify {
    agent::Attachment a;
    std::vector<model::ElementId> ids;
  };
  std::optional<Identify> pending_identify_;  // external screenshot: "is this what you meant?"
  std::int64_t viewing_attachment_ = 0;
  unsigned viewing_tex_ = 0;
  bool auto_apply_ = false;  // TEST ONLY (--apply-edit): presses Apply on the first edit proposal (and Yes)
  std::optional<std::string> attach_on_start_;           // TEST ONLY: image path or "capture"
  std::optional<std::array<float, 4>> attach_mark_on_start_;
  std::string attach_message_on_start_;
  bool attach_requested_ = false;
  void attach_test_step();

  void capture_3d(int w, int h);
  void capture_drawing();
  void attach(agent::Attachment a);
  void handle_drops();
  void paste_image();
  void draw_attachments_bar();
  void draw_mark_editor();
  void draw_attachment_viewer();
  void view_attachment(std::int64_t id);
  void send_screenshot_message(const std::string& text);
  void draft_edit(agent::Attachment a, std::vector<model::ElementId> ids, const std::string& text);
  void confirm_identified(bool yes);
  void apply_pending_edit();
  void cancel_pending_edit();
  void release_attachment_textures();
  std::int64_t store_attachment(agent::Attachment& a);  // assigns the id, keeps it, writes it if the project is saved
};

}  // namespace mcc::ui
