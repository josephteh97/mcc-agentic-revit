#include "ui/training_panel.hpp"

#include <glad/glad.h>
#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <format>

#include "ui/theme.hpp"

namespace mcc::ui {

using agent::VisualExample;
using agent::VisualGuess;

namespace {

ImU32 class_colour(std::size_t i) {
  static const ImU32 c[] = {IM_COL32(255, 138, 76, 255),  IM_COL32(86, 170, 255, 255),  IM_COL32(240, 98, 146, 255), IM_COL32(110, 205, 120, 255),
                            IM_COL32(186, 140, 255, 255), IM_COL32(255, 205, 70, 255),  IM_COL32(150, 160, 175, 255), IM_COL32(120, 125, 135, 255),
                            IM_COL32(70, 210, 205, 255),  IM_COL32(200, 200, 110, 255), IM_COL32(235, 120, 220, 255)};
  return c[i % std::size(c)];
}

ImU32 colour_of(const TrainingState& st, const std::string& label) {
  for (std::size_t i = 0; i < st.classes.size(); ++i)
    if (st.classes[i].name == label) return class_colour(i);
  return IM_COL32(255, 60, 60, 255);
}

void heading(const char* text) {
  ImGui::Spacing();
  if (theme().bold) {
#if IMGUI_VERSION_NUM >= 19200
    ImGui::PushFont(theme().bold, 0.0f);
#else
    ImGui::PushFont(theme().bold);
#endif
  }
  ImGui::SeparatorText(text);
  if (theme().bold) ImGui::PopFont();
}

void dim_text(const std::string& s) {
  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
  ImGui::TextWrapped("%s", s.c_str());
  ImGui::PopStyleColor();
}

// Starts a new line when the next button would not fit.
void flow(const char* label) {
  const float w = ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2 + ImGui::GetStyle().ItemSpacing.x;
  if (ImGui::GetItemRectMax().x + w < ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x) ImGui::SameLine();
}

unsigned thumb(TrainingState& st, const agent::VisualStore& store, const VisualExample& e) {
  if (auto it = st.thumbs.find(e.id); it != st.thumbs.end()) return it->second;
  unsigned tex = 0;
  if (const auto img = drawing::decode_png(store.image_png(e))) {
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, img->width, img->height, 0, GL_RGBA, GL_UNSIGNED_BYTE, img->rgba.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  }
  return st.thumbs[e.id] = tex;
}

void say(TrainingState& st, std::string text, bool error = false) {
  st.message = std::move(text);
  st.error = error;
}

void save(mcp::DrawingContext& drawings, agent::VisualStore& store, TrainingState& st, const TrainingActions& act, const std::string& sheet, const drawing::Rect& box,
          const std::string& label, const std::string& guessed, const std::string& note) {
  try {
    VisualExample e;
    e.label = label;
    e.mistaken_for = guessed == label ? "" : guessed;
    e.note = note;
    e.project = act.project;
    e.sheet_id = sheet;
    e.bbox = box;
    store.add_example(e, agent::example_picture(drawings.sheets, sheet, box));
    st.stale = true;
    say(st, e.mistaken_for.empty() ? std::format("Saved: this is a {}.", label) : std::format("Saved: this is a {}, not a {}.", label, e.mistaken_for));
  } catch (const std::exception& ex) {
    say(st, std::string("Could not save it: ") + ex.what(), true);
  }
}

void clear_box(TrainingState& st) {
  st.box.reset();
  st.answer.reset();
  st.label.clear();
  st.note[0] = 0;
}

void draw_teach(mcp::DrawingContext& drawings, agent::VisualStore& store, TrainingState& st, const TrainingActions& act) {
  heading("Teach");
  if (!st.box) {
    dim_text("Drag a box around ONE thing on the plan. Right mouse button moves the plan, the wheel zooms.");
    return;
  }
  ImGui::BeginDisabled(!act.locked.empty());
  if (ImGui::Button("Ask the agent what it is")) {
    try {
      act.ask(agent::example_picture(drawings.sheets, st.sheet, *st.box));
    } catch (const std::exception& ex) {
      say(st, ex.what(), true);
    }
  }
  ImGui::EndDisabled();
  if (!act.locked.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", act.locked.c_str());

  if (st.answer) {
    const auto& a = *st.answer;
    ImGui::TextWrapped("Agent: %s", a.label.empty() ? "I do not know." : std::format("I think it is a {} ({:.0f}% sure).", a.label, a.confidence * 100).c_str());
    if (!a.why.empty()) dim_text(a.why);
    if (!a.label.empty() && ImGui::Button("Right")) {
      save(drawings, store, st, act, st.sheet, *st.box, a.label, a.label, st.note);
      return clear_box(st);
    }
    if (!a.label.empty()) {
      ImGui::SameLine();
      ImGui::AlignTextToFramePadding();
    }
    ImGui::TextDisabled("Wrong? Pick the right name:");
  } else {
    ImGui::TextUnformatted("Or tell it. This is a:");
  }
  for (std::size_t i = 0; i < st.classes.size(); ++i) {
    const std::string& name = st.classes[i].name;
    if (i) flow(name.c_str());
    const bool on = st.label == name;
    const ImVec4 c = ImGui::ColorConvertU32ToFloat4(class_colour(i));
    ImGui::PushStyleColor(ImGuiCol_Button, on ? c : ImVec4(c.x * 0.35f, c.y * 0.35f, c.z * 0.35f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(c.x * 0.7f, c.y * 0.7f, c.z * 0.7f, 1));
    ImGui::PushStyleColor(ImGuiCol_Text, on ? ImVec4(0.08f, 0.09f, 0.1f, 1) : ImVec4(0.93f, 0.94f, 0.95f, 1));
    if (ImGui::Button(name.c_str())) st.label = name;
    ImGui::PopStyleColor(3);
    if (!st.classes[i].description.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", st.classes[i].description.c_str());
  }
  ImGui::SetNextItemWidth(-FLT_MIN);
  ImGui::InputTextWithHint("##note", "How do you recognise it? (optional)", st.note, sizeof st.note);
  ImGui::BeginDisabled(st.label.empty());
  if (ImGui::Button("Save example")) {
    save(drawings, store, st, act, st.sheet, *st.box, st.label, st.answer ? st.answer->label : "", st.note);
    clear_box(st);
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::Button("Clear box")) clear_box(st);
}

void draw_find(mcp::DrawingContext& drawings, agent::VisualStore& store, TrainingState& st, const TrainingActions& act) {
  heading("Let the agent try");
  ImGui::BeginDisabled(!act.locked.empty());
  if (ImGui::Button("Find elements in this view")) {
    try {
      const auto region = st.viewer.visible();
      const double longest = std::max(region[2] - region[0], region[3] - region[1]);
      act.find(drawing::encode_png(drawings.sheets.render(st.viewer.current(), std::clamp(1400.0 * 72 / longest, 15.0, 300.0), region, 4'000'000).image), region);
    } catch (const std::exception& ex) {
      say(st, ex.what(), true);
    }
  }
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("%s", act.locked.empty() ? "Zoom in first: about 2 to 4 grid bays works best." : act.locked.c_str());
  int open = 0;
  for (std::size_t i = 0; i < st.found.size(); ++i) {
    auto& f = st.found[i];
    if (f.verdict) continue;
    ++open;
    ImGui::PushID(int(i));
    ImGui::PushStyleColor(ImGuiCol_Text, colour_of(st, f.guess.label));
    ImGui::AlignTextToFramePadding();
    if (ImGui::Selectable(std::format("{}. {}", i + 1, f.guess.label).c_str(), false, 0, {ImGui::GetContentRegionAvail().x * 0.5f, 0})) st.viewer.show(f.sheet, f.guess.bbox);
    ImGui::PopStyleColor();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Show it on the plan");
    ImGui::SameLine();
    if (ImGui::SmallButton("Right")) {
      save(drawings, store, st, act, f.sheet, f.guess.bbox, f.guess.label, f.guess.label, "");
      f.verdict = 1;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("The name is right and the box fits");
    ImGui::SameLine();
    if (ImGui::SmallButton("Wrong")) {
      f.verdict = 2;
      clear_box(st);
      st.sheet = f.sheet;
      st.box = f.guess.bbox;
      st.answer = f.guess;
      st.viewer.show(f.sheet, f.guess.bbox);
      say(st, "Pick the right name above and save. Drag a new box if this one does not fit.");
    }
    ImGui::PopID();
  }
  if (!st.found.empty()) {
    if (!open) dim_text("All checked.");
    if (ImGui::SmallButton("Clear the list")) st.found.clear();
  }
}

void draw_learned(agent::VisualStore& store, TrainingState& st, const TrainingActions& act) {
  heading("What it has learned");
  if (ImGui::BeginTable("##classes", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_NoSavedSettings)) {
    ImGui::TableSetupColumn("Element", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Examples", ImGuiTableColumnFlags_WidthFixed, px(72));
    ImGui::TableSetupColumn("Last test", ImGuiTableColumnFlags_WidthFixed, px(66));
    ImGui::TableHeadersRow();
    for (std::size_t i = 0; i < st.classes.size(); ++i) {
      const auto& c = st.classes[i];
      const auto n = std::count_if(st.examples.begin(), st.examples.end(), [&](const VisualExample& e) { return e.label == c.name; });
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::PushStyleColor(ImGuiCol_Text, class_colour(i));
      if (ImGui::Selectable(c.name.c_str(), st.browse == c.name, ImGuiSelectableFlags_SpanAllColumns)) {
        st.browse = st.browse == c.name ? "" : c.name;
        std::snprintf(st.class_name, sizeof st.class_name, "%s", st.browse.empty() ? "" : c.name.c_str());
        std::snprintf(st.class_description, sizeof st.class_description, "%s", st.browse.empty() ? "" : c.description.c_str());
      }
      ImGui::PopStyleColor();
      ImGui::TableNextColumn();
      ImGui::Text("%d", int(n));
      ImGui::TableNextColumn();
      if (auto it = st.scores.find(c.name); it != st.scores.end()) ImGui::Text("%d of %d", it->second.right, it->second.total);
      else ImGui::TextDisabled("-");
    }
    ImGui::EndTable();
  }
  ImGui::BeginDisabled(!act.locked.empty() || st.examples.size() < 2);
  if (ImGui::Button("Test the agent")) act.test();
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("%s", !act.locked.empty() ? act.locked.c_str()
                                                : "Shows it up to 12 of your examples without their names (and without that example among the ones it learns from), and counts what it gets right.");
  if (!st.tested.empty()) {
    ImGui::SameLine();
    ImGui::TextDisabled("last: %s", st.tested.substr(0, 16).c_str());
  }

  if (!st.browse.empty()) {
    for (const auto& e : st.examples) {
      if (e.label != st.browse) continue;
      ImGui::PushID(int(e.id));
      if (const unsigned tex = thumb(st, store, e)) ImGui::Image(ImTextureRef(ImTextureID(std::uintptr_t(tex))), {px(64), px(64)});
      else ImGui::Dummy({px(64), px(64)});
      ImGui::SameLine();
      ImGui::BeginGroup();
      dim_text(e.sheet_id + (e.mistaken_for.empty() ? "" : " - it said " + e.mistaken_for));
      if (!e.note.empty()) ImGui::TextWrapped("%s", e.note.c_str());
      if (ImGui::SmallButton("Delete")) {
        store.delete_example(e.id);
        st.stale = true;
      }
      ImGui::EndGroup();
      ImGui::PopID();
    }
  }

  heading(st.browse.empty() ? "Add another element type" : "How to recognise it");
  ImGui::BeginDisabled(!st.browse.empty());
  ImGui::SetNextItemWidth(-FLT_MIN);
  ImGui::InputTextWithHint("##classname", "Name, e.g. Corbel, Drop panel, Pile cap", st.class_name, sizeof st.class_name);
  ImGui::EndDisabled();
  ImGui::SetNextItemWidth(-FLT_MIN);
  ImGui::InputTextWithHint("##classdesc", "What it looks like on a plan", st.class_description, sizeof st.class_description);
  ImGui::BeginDisabled(st.class_name[0] == 0);
  if (ImGui::Button(st.browse.empty() ? "Add" : "Save description")) {
    store.save_class({st.class_name, st.class_description});
    say(st, std::format("Saved the element type {}.", st.class_name));
    st.class_name[0] = st.class_description[0] = 0;
    st.browse.clear();
    st.stale = true;
  }
  ImGui::EndDisabled();
  if (!st.browse.empty() && std::none_of(st.examples.begin(), st.examples.end(), [&](const VisualExample& e) { return e.label == st.browse; })) {
    ImGui::SameLine();
    if (ImGui::Button("Remove type")) {
      store.delete_class(st.browse);
      st.class_name[0] = st.class_description[0] = 0;
      st.browse.clear();
      st.stale = true;
    }
  }
}

}  // namespace

void TrainingState::release() {
  viewer.release();
  for (auto& [_, tex] : thumbs)
    if (tex) glDeleteTextures(1, &tex);
  thumbs.clear();
}

void draw_training_panel(mcp::DrawingContext& drawings, agent::VisualStore& store, TrainingState& st, const TrainingActions& act) {
  const auto& sheets = drawings.sheets.sheets();
  if (sheets.empty()) {
    ImGui::TextWrapped("Load a plan first: File > Add drawings...");
    return;
  }
  if (st.stale) {
    st.stale = false;
    st.classes = store.classes();
    st.examples = store.examples();
    st.scores = store.last_test(&st.tested);
  }
  if (!drawings.sheets.find(st.viewer.current())) {
    clear_box(st);
    st.found.clear();
    st.viewer.show(sheets.front().id);
  }

  const float side = std::clamp(ImGui::GetContentRegionAvail().x * 0.34f, px(260), px(380));
  if (ImGui::BeginChild("##plan", {-side - ImGui::GetStyle().ItemSpacing.x, 0})) {
    ImGui::SetNextItemWidth(-px(60));
    if (ImGui::BeginCombo("##sheet", st.viewer.current().c_str())) {
      for (const auto& s : sheets)
        if (ImGui::Selectable(s.id.c_str(), s.id == st.viewer.current())) st.viewer.show(s.id);
      ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("Fit")) st.viewer.fit_sheet();
    DrawingViewer::CanvasOptions o;
    o.drag_selects = true;
    const std::string sheet = st.viewer.current();
    for (const auto& e : st.examples)
      if (e.sheet_id == sheet) o.overlays.push_back({e.bbox, colour_of(st, e.label), e.label, false});
    for (std::size_t i = 0; i < st.found.size(); ++i)
      if (!st.found[i].verdict && st.found[i].sheet == sheet)
        o.overlays.push_back({st.found[i].guess.bbox, colour_of(st, st.found[i].guess.label), std::format("{}. {}?", i + 1, st.found[i].guess.label), false});
    if (st.box && st.sheet == sheet) o.overlays.push_back({*st.box, st.label.empty() ? IM_COL32(255, 60, 60, 255) : colour_of(st, st.label), st.label.empty() ? "?" : st.label, true});
    st.viewer.clear_highlight();
    st.viewer.canvas(drawings, [&](const std::string& s, const drawing::Rect& r) {
      clear_box(st);
      st.sheet = s;
      st.box = r;
      st.message.clear();
    }, o);
  }
  ImGui::EndChild();
  ImGui::SameLine();
  if (ImGui::BeginChild("##teach", {0, 0})) {
    if (!st.message.empty()) {
      ImGui::PushStyleColor(ImGuiCol_Text, st.error ? ImVec4(1, 0.5f, 0.45f, 1) : ImVec4(0.5f, 0.85f, 0.6f, 1));
      ImGui::TextWrapped("%s", st.message.c_str());
      ImGui::PopStyleColor();
    }
    draw_teach(drawings, store, st, act);
    draw_find(drawings, store, st, act);
    draw_learned(store, st, act);
  }
  ImGui::EndChild();
}

}  // namespace mcc::ui
