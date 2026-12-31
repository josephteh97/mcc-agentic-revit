#pragma once
// Screenshot-guided edits (design D12): the user attaches a screenshot to a chat message, marks what to
// change, and says how. The elements meant are resolved (exactly from the element-id buffer of a view
// captured in the app; by the agent, confirmed by the user, for an external screenshot); the agent drafts
// an edit proposal; nothing changes until the user presses Apply, which runs every edit in ONE step.
#include <array>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "agent/teaching.hpp"
#include "agent/vlm_client.hpp"
#include "mcp/server.hpp"
#include "model/document.hpp"

namespace SQLite {
class Database;
}

namespace mcc::agent {

// A mark drawn on an attachment, in image pixels. rect: 2 corner points; ring: a freehand closed loop.
struct Mark {
  std::string kind = "rect";  // rect | ring
  std::vector<std::array<float, 2>> points;
  bool contains(float x, float y) const;
  std::array<float, 4> bounds() const;  // x0, y0, x1, y1
};

struct Attachment {
  std::int64_t id = 0;  // attachments table id (0 = not stored yet)
  std::string png;      // the image as PNG
  int width = 0, height = 0;
  std::string source = "external";  // capture_3d | capture_drawing | external
  std::vector<std::uint32_t> id_buffer;  // capture_3d: element id per pixel, top row first (0 = none)
  nlohmann::json camera;                 // capture_3d: camera state
  std::string sheet_id;                  // capture_drawing
  std::optional<std::array<double, 4>> sheet_region;  // capture_drawing: sheet points shown (x0, y0, x1, y1)
  std::vector<Mark> marks;
  std::string user_text;  // the message it was sent with
  std::string created;

  nlohmann::json meta() const;  // everything except png and id_buffer
  static Attachment from_meta(const nlohmann::json& meta, std::string png);
};

// Element ids under the marks of a captured 3D view (from its id buffer). Elements need at least
// min_pixels marked pixels, which ignores a sliver at the edge of a mark. No marks = nothing.
std::vector<model::ElementId> ids_under_marks(const Attachment& a, int min_pixels = 4);

// Sheet-point region covered by the marks of a captured drawing view (union of their bounds).
std::optional<std::array<double, 4>> marked_sheet_region(const Attachment& a);

// Draws the marks onto the image (red outlines) so the model sees what the user marked.
std::string burn_marks(const std::string& png, const std::vector<Mark>& marks);

// PNG or JPEG bytes -> attachment image (re-encoded as PNG). Returns nullopt for anything else.
std::optional<Attachment> attachment_from_file_bytes(const std::string& bytes);

// ---- proposals ----

struct EditOp {
  std::string op;                 // set | define_type | add | delete
  model::ElementId element = 0;   // set / delete
  nlohmann::json data;            // set: data patch; define_type: the type; add: {"tool": ..., "item": {...}}
  nlohmann::json before;          // set: previous values of the patched fields (for the card)
  std::string label;              // "Column col:L1:A/1 (C1 800x800, L1)"
};

struct EditProposal {
  std::string user_text;
  std::string summary;
  std::vector<model::ElementId> elements;  // the elements the user meant
  std::vector<EditOp> ops;
  std::string source;  // "rule" (deterministic) | "model"

  // Asked for in chat (agent/draft_edits): the tool calls to repeat; `ops` then only describe the result.
  nlohmann::json calls = nlohmann::json::array();  // [{"tool", "arguments"}]
  std::string step_id;
  std::uint64_t revision = 0;             // of the model the calls were tried on
  std::set<model::ElementId> confirmed;  // become the user's (Verified) on Apply

  std::string render() const;  // card text: one line per edit, up to 20
  bool empty() const { return ops.empty(); }
};

// One line describing an element for cards and prompts.
std::string describe_element(const model::Document& doc, model::ElementId id);
// Compact table of elements for the model (id, category, key, type, level, position, status).
nlohmann::json element_table(const model::Document& doc, const std::vector<model::ElementId>& ids);

// Deterministic edits that need no model: "make these 900x900" (columns/beams get a type of that size),
// "delete these". Returns an empty proposal when the words are not one of those.
EditProposal rule_based_edit(const model::Document& doc, const std::string& text, const std::vector<model::ElementId>& targets);

// Validates the model's JSON edit list against the document and the allowed targets; fills before/labels.
// Edits that touch other elements, unknown fields or unknown types are dropped (and logged in summary).
EditProposal parse_edit(const nlohmann::json& j, const std::string& text, const model::Document& doc,
                        const std::vector<model::ElementId>& targets);

// Asks the model for an edit list (the screenshot with its marks burnt in, the targets, the types).
// Throws VlmError when the model is unreachable.
EditProposal propose_edit(const VlmClient& client, const Attachment& a, const std::string& text, const model::Document& doc,
                          const std::vector<model::ElementId>& targets);

struct Candidates {
  std::vector<model::ElementId> ids;
  std::string reason;
};
// External screenshot: which elements does it show / mark? The model compares it with a render of the
// model (optional) and the element table. Empty ids = nothing recognisable.
Candidates identify_elements(const VlmClient& client, const Attachment& a, const std::string& text, const model::Document& doc,
                             const std::optional<std::string>& model_render_png);
// Parses identify_elements' JSON (exposed for tests): keeps only ids that exist.
Candidates parse_candidates(const nlohmann::json& j, const model::Document& doc);

struct ApplyResult {
  std::string step_id;
  std::vector<model::ElementId> touched;  // set + added
  int deleted = 0;
  std::string text() const;
};
// Runs every edit through the MCP model tools inside one step `step_id` (one undo reverts all).
// Edited and added elements become Verified with evidence = the user's words + the attachment.
// On any failure the step is rolled back and std::runtime_error is thrown: the model is unchanged.
ApplyResult apply_edit(mcp::McpServer& server, model::Document& doc, const EditProposal& p, const std::string& step_id,
                       std::int64_t attachment_id);

// When the edit corrects every element of a type the same way (e.g. all C1 columns 800x800 -> 900x900),
// a lesson to offer through the learn-and-do confirm flow. Call BEFORE applying (it reads the old state).
std::optional<TeachingProposal> lesson_from_edit(const model::Document& doc, const EditProposal& p);

// ---- storage in the project file ----
void ensure_attachment_table(SQLite::Database& db);
void save_attachment(SQLite::Database& db, const Attachment& a);  // insert or replace by id
std::optional<Attachment> load_attachment(SQLite::Database& db, std::int64_t id);
std::int64_t max_attachment_id(SQLite::Database& db);

}  // namespace mcc::agent
