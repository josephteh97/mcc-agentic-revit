#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace mcc::drawing {

struct Image {
  int width = 0, height = 0;
  std::vector<std::uint8_t> rgba;  // top row first
};

std::string encode_png(const Image& img);
bool write_png(const std::filesystem::path& path, const Image& img);

}  // namespace mcc::drawing
