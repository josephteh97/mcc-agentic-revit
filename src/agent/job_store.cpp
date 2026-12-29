#include "agent/job_store.hpp"

#include <SQLiteCpp/Database.h>
#include <SQLiteCpp/Statement.h>
#include <SQLiteCpp/Transaction.h>

#include "core/utf8.hpp"

namespace mcc::agent {

using nlohmann::json;

namespace {

json parse_or(const std::string& s, json fallback) {
  json j = json::parse(s, nullptr, false);
  return j.is_discarded() ? fallback : j;
}

WorkItem read_item(SQLite::Statement& q) {
  WorkItem w;
  w.id = q.getColumn(0).getInt64();
  w.job_id = q.getColumn(1).getInt64();
  w.seq = q.getColumn(2).getInt();
  w.key = q.getColumn(3).getString();
  w.kind = q.getColumn(4).getString();
  w.storey = q.getColumn(5).getString();
  w.category = q.getColumn(6).getString();
  w.sheet_id = q.getColumn(7).getString();
  w.title = q.getColumn(8).getString();
  w.evidence = parse_or(q.getColumn(9).getString(), json::array());
  w.status = q.getColumn(10).getString();
  w.result = parse_or(q.getColumn(11).getString(), json::object());
  w.attempts = q.getColumn(12).getInt();
  return w;
}

constexpr const char* kItemCols = "id, job_id, seq, key, kind, storey, category, sheet_id, title, evidence, status, result, attempts";

Job read_job(SQLite::Statement& q) {
  Job j;
  j.id = q.getColumn(0).getInt64();
  j.status = q.getColumn(1).getString();
  j.params = parse_or(q.getColumn(2).getString(), json::object());
  j.report = parse_or(q.getColumn(3).getString(), json::object());
  j.created = q.getColumn(4).getString();
  j.updated = q.getColumn(5).getString();
  return j;
}

}  // namespace

JobStore::JobStore(const std::filesystem::path& path)
    : db_(std::make_unique<SQLite::Database>(core::to_utf8(path), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE)) {
  db_->setBusyTimeout(10000);
  db_->exec("PRAGMA journal_mode=WAL");
  db_->exec(
      "CREATE TABLE IF NOT EXISTS jobs ("
      "  id INTEGER PRIMARY KEY AUTOINCREMENT, status TEXT NOT NULL, params TEXT NOT NULL DEFAULT '{}',"
      "  report TEXT NOT NULL DEFAULT '{}', created TEXT NOT NULL DEFAULT (datetime('now')),"
      "  updated TEXT NOT NULL DEFAULT (datetime('now')));"
      "CREATE TABLE IF NOT EXISTS work_items ("
      "  id INTEGER PRIMARY KEY AUTOINCREMENT, job_id INTEGER NOT NULL, seq INTEGER NOT NULL, key TEXT NOT NULL,"
      "  kind TEXT NOT NULL, storey TEXT NOT NULL DEFAULT '', category TEXT NOT NULL DEFAULT '',"
      "  sheet_id TEXT NOT NULL DEFAULT '', title TEXT NOT NULL DEFAULT '', evidence TEXT NOT NULL DEFAULT '[]',"
      "  status TEXT NOT NULL, result TEXT NOT NULL DEFAULT '{}', attempts INTEGER NOT NULL DEFAULT 0,"
      "  updated TEXT NOT NULL DEFAULT (datetime('now')), UNIQUE(job_id, key));"
      "CREATE TABLE IF NOT EXISTS uncertainties ("
      "  id INTEGER PRIMARY KEY AUTOINCREMENT, job_id INTEGER NOT NULL DEFAULT 0, item_id INTEGER NOT NULL DEFAULT 0,"
      "  element_ids TEXT NOT NULL DEFAULT '[]', question TEXT NOT NULL, best_guess TEXT NOT NULL DEFAULT '',"
      "  evidence TEXT NOT NULL DEFAULT '[]', status TEXT NOT NULL DEFAULT 'open', answer TEXT NOT NULL DEFAULT '',"
      "  created TEXT NOT NULL DEFAULT (datetime('now')), kind TEXT NOT NULL DEFAULT 'question');");
  // projects created before the 'kind' column existed
  bool has_kind = false;
  {
    SQLite::Statement q(*db_, "PRAGMA table_info(uncertainties)");
    while (q.executeStep()) has_kind = has_kind || q.getColumn(1).getString() == "kind";
  }
  if (!has_kind) db_->exec("ALTER TABLE uncertainties ADD COLUMN kind TEXT NOT NULL DEFAULT 'question'");
}

int JobStore::clear_blockers(std::int64_t job_id, const std::string& note) {
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "UPDATE uncertainties SET status = 'resolved', answer = ? WHERE job_id = ? AND status = 'open' AND kind = 'blocker'");
  q.bind(1, note);
  q.bind(2, job_id);
  return q.exec();
}

