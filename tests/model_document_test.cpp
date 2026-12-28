#include <gtest/gtest.h>

#include "model/document.hpp"

using namespace mcc::model;

namespace {
Document storey() {
  Document d;
  d.begin_step("setup");
  d.upsert("L1", Level{"L1", 0});
  d.upsert("L2", Level{"L2", 4500});
  d.define_type({"C1 800x800", Category::Column, {ProfileKind::Rectangle, 800, 800}});
  d.define_type({"B1 300x600", Category::Beam, {ProfileKind::Rectangle, 300, 600}});
  d.commit_step();
  return d;
}
}  // namespace

TEST(Document, CreateColumnOnLevel) {
  auto d = storey();
  d.begin_step("cols");
  auto id = d.upsert("C1@A1", Column{"C1 800x800", "L1", "L2", {12000, 8400}});
  d.commit_step();
  const auto* e = d.find(id);
  ASSERT_NE(e, nullptr);
  EXPECT_EQ(e->category(), Category::Column);
  EXPECT_EQ(e->provenance.step_id, "cols");
}

TEST(Document, RejectsMissingLevelAndLeavesModelUnchanged) {
  auto d = storey();
  auto before = d.size();
  d.begin_step("bad");
  EXPECT_THROW(d.upsert("x", Column{"C1 800x800", "L1", "L9", {0, 0}}), ModelError);
  d.commit_step();
  EXPECT_EQ(d.size(), before);
}

TEST(Document, RequiresOpenStep) {
  Document d;
  EXPECT_THROW(d.upsert("L1", Level{"L1", 0}), ModelError);
}

TEST(Document, RollbackRemovesStepElements) {
  auto d = storey();
  auto before = d.size();
  d.begin_step("cols");
  for (int i = 0; i < 10; ++i) d.upsert("C" + std::to_string(i), Column{"C1 800x800", "L1", "L2", {i * 8400.0, 0}});
  d.rollback_step();
  EXPECT_EQ(d.size(), before);
}

TEST(Document, UndoRedoWholeStep) {
  auto d = storey();
  d.begin_step("cols");
  for (int i = 0; i < 3; ++i) d.upsert("C" + std::to_string(i), Column{"C1 800x800", "L1", "L2", {i * 8400.0, 0}});
  d.commit_step();
  EXPECT_EQ(d.elements(Category::Column).size(), 3u);
  d.undo();
  EXPECT_EQ(d.elements(Category::Column).size(), 0u);
  d.redo();
  EXPECT_EQ(d.elements(Category::Column).size(), 3u);
}

TEST(Document, RerunningStepIsIdempotent) {
  auto d = storey();
  for (int run = 0; run < 2; ++run) {
    d.begin_step("L2-columns");
    d.upsert("C1@A1", Column{"C1 800x800", "L1", "L2", {0, 0}});
    d.upsert("C1@A2", Column{"C1 800x800", "L1", "L2", {8400, 0}});
    d.commit_step();
  }
  EXPECT_EQ(d.elements(Category::Column).size(), 2u);
}

TEST(Document, RerunUpdatesInPlaceAndUndoRestores) {
  auto d = storey();
  d.begin_step("cols");
  auto id = d.upsert("C1@A1", Column{"C1 800x800", "L1", "L2", {0, 0}});
  d.commit_step();
  d.begin_step("cols");
  auto id2 = d.upsert("C1@A1", Column{"C1 800x800", "L1", "L2", {50, 0}});
  d.commit_step();
  EXPECT_EQ(id, id2);
  EXPECT_EQ(std::get<Column>(d.find(id)->data).position.x, 50);
  d.undo();
  EXPECT_EQ(std::get<Column>(d.find(id)->data).position.x, 0);
}

