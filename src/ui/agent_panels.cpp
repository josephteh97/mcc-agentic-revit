// Agent-facing parts of the studio: build jobs (start / pause / resume), chat Q&A, and the
// Chat, Progress and Uncertainties panels. All agent work runs on agent_thread_; it reaches the model
// thread only through the MCP dispatcher, and posts UI updates back the same way.
#include <imgui.h>

#include <chrono>
#include <format>
#include <map>

#include <spdlog/spdlog.h>

#include "agent/agent_loop.hpp"
#include "agent/job_runner.hpp"
#include "agent/prompts.hpp"
#include "core/utf8.hpp"
#include "ui/studio_app.hpp"

namespace mcc::ui {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {
constexpr const char* kChat = "Chat";
constexpr const char* kProgress = "Progress";
constexpr const char* kUncertain = "Uncertainties";
constexpr const char* kDrawings = "Drawings";

ImVec4 status_colour(const std::string& s) {
  if (s == "done") return {0.45f, 0.85f, 0.45f, 1};
  if (s == "running") return {0.35f, 0.75f, 1.0f, 1};
  if (s == "uncertain") return {1.0f, 0.65f, 0.25f, 1};
  if (s == "skipped") return {0.6f, 0.6f, 0.6f, 1};
  return {0.85f, 0.85f, 0.85f, 1};
}
}  // namespace

// ---------------- job store ----------------

void StudioApp::open_job_store() {
  if (agent_busy_) {
    log("The agent is working; the job store stays with the previous project file until it stops.");
    return;
  }
  {
    std::lock_guard lk(job_ctx_.mu);
    job_ctx_.store = nullptr;
    job_ctx_.job_id = job_ctx_.item_id = 0;
  }
  jobs_.reset();
  current_job_ = 0;
  items_cache_.clear();
  open_cache_.clear();
  if (!path_) return;
  try {
    jobs_ = std::make_unique<agent::JobStore>(*path_);
  } catch (const std::exception& ex) {
    log(std::string("could not open the job store: ") + ex.what());
    return;
  }
  {
    std::lock_guard lk(job_ctx_.mu);
    job_ctx_.store = jobs_.get();
  }
  if (auto j = jobs_->latest_job()) {
    current_job_ = j->id;
    {
      std::lock_guard lk(job_ctx_.mu);
      job_ctx_.job_id = j->id;
    }
    if (j->status != "done") {
      auto recovered = jobs_->recover_running(j->id);
      int left = jobs_->status_counts(j->id)["pending"];
      post_chat("system", std::format("Build job {} {} with {} work item(s) left. Press Resume in the Progress panel to continue.", j->id,
                                      recovered.empty() ? "is paused" : "was interrupted", left));
    }
  }
  refresh_agent_cache(true);
}

void StudioApp::refresh_agent_cache(bool force) {
  const double now = ImGui::GetCurrentContext() ? ImGui::GetTime() : 0.0;
  if (!force && cache_time_ >= 0 && now - cache_time_ < 0.5) return;
  cache_time_ = now;
  if (!jobs_) {
    items_cache_.clear();
    open_cache_.clear();
    return;
  }
  try {
    items_cache_ = current_job_ ? jobs_->items(current_job_) : std::vector<agent::WorkItem>{};
    open_cache_ = jobs_->uncertainties(std::nullopt, "open");
  } catch (const std::exception& ex) {
    spdlog::warn("job cache refresh: {}", ex.what());
  }
}

// ---------------- chat ----------------

void StudioApp::post_chat(const std::string& role, const std::string& text) {
  spdlog::info("chat [{}] {}", role, text);
  chat_.push_back({role, text});
  if (chat_.size() > 400) chat_.erase(chat_.begin(), chat_.begin() + 100);
  chat_scroll_ = true;
}

void StudioApp::post_chat_async(const std::string& role, const std::string& text) {
  try {
    dispatcher_.call_sync([&] {
      post_chat(role, text);
      return 0;
    });
  } catch (...) {  // shutting down
  }
}

void StudioApp::send_chat(const std::string& text) {
  if (text.find_first_not_of(" \t\r\n") == std::string::npos) return;
  post_chat("you", text);
  if (agent_busy_) {
    post_chat("system", "The agent is busy with a build job. Pause it first, or wait for it to finish.");
    return;
  }
  if (!capabilities_ || !capabilities_->online()) {
    post_chat("system", capabilities_ ? capabilities_->summary() : "The model has not been checked yet (Re-check model).");
    return;
  }
  if (agent_thread_.joinable()) agent_thread_.join();
  agent_busy_ = true;
  pause_ = false;
  const int max_steps = config_.get<int>("/agent/max_tool_steps_per_question"_json_pointer, 10);
  const double threshold = config_.get<double>("/agent/confidence_threshold"_json_pointer, 0.7);
  std::string project = path_ ? core::to_utf8(path_->stem()) : "untitled";
  agent_thread_ = std::thread([this, text, caps = *capabilities_, vlm = vlm_cfg_, max_steps, threshold, project] {
    try {
      agent::VlmClient client(vlm);
      agent::AgentLoop loop(*mcp_, client, caps.mode);
      json tools = loop.tools_for(agent::Purpose::Answer);
      if (qa_history_.empty()) {
        agent::PromptContext pc;
        pc.purpose = agent::Purpose::Answer;
        pc.mode = caps.mode;
        pc.project_name = project;
        pc.confidence_threshold = threshold;
        pc.mcp_tools = tools;
        pc.model_summary = mcp_->call_tool("get_model_summary", json::object()).value("structuredContent", json::object());
        pc.sheets = mcp_->call_tool("list_sheets", json::object()).value("structuredContent", json::object());
        qa_history_.push_back(agent::ChatMessage::system(agent::system_prompt(pc)));
      }
      // Keep the conversation bounded: drop the oldest turns, cutting only at a user question.
      if (qa_history_.size() > 60) {
        std::size_t cut = qa_history_.size() - 30;
        while (cut < qa_history_.size() && !(qa_history_[cut].role == "user" && qa_history_[cut].images_png.empty())) ++cut;
        if (cut < qa_history_.size()) qa_history_.erase(qa_history_.begin() + 1, qa_history_.begin() + cut);
      }
      qa_history_.push_back(agent::ChatMessage::user(text));
      agent::LoopEvents ev;
      ev.on_tool = [this](const agent::ToolCall& c, const json& res) {
        std::string args = c.arguments.dump();
        if (args.size() > 160) args = args.substr(0, 160) + "...";
        post_chat_async("tool", std::format("{} {}{}", c.name, args, res.value("isError", false) ? "  -> error" : ""));
      };
      agent::LoopResult r = loop.run(qa_history_, tools, max_steps, &pause_, ev);
      post_chat_async("agent", r.status == agent::LoopResult::Status::Answered ? r.text
                                                                             : std::format("({}) {}", agent::to_string(r.status), r.text));
    } catch (const agent::VlmError& ex) {
      post_chat_async("system", std::string("The model did not respond: ") + ex.what());
    } catch (const std::exception& ex) {
      post_chat_async("system", std::string("Question failed: ") + ex.what());
    }
    agent_busy_ = false;
  });
}

// ---------------- build jobs ----------------

void StudioApp::start_build(bool resume) {
  if (agent_busy_) return;
  if (drawings_.sheets.sheets().empty()) {
    post_chat("system", "Attach the drawings first (File > Add drawings...).");
    return;
  }
  if (doc_.in_step()) {
    post_chat("system", "A model step is open (from an MCP client). Commit or roll it back first.");
    return;
  }
  try {
    if (!path_) {
      auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
      fs::path p = config_.root / "data" / "projects" / std::format("untitled-{:%Y%m%d-%H%M%S}.mccbim", now);
      fs::create_directories(p.parent_path());
      save_project(p);
      post_chat("system", "Saved the project as " + core::to_utf8(p) + " so the build can resume after a crash.");
    } else {
      save_project(*path_);
    }
  } catch (const std::exception& ex) {
    post_chat("system", std::string("Could not save the project: ") + ex.what());
    return;
  }
  if (!jobs_) {
    post_chat("system", "The job store is not available.");
    return;
  }
  if (resume && !current_job_) resume = false;
  if (agent_thread_.joinable()) agent_thread_.join();
  agent_busy_ = true;
  pause_ = false;

  agent::CapabilityReport caps = capabilities_.value_or(agent::CapabilityReport{});
  caps.model = vlm_cfg_.model;
  if (!caps.online()) post_chat("system", "The model is offline: only the grid can be built; other work items will wait as questions.");
  agent::RunnerConfig cfg;
  cfg.max_steps_per_item = config_.get<int>("/agent/max_tool_steps_per_item"_json_pointer, 12);
  cfg.confidence_threshold = config_.get<double>("/agent/confidence_threshold"_json_pointer, 0.7);
  cfg.project_name = path_ ? core::to_utf8(path_->stem()) : "untitled";
  const std::int64_t job = resume ? current_job_ : 0;
  post_chat("system", resume ? std::format("Resuming build job {}...", job) : "Starting a build job: reading the sheets and planning the work...");

  agent_thread_ = std::thread([this, caps, cfg, job, vlm = vlm_cfg_]() mutable {
    std::int64_t job_id = job;
    try {
      agent::VlmClient client(vlm);
      agent::RunnerHooks h;
      h.log = [this](const std::string& m) {
        try {
          dispatcher_.call_sync([&] {
            log(m);
            return 0;
          });
        } catch (...) {
        }
      };
      h.checkpoint = [this] {
        try {
          dispatcher_.call_sync([&] {
            if (path_) save_project(*path_);
            return 0;
          });
        } catch (...) {
        }
      };
      h.item_changed = [this](const agent::WorkItem&) {
        try {
          dispatcher_.call_sync([&] {
            cache_time_ = -1;  // refresh the Progress panel now
            return 0;
          });
        } catch (...) {
        }
      };
      agent::JobRunner runner(*mcp_, job_ctx_, *jobs_, caps.online() ? &client : nullptr, caps, cfg, h);
      if (!job_id) {
        job_id = runner.start({});
        dispatcher_.call_sync([&] {
          current_job_ = job_id;
          cache_time_ = -1;
          return 0;
        });
      } else {
        runner.recover(job_id);
      }
      auto outcome = runner.run(job_id, pause_);
      std::string msg = outcome == agent::JobRunner::Outcome::Finished
                            ? agent::JobRunner::report_text(runner.report(job_id))
                        : outcome == agent::JobRunner::Outcome::Paused
                            ? "Build paused. Press Resume to continue."
                            : "The model stopped responding, so the build is paused (no work was lost). Check Ollama, then press Resume.";
      post_chat_async("agent", msg);
    } catch (const std::exception& ex) {
      post_chat_async("system", std::string("Build stopped: ") + ex.what());
    }
    agent_busy_ = false;
    try {
      dispatcher_.call_sync([&] {
        cache_time_ = -1;
        return 0;
      });
    } catch (...) {
    }
  });
}

// ---------------- panels ----------------

void StudioApp::draw_chat() {
  if (!ImGui::Begin(kChat)) {
    ImGui::End();
    return;
  }
  ImGui::TextDisabled("Model: %s", vlm_cfg_.model.c_str());
  if (probing_) {
    ImGui::TextColored(ImVec4(0.9f, 0.8f, 0.3f, 1), "Checking the model (text, image, tool calling)...");
  } else if (capabilities_) {
    const auto& c = *capabilities_;
    ImVec4 col = !c.online() ? ImVec4(1, 0.4f, 0.3f, 1) : (c.vision_ok && c.tools_ok ? ImVec4(0.5f, 0.9f, 0.5f, 1) : ImVec4(1, 0.75f, 0.3f, 1));
    ImGui::PushStyleColor(ImGuiCol_Text, col);
    ImGui::TextWrapped("%s", c.summary().c_str());
    ImGui::PopStyleColor();
  }
  ImGui::BeginDisabled(probing_ || agent_busy_);
  if (ImGui::SmallButton("Re-check model")) probe_agent_async();
  ImGui::SameLine();
  if (ImGui::SmallButton("New conversation")) {
    qa_history_.clear();
    post_chat("system", "Started a new conversation.");
  }
  ImGui::EndDisabled();
  if (agent_busy_) {
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.35f, 0.75f, 1, 1), "agent working...");
  }
  ImGui::Separator();

  const float input_h = ImGui::GetTextLineHeightWithSpacing() * 3.5f;
  ImGui::BeginChild("##chatlog", ImVec2(0, -input_h), ImGuiChildFlags_None);
  for (const auto& m : chat_) {
    if (m.role == "tool") {
      ImGui::TextColored(ImVec4(0.55f, 0.55f, 0.6f, 1), "  > %s", m.text.c_str());
      continue;
    }
    ImVec4 who = m.role == "you" ? ImVec4(0.55f, 0.8f, 1, 1) : m.role == "agent" ? ImVec4(0.5f, 0.9f, 0.55f, 1) : ImVec4(1, 0.75f, 0.3f, 1);
    ImGui::TextColored(who, "%s", m.role.c_str());
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(m.text.c_str());
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
  }
  if (chat_scroll_) {
    ImGui::SetScrollHereY(1.0f);
    chat_scroll_ = false;
  }
  ImGui::EndChild();

  bool send = ImGui::InputTextMultiline("##ask", chat_input_, sizeof chat_input_, ImVec2(-70, input_h - 8),
                                        ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CtrlEnterForNewLine);
  ImGui::SameLine();
  send = ImGui::Button("Send", ImVec2(60, input_h - 8)) || send;
  if (send) {
    std::string text = chat_input_;
    chat_input_[0] = 0;
    send_chat(text);
    ImGui::SetKeyboardFocusHere(-1);
  }
  ImGui::End();
}

