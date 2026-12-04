#pragma once
// UTF-8 <-> std::filesystem::path without the C++20-deprecated u8path / char8_t friction.
#include <filesystem>
#include <string>
#include <string_view>

namespace mcc::core {

inline std::string to_utf8(const std::filesystem::path& p) {
  auto s = p.u8string();
  return std::string(s.begin(), s.end());
}

inline std::filesystem::path from_utf8(std::string_view s) {
  return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

}  // namespace mcc::core
