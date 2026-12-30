#pragma once
// "Visual training" tab: a plan on the left, teaching on the right. The user boxes something and names it, or lets the
// agent guess and says whether it was right. Drawing only: model calls are made by the app, off the UI thread.
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "agent/visual_training.hpp"
#include "ui/drawing_viewer.hpp"

namespace mcc::ui {

struct TrainingState {
  DrawingViewer viewer;
  std::string sheet;                         // where `box` is
  std::optional<drawing::Rect> box;          // what is being taught
  std::string label;                         // the class picked for it
  char note[400] = "";
  std::optional<agent::VisualGuess> answer;  // the agent's guess about `box`
  bool correcting = false;                   // `answer` was wrong: it stays while a better box is drawn
  struct Found {
    agent::VisualGuess guess;
    std::string sheet;
    int verdict = 0;  // 0 open, 1 right, 2 wrong
  };
  std::vector<Found> found;
  std::string message;  // what just happened, or what the agent is doing
  bool error = false;
  // editing the list of classes
  char class_name[64] = "", class_description[400] = "";
  std::string browse;  // class whose examples are listed
  std::map<std::int64_t, unsigned> thumbs;  // example id -> GL texture
  // refreshed after each change
  bool stale = true;
  std::vector<agent::VisualClass> classes;
  std::vector<agent::VisualExample> examples;
  std::map<std::string, agent::VisualScore> scores;
  std::string tested;

  void release();  // GL textures; call with the context current
};

struct TrainingActions {
  std::string locked;  // why the agent cannot be asked now ("" = it can)
  std::string project;
  std::function<void(const std::string& picture)> ask;                              // -> state.answer
  std::function<void(const std::string& picture, const drawing::Rect& region)> find;  // -> state.found
  std::function<void()> test;                                                       // -> store.save_test
};

// Draws into the current window.
void draw_training_panel(mcp::DrawingContext& drawings, agent::VisualStore& store, TrainingState& state, const TrainingActions& actions);

}  // namespace mcc::ui
