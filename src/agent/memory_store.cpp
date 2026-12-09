#include "agent/memory_store.hpp"

#include <SQLiteCpp/Database.h>
#include <SQLiteCpp/Statement.h>
#include <SQLiteCpp/Transaction.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <set>
#include <sstream>

#include "core/utf8.hpp"
#include "drawing/image.hpp"

namespace mcc::agent {

using nlohmann::json;
namespace fs = std::filesystem;

namespace {

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return s;
}

std::set<std::string> words(const std::string& s) {
  std::set<std::string> out;
  std::string w;
  for (char c : lower(s) + " ") {
    if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') w += c;
    else {
      if (w.size() >= 2) out.insert(w);
      w.clear();
    }
  }
  return out;
}

std::string blob(const std::vector<float>& v) { return std::string(reinterpret_cast<const char*>(v.data()), v.size() * sizeof(float)); }

std::vector<float> unblob(const SQLite::Column& c) {
  if (c.isNull()) return {};
  const int n = c.getBytes();
  std::vector<float> v(std::size_t(n) / sizeof(float));
  if (n) std::memcpy(v.data(), c.getBlob(), v.size() * sizeof(float));
  return v;
}

double cosine(const std::vector<float>& a, const std::vector<float>& b) {
  if (a.empty() || a.size() != b.size()) return 0;
  double dot = 0, na = 0, nb = 0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    dot += double(a[i]) * b[i];
    na += double(a[i]) * a[i];
    nb += double(b[i]) * b[i];
  }
  return na > 0 && nb > 0 ? dot / std::sqrt(na * nb) : 0;
}

bool in_scope(const std::string& scope, const std::string& owner, const std::string& project) {
  return scope == "global" || scope == "drawing_family" || owner == project;
}

constexpr const char* kEntryCols =
    "id, term, meaning, rule, scope, project, source, image_file, phash, embedding, enabled, use_count, summary_id, created";

DictEntry read_entry(SQLite::Statement& q) {
  DictEntry e;
  e.id = q.getColumn(0).getInt64();
  e.term = q.getColumn(1).getString();
  e.meaning = q.getColumn(2).getString();
  e.rule = q.getColumn(3).getString();
  e.scope = q.getColumn(4).getString();
  e.project = q.getColumn(5).getString();
  e.source = json::parse(q.getColumn(6).getString(), nullptr, false);
  if (e.source.is_discarded()) e.source = json::object();
  e.image_file = q.getColumn(7).getString();
  e.phash = static_cast<std::uint64_t>(q.getColumn(8).getInt64());
  e.embedding = unblob(q.getColumn(9));
  e.enabled = q.getColumn(10).getInt() != 0;
  e.use_count = q.getColumn(11).getInt();
  e.summary_id = q.getColumn(12).getInt64();
  e.created = q.getColumn(13).getString();
  return e;
}

constexpr const char* kLessonCols = "id, scope, project, trigger, rule, example, enabled, use_count, summary_id, created";

Lesson read_lesson(SQLite::Statement& q) {
  Lesson l;
  l.id = q.getColumn(0).getInt64();
  l.scope = q.getColumn(1).getString();
  l.project = q.getColumn(2).getString();
  l.trigger = q.getColumn(3).getString();
  l.rule = q.getColumn(4).getString();
  l.example = q.getColumn(5).getString();
  l.enabled = q.getColumn(6).getInt() != 0;
  l.use_count = q.getColumn(7).getInt();
  l.summary_id = q.getColumn(8).getInt64();
  l.created = q.getColumn(9).getString();
  return l;
}

}  // namespace

