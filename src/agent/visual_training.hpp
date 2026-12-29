#pragma once
// Visual training: examples of what walls, beams, slabs... look like on a plan, boxed and named by the user.
// The model's weights do not change. The examples are shown to it as pictures: when it builds that category, and when
// it is asked what something is. Kept with the memory, so they serve every project: data/memory/visual.sqlite, visual/*.png.
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "agent/vlm_client.hpp"
#include "drawing/drawing_set.hpp"
#include "drawing/image.hpp"

namespace SQLite {
class Database;
}

namespace mcc::agent {

inline constexpr const char* kNotAnElement = "Not an element";

struct VisualClass {
  std::string name;         // "Wall"
  std::string description;  // how to recognise it, in the user's words
};

struct VisualExample {
  std::int64_t id = 0;
  std::string label;
  std::string mistaken_for;  // what the agent called it ("" = nothing wrong was said)
  std::string note;
  std::string project, sheet_id;
  drawing::Rect bbox{};
  std::string image_file;
  std::string created;
};

struct VisualScore {
  int right = 0, total = 0;
};

class VisualStore {
 public:
  explicit VisualStore(const std::filesystem::path& dir);
  ~VisualStore();

  std::vector<VisualClass> classes() const;  // starts with the usual structural elements
  void save_class(const VisualClass& c);     // adds it, or changes its description
  void delete_class(const std::string& name);  // only one without examples

  std::vector<VisualExample> examples(const std::string& label = {}) const;  // newest first
  std::int64_t add_example(VisualExample e, const std::string& png);
  void delete_example(std::int64_t id);
  std::string image_png(const VisualExample& e) const;  // "" when the file is gone

  // The last test: per class, how many of the user's examples the agent named rightly.
  void save_test(const std::map<std::string, VisualScore>& scores);
  std::map<std::string, VisualScore> last_test(std::string* when = nullptr) const;

 private:
  std::filesystem::path dir_;
  mutable std::mutex mu_;
  std::unique_ptr<SQLite::Database> db_;
};

// ---- pictures ----
// The box with its surroundings, framed in red.
std::string example_picture(const drawing::DrawingSet& sheets, const std::string& sheet_id, const drawing::Rect& box);
// Several pictures in one (left to right, top to bottom), so many examples cost one image.
std::string contact_sheet(const std::vector<std::string>& pngs, int columns = 4, int tile = 256);

// ---- what the model is shown ----
struct ExampleSheet {
  std::string text;  // what picture 1, 2, 3... shows
  std::string png;   // "" = no examples
  int count = 0;
};
// A few recent examples of every class, the ones it once got wrong first. `skip` leaves one out (when testing on it).
ExampleSheet example_sheet(const VisualStore& store, std::int64_t skip = 0, std::size_t per_class = 2, std::size_t limit = 16);
// For building one category: its examples and what was mistaken for it, plus the descriptions of all classes.
ExampleSheet examples_for_building(const VisualStore& store, const std::string& category);

struct VisualGuess {
  std::string label;
  double confidence = 0;
  std::string why;
  drawing::Rect bbox{};  // sheet points (find_elements only)
};
// What is inside the red frame? Throws VlmError.
VisualGuess identify(const VlmClient& client, const std::vector<VisualClass>& classes, const ExampleSheet& examples, const std::string& picture);
// All structural elements in a part of a sheet. Throws VlmError.
std::vector<VisualGuess> find_elements(const VlmClient& client, const std::vector<VisualClass>& classes, const ExampleSheet& examples, const std::string& picture,
                                       const drawing::Rect& region);
// The replies, parsed (exposed for tests). A label that is not a known class becomes "".
VisualGuess parse_guess(const nlohmann::json& j, const std::vector<VisualClass>& classes);
std::vector<VisualGuess> parse_found(const nlohmann::json& j, const std::vector<VisualClass>& classes, const drawing::Rect& region);

}  // namespace mcc::agent