void StudioApp::draw_progress() {
  if (!ImGui::Begin(kProgress)) {
    ImGui::End();
    return;
  }
  bool has_pending = false;
  for (const auto& w : items_cache_) has_pending = has_pending || w.status == "pending";
  ImGui::BeginDisabled(agent_busy_);
  if (ImGui::Button("Build model")) start_build(false);
  ImGui::SameLine();
  ImGui::BeginDisabled(!has_pending);
  if (ImGui::Button("Resume")) start_build(true);
  ImGui::EndDisabled();
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::BeginDisabled(!agent_busy_ || pause_);
  if (ImGui::Button("Pause")) {
    pause_ = true;
    post_chat("system", "Pausing after the current step...");
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  std::map<std::string, int> counts;
  for (const auto& w : items_cache_) counts[w.status]++;
  std::string summary = current_job_ ? std::format("Job {}:", current_job_) : "No build job yet.";
  for (const auto& [k, v] : counts) summary += std::format("  {} {}", v, k);
  ImGui::TextDisabled("%s", summary.c_str());
  if (!path_) ImGui::TextDisabled("(The project is saved automatically when a build starts, so it can resume after a crash.)");

  if (ImGui::BeginTable("##items", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV)) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 28);
    ImGui::TableSetupColumn("Work item", ImGuiTableColumnFlags_WidthStretch, 2.0f);
    ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, 80);
    ImGui::TableSetupColumn("Result", ImGuiTableColumnFlags_WidthStretch, 3.0f);
    ImGui::TableHeadersRow();
    for (const auto& w : items_cache_) {
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::Text("%d", w.seq);
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(w.title.c_str());
      ImGui::TableNextColumn();
      ImGui::TextColored(status_colour(w.status), "%s", w.status.c_str());
      ImGui::TableNextColumn();
      std::string res = w.result.value("summary", std::string{});
      ImGui::TextUnformatted(res.c_str());
    }
    ImGui::EndTable();
  }
  ImGui::End();
}