MemoryStore::MemoryStore(const fs::path& dir) : dir_(dir) {
  fs::create_directories(dir_ / "images");
  db_ = std::make_unique<SQLite::Database>(core::to_utf8(dir_ / "memory.sqlite"), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
  db_->setBusyTimeout(10000);
  db_->exec("PRAGMA journal_mode=WAL");
  db_->exec(
      "CREATE TABLE IF NOT EXISTS summaries (id INTEGER PRIMARY KEY AUTOINCREMENT, text TEXT NOT NULL, scope TEXT NOT NULL DEFAULT '',"
      "  project TEXT NOT NULL DEFAULT '', lesson_ids TEXT NOT NULL DEFAULT '[]', entry_ids TEXT NOT NULL DEFAULT '[]',"
      "  created TEXT NOT NULL DEFAULT (datetime('now')));"
      "CREATE TABLE IF NOT EXISTS lessons (id INTEGER PRIMARY KEY AUTOINCREMENT, scope TEXT NOT NULL, project TEXT NOT NULL DEFAULT '',"
      "  trigger TEXT NOT NULL DEFAULT '', rule TEXT NOT NULL, example TEXT NOT NULL DEFAULT '', enabled INTEGER NOT NULL DEFAULT 1,"
      "  use_count INTEGER NOT NULL DEFAULT 0, summary_id INTEGER NOT NULL DEFAULT 0, created TEXT NOT NULL DEFAULT (datetime('now')));"
      "CREATE TABLE IF NOT EXISTS dictionary (id INTEGER PRIMARY KEY AUTOINCREMENT, term TEXT NOT NULL, meaning TEXT NOT NULL,"
      "  rule TEXT NOT NULL DEFAULT '', scope TEXT NOT NULL, project TEXT NOT NULL DEFAULT '', source TEXT NOT NULL DEFAULT '{}',"
      "  image_file TEXT NOT NULL DEFAULT '', phash INTEGER NOT NULL DEFAULT 0, embedding BLOB, enabled INTEGER NOT NULL DEFAULT 1,"
      "  use_count INTEGER NOT NULL DEFAULT 0, summary_id INTEGER NOT NULL DEFAULT 0, created TEXT NOT NULL DEFAULT (datetime('now')));"
      "CREATE TABLE IF NOT EXISTS item_vectors (key TEXT PRIMARY KEY, vec BLOB NOT NULL);");
}

MemoryStore::~MemoryStore() = default;

fs::path MemoryStore::image_path(const DictEntry& e) const { return e.image_file.empty() ? fs::path{} : dir_ / "images" / e.image_file; }

std::optional<std::string> MemoryStore::image_png(const DictEntry& e) const {
  if (e.image_file.empty()) return std::nullopt;
  std::ifstream f(image_path(e), std::ios::binary);
  if (!f) return std::nullopt;
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

std::int64_t MemoryStore::add_summary(TeachingSummary s) {
  ++revision_;
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "INSERT INTO summaries(text, scope, project, lesson_ids, entry_ids) VALUES(?, ?, ?, ?, ?)");
  q.bind(1, s.text);
  q.bind(2, s.scope);
  q.bind(3, s.project);
  q.bind(4, s.lesson_ids.dump());
  q.bind(5, s.entry_ids.dump());
  q.exec();
  return db_->getLastInsertRowid();
}

std::int64_t MemoryStore::add_lesson(Lesson l) {
  ++revision_;
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "INSERT INTO lessons(scope, project, trigger, rule, example, enabled, summary_id) VALUES(?, ?, ?, ?, ?, ?, ?)");
  q.bind(1, l.scope);
  q.bind(2, l.project);
  q.bind(3, l.trigger);
  q.bind(4, l.rule);
  q.bind(5, l.example);
  q.bind(6, l.enabled ? 1 : 0);
  q.bind(7, l.summary_id);
  q.exec();
  return db_->getLastInsertRowid();
}

std::int64_t MemoryStore::add_entry(DictEntry e, const std::string& png) {
  ++revision_;
  if (!png.empty()) {
    if (auto img = drawing::decode_png(png)) e.phash = drawing::ink_dhash(*img);
  }
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_,
                      "INSERT INTO dictionary(term, meaning, rule, scope, project, source, phash, embedding, enabled, summary_id) "
                      "VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
  q.bind(1, e.term);
  q.bind(2, e.meaning);
  q.bind(3, e.rule);
  q.bind(4, e.scope);
  q.bind(5, e.project);
  q.bind(6, e.source.dump());
  q.bind(7, static_cast<std::int64_t>(e.phash));
  if (e.embedding.empty()) q.bind(8);
  else q.bind(8, e.embedding.data(), int(e.embedding.size() * sizeof(float)));
  q.bind(9, e.enabled ? 1 : 0);
  q.bind(10, e.summary_id);
  q.exec();
  const std::int64_t id = db_->getLastInsertRowid();
  if (!png.empty()) {
    std::string file = std::format("entry-{}.png", id);
    std::ofstream(dir_ / "images" / file, std::ios::binary) << png;
    SQLite::Statement u(*db_, "UPDATE dictionary SET image_file = ? WHERE id = ?");
    u.bind(1, file);
    u.bind(2, id);
    u.exec();
  }
  return id;
}

