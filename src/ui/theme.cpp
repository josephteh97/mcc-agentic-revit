#include "ui/theme.hpp"

#include <imgui.h>

#include <filesystem>

namespace mcc::ui {

namespace {
Theme g_theme;

ImFont* load(std::initializer_list<const char*> files, float size) {
  // Latin with accents, Greek, dashes and quotes, arrows, maths, box shapes: what drawings and the model write.
  static const ImWchar ranges[] = {0x0020, 0x024F, 0x0370, 0x03FF, 0x2010, 0x205E, 0x2190, 0x21FF, 0x2200, 0x22FF, 0x25A0, 0x25FF, 0};
  std::error_code ec;
  for (const char* f : files)
    if (std::filesystem::exists(f, ec))
      if (ImFont* font = ImGui::GetIO().Fonts->AddFontFromFileTTF(f, size, nullptr, ranges)) return font;
  return nullptr;
}
}  // namespace

const Theme& theme() { return g_theme; }
float px(float length) { return length * g_theme.scale; }

BoldText::BoldText() {
#if IMGUI_VERSION_NUM >= 19200
  if (g_theme.bold) ImGui::PushFont(g_theme.bold, 0.0f);  // 0 = keep the current size
#else
  if (g_theme.bold) ImGui::PushFont(g_theme.bold);
#endif
}
BoldText::~BoldText() {
  if (g_theme.bold) ImGui::PopFont();
}

float button_width(const char* label) { return ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2; }

void hint(std::initializer_list<const char*> texts) {
  const float room = ImGui::GetContentRegionAvail().x;
  for (const char* t : texts)
    if (ImGui::CalcTextSize(t).x <= room) {
      ImGui::TextDisabled("%s", t);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", *texts.begin());
      return;
    }
  ImGui::NewLine();  // no room for any: end the line, or the next item lands on it
}

void flow_line(const char* next_label) {
  const float w = button_width(next_label) + ImGui::GetStyle().ItemSpacing.x;
  if (ImGui::GetItemRectMax().x + w < ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x) ImGui::SameLine();
}

void apply_theme(float scale) {
  g_theme.scale = scale;
  const float size = 14.0f * scale;
  g_theme.text = load({"C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/arial.ttf", "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf"}, size);
  g_theme.bold = load({"C:/Windows/Fonts/segoeuib.ttf", "C:/Windows/Fonts/arialbd.ttf", "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf"}, size);
  if (!g_theme.text) ImGui::GetIO().Fonts->AddFontDefault();

  ImGui::StyleColorsDark();
  ImGuiStyle& s = ImGui::GetStyle();
  s.FramePadding = {7, 4};
  s.CellPadding = {7, 3};
  s.ItemSpacing = {7, 5};
  s.WindowPadding = {8, 8};
  s.ScrollbarSize = 12;
  s.FrameRounding = 3;
  s.GrabRounding = 3;
  s.PopupRounding = 4;
  s.TabRounding = 3;
  s.WindowBorderSize = 1;
  s.PopupBorderSize = 1;
  auto rgb = [](int hex, float a = 1) { return ImVec4(((hex >> 16) & 255) / 255.f, ((hex >> 8) & 255) / 255.f, (hex & 255) / 255.f, a); };
  ImVec4* c = s.Colors;
  c[ImGuiCol_Text] = rgb(0xE6E8EB);
  c[ImGuiCol_TextDisabled] = rgb(0x9AA1AB);
  c[ImGuiCol_WindowBg] = rgb(0x2B2F36);
  c[ImGuiCol_ChildBg] = rgb(0x2B2F36, 0);
  c[ImGuiCol_PopupBg] = rgb(0x32373F);
  c[ImGuiCol_MenuBarBg] = rgb(0x22262C);
  c[ImGuiCol_Border] = rgb(0x474D57);
  c[ImGuiCol_FrameBg] = rgb(0x3A404A);
  c[ImGuiCol_FrameBgHovered] = rgb(0x465061);
  c[ImGuiCol_FrameBgActive] = rgb(0x4B5B75);
  c[ImGuiCol_TitleBg] = rgb(0x22262C);
  c[ImGuiCol_TitleBgActive] = rgb(0x2A303A);
  c[ImGuiCol_Button] = rgb(0x3F5F8A);
  c[ImGuiCol_ButtonHovered] = rgb(0x4E76AC);
  c[ImGuiCol_ButtonActive] = rgb(0x5A88C6);
  c[ImGuiCol_Header] = rgb(0x3D4552);
  c[ImGuiCol_HeaderHovered] = rgb(0x4A5668);
  c[ImGuiCol_HeaderActive] = rgb(0x526583);
  c[ImGuiCol_CheckMark] = rgb(0x7FB2FF);
  c[ImGuiCol_Separator] = rgb(0x474D57);
  c[ImGuiCol_Tab] = rgb(0x2A2F37);
  c[ImGuiCol_TabHovered] = rgb(0x4E76AC);
  c[ImGuiCol_TableHeaderBg] = rgb(0x3A414C);
  c[ImGuiCol_TableBorderStrong] = rgb(0x474D57);
  c[ImGuiCol_TableBorderLight] = rgb(0x3D434D);
  c[ImGuiCol_TableRowBgAlt] = rgb(0xFFFFFF, 0.02f);
  if (scale != 1) s.ScaleAllSizes(scale);
}

}  // namespace mcc::ui
