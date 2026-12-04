#pragma once
// MCC BIM Studio desktop shell: GLFW window + Dear ImGui docking UI around one Document.
#include <deque>
#include <filesystem>
#include <optional>
#include <string>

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
    std::optional<SnapshotRequest> snapshot;       // render, write PNG and exit (hidden window)
  };

  int run(const Options& opts);

  // Renders the current model offscreen and writes a PNG. Needs the GL context (main thread).
  bool snapshot(const SnapshotRequest& req, std::string* error);

 private:
  bool init_window(bool visible);
  void shutdown();
  void frame();
  void sync_scene();
  void log(std::string msg);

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
};

}  // namespace mcc::ui
