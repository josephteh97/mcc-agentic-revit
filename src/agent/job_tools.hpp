#pragma once
// MCP tools over the job queue and uncertainty ledger: get_job_state, record_uncertainty.
#include <cstdint>
#include <mutex>

#include "agent/job_store.hpp"
#include "mcp/server.hpp"

namespace mcc::agent {

// Which store / job / item the tools act on. The app swaps the store when a project is opened.
struct JobToolContext {
  std::mutex mu;
  JobStore* store = nullptr;
  std::int64_t job_id = 0;   // current job (0 = none)
  std::int64_t item_id = 0;  // item being worked on (0 = none, e.g. chat Q&A)
  std::string item_key;      // its step id: while set, the agent may only edit/delete elements of this step
};

void register_job_tools(mcp::McpServer& server, JobToolContext& ctx);

}  // namespace mcc::agent