void MemoryStore::link_summary(std::int64_t summary_id, const std::vector<std::int64_t>& lessons, const std::vector<std::int64_t>& entries) {
  ++revision_;
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "UPDATE summaries SET lesson_ids = ?, entry_ids = ? WHERE id = ?");
  q.bind(1, json(lessons).dump());
  q.bind(2, json(entries).dump());
  q.bind(3, summary_id);
  q.exec();
}

void MemoryStore::set_lesson_enabled(std::int64_t id, bool enabled) {
  ++revision_;
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "UPDATE lessons SET enabled = ? WHERE id = ?");
  q.bind(1, enabled ? 1 : 0);
  q.bind(2, id);
  q.exec();
}

void MemoryStore::update_lesson(const Lesson& l) {
  ++revision_;
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "UPDATE lessons SET scope = ?, trigger = ?, rule = ?, example = ? WHERE id = ?");
  q.bind(1, l.scope);
  q.bind(2, l.trigger);
  q.bind(3, l.rule);
  q.bind(4, l.example);
  q.bind(5, l.id);
  q.exec();
}

void MemoryStore::delete_lesson(std::int64_t id) {
  ++revision_;
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "DELETE FROM lessons WHERE id = ?");
  q.bind(1, id);
  q.exec();
}

void MemoryStore::set_entry_enabled(std::int64_t id, bool enabled) {
  ++revision_;
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "UPDATE dictionary SET enabled = ? WHERE id = ?");
  q.bind(1, enabled ? 1 : 0);
  q.bind(2, id);
  q.exec();
}

void MemoryStore::update_entry_text(std::int64_t id, const std::string& term, const std::string& meaning, const std::string& rule) {
  ++revision_;
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "UPDATE dictionary SET term = ?, meaning = ?, rule = ?, embedding = NULL WHERE id = ?");
  q.bind(1, term);
  q.bind(2, meaning);
  q.bind(3, rule);
  q.bind(4, id);
  q.exec();
}

void MemoryStore::delete_entry(std::int64_t id) {
  ++revision_;
  std::string file;
  {
    std::lock_guard lk(mu_);
    SQLite::Statement s(*db_, "SELECT image_file FROM dictionary WHERE id = ?");
    s.bind(1, id);
    if (s.executeStep()) file = s.getColumn(0).getString();
    SQLite::Statement q(*db_, "DELETE FROM dictionary WHERE id = ?");
    q.bind(1, id);
    q.exec();
  }
  if (!file.empty()) {
    std::error_code ec;
    fs::remove(dir_ / "images" / file, ec);
  }
}

void MemoryStore::delete_summary(std::int64_t id) {
  ++revision_;
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "DELETE FROM summaries WHERE id = ?");
  q.bind(1, id);
  q.exec();
}

void MemoryStore::note_used(const std::vector<std::int64_t>& lesson_ids, const std::vector<std::int64_t>& entry_ids) {
  std::lock_guard lk(mu_);
  for (auto id : lesson_ids) {
    SQLite::Statement q(*db_, "UPDATE lessons SET use_count = use_count + 1 WHERE id = ?");
    q.bind(1, id);
    q.exec();
  }
  for (auto id : entry_ids) {
    SQLite::Statement q(*db_, "UPDATE dictionary SET use_count = use_count + 1 WHERE id = ?");
    q.bind(1, id);
    q.exec();
  }
}

std::vector<Lesson> MemoryStore::lessons(bool enabled_only) const {
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, std::string("SELECT ") + kLessonCols + " FROM lessons" + (enabled_only ? " WHERE enabled = 1" : "") + " ORDER BY id");
  std::vector<Lesson> out;
  while (q.executeStep()) out.push_back(read_lesson(q));
  return out;
}

