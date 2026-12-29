#include "model/properties.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <functional>
#include <map>
#include <numbers>
#include <utility>

namespace mcc::model {

namespace {

using Edit = PropertyRow::Edit;

std::string number(double v, int decimals = 0) {
  const double scale = std::pow(10, decimals);
  v = std::round(v * scale) / scale;
  std::string s = std::format("{:.{}f}", v == 0 ? 0.0 : v, decimals);
  if (decimals)
    while (s.back() == '0' || s.back() == '.') {
      const bool dot = s.back() == '.';
      s.pop_back();
      if (dot) break;
    }
  return s;
}

double parse(const std::string& text) {
  std::string s;
  for (char c : text)
    if (c != ' ' && c != ',') s += c;
  if (s.ends_with("mm")) s.resize(s.size() - 2);
  double v = 0;
  const auto [end, ec] = std::from_chars(s.data() + (s.starts_with('+') ? 1 : 0), s.data() + s.size(), v);
  if (ec != std::errc{} || end != s.data() + s.size() || !std::isfinite(v)) throw ModelError(std::format("'{}' is not a number", text));
  return v;
}

double length(Vec2 a, Vec2 b) { return std::hypot(b.x - a.x, b.y - a.y); }

double area(const std::vector<Vec2>& p) {
  double a = 0;
  for (std::size_t i = 0; i < p.size(); ++i) a += p[i].x * p[(i + 1) % p.size()].y - p[(i + 1) % p.size()].x * p[i].y;
  return std::abs(a) / 2;
}

double perimeter(const std::vector<Vec2>& p) {
  double l = 0;
  for (std::size_t i = 0; i < p.size(); ++i) l += length(p[i], p[(i + 1) % p.size()]);
  return l;
}

// The grid lines and levels, gathered once: a selection can hold hundreds of elements and is drawn every frame.
struct Datums {
  std::vector<const Grid*> grids;
  std::map<std::string, double> elevations;
  std::vector<std::string> level_names;  // bottom to top
  explicit Datums(const Document& doc) {
    for (const Element* e : doc.elements(Category::Grid)) grids.push_back(&std::get<Grid>(e->data));
    std::vector<std::pair<double, std::string>> levels;
    for (const Element* e : doc.elements(Category::Level)) {
      const auto& l = std::get<Level>(e->data);
      elevations[l.name] = l.elevation;
      levels.push_back({l.elevation, l.name});
    }
    std::sort(levels.begin(), levels.end());
    for (auto& [_, name] : levels) level_names.push_back(name);
  }
  double elevation(const std::string& level) const {
    const auto it = elevations.find(level);
    return it == elevations.end() ? 0 : it->second;
  }
};

double section(const Profile& p) {
  return p.kind == ProfileKind::Circle ? std::numbers::pi * p.diameter * p.diameter / 4 : p.width * p.depth;
}

// The nearest up-and-down and left-to-right grid lines of a point, and how far it is from them.
struct NearGrid {
  const Grid *v = nullptr, *h = nullptr;
  double dx = 0, dy = 0;
  bool ok() const { return v && h; }
};
NearGrid near_grid(const Datums& datums, Vec2 p) {
  NearGrid n;
  for (const Grid* line : datums.grids) {
    const Grid& g = *line;
    if (std::abs(g.start.x - g.end.x) < 1) {
      if (!n.v || std::abs(p.x - g.start.x) < std::abs(n.dx)) n.v = &g, n.dx = p.x - g.start.x;
    } else if (std::abs(g.start.y - g.end.y) < 1) {
      if (!n.h || std::abs(p.y - g.start.y) < std::abs(n.dy)) n.h = &g, n.dy = p.y - g.start.y;
    }
  }
  return n;
}

std::string place(const Datums& datums, Vec2 p) {
  const NearGrid n = near_grid(datums, p);
  if (!n.ok()) return "-";
  std::string s = n.v->label + " / " + n.h->label;
  if (std::abs(n.dx) >= 0.5 || std::abs(n.dy) >= 0.5) s += std::format("  ({:+.0f}, {:+.0f})", n.dx, n.dy);
  return s;
}

std::vector<PropertyRow> rows_of(const Document& doc, const Datums& datums, const Element& e) {
  std::vector<PropertyRow> r;
  std::string group;
  auto show = [&](std::string label, std::string value, std::string unit = {}) { r.push_back({group, std::move(label), std::move(value), std::move(unit)}); };
  auto edit = [&](std::string label, double value, const char* field, std::string unit = "mm") {
    r.push_back({group, std::move(label), number(value, 1), std::move(unit), field, Edit::Number});
  };
  auto level = [&](std::string label, const std::string& value, const char* field) {
    r.push_back({group, std::move(label), value, "", field, Edit::Choice, datums.level_names});
  };
  auto profile = [&](const std::string& type) {
    const ElementType* t = doc.find_type(type);
    return t ? t->profile : Profile{};
  };
  auto material = [&](const std::string& type) {
    group = "Materials and Finishes";
    const ElementType* t = doc.find_type(type);
    show("Structural Material", t ? t->material : "-");
  };
  auto volume = [&](double mm3) { show("Volume", number(mm3 / 1e9, 3), "m\xC2\xB3"); };

  if (const auto* c = std::get_if<Column>(&e.data)) {
    const Profile p = profile(c->type);
    const double height = datums.elevation(c->top_level) - datums.elevation(c->base_level);
    group = "Constraints";
    level("Base Level", c->base_level, "base_level");
    level("Top Level", c->top_level, "top_level");
    if (const NearGrid n = near_grid(datums, c->position); n.ok()) {
      show("Location Mark", n.v->label + " / " + n.h->label);
      edit("Offset from Grid " + n.v->label, n.dx, "grid_dx");
      edit("Offset from Grid " + n.h->label, n.dy, "grid_dy");
    } else {
      edit("Position X", c->position.x, "x");
      edit("Position Y", c->position.y, "y");
    }
    edit("Rotation", c->rotation_deg, "rotation_deg", "\xC2\xB0");
    group = "Dimensions";
    if (p.kind == ProfileKind::Circle) {
      show("Diameter", number(p.diameter), "mm");
    } else {
      show("Width", number(p.width), "mm");
      show("Depth", number(p.depth), "mm");
    }
    show("Height", number(height), "mm");
    volume(section(p) * height);
    material(c->type);
  } else if (const auto* b = std::get_if<Beam>(&e.data)) {
    const Profile p = profile(b->type);
    group = "Constraints";
    level("Reference Level", b->level, "level");
    edit("Top Offset", b->top_offset, "top_offset");
    show("Start", place(datums, b->start));
    show("End", place(datums, b->end));
    group = "Dimensions";
    if (p.kind == ProfileKind::Circle) {
      show("Diameter", number(p.diameter), "mm");
    } else {
      show("Width", number(p.width), "mm");
      show("Depth", number(p.depth), "mm");
    }
    show("Length", number(length(b->start, b->end)), "mm");
    show("Elevation at Top", number(datums.elevation(b->level) + b->top_offset), "mm");
    volume(section(p) * length(b->start, b->end));
    material(b->type);
  } else if (const auto* s = std::get_if<Slab>(&e.data)) {
    const Profile p = profile(s->type);
    group = "Constraints";
    level("Level", s->level, "level");
    group = "Dimensions";
    show("Thickness", number(p.thickness), "mm");
    show("Perimeter", number(perimeter(s->boundary)), "mm");
    show("Area", number(area(s->boundary) / 1e6, 2), "m\xC2\xB2");
    show("Elevation at Top", number(datums.elevation(s->level)), "mm");
    volume(area(s->boundary) * p.thickness);
    material(s->type);
  } else if (const auto* w = std::get_if<Wall>(&e.data)) {
    const Profile p = profile(w->type);
    const double height = datums.elevation(w->top_level) - datums.elevation(w->base_level), len = length(w->start, w->end);
    group = "Constraints";
    level("Base Constraint", w->base_level, "base_level");
    level("Top Constraint", w->top_level, "top_level");
    show("Start", place(datums, w->start));
    show("End", place(datums, w->end));
    group = "Dimensions";
    show("Thickness", number(p.thickness), "mm");
    show("Length", number(len), "mm");
    show("Unconnected Height", number(height), "mm");
    show("Area", number(len * height / 1e6, 2), "m\xC2\xB2");
    volume(len * height * p.thickness);
    material(w->type);
  } else if (const auto* l = std::get_if<Level>(&e.data)) {
    group = "Constraints";
    edit("Elevation", l->elevation, "elevation");
    group = "Identity Data";
    show("Name", l->name);
  } else if (const auto* g = std::get_if<Grid>(&e.data)) {
    group = "Identity Data";
    show("Name", g->label);
    group = "Dimensions";
    show("Length", number(length(g->start, g->end)), "mm");
  }
  group = "Identity Data";
  show("Element ID", std::to_string(e.id));
  r.push_back({group, "Status", to_string(e.provenance.status), "", "status", Edit::Choice, {"Verified", "Unverified", "Assumed"}});
  show("Confidence", number(e.provenance.confidence * 100), "%");
  return r;
}

void in_user_step(Document& doc, const std::function<void()>& change) {
  if (doc.in_step()) throw ModelError("another change is still open");
  doc.begin_step("user-edit");
  try {
    change();
  } catch (...) {
    doc.rollback_step();
    throw;
  }
  doc.commit_step();
}

}  // namespace

std::string type_of(const Element& e) {
  return std::visit([](const auto& d) -> std::string {
    if constexpr (requires { d.type; }) return d.type;
    else return {};
  }, e.data);
}

std::string family_name(const Document& doc, const Element& e) {
  const ElementType* t = doc.find_type(type_of(e));
  const std::string material = t ? t->material + " " : "";
  const bool round = t && t->profile.kind == ProfileKind::Circle;
  switch (e.category()) {
    case Category::Column: return material + (round ? "Round Column" : "Rectangular Column");
    case Category::Beam: return material + (round ? "Round Beam" : "Rectangular Beam");
    case Category::Slab: return material + "Floor";
    case Category::Wall: return material + "Wall";
    case Category::Level: return "Level";
    case Category::Grid: return "Grid";
  }
  return {};
}

const char* category_title(Category c) {
  switch (c) {
    case Category::Column: return "Structural Columns";
    case Category::Beam: return "Structural Framing";
    case Category::Slab: return "Floors";
    case Category::Wall: return "Walls";
    case Category::Level: return "Levels";
    case Category::Grid: return "Grids";
  }
  return "";
}

std::vector<std::string> types_of(const Document& doc, Category c) {
  std::vector<std::string> out;
  for (const auto& [name, t] : doc.types())
    if (t.category == c) out.push_back(name);
  return out;
}

std::size_t count_of_type(const Document& doc, const std::string& type) {
  const auto all = doc.elements();
  return std::size_t(std::count_if(all.begin(), all.end(), [&](const Element* e) { return type_of(*e) == type; }));
}

std::vector<PropertyRow> property_rows(const Document& doc, const std::vector<ElementId>& ids) {
  const Datums datums(doc);
  std::vector<PropertyRow> rows;
  bool first = true;
  for (ElementId id : ids) {
    const Element* e = doc.find(id);
    if (!e) continue;
    auto other = rows_of(doc, datums, *e);
    if (std::exchange(first, false)) {
      rows = std::move(other);
      continue;
    }
    // Keep the rows all of them have; the grid offsets are named after each element's own grid lines.
    std::erase_if(rows, [&](PropertyRow& r) {
      auto same = std::find_if(other.begin(), other.end(), [&](const PropertyRow& o) { return r.field.empty() ? o.label == r.label : o.field == r.field; });
      if (same == other.end()) return true;
      if (same->label != r.label) r.label = r.field == "grid_dx" ? "Offset from Grid (X)" : "Offset from Grid (Y)";
      if (same->value != r.value) r.varies = true, r.value.clear();
      return false;
    });
  }
  return rows;
}

void set_property(Document& doc, const std::vector<ElementId>& ids, const std::string& field, const std::string& value) {
  const Datums datums(doc);
  in_user_step(doc, [&] {
    for (ElementId id : ids) {
      const Element* e = doc.find(id);
      if (!e) continue;
      ElementData data = e->data;
      Provenance p = e->provenance;
      bool known = false;
      if (field == "status") {
        p.status = status_from_string(value);
        if (p.status == Status::Verified) p.confidence = 1;
        known = true;
      }
      std::visit([&](auto& d) {
        auto text = [&](const char* name, std::string& target) {
          if (field == name) target = value, known = true;
        };
        auto real = [&](const char* name, double& target) {
          if (field == name) target = parse(value), known = true;
        };
        if constexpr (requires { d.type; }) text("type", d.type);
        if constexpr (requires { d.base_level; }) text("base_level", d.base_level), text("top_level", d.top_level);
        if constexpr (requires { d.level; }) text("level", d.level);
        if constexpr (requires { d.top_offset; }) real("top_offset", d.top_offset);
        if constexpr (requires { d.rotation_deg; }) real("rotation_deg", d.rotation_deg);
        if constexpr (requires { d.elevation; }) real("elevation", d.elevation);
        if constexpr (requires { d.position; }) {
          real("x", d.position.x);
          real("y", d.position.y);
          if (field == "grid_dx" || field == "grid_dy") {
            const NearGrid n = near_grid(datums, d.position);
            if (!n.ok()) throw ModelError("there is no grid here to measure from");
            if (field == "grid_dx") d.position.x += parse(value) - n.dx;
            else d.position.y += parse(value) - n.dy;
            known = true;
          }
        }
      }, data);
      if (!known) throw ModelError(std::format("'{}' cannot be edited here", field));
      if (field != "status") {
        p.status = Status::Verified;
        p.confidence = 1;
      }
      // One note per field: the user's word outranks what the agent reads later.
      const std::string note = std::format("{} = {} (edited in Properties)", field, value);
      std::erase_if(p.evidence, [&](const Evidence& ev) { return ev.sheet_id == "user" && ev.quote.starts_with(field + " = "); });
      Evidence said;
      said.sheet_id = "user";
      said.quote = note;
      p.evidence.push_back(said);
      doc.update(id, std::move(data), std::move(p));
    }
  });
}

std::vector<PropertyRow> type_rows(const Document& doc, const std::string& type) {
  std::vector<PropertyRow> r;
  const ElementType* t = doc.find_type(type);
  if (!t) return r;
  auto size = [&](const char* label, double v, const char* field) { r.push_back({"Dimensions", label, number(v, 1), "mm", field, Edit::Number}); };
  if (t->profile.kind == ProfileKind::Rectangle) size("Width", t->profile.width, "width"), size("Depth", t->profile.depth, "depth");
  if (t->profile.kind == ProfileKind::Circle) size("Diameter", t->profile.diameter, "diameter");
  if (t->profile.kind == ProfileKind::Thickness) size("Thickness", t->profile.thickness, "thickness");
  std::vector<std::string> materials{"Concrete", "Steel"};
  if (std::find(materials.begin(), materials.end(), t->material) == materials.end()) materials.push_back(t->material);
  r.push_back({"Materials and Finishes", "Structural Material", t->material, "", "material", Edit::Choice, materials});
  return r;
}

void set_type_property(Document& doc, const std::string& type, const std::string& field, const std::string& value) {
  const ElementType* t = doc.find_type(type);
  if (!t) throw ModelError(std::format("type '{}' does not exist", type));
  ElementType changed = *t;
  if (field == "material") {
    changed.material = value;
  } else {
    double* target = field == "width" ? &changed.profile.width : field == "depth" ? &changed.profile.depth : field == "diameter" ? &changed.profile.diameter
                     : field == "thickness" ? &changed.profile.thickness : nullptr;
    if (!target) throw ModelError(std::format("'{}' cannot be edited here", field));
    const double v = parse(value);
    if (v <= 0) throw ModelError("a size must be more than 0");
    *target = v;
  }
  changed.by_user = true;
  in_user_step(doc, [&] { doc.define_type(changed); });
}

}  // namespace mcc::model
