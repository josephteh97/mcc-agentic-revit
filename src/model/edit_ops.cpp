#include "model/edit_ops.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <numbers>
#include <optional>
#include <set>

namespace mcc::model {

namespace {

Vec2 plus(Vec2 a, Vec2 b) { return {a.x + b.x, a.y + b.y}; }
double distance(Vec2 a, Vec2 b) { return std::hypot(a.x - b.x, a.y - b.y); }

double distance_to_segment(Vec2 p, Vec2 a, Vec2 b) {
  const double dx = b.x - a.x, dy = b.y - a.y, len2 = dx * dx + dy * dy;
  const double t = len2 > 0 ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / len2, 0.0, 1.0) : 0.0;
  return distance(p, {a.x + t * dx, a.y + t * dy});
}

double distance_to_line(Vec2 p, const Grid& g) {
  const double dx = g.end.x - g.start.x, dy = g.end.y - g.start.y;
  return std::abs((p.x - g.start.x) * dy - (p.y - g.start.y) * dx) / std::hypot(dx, dy);
}

// Every plan point that fixes where the element stands.
std::vector<Vec2*> points_of(ElementData& data) {
  if (auto* c = std::get_if<Column>(&data)) return {&c->position};
  if (auto* b = std::get_if<Beam>(&data)) return {&b->start, &b->end};
  if (auto* w = std::get_if<Wall>(&data)) return {&w->start, &w->end};
  std::vector<Vec2*> out;
  if (auto* s = std::get_if<Slab>(&data))
    for (auto& p : s->boundary) out.push_back(&p);
  return out;
}

// The level names an element refers to.
std::vector<std::string*> levels_of(ElementData& data) {
  if (auto* c = std::get_if<Column>(&data)) return {&c->base_level, &c->top_level};
  if (auto* w = std::get_if<Wall>(&data)) return {&w->base_level, &w->top_level};
  if (auto* b = std::get_if<Beam>(&data)) return {&b->level};
  if (auto* s = std::get_if<Slab>(&data)) return {&s->level};
  return {};
}

// A copy: Document::update replaces the element while it is being read.
Element get(const Document& doc, ElementId id) {
  const Element* e = doc.find(id);
  if (!e) throw ModelError(std::format("element {} does not exist", id));
  return *e;
}

std::vector<ElementId> ids_of(const Document& doc, std::optional<Category> c = std::nullopt) {
  std::vector<ElementId> out;
  for (const Element* e : doc.elements(c)) out.push_back(e->id);
  return out;
}

struct Crossing {
  std::string a, b;
  Vec2 at;
};

std::vector<Crossing> crossings(const Document& doc) {
  std::vector<Crossing> out;
  const auto families = grid_families(doc);
  for (std::size_t i = 0; i < families.size(); ++i)
    for (std::size_t j = i + 1; j < families.size(); ++j)
      for (const auto& p : families[i].lines)
        for (const auto& q : families[j].lines) {
          const auto &g = std::get<Grid>(p.line->data), &h = std::get<Grid>(q.line->data);
          const double ux = g.end.x - g.start.x, uy = g.end.y - g.start.y, vx = h.end.x - h.start.x, vy = h.end.y - h.start.y;
          const double den = ux * vy - uy * vx;
          if (std::abs(den) < 0.1 * std::hypot(ux, uy) * std::hypot(vx, vy)) continue;
          const double t = ((h.start.x - g.start.x) * vy - (h.start.y - g.start.y) * vx) / den;
          out.push_back({g.label, h.label, {g.start.x + t * ux, g.start.y + t * uy}});
        }
  return out;
}

const Crossing* nearest(const std::vector<Crossing>& all, Vec2 p) {
  const Crossing* best = nullptr;
  double d = std::numeric_limits<double>::max();
  for (const auto& c : all)
    if (const double e = distance(c.at, p); e < d) d = e, best = &c;
  return best;
}

}  // namespace

std::vector<GridFamily> grid_families(const Document& doc) {
  constexpr double kRad = std::numbers::pi / 180;
  std::vector<GridFamily> out;
  for (const Element* e : doc.elements(Category::Grid)) {
    const auto& g = std::get<Grid>(e->data);
    double angle = std::atan2(g.end.y - g.start.y, g.end.x - g.start.x) / kRad;
    if (angle < -0.01) angle += 180;
    if (angle >= 179.99) angle -= 180;
    auto f = std::find_if(out.begin(), out.end(), [&](const GridFamily& x) { return std::abs(std::sin((x.angle_deg - angle) * kRad)) < 0.035; });
    if (f == out.end()) f = out.insert(out.end(), GridFamily{angle, {}});
    double nx = std::sin(f->angle_deg * kRad), ny = -std::cos(f->angle_deg * kRad);
    if (std::abs(nx) > std::abs(ny) ? nx < 0 : ny < 0) nx = -nx, ny = -ny;
    f->lines.push_back({e, (g.start.x + g.end.x) / 2 * nx + (g.start.y + g.end.y) / 2 * ny});
  }
  for (auto& f : out) std::stable_sort(f.lines.begin(), f.lines.end(), [](const auto& a, const auto& b) { return a.at < b.at; });
  return out;
}

