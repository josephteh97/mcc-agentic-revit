#include "agent/visual_training.hpp"

#include <SQLiteCpp/Database.h>
#include <SQLiteCpp/Statement.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <fstream>
#include <sstream>

#include "agent/job_runner.hpp"  // json_object_in
#include "core/utf8.hpp"

namespace mcc::agent {

using nlohmann::json;
namespace fs = std::filesystem;

namespace {

const std::vector<VisualClass>& usual_classes() {
  static const std::vector<VisualClass> c = {
      {"Column", "Small square, rectangle or circle, often solid or hatched, usually at or near a grid intersection, with a mark such as C1."},
      {"Beam", "Two long parallel lines (often dashed) between columns or walls, with a mark such as B1."},
      {"Wall", "A solid or hatched band between two edges, one wall thickness apart, often around lifts, stairs and shafts."},
      {"Slab", "The floor area between beams, with a mark such as S1 or a thickness; not a line but a region."},
      {"Slab opening", "A hole in the floor, usually a rectangle with crossing diagonals or marked VOID."},
      {"Staircase", "Many short parallel lines (treads), with an arrow and UP or DN."},
      {"Grid line", "A thin line ending in a circle with a number or letter. Not a structural element."},
      {kNotAnElement, "Dimension lines, text, hatching, tables: nothing to build."},
  };
  return c;
}

std::string read_file(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return f ? ss.str() : std::string{};
}

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return s;
}

std::string known_label(const std::string& said, const std::vector<VisualClass>& classes) {
  const std::string s = lower(said);
  for (const auto& c : classes)
    if (const std::string n = lower(c.name); s == n || s == n + "s") return c.name;
  return {};
}

std::string class_list(const std::vector<VisualClass>& classes) {
  std::string s;
  for (const auto& c : classes) s += std::format("- {}{}\n", c.name, c.description.empty() ? "" : ": " + c.description);
  return s;
}

std::string line_for(std::size_t number, const VisualExample& e) {
  std::string s = std::format("{}. {}", number, e.label);
  if (!e.mistaken_for.empty()) s += std::format(" (NOT {}: you got this wrong before)", e.mistaken_for);
  if (!e.note.empty()) s += ": " + e.note.substr(0, 200);
  return s + "\n";
}

ExampleSheet make_sheet(const VisualStore& store, const std::vector<VisualExample>& picked) {
  ExampleSheet s;
  std::vector<std::string> pngs;
  for (const auto& e : picked) {
    std::string png = store.image_png(e);
    if (png.empty()) continue;
    pngs.push_back(std::move(png));
    s.text += line_for(pngs.size(), e);
  }
  s.count = int(pngs.size());
  if (!pngs.empty()) s.png = contact_sheet(pngs);
  return s;
}

std::vector<std::string> pictures(const ExampleSheet& examples, const std::string& picture) {
  std::vector<std::string> v;
  if (!examples.png.empty()) v.push_back(examples.png);
  v.push_back(picture);
  return v;
}

std::string examples_intro(const ExampleSheet& e) {
  if (e.png.empty()) return "The image";
  return std::format("Image 1 holds {} small pictures the user has named, left to right, top to bottom (4 per row); the red frame marks what is meant:\n{}\nImage 2",
                     e.count, e.text);
}

}  // namespace

// ---------------- store ----------------

VisualStore::VisualStore(const fs::path& dir) : dir_(dir) {
  fs::create_directories(dir_ / "visual");
  db_ = std::make_unique<SQLite::Database>(core::to_utf8(dir_ / "visual.sqlite"), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
  db_->setBusyTimeout(10000);
  const bool fresh = !db_->tableExists("classes");
  db_->exec(
      "CREATE TABLE IF NOT EXISTS classes (name TEXT PRIMARY KEY, description TEXT NOT NULL DEFAULT '', seq INTEGER NOT NULL DEFAULT 0);"
      "CREATE TABLE IF NOT EXISTS examples (id INTEGER PRIMARY KEY AUTOINCREMENT, label TEXT NOT NULL, mistaken_for TEXT NOT NULL DEFAULT '',"
      "  note TEXT NOT NULL DEFAULT '', project TEXT NOT NULL DEFAULT '', sheet_id TEXT NOT NULL DEFAULT '', bbox TEXT NOT NULL,"
      "  image_file TEXT NOT NULL DEFAULT '', created TEXT NOT NULL DEFAULT (datetime('now','localtime')));"
      "CREATE TABLE IF NOT EXISTS tests (id INTEGER PRIMARY KEY AUTOINCREMENT, scores TEXT NOT NULL,"
      "  created TEXT NOT NULL DEFAULT (datetime('now','localtime')));");
  if (fresh)
    for (const auto& c : usual_classes()) save_class(c);
}

VisualStore::~VisualStore() = default;

std::vector<VisualClass> VisualStore::classes() const {
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "SELECT name, description FROM classes ORDER BY seq, rowid");
  std::vector<VisualClass> out;
  while (q.executeStep()) out.push_back({q.getColumn(0).getString(), q.getColumn(1).getString()});
  return out;
}

