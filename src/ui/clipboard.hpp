#pragma once
// Image on the Windows clipboard (a screenshot from Win+Shift+S, PrintScreen, Snipping Tool, Revit...).
#include <optional>

#include "drawing/image.hpp"

namespace mcc::ui {

// Reads CF_DIBV5 / CF_DIB (24- or 32-bit, uncompressed or bitfields). nullopt when there is no image.
std::optional<drawing::Image> clipboard_image();

// Decodes a packed DIB (BITMAPINFOHEADER or V5 header followed by pixels), exposed for tests.
std::optional<drawing::Image> decode_dib(const unsigned char* data, std::size_t size);

}  // namespace mcc::ui
