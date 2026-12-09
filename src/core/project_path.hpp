#pragma once
// Where the New Project window saves a project: <folder>/<name>.mccbim, with the name made safe for Windows.
#include <filesystem>
#include <string>

namespace mcc::core {

// The project name with characters Windows forbids in file names (<>:"/\|?*, control characters) replaced by '-',
// surrounding spaces and dots trimmed, and a trailing ".mccbim" dropped. Empty if nothing usable is left.
std::string safe_project_name(const std::string& name);

// folder / (safe name + ".mccbim"); empty path if the name has nothing usable.
std::filesystem::path project_path_for(const std::filesystem::path& folder, const std::string& name);

}  // namespace mcc::core
