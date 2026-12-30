#include "ui/view_cube.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

#include <glm/glm.hpp>

#include "core/named_view.hpp"
#include "ui/theme.hpp"

namespace mcc::ui {

namespace {

struct Face {
  glm::vec3 n, a, b;  // outward normal; a = right and b = up as seen from outside
  const char* label;
};

// Front looks north (from -Y), so the Front face is the -Y side; north (+Y) is Back.
const Face kFaces[6] = {
    {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}, "FRONT"},  {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, "RIGHT"},
    {{0, 1, 0}, {-1, 0, 0}, {0, 0, 1}, "BACK"},   {{-1, 0, 0}, {0, -1, 0}, {0, 0, 1}, "LEFT"},
    {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}, "TOP"},     {{0, 0, -1}, {1, 0, 0}, {0, -1, 0}, "BOTTOM"},
};

int sign3(float t) { return t > 0.5f ? 1 : t < -0.5f ? -1 : 0; }  // which third of a face
float lo(int s) { return s < 0 ? -1.0f : s == 0 ? -0.5f : 0.5f; }
float hi(int s) { return s < 0 ? -0.5f : s == 0 ? 0.5f : 1.0f; }

// Press state: a click is a press and release on the cube without dragging.
bool g_pressed = false;
ImVec2 g_press_pos{0, 0};

}  // namespace

