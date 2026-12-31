#include "model/grid_ops.hpp"

#include <algorithm>
#include <cmath>
#include <optional>

namespace mcc::model {

namespace {

struct Line {
  ElementId id;
  Vec2 a, u;  // start and unit direction
  double len;
  Vec2 at(double t) const { return {a.x + u.x * t, a.y + u.y * t}; }
};

// Where `l` meets `other`, along l. Lines square to each other are carried on until they meet.
std::optional<double> crossing(const Line& l, const Line& other) {
  const double sine = l.u.x * other.u.y - l.u.y * other.u.x;
  if (std::abs(sine) < 0.3) return std::nullopt;  // side by side
  const double dx = other.a.x - l.a.x, dy = other.a.y - l.a.y;
  const double t = (dx * other.u.y - dy * other.u.x) / sine, s = (dx * l.u.y - dy * l.u.x) / sine;
  if (std::abs(sine) < 0.98 && (s < 0 || s > other.len || t < 0 || t > l.len)) return std::nullopt;
  return t;
}

}  // namespace

std::vector<ElementId> extend_grids(Document& doc, const std::vector<ElementId>& ids) {
  std::vector<Line> lines;
  for (const Element* e : doc.elements(Category::Grid)) {
    const auto& g = std::get<Grid>(e->data);
    const double len = std::hypot(g.end.x - g.start.x, g.end.y - g.start.y);
    if (len > 1) lines.push_back({e->id, g.start, {(g.end.x - g.start.x) / len, (g.end.y - g.start.y) / len}, len});
  }
  // How far lines usually run past the last one they cross.
  std::vector<double> past;
  for (const auto& l : lines) {
    double lo = l.len, hi = 0;
    for (const auto& o : lines)
      if (const auto t = crossing(l, o); t && *t >= 0 && *t <= l.len) lo = std::min(lo, *t), hi = std::max(hi, *t);
    if (hi < lo) continue;
    if (lo > 1) past.push_back(lo);
    if (l.len - hi > 1) past.push_back(l.len - hi);
  }
  std::sort(past.begin(), past.end());
  const double overhang = past.empty() ? 2000 : std::clamp(past[past.size() / 2], 500.0, 6000.0);

  std::vector<ElementId> changed;
  for (const auto& l : lines) {
    if (!ids.empty() && std::find(ids.begin(), ids.end(), l.id) == ids.end()) continue;
    double t0 = 0, t1 = l.len;
    for (const auto& o : lines)
      if (const auto t = crossing(l, o)) {
        if (*t < 0) t0 = std::min(t0, *t - overhang);  // only an end that falls short moves
        if (*t > l.len) t1 = std::max(t1, *t + overhang);
      }
    if (t0 == 0 && t1 == l.len) continue;
    const Element e = *doc.find(l.id);  // a copy: update replaces it
    Grid g = std::get<Grid>(e.data);
    g.start = l.at(t0);
    g.end = l.at(t1);
    doc.update(l.id, g, e.provenance);
    changed.push_back(l.id);
  }
  return changed;
}

}  // namespace mcc::model
