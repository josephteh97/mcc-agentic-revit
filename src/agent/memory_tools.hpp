#pragma once
// MCP tools over the visual memory dictionary:
//   memory_lookup_term   word / embedding search, returns entries with their stored crop images
//   memory_search        ranked search over lessons, dictionary and summaries (keywords + embeddings)
//   memory_lookup_image  hash a region of a sheet and return the nearest stored crops (the model then
//                        compares the images side by side and decides)
//   memory_add           add an entry directly — for an external MCP client acting for the user; the
//                        built-in agent never gets this tool (it saves only via confirmed teaching)
#include <array>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "agent/memory_store.hpp"
#include "mcp/drawing_tools.hpp"
#include "mcp/server.hpp"

namespace mcc::agent {

struct MemoryToolContext {
  std::mutex mu;
  MemoryStore* store = nullptr;
  std::string project;
  mcp::DrawingContext* drawings = nullptr;
  // Text -> embedding (empty when no embedding model is available). Called off the model thread.
  std::function<std::vector<float>(const std::string&)> embed;
};

void register_memory_tools(mcp::McpServer& server, MemoryToolContext& ctx);

// Renders a sheet region to PNG for memory (150 DPI, size capped), on the model thread.
std::string crop_png(mcp::DrawingContext& drawings, const std::string& sheet_id, const std::array<double, 4>& bbox);

}  // namespace mcc::agent
