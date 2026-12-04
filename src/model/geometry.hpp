#pragma once
// Turns model elements into renderable triangle meshes (mm, Z up). UI-independent so it can be tested.
#include <array>
#include <string>
#include <vector>

#include "model/document.hpp"

namespace mcc::model {

struct Vec3f {
  float x = 0, y = 0, z = 0;
};

struct Vertex {
  Vec3f pos, normal;
};

struct Aabb {
  Vec3f min{1e30f, 1e30f, 1e30f}, max{-1e30f, -1e30f, -1e30f};
  void add(const Vec3f& p);
  bool valid() const { return min.x <= max.x; }
};

struct ElementMesh {
  ElementId id = 0;
  Category category = Category::Column;
  Status status = Status::Verified;
  std::string level;  // level the element belongs to (base level for vertical elements)
  std::vector<Vertex> vertices;
  std::vector<std::uint32_t> indices;
  Aabb bounds;
};

struct GridLine {
  ElementId id = 0;
  std::string label;
  Vec3f a, b;
};

struct SceneGeometry {
  std::vector<ElementMesh> meshes;
  std::vector<GridLine> grids;
  Aabb bounds;
  std::vector<std::string> warnings;  // elements that could not be meshed, and why
};

// Builds meshes for every Column/Beam/Slab/Wall and line segments for every Grid.
SceneGeometry build_scene(const Document& doc);

// Ear-clipping triangulation of a simple polygon; returns index triples. Accepts either winding.
std::vector<std::array<std::uint32_t, 3>> triangulate(const std::vector<Vec2>& polygon);

// Closed prism: footprint polygon extruded from z0 to z1.
void append_prism(ElementMesh& m, const std::vector<Vec2>& footprint, double z0, double z1);

}  // namespace mcc::model
