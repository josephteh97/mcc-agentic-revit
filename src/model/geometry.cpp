#include "model/geometry.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>

namespace mcc::model {

namespace {

double signed_area(const std::vector<Vec2>& p) {
  double a = 0;
  for (size_t i = 0, n = p.size(); i < n; ++i) {
    const auto& u = p[i];
    const auto& v = p[(i + 1) % n];
    a += u.x * v.y - v.x * u.y;
  }
  return a / 2;
}

double cross(const Vec2& o, const Vec2& a, const Vec2& b) {
  return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
}

bool point_in_triangle(const Vec2& p, const Vec2& a, const Vec2& b, const Vec2& c) {
  double d1 = cross(a, b, p), d2 = cross(b, c, p), d3 = cross(c, a, p);
  bool neg = d1 < 0 || d2 < 0 || d3 < 0;
  bool pos = d1 > 0 || d2 > 0 || d3 > 0;
  return !(neg && pos);
}

Vec3f v3(double x, double y, double z) { return {float(x), float(y), float(z)}; }

// Rectangle footprint centred on `c`, `w` along local X, `d` along local Y, rotated by `deg`.
std::vector<Vec2> rect_footprint(Vec2 c, double w, double d, double deg) {
  double r = deg * std::numbers::pi / 180.0, cs = std::cos(r), sn = std::sin(r);
  std::vector<Vec2> out;
  for (auto [lx, ly] : {std::pair{-w / 2, -d / 2}, {w / 2, -d / 2}, {w / 2, d / 2}, {-w / 2, d / 2}})
    out.push_back({c.x + lx * cs - ly * sn, c.y + lx * sn + ly * cs});
  return out;
}

std::vector<Vec2> circle_footprint(Vec2 c, double diameter, int segments = 24) {
  std::vector<Vec2> out;
  for (int i = 0; i < segments; ++i) {
    double a = 2 * std::numbers::pi * i / segments;
    out.push_back({c.x + diameter / 2 * std::cos(a), c.y + diameter / 2 * std::sin(a)});
  }
  return out;
}

// Footprint of a straight member of width `w` running from a to b.
std::vector<Vec2> band_footprint(Vec2 a, Vec2 b, double w) {
  double dx = b.x - a.x, dy = b.y - a.y, len = std::hypot(dx, dy);
  double nx = -dy / len * w / 2, ny = dx / len * w / 2;
  return {{a.x - nx, a.y - ny}, {b.x - nx, b.y - ny}, {b.x + nx, b.y + ny}, {a.x + nx, a.y + ny}};
}

}  // namespace

void Aabb::add(const Vec3f& p) {
  min = {std::min(min.x, p.x), std::min(min.y, p.y), std::min(min.z, p.z)};
  max = {std::max(max.x, p.x), std::max(max.y, p.y), std::max(max.z, p.z)};
}

std::vector<std::array<std::uint32_t, 3>> triangulate(const std::vector<Vec2>& polygon) {
  std::vector<std::array<std::uint32_t, 3>> tris;
  const size_t n = polygon.size();
  if (n < 3) return tris;
  std::vector<std::uint32_t> idx(n);
  for (size_t i = 0; i < n; ++i) idx[i] = std::uint32_t(i);
  bool ccw = signed_area(polygon) > 0;
  if (!ccw) std::reverse(idx.begin(), idx.end());

  size_t guard = 0;
  while (idx.size() > 3 && guard++ < n * n) {
    bool clipped = false;
    for (size_t i = 0; i < idx.size(); ++i) {
      auto ia = idx[(i + idx.size() - 1) % idx.size()], ib = idx[i], ic = idx[(i + 1) % idx.size()];
      const Vec2 &a = polygon[ia], &b = polygon[ib], &c = polygon[ic];
      if (cross(a, b, c) <= 0) continue;  // reflex or degenerate
      bool contains = false;
      for (auto j : idx) {
        if (j == ia || j == ib || j == ic) continue;
        if (point_in_triangle(polygon[j], a, b, c)) { contains = true; break; }
      }
      if (contains) continue;
      tris.push_back({ia, ib, ic});
      idx.erase(idx.begin() + i);
      clipped = true;
      break;
    }
    if (!clipped) break;  // not a simple polygon; return what we have
  }
  if (idx.size() == 3) tris.push_back({idx[0], idx[1], idx[2]});
  return tris;
}

void append_prism(ElementMesh& m, const std::vector<Vec2>& fp, double z0, double z1) {
  auto add = [&](Vec3f p, Vec3f nrm) {
    m.vertices.push_back({p, nrm});
    m.bounds.add(p);
    return std::uint32_t(m.vertices.size() - 1);
  };
  const bool ccw = signed_area(fp) > 0;
  const size_t n = fp.size();
  // sides
  for (size_t i = 0; i < n; ++i) {
    Vec2 a = fp[i], b = fp[(i + 1) % n];
    if (!ccw) std::swap(a, b);
    double dx = b.x - a.x, dy = b.y - a.y, len = std::hypot(dx, dy);
    if (len == 0) continue;
    Vec3f nrm = v3(dy / len, -dx / len, 0);
    auto i0 = add(v3(a.x, a.y, z0), nrm), i1 = add(v3(b.x, b.y, z0), nrm);
    auto i2 = add(v3(b.x, b.y, z1), nrm), i3 = add(v3(a.x, a.y, z1), nrm);
    m.indices.insert(m.indices.end(), {i0, i1, i2, i0, i2, i3});
  }
  // caps
  auto tris = triangulate(fp);
  std::uint32_t top0 = std::uint32_t(m.vertices.size());
  for (auto& p : fp) add(v3(p.x, p.y, z1), {0, 0, 1});
  std::uint32_t bot0 = std::uint32_t(m.vertices.size());
  for (auto& p : fp) add(v3(p.x, p.y, z0), {0, 0, -1});
  for (auto [a, b, c] : tris) {
    if (!ccw) std::swap(b, c);  // triangulate() returns CCW triangles relative to the original order
    m.indices.insert(m.indices.end(), {top0 + a, top0 + b, top0 + c});
    m.indices.insert(m.indices.end(), {bot0 + a, bot0 + c, bot0 + b});
  }
}

SceneGeometry build_scene(const Document& doc) {
  SceneGeometry scene;
  auto elev = [&](const std::string& lv) { return doc.find_level(lv)->elevation; };
  auto profile = [&](const std::string& type) -> const Profile& { return doc.find_type(type)->profile; };
  double ground = 0;
  bool have_level = false;
  for (const Element* e : doc.elements(Category::Level)) {
    double z = std::get<Level>(e->data).elevation;
    ground = have_level ? std::min(ground, z) : z;
    have_level = true;
  }

  for (const Element* e : doc.elements()) {
    ElementMesh m;
    m.id = e->id;
    m.category = e->category();
    m.status = e->provenance.status;
    try {
      if (const auto* c = std::get_if<Column>(&e->data)) {
        const Profile& p = profile(c->type);
        auto fp = p.kind == ProfileKind::Circle ? circle_footprint(c->position, p.diameter)
                                                : rect_footprint(c->position, p.width, p.depth, c->rotation_deg);
        append_prism(m, fp, elev(c->base_level), elev(c->top_level));
        m.level = c->base_level;
      } else if (const auto* b = std::get_if<Beam>(&e->data)) {
        const Profile& p = profile(b->type);
        double w = p.kind == ProfileKind::Circle ? p.diameter : p.width;
        double d = p.kind == ProfileKind::Circle ? p.diameter : p.depth;
        double top = elev(b->level) + b->top_offset;
        append_prism(m, band_footprint(b->start, b->end, w), top - d, top);
        m.level = b->level;
      } else if (const auto* s = std::get_if<Slab>(&e->data)) {
        double top = elev(s->level);
        append_prism(m, s->boundary, top - profile(s->type).thickness, top);
        m.level = s->level;
      } else if (const auto* w = std::get_if<Wall>(&e->data)) {
        append_prism(m, band_footprint(w->start, w->end, profile(w->type).thickness), elev(w->base_level),
                     elev(w->top_level));
        m.level = w->base_level;
      } else if (const auto* g = std::get_if<Grid>(&e->data)) {
        scene.grids.push_back({e->id, g->label, v3(g->start.x, g->start.y, ground), v3(g->end.x, g->end.y, ground)});
        scene.bounds.add(scene.grids.back().a);
        scene.bounds.add(scene.grids.back().b);
        continue;
      } else {
        continue;  // levels have no geometry
      }
    } catch (const std::exception& ex) {
      scene.warnings.push_back(std::format("element {}: {}", e->id, ex.what()));
      continue;
    }
    if (m.bounds.valid()) {
      scene.bounds.add(m.bounds.min);
      scene.bounds.add(m.bounds.max);
    }
    scene.meshes.push_back(std::move(m));
  }
  return scene;
}

}  // namespace mcc::model
