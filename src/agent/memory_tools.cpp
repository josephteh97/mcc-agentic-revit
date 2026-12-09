#include "agent/memory_tools.hpp"

#include <format>

#include "drawing/image.hpp"

namespace mcc::agent {

using nlohmann::json;
using mcp::ToolError;
using mcp::ToolOutput;

std::string crop_png(mcp::DrawingContext& drawings, const std::string& sheet_id, const std::array<double, 4>& bbox) {
  return drawings.on_model([&] { return drawing::encode_png(drawings.sheets.render(sheet_id, 150, bbox, 4'000'000).image); });
}

namespace {

json match_json(const DictMatch& m) {
  json j = to_json(m.entry);
  j["score"] = std::round(m.score * 1000) / 1000;
  if (m.hamming >= 0) j["hash_distance"] = m.hamming;
  return j;
}

// Text listing + the stored images of the first few matches, in order.
ToolOutput matches_output(MemoryStore& store, const std::vector<DictMatch>& matches, json extra, std::optional<std::string> first_image = {}) {
  json arr = json::array();
  for (const auto& m : matches) arr.push_back(match_json(m));
  extra["matches"] = arr;
  extra["count"] = arr.size();
  ToolOutput out{extra};
  // ToolOutput carries one image; attach the best stored crop (or the query crop when there is no match).
  for (const auto& m : matches)
    if (auto png = store.image_png(m.entry)) {
      out.png = *png;
      out.data["image_shown"] = std::format("stored crop of memory entry {} ('{}')", m.entry.id, m.entry.term);
      return out;
    }
  if (first_image) {
    out.png = *first_image;
    out.data["image_shown"] = "the queried region";
  }
  return out;
}

struct Snapshot {
  MemoryStore* store;
  mcp::DrawingContext* drawings;
  std::string project;
  std::function<std::vector<float>(const std::string&)> embed;
};

Snapshot snap(MemoryToolContext* ctx) {
  std::lock_guard lk(ctx->mu);
  return {ctx->store, ctx->drawings, ctx->project, ctx->embed};
}

}  // namespace

void register_memory_tools(mcp::McpServer& server, MemoryToolContext& ctx_ref) {
  MemoryToolContext* ctx = &ctx_ref;

  server.add_tool({"memory_lookup_term",
                   "Search the visual memory dictionary (symbols, marks and conventions the user has taught) by word or meaning. "
                   "Returns matching entries with their meaning and building rule, and the best match's stored drawing crop.",
                   {{"type", "object"},
                    {"properties", {{"term", {{"type", "string"}, {"minLength", 1}}}, {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 20}}}}},
                    {"required", {"term"}},
                    {"additionalProperties", false}},
                   [ctx](const json& a) {
                     Snapshot s = snap(ctx);
                     if (!s.store) throw ToolError("memory is not available");
                     const std::string term = a["term"].get<std::string>();
                     std::vector<float> q = s.embed ? s.embed(term) : std::vector<float>{};
                     auto m = s.store->lookup_term(term, q, a.value("limit", 5));
                     return matches_output(*s.store, m, {{"term", term}, {"semantic", !q.empty()}});
                   },
                   /*model_thread=*/false});

  server.add_tool({"memory_search",
                   "Search everything the user has taught (lessons, dictionary of symbols and marks, teaching summaries) for "
                   "what bears on a question, e.g. 'column sizes on level 2' or 'what does the hatched band mean'. Returns the "
                   "best matches, most relevant first, as short lines (L = lesson, M = dictionary entry, S = summary).",
                   {{"type", "object"},
                    {"properties", {{"query", {{"type", "string"}, {"minLength", 1}}}, {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 10}}}}},
                    {"required", {"query"}},
                    {"additionalProperties", false}},
                   [ctx](const json& a) {
                     Snapshot s = snap(ctx);
                     if (!s.store) throw ToolError("memory is not available");
                     MemorySearchOptions o;
                     o.limit = a.value("limit", 5);
                     o.pinned = false;  // ranked on the query alone
                     o.min_score = 0.25;
                     json arr = json::array();
                     for (const auto& h : s.store->search(s.project, a["query"].get<std::string>(), {}, s.embed, o))
                       arr.push_back({{"ref", std::format("{}{}", h.kind, h.id)}, {"text", h.text}, {"score", h.score}});
                     return ToolOutput{{{"query", a["query"]}, {"matches", arr}, {"count", arr.size()},
                                        {"note", arr.empty() ? "nothing taught matches: say so rather than guess" : ""}}};
                   },
                   /*model_thread=*/false});

  server.add_tool({"memory_lookup_image",
                   "Check whether a region of a sheet looks like a symbol the user has taught before. Give the sheet and the "
                   "bbox (sheet points) around ONE symbol or mark. Returns stored entries whose crop looks alike (nearest "
                   "first, by perceptual hash) and the best match's stored crop: compare it with the region before relying on it.",
                   {{"type", "object"},
                    {"properties",
                     {{"sheet_id", {{"type", "string"}, {"minLength", 1}}},
                      {"bbox", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 4}, {"maxItems", 4}}},
                      {"max_distance", {{"type", "integer"}, {"minimum", 0}, {"maximum", 32}}}}},
                    {"required", {"sheet_id", "bbox"}},
                    {"additionalProperties", false}},
                   [ctx](const json& a) {
                     Snapshot s = snap(ctx);
                     if (!s.store || !s.drawings) throw ToolError("memory is not available");
                     std::string png = crop_png(*s.drawings, a["sheet_id"].get<std::string>(), a["bbox"].get<std::array<double, 4>>());
                     auto img = drawing::decode_png(png);
                     std::uint64_t h = img ? drawing::ink_dhash(*img) : 0;
                     if (!h) return ToolOutput{{{"matches", json::array()}, {"count", 0}, {"note", "the region is blank"}}};
                     auto m = s.store->lookup_image(h, a.value("max_distance", 12));
                     return matches_output(*s.store, m, {{"sheet_id", a["sheet_id"]}, {"bbox", a["bbox"]}}, png);
                   },
                   /*model_thread=*/false});

  server.add_tool({"memory_add",
                   "Add an entry to the visual memory dictionary (for the user's own MCP client). Optionally give the sheet and "
                   "bbox of an example crop. The built-in agent saves memory only through a teaching summary the user confirms.",
                   {{"type", "object"},
                    {"properties",
                     {{"term", {{"type", "string"}, {"minLength", 1}}},
                      {"meaning", {{"type", "string"}, {"minLength", 1}}},
                      {"rule", {{"type", "string"}}},
                      {"scope", {{"type", "string"}, {"enum", {"project", "drawing_family", "global"}}}},
                      {"sheet_id", {{"type", "string"}}},
                      {"bbox", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 4}, {"maxItems", 4}}}}},
                    {"required", {"term", "meaning"}},
                    {"additionalProperties", false}},
                   [ctx](const json& a) {
                     Snapshot s = snap(ctx);
                     if (!s.store) throw ToolError("memory is not available");
                     DictEntry e;
                     e.term = a["term"];
                     e.meaning = a["meaning"];
                     e.rule = a.value("rule", "");
                     e.scope = a.value("scope", "project");
                     e.project = s.project;
                     std::string png;
                     if (a.contains("sheet_id") && a.contains("bbox") && s.drawings) {
                       e.source = {{"sheet_id", a["sheet_id"]}, {"bbox", a["bbox"]}};
                       png = crop_png(*s.drawings, a["sheet_id"].get<std::string>(), a["bbox"].get<std::array<double, 4>>());
                     }
                     if (s.embed) e.embedding = s.embed(e.term + ": " + e.meaning);
                     auto id = s.store->add_entry(e, png);
                     return ToolOutput{{{"entry_id", id}, {"has_image", !png.empty()}}};
                   },
                   /*model_thread=*/false});
}

}  // namespace mcc::agent
