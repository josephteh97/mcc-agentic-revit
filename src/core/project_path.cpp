#include "core/project_path.hpp"

#include <string_view>

#include "core/utf8.hpp"

namespace mcc::core {

std::string safe_project_name(const std::string& name) {
  std::string s;
  for (unsigned char c : name) s += (c < 32 || std::string_view("<>:\"/\\|?*").find(char(c)) != std::string_view::npos) ? '-' : char(c);
  auto trim = [](const std::string& t) {
    auto first = t.find_first_not_of(" ."), last = t.find_last_not_of(" .");
    return first == std::string::npos ? std::string{} : t.substr(first, last - first + 1);
  };
  s = trim(s);
  if (s.size() >= 7 && s.compare(s.size() - 7, 7, ".mccbim") == 0) s = trim(s.substr(0, s.size() - 7));
  return s;
}

std::filesystem::path project_path_for(const std::filesystem::path& folder, const std::string& name) {
  std::string safe = safe_project_name(name);
  if (safe.empty()) return {};
  return folder / from_utf8(safe + ".mccbim");
}

}  // namespace mcc::core
