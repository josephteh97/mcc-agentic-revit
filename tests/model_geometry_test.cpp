#include <gtest/gtest.h>

#include "model/demo.hpp"
#include "model/geometry.hpp"

using namespace mcc::model;

TEST(Geometry, TriangulateConcaveL) {
  std::vector<Vec2> l = {{0, 0}, {2, 0}, {2, 1}, {1, 1}, {1, 2}, {0, 2}};
  EXPECT_EQ(triangulate(l).size(), 4u);
  std::reverse(l.begin(), l.end());
  EXPECT_EQ(triangulate(l).size(), 4u);
}

TEST(Geometry, ColumnBoxBounds) {
  Document d;
  d.begin_step("s");
  d.upsert("L1", Level{"L1", 0});
  d.upsert("L2", Level{"L2", 4500});
  d.define_type({"C1", Category::Column, {ProfileKind::Rectangle, 800, 600}});
  d.upsert("c", Column{"C1", "L1", "L2", {1000, 2000}});
  d.commit_step();
  auto s = build_scene(d);
  ASSERT_EQ(s.meshes.size(), 1u);
  const auto& b = s.meshes[0].bounds;
  EXPECT_FLOAT_EQ(b.min.x, 600);
  EXPECT_FLOAT_EQ(b.max.x, 1400);
  EXPECT_FLOAT_EQ(b.min.y, 1700);
  EXPECT_FLOAT_EQ(b.max.y, 2300);
  EXPECT_FLOAT_EQ(b.min.z, 0);
  EXPECT_FLOAT_EQ(b.max.z, 4500);
  EXPECT_EQ(s.meshes[0].indices.size(), 36u);  // 6 faces x 2 triangles
}

TEST(Geometry, BeamHangsBelowLevel) {
  Document d;
  d.begin_step("s");
  d.upsert("L2", Level{"L2", 4500});
  d.define_type({"B1", Category::Beam, {ProfileKind::Rectangle, 400, 700}});
  d.upsert("b", Beam{"B1", "L2", {0, 0}, {8400, 0}});
  d.commit_step();
  auto b = build_scene(d).meshes.at(0).bounds;
  EXPECT_FLOAT_EQ(b.max.z, 4500);
  EXPECT_FLOAT_EQ(b.min.z, 3800);
  EXPECT_FLOAT_EQ(b.min.y, -200);
  EXPECT_FLOAT_EQ(b.max.x, 8400);
}

TEST(Geometry, DemoStoreyMeshesEverything) {
  Document d;
  build_demo_storey(d);
  auto s = build_scene(d);
  EXPECT_TRUE(s.warnings.empty());
  EXPECT_EQ(s.grids.size(), 8u);
  // 2 storeys x (16 columns + 24 beams + 1 slab + 1 wall)
  EXPECT_EQ(s.meshes.size(), 84u);
  EXPECT_FLOAT_EQ(s.bounds.max.z, 9000);
}
