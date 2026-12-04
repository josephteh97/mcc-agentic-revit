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
#include "ui/renderer.hpp"

struct GLFWwindow;

namespace mcc::ui {

struct SnapshotRequest {
  std::filesystem::path output;
  std::string level;  // empty = all
  bool plan = false;
  int width = 1600, height = 1000;
};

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
    std::optional<std::string> model_override;     // VLM model id instead of config/studio.json
    bool build = false;                            // start a build job once the model check is done
    std::optional<std::string> ask;                // send this chat question once the model check is done
    bool confirm_teaching = false;                 // TEST ONLY: confirm the first teaching proposal unattended
    bool resume = false;                           // resume the project's build job once idle
    std::optional<std::filesystem::path> memory_dir;  // memory store folder instead of config paths.memory_dir
    std::optional<std::filesystem::path> save_as;  // project path for the session (created if missing)
    std::optional<std::filesystem::path> export_rvt;  // convert to this .rvt through Revit 2023 once started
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
  void detect_grids_async(const std::string& sheet_id);
  void probe_agent_async();
  void export_rvt_async(const std::filesystem::path& rvt);
  void record_rvt_mismatch(const std::vector<std::string>& flags, const nlohmann::json& result);  // any thread

  // agent work (agent_panels.cpp)
  void open_job_store();
  void start_build(bool resume);
  void send_chat(const std::string& text);
  void post_chat(const std::string& role, const std::string& text);  // UI thread
  void post_chat_async(const std::string& role, const std::string& text);  // worker threads
  void refresh_agent_cache(bool force = false);
  void draw_chat();
  void draw_progress();
  void draw_uncertainties();

  // learn-and-do (agent_panels.cpp / memory_panel.cpp)
  std::vector<float> embed_text(const std::string& text);  // empty when no embedding model; any thread
  void confirm_proposal();
  void draw_memory();
  void release_memory_thumbs();
  std::string project_name() const;

  // panels
  void draw_menu();
  void draw_dock_layout();
  void draw_viewport();
  void draw_properties();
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
  RenderOptions render_opts_;
  std::uint64_t uploaded_revision_ = ~0ull;
  bool fit_pending_ = true;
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
  std::vector<agent::WorkItem> items_cache_;
  std::vector<agent::Uncertainty> open_cache_;
  double cache_time_ = -1;
  bool build_on_start_ = false;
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
};

}  // namespace mcc::ui
