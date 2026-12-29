#pragma once
// Core value types for the structural model. All lengths are millimetres.
#include <array>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace mcc::model {

using ElementId = std::uint64_t;

struct Vec2 {
  double x = 0, y = 0;
  bool operator==(const Vec2&) const = default;
};

enum class Category { Level, Grid, Column, Beam, Slab, Wall };
const char* to_string(Category c);
std::optional<Category> category_from_string(std::string_view s);

// Verified: from the drawings or the user. Unverified: a guess waiting for the user's answer.
// Assumed: a guess kept because the user could not confirm it (incomplete drawings, design D14).
enum class Status { Verified, Unverified, Assumed };
const char* to_string(Status s);
Status status_from_string(const std::string& s);  // unknown text = Verified

enum class ProfileKind { Rectangle, Circle, Thickness };

struct Profile {
  ProfileKind kind = ProfileKind::Rectangle;
  double width = 0;      // Rectangle: along local X (mm)
  double depth = 0;      // Rectangle: along local Y (mm)
  double diameter = 0;   // Circle (mm)
  double thickness = 0;  // Slab / wall (mm)
  bool operator==(const Profile&) const = default;
};

struct ElementType {
  std::string name;  // e.g. "C1 800x800"; verbatim from the drawing
  Category category = Category::Column;
  Profile profile;
  std::string material = "Concrete";
  bool by_user = false;  // sized by the user in Properties: a build does not change it back
  bool operator==(const ElementType&) const = default;
};

struct Evidence {
  std::string sheet_id;
  std::optional<std::array<double, 4>> bbox;  // x0, y0, x1, y1 in sheet coordinates
  std::string quote;                           // figured text the value came from
  std::vector<std::string> memory_ids;         // memory entries consulted
  std::int64_t attachment_id = 0;              // a user screenshot stored with the project (0 = none)
  bool operator==(const Evidence&) const = default;
};

struct Provenance {
  std::string step_id;
  std::vector<Evidence> evidence;
  double confidence = 1.0;
  Status status = Status::Verified;
  bool operator==(const Provenance&) const = default;
};

struct Level {
  std::string name;
  double elevation = 0;
  bool operator==(const Level&) const = default;
};

struct Grid {
  std::string label;  // case-sensitive identity
  Vec2 start, end;
  bool operator==(const Grid&) const = default;
};

struct Column {
  std::string type;
  std::string base_level, top_level;
  Vec2 position;
  double rotation_deg = 0;
  bool operator==(const Column&) const = default;
};

struct Beam {
  std::string type;
  std::string level;
  Vec2 start, end;
  double top_offset = 0;  // relative to level elevation
  bool operator==(const Beam&) const = default;
};

struct Slab {
  std::string type;
  std::string level;
  std::vector<Vec2> boundary;  // closed loop, counter-clockwise
  bool operator==(const Slab&) const = default;
};

struct Wall {
  std::string type;
  std::string base_level, top_level;
  Vec2 start, end;
  bool operator==(const Wall&) const = default;
};

using ElementData = std::variant<Level, Grid, Column, Beam, Slab, Wall>;

struct Element {
  ElementId id = 0;
  std::string key;  // stable identity within its step (e.g. "C3@L2"), drives idempotency
  ElementData data;
  Provenance provenance;
  Category category() const;
  bool operator==(const Element&) const = default;
};

class ModelError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

}  // namespace mcc::model
