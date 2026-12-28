#include "core/utf8.hpp"
#include "ui/renderer.hpp"

#include <glad/glad.h>

#include <algorithm>
#include <limits>

#include <glm/gtc/type_ptr.hpp>

#include "drawing/image.hpp"

namespace mcc::ui {

using model::Category;

namespace {

const char* kVertex = R"(#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
uniform mat4 uMVP;
out vec3 vNormal;
void main() { vNormal = aNormal; gl_Position = uMVP * vec4(aPos, 1.0); })";

const char* kFragment = R"(#version 330 core
in vec3 vNormal;
uniform vec4 uColor;
uniform vec3 uLight;
uniform int uFlat;
out vec4 oColor;
void main() {
  if (uFlat != 0) { oColor = uColor; return; }
  float d = abs(dot(normalize(vNormal), normalize(uLight)));
  oColor = vec4(uColor.rgb * (0.40 + 0.60 * d), uColor.a);
})";

unsigned compile(unsigned type, const char* src, std::string* err) {
  unsigned s = glCreateShader(type);
  glShaderSource(s, 1, &src, nullptr);
  glCompileShader(s);
  int ok = 0;
  glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char log[1024];
    glGetShaderInfoLog(s, sizeof log, nullptr, log);
    if (err) *err = log;
    glDeleteShader(s);
    return 0;
  }
  return s;
}

glm::vec4 base_color(Category c) {
  switch (c) {
    case Category::Column: return {0.55f, 0.62f, 0.72f, 1};
    case Category::Beam: return {0.78f, 0.70f, 0.55f, 1};
    case Category::Slab: return {0.80f, 0.80f, 0.78f, 1};
    case Category::Wall: return {0.72f, 0.66f, 0.60f, 1};
    default: return {0.7f, 0.7f, 0.7f, 1};
  }
}

bool ray_aabb(const Ray& r, const model::Aabb& b, float& t_hit) {
  float t0 = 0, t1 = std::numeric_limits<float>::max();
  const float o[3] = {r.origin.x, r.origin.y, r.origin.z}, d[3] = {r.dir.x, r.dir.y, r.dir.z};
  const float lo[3] = {b.min.x, b.min.y, b.min.z}, hi[3] = {b.max.x, b.max.y, b.max.z};
  for (int i = 0; i < 3; ++i) {
    if (std::abs(d[i]) < 1e-9f) {
      if (o[i] < lo[i] || o[i] > hi[i]) return false;
      continue;
    }
    float a = (lo[i] - o[i]) / d[i], c = (hi[i] - o[i]) / d[i];
    if (a > c) std::swap(a, c);
    t0 = std::max(t0, a);
    t1 = std::min(t1, c);
    if (t0 > t1) return false;
  }
  t_hit = t0;
  return true;
}

}  // namespace

// ---------------- RenderTarget ----------------

void RenderTarget::release() {
  if (fbo_) glDeleteFramebuffers(1, &fbo_);
  if (color_) glDeleteTextures(1, &color_);
  if (depth_) glDeleteRenderbuffers(1, &depth_);
  fbo_ = color_ = depth_ = 0;
  w_ = h_ = 0;
}

void RenderTarget::resize(int w, int h) {
  w = std::max(w, 1);
  h = std::max(h, 1);
  if (w == w_ && h == h_ && fbo_) return;
  w_ = w;
  h_ = h;
  if (!fbo_) {
    glGenFramebuffers(1, &fbo_);
    glGenTextures(1, &color_);
    glGenRenderbuffers(1, &depth_);
  }
  glBindTexture(GL_TEXTURE_2D, color_);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glBindRenderbuffer(GL_RENDERBUFFER, depth_);
  glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color_, 0);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth_);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void RenderTarget::bind() const {
  glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
  glViewport(0, 0, w_, h_);
}

