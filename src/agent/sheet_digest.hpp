#pragma once
// Sheet digest: the evidence a build work item needs, gathered BEFORE the model starts, so a small
// model builds from it instead of spending its tool rounds searching.
//
// The text spans that look like this category's marks and sizes (search_text hits) are placed on the
// grid: each span on the plan becomes "near grid [V,H], offset dx/dy mm" using the detected grid lines
// (sheet points) and their model positions (mm). Spans away from the grid (legends, schedules, notes)
// are listed as text only.
#include <array>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace mcc::agent {

struct GridAxisFit {
  bool ok = false;
  double a = 0, b = 0;  // mm = a + b * pt
  std::vector<std::pair<std::string, double>> lines;  // label, mm (sorted by mm)
};

struct GridFrame {
  GridAxisFit v, h;  // V lines: x; H lines: y
  bool ok() const { return v.ok && h.ok; }
  // Sheet point -> model mm (nullopt without a fitted grid).
  std::optional<std::array<double, 2>> to_mm(double x_pt, double y_pt) const;
};

// From detect_grids' structuredContent ("lines" in sheet points, "model_grids" in mm).
GridFrame grid_frame(const nlohmann::json& detect_grids_output);

// ECMAScript regex (case-insensitive) for text that marks or sizes elements of the category.
std::string category_text_pattern(const std::string& category);

// search_text hits -> a plain-text digest for the prompt (empty if there are no hits).
// max_places: how many positions to list per text.
std::string sheet_digest(const nlohmann::json& hits, const GridFrame& frame, std::size_t max_lines = 40, std::size_t max_places = 400);

// locate_elements output -> the measured position of every element, for the prompt (empty if none were found).
std::string measured_digest(const nlohmann::json& located);

}  // namespace mcc::agent
