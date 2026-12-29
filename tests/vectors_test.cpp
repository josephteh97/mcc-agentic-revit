#include <gtest/gtest.h>

#include <cmath>
#include <numbers>

#include "agent/sheet_digest.hpp"
#include "drawing/vectors.hpp"

using namespace mcc;
using namespace mcc::drawing;

namespace {
// 100 mm per point; V lines 1, 2 at x = 100, 184; H lines B, A at y = 100, 184 (8400 bays).
GridResult grid(double error_pt = 0) {
  GridResult g;
  auto line = [&](std::string label, char axis, double pt, double mm) {
    DetectedLine l;
    l.label = label, l.axis = axis, l.pos_pt = pt + error_pt, l.ext0_pt = 80, l.ext1_pt = 204;
    g.lines.push_back(l);
    ModelGridLine m;
    m.label = label, m.axis = axis;
    if (axis == 'V') m.start[0] = m.end[0] = mm, m.end[1] = 8400;
    else m.start[1] = m.end[1] = mm, m.end[0] = 8400;
    g.model.push_back(m);
  };
  line("1", 'V', 100, 0), line("2", 'V', 184, 8400), line("B", 'H', 100, 8400), line("A", 'H', 184, 0);
  return g;
}
SheetVectors plan() {
  SheetVectors v;
  for (double x : {100., 184.}) v.segments.push_back({{x, 80}, {x, 204}, true});
  for (double y : {100., 184.}) v.segments.push_back({{80, y}, {204, y}, true});
  return v;
}
void box(SheetVectors& v, double cx, double cy, double w, double h) {
  VectorShape s;
  s.centre = {cx, cy}, s.width = w, s.height = h, s.filled = true;
  v.shapes.push_back(s);
}
TextSpan text(const char* t, double x, double y) {
  TextSpan s;
  s.text = t;
  s.bbox = {x, y, x + 10, y + 3};
  return s;
}
}  // namespace

TEST(Vectors, RectangleFromFourLines) {
  std::vector<Segment> s{{{10, 10}, {18, 10}}, {{18, 10}, {18, 21}}, {{18, 21}, {10, 21}}, {{10, 21}, {10, 10}}};
  auto r = rectangles_from_segments(s);
  ASSERT_EQ(r.size(), 1u);
  EXPECT_NEAR(r[0].centre.x, 14, 0.01);
  EXPECT_NEAR(r[0].centre.y, 15.5, 0.01);
  EXPECT_NEAR(std::min(r[0].width, r[0].height), 8, 0.01);
  EXPECT_NEAR(std::max(r[0].width, r[0].height), 11, 0.01);
}

TEST(Vectors, CircleFromStrokes) {
  std::vector<Segment> s;
  auto at = [](int i) { const double a = i * std::numbers::pi / 12; return Point{50 + 5 * std::cos(a), 60 + 5 * std::sin(a)}; };
  for (int i = 0; i < 24; ++i) s.push_back({at(i), at((i + 1) % 24)});
  auto c = circles_from_segments(s);
  ASSERT_EQ(c.size(), 1u);
  EXPECT_NEAR(c[0].centre.x, 50, 0.1);
  EXPECT_NEAR(c[0].centre.y, 60, 0.1);
  EXPECT_NEAR(c[0].width, 10, 0.2);
}

TEST(Vectors, GridMovesOntoTheDrawnLines) {
  auto f = sheet_frame(grid(0.6), plan());
  ASSERT_TRUE(f.ok());
  EXPECT_NEAR(f.mm_per_pt, 100, 0.1);
  EXPECT_NEAR(f.v[0].pt, 100, 0.05);
  EXPECT_NEAR(std::min(f.h[0].pt, f.h[1].pt), 100, 0.05);
}

TEST(Vectors, ColumnOffTheGridKeepsItsOffset) {
  auto v = plan();
  box(v, 100, 100, 8, 8);
  box(v, 184, 185.7, 11.5, 8);  // 170 mm below line A
  auto r = locate_elements("Column", {text("C1", 105, 92), text("C9", 191, 178)}, v, sheet_frame(grid(), v));
  ASSERT_EQ(r.elements.size(), 2u);
  const auto& on = r.elements[0].at.v == "1" ? r.elements[0] : r.elements[1];
  const auto& off = r.elements[0].at.v == "1" ? r.elements[1] : r.elements[0];
  EXPECT_EQ(on.mark, "C1");
  EXPECT_EQ(on.at.dx, 0);
  EXPECT_EQ(on.at.dy, 0);
  EXPECT_EQ(off.mark, "C9");
  EXPECT_EQ(off.at.h, "A");
  EXPECT_EQ(off.at.dx, 0);
  EXPECT_NEAR(off.at.dy, -170, 10);
  EXPECT_NEAR(off.width_mm, 1150, 10);
}

TEST(Vectors, SnapFindsTheCorner) {
  auto v = plan();
  box(v, 150, 150, 8, 8);
  auto s = snap(v, {145.2, 146.9});
  EXPECT_EQ(s.to, "corner");
  EXPECT_NEAR(s.p.x, 146, 0.01);
  EXPECT_NEAR(s.p.y, 146, 0.01);
}

TEST(Vectors, DigestTellsTheModelTheOffset) {
  nlohmann::json located = {{"elements",
                             {{{"mark", "C9"}, {"figured_size", "1150x800"}, {"at_grid", {"2", "A"}}, {"offset_mm", {0, -170}}, {"measured_mm", {{"width", 1148}, {"depth", 803}}}},
                              {{"mark", "C1"}, {"at_grid", {"1", "B"}}, {"measured_mm", {{"width", 800}, {"depth", 800}}}}}},
                            {"marks_without_shape", nlohmann::json::array()}};
  const std::string d = agent::measured_digest(located);
  EXPECT_NE(d.find("\"C9\" 1150x800 (drawn about 1150 x 800) x1: [\"2\",\"A\"]+0/-170"), std::string::npos) << d;
  EXPECT_NE(d.find("[\"1\",\"B\"]\n"), std::string::npos) << d;
}
