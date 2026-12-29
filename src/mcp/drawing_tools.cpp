#include "core/utf8.hpp"
#include "drawing/vectors.hpp"
#include "mcp/drawing_tools.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace mcc::mcp {

using nlohmann::json;

namespace {

json rect_schema() { return {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 4}, {"maxItems", 4}}; }
json sheet_id_schema() { return {{"type", "string"}, {"minLength", 1}, {"description", "sheet id from list_sheets"}}; }

json sheet_json(const drawing::Sheet& s, const DrawingContext& ctx) {
  return {{"sheet_id", s.id},
          {"file", core::to_utf8(s.file)},
          {"page", s.page + 1},
          {"width_pt", s.width_pt},
          {"height_pt", s.height_pt},
          {"rotation", s.rotation},
          {"raster", s.raster},
          {"text_spans", s.spans.size()},
          {"grids_detected", ctx.grids.contains(s.id)},
          {"info", ctx.sheet_info.contains(s.id) ? ctx.sheet_info.at(s.id) : json(nullptr)}};
}

ToolOutput image_output(const drawing::RenderResult& r, const std::string& sheet_id) {
  return {{{"sheet_id", sheet_id},
           {"region_pt", r.region},
           {"width_px", r.image.width},
           {"height_px", r.image.height},
           {"px_per_pt", r.px_per_pt},
           {"transform", "sheet_pt = region_pt[0:2] + pixel / px_per_pt (origin top-left, y down)"}},
          drawing::encode_png(r.image)};
}

json spot_json(const drawing::GridSpot& s) {
  json j = {{"grid", {s.v, s.h}}};
  if (s.dx != 0 || s.dy != 0) j["offset_mm"] = {s.dx, s.dy};
  return j;
}

// The sheet's grid with every line moved onto the drawn one. Throws when detect_grids has not succeeded on it yet.
drawing::SheetFrame frame_of(const DrawingContext& ctx, const std::string& sheet_id) {
  auto it = ctx.grids.find(sheet_id);
  if (it == ctx.grids.end()) throw ToolError("call detect_grids on this sheet first: positions are measured from its grid lines");
  auto f = drawing::sheet_frame(it->second, ctx.sheets.vectors(sheet_id));
  if (!f.ok()) throw ToolError("this sheet has no usable grid, so nothing on it can be measured in mm");
  return f;
}