std::vector<std::uint8_t> RenderTarget::read_rgba() const {
  std::vector<std::uint8_t> px(std::size_t(w_) * h_ * 4), out(px.size());
  glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadPixels(0, 0, w_, h_, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  const std::size_t row = std::size_t(w_) * 4;
  for (int y = 0; y < h_; ++y) std::copy_n(&px[std::size_t(h_ - 1 - y) * row], row, &out[std::size_t(y) * row]);
  return out;
}

// ---------------- Renderer ----------------

bool Renderer::init(std::string* error) {
  unsigned vs = compile(GL_VERTEX_SHADER, kVertex, error);
  unsigned fs = compile(GL_FRAGMENT_SHADER, kFragment, error);
  if (!vs || !fs) return false;
  program_ = glCreateProgram();
  glAttachShader(program_, vs);
  glAttachShader(program_, fs);
  glLinkProgram(program_);
  glDeleteShader(vs);
  glDeleteShader(fs);
  int ok = 0;
  glGetProgramiv(program_, GL_LINK_STATUS, &ok);
  if (!ok) {
    if (error) *error = "shader link failed";
    return false;
  }
  u_mvp_ = glGetUniformLocation(program_, "uMVP");
  u_color_ = glGetUniformLocation(program_, "uColor");
  u_light_ = glGetUniformLocation(program_, "uLight");
  u_flat_ = glGetUniformLocation(program_, "uFlat");

  glGenVertexArrays(1, &vao_);
  glGenBuffers(1, &vbo_);
  glGenBuffers(1, &ebo_);
  glBindVertexArray(vao_);
  glBindBuffer(GL_ARRAY_BUFFER, vbo_);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo_);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(model::Vertex), (void*)0);
  glEnableVertexAttribArray(1);
  glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(model::Vertex), (void*)sizeof(model::Vec3f));

  glGenVertexArrays(1, &line_vao_);
  glGenBuffers(1, &line_vbo_);
  glBindVertexArray(line_vao_);
  glBindBuffer(GL_ARRAY_BUFFER, line_vbo_);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(model::Vertex), (void*)0);
  glEnableVertexAttribArray(1);
  glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(model::Vertex), (void*)sizeof(model::Vec3f));
  glBindVertexArray(0);
  return true;
}

void Renderer::shutdown() {
  if (program_) glDeleteProgram(program_);
  unsigned bufs[] = {vbo_, ebo_, line_vbo_};
  glDeleteBuffers(3, bufs);
  unsigned vaos[] = {vao_, line_vao_};
  glDeleteVertexArrays(2, vaos);
  program_ = 0;
}

void Renderer::upload(const model::SceneGeometry& scene) {
  scene_ = scene;
  std::vector<model::Vertex> verts;
  std::vector<std::uint32_t> idx;
  ranges_.clear();
  for (const auto& m : scene_.meshes) {
    ranges_.push_back({std::int32_t(verts.size()), std::uint32_t(idx.size()), std::uint32_t(m.indices.size())});
    verts.insert(verts.end(), m.vertices.begin(), m.vertices.end());
    idx.insert(idx.end(), m.indices.begin(), m.indices.end());
  }
  glBindVertexArray(vao_);
  glBindBuffer(GL_ARRAY_BUFFER, vbo_);
  glBufferData(GL_ARRAY_BUFFER, verts.size() * sizeof(model::Vertex), verts.data(), GL_STATIC_DRAW);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo_);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, idx.size() * sizeof(std::uint32_t), idx.data(), GL_STATIC_DRAW);

  std::vector<model::Vertex> lines;
  for (const auto& g : scene_.grids) {
    lines.push_back({g.a, {0, 0, 1}});
    lines.push_back({g.b, {0, 0, 1}});
  }
  line_vertex_count_ = lines.size();
  glBindVertexArray(line_vao_);
  glBindBuffer(GL_ARRAY_BUFFER, line_vbo_);
  glBufferData(GL_ARRAY_BUFFER, lines.size() * sizeof(model::Vertex), lines.data(), GL_STATIC_DRAW);
  glBindVertexArray(0);
}

bool Renderer::visible(const model::ElementMesh& m, const RenderOptions& opts) const {
  return !opts.hidden.contains(m.category) && (opts.level_filter.empty() || m.level == opts.level_filter);
}