void move_elements(Document& doc, const std::vector<ElementId>& ids, Vec2 by) {
  for (const ElementId id : std::set<ElementId>(ids.begin(), ids.end())) {
    Element e = get(doc, id);
    const auto points = points_of(e.data);
    if (points.empty()) throw ModelError(std::format("element {} is a {}: use move_grids for grid lines, set_properties for a level", id, to_string(e.category())));
    for (Vec2* p : points) *p = plus(*p, by);
    doc.update(id, e.data, e.provenance);
  }
}

std::size_t move_grids(Document& doc, const std::vector<ElementId>& grids, Vec2 by, bool with_elements) {
  constexpr double kOnLine = 50;  // mm
  std::vector<Grid> from;
  for (const ElementId id : std::set<ElementId>(grids.begin(), grids.end())) {
    Element e = get(doc, id);
    auto* g = std::get_if<Grid>(&e.data);
    if (!g) throw ModelError(std::format("element {} is not a grid line", id));
    from.push_back(*g);
    g->start = plus(g->start, by);
    g->end = plus(g->end, by);
    doc.update(id, e.data, e.provenance);
  }
  std::size_t moved = 0;
  if (!with_elements) return moved;
  for (const ElementId id : ids_of(doc)) {
    Element e = get(doc, id);
    bool any = false;
    for (Vec2* p : points_of(e.data))
      if (std::any_of(from.begin(), from.end(), [&](const Grid& g) { return distance_to_line(*p, g) <= kOnLine; })) *p = plus(*p, by), any = true;
    if (!any) continue;
    doc.update(id, e.data, e.provenance);
    ++moved;
  }
  return moved;
}

void rename_grid(Document& doc, const std::string& label, const std::string& new_label) {
  std::vector<ElementId> found;
  for (const Element* e : doc.elements(Category::Grid)) {
    const auto& g = std::get<Grid>(e->data);
    if (g.label == new_label) throw ModelError(std::format("there is already a grid line '{}'", new_label));
    if (g.label == label) found.push_back(e->id);
  }
  if (found.empty()) throw ModelError(std::format("grid '{}' not found", label));
  if (found.size() > 1) throw ModelError(std::format("{} grid lines are called '{}': rename one by its id with set_properties", found.size(), label));
  Element e = get(doc, found[0]);
  std::get<Grid>(e.data).label = new_label;
  doc.update(e.id, e.data, e.provenance);
}

void rename_level(Document& doc, const std::string& name, const std::string& new_name) {
  if (name == new_name) return;
  ElementId old = 0;
  for (const Element* e : doc.elements(Category::Level))
    if (std::get<Level>(e->data).name == name) old = e->id;
  if (!old) throw ModelError(std::format("level '{}' does not exist", name));
  if (doc.find_level(new_name)) throw ModelError(std::format("level '{}' already exists", new_name));
  // Elements refer to a level by name, so the new one stands beside the old one until all have changed over.
  Element level = get(doc, old);
  std::get<Level>(level.data).name = new_name;
  doc.upsert("level:" + new_name, level.data, level.provenance);
  for (const ElementId id : ids_of(doc)) {
    Element e = get(doc, id);
    bool any = false;
    for (std::string* l : levels_of(e.data))
      if (*l == name) *l = new_name, any = true;
    if (any) doc.update(id, e.data, e.provenance);
  }
  doc.remove(old);
}

