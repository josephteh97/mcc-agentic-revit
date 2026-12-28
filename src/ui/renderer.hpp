#pragma once
// OpenGL 3.3 renderer for SceneGeometry. Requires a current GL context (created by the app).
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "model/geometry.hpp"
#include "ui/camera.hpp"

namespace mcc::ui {

struct RenderOptions {
  std::string level_filter;  // empty = all levels
  model::ElementId selected = 0;
  std::set<model::ElementId> also_selected;  // the rest of a multiple selection (Ctrl+click)
  std::set<model::ElementId> highlighted;  // elements the agent asks the user to confirm
  bool show_grids = true;
  std::set<model::Category> hidden;  // categories not drawn (and not clickable)
};

// Colour + depth framebuffer used both for the viewport panel and for snapshots.
class RenderTarget {
 public:
  RenderTarget() = default;
  RenderTarget(const RenderTarget&) = delete;
  RenderTarget& operator=(const RenderTarget&) = delete;
  ~RenderTarget() { release(); }
  void release();  // frees GL objects; call while the GL context is current
  void resize(int w, int h);
  void bind() const;
  unsigned texture() const { return color_; }
  int width() const { return w_; }
  int height() const { return h_; }
  std::vector<std::uint8_t> read_rgba() const;  // top row first

 private:
  unsigned fbo_ = 0, color_ = 0, depth_ = 0;
  int w_ = 0, h_ = 0;
};

class Renderer {
 public:
  bool init(std::string* error);
  void shutdown();
  void upload(const model::SceneGeometry& scene);
  void render(const OrbitCamera& cam, int w, int h, const RenderOptions& opts) const;
  bool visible(const model::ElementMesh& m, const RenderOptions& opts) const;
  // Element-id buffer of the same view (top row first, 0 = nothing): draws into the bound framebuffer.
  std::vector<std::uint32_t> render_ids(const OrbitCamera& cam, int w, int h, const RenderOptions& opts) const;
  // Nearest visible element hit by the ray, if any.
  std::optional<model::ElementId> pick(const Ray& ray, const RenderOptions& opts) const;
  const model::SceneGeometry& scene() const { return scene_; }

 private:
  struct Range {
    std::int32_t base_vertex;
    std::uint32_t first_index, count;
  };
  unsigned program_ = 0, vao_ = 0, vbo_ = 0, ebo_ = 0;
  unsigned line_vao_ = 0, line_vbo_ = 0;
  int u_mvp_ = -1, u_color_ = -1, u_light_ = -1, u_flat_ = -1;
  std::vector<Range> ranges_;
  std::size_t line_vertex_count_ = 0;
  model::SceneGeometry scene_;
};

// Encodes RGBA pixels (top row first) as PNG bytes.
std::string encode_png(int w, int h, const std::vector<std::uint8_t>& rgba);
// Writes RGBA pixels (top row first) to a PNG file.
bool write_png(const std::string& path, int w, int h, const std::vector<std::uint8_t>& rgba);

}  // namespace mcc::ui
