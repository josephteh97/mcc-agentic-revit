#include "model/demo.hpp"

#include <string>

namespace mcc::model {

void build_demo_storey(Document& doc) {
  const double bay = 8400;
  const char* letters[] = {"A", "B", "C", "D"};

  doc.begin_step("demo-setup");
  doc.upsert("L1", Level{"L1", 0});
  doc.upsert("L2", Level{"L2", 4500});
  doc.upsert("L3", Level{"L3", 9000});
  for (int i = 0; i < 4; ++i) {
    doc.upsert(std::string("grid-") + letters[i], Grid{letters[i], {i * bay, -2000}, {i * bay, 3 * bay + 2000}});
    auto n = std::to_string(i + 1);
    doc.upsert("grid-" + n, Grid{n, {-2000, i * bay}, {3 * bay + 2000, i * bay}});
  }
  doc.define_type({"C1 800x800", Category::Column, {ProfileKind::Rectangle, 800, 800}});
  doc.define_type({"C2 D900", Category::Column, {ProfileKind::Circle, 0, 0, 900}});
  doc.define_type({"B1 400x700", Category::Beam, {ProfileKind::Rectangle, 400, 700}});
  doc.define_type({"S1 250", Category::Slab, {ProfileKind::Thickness, 0, 0, 0, 250}});
  doc.define_type({"W1 300", Category::Wall, {ProfileKind::Thickness, 0, 0, 0, 300}});
  doc.commit_step();

  for (auto [base, top] : {std::pair{"L1", "L2"}, {"L2", "L3"}}) {
    std::string step = std::string("demo-") + top;
    doc.begin_step(step);
    for (int i = 0; i < 4; ++i)
      for (int j = 0; j < 4; ++j) {
        bool round = (i == 1 || i == 2) && (j == 1 || j == 2);
        doc.upsert(std::string("col-") + letters[i] + std::to_string(j + 1),
                   Column{round ? "C2 D900" : "C1 800x800", base, top, {i * bay, j * bay}});
      }
    for (int i = 0; i < 4; ++i)
      for (int j = 0; j < 3; ++j) {
        doc.upsert(std::string("bx-") + letters[i] + std::to_string(j), Beam{"B1 400x700", top, {i * bay, j * bay}, {i * bay, (j + 1) * bay}});
        doc.upsert(std::string("by-") + letters[j] + std::to_string(i), Beam{"B1 400x700", top, {j * bay, i * bay}, {(j + 1) * bay, i * bay}});
      }
    doc.upsert("slab", Slab{"S1 250", top, {{0, 0}, {3 * bay, 0}, {3 * bay, 3 * bay}, {0, 3 * bay}}});
    doc.upsert("core-wall", Wall{"W1 300", base, top, {bay * 0.25, bay * 0.25}, {bay * 0.75, bay * 0.25}});
    doc.commit_step();
  }
}

}  // namespace mcc::model
