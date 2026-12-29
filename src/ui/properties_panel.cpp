#include "ui/properties_panel.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <format>
#include <map>

#include "ui/theme.hpp"

namespace mcc::ui {

using model::Category;
using model::ElementId;
using model::PropertyRow;

namespace {

struct Bold {
  Bold() {
#if IMGUI_VERSION_NUM >= 19200
    if (theme().bold) ImGui::PushFont(theme().bold, 0.0f);  // 0 = keep the current size
#else
    if (theme().bold) ImGui::PushFont(theme().bold);
#endif
  }
  ~Bold() {
    if (theme().bold) ImGui::PopFont();
  }
};

ImVec4 status_colour(model::Status s) {
  return s == model::Status::Verified ? ImVec4(0.47f, 0.82f, 0.55f, 1) : s == model::Status::Assumed ? ImVec4(0.72f, 0.6f, 1, 1) : ImVec4(1, 0.68f, 0.32f, 1);
}

// A small picture of the element's kind, in place of Revit's type preview.
void draw_icon(Category c, bool round, ImVec2 size) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 o = ImGui::GetCursorScreenPos();
  const float u = size.x / 40;
  auto at = [&](float x, float y) { return ImVec2(o.x + x * u, o.y + y * u); };
  const ImU32 light = IM_COL32(176, 196, 224, 255), mid = IM_COL32(128, 152, 188, 255), dark = IM_COL32(92, 114, 148, 255);
  dl->AddRectFilled(o, at(40, 40), IM_COL32(30, 34, 40, 255), 3);
  auto box = [&](float x, float y, float w, float h, float d) {  // front face, side and top
    dl->AddRectFilled(at(x, y), at(x + w, y + h), mid);
    dl->AddQuadFilled(at(x, y), at(x + d, y - d * 0.6f), at(x + w + d, y - d * 0.6f), at(x + w, y), light);
    dl->AddQuadFilled(at(x + w, y), at(x + w + d, y - d * 0.6f), at(x + w + d, y + h - d * 0.6f), at(x + w, y + h), dark);
  };
  switch (c) {
    case Category::Column:
      if (round) {
        auto ellipse = [&](float y, ImU32 colour) {
          for (int i = 0; i < 24; ++i) dl->PathLineTo(at(20 + 7 * std::cos(i * 0.2618f), y + 3 * std::sin(i * 0.2618f)));
          dl->PathFillConvex(colour);
        };
        dl->AddRectFilled(at(13, 9), at(27, 32), mid);
        ellipse(32, mid);
        ellipse(9, light);
      } else {
        box(12, 10, 11, 25, 6);
      }
      break;
    case Category::Beam: box(4, 18, 26, 9, 6); break;
    case Category::Slab: box(3, 23, 23, 4, 11); break;
    case Category::Wall: box(5, 13, 26, 20, 4); break;
    case Category::Level: dl->AddLine(at(6, 20), at(34, 20), light, 2); dl->AddCircle(at(30, 20), 5 * u, light, 0, 2); break;
    case Category::Grid: dl->AddLine(at(20, 14), at(20, 36), light, 2); dl->AddCircle(at(20, 9), 5 * u, light, 0, 2); break;
  }
  ImGui::Dummy(size);
}

// One table row. Returns true when the user entered a new value (left in `out`).
bool draw_row(const PropertyRow& r, PropertiesState& st, bool locked, std::string& out) {
  bool entered = false;
  ImGui::TableNextRow();
  ImGui::TableNextColumn();
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(r.label.c_str());
  ImGui::TableNextColumn();
  ImGui::PushID(r.label.c_str());
  const std::string shown = r.varies ? "<varies>" : r.value;
  const float unit = r.unit.empty() ? 0 : ImGui::CalcTextSize(r.unit.c_str()).x + ImGui::GetStyle().ItemInnerSpacing.x + 2;
  if (r.edit == PropertyRow::Edit::None || locked) {
    ImGui::AlignTextToFramePadding();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetStyle().FramePadding.x);
    const std::string full = r.unit.empty() || r.varies ? shown : shown + " " + r.unit;
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextUnformatted(full.c_str());
    ImGui::PopStyleColor();
  } else if (r.edit == PropertyRow::Edit::Choice) {
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##v", shown.c_str())) {
      for (const auto& c : r.choices)
        if (ImGui::Selectable(c.c_str(), !r.varies && c == r.value) && (r.varies || c != r.value)) out = c, entered = true;
      ImGui::EndCombo();
    }
  } else {
    char idle[128];
    std::snprintf(idle, sizeof idle, "%s", r.varies ? "" : r.value.c_str());
    char* text = st.editing == r.field ? st.buffer : idle;
    ImGui::SetNextItemWidth(unit > 0 ? -unit : -FLT_MIN);
    ImGui::InputTextWithHint("##v", r.varies ? "<varies>" : "", text, sizeof idle, ImGuiInputTextFlags_AutoSelectAll);
    if (ImGui::IsItemActivated()) {
      st.editing = r.field;
      if (text != st.buffer) std::snprintf(st.buffer, sizeof st.buffer, "%s", text);
    }
    if (ImGui::IsItemDeactivated() && st.editing == r.field) {
      out = st.buffer;
      entered = ImGui::IsItemDeactivatedAfterEdit() && !out.empty() && (r.varies || out != r.value);
      st.editing.clear();
    }
    if (!r.unit.empty()) {
      ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
      ImGui::TextDisabled("%s", r.unit.c_str());
    }
  }
  ImGui::PopID();
  return entered;
}