JobStore::~JobStore() = default;

std::int64_t JobStore::create_job(const json& params) {
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "INSERT INTO jobs(status, params) VALUES('running', ?)");
  q.bind(1, params.dump());
  q.exec();
  return db_->getLastInsertRowid();
}

std::optional<Job> JobStore::job(std::int64_t id) const {
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "SELECT id, status, params, report, created, updated FROM jobs WHERE id = ?");
  q.bind(1, id);
  if (!q.executeStep()) return std::nullopt;
  return read_job(q);
}

std::optional<Job> JobStore::latest_job() const {
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "SELECT id, status, params, report, created, updated FROM jobs ORDER BY id DESC LIMIT 1");
  if (!q.executeStep()) return std::nullopt;
  return read_job(q);
}

void JobStore::set_job_status(std::int64_t id, const std::string& status, const json& report) {
  std::lock_guard lk(mu_);
  if (report.is_null()) {
    SQLite::Statement q(*db_, "UPDATE jobs SET status = ?, updated = datetime('now') WHERE id = ?");
    q.bind(1, status);
    q.bind(2, id);
    q.exec();
  } else {
    SQLite::Statement q(*db_, "UPDATE jobs SET status = ?, report = ?, updated = datetime('now') WHERE id = ?");
    q.bind(1, status);
    q.bind(2, report.dump());
    q.bind(3, id);
    q.exec();
  }
}

void JobStore::add_items(std::int64_t job_id, std::vector<WorkItem> items) {
  std::lock_guard lk(mu_);
  SQLite::Transaction tx(*db_);
  SQLite::Statement mx(*db_, "SELECT COALESCE(MAX(seq), 0) FROM work_items WHERE job_id = ?");
  mx.bind(1, job_id);
  mx.executeStep();
  int seq = mx.getColumn(0).getInt();
  SQLite::Statement q(*db_,
                      "INSERT OR IGNORE INTO work_items(job_id, seq, key, kind, storey, category, sheet_id, title, evidence, status) "
                      "VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, 'pending')");
  for (auto& w : items) {
    q.bind(1, job_id);
    q.bind(2, ++seq);
    q.bind(3, w.key);
    q.bind(4, w.kind);
    q.bind(5, w.storey);
    q.bind(6, w.category);
    q.bind(7, w.sheet_id);
    q.bind(8, w.title);
    q.bind(9, w.evidence.dump());
    q.exec();
    q.reset();
  }
  tx.commit();
}

std::vector<WorkItem> JobStore::items(std::int64_t job_id) const {
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, std::string("SELECT ") + kItemCols + " FROM work_items WHERE job_id = ? ORDER BY seq");
  q.bind(1, job_id);
  std::vector<WorkItem> out;
  while (q.executeStep()) out.push_back(read_item(q));
  return out;
}

std::optional<WorkItem> JobStore::item(std::int64_t id) const {
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, std::string("SELECT ") + kItemCols + " FROM work_items WHERE id = ?");
  q.bind(1, id);
  if (!q.executeStep()) return std::nullopt;
  return read_item(q);
}

std::optional<WorkItem> JobStore::next_pending(std::int64_t job_id) const {
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, std::string("SELECT ") + kItemCols + " FROM work_items WHERE job_id = ? AND status = 'pending' ORDER BY seq LIMIT 1");
  q.bind(1, job_id);
  if (!q.executeStep()) return std::nullopt;
  return read_item(q);
}

void JobStore::set_item_status(std::int64_t id, const std::string& status, const json& result, bool count_attempt) {
  std::lock_guard lk(mu_);
  std::string sql = "UPDATE work_items SET status = ?, updated = datetime('now')";
  if (!result.is_null()) sql += ", result = ?";
  if (count_attempt) sql += ", attempts = attempts + 1";
  sql += " WHERE id = ?";
  SQLite::Statement q(*db_, sql);
  int i = 1;
  q.bind(i++, status);
  if (!result.is_null()) q.bind(i++, result.dump());
  q.bind(i, id);
  q.exec();
}

