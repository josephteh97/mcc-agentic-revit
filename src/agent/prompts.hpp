#pragma once
// System prompts for the SEA-LION agent. The hard rules here mirror the design: figured text over
// measurement, cite evidence, never invent a grid, case-sensitive labels, steps with stable keys, and
// keep going when unsure (mark Unverified and record the question) instead of stopping.
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "agent/probe.hpp"

namespace mcc::agent {

enum class Purpose { Build, Answer };

struct PromptContext {
  Purpose purpose = Purpose::Answer;
  ToolMode mode = ToolMode::ToolCalling;
  std::string project_name;
  nlohmann::json model_summary;      // get_model_summary output (optional)
  nlohmann::json sheets;             // list_sheets output (optional)
  std::vector<std::string> lessons;  // confirmed lessons / teaching summaries, most relevant first
  nlohmann::json mcp_tools;          // tools/list array (used in StructuredJson mode)
  double confidence_threshold = 0.7;
};

std::string system_prompt(const PromptContext& ctx);

}  // namespace mcc::agent
