#pragma once
// Orbit camera, Z up, millimetre world units.
#include <algorithm>
#include <cmath>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "model/geometry.hpp"

namespace mcc::ui {

struct Ray {
  glm::vec3 origin, dir;
};

struct OrbitCamera {
  glm::vec3 target{0, 0, 0};
  float yaw = glm::radians(-60.0f);
  float pitch = glm::radians(30.0f);
  float distance = 50000.0f;
  bool plan = false;  // top-down orthographic

  glm::vec3 eye() const {
    if (plan) return target + glm::vec3(0, 0, distance);
    return target + distance * glm::vec3(std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), std::sin(pitch));
  }
  glm::mat4 view() const {
    return glm::lookAt(eye(), target, plan ? glm::vec3(0, 1, 0) : glm::vec3(0, 0, 1));
  }
  glm::mat4 projection(float aspect) const {
    float near_ = distance * 0.01f, far_ = distance * 100.0f;
    if (plan) {
      float h = distance * 0.5f, w = h * aspect;
      return glm::ortho(-w, w, -h, h, near_, far_);
    }
    return glm::perspective(glm::radians(45.0f), aspect, near_, far_);
  }

  void fit(const model::Aabb& b) {
    if (!b.valid()) return;
    target = {(b.min.x + b.max.x) / 2, (b.min.y + b.max.y) / 2, (b.min.z + b.max.z) / 2};
    glm::vec3 ext{b.max.x - b.min.x, b.max.y - b.min.y, b.max.z - b.min.z};
    distance = std::max(glm::length(ext) * 1.2f, 1000.0f);
  }
  void orbit(float dx, float dy) {
    if (plan) return;
    yaw -= dx * 0.008f;
    pitch = std::clamp(pitch + dy * 0.008f, glm::radians(-89.0f), glm::radians(89.0f));
  }
  void pan(float dx, float dy, float viewport_h) {
    glm::mat4 v = view();
    glm::vec3 right{v[0][0], v[1][0], v[2][0]}, up{v[0][1], v[1][1], v[2][1]};
    float scale = distance / std::max(viewport_h, 1.0f);
    target += (-dx * right + dy * up) * scale;
  }
  void zoom(float wheel) { distance = std::max(distance * std::pow(0.88f, wheel), 500.0f); }

  // Ray through a point in normalised device coordinates (-1..1).
  Ray ray(float ndc_x, float ndc_y, float aspect) const {
    glm::mat4 inv = glm::inverse(projection(aspect) * view());
    glm::vec4 a = inv * glm::vec4(ndc_x, ndc_y, -1, 1), b = inv * glm::vec4(ndc_x, ndc_y, 1, 1);
    glm::vec3 p0 = glm::vec3(a) / a.w, p1 = glm::vec3(b) / b.w;
    return {p0, glm::normalize(p1 - p0)};
  }
};

}  // namespace mcc::ui
