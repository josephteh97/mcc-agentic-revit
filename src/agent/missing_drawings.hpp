#pragma once
// Drawings the loaded sheets refer to ("ALL RS1 & WS1 SHALL REFER TO TGCH-TD-S-100-SD-06 DRAWING") that are not loaded
// themselves. The user gets one question per drawing; it closes by itself when the drawing arrives.
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "agent/job_store.hpp"

namespace mcc::agent {

inline constexpr const char* kDrawingKind = "drawing";  // Uncertainty::kind
// ECMAScript regex (case-insensitive) for a drawing number, for search_text.
inline constexpr const char* kDrawingNumberPattern = R"([A-Z]{2,8}(-[A-Z0-9]{1,8}){3,8})";

struct MissingDrawing {
  std::string number;
  nlohmann::json refs = nlohmann::json::array();  // [{sheet_id, quote, bbox}], one per sheet and text
};

std::vector<std::string> drawing_numbers(const std::string& text);
// loaded: sheet ids (file names) and drawing numbers of the loaded sheets.
bool is_loaded(const std::string& number, const std::vector<std::string>& loaded);
// hits: search_text hits for kDrawingNumberPattern. Only numbers of this project count (same first two parts as a loaded one).
std::vector<MissingDrawing> find_missing_drawings(const nlohmann::json& hits, const std::vector<std::string>& loaded);
std::string missing_drawings_message(const std::vector<MissingDrawing>& missing);

// The number a "drawing" question asks for ("" for other questions).
std::string drawing_asked_for(const Uncertainty& u);
// Asks for the drawing, once per job.
void ask_for_drawing(JobStore& store, std::int64_t job_id, const MissingDrawing& m);
// Folds the questions of an item that come down to a drawing already asked for into that question.
int fold_into_drawing_questions(JobStore& store, const WorkItem& item);

struct ArrivedDrawings {
  std::vector<std::string> numbers;
  std::vector<std::string> redo;  // titles of the work items put back in the queue
};
// Closes the questions whose drawing is loaded now and queues the work that waited for it.
ArrivedDrawings drawings_arrived(JobStore& store, const std::vector<std::string>& loaded);

}  // namespace mcc::agent
