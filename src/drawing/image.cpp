#include "drawing/image.hpp"

#include <cstdio>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

namespace mcc::drawing {

std::string encode_png(const Image& img) {
  std::string out;
  stbi_write_png_to_func(
      [](void* ctx, void* data, int size) { static_cast<std::string*>(ctx)->append(static_cast<const char*>(data), size); },
      &out, img.width, img.height, 4, img.rgba.data(), img.width * 4);
  return out;
}

bool write_png(const std::filesystem::path& path, const Image& img) {
  std::string png = encode_png(img);
  if (png.empty()) return false;
  FILE* f = _wfopen(path.c_str(), L"wb");
  if (!f) return false;
  bool ok = std::fwrite(png.data(), 1, png.size(), f) == png.size();
  std::fclose(f);
  return ok;
}

}  // namespace mcc::drawing