std::vector<DictEntry> MemoryStore::entries(bool enabled_only) const {
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, std::string("SELECT ") + kEntryCols + " FROM dictionary" + (enabled_only ? " WHERE enabled = 1" : "") + " ORDER BY id");
  std::vector<DictEntry> out;
  while (q.executeStep()) out.push_back(read_entry(q));
  return out;
}

std::optional<DictEntry> MemoryStore::entry(std::int64_t id) const {
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, std::string("SELECT ") + kEntryCols + " FROM dictionary WHERE id = ?");
  q.bind(1, id);
  if (!q.executeStep()) return std::nullopt;
  return read_entry(q);
}

std::vector<TeachingSummary> MemoryStore::summaries() const {
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "SELECT id, text, scope, project, lesson_ids, entry_ids, created FROM summaries ORDER BY id");
  std::vector<TeachingSummary> out;
  while (q.executeStep()) {
    TeachingSummary s;
    s.id = q.getColumn(0).getInt64();
    s.text = q.getColumn(1).getString();
    s.scope = q.getColumn(2).getString();
    s.project = q.getColumn(3).getString();
    s.lesson_ids = json::parse(q.getColumn(4).getString(), nullptr, false);
    s.entry_ids = json::parse(q.getColumn(5).getString(), nullptr, false);
    s.created = q.getColumn(6).getString();
    out.push_back(std::move(s));
  }
  return out;
}

std::vector<Lesson> MemoryStore::relevant_lessons(const std::string& project, const std::string& context, std::size_t limit) const {
  const std::string ctx = lower(context);
  std::vector<Lesson> out;
  for (auto& l : lessons(true)) {
    if (!in_scope(l.scope, l.project, project)) continue;
    bool needs_trigger = l.scope == "drawing_family" || !l.trigger.empty();
    if (needs_trigger) {
      bool hit = false;
      for (const auto& w : words(l.trigger)) hit = hit || ctx.find(w) != std::string::npos;
      if (!hit) continue;
    }
    out.push_back(std::move(l));
  }
  std::stable_sort(out.begin(), out.end(), [](const Lesson& a, const Lesson& b) { return a.use_count > b.use_count; });
  if (out.size() > limit) out.resize(limit);
  return out;
}

std::vector<DictEntry> MemoryStore::relevant_entries(const std::string& project, const std::string& context, std::size_t limit) const {
  const std::string ctx = lower(context);
  std::vector<DictEntry> out;
  for (auto& e : entries(true)) {
    if (!in_scope(e.scope, e.project, project)) continue;
    bool hit = ctx.find(lower(e.term)) != std::string::npos;
    if (!hit && e.scope == "project" && e.project == project) hit = true;  // the project's own vocabulary always applies
    if (hit) out.push_back(std::move(e));
  }
  std::stable_sort(out.begin(), out.end(), [](const DictEntry& a, const DictEntry& b) { return a.use_count > b.use_count; });
  if (out.size() > limit) out.resize(limit);
  return out;
}

std::vector<DictMatch> MemoryStore::lookup_term(const std::string& term, const std::vector<float>& query_embedding, std::size_t limit) const {
  const auto qw = words(term);
  std::vector<DictMatch> out;
  for (auto& e : entries(true)) {
    auto ew = words(e.term + " " + e.meaning);
    int common = 0;
    for (const auto& w : qw) common += ew.contains(w);
    double overlap = qw.empty() ? 0 : double(common) / double(qw.size());
    if (lower(e.term) == lower(term)) overlap = 1.0;
    double score = std::max(overlap, cosine(query_embedding, e.embedding));
    if (score >= 0.35) out.push_back({std::move(e), score});
  }
  std::sort(out.begin(), out.end(), [](const DictMatch& a, const DictMatch& b) { return a.score > b.score; });
  if (out.size() > limit) out.resize(limit);
  return out;
}

std::vector<DictMatch> MemoryStore::lookup_image(std::uint64_t phash, int max_distance, std::size_t limit) const {
  std::vector<DictMatch> out;
  if (!phash) return out;
  for (auto& e : entries(true)) {
    if (!e.phash) continue;
    int d = drawing::hamming(phash, e.phash);
    if (d <= max_distance) out.push_back({std::move(e), 1.0 - d / 64.0, d});
  }
  std::sort(out.begin(), out.end(), [](const DictMatch& a, const DictMatch& b) { return a.hamming < b.hamming; });
  if (out.size() > limit) out.resize(limit);
  return out;
}

