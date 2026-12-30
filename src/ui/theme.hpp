#pragma once
// Look of the application: a clean system font and a neutral dark palette.
#include <initializer_list>

struct ImFont;

namespace mcc::ui {

struct Theme {
  ImFont* text = nullptr;  // nullptr = Dear ImGui's built-in font
  ImFont* bold = nullptr;
  float scale = 1;
};

// Call once after ImGui::CreateContext(). `scale` is the monitor's (1.0 = 96 DPI).
void apply_theme(float scale);
const Theme& theme();
// A length written for a 96 DPI monitor, on this one.
float px(float length);

// Bold text while it lives.
struct BoldText {
  BoldText();
  ~BoldText();
  BoldText(const BoldText&) = delete;
  BoldText& operator=(const BoldText&) = delete;
};

float button_width(const char* label);

// Grey text: the first (longest) version that fits the line. Hovering shows the longest.
// Follows ImGui::SameLine().
void hint(std::initializer_list<const char*> texts);

// Puts the next button on this line when it fits, else on a new one.
void flow_line(const char* next_label);

}  // namespace mcc::ui
