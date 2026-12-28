#include "agent/sheet_digest.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>

namespace mcc::agent {

using nlohmann::json;

namespace {

// Least-squares mm = a + b * pt over the lines of one axis that appear in both lists.
GridAxisFit fit_axis(const json& out, char axis) {
  GridAxisFit f;
  std::map<std::string, double> mm;
  for (const auto& m : out.value("model_grids", json::array())) {
    if (m.value("axis", "") != std::string(1, axis)) continue;
    const auto& s = m["start"];
    if (!s.is_array() || s.size() != 2) continue;
    mm[m.value("label", "")] = s[axis == 'V' ? 0 : 1].get<double>();
  }
  std::vector<std::pair<double, double>> pts;  // pt, mm
  for (const auto& l : out.value("lines", json::array())) {
    if (l.value("axis", "") != std::string(1, axis)) continue;
    auto it = mm.find(l.value("label", ""));
    if (it == mm.end() || !l.contains("position_pt")) continue;
    pts.push_back({l["position_pt"].get<double>(), it->second});
  }
  for (const auto& [label, v] : mm) f.lines.push_back({label, v});
  std::sort(f.lines.begin(), f.lines.end(), [](auto& x, auto& y) { return x.second < y.second; });
  if (pts.size() < 2) return f;
  double n = double(pts.size()), sx = 0, sy = 0, sxx = 0, sxy = 0;
  for (auto [x, y] : pts) {
    sx += x;
    sy += y;
    sxx += x * x;
    sxy += x * y;
  }
  const double den = n * sxx - sx * sx;
  if (std::abs(den) < 1e-9) return f;  // all lines at one sheet position
  f.b = (n * sxy - sx * sy) / den;
  f.a = (sy - f.b * sx) / n;
  f.ok = true;
  return f;
}

// Nearest line of the axis to a model position; labels sharing one station read "A/a".
std::pair<std::string, double> nearest(const GridAxisFit& f, double v) {
  std::string label;
  double at = 0, best = 1e300;
  for (const auto& [l, p] : f.lines) {
    const double d = std::abs(p - v);
    if (d < best - 0.5) {
      best = d;
      label = l;
      at = p;
    } else if (std::abs(d - best) <= 0.5 && l != label) {
      label += "/" + l;
    }
  }
  return {label, at};
}

std::string first_label(const std::string& s) { return s.substr(0, s.find('/')); }

}  // namespace

std::optional<std::array<double, 2>> GridFrame::to_mm(double x_pt, double y_pt) const {
  if (!ok()) return std::nullopt;
  return std::array<double, 2>{v.a + v.b * x_pt, h.a + h.b * y_pt};
}

GridFrame grid_frame(const json& out) {
  GridFrame g;
  if (!out.is_object() || out.value("refused", false)) return g;
  g.v = fit_axis(out, 'V');
  g.h = fit_axis(out, 'H');
  return g;
}

std::string category_text_pattern(const std::string& category) {
  // Sizes such as 400x400 / 300(w)x900(h), type marks (C1, 2VB1, SB1, W1), and the category's words.
  if (category == "Column") return R"(\b\d{3,4}\s*[xX]\s*\d{3,4}\b|^[A-Z]{0,2}C\d+[A-Z]?\b|COLUMN)";
  if (category == "Beam") return R"(\d{2,4}\s*\(w\)\s*x\s*\d{2,4}\s*\(h\)|^\d*[A-Z]{0,2}B\d+[A-Z]?\b|BEAM)";
  if (category == "Slab") return R"(SLAB|THK|THICKNESS|^\d*[A-Z]{0,2}S\d+[A-Z]?\b)";
  if (category == "Wall") return R"(WALL|^\d*[A-Z]{0,2}W\d+[A-Z]?\b)";
  return {};
}

std::string sheet_digest(const json& hits, const GridFrame& frame, std::size_t max_lines) {
  if (!hits.is_array() || hits.empty()) return {};
  constexpr std::size_t kMaxPlaces = 400;  // per text: a tender plan repeats one column mark hundreds of times
  constexpr double kMargin = 1500;  // mm past the outer grid lines still counts as "on the plan"
  struct Group {
    int count = 0;
    std::vector<std::string> where;
  };
  std::vector<std::string> order_on, order_off;
  std::map<std::string, Group> on, off;
  for (const auto& h : hits) {
    const std::string text = h.value("text", "");
    if (text.empty()) continue;
    std::optional<std::array<double, 2>> mm;
    if (h.contains("bbox") && h["bbox"].is_array() && h["bbox"].size() == 4) {
      const auto& b = h["bbox"];
      mm = frame.to_mm((b[0].get<double>() + b[2].get<double>()) / 2, (b[1].get<double>() + b[3].get<double>()) / 2);
    }
    bool inside = false;
    if (mm && !frame.v.lines.empty() && !frame.h.lines.empty()) {
      inside = (*mm)[0] >= frame.v.lines.front().second - kMargin && (*mm)[0] <= frame.v.lines.back().second + kMargin &&
               (*mm)[1] >= frame.h.lines.front().second - kMargin && (*mm)[1] <= frame.h.lines.back().second + kMargin;
    }
    if (inside) {
      auto [vl, vx] = nearest(frame.v, (*mm)[0]);
      auto [hl, hy] = nearest(frame.h, (*mm)[1]);
      if (!on.contains(text)) order_on.push_back(text);
      auto& g = on[text];
      ++g.count;
      g.where.push_back(std::format("[\"{}\",\"{}\"] {:+.0f}/{:+.0f}", first_label(vl), first_label(hl), (*mm)[0] - vx, (*mm)[1] - hy));
    } else {
      if (!off.contains(text)) order_off.push_back(text);
      ++off[text].count;
    }
  }
  std::string out;
  std::size_t lines = 0;
  if (!order_on.empty()) {
    out += "Text on the plan, with the nearest grid intersection [V,H] and the text's offset from it (dx/dy mm). "
           "A mark or size is written beside its element, so a small offset means the element is at that intersection:\n";
    for (const auto& t : order_on) {
      if (lines++ >= max_lines) {
        out += std::format("- ... {} more different texts\n", order_on.size() - max_lines);
        break;
      }
      const auto& g = on[t];
      std::string where;
      const std::size_t shown = std::min<std::size_t>(g.where.size(), kMaxPlaces);
      for (std::size_t i = 0; i < shown; ++i) where += (i ? "; " : "") + g.where[i];
      if (g.where.size() > shown) where += std::format("; +{} more", g.where.size() - shown);
      out += std::format("- \"{}\" x{}: {}\n", t, g.count, where);
    }
  }
  if (!order_off.empty()) {
    out += "Text elsewhere on the sheet (legend, schedule, notes):\n";
    std::size_t shown = 0;
    for (const auto& t : order_off) {
      if (shown++ >= max_lines / 2) {
        out += std::format("- ... {} more\n", order_off.size() - max_lines / 2);
        break;
      }
      out += std::format("- \"{}\"{}\n", t, off[t].count > 1 ? std::format(" x{}", off[t].count) : "");
    }
  }
  return out;
}

}  // namespace mcc::agent