ViewCubeResult draw_view_cube(const OrbitCamera& cam, ImVec2 vp_min, ImVec2 vp_size) {
  ViewCubeResult out;
  if (vp_size.x < px(200) || vp_size.y < px(200)) return out;
  const float s = px(32);  // half the cube's size in pixels
  const ImVec2 c(vp_min.x + vp_size.x - 2.4f * s, vp_min.y + 2.6f * s);
  const glm::mat3 r(cam.view());  // world -> view rotation
  auto proj = [&](glm::vec3 p) {
    glm::vec3 v = r * p;
    return ImVec2(c.x + v.x * s, c.y - v.y * s);
  };
  auto proj_vec = [&](glm::vec3 p) {
    glm::vec3 v = r * p;
    return ImVec2(v.x * s, -v.y * s);
  };
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImFont* font = ImGui::GetFont();
  auto text = [&](ImVec2 at, float size, ImU32 colour, const char* t) {  // centred
    const ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0, t);
    dl->AddText(font, size, ImVec2(at.x - ts.x / 2, at.y - ts.y / 2), colour, t);
  };
  ImGuiIO& io = ImGui::GetIO();
  const ImVec2 m = io.MousePos;

  // compass ring around the base (north = +Y = Back)
  {
    const int n = 48;
    ImVec2 pts[n];
    for (int i = 0; i < n; ++i) {
      const float t = float(i) / n * 2 * std::numbers::pi_v<float>;
      pts[i] = proj({1.6f * std::cos(t), 1.6f * std::sin(t), -1.05f});
    }
    dl->AddPolyline(pts, n, IM_COL32(170, 175, 185, 160), ImDrawFlags_Closed, 2.0f);
    const struct {
      glm::vec3 p;
      const char* t;
    } dirs[4] = {{{0, 1.95f, -1.05f}, "N"}, {{1.95f, 0, -1.05f}, "E"}, {{0, -1.95f, -1.05f}, "S"}, {{-1.95f, 0, -1.05f}, "W"}};
    for (const auto& d : dirs) {
      text(proj(d.p), px(11), d.t[0] == 'N' ? IM_COL32(255, 110, 110, 255) : IM_COL32(200, 205, 215, 220), d.t);
    }
  }

  // hit test on the visible faces
  const bool in_window = ImGui::IsWindowHovered();
  std::optional<std::string> hit_name;
  int hit_face = -1, hit_su = 0, hit_sv = 0;
  for (int f = 0; f < 6; ++f) {
    const Face& face = kFaces[f];
    if ((r * face.n).z <= 1e-3f) continue;
    ImVec2 o = proj(face.n), u = proj_vec(face.a), v = proj_vec(face.b);
    const float det = u.x * v.y - u.y * v.x;
    if (std::abs(det) < 1e-3f) continue;
    const float dx = m.x - o.x, dy = m.y - o.y;
    const float fu = (dx * v.y - dy * v.x) / det, fv = (u.x * dy - u.y * dx) / det;
    if (in_window && std::abs(fu) <= 1 && std::abs(fv) <= 1) {
      hit_face = f, hit_su = sign3(fu), hit_sv = sign3(fv);
      glm::vec3 d = face.n + float(hit_su) * face.a + float(hit_sv) * face.b;
      hit_name = core::view_name(int(std::lround(d.x)), int(std::lround(d.y)), int(std::lround(d.z)));
    }
  }

  // faces (the visible ones of a convex cube never overlap)
  for (int f = 0; f < 6; ++f) {
    const Face& face = kFaces[f];
    const float facing = (r * face.n).z;
    if (facing <= 1e-3f) continue;
    auto corner = [&](float a, float b) { return proj(face.n + a * face.a + b * face.b); };
    const int shade = int(165 + 60 * facing);
    dl->AddQuadFilled(corner(-1, -1), corner(1, -1), corner(1, 1), corner(-1, 1), IM_COL32(shade, shade + 2, shade + 8, 240));
    if (f == hit_face) {
      const float a0 = lo(hit_su), a1 = hi(hit_su), b0 = lo(hit_sv), b1 = hi(hit_sv);
      dl->AddQuadFilled(corner(a0, b0), corner(a1, b0), corner(a1, b1), corner(a0, b1), IM_COL32(90, 160, 255, 235));
    }
    dl->AddQuad(corner(-1, -1), corner(1, -1), corner(1, 1), corner(-1, 1), IM_COL32(70, 72, 80, 255), 1.5f);
    if (facing > 0.3f) {
      // Small, and smaller still on a face seen from the side, so the word stays inside its face.
      const float room = 1.5f * std::max(std::abs(proj_vec(face.a).x), std::abs(proj_vec(face.b).x));
      const float full = font->CalcTextSizeA(px(11), FLT_MAX, 0, face.label).x;
      const float size = px(11) * std::min(1.0f, room / full);
      if (size >= px(6)) text(proj(face.n), size, IM_COL32(35, 38, 45, 255), face.label);
    }
  }

  // Home
  ImGui::SetCursorScreenPos(ImVec2(c.x - 2.2f * s, c.y - 2.4f * s));
  if (ImGui::SmallButton("Home")) out.home = true;
  const bool home_hovered = ImGui::IsItemHovered();
  if (home_hovered) ImGui::SetTooltip("Back to the default 3D view");

  const float dist = std::hypot(m.x - c.x, m.y - c.y);
  const bool over = in_window && (hit_face >= 0 || dist < 2.0f * s);
  out.hovered = over || home_hovered || g_pressed;
  if (over && !home_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    g_pressed = true;
    g_press_pos = m;
  }
  if (g_pressed) {
    const bool dragged = std::hypot(m.x - g_press_pos.x, m.y - g_press_pos.y) > 3;
    if (dragged && ImGui::IsMouseDown(ImGuiMouseButton_Left)) out.drag = io.MouseDelta;
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
      if (!dragged && hit_name) out.clicked = hit_name;
      g_pressed = false;
    }
  }
  if (hit_name && !g_pressed) ImGui::SetTooltip("%s", hit_name->c_str());
  return out;
}

void CameraTween::start(const OrbitCamera& current, const OrbitCamera& target, double now) {
  from = current;
  to = target;
  // turn the short way round
  const float two_pi = 2 * std::numbers::pi_v<float>;
  while (to.yaw - from.yaw > std::numbers::pi_v<float>) to.yaw -= two_pi;
  while (to.yaw - from.yaw < -std::numbers::pi_v<float>) to.yaw += two_pi;
  t0 = now;
  active = true;
}

bool CameraTween::step(OrbitCamera& cam, double now) {
  if (!active) return false;
  double t = duration > 0 ? (now - t0) / duration : 1;
  if (t >= 1) {
    cam = to;
    active = false;
    return false;
  }
  const float e = float(t * t * (3 - 2 * t));  // smoothstep
  cam = to;
  cam.yaw = from.yaw + (to.yaw - from.yaw) * e;
  cam.pitch = from.pitch + (to.pitch - from.pitch) * e;
  cam.distance = from.distance + (to.distance - from.distance) * e;
  cam.target = from.target + (to.target - from.target) * e;
  return true;
}

}  // namespace mcc::ui
