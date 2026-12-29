#include "ui/texture.hpp"

#include <glad/glad.h>

namespace mcc::ui {

void upload_texture(unsigned& texture, const drawing::Image& img) {
  if (!texture) glGenTextures(1, &texture);
  glBindTexture(GL_TEXTURE_2D, texture);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, img.width, img.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, img.rgba.data());
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

unsigned texture_from_png(const std::string& png) {
  unsigned texture = 0;
  if (const auto img = drawing::decode_png(png)) upload_texture(texture, *img);
  return texture;
}

void free_texture(unsigned& texture) {
  if (texture) glDeleteTextures(1, &texture);
  texture = 0;
}

ImTextureRef tex_ref(unsigned texture) { return ImTextureRef(ImTextureID(std::uintptr_t(texture))); }

}  // namespace mcc::ui
