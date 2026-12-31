#include "agent/questions.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <set>

#include "agent/missing_drawings.hpp"
#include "agent/planner.hpp"

namespace mcc::agent {

using nlohmann::json;

namespace {

struct Words {
  std::set<std::string> plain, exact;  // exact: marks, sizes and grid labels, which must agree
};
Words words(const std::string& text) {
  std::string t = text;
  for (const auto& n : drawing_numbers(text))
    for (auto at = t.find(n); at != std::string::npos; at = t.find(n)) t.erase(at, n.size());
  Words w;
  std::string word;
  auto flush = [&] {
    if (word.empty()) return;
    // Anything with a digit, and short capitals: "P" and "AA" are grid lines, and P/17 is not Q/17.
    const bool digit = std::any_of(word.begin(), word.end(), [](unsigned char c) { return std::isdigit(c); });
    const bool label = word.size() <= 2 && std::all_of(word.begin(), word.end(), [](unsigned char c) { return std::isupper(c); });
    if (digit || label) w.exact.insert(word);
    std::transform(word.begin(), word.end(), word.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (!digit && !label) w.plain.insert(word);
    word.clear();
  };
  for (unsigned char c : t) {
    if (std::isalnum(c)) word += char(c);
    else flush();
  }
  flush();
  return w;
}

void rewrite(Uncertainty& u, const WorkItem& item) {
  u.element_ids = json::array();
  std::string stopped;
  for (const auto& part : u.evidence) {
    for (const auto& id : part["element_ids"])
      if (std::find(u.element_ids.begin(), u.element_ids.end(), id) == u.element_ids.end()) u.element_ids.push_back(id);
    if (part.value("stopped_early", false)) stopped += (stopped.empty() ? "" : ", ") + part.value("sheet_id", "");
  }
  u.question = std::format("{} {}: {} built but not certain (orange). Select them, check a few against the drawing, then set Status to Verified in Properties.",
                           item.storey, plural(item.category), u.element_ids.size());
  if (!stopped.empty()) u.question += std::format(" The agent stopped early on {}, so some may also be missing there.", stopped);
}

}  // namespace

bool same_question(const std::string& a, const std::string& b) {
  if (a == b) return true;
  const Words x = words(a), y = words(b);
  if (x.exact != y.exact) return false;
  std::size_t both = 0;
  for (const auto& w : x.plain) both += y.plain.contains(w);
  const std::size_t all = x.plain.size() + y.plain.size() - both;
  return all > 0 && double(both) / double(all) >= 0.6;
}

void review_elements(JobStore& store, const WorkItem& item, const json& element_ids, bool stopped_early) {
  std::optional<Uncertainty> q;
  for (const auto& u : store.uncertainties(item.job_id, "open")) {
    if (u.kind != kReviewKind) continue;
    const auto owner = store.item(u.item_id);
    if (owner && owner->storey == item.storey && owner->category == item.category) q = u;
  }
  const bool existed = q.has_value();
  if (!existed) {
    if (element_ids.empty()) return;
    q.emplace();
    q->job_id = item.job_id;
    q->item_id = item.id;
    q->kind = kReviewKind;
  }
  json parts = json::array();
  for (const auto& p : q->evidence)
    if (p.value("item_id", std::int64_t{0}) != item.id) parts.push_back(p);
  if (!element_ids.empty()) parts.push_back({{"sheet_id", item.sheet_id}, {"item_id", item.id}, {"element_ids", element_ids}, {"stopped_early", stopped_early}});
  if (parts.empty()) return store.resolve_uncertainty(q->id, "resolved", "nothing left to check");
  q->evidence = parts;
  rewrite(*q, item);
  if (existed) store.update_uncertainty(*q);
  else store.add_uncertainty(*q);
}

bool asks_to_review(const Uncertainty& u) {
  return u.kind == kReviewKind || u.question.starts_with("The agent could not finish") || u.question.find("are Unverified: please confirm") != std::string::npos;
}

int close_settled(JobStore& store, const std::vector<Uncertainty>& open, const std::function<bool(std::int64_t)>& doubtful) {
  int closed = 0;
  for (const auto& u : open) {
    if (!asks_to_review(u) || u.element_ids.empty()) continue;
    if (std::any_of(u.element_ids.begin(), u.element_ids.end(), [&](const json& id) { return id.is_number_integer() && doubtful(id.get<std::int64_t>()); })) continue;
    store.resolve_uncertainty(u.id, "resolved", "none of its elements is Unverified any more");
    for (const auto& part : u.evidence)  // checked by the user: finished, not to be done again after the next lesson
      if (part.is_object() && part.contains("item_id"))
        if (const auto w = store.item(part["item_id"].get<std::int64_t>()); w && w->status == item_status::kUncertain) store.set_item_status(w->id, item_status::kDone, w->result);
    ++closed;
  }
  return closed;
}

}  // namespace mcc::agent
