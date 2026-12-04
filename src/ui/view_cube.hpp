#pragma once
// Revit-style view cube drawn over the 3D viewport's top-right corner (design D13).
#include <imgui.h>

#include <optional>
#include <string>

#include "ui/camera.hpp"

namespace mcc::ui {

struct ViewCubeResult {
  bool hovered = false;                    // the mouse is over the cube, its compass or Home (the viewport ignores it)
  std::optional<std::string> clicked;      // a face/edge/corner view name ("front", "top-front-left", ...)
  bool home = false;                       // Home pressed
  ImVec2 drag{0, 0};                       // mouse drag on the cube this frame (orbit)
};

// Draws the cube for the camera's current orientation inside the viewport rectangle and handles clicks.
// Call after the viewport image, inside the viewport window.
ViewCubeResult draw_view_cube(const OrbitCamera& cam, ImVec2 vp_min, ImVec2 vp_size);

// Smooth camera turn towards a target orientation (and target/distance), eased over `duration` seconds.
struct CameraTween {
  bool active = false;
  OrbitCamera from, to;
  double t0 = 0, duration = 0.35;

  void start(const OrbitCamera& current, const OrbitCamera& target, double now);
  // Writes the in-between camera; returns false once finished (and writes the target).
  bool step(OrbitCamera& cam, double now);
};

}  // namespace mcc::ui