void VisualStore::save_class(const VisualClass& c) {
  if (c.name.empty()) return;
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_,
                      "INSERT INTO classes(name, description, seq) VALUES(?1, ?2, (SELECT COALESCE(MAX(seq), 0) + 1 FROM classes)) "
                      "ON CONFLICT(name) DO UPDATE SET description = ?2");
  q.bind(1, c.name);
  q.bind(2, c.description);
  q.exec();
}

void VisualStore::delete_class(const std::string& name) {
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "DELETE FROM classes WHERE name = ?1 AND NOT EXISTS (SELECT 1 FROM examples WHERE label = ?1)");
  q.bind(1, name);
  q.exec();
}

std::vector<VisualExample> VisualStore::examples(const std::string& label) const {
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "SELECT id, label, mistaken_for, note, project, sheet_id, bbox, image_file, created FROM examples WHERE ?1 = '' OR label = ?1 ORDER BY id DESC");
  q.bind(1, label);
  std::vector<VisualExample> out;
  while (q.executeStep()) {
    VisualExample e;
    e.id = q.getColumn(0).getInt64();
    e.label = q.getColumn(1).getString();
    e.mistaken_for = q.getColumn(2).getString();
    e.note = q.getColumn(3).getString();
    e.project = q.getColumn(4).getString();
    e.sheet_id = q.getColumn(5).getString();
    if (const json b = json::parse(q.getColumn(6).getString(), nullptr, false); b.is_array() && b.size() == 4) e.bbox = b.get<drawing::Rect>();
    e.image_file = q.getColumn(7).getString();
    e.created = q.getColumn(8).getString();
    out.push_back(std::move(e));
  }
  return out;
}

std::int64_t VisualStore::add_example(VisualExample e, const std::string& png) {
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "INSERT INTO examples(label, mistaken_for, note, project, sheet_id, bbox) VALUES(?, ?, ?, ?, ?, ?)");
  q.bind(1, e.label);
  q.bind(2, e.mistaken_for);
  q.bind(3, e.note);
  q.bind(4, e.project);
  q.bind(5, e.sheet_id);
  q.bind(6, json(e.bbox).dump());
  q.exec();
  const std::int64_t id = db_->getLastInsertRowid();
  const std::string file = std::format("example-{}.png", id);
  std::ofstream(dir_ / "visual" / file, std::ios::binary) << png;
  SQLite::Statement u(*db_, "UPDATE examples SET image_file = ? WHERE id = ?");
  u.bind(1, file);
  u.bind(2, id);
  u.exec();
  return id;
}

void VisualStore::delete_example(std::int64_t id) {
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "DELETE FROM examples WHERE id = ?");
  q.bind(1, id);
  q.exec();
  std::error_code ec;
  fs::remove(dir_ / "visual" / std::format("example-{}.png", id), ec);
}

std::string VisualStore::image_png(const VisualExample& e) const { return e.image_file.empty() ? std::string{} : read_file(dir_ / "visual" / e.image_file); }

void VisualStore::save_test(const std::map<std::string, VisualScore>& scores) {
  json j = json::object();
  for (const auto& [name, s] : scores) j[name] = {s.right, s.total};
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "INSERT INTO tests(scores) VALUES(?)");
  q.bind(1, j.dump());
  q.exec();
}

std::map<std::string, VisualScore> VisualStore::last_test(std::string* when) const {
  std::map<std::string, VisualScore> out;
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "SELECT scores, created FROM tests ORDER BY id DESC LIMIT 1");
  if (!q.executeStep()) return out;
  const json j = json::parse(q.getColumn(0).getString(), nullptr, false);
  if (j.is_object())
    for (const auto& [name, s] : j.items()) out[name] = {s[0].get<int>(), s[1].get<int>()};
  if (when) *when = q.getColumn(1).getString();
  return out;
}

// ---------------- pictures ----------------