// Measuring and positioning on the PDF's own lines, for elements that do not sit on a grid intersection.
void register_vector_tools(McpServer& server, DrawingContext* ctx) {
  server.add_tool(
      {"locate_elements",
       "Find where columns, beams or walls are drawn on a plan, from the PDF's own lines (not from a picture). Each comes as the nearest grid "
       "intersection [V,H] plus offset_mm [x right, y up]; no offset_mm means exactly on the intersection. Pass both on to place_columns "
       "(at_grid, offset_mm) or as the start and end of create_beams / create_walls. measured_mm checks the figured size; it does not replace it.",
       {{"type", "object"},
        {"properties",
         {{"sheet_id", sheet_id_schema()},
          {"category", {{"type", "string"}, {"enum", {"Column", "Beam", "Wall"}}}},
          {"mark", {{"type", "string"}, {"description", "only this type mark, e.g. C9"}}},
          {"off_grid_only", {{"type", "boolean"}}},
          {"bbox", rect_schema()},
          {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 2000}}}}},
        {"required", {"sheet_id", "category"}},
        {"additionalProperties", false}},
       [ctx](const json& a) {
         const auto& s = ctx->sheets.at(a["sheet_id"]);
         const auto frame = frame_of(*ctx, s.id);
         std::optional<drawing::Rect> box;
         if (a.contains("bbox")) box = a["bbox"].get<drawing::Rect>();
         const auto found = drawing::locate_elements(a["category"], s.spans, ctx->sheets.vectors(s.id), frame, box);
         const std::string mark = a.value("mark", std::string{});
         const bool off_grid_only = a.value("off_grid_only", false);
         const std::size_t limit = a.value("limit", 60);
         json elements = json::array();
         std::size_t count = 0;
         for (const auto& e : found.elements) {
           const bool off = e.at.dx != 0 || e.at.dy != 0 || (e.end && (e.end->dx != 0 || e.end->dy != 0));
           if ((!mark.empty() && e.mark != mark) || (off_grid_only && !off)) continue;
           if (++count > limit) continue;
           json j = {{"mark", e.mark.empty() ? json(nullptr) : json(e.mark)}, {"bbox", e.bbox}};
           if (!e.size.empty()) j["figured_size"] = e.size;
           if (e.end) {
             j["start"] = spot_json(e.at);
             j["end"] = spot_json(*e.end);
             j["measured_mm"] = {{"length", e.width_mm}};
             if (e.depth_mm > 0) j["measured_mm"]["width"] = e.depth_mm;
           } else {
             j["at_grid"] = {e.at.v, e.at.h};
             if (off) j["offset_mm"] = {e.at.dx, e.at.dy};
             j["measured_mm"] = e.round ? json{{"diameter", e.width_mm}} : json{{"width", e.width_mm}, {"depth", e.depth_mm}};
             if (e.rotation_deg != 0) j["rotation_deg"] = std::round(e.rotation_deg * 10) / 10;
           }
           elements.push_back(std::move(j));
         }
         json unplaced = json::array();
         for (const auto& t : found.marks_without_shape)
           if (mark.empty() || t.text.find(mark) != std::string::npos) unplaced.push_back({{"text", t.text}, {"bbox", t.bbox}});
         return ToolOutput{{{"sheet_id", s.id},
                            {"count", count},
                            {"returned", elements.size()},
                            {"precision_mm", std::round(frame.precision_mm)},
                            {"elements", elements},
                            {"marks_without_shape", unplaced}}};
       }});

  server.add_tool(
      {"measure_drawing",
       "Measure on the PDF's own lines. Give from and to [x, y] in sheet points for the distance between them (each point first moves to the drawn "
       "corner, centre or line beside it), or a bbox to list the rectangles, circles and lines in it with their sizes in mm. Use it for the "
       "position of something off the grid, or to check a size. Figured dimensions always win over a measured one.",
       {{"type", "object"},
        {"properties",
         {{"sheet_id", sheet_id_schema()},
          {"from", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 2}, {"maxItems", 2}}},
          {"to", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 2}, {"maxItems", 2}}},
          {"bbox", rect_schema()},
          {"snap", {{"type", "boolean"}, {"description", "default true"}}}}},
        {"required", {"sheet_id"}},
        {"additionalProperties", false}},
       [ctx](const json& a) {
         const auto& s = ctx->sheets.at(a["sheet_id"]);
         const auto frame = frame_of(*ctx, s.id);
         const auto& vectors = ctx->sheets.vectors(s.id);
         auto mm = [&](double pt) { return std::round(pt * frame.mm_per_pt); };
         json out = {{"sheet_id", s.id}, {"mm_per_pt", frame.mm_per_pt}, {"precision_mm", std::round(frame.precision_mm)}};
         if (a.contains("from") && a.contains("to")) {
           auto point = [&](const json& p) {
             const drawing::Point at{p[0].get<double>(), p[1].get<double>()};
             return a.value("snap", true) ? drawing::snap(vectors, at) : drawing::Snap{at, ""};
           };
           const auto p = point(a["from"]), q = point(a["to"]);
           auto end = [&](const drawing::Snap& x) {
             json j = spot_json(drawing::spot(frame, x.p));
             j["point"] = {x.p.x, x.p.y};
             j["snapped_to"] = x.to.empty() ? json(nullptr) : json(x.to);
             return j;
           };
           out["from"] = end(p);
           out["to"] = end(q);
           out["distance_mm"] = mm(std::hypot(q.p.x - p.p.x, q.p.y - p.p.y));
           out["dx_mm"] = mm(q.p.x - p.p.x);
           out["dy_mm"] = mm(p.p.y - q.p.y);
         } else if (a.contains("bbox")) {
           const auto box = a["bbox"].get<drawing::Rect>();
           auto in = [&](drawing::Point p) { return p.x >= box[0] && p.x <= box[2] && p.y >= box[1] && p.y <= box[3]; };
           json shapes = json::array(), lines = json::array();
           for (const auto& v : vectors.shapes) {
             if (!in(v.centre) || shapes.size() >= 100) continue;
             // A filled shape with an outline is in the file twice; report the filled one.
             auto same = [&](const drawing::VectorShape& o) {
               return &o != &v && std::hypot(o.centre.x - v.centre.x, o.centre.y - v.centre.y) < 0.3 && std::abs(o.width - v.width) < 0.5 &&
                      std::abs(o.height - v.height) < 0.5 && (o.filled != v.filled ? o.filled : &o < &v);
             };
             if (std::any_of(vectors.shapes.begin(), vectors.shapes.end(), same)) continue;
             json j = {{"centre", spot_json(drawing::spot(frame, v.centre))}, {"filled", v.filled}, {"bbox", v.bbox()}};
             if (v.kind == drawing::VectorShape::Kind::Circle) j["diameter_mm"] = mm(v.width);
             else j["width_mm"] = mm(v.width), j["depth_mm"] = mm(v.height);
             if (v.angle_deg != 0) j["rotation_deg"] = -std::round(v.angle_deg * 10) / 10;
             shapes.push_back(std::move(j));
           }
           std::vector<const drawing::Segment*> segments;
           for (const auto& v : vectors.segments)
             if (in(v.a) && in(v.b)) segments.push_back(&v);
           auto length = [](const drawing::Segment* v) { return std::hypot(v->b.x - v->a.x, v->b.y - v->a.y); };
           std::sort(segments.begin(), segments.end(), [&](auto* x, auto* y) { return length(x) > length(y); });
           for (std::size_t i = 0; i < segments.size() && i < 60; ++i)
             lines.push_back({{"from", {segments[i]->a.x, segments[i]->a.y}}, {"to", {segments[i]->b.x, segments[i]->b.y}}, {"length_mm", mm(length(segments[i]))}});
           out["shapes"] = shapes;
           out["lines"] = lines;
           out["lines_in_area"] = segments.size();
         } else {
           throw ToolError("give from and to, or a bbox");
         }
         return ToolOutput{out};
       }});
}

}  // namespace

