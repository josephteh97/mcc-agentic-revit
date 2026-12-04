#include "model/types.hpp"

namespace mcc::model {

const char* to_string(Category c) {
  switch (c) {
    case Category::Level: return "Level";
    case Category::Grid: return "Grid";
    case Category::Column: return "Column";
    case Category::Beam: return "Beam";
    case Category::Slab: return "Slab";
    case Category::Wall: return "Wall";
  }
  return "?";
}

std::optional<Category> category_from_string(std::string_view s) {
  for (auto c : {Category::Level, Category::Grid, Category::Column, Category::Beam, Category::Slab,
                 Category::Wall})
    if (s == to_string(c)) return c;
  return std::nullopt;
}

const char* to_string(Status s) { return s == Status::Verified ? "Verified" : s == Status::Unverified ? "Unverified" : "Assumed"; }

Status status_from_string(const std::string& s) {
  return s == "Unverified" ? Status::Unverified : s == "Assumed" ? Status::Assumed : Status::Verified;
}

Category Element::category() const {
  return static_cast<Category>(data.index());
}

}  // namespace mcc::model
