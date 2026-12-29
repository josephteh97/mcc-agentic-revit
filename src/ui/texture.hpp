#pragma once
// Pictures as OpenGL textures for ImGui. Needs the GL context current.
#include <imgui.h>

#include <string>

#include "drawing/image.hpp"

namespace mcc::ui {

// Uploads into `texture`, making it first when it is 0.
void upload_texture(unsigned& texture, const drawing::Image& img);
unsigned texture_from_png(const std::string& png);  // 0 when it cannot be read
void free_texture(unsigned& texture);
ImTextureRef tex_ref(unsigned texture);

}  // namespace mcc::ui
