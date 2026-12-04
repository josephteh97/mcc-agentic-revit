#include <gtest/gtest.h>

#include <filesystem>

#include "model/project_file.hpp"

using namespace mcc::model;
namespace fs = std::filesystem;

namespace {
fs::path temp_project(const char* name) {
  auto p = fs::temp_directory_path() / name;
  for (auto ext : {"", "-wal", "-shm"}) fs::remove(p.string() + ext);
  return p;
}
}  // namespace

TEST(ProjectFile, SaveLoadRoundTrip) {
  auto path = temp_project("mcc_roundtrip.mccbim");
  Document a;
  a.begin_step("setup");
  a.upsert("L1", Level{"L1", 0});
  a.upsert("L2", Level{"L2", 4500});
  a.upsert("A", Grid{"A", {0, -1000}, {0, 30000}});
  a.upsert("a", Grid{"a", {600, -1000}, {600, 30000}});  // case-sensitive twin
  a.define_type({"C1 800x800", Category::Column, {ProfileKind::Rectangle, 800, 800}});
  a.define_type({"S200", Category::Slab, {ProfileKind::Thickness, 0, 0, 0, 200}});
  a.commit_step();
  a.begin_step("cols");
  Provenance p;
  p.confidence = 0.6;
  p.status = Status::Unverified;
  p.evidence.push_back({"S-200", std::array<double, 4>{10, 20, 30, 40}, "C1 800x800", {"mem-1"}});
  a.upsert("C1@A1", Column{"C1 800x800", "L1", "L2", {12000, 8400}, 90}, p);
  a.upsert("S1", Slab{"S200", "L2", {{0, 0}, {8400, 0}, {8400, 8400}, {0, 8400}}});
  a.commit_step();

  { ProjectFile f(path); f.save(a); }

  Document b;
  { ProjectFile f(path); f.load(b); }

  ASSERT_EQ(a.size(), b.size());
  for (const Element* e : a.elements()) {
    const Element* got = b.find(e->id);
    ASSERT_NE(got, nullptr);
    EXPECT_EQ(*got, *e);
  }
  EXPECT_EQ(a.types(), b.types());
  EXPECT_FALSE(b.can_undo());

  // Idempotency index survives reload: re-running the step updates in place.
  b.begin_step("cols");
  b.upsert("C1@A1", Column{"C1 800x800", "L1", "L2", {12000, 8400}, 0});
  b.commit_step();
  EXPECT_EQ(b.elements(Category::Column).size(), 1u);
}
