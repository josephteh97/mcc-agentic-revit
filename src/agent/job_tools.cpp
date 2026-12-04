#include "agent/job_tools.hpp"

namespace mcc::agent {

using nlohmann::json;
using mcp::ToolError;
using mcp::ToolOutput;

void register_job_tools(mcp::McpServer& server, JobToolContext& ctx_ref) {
  JobToolContext* ctx = &ctx_ref;

  server.add_tool({"record_uncertainty",
                   "Record a question for the user about something you could not establish from the drawings (a size that is "
                   "not figured, an unreadable mark, conflicting text). Give your best guess and the evidence. The job keeps going; "
                   "the user answers later in the chat.",
                   {{"type", "object"},
                    {"properties",
                     {{"question", {{"type", "string"}, {"minLength", 5}}},
                      {"best_guess", {{"type", "string"}}},
                      {"element_ids", {{"type", "array"}, {"items", {{"type", "integer"}}}}},
                      {"evidence",
                       {{"type", "array"},
                        {"items", {{"type", "object"}, {"properties", {{"sheet_id", {{"type", "string"}}}, {"quote", {{"type", "string"}}}, {"bbox", {{"type", "array"}}}}}}}}}}},
                    {"required", {"question"}},
                    {"additionalProperties", false}},
                   [ctx](const json& a) {
                     std::lock_guard lk(ctx->mu);
                     if (!ctx->store) throw ToolError("no project is open: save the project first so questions can be recorded");
                     Uncertainty u;
                     u.job_id = ctx->job_id;
                     u.item_id = ctx->item_id;
                     u.question = a["question"];
                     u.best_guess = a.value("best_guess", "");
                     u.element_ids = a.value("element_ids", json::array());
                     u.evidence = a.value("evidence", json::array());
                     auto id = ctx->store->add_uncertainty(u);
                     return ToolOutput{{{"uncertainty_id", id}, {"recorded", true}}};
                   },
                   /*model_thread=*/false});

  server.add_tool({"get_job_state", "Current build job: work items with their status, and open questions for the user.",
                   {{"type", "object"}, {"additionalProperties", false}},
                   [ctx](const json&) {
                     std::lock_guard lk(ctx->mu);
                     if (!ctx->store) return ToolOutput{{{"job", nullptr}}};
                     auto job = ctx->job_id ? ctx->store->job(ctx->job_id) : ctx->store->latest_job();
                     if (!job) return ToolOutput{{{"job", nullptr}}};
                     json items = json::array();
                     for (const auto& w : ctx->store->items(job->id)) items.push_back({{"key", w.key}, {"title", w.title}, {"status", w.status}});
                     json open = json::array();
                     for (const auto& u : ctx->store->uncertainties(job->id, "open")) open.push_back(to_json(u));
                     return ToolOutput{{{"job", {{"id", job->id}, {"status", job->status}}},
                                        {"counts", ctx->store->status_counts(job->id)},
                                        {"items", items},
                                        {"open_questions", open}}};
                   },
                   /*model_thread=*/false});
}

}  // namespace mcc::agent
