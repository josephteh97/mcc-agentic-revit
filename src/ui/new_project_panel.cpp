// New Project window: the easy start. Pick the PDF drawings, name the project, choose the model, and build.
#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <format>

#include "core/project_path.hpp"
#include "core/utf8.hpp"
#include "ui/studio_app.hpp"
#include "ui/theme.hpp"

namespace mcc::ui {

namespace fs = std::filesystem;

void StudioApp::open_new_project_window() {
  np_ = {};
  np_.open = true;
  auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
  std::snprintf(np_.name, sizeof np_.name, "%s", std::format("project-{:%Y%m%d-%H%M}", now).c_str());
  std::snprintf(np_.folder, sizeof np_.folder, "%s", core::to_utf8(config_.root / "data" / "projects").c_str());
  std::snprintf(np_.model, sizeof np_.model, "%s", vlm_cfg_.model.c_str());
}

void StudioApp::draw_new_project() {
  if (!np_.open) return;
  if (!ImGui::IsPopupOpen("New project")) ImGui::OpenPopup("New project");
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(ImVec2(px(760), 0), ImGuiCond_Appearing);
  if (!ImGui::BeginPopupModal("New project", &np_.open, ImGuiWindowFlags_NoSavedSettings)) return;

  ImGui::TextWrapped("Start a new project: add the structural drawings, give it a name, choose the model, and the agent "
                     "builds the 3D model. You can answer its questions in the Uncertainties panel while it works.");
  ImGui::Separator();

  // 1. drawings
  ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.55f, 1), "1. Drawings (PDF)");
  if (ImGui::Button("Add PDF drawings...")) {
    for (auto& p : pdf_dialog()) np_.drawings.push_back(std::move(p));
  }
  ImGui::SameLine();
  ImGui::TextDisabled("or drop PDF files on this window");
  if (np_.drawings.empty()) {
    ImGui::TextColored(ImVec4(1, 0.75f, 0.3f, 1), "   No drawings yet.");
  } else {
    ImGui::BeginChild("##np_drawings", ImVec2(0, std::min(6, int(np_.drawings.size())) * ImGui::GetFrameHeightWithSpacing() + 8),
                      ImGuiChildFlags_Borders);
    for (std::size_t i = 0; i < np_.drawings.size(); ++i) {
      ImGui::PushID(int(i));
      if (ImGui::SmallButton("Remove")) {
        np_.drawings.erase(np_.drawings.begin() + std::ptrdiff_t(i));
        ImGui::PopID();
        break;
      }
      ImGui::SameLine();
      ImGui::TextUnformatted(core::to_utf8(np_.drawings[i].filename()).c_str());
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", core::to_utf8(np_.drawings[i]).c_str());
      ImGui::PopID();
    }
    ImGui::EndChild();
  }

  // 2. name and place
  ImGui::Spacing();
  ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.55f, 1), "2. Project");
  ImGui::SetNextItemWidth(-px(140));
  ImGui::InputText("Name", np_.name, sizeof np_.name);
  ImGui::SetNextItemWidth(-px(140));
  ImGui::InputText("Folder", np_.folder, sizeof np_.folder);
  ImGui::SameLine();
  if (ImGui::Button("Choose...")) {
    if (auto p = file_dialog(true)) {
      std::snprintf(np_.folder, sizeof np_.folder, "%s", core::to_utf8(p->parent_path()).c_str());
      std::snprintf(np_.name, sizeof np_.name, "%s", core::to_utf8(p->stem()).c_str());
    }
  }
  const fs::path target = core::project_path_for(core::from_utf8(np_.folder), np_.name);
  if (!target.empty()) ImGui::TextDisabled("Saved as %s", core::to_utf8(target).c_str());

  // 3. model
  ImGui::Spacing();
  ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.55f, 1), "3. Agent model");
  ImGui::SameLine();
  ImGui::TextDisabled("from %s", vlm_cfg_.base_url.c_str());
  std::vector<std::string> choices{vlm_cfg_.model};
  if (capabilities_)
    for (const auto& m : capabilities_->models)
      if (m != vlm_cfg_.model && agent::is_chat_model(m)) choices.push_back(m);
  for (const auto& m : choices) {
    if (ImGui::RadioButton(m.c_str(), m == np_.model)) std::snprintf(np_.model, sizeof np_.model, "%s", m.c_str());
  }
  ImGui::SetNextItemWidth(-px(140));
  ImGui::InputText("Other model", np_.model, sizeof np_.model);
  if (probing_) ImGui::TextDisabled("Checking the model and loading the list...");
  else if (capabilities_ && !capabilities_->online()) ImGui::TextColored(ImVec4(1, 0.4f, 0.3f, 1), "%s", capabilities_->summary().c_str());
  else ImGui::TextDisabled("The agent needs a model that reads images. The drawings are sent to this server.");

  // 4. go
  ImGui::Spacing();
  ImGui::Checkbox("Start building as soon as the project is created", &np_.build_now);
  if (!np_.error.empty()) ImGui::TextColored(ImVec4(1, 0.4f, 0.3f, 1), "%s", np_.error.c_str());
  ImGui::Separator();
  const bool ready = !np_.drawings.empty() && !target.empty() && np_.model[0] && !agent_busy_;
  ImGui::BeginDisabled(!ready);
  if (ImGui::Button(np_.build_now ? "Create project and build" : "Create project", ImVec2(px(220), 0))) create_new_project();
  ImGui::EndDisabled();
  if (!ready && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("%s", agent_busy_ ? "The agent is working on the current project: pause it first."
                            : np_.drawings.empty() ? "Add at least one PDF drawing."
                                                   : "Give the project a name and a model.");
  ImGui::SameLine();
  if (ImGui::Button("Cancel", ImVec2(px(100), 0))) np_.open = false;
  if (!np_.open) ImGui::CloseCurrentPopup();
  ImGui::EndPopup();
}

void StudioApp::create_new_project() {
  np_.error.clear();
  const fs::path target = core::project_path_for(core::from_utf8(np_.folder), np_.name);
  try {
    if (fs::exists(target)) {
      np_.error = "A project with this name already exists in that folder: choose another name (or File > Open... it).";
      return;
    }
    fs::create_directories(target.parent_path());
    new_project();
    if (std::string m = np_.model; m != vlm_cfg_.model) {
      vlm_cfg_.model = m;
      vlm_cfg_.served_model.clear();
      capabilities_.reset();
      log("Agent model for this session: " + m);
      if (probing_) reprobe_ = true;  // the running check is for the old model
      else probe_agent_async();
    } else if (!capabilities_ && !probing_) {
      probe_agent_async();
    }
    add_drawings(np_.drawings);
    save_project(target);
    post_chat("system", std::format("Created {} with {} drawing file(s).{}", core::to_utf8(target.filename()), np_.drawings.size(),
                                    np_.build_now ? " The build starts once the model check is done." : " Press Build model when ready."));
    build_on_start_ = np_.build_now;
    np_.open = false;
  } catch (const std::exception& ex) {
    np_.error = std::string("Could not create the project: ") + ex.what();
  }
}

}  // namespace mcc::ui
