// The Visual training tab's side of the app: asks the model off the UI thread and brings the answers back.
#include <imgui.h>

#include <algorithm>
#include <format>
#include <map>

#include "ui/studio_app.hpp"

namespace mcc::ui {

void StudioApp::train_async(const std::string& doing, std::function<std::function<void()>(const agent::VlmClient&)> work) {
  if (agent_busy_) return;
  if (agent_thread_.joinable()) agent_thread_.join();
  agent_busy_ = true;
  pause_ = false;
  training_.message = doing;
  training_.error = false;
  agent_thread_ = std::thread([this, work = std::move(work), vlm = vlm_cfg_] {
    std::function<void()> then;
    try {
      then = work(agent::VlmClient(vlm));
    } catch (const std::exception& ex) {
      then = [this, why = std::string(ex.what())] {
        training_.message = "The model did not answer: " + why;
        training_.error = true;
      };
    }
    try {
      dispatcher_.call_sync([&] {
        then();
        return 0;
      });
    } catch (...) {  // shutting down
    }
    agent_busy_ = false;
  });
}

void StudioApp::draw_training() {
  if (!visual_) {
    ImGui::TextDisabled("The memory folder is not available, so nothing can be learned.");
    return;
  }
  TrainingActions act;
  act.project = project_name();
  act.locked = agent_busy_                                       ? "The agent is working. Pause it or wait."
               : !capabilities_ || !capabilities_->online()     ? "The model is offline or not checked yet."
               : !capabilities_->vision_ok                       ? "This model cannot see pictures. Choose a vision model."
                                                                 : "";
  act.ask = [this](const std::string& picture) {
    training_.answer.reset();
    training_.correcting = false;
    train_async("The agent is looking at it...", [this, picture, asked = training_.box](const agent::VlmClient& client) -> std::function<void()> {
      const auto guess = agent::identify(client, visual_->classes(), agent::example_sheet(*visual_), picture);
      return [this, guess, asked] {
        training_.message.clear();
        if (training_.box == asked) training_.answer = guess;  // the user may have drawn another box meanwhile
      };
    });
  };
  act.find = [this](const std::string& picture, const drawing::Rect& region) {
    train_async("The agent is looking for elements in this view...", [this, picture, region, sheet = training_.viewer.current()](const agent::VlmClient& client) -> std::function<void()> {
      const auto found = agent::find_elements(client, visual_->classes(), agent::example_sheet(*visual_), picture, region);
      return [this, found, sheet] {
        training_.found.clear();
        for (const auto& g : found) training_.found.push_back({g, sheet});
        training_.message = found.empty() ? "It found nothing here. Zoom in, or teach a few examples first." : std::format("It found {}. Say which are right.", found.size());
      };
    });
  };
  act.test = [this] {
    // up to 12, taken in turn from every class, newest first
    std::vector<agent::VisualExample> chosen;
    std::map<std::string, std::vector<agent::VisualExample>> by_class;
    for (const auto& e : visual_->examples()) by_class[e.label].push_back(e);
    for (std::size_t round = 0; chosen.size() < 12 && round < 12; ++round)
      for (const auto& [_, list] : by_class)
        if (round < list.size() && chosen.size() < 12) chosen.push_back(list[round]);
    train_async(std::format("Testing on {} examples...", chosen.size()), [this, chosen](const agent::VlmClient& client) -> std::function<void()> {
      std::map<std::string, agent::VisualScore> scores;
      int right = 0, total = 0;
      for (const auto& e : chosen) {
        if (pause_) break;
        const std::string picture = visual_->image_png(e);
        if (picture.empty()) continue;
        const bool ok = agent::identify(client, visual_->classes(), agent::example_sheet(*visual_, e.id), picture).label == e.label;
        auto& s = scores[e.label];
        ++s.total, ++total;
        if (ok) ++s.right, ++right;
        dispatcher_.call_sync([&] {
          training_.message = std::format("Testing: {} of {} done, {} right", total, chosen.size(), right);
          return 0;
        });
      }
      return [this, scores, right, total] {
        if (total) visual_->save_test(scores);
        training_.stale = true;
        training_.message = std::format("Test finished: {} of {} right. Teach more examples of what it got wrong.", right, total);
      };
    });
  };
  draw_training_panel(drawings_, *visual_, training_, act);
}

}  // namespace mcc::ui
