#pragma once
// Persistent job queue and uncertainty ledger, stored in the project's .mccbim SQLite file
// (its own connection; thread-safe). Survives crashes: items left "running" are recovered on resume.
#include <cstdint>
#include <filesystem>
#include <map>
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

namespace item_status {
inline constexpr const char* kPending = "pending";
inline constexpr const char* kRunning = "running";
inline constexpr const char* kDone = "done";
inline constexpr const char* kUncertain = "uncertain";
inline constexpr const char* kSkipped = "skipped";
}  // namespace item_status

struct WorkItem {
  std::int64_t id = 0;
  std::int64_t job_id = 0;
  int seq = 0;
  std::string key;       // also the model step_id for everything this item builds
  std::string kind;      // levels | grids | elements | check
  std::string storey;    // level name ("" for project-wide items)
  std::string category;  // Level | Grid | Column | Beam | Slab | Wall
  std::string sheet_id;
  std::string title;
  nlohmann::json evidence = nlohmann::json::array();
  std::string status = item_status::kPending;
  nlohmann::json result = nlohmann::json::object();
  int attempts = 0;
};

struct Uncertainty {
  std::int64_t id = 0;
  std::int64_t job_id = 0;
  std::int64_t item_id = 0;
  nlohmann::json element_ids = nlohmann::json::array();
  std::string question;
  std::string best_guess;
  nlohmann::json evidence = nlohmann::json::array();
  std::string status = "open";  // open | resolved | dismissed
  // question: needs the user's answer. blocker: a precondition the runner checked (e.g. a missing
  // level); it is cleared and its item retried after the user teaches something, and re-asked if it still holds.
  // missing: drawn but not in the model (measured). drawing: a drawing that is referred to but not loaded.
  std::string kind = "question";
  std::string answer;
  std::string created;
};

struct Job {
  std::int64_t id = 0;
  std::string status;  // running | paused | done
  nlohmann::json params = nlohmann::json::object();
  nlohmann::json report = nlohmann::json::object();
  std::string created, updated;
};

class JobStore {
 public:
  explicit JobStore(const std::filesystem::path& project_file);
  ~JobStore();

  std::int64_t create_job(const nlohmann::json& params);
  std::optional<Job> job(std::int64_t id) const;
  std::optional<Job> latest_job() const;
  void set_job_status(std::int64_t id, const std::string& status, const nlohmann::json& report = nullptr);

  void add_items(std::int64_t job_id, std::vector<WorkItem> items);  // seq assigned in order
  std::vector<WorkItem> items(std::int64_t job_id) const;
  std::optional<WorkItem> item(std::int64_t id) const;
  std::optional<WorkItem> next_pending(std::int64_t job_id) const;
  void set_item_status(std::int64_t id, const std::string& status, const nlohmann::json& result = nullptr, bool count_attempt = false);
  // Items left "running" (crash / kill) go back to "pending"; returns them so their partial work can be removed.
  std::vector<WorkItem> recover_running(std::int64_t job_id);
  std::map<std::string, int> status_counts(std::int64_t job_id) const;

  std::int64_t add_uncertainty(Uncertainty u);
  std::vector<Uncertainty> uncertainties(std::optional<std::int64_t> job_id = std::nullopt, const std::string& status = "") const;
  void resolve_uncertainty(std::int64_t id, const std::string& status, const std::string& answer = "");
  void update_uncertainty(const Uncertainty& u);  // question, element ids and evidence of an existing one
  // Clears the job's open blockers so their items can be retried; returns how many.
  int clear_blockers(std::int64_t job_id, const std::string& note);

 private:
  mutable std::mutex mu_;
  std::unique_ptr<SQLite::Database> db_;
};

nlohmann::json to_json(const WorkItem& w);
nlohmann::json to_json(const Uncertainty& u);

}  // namespace mcc::agent
