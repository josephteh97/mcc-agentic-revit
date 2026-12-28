#include "core/utf8.hpp"
#include "core/config.hpp"

#include <windows.h>

#include <fstream>

#include <spdlog/spdlog.h>

namespace mcc::core {

namespace fs = std::filesystem;

fs::path find_app_root(fs::path start) {
  if (start.empty()) {
    wchar_t buf[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    start = fs::path(std::wstring(buf, n)).parent_path();
  }
  for (fs::path p = start; !p.empty(); p = p.parent_path()) {
    if (fs::exists(p / "config" / "studio.json")) return p;
    if (p == p.parent_path()) break;
  }
  return start;
}

fs::path Config::path(const nlohmann::json::json_pointer& ptr, const std::string& fallback) const {
  fs::path p = core::from_utf8(get<std::string>(ptr, fallback));
  return p.is_absolute() ? p : root / p;
}

Config load_config(const fs::path& root) {
  Config c{root, nlohmann::json::object()};
  std::ifstream f(root / "config" / "studio.json");
  if (f) c.raw = nlohmann::json::parse(f, nullptr, /*allow_exceptions=*/false);
  if (c.raw.is_discarded() || !c.raw.is_object()) c.raw = nlohmann::json::object();
  // Private overrides (API key, hosted endpoint): gitignored, merged over studio.json.
  std::ifstream lf(root / "config" / "studio.local.json");
  if (lf) {
    auto local = nlohmann::json::parse(lf, nullptr, /*allow_exceptions=*/false);
    if (local.is_object())
      c.raw.merge_patch(local);
    else
      spdlog::warn("config/studio.local.json is not a valid JSON object: ignored");
  }
  return c;
}

}  // namespace mcc::core