CopyResult copy_to_levels(Document& doc, const std::vector<ElementId>& ids, const std::vector<std::string>& levels) {
  std::vector<Level> order;
  for (const Element* e : doc.elements(Category::Level)) order.push_back(std::get<Level>(e->data));
  std::sort(order.begin(), order.end(), [](const Level& a, const Level& b) { return a.elevation < b.elevation; });
  auto index = [&](const std::string& n) {
    const auto it = std::find_if(order.begin(), order.end(), [&](const Level& l) { return l.name == n; });
    if (it == order.end()) throw ModelError(std::format("level '{}' does not exist", n));
    return std::ptrdiff_t(it - order.begin());
  };
  CopyResult r;
  for (const auto& to : std::set<std::string>(levels.begin(), levels.end()))
    for (const ElementId id : std::set<ElementId>(ids.begin(), ids.end())) {
      Element e = get(doc, id);
      const auto names = levels_of(e.data);
      if (names.empty()) throw ModelError(std::format("element {} is a {}: only columns, beams, slabs and walls are copied", id, to_string(e.category())));
      const std::ptrdiff_t up = index(to) - index(*names[0]);
      if (up == 0) continue;
      for (std::string* n : names) {
        const std::ptrdiff_t i = index(*n) + up;
        if (i < 0 || i >= std::ptrdiff_t(order.size())) throw ModelError(std::format("there is no level above '{}' for the top of element {}: create it first", order.back().name, id));
        *n = order[std::size_t(i)].name;
      }
      if (find_at_same_place(doc, e.data)) {
        ++r.already_there;
        continue;
      }
      if (e.provenance.status == Status::Verified) e.provenance.status = Status::Unverified;  // seen on its own floor, not on this one
      r.created.push_back(doc.upsert(std::format("copy:{}@{}", id, to), e.data, e.provenance));
    }
  return r;
}

std::vector<ElementId> snap_to_grid(Document& doc, const std::vector<ElementId>& ids, double max_mm) {
  const auto all = crossings(doc);
  if (all.empty()) throw ModelError("there are no grid lines that cross");
  std::vector<ElementId> moved;
  for (const ElementId id : ids.empty() ? ids_of(doc) : ids) {
    Element e = get(doc, id);
    if (e.category() != Category::Column && e.category() != Category::Beam) continue;
    const ElementData before = e.data;
    for (Vec2* p : points_of(e.data))
      if (const Crossing* c = nearest(all, *p); distance(c->at, *p) <= max_mm) *p = c->at;
    if (e.data == before || find_at_same_place(doc, e.data, id)) continue;
    if (const auto* b = std::get_if<Beam>(&e.data); b && b->start == b->end) continue;  // a short beam at one intersection
    doc.update(id, e.data, e.provenance);
    moved.push_back(id);
  }
  return moved;
}

ModelCheck check_model(const Document& doc) {
  constexpr double kReach = 300;  // mm: an end this near counts as resting on it
  ModelCheck r;
  r.duplicates = duplicates(doc);
  const auto all = crossings(doc);
  const auto columns = doc.elements(Category::Column), beams = doc.elements(Category::Beam), walls = doc.elements(Category::Wall);
  auto height = [&](const std::string& level) {
    const Level* l = doc.find_level(level);
    return l ? l->elevation : 0.0;
  };
  // Half the larger side of the column.
  auto half = [&](const std::string& type) {
    const ElementType* t = doc.find_type(type);
    return t ? std::max({t->profile.width, t->profile.depth, t->profile.diameter}) / 2 : 0.0;
  };
  // Whether something carries a load at p, z: a column or wall that reaches from below up to z, or a beam at z.
  auto carried = [&](Vec2 p, double z, ElementId self, bool from_below) {
    auto reaches = [&](const std::string& base, const std::string& top) { return height(top) >= z - 1 && (from_below ? height(base) < z - 1 : height(base) <= z + 1); };
    for (const Element* e : columns)
      if (const auto& c = std::get<Column>(e->data); e->id != self && reaches(c.base_level, c.top_level) && distance(c.position, p) <= half(c.type) + kReach) return true;
    for (const Element* e : walls)
      if (const auto& w = std::get<Wall>(e->data); reaches(w.base_level, w.top_level) && distance_to_segment(p, w.start, w.end) <= kReach) return true;
    for (const Element* e : beams)
      if (const auto& b = std::get<Beam>(e->data); e->id != self && std::abs(height(b.level) - z) < 1 && distance_to_segment(p, b.start, b.end) <= kReach) return true;
    return false;
  };
  double lowest = std::numeric_limits<double>::max();
  for (const Element* e : doc.elements(Category::Level)) lowest = std::min(lowest, std::get<Level>(e->data).elevation);
  for (const Element* e : columns) {
    const auto& c = std::get<Column>(e->data);
    if (const Crossing* n = nearest(all, c.position); n && distance(n->at, c.position) > 1) r.columns_off_grid.push_back({e->id, n->a, n->b, {c.position.x - n->at.x, c.position.y - n->at.y}});
    if (const double z = height(c.base_level); z > lowest + 1 && !carried(c.position, z, e->id, true)) r.columns_unsupported.push_back(e->id);
  }
  for (const Element* e : beams) {
    const auto& b = std::get<Beam>(e->data);
    const double z = height(b.level);
    if (!carried(b.start, z, e->id, false) || !carried(b.end, z, e->id, false)) r.beams_unsupported.push_back(e->id);
  }
  return r;
}

}  // namespace mcc::model
