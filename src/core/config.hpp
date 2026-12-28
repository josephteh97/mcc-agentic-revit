#pragma once
// Application paths and config/studio.json.
#include <filesystem>
#include <string>

#include <nlohmann/json.hpp>

namespace mcc::core {

// Directory holding config/studio.json: searched upward from `start` (default: the executable's folder).
std::filesystem::path find_app_root(std::filesystem::path start = {});

struct Config {
  std::filesystem::path root;
  nlohmann::json raw;

  // Resolves a path from the config relative to root (absolute paths pass through).
  std::filesystem::path path(const nlohmann::json::json_pointer& ptr, const std::string& fallback) const;
  template <class T>
  T get(const nlohmann::json::json_pointer& ptr, T fallback) const {
    return raw.contains(ptr) ? raw.at(ptr).get<T>() : fallback;
  }
};

// Loads <root>/config/studio.json; missing file yields an empty config (defaults apply).
// Values in the gitignored <root>/config/studio.local.json, if present, override it.
Config load_config(const std::filesystem::path& root);

}  // namespace mcc::core