// ---------------- retrieval ----------------

std::vector<float> MemoryStore::cached_vector(const std::string& key) const {
  {
    std::lock_guard lk(vec_mu_);
    if (auto it = vec_cache_.find(key); it != vec_cache_.end()) return it->second;
  }
  std::vector<float> v;
  {
    std::lock_guard lk(mu_);
    SQLite::Statement q(*db_, "SELECT vec FROM item_vectors WHERE key = ?");
    q.bind(1, key);
    if (q.executeStep()) v = unblob(q.getColumn(0));
  }
  if (!v.empty()) {
    std::lock_guard lk(vec_mu_);
    vec_cache_[key] = v;
  }
  return v;
}

void MemoryStore::store_vector(const std::string& key, const std::vector<float>& v) const {
  if (v.empty()) return;
  {
    std::lock_guard lk(mu_);
    SQLite::Statement q(*db_, "INSERT OR REPLACE INTO item_vectors(key, vec) VALUES(?, ?)");
    q.bind(1, key);
    q.bind(2, v.data(), int(v.size() * sizeof(float)));
    q.exec();
  }
  std::lock_guard lk(vec_mu_);
  vec_cache_[key] = v;
}

namespace {

struct Candidate {
  MemoryHit hit;
  std::string body;  // what is matched and embedded
  int use_count = 0;
};

std::string text_key(char kind, std::int64_t id, const std::string& body) {
  return std::format("{}{}:{:016x}", kind, id, std::hash<std::string>{}(body));
}

bool any_word_in(const std::string& words_of, const std::string& haystack_lower) {
  for (const auto& w : words(words_of))
    if (haystack_lower.find(w) != std::string::npos) return true;
  return false;
}

}  // namespace

