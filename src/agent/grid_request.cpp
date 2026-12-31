#include "agent/grid_request.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>

namespace mcc::agent {

using model::Category;
using model::Element;
using model::ElementId;
using model::Grid;

namespace {

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return s;
}

const Grid& grid_of(const Element* e) { return std::get<Grid>(e->data); }

// Case-sensitive ('A' and 'a' are different lines); another case is taken when only one line can be meant.
const Element* find_label(const std::vector<const Element*>& grids, const std::string& label) {
  const Element* other = nullptr;
  int others = 0;
  for (const auto* e : grids) {
    if (grid_of(e).label == label) return e;
    if (lower(grid_of(e).label) == lower(label)) other = e, ++others;
  }
  return others == 1 ? other : nullptr;
}

std::vector<const Element*> between(const std::vector<const Element*>& grids, const Element* from, const Element* to) {
  const Grid &a = grid_of(from), &b = grid_of(to);
  const double len = std::hypot(a.end.x - a.start.x, a.end.y - a.start.y);
  if (len < 1) return {from, to};
  const double nx = -(a.end.y - a.start.y) / len, ny = (a.end.x - a.start.x) / len;  // square to the line
  auto side = [&](const Grid& g) { return (g.start.x - a.start.x) * nx + (g.start.y - a.start.y) * ny; };
  auto parallel = [&](const Grid& g) { return std::abs((g.end.x - g.start.x) * nx + (g.end.y - g.start.y) * ny) < 0.02 * std::hypot(g.end.x - g.start.x, g.end.y - g.start.y); };
  if (!parallel(b)) return {from, to};
  const double lo = std::min(0.0, side(b)) - 1, hi = std::max(0.0, side(b)) + 1;
  std::vector<const Element*> out;
  for (const auto* e : grids)
    if (parallel(grid_of(e)) && side(grid_of(e)) >= lo && side(grid_of(e)) <= hi) out.push_back(e);
  return out;
}

}  // namespace

GridDeleteRequest grid_delete_request(const model::Document& doc, const std::string& text, const std::vector<ElementId>& selected) {
  GridDeleteRequest r;
  // Words; "RDD-RDM" is "RDD to RDM" unless there is a line with that very name.
  const auto grids = doc.elements(Category::Grid);
  std::vector<std::string> words;
  std::string word;
  auto flush = [&] {
    if (const auto dash = word.find('-'); dash != std::string::npos && dash > 0 && dash + 1 < word.size() && !find_label(grids, word)) {
      words.push_back(word.substr(0, dash));
      words.push_back("to");
      words.push_back(word.substr(dash + 1));
    } else if (!word.empty()) {
      words.push_back(word);
    }
    word.clear();
  };
  for (unsigned char c : text) {
    if (std::isspace(c) || std::string(",;:.!?\"()").find(char(c)) != std::string::npos) flush();
    else word += char(c);
  }
  flush();

  // Every word must belong to the request: "delete the columns on grid RDG" and "why did you delete grid RDG" do not.
  static const std::set<std::string> polite = {"please", "pls", "can", "could", "you", "help", "me", "to", "now", "ok"};
  static const std::set<std::string> filler = {"a", "an", "the", "of", "line", "lines", "gridline", "gridlines", "grid", "grids", "label", "labels", "labelled", "named", "called",
                                               "and", "&", "for", "me", "please", "pls", "now", "from", "in", "model", "out"};
  std::size_t i = 0;
  while (i < words.size() && polite.contains(lower(words[i]))) ++i;
  if (i >= words.size()) return r;
  const std::string verb = lower(words[i]);
  if (verb != "delete" && verb != "remove" && verb != "erase") return r;
  bool about_grids = false, all = false, these = false;
  std::vector<const Element*> found;
  const Element* last = nullptr;
  bool range = false, between_two = false;
  for (++i; i < words.size(); ++i) {
    const std::string w = lower(words[i]);
    if (w.starts_with("grid")) about_grids = true;
    if (w == "all" || w == "every") all = true;
    else if (w == "these" || w == "this" || w == "selected" || w == "those") these = true;
    else if (w == "between") between_two = true;
    else if ((w == "to" || (w == "and" && between_two) || w == "until" || w == "till") && last) range = true;
    else if (const Element* e = find_label(grids, words[i]); e && !(filler.contains(w) && grid_of(e).label != words[i])) {
      if (range && last) {
        for (const auto* x : between(grids, last, e)) found.push_back(x);
      } else {
        found.push_back(e);
      }
      last = e;
      range = false;
      if (found.size() > 1) between_two = false;
    } else if (!filler.contains(w)) {
      // A name we do not have ("RDZ", "15"), or a word about something else.
      const bool name = std::any_of(words[i].begin(), words[i].end(), [](unsigned char c) { return std::isdigit(c) || std::isupper(c); }) && words[i].size() <= 6;
      if (!name) return {};
      r.unknown.push_back(words[i]);
    }
  }
  if (!about_grids) return {};
  // Two lines with one name: both go, as with the delete_grids tool.
  std::set<std::string> names;
  for (const auto* e : found) names.insert(grid_of(e).label);
  for (const auto* e : grids)
    if (names.contains(grid_of(e).label)) found.push_back(e);
  if (found.empty() && r.unknown.empty()) {
    for (const auto* e : grids)
      if (all || (these && std::find(selected.begin(), selected.end(), e->id) != selected.end())) found.push_back(e);
    if (!all && !these) return {};  // which ones? let the agent answer
  }
  r.asked = true;
  for (const auto* e : found)
    if (std::find(r.ids.begin(), r.ids.end(), e->id) == r.ids.end()) r.ids.push_back(e->id);
  return r;
}

}  // namespace mcc::agent
