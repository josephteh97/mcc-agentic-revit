#pragma once
// detect_grids: runs the vendored grid-detector (Python) on one PDF page and converts its result
// into sheet coordinates (for overlays) and model millimetres (for create_grids).
//
// Dimensions come from FIGURED bay text. A bay the detector had to estimate (plot scale) or could not
// read is flagged, and every line whose position depends on it is marked position_estimated.
// Labels are compared case-sensitively; a refusal is returned as a refusal, never a guessed grid.
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace mcc::drawing {

struct GridDetectorConfig {
  std::filesystem::path python;  // venv interpreter
  std::filesystem::path script;  // scripts/grid_detect_json.py
  std::chrono::milliseconds timeout{std::chrono::minutes(5)};
};

struct DetectedLine {
  std::string label;
  char axis = 'V';             // 'V' = vertical line (constant x), 'H' = horizontal (constant y)
  double pos_pt = 0;           // sheet x (V) or y (H)
  double ext0_pt = 0, ext1_pt = 0;  // drawn extent along the other axis
  nlohmann::json twin;         // evidence only (null if none)
};

struct ModelGridLine {
  std::string label;
  char axis = 'V';
  double start[2]{}, end[2]{};    // mm
  bool position_estimated = false;  // depends on a bay that was not read from figured text
};

struct GridResult {
  bool refused = false;
  std::string reason;  // refusal reason
  std::vector<DetectedLine> lines;
  nlohmann::json v_bays, h_bays;
  std::optional<double> px_per_mm;
  std::optional<int> scale_ratio;
  std::vector<ModelGridLine> model;  // empty if positions could not be established
  std::vector<std::string> notes;
};

// Converts the wrapper's JSON ({"ok":true,"result":{...}} or a refusal) for a sheet of the given size.
GridResult convert_grid_result(const nlohmann::json& wrapper_output, double sheet_w_pt, double sheet_h_pt);

// Runs the detector. Throws std::runtime_error naming the missing dependency or the failure.
GridResult detect_grids(const GridDetectorConfig& cfg, const std::filesystem::path& pdf, double sheet_w_pt,
                        double sheet_h_pt, std::optional<int> scale = std::nullopt);

nlohmann::json to_json(const GridResult& r);

}  // namespace mcc::drawing