void register_drawing_tools(McpServer& server, DrawingContext& ctx_ref) {
  DrawingContext* ctx = &ctx_ref;
  register_vector_tools(server, ctx);

  server.add_tool({"add_drawings", "Attach PDF drawing files to the project. Each page becomes a sheet.",
                   {{"type", "object"},
                    {"properties", {{"paths", {{"type", "array"}, {"items", {{"type", "string"}, {"minLength", 1}}}, {"minItems", 1}}}}},
                    {"required", {"paths"}},
                    {"additionalProperties", false}},
                   [ctx](const json& a) {
                     json results = json::array();
                     for (const auto& p : a["paths"]) {
                       try {
                         auto ids = ctx->sheets.add_file(core::from_utf8(p.get<std::string>()));
                         results.push_back({{"path", p}, {"ok", true}, {"sheet_ids", ids}});
                       } catch (const std::exception& ex) {
                         results.push_back({{"path", p}, {"ok", false}, {"error", ex.what()}});
                       }
                     }
                     if (ctx->on_change) ctx->on_change();
                     return ToolOutput{{{"results", results}, {"sheet_count", ctx->sheets.sheets().size()}}};
                   }});

  server.add_tool({"list_sheets", "List loaded drawing sheets with size (PDF points, display orientation) and text-layer status.",
                   {{"type", "object"}, {"additionalProperties", false}},
                   [ctx](const json&) {
                     json arr = json::array();
                     for (const auto& s : ctx->sheets.sheets()) arr.push_back(sheet_json(s, *ctx));
                     return ToolOutput{{{"sheets", arr}, {"count", arr.size()}}};
                   }});

  server.add_tool({"read_text",
                   "Read the text layer of a sheet, optionally inside a region (bbox in sheet points). Spans come in "
                   "reading order (top to bottom, left to right). Use it for title blocks, schedules and notes.",
                   {{"type", "object"},
                    {"properties", {{"sheet_id", sheet_id_schema()}, {"bbox", rect_schema()}, {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 3000}}}}},
                    {"required", {"sheet_id"}},
                    {"additionalProperties", false}},
                   [ctx](const json& a) {
                     const auto& s = ctx->sheets.at(a["sheet_id"]);
                     std::optional<drawing::Rect> box;
                     if (a.contains("bbox")) box = a["bbox"].get<drawing::Rect>();
                     std::vector<const drawing::TextSpan*> hits;
                     for (const auto& sp : s.spans) {
                       if (box) {
                         double cx = (sp.bbox[0] + sp.bbox[2]) / 2, cy = (sp.bbox[1] + sp.bbox[3]) / 2;
                         if (cx < (*box)[0] || cx > (*box)[2] || cy < (*box)[1] || cy > (*box)[3]) continue;
                       }
                       hits.push_back(&sp);
                     }
                     std::sort(hits.begin(), hits.end(), [](auto* x, auto* y) {
                       if (std::abs(x->bbox[1] - y->bbox[1]) > 3) return x->bbox[1] < y->bbox[1];
                       return x->bbox[0] < y->bbox[0];
                     });
                     std::size_t limit = a.value("limit", 400);
                     json arr = json::array();
                     for (std::size_t i = 0; i < hits.size() && i < limit; ++i) arr.push_back({{"text", hits[i]->text}, {"bbox", hits[i]->bbox}});
                     return ToolOutput{{{"sheet_id", s.id}, {"count", hits.size()}, {"returned", arr.size()}, {"raster", s.raster}, {"spans", arr}}};
                   }});

  server.add_tool({"set_sheet_info",
                   "Record what a sheet is: kind (plan, section, elevation, schedule, detail, general, other), the storey/level "
                   "it shows, its drawing number and title. The planner uses this to decide what to build from which sheet.",
                   {{"type", "object"},
                    {"properties",
                     {{"sheet_id", sheet_id_schema()},
                      {"kind", {{"type", "string"}, {"enum", {"plan", "section", "elevation", "schedule", "detail", "general", "other"}}}},
                      {"storey", {{"type", {"string", "null"}}}},
                      {"drawing_number", {{"type", {"string", "null"}}}},
                      {"title", {{"type", {"string", "null"}}}},
                      {"source", {{"type", "string"}}}}},
                    {"required", {"sheet_id", "kind"}},
                    {"additionalProperties", false}},
                   [ctx](const json& a) {
                     const auto& s = ctx->sheets.at(a["sheet_id"]);
                     json info = a;
                     info.erase("sheet_id");
                     if (!info.contains("source")) info["source"] = "agent";
                     ctx->sheet_info[s.id] = info;
                     if (ctx->on_change) ctx->on_change();
                     return ToolOutput{{{"sheet_id", s.id}, {"info", info}}};
                   }});

  server.add_tool({"render_sheet", "Render a whole sheet to PNG (default 50 DPI overview; large sheets are capped in size).",
                   {{"type", "object"},
                    {"properties", {{"sheet_id", sheet_id_schema()}, {"dpi", {{"type", "number"}, {"minimum", 10}, {"maximum", 300}}}}},
                    {"required", {"sheet_id"}},
                    {"additionalProperties", false}},
                   [ctx](const json& a) {
                     std::string id = a["sheet_id"];
                     return image_output(ctx->sheets.render(id, a.value("dpi", 50.0), std::nullopt, 12'000'000), id);
                   }});

  server.add_tool({"crop_region",
                   "Render a region of a sheet to PNG for close reading. bbox is [x0, y0, x1, y1] in sheet points "
                   "(origin top-left, y down), as returned by search_text and list_sheets.",
                   {{"type", "object"},
                    {"properties", {{"sheet_id", sheet_id_schema()}, {"bbox", rect_schema()}, {"dpi", {{"type", "number"}, {"minimum", 10}, {"maximum", 600}}}}},
                    {"required", {"sheet_id", "bbox"}},
                    {"additionalProperties", false}},
                   [ctx](const json& a) {
                     std::string id = a["sheet_id"];
                     drawing::Rect r = a["bbox"].get<drawing::Rect>();
                     return image_output(ctx->sheets.render(id, a.value("dpi", 200.0), r, 16'000'000), id);
                   }});

  server.add_tool({"search_text",
                   "Search the text layer of all sheets (or one). Returns each matching text span with its sheet and bbox "
                   "(sheet points). Use it to find type marks, dimensions, schedules and titles.",
                   {{"type", "object"},
                    {"properties",
                     {{"pattern", {{"type", "string"}, {"minLength", 1}}},
                      {"regex", {{"type", "boolean"}}},
                      {"case_sensitive", {{"type", "boolean"}}},
                      {"sheet_id", {{"type", "string"}}},
                      {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 2000}}}}},
                    {"required", {"pattern"}},
                    {"additionalProperties", false}},
                   [ctx](const json& a) {
                     auto hits = ctx->sheets.search(a["pattern"], a.value("regex", false), a.value("case_sensitive", false),
                                                    a.value("sheet_id", std::string{}), a.value("limit", 200));
                     json arr = json::array();
                     for (const auto& h : hits) arr.push_back({{"sheet_id", h.sheet_id}, {"text", h.span.text}, {"bbox", h.span.bbox}});
                     json raster = json::array();
                     for (const auto& s : ctx->sheets.sheets())
                       if (s.raster) raster.push_back(s.id);
                     return ToolOutput{{{"count", arr.size()}, {"hits", arr}, {"raster_sheets_not_searched", raster}}};
                   }});

  server.add_tool(
      {"detect_grids",
       "Detect the structural grid on a plan sheet with grid-detector. Returns labelled lines in sheet points, the "
       "figured bays, and model_grids in millimetres (ready for create_grids). Bays not read from figured text are "
       "flagged position_estimated. A refusal means no defensible grid was found: ask the user, do not invent one.",
       {{"type", "object"},
        {"properties", {{"sheet_id", sheet_id_schema()}, {"scale", {{"type", "integer"}, {"minimum", 1}, {"description", "plot scale 1:N override"}}}}},
        {"required", {"sheet_id"}},
        {"additionalProperties", false}},
       [ctx](const json& a) {
         // The detector takes seconds to minutes: run it here (off the model thread) so the UI stays live;
         // only the sheet lookup and the result store touch shared state, via the dispatcher.
         struct Info {
           std::string id;
           std::filesystem::path file;
           int page;
           double w, h;
           drawing::GridDetectorConfig cfg;
         };
         Info in = ctx->on_model([&] {
           const auto& s = ctx->sheets.at(a["sheet_id"]);
           return Info{s.id, s.file, s.page, s.width_pt, s.height_pt, ctx->grid_cfg};
         });
         if (in.page != 0)
           throw ToolError("grid-detector reads the first page of a PDF only; split multi-page sets into one file per sheet");
         std::optional<int> scale;
         if (a.contains("scale")) scale = a["scale"].get<int>();
         // The same sheet without a scale override gives the same answer: reuse it (the detector is slow).
         if (!scale) {
           auto cached = ctx->on_model([&]() -> std::optional<drawing::GridResult> {
             auto it = ctx->grids.find(in.id);
             if (it == ctx->grids.end()) return std::nullopt;
             return it->second;
           });
           if (cached) {
             json out = drawing::to_json(*cached);
             out["sheet_id"] = in.id;
             return ToolOutput{out};
           }
         }
         auto r = drawing::detect_grids(in.cfg, in.file, in.w, in.h, scale);
         ctx->on_model([&] {
           ctx->grids[in.id] = r;
           if (ctx->on_change) ctx->on_change();
           return 0;
         });
         json out = drawing::to_json(r);
         out["sheet_id"] = in.id;
         return ToolOutput{out};
       },
       /*model_thread=*/false});
}

}  // namespace mcc::mcp
