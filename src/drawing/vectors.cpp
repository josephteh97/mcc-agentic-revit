#include "drawing/vectors.hpp"

#include <fpdf_edit.h>
#include <fpdfview.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>
#include <regex>
#include <tuple>
#include <unordered_map>

namespace mcc::drawing {

namespace {

double dist(Point a, Point b) { return std::hypot(a.x - b.x, a.y - b.y); }
double degrees(double rad) { return rad * 180 / std::numbers::pi; }

struct Affine {
  double a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
  Point operator()(double x, double y) const { return {a * x + c * y + e, b * x + d * y + f}; }
  Affine after(const FS_MATRIX& m) const {  // m first, then this
    return {a * m.a + c * m.b, b * m.a + d * m.b, a * m.c + c * m.d, b * m.c + d * m.d, a * m.e + c * m.f + e, b * m.e + d * m.f + f};
  }
};

// Rectangle through four corners in order; nullopt when they do not form one.
std::optional<VectorShape> as_rectangle(Point p0, Point p1, Point p2, Point p3) {
  const double w = dist(p0, p1), h = dist(p1, p2);
  if (w < 0.2 || h < 0.2) return std::nullopt;
  const double tol = std::max(0.3, 0.02 * std::max(w, h));
  if (std::abs(w - dist(p2, p3)) > tol || std::abs(h - dist(p3, p0)) > tol) return std::nullopt;
  if (std::abs(dist(p0, p2) - dist(p1, p3)) > tol) return std::nullopt;  // equal diagonals: right angles
  VectorShape s;
  s.centre = {(p0.x + p1.x + p2.x + p3.x) / 4, (p0.y + p1.y + p2.y + p3.y) / 4};
  s.width = w;
  s.height = h;
  double angle = degrees(std::atan2(p1.y - p0.y, p1.x - p0.x));
  for (; angle <= -45; angle += 90) std::swap(s.width, s.height);
  for (; angle > 45; angle -= 90) std::swap(s.width, s.height);
  s.angle_deg = std::abs(angle) < 0.5 ? 0 : angle;
  return s;
}

struct Outline {
  std::vector<Point> pts;  // corners, or the ends of the curves
  int lines = 0, curves = 0;
  bool closed = false;
};

std::vector<Outline> outlines(FPDF_PAGEOBJECT obj, const Affine& to_sheet) {
  std::vector<Outline> out;
  int control = 0;  // a curve comes as two control points and its end
  const int n = FPDFPath_CountSegments(obj);
  for (int i = 0; i < n; ++i) {
    FPDF_PATHSEGMENT seg = FPDFPath_GetPathSegment(obj, i);
    float x = 0, y = 0;
    if (!FPDFPathSegment_GetPoint(seg, &x, &y)) continue;
    const Point p = to_sheet(x, y);
    const int type = FPDFPathSegment_GetType(seg);
    if (type == FPDF_SEGMENT_MOVETO || out.empty()) {
      out.push_back({{p}});
      control = 0;
    } else if (type == FPDF_SEGMENT_LINETO) {
      out.back().pts.push_back(p);
      ++out.back().lines;
    } else if (++control % 3 == 0) {
      out.back().pts.push_back(p);
      ++out.back().curves;
    }
    if (FPDFPathSegment_GetClose(seg)) out.back().closed = true;
  }
  for (auto& o : out)
    if (o.pts.size() > 2 && dist(o.pts.front(), o.pts.back()) < 0.2) {
      o.pts.pop_back();
      o.closed = true;
    }
  return out;
}

void read_path(FPDF_PAGEOBJECT obj, const Affine& page_to_sheet, SheetVectors& out) {
  FS_MATRIX m{1, 0, 0, 1, 0, 0};
  FPDFPageObj_GetMatrix(obj, &m);
  int fill = 0;
  FPDF_BOOL stroke = 0;
  FPDFPath_GetDrawMode(obj, &fill, &stroke);
  unsigned r = 0, g = 0, b = 0, alpha = 255;
  if (fill && FPDFPageObj_GetFillColor(obj, &r, &g, &b, &alpha) && std::min({r, g, b}) > 245) fill = 0;  // a mask behind text
  if (!fill && !stroke) return;
  const bool light = stroke && FPDFPageObj_GetStrokeColor(obj, &r, &g, &b, &alpha) && std::min({r, g, b}) > 140;
  for (const Outline& o : outlines(obj, page_to_sheet.after(m))) {
    const auto& p = o.pts;
    if (p.size() < 2) continue;
    if (o.curves == 0) {
      if ((o.closed || fill) && p.size() == 4)
        if (auto s = as_rectangle(p[0], p[1], p[2], p[3])) {
          s->filled = fill != 0;
          out.shapes.push_back(*s);
        }
      if (stroke) {
        for (std::size_t i = 0; i + 1 < p.size(); ++i) out.segments.push_back({p[i], p[i + 1], light});
        if (o.closed && p.size() > 2) out.segments.push_back({p.back(), p.front(), light});
      }
    } else if (o.lines == 0 && o.closed && p.size() >= 3) {
      Point c;
      for (Point q : p) c = {c.x + q.x / double(p.size()), c.y + q.y / double(p.size())};
      const double radius = dist(c, p[0]);
      if (radius > 0.3 && std::all_of(p.begin(), p.end(), [&](Point q) { return std::abs(dist(c, q) - radius) < std::max(0.2, 0.03 * radius); }))
        out.shapes.push_back({VectorShape::Kind::Circle, c, 2 * radius, 2 * radius, 0, fill != 0});
    }
  }
}

void read_object(FPDF_PAGEOBJECT obj, const Affine& page_to_sheet, int depth, SheetVectors& out) {
  const int type = FPDFPageObj_GetType(obj);
  if (type == FPDF_PAGEOBJ_PATH) return read_path(obj, page_to_sheet, out);
  if (type != FPDF_PAGEOBJ_FORM || depth > 8) return;
  FS_MATRIX m{1, 0, 0, 1, 0, 0};
  FPDFPageObj_GetMatrix(obj, &m);
  const Affine inner = page_to_sheet.after(m);
  const int n = FPDFFormObj_CountObjects(obj);
  for (int i = 0; i < n; ++i) read_object(FPDFFormObj_GetObject(obj, i), inner, depth + 1, out);
}

// ---- lines ----

// Pieces of one horizontal or vertical line, joined across dashes.
struct Run {
  bool vertical = false;
  double at = 0;          // x of a vertical line, y of a horizontal one
  double from = 0, to = 0;
  double length() const { return to - from; }
  Point point(double along) const { return vertical ? Point{at, along} : Point{along, at}; }
};

std::vector<Run> runs(const std::vector<Segment>& segments, bool with_light) {
  constexpr double kSameLine = 0.15, kDashGap = 7;  // points: what a plotter draws, whatever the scale
  std::vector<Run> pieces;
  for (const auto& s : segments) {
    if (s.light && !with_light) continue;
    const double dx = std::abs(s.a.x - s.b.x), dy = std::abs(s.a.y - s.b.y);
    if (dx < 0.1 && dy > 0.5) pieces.push_back({true, (s.a.x + s.b.x) / 2, std::min(s.a.y, s.b.y), std::max(s.a.y, s.b.y)});
    else if (dy < 0.1 && dx > 0.5) pieces.push_back({false, (s.a.y + s.b.y) / 2, std::min(s.a.x, s.b.x), std::max(s.a.x, s.b.x)});
  }
  auto bucket = [&](const Run& r) { return std::llround(r.at / kSameLine); };
  std::sort(pieces.begin(), pieces.end(), [&](const Run& x, const Run& y) {
    return std::tuple(x.vertical, bucket(x), x.from) < std::tuple(y.vertical, bucket(y), y.from);
  });
  std::vector<Run> out;
  for (const Run& p : pieces) {
    if (!out.empty() && out.back().vertical == p.vertical && bucket(out.back()) == bucket(p) && p.from - out.back().to <= kDashGap)
      out.back().to = std::max(out.back().to, p.to);
    else out.push_back(p);
  }
  return out;
}

// A beam ends at its columns, but its dashes seem to run on across them: cut there.
std::vector<Run> cut_at(const std::vector<Run>& lines, const std::vector<VectorShape>& columns) {
  std::vector<Run> out;
  for (const Run& l : lines) {
    std::vector<std::pair<double, double>> gaps;
    for (const auto& c : columns) {
      const Rect r = c.bbox();
      const int across = l.vertical ? 0 : 1, along = 1 - across;
      if (l.at > r[across] - 0.6 && l.at < r[across + 2] + 0.6 && r[along + 2] > l.from && r[along] < l.to) gaps.push_back({r[along], r[along + 2]});
    }
    std::sort(gaps.begin(), gaps.end());
    double from = l.from;
    for (auto [a, b] : gaps) {
      if (a - from > 0.5) out.push_back({l.vertical, l.at, from, a});
      from = std::max(from, b);
    }
    if (l.to - from > 0.5) out.push_back({l.vertical, l.at, from, l.to});
  }
  return out;
}

double middle(const Rect& r, int axis) { return (r[axis] + r[axis + 2]) / 2; }
Point middle(const Rect& r) { return {middle(r, 0), middle(r, 1)}; }
bool inside(const Rect& r, Point p, double margin = 0) {
  return p.x >= r[0] - margin && p.x <= r[2] + margin && p.y >= r[1] - margin && p.y <= r[3] + margin;
}

// How far a point is from a shape's outline (0 inside).
double gap(const VectorShape& s, Point p) {
  const Rect r = s.bbox();
  return std::hypot(std::max({r[0] - p.x, 0.0, p.x - r[2]}), std::max({r[1] - p.y, 0.0, p.y - r[3]}));
}

const FrameLine& nearest(const std::vector<FrameLine>& lines, double pt) {
  return *std::min_element(lines.begin(), lines.end(), [&](auto& a, auto& b) { return std::abs(a.pt - pt) < std::abs(b.pt - pt); });
}

std::string first_match(const std::string& text, const std::regex& re) {
  std::smatch m;
  return std::regex_search(text, m, re) ? m[1].str() : std::string{};
}

const std::regex& size_text() {
  static const std::regex re(R"((\d{3,4}\s*(?:\(w\))?\s*[xX]\s*\d{3,4}(?:\s*\(h\))?|\d{3,4}\s*(?:DIA|dia|\xC3\x98|\xE2\x8C\x80|\xC3\xB8)))");
  return re;
}

}  // namespace

SheetVectors read_page_vectors(void* pdfium_page, double width_pt, double height_pt) {
  auto page = static_cast<FPDF_PAGE>(pdfium_page);
  // Page space (y up, unrotated) to sheet points: read the mapping off PDFium at 1000 px per point.
  const int w = int(std::lround(width_pt * 1000)), h = int(std::lround(height_pt * 1000));
  auto at = [&](double x, double y) {
    int px = 0, py = 0;
    FPDF_PageToDevice(page, 0, 0, w, h, 0, x, y, &px, &py);
    return Point{px / 1000.0, py / 1000.0};
  };
  const Point o = at(0, 0), x = at(1000, 0), y = at(0, 1000);
  const Affine t{(x.x - o.x) / 1000, (x.y - o.y) / 1000, (y.x - o.x) / 1000, (y.y - o.y) / 1000, o.x, o.y};
  SheetVectors out;
  const int n = FPDFPage_CountObjects(page);
  for (int i = 0; i < n; ++i) read_object(FPDFPage_GetObject(page, i), t, 0, out);
  for (const auto& loose : {rectangles_from_segments(out.segments), circles_from_segments(out.segments)})
    out.shapes.insert(out.shapes.end(), loose.begin(), loose.end());
  return out;
}

Rect VectorShape::bbox() const {
  const double a = angle_deg * std::numbers::pi / 180;
  const double hw = kind == Kind::Circle ? width / 2 : (std::abs(width * std::cos(a)) + std::abs(height * std::sin(a))) / 2;
  const double hh = kind == Kind::Circle ? width / 2 : (std::abs(width * std::sin(a)) + std::abs(height * std::cos(a))) / 2;
  return {centre.x - hw, centre.y - hh, centre.x + hw, centre.y + hh};
}

std::vector<VectorShape> rectangles_from_segments(const std::vector<Segment>& segments, double min_side, double max_side) {
  // Walk side by side round the corner points: a -> b -> c -> d -> a, turning the same way.
  constexpr double kCell = 0.5, kTouch = 0.3;
  struct End {
    Point from, to;
  };
  auto key = [](std::int64_t x, std::int64_t y) { return x * 1'000'003 + y; };
  std::unordered_map<std::int64_t, std::vector<End>> ends;
  for (const auto& s : segments) {
    const double len = dist(s.a, s.b);
    if (len < min_side || len > max_side) continue;
    for (const End& e : {End{s.a, s.b}, End{s.b, s.a}}) ends[key(std::llround(e.from.x / kCell), std::llround(e.from.y / kCell))].push_back(e);
  }
  auto from = [&](Point p, auto&& visit) {
    const auto cx = std::llround(p.x / kCell), cy = std::llround(p.y / kCell);
    for (auto i = cx - 1; i <= cx + 1; ++i)
      for (auto j = cy - 1; j <= cy + 1; ++j)
        if (auto it = ends.find(key(i, j)); it != ends.end())
          for (const End& e : it->second)
            if (dist(e.from, p) <= kTouch) visit(e.to);
  };
  auto right_turn = [](Point a, Point b, Point c) {
    const double ux = b.x - a.x, uy = b.y - a.y, vx = c.x - b.x, vy = c.y - b.y;
    const double lu = std::hypot(ux, uy), lv = std::hypot(vx, vy);
    return std::abs(ux * vx + uy * vy) < 0.05 * lu * lv && ux * vy - uy * vx > 0;
  };
  std::map<std::array<std::int64_t, 4>, VectorShape> found;  // each rectangle is met from all four corners
  for (const auto& [cell, list] : ends)
    for (const End& ab : list)
      from(ab.to, [&](Point c) {
        if (!right_turn(ab.from, ab.to, c)) return;
        from(c, [&](Point d) {
          if (!right_turn(ab.to, c, d)) return;
          from(d, [&](Point back) {
            if (dist(back, ab.from) > kTouch) return;
            if (auto s = as_rectangle(ab.from, ab.to, c, d))
              found.try_emplace({std::llround(s->centre.x * 2), std::llround(s->centre.y * 2), std::llround(s->width), std::llround(s->height)}, *s);
          });
        });
      });
  std::vector<VectorShape> out;
  for (auto& [k, s] : found) out.push_back(s);
  return out;
}

std::vector<VectorShape> circles_from_segments(const std::vector<Segment>& segments, double min_diameter, double max_diameter) {
  // A round column is often plotted as a ring of short strokes: follow them while they keep turning the same way.
  constexpr double kCell = 0.5, kTouch = 0.3;
  struct End {
    Point from, to;
    std::size_t segment;
  };
  auto key = [](std::int64_t x, std::int64_t y) { return x * 1'000'003 + y; };
  std::unordered_map<std::int64_t, std::vector<End>> ends;
  const double max_stroke = max_diameter * 0.6;
  for (std::size_t i = 0; i < segments.size(); ++i) {
    const auto& s = segments[i];
    if (const double len = dist(s.a, s.b); len < 0.15 || len > max_stroke) continue;
    for (const End& e : {End{s.a, s.b, i}, End{s.b, s.a, i}}) ends[key(std::llround(e.from.x / kCell), std::llround(e.from.y / kCell))].push_back(e);
  }
  std::vector<bool> used(segments.size(), false);
  std::vector<VectorShape> out;
  for (std::size_t i = 0; i < segments.size(); ++i) {
    const double first = dist(segments[i].a, segments[i].b);
    if (used[i] || first < 0.15 || first > max_stroke) continue;
    for (const bool flip : {false, true}) {
      std::vector<Point> ring{flip ? segments[i].b : segments[i].a, flip ? segments[i].a : segments[i].b};
      std::vector<std::size_t> path{i};
      double turned = 0;
      while (path.size() <= 72 && dist(ring.back(), ring.front()) > kTouch) {
        const Point a = ring[ring.size() - 2], b = ring.back();
        const End* next = nullptr;
        double next_turn = 0;
        const auto cx = std::llround(b.x / kCell), cy = std::llround(b.y / kCell);
        for (auto x = cx - 1; x <= cx + 1; ++x)
          for (auto y = cy - 1; y <= cy + 1; ++y) {
            auto it = ends.find(key(x, y));
            if (it == ends.end()) continue;
            for (const End& e : it->second) {
              if (dist(e.from, b) > kTouch || std::find(path.begin(), path.end(), e.segment) != path.end()) continue;
              const double turn = degrees(std::remainder(std::atan2(e.to.y - b.y, e.to.x - b.x) - std::atan2(b.y - a.y, b.x - a.x), 2 * std::numbers::pi));
              if (turn > 3 && turn < 62 && (!next || turn < next_turn)) next = &e, next_turn = turn;
            }
          }
        if (!next) break;
        ring.push_back(next->to);
        path.push_back(next->segment);
        turned += next_turn;
      }
      if (path.size() < 6 || dist(ring.back(), ring.front()) > kTouch || turned < 250 || turned > 365) continue;
      ring.pop_back();
      Rect r{1e18, 1e18, -1e18, -1e18};
      for (Point q : ring) r = {std::min(r[0], q.x), std::min(r[1], q.y), std::max(r[2], q.x), std::max(r[3], q.y)};
      const Point c{(r[0] + r[2]) / 2, (r[1] + r[3]) / 2};
      const double d = (r[2] - r[0] + r[3] - r[1]) / 2;
      if (d < min_diameter || d > max_diameter) continue;
      if (!std::all_of(ring.begin(), ring.end(), [&](Point q) { return std::abs(dist(c, q) - d / 2) < std::max(0.25, 0.08 * d); })) continue;
      for (std::size_t s : path) used[s] = true;
      out.push_back({VectorShape::Kind::Circle, c, d, d, 0, false});
      break;
    }
  }
  return out;
}

// ---------------- grid ----------------

SheetFrame sheet_frame(const GridResult& grid, const SheetVectors& vectors) {
  SheetFrame f;
  if (grid.refused) return f;
  // Total drawn length per position. A grid line is drawn over most of the plan, so near the detected position
  // the longest line is the grid line. The detector's error is much the same for neighbouring lines (its picture is
  // scaled), so a second, narrower look around the usual shift keeps a long beam edge from being taken instead.
  std::map<long long, double> drawn[2];
  constexpr double kCell = 0.06;
  auto cell = [](double at) { return std::llround(at / kCell); };
  for (const Segment& s : vectors.segments) {
    const double dx = std::abs(s.a.x - s.b.x), dy = std::abs(s.a.y - s.b.y);
    if (dx < 0.1 && dy > 1) drawn[0][cell((s.a.x + s.b.x) / 2)] += dy;
    if (dy < 0.1 && dx > 1) drawn[1][cell((s.a.y + s.b.y) / 2)] += dx;
  }
  for (char axis : {'V', 'H'}) {
    const auto& d = drawn[axis == 'V' ? 0 : 1];
    std::vector<const DetectedLine*> lines;
    for (const auto& l : grid.lines)
      if (l.axis == axis) lines.push_back(&l);
    std::sort(lines.begin(), lines.end(), [](auto* x, auto* y) { return x->pos_pt < y->pos_pt; });
    double bay = 1e9;
    for (std::size_t i = 1; i < lines.size(); ++i)
      if (const double g = lines[i]->pos_pt - lines[i - 1]->pos_pt; g > 1) bay = std::min(bay, g);
    auto longest = [&](const DetectedLine& l, double around, double reach) -> std::optional<double> {
      double best = 0.15 * std::abs(l.ext1_pt - l.ext0_pt);
      std::optional<double> at;
      for (auto it = d.lower_bound(cell(around - reach)); it != d.end() && it->first <= cell(around + reach); ++it)
        if (it->second > best) best = it->second, at = double(it->first) * kCell;
      return at;
    };
    std::vector<double> shift(lines.size(), std::nan(""));
    for (std::size_t i = 0; i < lines.size(); ++i)
      if (auto at = longest(*lines[i], lines[i]->pos_pt, std::min(4.0, bay / 6))) shift[i] = *at - lines[i]->pos_pt;
    for (std::size_t i = 0; i < lines.size(); ++i) {
      std::vector<double> shifts;
      for (std::size_t k = i < 3 ? 0 : i - 3; k < std::min(lines.size(), i + 4); ++k)
        if (!std::isnan(shift[k])) shifts.push_back(shift[k]);
      std::sort(shifts.begin(), shifts.end());
      const double expected = lines[i]->pos_pt + (shifts.empty() ? 0 : shifts[shifts.size() / 2]);
      // Nothing drawn there: the line found first, unless it is so far off that it is something else.
      const double own = std::isnan(shift[i]) ? expected : lines[i]->pos_pt + shift[i];
      const double fallback = std::abs(own - expected) <= 1.5 ? own : expected;
      (axis == 'V' ? f.v : f.h).push_back({lines[i]->label, longest(*lines[i], expected, 0.7).value_or(fallback)});
    }
  }
  // Scale: the middle value over all neighbouring lines, so one misread bay does not bend it.
  std::vector<double> ratios;
  for (char axis : {'V', 'H'}) {
    std::vector<std::pair<double, double>> both;  // pt, mm
    for (const FrameLine& l : axis == 'V' ? f.v : f.h)
      for (const ModelGridLine& m : grid.model)
        if (m.axis == axis && m.label == l.label) both.push_back({l.pt, m.start[axis == 'V' ? 0 : 1]});
    for (std::size_t i = 1; i < both.size(); ++i)
      if (const double pt = std::abs(both[i].first - both[i - 1].first); pt > 1) ratios.push_back(std::abs(both[i].second - both[i - 1].second) / pt);
  }
  std::sort(ratios.begin(), ratios.end());
  if (!ratios.empty()) f.mm_per_pt = ratios[ratios.size() / 2];
  f.precision_mm = std::max(25.0, 0.25 * f.mm_per_pt);
  return f;
}

GridSpot spot(const SheetFrame& f, Point p) {
  const FrameLine &v = nearest(f.v, p.x), &h = nearest(f.h, p.y);
  auto offset = [&](double pt) {
    const double mm = pt * f.mm_per_pt;
    return std::abs(mm) <= f.precision_mm ? 0.0 : std::round(mm / 5) * 5;
  };
  return {v.label, h.label, offset(p.x - v.pt), offset(h.pt - p.y)};  // sheet y runs down, model y up
}

// ---------------- elements ----------------

namespace {

struct Mark {
  std::string mark, size;
  const TextSpan* span = nullptr;
  bool used = false;
};

std::vector<Mark> marks_in(const std::vector<TextSpan>& text, const std::regex& mark, std::optional<Rect> region) {
  std::vector<Mark> out;
  for (const auto& t : text) {
    if (region && !inside(*region, middle(t.bbox))) continue;
    Mark m{first_match(t.text, mark), first_match(t.text, size_text()), &t};
    if (!m.mark.empty() || !m.size.empty()) out.push_back(m);
  }
  return out;
}

bool on_plan(const SheetFrame& f, Point p) {
  auto [x0, x1] = std::minmax_element(f.v.begin(), f.v.end(), [](auto& a, auto& b) { return a.pt < b.pt; });
  auto [y0, y1] = std::minmax_element(f.h.begin(), f.h.end(), [](auto& a, auto& b) { return a.pt < b.pt; });
  const double margin = 5000 / f.mm_per_pt;
  return inside({x0->pt, y0->pt, x1->pt, y1->pt}, p, margin);
}

// Shapes the size of a column. A column inside its pad, or drawn twice, shares one centre: keep one of them.
std::vector<VectorShape> column_shapes(const SheetVectors& vectors, const SheetFrame& f, std::optional<Rect> region) {
  std::vector<VectorShape> shapes;
  auto better = [](const VectorShape& a, const VectorShape& b) {
    if (a.filled != b.filled) return a.filled;
    if (a.kind != b.kind) return a.kind == VectorShape::Kind::Circle;
    return a.width * a.height < b.width * b.height;
  };
  for (const auto& s : vectors.shapes) {
    const double short_side = std::min(s.width, s.height) * f.mm_per_pt, long_side = std::max(s.width, s.height) * f.mm_per_pt;
    if (short_side < 180 || long_side > 3000 || long_side > 4 * short_side || !on_plan(f, s.centre)) continue;
    if (region && !inside(*region, s.centre)) continue;
    auto same = std::find_if(shapes.begin(), shapes.end(), [&](const VectorShape& o) { return dist(o.centre, s.centre) < 0.6; });
    if (same == shapes.end()) shapes.push_back(s);
    else if (better(s, *same)) *same = s;
  }
  return shapes;
}

// Drawn as a column beyond doubt; a plain outline may be an opening or a piece of furniture.
bool solid(const VectorShape& s) { return s.filled || s.kind == VectorShape::Kind::Circle; }

LocateResult locate_columns(const std::vector<TextSpan>& text, const SheetVectors& vectors, const SheetFrame& f, std::optional<Rect> region) {
  static const std::regex kMark(R"(^\W*((?:[A-Z]{1,3}-)?\d?[A-Z]{0,2}C\d+[A-Za-z]?)\b)");
  std::vector<VectorShape> shapes = column_shapes(vectors, f, region);
  // Pair marks with shapes, solid ones first, then the closest; then the same for sizes written as a text of their own.
  std::vector<Mark> marks = marks_in(text, kMark, region);
  std::vector<LocatedElement> found(shapes.size());
  for (const bool sizes : {false, true}) {
    struct Pair {
      double d;
      std::size_t m, s;
    };
    std::vector<Pair> pairs;
    for (std::size_t m = 0; m < marks.size(); ++m) {
      if (marks[m].mark.empty() != sizes) continue;
      const Point c = middle(marks[m].span->bbox);
      const Rect& b = marks[m].span->bbox;
      const double reach = 9 + std::max(b[2] - b[0], b[3] - b[1]) / 2;  // marks are written beside their column
      for (std::size_t s = 0; s < shapes.size(); ++s)
        if (const double d = gap(shapes[s], c); d <= reach) pairs.push_back({d, m, s});
    }
    std::sort(pairs.begin(), pairs.end(), [&](const Pair& a, const Pair& b) {
      return std::tuple(!solid(shapes[a.s]), a.d) < std::tuple(!solid(shapes[b.s]), b.d);
    });
    for (const Pair& p : pairs) {
      LocatedElement& e = found[p.s];
      if (marks[p.m].used || !(sizes ? e.size : e.mark).empty()) continue;
      marks[p.m].used = true;
      if (!sizes) e.mark = marks[p.m].mark;
      if (!marks[p.m].size.empty()) e.size = marks[p.m].size;
    }
  }
  LocateResult r;
  for (std::size_t i = 0; i < shapes.size(); ++i) {
    const VectorShape& s = shapes[i];
    LocatedElement& e = found[i];
    if (e.mark.empty() && e.size.empty() && !s.filled) continue;  // an unnamed outline may be anything
    e.at = spot(f, s.centre);
    e.width_mm = std::round(s.width * f.mm_per_pt / 10) * 10;
    e.depth_mm = std::round(s.height * f.mm_per_pt / 10) * 10;
    e.rotation_deg = s.angle_deg == 0 ? 0 : -s.angle_deg;
    e.round = s.kind == VectorShape::Kind::Circle;
    e.bbox = s.bbox();
    r.elements.push_back(e);
  }
  for (const Mark& m : marks)
    if (!m.used && !m.mark.empty() && on_plan(f, middle(m.span->bbox))) r.marks_without_shape.push_back(*m.span);
  return r;
}

// Along its own direction a beam or wall stops at the face of a column: carry it on to the grid line there.
GridSpot line_end(const SheetFrame& f, Point p, bool vertical) {
  GridSpot s = spot(f, p);
  double& along = vertical ? s.dy : s.dx;
  if (std::abs(along) <= 1000) along = 0;
  return s;
}

LocateResult locate_walls(const SheetVectors& vectors, const SheetFrame& f, std::optional<Rect> region) {
  LocateResult r;
  std::vector<VectorShape> seen;
  for (const auto& s : vectors.shapes) {
    if (s.kind != VectorShape::Kind::Rectangle || !s.filled || !on_plan(f, s.centre)) continue;
    if (region && !inside(*region, s.centre)) continue;
    const double thick = std::min(s.width, s.height) * f.mm_per_pt, length = std::max(s.width, s.height) * f.mm_per_pt;
    if (thick < 80 || thick > 700 || length < 800 || length <= 4 * thick) continue;
    if (std::any_of(seen.begin(), seen.end(), [&](auto& o) { return dist(o.centre, s.centre) < 0.4 && std::abs(o.width - s.width) < 0.6; })) continue;
    seen.push_back(s);
    const double a = (s.angle_deg + (s.width >= s.height ? 0 : 90)) * std::numbers::pi / 180, half = std::max(s.width, s.height) / 2;
    const Point d{half * std::cos(a), half * std::sin(a)};
    LocatedElement e;
    e.at = spot(f, {s.centre.x - d.x, s.centre.y - d.y});
    e.end = spot(f, {s.centre.x + d.x, s.centre.y + d.y});
    e.width_mm = std::round(length / 10) * 10;
    e.depth_mm = std::round(thick / 10) * 10;
    e.bbox = s.bbox();
    r.elements.push_back(e);
  }
  return r;
}

LocateResult locate_beams(const std::vector<TextSpan>& text, const SheetVectors& vectors, const SheetFrame& f, std::optional<Rect> region) {
  static const std::regex kMark(R"(\b((?:[A-Z]{1,3}-)?\d*[A-Z]{0,3}B\d+[A-Za-z]?)\b)");
  std::vector<VectorShape> columns = column_shapes(vectors, f, std::nullopt);
  std::erase_if(columns, [](const VectorShape& s) { return !solid(s); });
  std::vector<Run> lines = cut_at(runs(vectors.segments, false), columns);
  std::erase_if(lines, [&](const Run& l) { return l.length() * f.mm_per_pt < 1000; });
  LocateResult r;
  for (const Mark& m : marks_in(text, kMark, region)) {
    const Rect& b = m.span->bbox;
    const Point c = middle(b);
    if (m.mark.empty() || !on_plan(f, c)) continue;
    const bool vertical = b[3] - b[1] > b[2] - b[0];  // the mark is written along its beam
    const double across = vertical ? c.x : c.y, along = vertical ? c.y : c.x, half_text = (vertical ? b[2] - b[0] : b[3] - b[1]) / 2;
    auto overlaps = [&](const Run& l) { return l.vertical == vertical && l.from <= along + 1 && l.to >= along - 1; };
    // The two edges of a concrete beam (the mark stands beside or between them), else the single line of a steel beam.
    const Run *one = nullptr, *two = nullptr;
    double best = half_text + 6;
    for (const Run& l : lines)
      if (overlaps(l) && std::abs(l.at - across) < best) {
        best = std::abs(l.at - across);
        one = &l;
      }
    if (!one) {
      r.marks_without_shape.push_back(*m.span);
      continue;
    }
    double widest = 1500 / f.mm_per_pt;
    for (const Run& l : lines) {
      const double w = std::abs(l.at - one->at);
      if (!overlaps(l) || w * f.mm_per_pt < 150 || w > widest) continue;
      if (std::abs(l.from - one->from) > 4 || std::abs(l.to - one->to) > 4) continue;  // edges of one beam end together
      widest = w;
      two = &l;
    }
    Run axis = *one;
    if (two) axis = {vertical, (one->at + two->at) / 2, std::min(one->from, two->from), std::max(one->to, two->to)};
    LocatedElement e;
    e.mark = m.mark;
    e.size = m.size;
    e.at = line_end(f, axis.point(axis.from), vertical);
    e.end = line_end(f, axis.point(axis.to), vertical);
    e.width_mm = std::round(axis.length() * f.mm_per_pt / 10) * 10;
    e.depth_mm = two ? std::round(widest * f.mm_per_pt / 10) * 10 : 0;
    const double t = two ? widest / 2 : 0.5;
    e.bbox = vertical ? Rect{axis.at - t, axis.from, axis.at + t, axis.to} : Rect{axis.from, axis.at - t, axis.to, axis.at + t};
    if (std::none_of(r.elements.begin(), r.elements.end(), [&](auto& o) { return o.mark == e.mark && dist(middle(o.bbox), middle(e.bbox)) < 0.5; }))
      r.elements.push_back(e);
  }
  return r;
}

}  // namespace

LocateResult locate_elements(const std::string& category, const std::vector<TextSpan>& text, const SheetVectors& vectors, const SheetFrame& frame,
                             std::optional<Rect> region) {
  if (!frame.ok()) return {};
  if (category == "Column") return locate_columns(text, vectors, frame, region);
  if (category == "Beam") return locate_beams(text, vectors, frame, region);
  if (category == "Wall") return locate_walls(vectors, frame, region);
  return {};
}

Snap snap(const SheetVectors& vectors, Point p, double reach) {
  Snap best{p, ""};
  double at = reach;
  auto take = [&](Point q, const char* what) {
    if (const double d = dist(p, q); d < at) at = d, best = {q, what};
  };
  for (const auto& s : vectors.shapes) {
    take(s.centre, "centre");
    if (s.kind == VectorShape::Kind::Circle) continue;
    const double a = s.angle_deg * std::numbers::pi / 180, c = std::cos(a), n = std::sin(a);
    for (double sx : {-0.5, 0.5})
      for (double sy : {-0.5, 0.5}) {
        const double x = sx * s.width, y = sy * s.height;
        take({s.centre.x + x * c - y * n, s.centre.y + x * n + y * c}, "corner");
      }
  }
  for (const auto& s : vectors.segments) take(s.a, "line end"), take(s.b, "line end");
  if (!best.to.empty()) return best;
  for (const auto& s : vectors.segments) {
    const double dx = s.b.x - s.a.x, dy = s.b.y - s.a.y, l2 = dx * dx + dy * dy;
    if (l2 < 1e-9) continue;
    const double t = std::clamp(((p.x - s.a.x) * dx + (p.y - s.a.y) * dy) / l2, 0.0, 1.0);
    take({s.a.x + t * dx, s.a.y + t * dy}, "line");
  }
  return best;
}

}  // namespace mcc::drawing
