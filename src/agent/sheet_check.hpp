#pragma once
// Compares what locate_elements measured on a plan with what stands in the model, by position. This settles "is it
// all built?" with arithmetic, so the user is only asked about elements that are really missing.
#include <vector>

#include <nlohmann/json.hpp>

namespace mcc::agent {

struct SheetCheck {
  int drawn = 0;  // elements that could be compared
  int built = 0;  // of those, the ones in the model
  std::vector<nlohmann::json> missing;                              // locate_elements entries without a model element
  std::vector<std::pair<nlohmann::json, nlohmann::json>> moved;  // columns: entry, model element standing beside it
  bool complete() const { return drawn > 0 && missing.empty(); }
};

// located: locate_elements output. grids / elements: query_elements "elements" (Grid; this category on this storey).
// Unmarked columns and beams are left out: without a mark a shape may be something else.
SheetCheck check_against_model(const std::string& category, const nlohmann::json& located, const nlohmann::json& grids, const nlohmann::json& elements);

// place_columns entries for missing columns whose type is known without doubt (one column type with that mark, and
// the drawn size agrees), and for columns that stand beside their drawn place. types: get_model_summary "types".
nlohmann::json columns_to_place(const SheetCheck& check, const nlohmann::json& types, const std::string& sheet_id, const std::string& base_level,
                                const std::string& top_level);

// The same element measured on two sheets; the offsets differ a little with the plot scale.
bool same_drawn(const nlohmann::json& a, const nlohmann::json& b);

// "C9 at 17/P, 18/P; C1 at 3/B +0/-170" (at most `limit` places).
std::string missing_text(const std::vector<nlohmann::json>& missing, std::size_t limit = 12);

}  // namespace mcc::agent
