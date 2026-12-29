#pragma once
// Builds the work list for a build job from the classified sheets and the current model.
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "agent/job_store.hpp"

namespace mcc::agent {

struct PlanOptions {
  std::vector<std::string> storeys;  // empty = every storey that has a plan sheet
  bool self_check = true;            // add a check item per storey and category
};

struct PlanResult {
  std::vector<WorkItem> items;
  std::vector<std::string> questions;  // things the planner could not decide (become uncertainties)
};

// sheet_infos: sheet_id -> {kind, storey, drawing_number, title}; model_summary: get_model_summary output.
PlanResult plan_job(const nlohmann::json& sheet_infos, const nlohmann::json& model_summary, const PlanOptions& opts);

// Storey order: basements (deepest first), then L1..Ln, then RF, then anything else alphabetically.
bool storey_less(const std::string& a, const std::string& b);

// "Beam" -> "beams"
std::string plural(const std::string& category);

inline const std::vector<std::string>& element_categories() {
  static const std::vector<std::string> c = {"Column", "Wall", "Beam", "Slab"};
  return c;
}

}  // namespace mcc::agent
