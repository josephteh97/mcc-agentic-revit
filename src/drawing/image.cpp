#include "drawing/image.hpp"

#include <algorithm>
#include <bit>
#include <cstdio>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#include <stb_image.h>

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

std::optional<Image> decode_image(std::string_view bytes) {
  // PNG or JPEG only: other formats are rejected even if the decoder could read them.
  const auto b = [&](std::size_t i) { return static_cast<unsigned char>(bytes[i]); };
  const bool png = bytes.size() > 8 && b(0) == 0x89 && b(1) == 'P' && b(2) == 'N' && b(3) == 'G';
  const bool jpg = bytes.size() > 3 && b(0) == 0xFF && b(1) == 0xD8 && b(2) == 0xFF;
  if (!png && !jpg) return std::nullopt;
  return decode_png(bytes);
}

std::optional<Image> decode_png(std::string_view bytes) {
  int w = 0, h = 0, n = 0;
  unsigned char* px = stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()), int(bytes.size()), &w, &h, &n, 4);
  if (!px) return std::nullopt;
  Image img{w, h, std::vector<std::uint8_t>(px, px + std::size_t(w) * h * 4)};
  stbi_image_free(px);
  return img;
}

std::uint64_t ink_dhash(const Image& img) {
  const int W = img.width, H = img.height;
  if (W <= 0 || H <= 0) return 0;
  std::vector<float> grey(std::size_t(W) * H);
  for (std::size_t i = 0; i < grey.size(); ++i) {
    const auto* p = &img.rgba[i * 4];
    grey[i] = 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2];
  }
  // ink bounding box
  int x0 = W, y0 = H, x1 = -1, y1 = -1;
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x)
      if (grey[std::size_t(y) * W + x] < 160) {
        x0 = std::min(x0, x);
        y0 = std::min(y0, y);
        x1 = std::max(x1, x);
        y1 = std::max(y1, y);
      }
  if (x1 < 0) return 0;  // blank
  // square the box around its centre so the aspect ratio of the symbol is preserved
  const int bw = x1 - x0 + 1, bh = y1 - y0 + 1, side = std::max(bw, bh);
  const double cx = (x0 + x1 + 1) / 2.0, cy = (y0 + y1 + 1) / 2.0;
  const double sx0 = cx - side / 2.0, sy0 = cy - side / 2.0;

  // 9x8 area average (outside the image counts as white paper)
  constexpr int GW = 9, GH = 8;
  float cells[GH][GW];
  for (int gy = 0; gy < GH; ++gy)
    for (int gx = 0; gx < GW; ++gx) {
      const double ax = sx0 + side * double(gx) / GW, bx = sx0 + side * double(gx + 1) / GW;
      const double ay = sy0 + side * double(gy) / GH, by = sy0 + side * double(gy + 1) / GH;
      double sum = 0;
      int n = 0;
      for (int y = int(ay); y < int(std::max(by, ay + 1)); ++y)
        for (int x = int(ax); x < int(std::max(bx, ax + 1)); ++x) {
          sum += (x >= 0 && y >= 0 && x < W && y < H) ? grey[std::size_t(y) * W + x] : 255.0;
          ++n;
        }
      cells[gy][gx] = float(sum / std::max(n, 1));
    }
  std::uint64_t h = 0;
  for (int gy = 0; gy < GH; ++gy)
    for (int gx = 0; gx < GW - 1; ++gx) h = (h << 1) | (cells[gy][gx] > cells[gy][gx + 1] ? 1u : 0u);
  return h ? h : 1;  // 0 is reserved for "blank"
}

int hamming(std::uint64_t a, std::uint64_t b) { return std::popcount(a ^ b); }

}  // namespace mcc::drawing
