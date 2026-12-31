#include <gtest/gtest.h>

#include <algorithm>

#include "model/grid_ops.hpp"
#include "model/properties.hpp"

using namespace mcc::model;

namespace {
struct Panel : testing::Test {
  Document d;
  ElementId on = 0, off = 0, beam = 0;
  void SetUp() override {
    d.begin_step("L1:Column:S1");
    d.upsert("L1", Level{"L1", 0});
    d.upsert("L2", Level{"L2", 4500});
    d.upsert("L3", Level{"L3", 9000});
    for (int i = 0; i < 2; ++i) {
      d.upsert("v" + std::to_string(i), Grid{std::to_string(i + 1), {i * 8400.0, 0}, {i * 8400.0, 8400}});
      d.upsert("h" + std::to_string(i), Grid{i ? "B" : "A", {0, i * 8400.0}, {8400, i * 8400.0}});
    }
    d.define_type({"C1 800x800", Category::Column, {ProfileKind::Rectangle, 800, 800}});
    d.define_type({"C9 1150x800", Category::Column, {ProfileKind::Rectangle, 1150, 800}});
    d.define_type({"B1 300x600", Category::Beam, {ProfileKind::Rectangle, 300, 600}});
    Provenance p;
    p.status = Status::Unverified;
    p.confidence = 0.6;
    on = d.upsert("a", Column{"C1 800x800", "L1", "L2", {0, 0}}, p);
    off = d.upsert("b", Column{"C9 1150x800", "L1", "L2", {8400, 8230}}, p);
    beam = d.upsert("c", Beam{"B1 300x600", "L2", {0, 0}, {8400, 0}}, p);
    d.commit_step();
  }
  PropertyRow row(const std::vector<PropertyRow>& rows, const std::string& label) {
    auto it = std::find_if(rows.begin(), rows.end(), [&](const PropertyRow& r) { return r.label == label; });
    if (it == rows.end()) ADD_FAILURE() << "no row " << label;
    return it == rows.end() ? PropertyRow{} : *it;
  }
};
}  // namespace

TEST_F(Panel, RowsAreNamedAndFormatted) {
  auto r = property_rows(d, {off});
  EXPECT_EQ(row(r, "Base Level").value, "L1");
  EXPECT_EQ(row(r, "Base Level").choices, (std::vector<std::string>{"L1", "L2", "L3"}));
  EXPECT_EQ(row(r, "Location Mark").value, "2 / B");
  EXPECT_EQ(row(r, "Offset from Grid B").value, "-170");
  EXPECT_EQ(row(r, "Width").value, "1150");
  EXPECT_EQ(row(r, "Height").value, "4500");
  EXPECT_EQ(row(r, "Volume").value, "4.14");
  EXPECT_EQ(row(r, "Confidence").value, "60");
  for (const auto& x : r) EXPECT_EQ(x.value.find_first_of("{}\""), std::string::npos) << x.label;
  auto b = property_rows(d, {beam});
  EXPECT_EQ(row(b, "Length").value, "8400");
  EXPECT_EQ(row(b, "Start").value, "1 / A");
  EXPECT_EQ(family_name(d, *d.find(off)), "Concrete Rectangular Column");
}

TEST_F(Panel, DifferentValuesAreMarked) {
  auto r = property_rows(d, {on, off});
  EXPECT_TRUE(row(r, "Width").varies);
  EXPECT_FALSE(row(r, "Depth").varies);
  EXPECT_FALSE(row(r, "Top Level").varies);
  EXPECT_TRUE(row(r, "Offset from Grid (Y)").varies);
}

TEST_F(Panel, AnEditIsTheUsersWordAndOneUndo) {
  set_property(d, {on, off}, "top_level", "L3");
  for (auto id : {on, off}) {
    EXPECT_EQ(std::get<Column>(d.find(id)->data).top_level, "L3");
    EXPECT_EQ(d.find(id)->provenance.status, Status::Verified);
    ASSERT_FALSE(d.find(id)->provenance.evidence.empty());
    EXPECT_EQ(d.find(id)->provenance.evidence.back().sheet_id, "user");
  }
  d.undo();
  EXPECT_EQ(std::get<Column>(d.find(on)->data).top_level, "L2");
  EXPECT_EQ(std::get<Column>(d.find(off)->data).top_level, "L2");
  EXPECT_EQ(d.find(on)->provenance.status, Status::Unverified);
}

TEST_F(Panel, OffsetMovesFromTheGridLine) {
  set_property(d, {off}, "grid_dy", "+250 mm");
  EXPECT_DOUBLE_EQ(std::get<Column>(d.find(off)->data).position.y, 8650);
  set_property(d, {off}, "grid_dy", "0");
  EXPECT_DOUBLE_EQ(std::get<Column>(d.find(off)->data).position.y, 8400);
  EXPECT_EQ(d.find(off)->provenance.evidence.size(), 1u);  // the last word on a field replaces the earlier one
}

TEST_F(Panel, ABadValueChangesNothing) {
  EXPECT_THROW(set_property(d, {on}, "grid_dx", "abc"), ModelError);
  EXPECT_THROW(set_property(d, {on, off}, "top_level", "L1"), ModelError);  // no height left
  EXPECT_THROW(set_property(d, {on}, "type", "C99"), ModelError);
  EXPECT_THROW(set_type_property(d, "C1 800x800", "width", "0"), ModelError);
  EXPECT_FALSE(d.in_step());
  EXPECT_EQ(std::get<Column>(d.find(on)->data), (Column{"C1 800x800", "L1", "L2", {0, 0}}));
}

TEST_F(Panel, TypeEditReachesEveryElementOfTheType) {
  EXPECT_EQ(count_of_type(d, "C1 800x800"), 1u);
  EXPECT_EQ(types_of(d, Category::Column), (std::vector<std::string>{"C1 800x800", "C9 1150x800"}));
  set_type_property(d, "C1 800x800", "width", "900");
  EXPECT_EQ(row(property_rows(d, {on}), "Width").value, "900");
  d.undo();
  EXPECT_EQ(row(property_rows(d, {on}), "Width").value, "800");
}

TEST(GridOps, ShortLinesReachTheWholeGrid) {
  // As the agent drew it: RD1..RD14 whole, RDD..RDF only from RD1 to RD7.
  Document d;
  d.begin_step("g");
  for (int i = 0; i < 14; ++i) d.upsert("v" + std::to_string(i), Grid{"RD" + std::to_string(i + 1), {i * 9000.0, -3000}, {i * 9000.0, 20000}});
  std::vector<ElementId> h;
  for (int i = 0; i < 3; ++i) h.push_back(d.upsert("h" + std::to_string(i), Grid{std::string("RD") + char('D' + i), {-3000, i * 8000.0}, {54000, i * 8000.0}}));
  d.upsert("s", Grid{"S", {0, 0}, {3000, 3000}});  // a short slanted line reaches nothing new
  EXPECT_EQ(extend_grids(d, {h[0]}), std::vector<ElementId>{h[0]});  // only the selected one
  EXPECT_EQ(extend_grids(d).size(), 2u);
  EXPECT_TRUE(extend_grids(d).empty());
  d.commit_step();
  for (int i = 0; i < 3; ++i) {
    const auto& g = std::get<Grid>(d.find(h[i])->data);
    EXPECT_DOUBLE_EQ(g.start.x, -3000);
    EXPECT_GT(g.end.x, 13 * 9000.0);  // past RD14
    EXPECT_NEAR(g.end.y, i * 8000.0, 1e-6);
  }
  d.undo();
  EXPECT_EQ(d.find(h[0]), nullptr);
}
