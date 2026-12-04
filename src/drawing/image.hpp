#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mcc::drawing {

struct Image {
  int width = 0, height = 0;
  std::vector<std::uint8_t> rgba;  // top row first
};

std::string encode_png(const Image& img);
bool write_png(const std::filesystem::path& path, const Image& img);
std::optional<Image> decode_png(std::string_view bytes);  // also decodes JPEG
// PNG or JPEG (checked by signature); nullopt for anything else.
std::optional<Image> decode_image(std::string_view bytes);

// 64-bit perceptual hash for drawing crops. The crop is first trimmed to the bounding box of its ink
// (dark pixels), so the same symbol hashes alike however loosely it was cropped and at any DPI; then a
// 9x8 area-averaged grey thumbnail gives a difference hash (dHash). Returns 0 for a blank image.
std::uint64_t ink_dhash(const Image& img);
int hamming(std::uint64_t a, std::uint64_t b);

}  // namespace mcc::drawing