void StudioApp::draw_uncertainties() {
  if (!ImGui::Begin(kUncertain)) {
    ImGui::End();
    return;
  }
  if (open_cache_.empty()) {
    ImGui::TextDisabled("No open questions.");
  } else {
    ImGui::TextDisabled("%zu open question(s). Answering them in chat (learn-and-do) arrives with task group 9.", open_cache_.size());
  }
  for (const auto& u : open_cache_) {
    ImGui::PushID(int(u.id));
    ImGui::Separator();
    ImGui::TextColored(ImVec4(1, 0.75f, 0.3f, 1), "#%lld", static_cast<long long>(u.id));
    ImGui::SameLine();
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(u.question.c_str());
    if (!u.best_guess.empty()) ImGui::TextDisabled("best guess: %s", u.best_guess.c_str());
    ImGui::PopTextWrapPos();
    if (!u.element_ids.empty() && ImGui::SmallButton("Select element")) render_opts_.selected = u.element_ids[0].get<model::ElementId>();
    std::string sheet;
    for (const auto& e : u.evidence)
      if (e.is_object() && e.contains("sheet_id")) sheet = e["sheet_id"];
    if (!sheet.empty() && drawings_.sheets.find(sheet)) {
      if (!u.element_ids.empty()) ImGui::SameLine();
      if (ImGui::SmallButton("Show drawing")) {
        viewer_.show(sheet);
        ImGui::SetWindowFocus(kDrawings);
      }
    }
    ImGui::PopID();
  }
  ImGui::End();
}

}  // namespace mcc::ui
