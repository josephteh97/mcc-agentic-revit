#pragma once
// .mccbim project file: a single SQLite database.
// This module owns the model tables; the job runner and learn-and-do modules add their own
// tables to the same database through ProjectFile::db().
#include <filesystem>
#include <memory>

#include <SQLiteCpp/Database.h>

#include "model/document.hpp"

namespace mcc::model {

class ProjectFile {
 public:
  static constexpr int kSchemaVersion = 1;

  // Opens (creating if needed) the project database and ensures the schema exists.
  explicit ProjectFile(const std::filesystem::path& path);

  // Writes the full model state in one transaction (replaces previous model tables).
  void save(const Document& doc);
  // Reads the model state into doc (replacing it, with empty undo history).
  void load(Document& doc);

  SQLite::Database& db() { return *db_; }

 private:
  std::unique_ptr<SQLite::Database> db_;
};

}  // namespace mcc::model