// Rows under collapsible group headers. Calls `set(field, value)` for an edit.
void draw_rows(const std::vector<PropertyRow>& rows, PropertiesState& st, bool locked, const std::function<void(const std::string&, const std::string&)>& set) {
  std::vector<std::string> groups;
  for (const auto& r : rows)
    if (std::find(groups.begin(), groups.end(), r.group) == groups.end()) groups.push_back(r.group);
  std::string field, value;
  for (const auto& g : groups) {
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
    bool open;
    {
      Bold bold;
      open = ImGui::CollapsingHeader(g.c_str(), ImGuiTreeNodeFlags_DefaultOpen);
    }
    ImGui::PopStyleVar();
    if (!open) continue;
    if (!ImGui::BeginTable(g.c_str(), 2, ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable | ImGuiTableFlags_NoSavedSettings)) continue;
    ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthStretch, 0.46f);
    ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch, 0.54f);
    for (const auto& r : rows) {
      std::string v;
      if (r.group == g && draw_row(r, st, locked, v)) field = r.field, value = v;
    }
    ImGui::EndTable();
  }
  if (!field.empty()) set(field, value);  // after the tables: an edit changes the rows
}

}  // namespace

void draw_properties_panel(model::Document& doc, const std::vector<ElementId>& selection, PropertiesState& st, const PropertiesActions& act) {
  if (st.selection != selection) {
    st.selection = selection;
    st.error.clear();
    st.editing.clear();
  }
  std::map<Category, std::vector<ElementId>> by_category;
  for (ElementId id : selection)
    if (const auto* e = doc.find(id)) by_category[e->category()].push_back(id);
  if (by_category.empty()) {
    ImGui::Dummy({0, 6});
    ImGui::TextDisabled("Nothing selected");
    ImGui::TextWrapped("Click an element in the 3D view to see and edit its properties. Ctrl+click selects more.");
    return;
  }
  if (!by_category.contains(st.category)) st.category = doc.find(selection.front())->category();
  const std::vector<ElementId> ids = by_category[st.category];
  const model::Element first = *doc.find(ids.front());  // a copy: edits replace the element

  auto apply = [&](const std::function<void()>& change) {
    try {
      change();
      st.error.clear();
      if (act.changed) act.changed();
    } catch (const std::exception& ex) {
      st.error = ex.what();
    }
  };

  // ---- type selector ----
  const std::string type = model::type_of(first);
  bool one_type = true;
  for (ElementId id : ids) one_type = one_type && model::type_of(*doc.find(id)) == type;
  const auto* t = doc.find_type(type);
  const float icon = ImGui::GetFrameHeight() * 1.9f;
  draw_icon(st.category, t && t->profile.kind == model::ProfileKind::Circle, {icon, icon});
  ImGui::SameLine();
  ImGui::BeginGroup();
  ImGui::TextDisabled("%s", model::family_name(doc, first).c_str());
  std::string new_type;
  if (type.empty()) {
    Bold bold;
    ImGui::TextUnformatted(st.category == Category::Grid ? std::get<model::Grid>(first.data).label.c_str() : std::get<model::Level>(first.data).name.c_str());
  } else {
    ImGui::BeginDisabled(act.locked);
    ImGui::SetNextItemWidth(-FLT_MIN);
    Bold bold;
    if (ImGui::BeginCombo("##type", one_type ? type.c_str() : "Multiple types selected")) {
      for (const auto& name : model::types_of(doc, st.category))
        if (ImGui::Selectable(name.c_str(), one_type && name == type) && !(one_type && name == type)) new_type = name;
      ImGui::EndCombo();
    }
    ImGui::EndDisabled();
  }
  ImGui::EndGroup();
  if (!new_type.empty()) return apply([&] { model::set_property(doc, ids, "type", new_type); });

  // ---- what is selected, and Edit Type ----
  const float edit_w = ImGui::CalcTextSize("Edit Type").x + ImGui::GetStyle().FramePadding.x * 2;
  ImGui::SetNextItemWidth(type.empty() ? -FLT_MIN : -(edit_w + ImGui::GetStyle().ItemSpacing.x));
  auto title = [&](Category c) { return std::format("{} ({})", model::category_title(c), by_category[c].size()); };
  if (ImGui::BeginCombo("##category", title(st.category).c_str())) {
    for (const auto& [c, list] : by_category)
      if (ImGui::Selectable(title(c).c_str(), c == st.category)) st.category = c;
    ImGui::EndCombo();
  }
  if (!type.empty()) {
    ImGui::SameLine();
    ImGui::BeginDisabled(!one_type || act.locked);
    if (ImGui::Button("Edit Type")) ImGui::OpenPopup("Type Properties");
    ImGui::EndDisabled();
  }
  ImGui::SetNextWindowSize({ImGui::GetFontSize() * 25, 0});
  if (ImGui::BeginPopupModal("Type Properties", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    {
      Bold bold;
      ImGui::TextUnformatted(type.c_str());
    }
    const std::size_t n = model::count_of_type(doc, type);
    ImGui::TextDisabled("A change here applies to all %zu element%s of this type.", n, n == 1 ? "" : "s");
    ImGui::Spacing();
    draw_rows(model::type_rows(doc, type), st, act.locked, [&](const std::string& f, const std::string& v) { apply([&] { model::set_type_property(doc, type, f, v); }); });
    if (!st.error.empty()) ImGui::TextColored(ImVec4(1, 0.5f, 0.45f, 1), "%s", st.error.c_str());
    ImGui::Spacing();
    if (ImGui::Button("OK", {ImGui::GetFontSize() * 6, 0})) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }

  if (act.locked) ImGui::TextColored(ImVec4(0.45f, 0.75f, 1, 1), "The agent is working: press Pause to edit.");
  if (!st.error.empty()) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 0.5f, 0.45f, 1));
    ImGui::TextWrapped("Not changed: %s", st.error.c_str());
    ImGui::PopStyleColor();
  }
  ImGui::Spacing();

  // ---- rows, then where it was read ----
  const float footer = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y + 2;
  if (ImGui::BeginChild("##rows", {0, -footer})) {
    draw_rows(model::property_rows(doc, ids), st, act.locked, [&](const std::string& f, const std::string& v) { apply([&] { model::set_property(doc, ids, f, v); }); });
    bool open;
    {
      ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
      Bold bold;
      open = ImGui::CollapsingHeader("Drawing Reference", ImGuiTreeNodeFlags_DefaultOpen);
    }
    ImGui::PopStyleVar();
    if (open) {
      const auto& p = first.provenance;
      if (ids.size() > 1) ImGui::TextDisabled("Of the first selected element:");
      if (p.evidence.empty()) ImGui::TextDisabled("No drawing reference recorded.");
      for (std::size_t i = 0; i < p.evidence.size(); ++i) {
        const auto& ev = p.evidence[i];
        ImGui::PushID(int(i));
        const bool user = ev.sheet_id == "user";
        ImGui::TextColored(user ? status_colour(model::Status::Verified) : ImGui::GetStyleColorVec4(ImGuiCol_Text), "%s", user ? "You" : ev.sheet_id.c_str());
        if (act.has_source && act.has_source(ev)) {
          ImGui::SameLine();
          if (ImGui::SmallButton(ev.attachment_id ? "Open screenshot" : "Show in drawing")) act.show_source(ev);
        }
        if (!ev.quote.empty()) {
          ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
          ImGui::TextWrapped("%s", ev.quote.c_str());
          ImGui::PopStyleColor();
        }
        ImGui::PopID();
      }
    }
  }
  ImGui::EndChild();
  ImGui::Separator();
  if (act.draw_delete) act.draw_delete();
  ImGui::SameLine();
  ImGui::AlignTextToFramePadding();
  ImGui::TextColored(status_colour(first.provenance.status), "%s", ids.size() > 1 ? std::format("{} selected", selection.size()).c_str() : model::to_string(first.provenance.status));
}

}  // namespace mcc::ui