std::vector<WorkItem> JobStore::recover_running(std::int64_t job_id) {
  std::lock_guard lk(mu_);
  std::vector<WorkItem> out;
  {
    SQLite::Statement q(*db_, std::string("SELECT ") + kItemCols + " FROM work_items WHERE job_id = ? AND status = 'running'");
    q.bind(1, job_id);
    while (q.executeStep()) out.push_back(read_item(q));
  }
  SQLite::Statement u(*db_, "UPDATE work_items SET status = 'pending', updated = datetime('now') WHERE job_id = ? AND status = 'running'");
  u.bind(1, job_id);
  u.exec();
  return out;
}

std::map<std::string, int> JobStore::status_counts(std::int64_t job_id) const {
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "SELECT status, COUNT(*) FROM work_items WHERE job_id = ? GROUP BY status");
  q.bind(1, job_id);
  std::map<std::string, int> out;
  while (q.executeStep()) out[q.getColumn(0).getString()] = q.getColumn(1).getInt();
  return out;
}

std::int64_t JobStore::add_uncertainty(Uncertainty u) {
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_,
                      "INSERT INTO uncertainties(job_id, item_id, element_ids, question, best_guess, evidence, status, kind) "
                      "VALUES(?, ?, ?, ?, ?, ?, ?, ?)");
  q.bind(1, u.job_id);
  q.bind(2, u.item_id);
  q.bind(3, u.element_ids.dump());
  q.bind(4, u.question);
  q.bind(5, u.best_guess);
  q.bind(6, u.evidence.dump());
  q.bind(7, u.status);
  q.bind(8, u.kind);
  q.exec();
  return db_->getLastInsertRowid();
}

std::vector<Uncertainty> JobStore::uncertainties(std::optional<std::int64_t> job_id, const std::string& status) const {
  std::lock_guard lk(mu_);
  std::string sql =
      "SELECT id, job_id, item_id, element_ids, question, best_guess, evidence, status, answer, created, kind FROM uncertainties WHERE 1=1";
  if (job_id) sql += " AND job_id = ?";
  if (!status.empty()) sql += " AND status = ?";
  sql += " ORDER BY id";
  SQLite::Statement q(*db_, sql);
  int i = 1;
  if (job_id) q.bind(i++, *job_id);
  if (!status.empty()) q.bind(i, status);
  std::vector<Uncertainty> out;
  while (q.executeStep()) {
    Uncertainty u;
    u.id = q.getColumn(0).getInt64();
    u.job_id = q.getColumn(1).getInt64();
    u.item_id = q.getColumn(2).getInt64();
    u.element_ids = parse_or(q.getColumn(3).getString(), json::array());
    u.question = q.getColumn(4).getString();
    u.best_guess = q.getColumn(5).getString();
    u.evidence = parse_or(q.getColumn(6).getString(), json::array());
    u.status = q.getColumn(7).getString();
    u.answer = q.getColumn(8).getString();
    u.created = q.getColumn(9).getString();
    u.kind = q.getColumn(10).getString();
    out.push_back(std::move(u));
  }
  return out;
}

void JobStore::update_uncertainty(const Uncertainty& u) {
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "UPDATE uncertainties SET question = ?, element_ids = ?, evidence = ? WHERE id = ?");
  q.bind(1, u.question);
  q.bind(2, u.element_ids.dump());
  q.bind(3, u.evidence.dump());
  q.bind(4, u.id);
  q.exec();
}

void JobStore::resolve_uncertainty(std::int64_t id, const std::string& status, const std::string& answer) {
  std::lock_guard lk(mu_);
  SQLite::Statement q(*db_, "UPDATE uncertainties SET status = ?, answer = ? WHERE id = ?");
  q.bind(1, status);
  q.bind(2, answer);
  q.bind(3, id);
  q.exec();
}

json to_json(const WorkItem& w) {
  return {{"id", w.id},           {"seq", w.seq},           {"key", w.key},       {"kind", w.kind},     {"storey", w.storey},
          {"category", w.category}, {"sheet_id", w.sheet_id}, {"title", w.title},   {"status", w.status}, {"result", w.result},
          {"attempts", w.attempts}};
}

json to_json(const Uncertainty& u) {
  return {{"id", u.id},         {"item_id", u.item_id},       {"element_ids", u.element_ids}, {"question", u.question},
          {"best_guess", u.best_guess}, {"evidence", u.evidence}, {"status", u.status},           {"answer", u.answer}};
}

}  // namespace mcc::agent