void Renderer::render(const OrbitCamera& cam, int w, int h, const RenderOptions& opts) const {
  glViewport(0, 0, w, h);
  glClearColor(0.16f, 0.17f, 0.19f, 1);
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
  glEnable(GL_DEPTH_TEST);
  glDisable(GL_CULL_FACE);
  glEnable(GL_BLEND);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

  glm::mat4 mvp = cam.projection(float(w) / float(std::max(h, 1))) * cam.view();
  glUseProgram(program_);
  glUniformMatrix4fv(u_mvp_, 1, GL_FALSE, glm::value_ptr(mvp));
  glm::vec3 light = cam.plan ? glm::vec3(0.3f, 0.5f, 1.0f) : glm::normalize(cam.eye() - cam.target) + glm::vec3(0.2f, 0.1f, 0.6f);
  glUniform3fv(u_light_, 1, glm::value_ptr(light));
  glUniform1i(u_flat_, 0);

  glBindVertexArray(vao_);
  for (std::size_t i = 0; i < scene_.meshes.size(); ++i) {
    const auto& m = scene_.meshes[i];
    if (!visible(m, opts)) continue;
    glm::vec4 c = base_color(m.category);
    if (m.status == model::Status::Unverified) c = glm::mix(c, glm::vec4(1.0f, 0.55f, 0.1f, 1), 0.7f);  // orange: waiting for an answer
    if (m.status == model::Status::Assumed) c = glm::mix(c, glm::vec4(0.6f, 0.35f, 1.0f, 1), 0.75f);   // purple: nobody could confirm
    if (opts.highlighted.contains(m.id)) c = {1.0f, 0.25f, 0.85f, 1};  // "is this what you meant?"
    if (m.id == opts.selected || opts.also_selected.contains(m.id)) c = {0.2f, 0.85f, 1.0f, 1};
    glUniform4fv(u_color_, 1, glm::value_ptr(c));
    // Slab tops coincide with beam tops at the level; push slabs back so beams win the depth test.
    const bool offset = m.category == Category::Slab;
    if (offset) {
      glEnable(GL_POLYGON_OFFSET_FILL);
      glPolygonOffset(2.0f, 2.0f);
    }
    const auto& r = ranges_[i];
    glDrawElementsBaseVertex(GL_TRIANGLES, GLsizei(r.count), GL_UNSIGNED_INT,
                             (void*)(std::uintptr_t(r.first_index) * sizeof(std::uint32_t)), r.base_vertex);
    if (offset) glDisable(GL_POLYGON_OFFSET_FILL);
  }

  if (opts.show_grids && line_vertex_count_) {
    glm::vec4 c{0.95f, 0.35f, 0.35f, 0.9f};
    glUniform4fv(u_color_, 1, glm::value_ptr(c));
    glBindVertexArray(line_vao_);
    glDrawArrays(GL_LINES, 0, GLsizei(line_vertex_count_));
  }
  glBindVertexArray(0);
}

std::vector<std::uint32_t> Renderer::render_ids(const OrbitCamera& cam, int w, int h, const RenderOptions& opts) const {
  // Same camera and depth test as render(), each element in a flat colour that encodes its id
  // (24 bits in RGB); background and grid lines are 0. Read back from the bound framebuffer.
  glViewport(0, 0, w, h);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
  glEnable(GL_DEPTH_TEST);
  glDisable(GL_CULL_FACE);
  glDisable(GL_BLEND);
  glm::mat4 mvp = cam.projection(float(w) / float(std::max(h, 1))) * cam.view();
  glUseProgram(program_);
  glUniformMatrix4fv(u_mvp_, 1, GL_FALSE, glm::value_ptr(mvp));
  glUniform1i(u_flat_, 1);
  glBindVertexArray(vao_);
  for (std::size_t i = 0; i < scene_.meshes.size(); ++i) {
    const auto& m = scene_.meshes[i];
    if (!visible(m, opts)) continue;
    const auto id = std::uint32_t(m.id);
    glm::vec4 c{float(id & 0xFF) / 255.f, float((id >> 8) & 0xFF) / 255.f, float((id >> 16) & 0xFF) / 255.f, 1};
    glUniform4fv(u_color_, 1, glm::value_ptr(c));
    const bool offset = m.category == Category::Slab;
    if (offset) {
      glEnable(GL_POLYGON_OFFSET_FILL);
      glPolygonOffset(2.0f, 2.0f);
    }
    const auto& r = ranges_[i];
    glDrawElementsBaseVertex(GL_TRIANGLES, GLsizei(r.count), GL_UNSIGNED_INT,
                             (void*)(std::uintptr_t(r.first_index) * sizeof(std::uint32_t)), r.base_vertex);
    if (offset) glDisable(GL_POLYGON_OFFSET_FILL);
  }
  glBindVertexArray(0);
  glUniform1i(u_flat_, 0);
  glEnable(GL_BLEND);

  std::vector<std::uint8_t> px(std::size_t(w) * h * 4);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
  std::vector<std::uint32_t> ids(std::size_t(w) * h);
  for (int y = 0; y < h; ++y)  // GL rows are bottom-up; ids are top row first like the colour image
    for (int x = 0; x < w; ++x) {
      const auto* p = &px[(std::size_t(h - 1 - y) * w + x) * 4];
      ids[std::size_t(y) * w + x] = std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16);
    }
  return ids;
}

std::optional<model::ElementId> Renderer::pick(const Ray& ray, const RenderOptions& opts) const {
  std::optional<model::ElementId> best;
  float best_t = std::numeric_limits<float>::max();
  for (const auto& m : scene_.meshes) {
    if (!visible(m, opts)) continue;
    float t;
    if (ray_aabb(ray, m.bounds, t) && t < best_t) {
      best_t = t;
      best = m.id;
    }
  }
  return best;
}

std::string encode_png(int w, int h, const std::vector<std::uint8_t>& rgba) {
  return drawing::encode_png({w, h, rgba});
}

bool write_png(const std::string& path, int w, int h, const std::vector<std::uint8_t>& rgba) {
  return drawing::write_png(core::from_utf8(path), {w, h, rgba});
}

}  // namespace mcc::ui
