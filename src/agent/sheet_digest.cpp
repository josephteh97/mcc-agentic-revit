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
  if (category == "Column") return R"(\b\d{3,4}\s*[xX]\s*\d{3,4}\b|^(?:[A-Z]{1,3}-)?\d?[A-Z]{0,2}C\d+[A-Z]?\b|COLUMN)";
  if (category == "Beam") return R"(\d{2,4}\s*\(w\)\s*x\s*\d{2,4}\s*\(h\)|^(?:[A-Z]{1,3}-)?\d*[A-Z]{0,3}B\d+[A-Z]?\b|BEAM)";
  if (category == "Slab") return R"(SLAB|THK|THICKNESS|^(?:[A-Z]{1,3}-)?\d*[A-Z]{0,2}SP?\d+[A-Z]?\b|\bCIS\b)";
  if (category == "Wall") return R"(WALL|^\d*[A-Z]{0,2}W\d+[A-Z]?\b)";
  return {};
}

std::string measured_digest(const json& located) {
  auto spot = [](const json& grid, const json& holder) {
    std::string s = std::format("[\"{}\",\"{}\"]", grid[0].get<std::string>(), grid[1].get<std::string>());
    if (holder.contains("offset_mm")) s += std::format("{:+.0f}/{:+.0f}", holder["offset_mm"][0].get<double>(), holder["offset_mm"][1].get<double>());
    return s;
  };
  std::vector<std::string> order;
  std::map<std::string, std::pair<int, std::string>> groups;
  for (const auto& e : located.value("elements", json::array())) {
    const json& m = e["measured_mm"];
    // Sizes to the nearest 50 mm: the plot is no finer, and equal elements stay in one group.
    auto round50 = [&](const char* k) { return std::round(m.value(k, 0.0) / 50) * 50; };
    std::string name = e["mark"].is_string() ? "\"" + e["mark"].get<std::string>() + "\"" : std::string("no mark");
    if (e.contains("figured_size")) name += " " + e["figured_size"].get<std::string>();
    if (m.contains("diameter")) name += std::format(" (drawn round, about {:.0f})", round50("diameter"));
    else if (m.contains("depth")) name += std::format(" (drawn about {:.0f} x {:.0f})", round50("width"), round50("depth"));
    else if (m.contains("width")) name += std::format(" (drawn about {:.0f} wide)", round50("width"));
    std::string where = e.contains("at_grid") ? spot(e["at_grid"], e) : spot(e["start"]["grid"], e["start"]) + " > " + spot(e["end"]["grid"], e["end"]);
    if (e.contains("rotation_deg")) where += std::format(" turned {:.0f} deg", e["rotation_deg"].get<double>());
    if (!groups.contains(name)) order.push_back(name);
    auto& g = groups[name];
    g.second += (g.first++ ? "; " : "") + where;
  }
  if (order.empty()) return {};
  std::string out =
      "Positions measured on the PDF's own lines, as grid intersection [V,H] and, where the element is NOT on it, the offset dx/dy in mm (x right, "
      "y up). Build them exactly there: at_grid (or grid) for the intersection and \"offset_mm\": [dx, dy] for the offset. No offset means "
      "centred on the intersection. Drawn sizes are only a check on the figured ones:\n";
  for (const auto& name : order) out += std::format("- {} x{}: {}\n", name, groups[name].first, groups[name].second);
  if (const json left = located.value("marks_without_shape", json::array()); !left.empty())
    out += std::format("{} more marks have no shape the detector recognised: look at them with crop_region.\n", left.size());
  return out;
}

std::string sheet_digest(const json& hits, const GridFrame& frame, std::size_t max_lines, std::size_t max_places) {
  if (!hits.is_array() || hits.empty()) return {};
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
      const std::size_t shown = std::min<std::size_t>(g.where.size(), max_places);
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
