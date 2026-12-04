#include "ui/clipboard.hpp"

#include <windows.h>

#include <cstring>

namespace mcc::ui {

std::optional<drawing::Image> decode_dib(const unsigned char* data, std::size_t size) {
  if (size < sizeof(BITMAPINFOHEADER)) return std::nullopt;
  BITMAPINFOHEADER h;
  std::memcpy(&h, data, sizeof h);
  if (h.biSize < sizeof(BITMAPINFOHEADER) || h.biWidth <= 0 || h.biHeight == 0 || h.biPlanes != 1) return std::nullopt;
  if (h.biBitCount != 24 && h.biBitCount != 32) return std::nullopt;
  if (h.biCompression != BI_RGB && h.biCompression != BI_BITFIELDS) return std::nullopt;
  const int w = h.biWidth, hh = h.biHeight > 0 ? h.biHeight : -h.biHeight;
  const bool bottom_up = h.biHeight > 0;

  // Channel masks: BITMAPINFOHEADER + BI_BITFIELDS stores 3 DWORDs after the header; V4/V5 headers hold them inside.
  DWORD rmask = 0x00FF0000, gmask = 0x0000FF00, bmask = 0x000000FF, amask = 0;
  std::size_t offset = h.biSize;
  if (h.biCompression == BI_BITFIELDS) {
    const unsigned char* m = h.biSize == sizeof(BITMAPINFOHEADER) ? data + h.biSize : data + 40;
    if (m + 12 > data + size) return std::nullopt;
    std::memcpy(&rmask, m, 4);
    std::memcpy(&gmask, m + 4, 4);
    std::memcpy(&bmask, m + 8, 4);
    if (h.biSize >= 56 && data + 56 <= data + size) std::memcpy(&amask, data + 52, 4);
    if (h.biSize == sizeof(BITMAPINFOHEADER)) offset += 12;
  } else if (h.biBitCount == 32 && h.biSize >= 56) {
    std::memcpy(&amask, data + 52, 4);
  }
  offset += std::size_t(h.biClrUsed) * 4;
  const std::size_t stride = ((std::size_t(w) * h.biBitCount + 31) / 32) * 4;
  if (offset + stride * hh > size) return std::nullopt;

  auto channel = [](DWORD px, DWORD mask) -> std::uint8_t {
    if (!mask) return 255;
    unsigned long shift = 0;
    _BitScanForward(&shift, mask);
    DWORD v = (px & mask) >> shift, max = mask >> shift;
    return std::uint8_t(max ? v * 255 / max : 0);
  };
  drawing::Image img{w, hh, std::vector<std::uint8_t>(std::size_t(w) * hh * 4)};
  bool any_alpha = false;
  for (int y = 0; y < hh; ++y) {
    const unsigned char* row = data + offset + stride * std::size_t(bottom_up ? hh - 1 - y : y);
    for (int x = 0; x < w; ++x) {
      std::uint8_t* o = &img.rgba[(std::size_t(y) * w + x) * 4];
      if (h.biBitCount == 24) {
        o[0] = row[x * 3 + 2], o[1] = row[x * 3 + 1], o[2] = row[x * 3], o[3] = 255;
      } else {
        DWORD px;
        std::memcpy(&px, row + x * 4, 4);
        o[0] = channel(px, rmask), o[1] = channel(px, gmask), o[2] = channel(px, bmask);
        o[3] = amask ? channel(px, amask) : 255;
        any_alpha = any_alpha || o[3] != 0;
      }
    }
  }
  if (h.biBitCount == 32 && !any_alpha)  // many apps leave alpha at 0: treat the image as opaque
    for (std::size_t i = 3; i < img.rgba.size(); i += 4) img.rgba[i] = 255;
  return img;
}

std::optional<drawing::Image> clipboard_image() {
  if (!OpenClipboard(nullptr)) return std::nullopt;
  std::optional<drawing::Image> out;
  for (UINT fmt : {UINT(CF_DIBV5), UINT(CF_DIB)}) {
    HANDLE h = GetClipboardData(fmt);
    if (!h) continue;
    const auto* p = static_cast<const unsigned char*>(GlobalLock(h));
    if (!p) continue;
    out = decode_dib(p, GlobalSize(h));
    GlobalUnlock(h);
    if (out) break;
  }
  CloseClipboard();
  return out;
}

}  // namespace mcc::ui
