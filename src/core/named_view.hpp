#pragma once
// Named view directions of the view cube (design D13): the 6 faces, 12 edges and 8 corners of a cube
// around the model, e.g. "front", "top-right", "top-front-left". Front looks north (from -Y towards +Y),
// so north (+Y) is "back", east (+X) is "right". Shared by the 3D viewport's view cube and snapshot_view.
#include <array>
#include <optional>
#include <string>
#include <vector>

namespace mcc::core {

// Unit vector from the model towards the eye for a view name (case-insensitive; words in any order,
// joined by '-', '_' or ' '). "home" is the default 3D view. nullopt for an unknown or contradictory name.
std::optional<std::array<double, 3>> named_view_direction(const std::string& name);

// Name of the cube view with these components (each -1, 0 or 1; x = left/right, y = front/back,
// z = bottom/top), e.g. (1, -1, 1) -> "top-front-right". Empty for (0, 0, 0).
std::string view_name(int x, int y, int z);

// All 26 names, faces first.
std::vector<std::string> all_view_names();

// Orbit camera angles (radians) looking along a direction: eye = target + d * (cos p cos y, cos p sin y, sin p).
// Pitch is kept within +-89 degrees; straight up/down keeps front at the bottom of the screen.
void view_angles(const std::array<double, 3>& dir, float& yaw, float& pitch);

}  // namespace mcc::core
