#include "model/project_file.hpp"

#include <format>

#include <SQLiteCpp/Statement.h>
#include <SQLiteCpp/Transaction.h>

#include "model/serialize.hpp"

namespace mcc::model {

using nlohmann::json;

ProjectFile::ProjectFile(const std::filesystem::path& path)
    : db_(std::make_unique<SQLite::Database>(path.string(), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE)) {
  db_->exec("PRAGMA journal_mode=WAL");
  db_->exec(
      "CREATE TABLE IF NOT EXISTS meta (key TEXT PRIMARY KEY, value TEXT NOT NULL);"
      "CREATE TABLE IF NOT EXISTS element_types (name TEXT PRIMARY KEY, json TEXT NOT NULL);"
      "CREATE TABLE IF NOT EXISTS elements ("
      "  id INTEGER PRIMARY KEY, step_id TEXT NOT NULL, key TEXT NOT NULL,"
      "  category TEXT NOT NULL, json TEXT NOT NULL, UNIQUE(step_id, key));");
  SQLite::Statement get(*db_, "SELECT value FROM meta WHERE key='schema_version'");
  if (get.executeStep()) {
    int v = std::stoi(get.getColumn(0).getString());
    if (v > kSchemaVersion)
      throw ModelError(std::format("project file schema {} is newer than this app ({})", v, kSchemaVersion));
  } else {
    SQLite::Statement put(*db_, "INSERT INTO meta(key, value) VALUES('schema_version', ?)");
    put.bind(1, std::to_string(kSchemaVersion));
    put.exec();
  }
}

void ProjectFile::save(const Document& doc) {
  SQLite::Transaction tx(*db_);
  db_->exec("DELETE FROM element_types; DELETE FROM elements;");
  SQLite::Statement ins_t(*db_, "INSERT INTO element_types(name, json) VALUES(?, ?)");
  for (const auto& [name, t] : doc.types()) {
    ins_t.bind(1, name);
    ins_t.bind(2, json(t).dump());
    ins_t.exec();
    ins_t.reset();
  }
  SQLite::Statement ins_e(*db_, "INSERT INTO elements(id, step_id, key, category, json) VALUES(?, ?, ?, ?, ?)");
  for (const Element* e : doc.elements()) {
    ins_e.bind(1, static_cast<int64_t>(e->id));
    ins_e.bind(2, e->provenance.step_id);
    ins_e.bind(3, e->key);
    ins_e.bind(4, to_string(e->category()));
    ins_e.bind(5, json(*e).dump());
    ins_e.exec();
    ins_e.reset();
  }
  tx.commit();
}

void ProjectFile::load(Document& doc) {
  std::map<std::string, ElementType> types;
  SQLite::Statement qt(*db_, "SELECT name, json FROM element_types");
  while (qt.executeStep()) types[qt.getColumn(0).getString()] = json::parse(qt.getColumn(1).getString()).get<ElementType>();
  std::vector<Element> elements;
  SQLite::Statement qe(*db_, "SELECT json FROM elements ORDER BY id");
  while (qe.executeStep()) elements.push_back(json::parse(qe.getColumn(0).getString()).get<Element>());
  doc.restore(std::move(types), std::move(elements));
}

}  // namespace mcc::model
