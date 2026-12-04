#pragma once
// Ingest: classify each attached sheet (kind, storey, drawing number, title). A text heuristic over the
// title block always runs; when the model is online and can see, it refines the result from an
// overview image plus the title-block text. Results are stored with the set_sheet_info tool.
#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "agent/probe.hpp"
#include "agent/vlm_client.hpp"
#include "mcp/server.hpp"

namespace mcc::agent {

struct SheetInfo {
  std::string kind = "other";  // plan | section | elevation | schedule | detail | general | other
  std::string storey;          // normalised: L1, L2, B1, RF ... ("" if none)
  std::string drawing_number;
  std::string title;
  std::string source = "heuristic";
  nlohmann::json to_json() const;
};

// Pure text heuristic over title-block lines (tested on its own).
SheetInfo classify_from_text(const std::vector<std::string>& title_block_lines, const std::string& sheet_id);

// Normalises storey wording to L<n>/B<n>/RF ("LEVEL 2", "2ND STOREY", "L02" -> "L2"); "" if none.
std::string normalise_storey(const std::string& text);

// Classifies every sheet that has no info yet (or all, when force). Returns sheet_id -> info.
nlohmann::json ingest_sheets(mcp::McpServer& server, const VlmClient* client, const CapabilityReport* caps, bool force,
                             const std::function<void(const std::string&)>& log = {});

}  // namespace mcc::agent
