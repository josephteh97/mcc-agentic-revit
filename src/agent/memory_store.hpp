#pragma once
// Learn-and-do memory, shared across projects: lessons (rules the user taught), the visual dictionary
// (drawing crops with their meaning), and the agent's teaching summaries. Nothing is written here until
// the user has confirmed a summary. SQLite at data/memory/memory.sqlite; crop PNGs in data/memory/images/.
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace SQLite {
class Database;
}

namespace mcc::agent {

struct Lesson {
  std::int64_t id = 0;
  std::string scope = "project";  // project | drawing_family | global
  std::string project;            // project name for project scope
  std::string trigger;            // keywords that make it relevant ("" = always for its scope)
  std::string rule;               // what to do, in the agent's words
  std::string example;
  bool enabled = true;
  int use_count = 0;
  std::int64_t summary_id = 0;
  std::string created;
};

struct DictEntry {
  std::int64_t id = 0;
  std::string term;     // e.g. "construction joint", "C1"
  std::string meaning;  // what it means
  std::string rule;     // how to build from it
  std::string scope = "project";
  std::string project;
  nlohmann::json source = nlohmann::json::object();  // {sheet_id, bbox}
  std::string image_file;                            // file name in images/ ("" = none)
  std::uint64_t phash = 0;
  std::vector<float> embedding;  // of "term: meaning" (empty when no embedding model)
  bool enabled = true;
  int use_count = 0;
  std::int64_t summary_id = 0;
  std::string created;
};

struct TeachingSummary {
  std::int64_t id = 0;
  std::string text;
  std::string scope;
  std::string project;
  nlohmann::json lesson_ids = nlohmann::json::array();
  nlohmann::json entry_ids = nlohmann::json::array();
  std::string created;
};

struct DictMatch {
  DictEntry entry;
  double score = 0;  // term search: similarity 0..1; image search: 1 - hamming/64
  int hamming = -1;  // image search only
};

// One retrieved memory item for the agent: a lesson (L), a dictionary entry (M) or a teaching summary (S).
struct MemoryHit {
  char kind = 'L';
  std::int64_t id = 0;
  std::string text;      // the prompt line, prefixed L<id> / M<id> / S<id>
  double score = 0;      // 0..1
  bool pinned = false;   // applies whatever the query (untriggered lesson, trigger or term found in the context)
};

using EmbedFn = std::function<std::vector<float>(const std::string&)>;

struct MemorySearchOptions {
  std::size_t limit = 6;          // ranked hits (pinned items come on top of these, up to max_chars)
  double min_score = 0.3;         // below this a ranked hit is left out
  std::size_t max_chars = 1600;   // prompt budget for all lines together
  int max_new_embeddings = 8;     // items embedded per search at most (the rest next time): bounded latency
  bool pinned = true;             // include pinned items (prompt context); false for the memory_search tool
  // Below this many items in scope, keywords alone rank them: no embedding calls at all, so a small memory
  // never loads the embedding model next to a large agent model (on CPU that can push the agent out of RAM).
  std::size_t min_items_for_embeddings = 30;
};

class MemoryStore {
 public:
  explicit MemoryStore(const std::filesystem::path& dir);  // creates dir/memory.sqlite and dir/images/
  ~MemoryStore();
  const std::filesystem::path& dir() const { return dir_; }
  std::filesystem::path image_path(const DictEntry& e) const;
  std::optional<std::string> image_png(const DictEntry& e) const;

  // ---- writes (only after the user confirmed a teaching summary) ----
  std::int64_t add_summary(TeachingSummary s);
  std::int64_t add_lesson(Lesson l);
  // png may be empty (text-only entry); the perceptual hash is computed from it.
  std::int64_t add_entry(DictEntry e, const std::string& png);
  void link_summary(std::int64_t summary_id, const std::vector<std::int64_t>& lessons, const std::vector<std::int64_t>& entries);

  void set_lesson_enabled(std::int64_t id, bool enabled);
  void update_lesson(const Lesson& l);
  void delete_lesson(std::int64_t id);
  void set_entry_enabled(std::int64_t id, bool enabled);
  void update_entry_text(std::int64_t id, const std::string& term, const std::string& meaning, const std::string& rule);
  void delete_entry(std::int64_t id);
  void delete_summary(std::int64_t id);  // keeps the lessons and entries it created
  void note_used(const std::vector<std::int64_t>& lesson_ids, const std::vector<std::int64_t>& entry_ids);

  // ---- reads ----
  std::vector<Lesson> lessons(bool enabled_only = false) const;
  std::vector<DictEntry> entries(bool enabled_only = false) const;
  std::vector<TeachingSummary> summaries() const;
  std::optional<DictEntry> entry(std::int64_t id) const;

  // Lessons that apply: enabled, scope global or this project (drawing_family: trigger must match),
  // and — when it has one — a trigger keyword found in `context` (case-insensitive). Most used first.
  std::vector<Lesson> relevant_lessons(const std::string& project, const std::string& context, std::size_t limit = 15) const;
  // Dictionary entries whose term/meaning words appear in `context` (same scope rules).
  std::vector<DictEntry> relevant_entries(const std::string& project, const std::string& context, std::size_t limit = 10) const;

  // Term search: cosine similarity on embeddings when `query_embedding` is given, plus word overlap.
  std::vector<DictMatch> lookup_term(const std::string& term, const std::vector<float>& query_embedding, std::size_t limit = 5) const;
  // Image search: entries whose crop hash is within max_distance bits of `phash`, nearest first.
  std::vector<DictMatch> lookup_image(std::uint64_t phash, int max_distance = 12, std::size_t limit = 5) const;

  // Retrieval over everything taught (lessons, dictionary, summaries) in scope for `project`. Ranked by
  // keywords (IDF-weighted word overlap with `query` and `context`) and, when `embed` gives vectors, cosine
  // similarity to `query` (item vectors are cached in memory.sqlite, computed once per text). Pinned items
  // first, then ranked ones, within opts.max_chars.
  std::vector<MemoryHit> search(const std::string& project, const std::string& query, const std::string& context, const EmbedFn& embed,
                                const MemorySearchOptions& opts = {}) const;
  std::uint64_t revision() const { return revision_; }

 private:
  std::filesystem::path dir_;
  mutable std::mutex mu_;
  std::unique_ptr<SQLite::Database> db_;
  std::atomic<std::uint64_t> revision_{1};  // bumped by every content change
  mutable std::mutex vec_mu_;
  mutable std::map<std::string, std::vector<float>> vec_cache_;  // "<kind><id>:<text hash>" -> vector
  std::vector<float> cached_vector(const std::string& key) const;
  void store_vector(const std::string& key, const std::vector<float>& v) const;
};

nlohmann::json to_json(const Lesson& l);
nlohmann::json to_json(const DictEntry& e);  // without the embedding
nlohmann::json to_json(const TeachingSummary& s);

}  // namespace mcc::agent