std::string example_picture(const drawing::DrawingSet& sheets, const std::string& sheet_id, const drawing::Rect& box) {
  const auto& s = sheets.at(sheet_id);
  const double w = box[2] - box[0], h = box[3] - box[1];
  const double margin = std::max({0.5 * std::min(w, h), 0.25 * std::max(w, h), 15.0});  // enough to see what it stands between
  const drawing::Rect area{std::max(0.0, box[0] - margin), std::max(0.0, box[1] - margin), std::min(s.width_pt, box[2] + margin), std::min(s.height_pt, box[3] + margin)};
  const double longest = std::max(area[2] - area[0], area[3] - area[1]);
  auto r = sheets.render(sheet_id, std::clamp(640.0 * 72 / longest, 20.0, 400.0), area);
  auto& img = r.image;
  auto dot = [&](int x, int y) {
    if (x < 0 || y < 0 || x >= img.width || y >= img.height) return;
    auto* p = &img.rgba[(std::size_t(y) * img.width + x) * 4];
    p[0] = 230, p[1] = 20, p[2] = 20, p[3] = 255;
  };
  const int gap = 3;  // outside the box, so the frame hides none of its lines
  const int x0 = int((box[0] - r.region[0]) * r.px_per_pt) - gap, x1 = int((box[2] - r.region[0]) * r.px_per_pt) + gap;
  const int y0 = int((box[1] - r.region[1]) * r.px_per_pt) - gap, y1 = int((box[3] - r.region[1]) * r.px_per_pt) + gap;
  for (int t = 0; t < 3; ++t) {
    for (int x = x0 - t; x <= x1 + t; ++x) dot(x, y0 - t), dot(x, y1 + t);
    for (int y = y0 - t; y <= y1 + t; ++y) dot(x0 - t, y), dot(x1 + t, y);
  }
  return drawing::encode_png(img);
}

std::string contact_sheet(const std::vector<std::string>& pngs, int columns, int tile) {
  if (pngs.empty()) return {};
  constexpr int kGap = 6;
  const int n = int(pngs.size()), across = std::min(columns, n), down = (n + columns - 1) / columns;
  drawing::Image out;
  out.width = across * (tile + kGap) + kGap;
  out.height = down * (tile + kGap) + kGap;
  out.rgba.assign(std::size_t(out.width) * out.height * 4, 120);
  for (std::size_t i = 3; i < out.rgba.size(); i += 4) out.rgba[i] = 255;
  for (int i = 0; i < n; ++i) {
    const int ox = kGap + (i % columns) * (tile + kGap), oy = kGap + (i / columns) * (tile + kGap);
    const auto img = drawing::decode_png(pngs[std::size_t(i)]);
    const double scale = img && img->width > 0 && img->height > 0 ? std::min(double(tile) / img->width, double(tile) / img->height) : 0;
    const int w = img ? int(img->width * scale) : 0, h = img ? int(img->height * scale) : 0;
    const int dx = (tile - w) / 2, dy = (tile - h) / 2;
    for (int y = 0; y < tile; ++y)
      for (int x = 0; x < tile; ++x) {
        int c[3] = {255, 255, 255};
        if (x >= dx && x < dx + w && y >= dy && y < dy + h) {
          // average of the source pixels under this one, so thin lines stay visible
          const int sx0 = int((x - dx) / scale), sy0 = int((y - dy) / scale);
          const int sx1 = std::clamp(int((x - dx + 1) / scale), sx0 + 1, img->width), sy1 = std::clamp(int((y - dy + 1) / scale), sy0 + 1, img->height);
          int sum[3] = {0, 0, 0}, count = 0;
          for (int sy = sy0; sy < std::min(sy1, img->height); ++sy)
            for (int sx = sx0; sx < std::min(sx1, img->width); ++sx, ++count)
              for (int k = 0; k < 3; ++k) sum[k] += img->rgba[(std::size_t(sy) * img->width + sx) * 4 + k];
          if (count)
            for (int k = 0; k < 3; ++k) c[k] = sum[k] / count;
        }
        auto* p = &out.rgba[(std::size_t(oy + y) * out.width + ox + x) * 4];
        for (int k = 0; k < 3; ++k) p[k] = std::uint8_t(c[k]);
      }
  }
  return drawing::encode_png(out);
}

// ---------------- what the model is shown ----------------

ExampleSheet example_sheet(const VisualStore& store, std::int64_t skip, std::size_t per_class, std::size_t limit) {
  std::vector<VisualExample> picked;
  for (const auto& c : store.classes()) {
    auto all = store.examples(c.name);
    std::erase_if(all, [&](const VisualExample& e) { return e.id == skip; });
    std::stable_sort(all.begin(), all.end(), [](const VisualExample& a, const VisualExample& b) { return !a.mistaken_for.empty() && b.mistaken_for.empty(); });
    for (std::size_t i = 0; i < std::min(per_class, all.size()) && picked.size() < limit; ++i) picked.push_back(all[i]);
  }
  return make_sheet(store, picked);
}