TEST(Document, ProvenanceIsKept) {
  auto d = storey();
  d.begin_step("cols");
  Provenance p;
  p.confidence = 0.5;
  p.status = Status::Unverified;
  p.evidence.push_back({"S-200", std::array<double, 4>{1, 2, 3, 4}, "C1 800x800", {}});
  auto id = d.upsert("C1@A1", Column{"C1 800x800", "L1", "L2", {0, 0}}, p);
  d.commit_step();
  const auto& got = d.find(id)->provenance;
  EXPECT_EQ(got.step_id, "cols");
  EXPECT_EQ(got.status, Status::Unverified);
  EXPECT_DOUBLE_EQ(got.confidence, 0.5);
  ASSERT_EQ(got.evidence.size(), 1u);
  EXPECT_EQ(got.evidence[0].quote, "C1 800x800");
}

TEST(Document, LevelInUseCannotBeRemoved) {
  auto d = storey();
  d.begin_step("cols");
  d.upsert("C", Column{"C1 800x800", "L1", "L2", {0, 0}});
  d.commit_step();
  auto l1 = *d.find_by_key("setup", "L1");
  d.begin_step("rm");
  EXPECT_THROW(d.remove(l1), ModelError);
  d.rollback_step();
}

TEST(Document, TypeCategoryMustMatch) {
  auto d = storey();
  d.begin_step("x");
  EXPECT_THROW(d.upsert("b", Beam{"C1 800x800", "L1", {0, 0}, {1000, 0}}), ModelError);
  d.rollback_step();
}

TEST(Document, DuplicateLevelNameRejected) {
  auto d = storey();
  d.begin_step("x");
  EXPECT_THROW(d.upsert("other", Level{"L1", 100}), ModelError);
  d.rollback_step();
}

TEST(Document, UserDeleteIsOneUndoableStep) {
  auto d = storey();
  d.begin_step("cols");
  auto a = d.upsert("a", Column{"C1 800x800", "L1", "L2", {0, 0}});
  auto b = d.upsert("b", Column{"C1 800x800", "L1", "L2", {8400, 0}});
  d.commit_step();
  const auto level = d.find_by_key("setup", "L2").value();

  auto r = delete_elements(d, {level, a});  // b still stands on L2
  EXPECT_EQ(r.deleted, 1u);
  EXPECT_EQ(r.errors.size(), 1u);
  EXPECT_EQ(d.find(a), nullptr);
  EXPECT_NE(d.find(level), nullptr);

  r = delete_elements(d, {level, b, a});  // a is already gone
  EXPECT_EQ(r.deleted, 2u);
  EXPECT_TRUE(r.errors.empty());
  d.undo();
  EXPECT_NE(d.find(level), nullptr);
  EXPECT_NE(d.find(b), nullptr);
  d.undo();
  EXPECT_NE(d.find(a), nullptr);
}

TEST(Document, DuplicatesKeepTheBetterReading) {
  auto d = storey();
  d.begin_step("types");
  d.define_type({"C2 500x500", Category::Column, {ProfileKind::Rectangle, 500, 500}});
  d.commit_step();
  auto prov = [](Status s, double c) {
    Provenance p;
    p.status = s;
    p.confidence = c;
    return p;
  };
  d.begin_step("sheet-00");
  auto guess = d.upsert("a", Column{"C2 500x500", "L1", "L2", {0, 0}}, prov(Status::Unverified, 0.4));
  auto beam = d.upsert("b", Beam{"B1 300x600", "L2", {0, 0}, {8400, 0}}, prov(Status::Verified, 0.9));
  auto next = d.upsert("n", Column{"C2 500x500", "L1", "L2", {8400, 0}}, prov(Status::Verified, 0.9));
  d.commit_step();
  d.begin_step("sheet-01");
  auto better = d.upsert("c", Column{"C1 800x800", "L1", "L2", {50, 0}}, prov(Status::Verified, 0.8));
  auto worse = d.upsert("d", Beam{"B1 300x600", "L2", {8400, 0}, {0, 0}}, prov(Status::Unverified, 0.3));  // drawn the other way round
  d.commit_step();
  const auto dup = duplicates(d);
  EXPECT_EQ(dup, (std::vector<ElementId>{guess, worse}));
  delete_elements(d, dup);
  for (auto id : {beam, next, better}) EXPECT_NE(d.find(id), nullptr);
  EXPECT_TRUE(duplicates(d).empty());
}
