#include "agent/missing_drawings.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <regex>
#include <set>

namespace mcc::agent {

using nlohmann::json;

namespace {

std::string upper(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::toupper(c)); });
  return s;
}

// "TGCH-TD" of "TGCH-TD-S-100-SD-06"
std::string project_part(const std::string& number) {
  const auto first = number.find('-');
  const auto second = first == std::string::npos ? first : number.find('-', first + 1);
  return number.substr(0, second);
}

std::string question_for(const std::string& number, const json& evidence) {
  std::set<std::string> sheets;
  std::string quote, needed;
  int lines = 0;
  for (const auto& e : evidence) {
    if (e.contains("needed_for")) {
      if (++lines <= 4) needed += "\n- " + e["needed_for"].get<std::string>();
      continue;
    }
    sheets.insert(e.value("sheet_id", ""));
    if (quote.empty()) quote = e.value("quote", "");
  }
  std::string s = std::format("Please add drawing {}: it is not loaded.", number);
  if (!sheets.empty()) {
    s += std::format(" {}{} refers to it: \"{}\"", *sheets.begin(), sheets.size() > 1 ? std::format(" (and {} more)", sheets.size() - 1) : "", quote.substr(0, 160));
  }
  if (lines) s += "\nWaiting for it:" + needed;
  if (lines > 4) s += std::format("\n- and {} more", lines - 4);
  return s;
}

}  // namespace

std::vector<std::string> drawing_numbers(const std::string& text) {
  static const std::regex re(std::string("\\b") + kDrawingNumberPattern + "\\b", std::regex::ECMAScript);
  std::vector<std::string> out;
  const std::string t = upper(text);
  for (std::sregex_iterator it(t.begin(), t.end(), re), end; it != end; ++it)
    if (std::find(out.begin(), out.end(), it->str()) == out.end()) out.push_back(it->str());
  return out;
}

bool is_loaded(const std::string& number, const std::vector<std::string>& loaded) {
  // A revision written behind the number ("...-SD-06-A", "...-SD-06-REV2") is the same drawing.
  static const std::regex revision("-(REV\\d*|R\\d+|[A-Z]\\d?)$");
  const std::string n = upper(number);
  if (const std::string plain = std::regex_replace(n, revision, ""); plain != n && std::count(plain.begin(), plain.end(), '-') >= 3 && is_loaded(plain, loaded)) return true;
  return std::any_of(loaded.begin(), loaded.end(), [&](const std::string& s) {
    const std::string id = upper(s);
    // Not in the middle of a longer number: S-100-SD-0 is not S-100-SD-06.
    for (auto at = id.find(n); at != std::string::npos; at = id.find(n, at + 1))
      if (at + n.size() == id.size() || !std::isalnum(static_cast<unsigned char>(id[at + n.size()]))) return true;
    return false;
  });
}

std::vector<MissingDrawing> find_missing_drawings(const json& hits, const std::vector<std::string>& loaded) {
  std::set<std::string> projects;
  for (const auto& s : loaded)
    for (const auto& n : drawing_numbers(s)) projects.insert(project_part(n));
  std::vector<MissingDrawing> out;
  for (const auto& h : hits) {
    const std::string text = h.value("text", "");
    for (const auto& n : drawing_numbers(text)) {
      if (!projects.contains(project_part(n)) || is_loaded(n, loaded)) continue;
      auto it = std::find_if(out.begin(), out.end(), [&](const MissingDrawing& m) { return m.number == n; });
      if (it == out.end()) it = out.insert(out.end(), {n});
      const std::string sheet = h.value("sheet_id", "");
      const bool known = std::any_of(it->refs.begin(), it->refs.end(), [&](const json& r) { return r["sheet_id"] == sheet && r["quote"] == text; });
      if (!known) it->refs.push_back({{"sheet_id", sheet}, {"quote", text}, {"bbox", h.value("bbox", json())}});
    }
  }
  return out;
}

std::string missing_drawings_message(const std::vector<MissingDrawing>& missing) {
  if (missing.empty()) return {};
  std::string s = missing.size() == 1 ? "One drawing is referred to but not loaded. Please add it:" : std::format("{} drawings are referred to but not loaded. Please add them:", missing.size());
  for (std::size_t i = 0; i < missing.size() && i < 15; ++i)
    s += std::format("\n- {} (\"{}\")", missing[i].number, missing[i].refs[0].value("quote", "").substr(0, 120));
  if (missing.size() > 15) s += std::format("\n- and {} more", missing.size() - 15);
  return s + "\nUse File > Add drawings, or drop the PDFs on the window.";
}

std::string drawing_asked_for(const Uncertainty& u) {
  if (u.kind != kDrawingKind || !u.evidence.is_array() || u.evidence.empty() || !u.evidence[0].is_object()) return {};
  return u.evidence[0].value("drawing", "");
}

void ask_for_drawing(JobStore& store, std::int64_t job_id, const MissingDrawing& m) {
  if (m.refs.empty()) return;
  for (const auto& u : store.uncertainties(job_id))  // also the ones the user dismissed
    if (drawing_asked_for(u) == m.number && u.status != "resolved") return;
  Uncertainty u;
  u.job_id = job_id;
  u.kind = kDrawingKind;
  u.evidence = m.refs;
  u.evidence[0]["drawing"] = m.number;
  u.question = question_for(m.number, u.evidence);
  store.add_uncertainty(u);
}

int fold_into_drawing_questions(JobStore& store, const WorkItem& item) {
  int folded = 0;
  for (const auto& q : store.uncertainties(item.job_id, "open")) {
    if (q.item_id != item.id || q.kind == kDrawingKind) continue;
    const auto numbers = drawing_numbers(q.question);
    for (auto u : store.uncertainties(item.job_id, "open")) {
      const std::string asked = drawing_asked_for(u);
      if (asked.empty() || std::find(numbers.begin(), numbers.end(), asked) == numbers.end()) continue;
      const json entry = {{"needed_for", item.title + ": " + q.question.substr(0, 200)}, {"item_id", item.id}};
      if (std::find(u.evidence.begin(), u.evidence.end(), entry) == u.evidence.end()) u.evidence.push_back(entry);
      for (const auto& id : q.element_ids) u.element_ids.push_back(id);
      u.question = question_for(asked, u.evidence);
      store.update_uncertainty(u);
      store.resolve_uncertainty(q.id, "resolved", "waits for drawing " + asked);
      ++folded;
      break;
    }
  }
  return folded;
}

ArrivedDrawings drawings_arrived(JobStore& store, const std::vector<std::string>& loaded) {
  ArrivedDrawings r;
  for (const auto& u : store.uncertainties(std::nullopt, "open")) {
    const std::string number = drawing_asked_for(u);
    if (number.empty() || !is_loaded(number, loaded)) continue;
    store.resolve_uncertainty(u.id, "resolved", "the drawing was added");
    if (std::find(r.numbers.begin(), r.numbers.end(), number) == r.numbers.end()) r.numbers.push_back(number);
    for (const auto& e : u.evidence) {
      if (!e.contains("item_id")) continue;
      const auto w = store.item(e["item_id"].get<std::int64_t>());
      if (!w || w->status == item_status::kPending || w->status == item_status::kRunning) continue;
      store.set_item_status(w->id, item_status::kPending, w->result);
      r.redo.push_back(w->title);
    }
  }
  return r;
}

}  // namespace mcc::agent