ExampleSheet examples_for_building(const VisualStore& store, const std::string& category) {
  std::vector<VisualExample> picked, others;
  for (const auto& e : store.examples()) {
    if (e.label == category && picked.size() < 5) picked.push_back(e);
    else if (e.mistaken_for == category && others.size() < 3) others.push_back(e);
  }
  picked.insert(picked.end(), others.begin(), others.end());
  ExampleSheet s = make_sheet(store, picked);
  if (s.png.empty()) return s;
  std::string description;
  for (const auto& c : store.classes())
    if (c.name == category) description = c.description;
  s.text = std::format("The user trained you to recognise a {} on a plan{}\nThe image holds {} small pictures the user has named, left to right, top to bottom (4 per row); the "
                       "red frame marks what is meant. They show what things look like; they are not a list of what to build:\n{}",
                       lower(category), description.empty() ? "." : ": " + description, s.count, s.text);
  return s;
}

VisualGuess parse_guess(const json& j, const std::vector<VisualClass>& classes) {
  VisualGuess g;
  if (!j.is_object()) return g;
  if (j.contains("label") && j["label"].is_string()) g.label = known_label(j["label"], classes);
  if (j.contains("confidence") && j["confidence"].is_number()) g.confidence = std::clamp(j["confidence"].get<double>(), 0.0, 1.0);
  if (j.contains("why") && j["why"].is_string()) g.why = j["why"].get<std::string>();
  return g;
}

std::vector<VisualGuess> parse_found(const json& j, const std::vector<VisualClass>& classes, const drawing::Rect& region) {
  std::vector<VisualGuess> out;
  if (!j.is_object() || !j.contains("elements") || !j["elements"].is_array()) return out;
  for (const auto& e : j["elements"]) {
    VisualGuess g = parse_guess(e, classes);
    if (g.label.empty() || g.label == kNotAnElement || !e.contains("box") || !e["box"].is_array() || e["box"].size() != 4) continue;
    if (!std::all_of(e["box"].begin(), e["box"].end(), [](const json& v) { return v.is_number(); })) continue;
    double b[4];
    for (int i = 0; i < 4; ++i) b[i] = std::clamp(e["box"][std::size_t(i)].get<double>(), 0.0, 1000.0) / 1000.0;
    const double w = region[2] - region[0], h = region[3] - region[1];
    g.bbox = {region[0] + std::min(b[0], b[2]) * w, region[1] + std::min(b[1], b[3]) * h, region[0] + std::max(b[0], b[2]) * w, region[1] + std::max(b[1], b[3]) * h};
    if (g.bbox[2] - g.bbox[0] < 0.5 || g.bbox[3] - g.bbox[1] < 0.5) continue;
    out.push_back(std::move(g));
    if (out.size() >= 40) break;
  }
  return out;
}

VisualGuess identify(const VlmClient& client, const std::vector<VisualClass>& classes, const ExampleSheet& examples, const std::string& picture) {
  const std::string prompt = std::format(
      "You read structural plan drawings. {} shows part of a plan with ONE thing in a red frame. Which of these is it?\n{}\n"
      "Compare it with the user's examples first; they count more than general knowledge. The red frame is not part of the drawing. Reply with one JSON "
      "object: {{\"label\": \"<one of the names above>\", \"confidence\": 0..1, \"why\": \"<what you see, under 20 words>\"}}",
      examples_intro(examples), class_list(classes));
  const auto r = client.chat({ChatMessage::user(prompt, pictures(examples, picture))}, {.json_mode = true, .max_tokens = 400});
  return parse_guess(json_object_in(r.content), classes);
}

std::vector<VisualGuess> find_elements(const VlmClient& client, const std::vector<VisualClass>& classes, const ExampleSheet& examples, const std::string& picture,
                                       const drawing::Rect& region) {
  const std::string prompt = std::format(
      "You read structural plan drawings. {} shows part of a plan. Find the structural elements in it, at most 25, the clearest first. The kinds:\n{}\n"
      "Compare with the user's examples first; they count more than general knowledge. Reply with one JSON object: {{\"elements\": [{{\"label\": \"<one of the "
      "names above>\", \"box\": [x0, y0, x1, y1], \"confidence\": 0..1}}]}}. Box coordinates run from 0 to 1000 across the width and the height of that image.",
      examples_intro(examples), class_list(classes));
  const auto r = client.chat({ChatMessage::user(prompt, pictures(examples, picture))}, {.json_mode = true, .max_tokens = 2500});
  return parse_found(json_object_in(r.content), classes, region);
}

}  // namespace mcc::agent
