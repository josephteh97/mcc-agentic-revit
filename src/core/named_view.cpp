#include "core/named_view.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <numbers>

namespace mcc::core {

namespace {

constexpr double kDeg = std::numbers::pi / 180.0;
constexpr double kHomeYaw = -60.0 * kDeg, kHomePitch = 30.0 * kDeg;  // OrbitCamera defaults

}  // namespace

std::optional<std::array<double, 3>> named_view_direction(const std::string& name) {
  std::string n;
  for (char c : name) n += (c == '_' || c == ' ') ? '-' : char(std::tolower(static_cast<unsigned char>(c)));
  if (n == "home") return std::array<double, 3>{std::cos(kHomePitch) * std::cos(kHomeYaw), std::cos(kHomePitch) * std::sin(kHomeYaw),
                                                std::sin(kHomePitch)};
  int x = 0, y = 0, z = 0;
  bool any = false;
  std::size_t start = 0;
  while (start <= n.size()) {
    std::size_t end = n.find('-', start);
    if (end == std::string::npos) end = n.size();
    std::string w = n.substr(start, end - start);
    start = end + 1;
    if (w.empty()) continue;
    int* axis = nullptr;
    int v = 0;
    if (w == "left") axis = &x, v = -1;
    else if (w == "right") axis = &x, v = 1;
    else if (w == "front") axis = &y, v = -1;
    else if (w == "back") axis = &y, v = 1;
    else if (w == "bottom") axis = &z, v = -1;
    else if (w == "top") axis = &z, v = 1;
    else return std::nullopt;
    if (*axis != 0) return std::nullopt;  // "left-right", "top-top"
    *axis = v;
    any = true;
  }
  if (!any) return std::nullopt;
  const double len = std::sqrt(double(x * x + y * y + z * z));
  return std::array<double, 3>{x / len, y / len, z / len};
}

std::string view_name(int x, int y, int z) {
  std::string out;
  auto add = [&](const char* w) { out += (out.empty() ? "" : "-") + std::string(w); };
  if (z > 0) add("top");
  if (z < 0) add("bottom");
  if (y < 0) add("front");
  if (y > 0) add("back");
  if (x < 0) add("left");
  if (x > 0) add("right");
  return out;
}

std::vector<std::string> all_view_names() {
  std::vector<std::pair<int, std::string>> v;
  for (int x = -1; x <= 1; ++x)
    for (int y = -1; y <= 1; ++y)
      for (int z = -1; z <= 1; ++z)
        if (x || y || z) v.emplace_back(std::abs(x) + std::abs(y) + std::abs(z), view_name(x, y, z));
  std::stable_sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  std::vector<std::string> out;
  for (auto& [_, s] : v) out.push_back(s);
  return out;
}

void view_angles(const std::array<double, 3>& d, float& yaw, float& pitch) {
  const double h = std::hypot(d[0], d[1]);
  yaw = h < 1e-9 ? float(-90.0 * kDeg) : float(std::atan2(d[1], d[0]));
  pitch = float(std::clamp(std::atan2(d[2], h), -89.0 * kDeg, 89.0 * kDeg));
}

}  // namespace mcc::core