std::vector<MemoryHit> MemoryStore::search(const std::string& project, const std::string& query, const std::string& context, const EmbedFn& embed,
                                           const MemorySearchOptions& opts) const {
  const std::string ctx = lower(query + "\n" + context);
  std::vector<Candidate> items;
  for (auto& l : lessons(true)) {
    if (!in_scope(l.scope, l.project, project)) continue;
    Candidate c;
    c.hit.kind = 'L';
    c.hit.id = l.id;
    c.hit.text = std::format("L{}: {}{}", l.id, l.rule, l.example.empty() ? "" : " (e.g. " + l.example + ")");
    c.body = l.rule + " " + l.trigger + " " + l.example;
    c.use_count = l.use_count;
    c.hit.pinned = (l.trigger.empty() && l.scope != "drawing_family") || (!l.trigger.empty() && any_word_in(l.trigger, ctx));
    items.push_back(std::move(c));
  }
  for (auto& e : entries(true)) {
    if (!in_scope(e.scope, e.project, project)) continue;
    Candidate c;
    c.hit.kind = 'M';
    c.hit.id = e.id;
    c.hit.text = std::format("M{}: '{}' means {}{}{}", e.id, e.term, e.meaning, e.rule.empty() ? "" : "; " + e.rule,
                             e.image_file.empty() ? "" : " (example crop: memory_lookup_term)");
    c.body = e.term + ": " + e.meaning + " " + e.rule;
    c.use_count = e.use_count;
    c.hit.pinned = !e.term.empty() && ctx.find(lower(e.term)) != std::string::npos;
    items.push_back(std::move(c));
  }
  for (auto& sm : summaries()) {
    if (!(sm.scope == "global" || sm.scope == "drawing_family" || sm.project == project)) continue;
    Candidate c;
    c.hit.kind = 'S';
    c.hit.id = sm.id;
    c.hit.text = std::format("S{}: {}", sm.id, sm.text.size() > 300 ? sm.text.substr(0, 300) + "..." : sm.text);
    c.body = sm.text;
    items.push_back(std::move(c));
  }
  if (items.empty()) return {};

  // Keywords: IDF over the taught items; a word that appears everywhere says little.
  std::map<std::string, int> df;
  std::vector<std::set<std::string>> item_words;
  for (const auto& c : items) {
    item_words.push_back(words(c.body));
    for (const auto& w : item_words.back()) ++df[w];
  }
  const double n = double(items.size());
  auto idf = [&](const std::string& w) {
    auto it = df.find(w);
    return std::log(1.0 + (n + 1.0) / ((it == df.end() ? 0 : it->second) + 1.0));
  };
  const auto ctx_words = words(ctx);
  const auto query_words = words(query);

  // Embeddings: the query once, each item once ever (cached), a bounded number of new ones per search.
  std::vector<float> qv;
  if (embed && !query.empty() && items.size() >= opts.min_items_for_embeddings) {
    const std::string qkey = text_key('Q', 0, query);
    {
      std::lock_guard lk(vec_mu_);
      if (auto it = vec_cache_.find(qkey); it != vec_cache_.end()) qv = it->second;
    }
    if (qv.empty()) {
      qv = embed(query);
      std::lock_guard lk(vec_mu_);
      if (!qv.empty()) vec_cache_[qkey] = qv;
    }
  }
  int new_vectors = 0;
  for (std::size_t i = 0; i < items.size(); ++i) {
    auto& c = items[i];
    double sum = 0, hit_item = 0, hit_query = 0, sum_query = 0;
    for (const auto& w : item_words[i]) {
      sum += idf(w);
      if (ctx_words.contains(w)) hit_item += idf(w);
    }
    for (const auto& w : query_words) {
      sum_query += idf(w);
      if (item_words[i].contains(w)) hit_query += idf(w);
    }
    double kw = std::max(sum > 0 ? hit_item / sum : 0.0, sum_query > 0 ? hit_query / sum_query : 0.0);
    double score = kw;
    if (!qv.empty()) {
      const std::string key = text_key(c.hit.kind, c.hit.id, c.body);
      std::vector<float> v = cached_vector(key);
      if ((v.empty() || v.size() != qv.size()) && new_vectors < opts.max_new_embeddings) {
        ++new_vectors;
        v = embed(c.body);
        store_vector(key, v);
      }
      if (v.size() == qv.size()) {
        double sim = std::clamp((cosine(qv, v) - 0.35) / 0.4, 0.0, 1.0);  // unrelated text sits near 0.35 for bge-m3
        score = 0.5 * kw + 0.5 * sim;
      }
    }
    c.hit.score = std::round(score * 1000) / 1000;
  }

  std::vector<Candidate*> pinned, ranked;
  for (auto& c : items) {
    if (opts.pinned && c.hit.pinned) pinned.push_back(&c);
    else if (c.hit.score >= opts.min_score) ranked.push_back(&c);
  }
  std::stable_sort(pinned.begin(), pinned.end(), [](const Candidate* a, const Candidate* b) { return a->use_count > b->use_count; });
  std::stable_sort(ranked.begin(), ranked.end(), [](const Candidate* a, const Candidate* b) {
    return a->hit.score != b->hit.score ? a->hit.score > b->hit.score : a->use_count > b->use_count;
  });
  if (ranked.size() > opts.limit) ranked.resize(opts.limit);
  std::vector<MemoryHit> out;
  std::size_t chars = 0;
  for (auto* list : {&pinned, &ranked})
    for (const Candidate* c : *list) {
      if (chars + c->hit.text.size() > opts.max_chars) continue;  // keep the prompt small; a shorter one may still fit
      chars += c->hit.text.size();
      MemoryHit h = c->hit;
      if (!opts.pinned) h.pinned = false;
      out.push_back(std::move(h));
    }
  return out;
}

json to_json(const Lesson& l) {
  return {{"id", l.id},           {"scope", l.scope},     {"project", l.project}, {"trigger", l.trigger},
          {"rule", l.rule},       {"example", l.example}, {"enabled", l.enabled}, {"use_count", l.use_count}};
}

json to_json(const DictEntry& e) {
  return {{"id", e.id},       {"term", e.term},       {"meaning", e.meaning},         {"rule", e.rule},
          {"scope", e.scope}, {"source", e.source},   {"has_image", !e.image_file.empty()}, {"enabled", e.enabled},
          {"use_count", e.use_count}};
}

json to_json(const TeachingSummary& s) {
  return {{"id", s.id}, {"text", s.text}, {"scope", s.scope}, {"lesson_ids", s.lesson_ids}, {"entry_ids", s.entry_ids}, {"created", s.created}};
}

}  // namespace mcc::agent
