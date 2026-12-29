#include <gtest/gtest.h>

#include <filesystem>

#include "agent/visual_training.hpp"

using namespace mcc;
using namespace mcc::agent;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {
std::string tile(int w, int h, std::uint8_t grey) {
  drawing::Image i;
  i.width = w, i.height = h;
  i.rgba.assign(std::size_t(w) * h * 4, grey);
  for (std::size_t k = 3; k < i.rgba.size(); k += 4) i.rgba[k] = 255;
  return drawing::encode_png(i);
}
fs::path fresh(const char* name) {
  fs::path p = fs::temp_directory_path() / name;
  std::error_code ec;
  fs::remove_all(p, ec);
  return p;
}
VisualExample example(const char* label, const char* mistaken = "", const char* note = "") {
  VisualExample e;
  e.label = label, e.mistaken_for = mistaken, e.note = note, e.sheet_id = "S1", e.bbox = {1, 2, 3, 4};
  return e;
}
}  // namespace

TEST(VisualTraining, StoreKeepsExamplesClassesAndTests) {
  const auto dir = fresh("mcc_visual_1");
  std::int64_t id = 0;
  {
    VisualStore s(dir);
    EXPECT_EQ(s.classes().front().name, "Column");
    s.save_class({"Drop panel", "square around a column"});
    id = s.add_example(example("Wall", "Beam", "hatched"), tile(20, 10, 0));
    s.save_test({{"Wall", {3, 4}}});
  }
  VisualStore s(dir);  // opened again
  EXPECT_EQ(s.classes().back().name, "Drop panel");
  auto e = s.examples("Wall");
  ASSERT_EQ(e.size(), 1u);
  EXPECT_EQ(e[0].mistaken_for, "Beam");
  EXPECT_EQ(e[0].bbox, (drawing::Rect{1, 2, 3, 4}));
  EXPECT_FALSE(s.image_png(e[0]).empty());
  EXPECT_EQ(s.last_test()["Wall"].right, 3);
  s.delete_class("Wall");  // has an example: stays
  s.delete_class("Drop panel");
  EXPECT_EQ(s.classes().size(), 8u);
  s.delete_example(id);
  EXPECT_TRUE(s.examples().empty());
}

TEST(VisualTraining, BuildingACategoryShowsItsExamplesAndItsLookalikes) {
  VisualStore s(fresh("mcc_visual_2"));
  EXPECT_TRUE(examples_for_building(s, "Wall").png.empty());
  s.add_example(example("Wall", "", "solid band by the lift"), tile(40, 10, 0));
  s.add_example(example("Grid line", "Wall"), tile(10, 40, 0));
  s.add_example(example("Column"), tile(10, 10, 0));
  const auto w = examples_for_building(s, "Wall");
  EXPECT_EQ(w.count, 2);
  EXPECT_NE(w.text.find("1. Wall: solid band by the lift"), std::string::npos) << w.text;
  EXPECT_NE(w.text.find("2. Grid line (NOT Wall"), std::string::npos) << w.text;
  const auto img = drawing::decode_png(w.png);
  ASSERT_TRUE(img);
  EXPECT_EQ(img->width, 2 * 262 + 6);

  // testing on an example leaves it out of what is shown
  EXPECT_EQ(example_sheet(s).count, 3);
  EXPECT_EQ(example_sheet(s, s.examples("Column")[0].id).count, 2);
}

TEST(VisualTraining, RepliesAreCheckedAndPlacedOnTheSheet) {
  const std::vector<VisualClass> c{{"Wall", ""}, {"Column", ""}, {kNotAnElement, ""}};
  const auto g = parse_guess({{"label", "walls"}, {"confidence", 3}, {"why", "two lines"}}, c);
  EXPECT_EQ(g.label, "Wall");
  EXPECT_DOUBLE_EQ(g.confidence, 1);
  EXPECT_EQ(parse_guess({{"label", "banana"}}, c).label, "");
  EXPECT_EQ(parse_guess(nullptr, c).label, "");
  const auto f = parse_found({{"elements",
                               {{{"label", "Wall"}, {"box", {500, 0, 0, 500}}},
                                {{"label", "Column"}, {"box", {0, 0, 10}}},
                                {{"label", "Not an element"}, {"box", {0, 0, 10, 10}}},
                                {{"label", "Column"}, {"box", {"a", 0, 10, 10}}}}}},
                             c, {100, 200, 300, 400});
  ASSERT_EQ(f.size(), 1u);
  EXPECT_EQ(f[0].bbox, (drawing::Rect{100, 200, 200, 300}));
}
