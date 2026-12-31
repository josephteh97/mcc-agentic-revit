// Agent-facing parts of the studio: build jobs (start / pause / resume), chat Q&A, and the
// Chat, Progress and Uncertainties panels. All agent work runs on agent_thread_; it reaches the model
// thread only through the MCP dispatcher, and posts UI updates back the same way.
#include <imgui.h>

#include <utility>
#include <algorithm>
#include <chrono>
#include <format>
#include <map>

#include <spdlog/spdlog.h>

#include "agent/agent_loop.hpp"
#include "agent/context.hpp"
#include "agent/draft_edits.hpp"
#include "agent/grid_request.hpp"
#include "agent/job_runner.hpp"
#include "agent/missing_drawings.hpp"
#include "agent/questions.hpp"
#include "model/properties.hpp"
#include "agent/prompts.hpp"
#include "core/utf8.hpp"
#include "ui/studio_app.hpp"
#include "ui/texture.hpp"
#include "ui/theme.hpp"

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
  pending_proposal_.reset();
  revising_ = false;
  {
    std::lock_guard lk(mem_ctx_.mu);
    mem_ctx_.project = project_name();
  }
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
    // Checked, changed or deleted by the user: the question about it is answered. Not while the agent is still building.
    if (!agent_busy_ && agent::close_settled(*jobs_, open_cache_, [this](std::int64_t id) {
          const auto* e = doc_.find(static_cast<model::ElementId>(id));
          return e && e->provenance.status == model::Status::Unverified;
        }))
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

// "delete grid line RDG": a card to confirm, with or without a screenshot attached (grid lines are not in its element ids).
bool StudioApp::ask_to_delete_grids(const std::string& text) {
  const agent::GridDeleteRequest r = agent::grid_delete_request(doc_, text, selection());
  if (!r.asked) return false;
  post_chat("you", text);
  for (auto& c : composing_) free_texture(c.tex);
  composing_.clear();
  marking_ = -1;
  if (agent_busy_) {
    post_chat("system", "The agent is working: press Pause in the Progress panel, then ask again.");
    return true;
  }
  if (!r.unknown.empty() || r.ids.empty()) {
    std::string names;
    for (const auto& u : r.unknown) names += (names.empty() ? "" : ", ") + u;
    post_chat("agent", names.empty() ? "There is no such grid line in the model, or none is selected." : "There is no grid line called " + names + ". Nothing was deleted.");
    return true;
  }
  agent::EditProposal p;
  p.user_text = text;
  p.elements = r.ids;
  p.source = "rule";
  p.summary = std::format("Delete {} grid line{}. Columns, beams, walls and slabs stay.", r.ids.size(), r.ids.size() == 1 ? "" : "s");
  for (const auto id : r.ids) p.ops.push_back({"delete", id, json(), json(), "grid line " + std::get<model::Grid>(doc_.find(id)->data).label});
  select(r.ids);  // shown in the 3D view while the user decides
  pending_edit_ = p;
  pending_edit_attachment_ = 0;
  post_chat("edit", p.render());
  return true;
}

void StudioApp::send_chat(const std::string& text) {
  if (ask_to_delete_grids(text)) return;
  if (!composing_.empty()) {  // a screenshot is attached: the screenshot-guided edit path
    send_screenshot_message(text);
    return;
  }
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
  std::string project = project_name();
  // Teaching: a correction, an answer, a definition, or a region pointed at -> a summary to confirm.
  const bool revise = revising_ && pending_proposal_.has_value();
  const bool maybe_teaching = revise || agent::looks_like_teaching(text, !open_cache_.empty());
  std::optional<agent::TeachingProposal> previous = revise ? pending_proposal_ : std::nullopt;
  std::vector<agent::Uncertainty> open = open_cache_;
  std::string recent;
  for (std::size_t i = chat_.size() > 8 ? chat_.size() - 8 : 0; i < chat_.size(); ++i)
    if (chat_[i].role == "you" || chat_[i].role == "agent") recent += chat_[i].role + ": " + chat_[i].text.substr(0, 400) + "\n";
  revising_ = false;
  std::string chat_note = std::exchange(chat_note_, "");
  if (pending_edit_ && !pending_edit_->calls.empty()) chat_note = "The change you prepared is not applied yet. Anything you prepare now replaces it: prepare it again as well if it is still wanted.";
  agent_thread_ = std::thread([this, text, compact_at = compact_threshold(), caps = *capabilities_, vlm = vlm_cfg_, max_steps, threshold,
                               project, maybe_teaching, previous, open, recent, chat_note = std::move(chat_note)] {
    try {
      agent::VlmClient client(vlm);
      if (maybe_teaching) {
        agent::TeachingProposal p = agent::propose_teaching(client, text, open, recent, previous ? &*previous : nullptr);
        if (p.teaching) {
          std::string card = p.render();
          try {
            dispatcher_.call_sync([&] {
              pending_proposal_ = p;
              post_chat("proposal", card);
              return 0;
            });
          } catch (...) {
          }
          agent_busy_ = false;
          return;
        }
        if (previous) {  // a correction that no longer reads as teaching: keep the earlier draft on offer
          post_chat_async("system", "I could not turn that into a revised summary. The earlier draft is still waiting: Confirm, Edit or Reject.");
          agent_busy_ = false;
          return;
        }
      }
      agent::AgentLoop loop(*mcp_, client, caps.mode);
      json tools = loop.tools_for(agent::Purpose::Answer, true);
      // Changes are tried on a copy; the user gets a card.
      const auto draft = dispatcher_.call_sync([&] { return std::make_shared<agent::DraftEdits>(doc_, threshold); });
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
      if (compact_at > 0 && chat_context_ >= compact_at) {
        try {
          agent::compact_history(client, qa_history_);
          chat_context_ = 0;
          post_chat_async("system", "The context was getting full, so older messages were summarised.");
        } catch (const std::exception& ex) {
          post_chat_async("system", std::string("Could not summarise the conversation (it goes on in full): ") + ex.what());
        }
      }
      // No token counts from the server: keep the conversation bounded by dropping the oldest turns, cutting
      // only at a user question.
      if (chat_context_ == 0 && qa_history_.size() > 60) {
        std::size_t cut = qa_history_.size() - 30;
        while (cut < qa_history_.size() && !(qa_history_[cut].role == "user" && qa_history_[cut].images_png.empty())) ++cut;
        if (cut < qa_history_.size()) qa_history_.erase(qa_history_.begin() + 1, qa_history_.begin() + cut);
      }
      std::string question = chat_note.empty() ? text : text + "\n\n(" + chat_note + ")";
      if (memory_) {  // what the user has taught that bears on this question
        agent::MemoryContext mc = agent::memory_context(*memory_, project, text, {}, [this](const std::string& t) { return embed_text(t); });
        if (!mc.lines.empty()) {
          question += "\n\n(Relevant things the user taught you:";
          for (const auto& l : mc.lines) question += "\n- " + l;
          question += ")";
          memory_->note_used(mc.lesson_ids, mc.entry_ids);
        }
      }
      qa_history_.push_back(agent::ChatMessage::user(question));
      agent::LoopEvents ev;
      ev.on_context = [this](int tokens) { chat_context_ = tokens; };
      ev.run_instead = [&draft](const agent::ToolCall& c) { return draft->call(c); };
      ev.made_progress = [&draft, seen = std::size_t(0)]() mutable { return std::exchange(seen, draft->changes()) != draft->changes(); };
      ev.max_total_rounds = 3 * max_steps;
      ev.compact_at = compact_at;
      ev.keep_message = qa_history_.size() - 1;
      ev.on_tool = [this](const agent::ToolCall& c, const json& res) {
        std::string args = c.arguments.dump();
        if (args.size() > 160) args = args.substr(0, 160) + "...";
        post_chat_async("tool", std::format("{} {}{}", c.name, args, res.value("isError", false) ? "  -> error" : ""));
      };
      agent::LoopResult r = loop.run(qa_history_, tools, max_steps, &pause_, ev);
      post_chat_async("agent", r.status == agent::LoopResult::Status::Answered ? r.text
                                                                             : std::format("({}) {}", agent::to_string(r.status), r.text));
      if (r.status != agent::LoopResult::Status::Answered && draft->changed())
        post_chat_async("system", "The change was not finished, so nothing was changed in the model. Ask for a smaller part of it.");
      else if (draft->changed())
        dispatcher_.call_sync([&] {
          agent::EditProposal p = draft->proposal(text);
          if (p.empty()) return 0;
          select(p.elements);  // shown in the 3D view while the user decides
          pending_edit_ = p;
          pending_edit_attachment_ = 0;
          post_chat("edit", p.render());
          return 0;
        });
    } catch (const agent::VlmError& ex) {
      post_chat_async("system", std::string("The model did not respond: ") + ex.what());
    } catch (const std::exception& ex) {
      post_chat_async("system", std::string("Question failed: ") + ex.what());
    }
    agent_busy_ = false;
  });
}

// ---------------- learn-and-do ----------------

std::string StudioApp::project_name() const { return path_ ? core::to_utf8(path_->stem()) : "untitled"; }

std::vector<float> StudioApp::embed_text(const std::string& text) {
  if (embed_disabled_) return {};
  const std::string model = config_.get<std::string>("/memory/embedding_model"_json_pointer, "bge-m3");
  if (model.empty()) return {};
  try {
    auto v = agent::VlmClient(vlm_cfg_).embed({text}, model);
    return v.empty() ? std::vector<float>{} : v[0];
  } catch (const std::exception& ex) {
    embed_disabled_ = true;  // don't retry a missing model on every lookup
    spdlog::warn("embeddings disabled for this session ({}): memory search falls back to word matching", ex.what());
    return {};
  }
}

void StudioApp::confirm_proposal() {
  if (!pending_proposal_ || agent_busy_) return;
  if (!memory_) {
    post_chat("system", "Memory is not available, so nothing could be saved.");
    return;
  }
  agent::TeachingProposal p = *pending_proposal_;
  pending_proposal_.reset();
  revising_ = false;
  post_chat("system", "Saving what you taught and applying it...");
  if (agent_thread_.joinable()) agent_thread_.join();
  agent_busy_ = true;
  pause_ = false;
  agent::CapabilityReport caps = capabilities_.value_or(agent::CapabilityReport{});
  const double threshold = config_.get<double>("/agent/confidence_threshold"_json_pointer, 0.7);
  agent_thread_ = std::thread([this, p, caps, threshold, vlm = vlm_cfg_, project = project_name(), job = current_job_] {
    try {
      agent::VlmClient client(vlm);
      agent::ConfirmContext ctx;
      ctx.memory = memory_.get();
      ctx.jobs = jobs_.get();
      ctx.job_id = job;
      ctx.server = mcp_.get();
      ctx.drawings = &drawings_;
      ctx.client = caps.online() ? &client : nullptr;
      ctx.caps = caps;
      ctx.project = project;
      ctx.confidence_threshold = threshold;
      ctx.embed = [this](const std::string& t) { return embed_text(t); };
      ctx.log = [this](const std::string& m) {
        try {
          dispatcher_.call_sync([&] {
            log(m);
            return 0;
          });
        } catch (...) {
        }
      };
      agent::ConfirmResult r = agent::confirm_teaching(p, ctx);
      post_chat_async("agent", r.text());
    } catch (const std::exception& ex) {
      post_chat_async("system", std::string("Saving the lesson failed: ") + ex.what());
    }
    agent_busy_ = false;
    try {
      dispatcher_.call_sync([&] {
        cache_time_ = memory_cache_time_ = -1;
        if (path_) save_project(*path_);  // the model may have changed
        return 0;
      });
    } catch (...) {
    }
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
  cfg.max_tokens_per_turn = config_.get<int>("/agent/max_tokens_per_turn"_json_pointer, 1024);
  cfg.compact_at = compact_threshold();
  build_context_ = 0;
  cfg.assumed_storey_height_mm = config_.get<double>("/agent/assumed_storey_height_mm"_json_pointer, 4000.0);
  cfg.confidence_threshold = config_.get<double>("/agent/confidence_threshold"_json_pointer, 0.7);
  cfg.project_name = project_name();
  cfg.memory = memory_.get();
  cfg.visual = visual_.get();
  cfg.embed = [this](const std::string& t) { return embed_text(t); };
  const std::int64_t job = resume ? current_job_ : 0;
  post_chat("system", resume ? std::format("Resuming build job {}...", job) : "Starting a build job: reading the sheets and planning the work...");

  agent_thread_ = std::thread([this, caps, cfg, job, vlm = vlm_cfg_]() mutable {
    std::int64_t job_id = job;
    try {
      agent::VlmClient client(vlm);
      agent::RunnerHooks h;
      h.on_context = [this](int tokens) { build_context_ = tokens; };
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
        int wanted = 0;
        for (const auto& u : jobs_->uncertainties(job_id, "open")) wanted += u.kind == agent::kDrawingKind;
        if (wanted)
          post_chat_async("agent", std::format("{} drawing(s) are referred to but not loaded. See Uncertainties and press \"Add drawing...\" there. I build "
                                               "everything else meanwhile, and leave out what only those drawings define.", wanted));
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
                            : "The model stopped responding, so the build is paused (no work was lost). Check the log, your connection and the API key, then press Resume.";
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

int StudioApp::context_window() const {
  return agent::context_window_for(config_.raw.value("agent", json::object()).value("context_window", json()), vlm_cfg_.model, vlm_cfg_.num_ctx);
}

int StudioApp::compact_threshold() const {
  return int(context_window() * std::clamp(config_.get<double>("/agent/compact_at"_json_pointer, 0.7), 0.0, 0.95));
}

// A bar with the tokens in use: green, then amber near the automatic compaction, then red.
void StudioApp::draw_context_meter(int used, const char* what) {
  const int window = context_window();
  const int limit = compact_threshold();
  auto k = [](int n) { return n < 1000 ? std::to_string(n) : std::format("{:.1f}k", n / 1000.0); };
  std::string label = used <= 0      ? std::format("{}: after the next reply", what)
                      : window <= 0 ? std::format("{}: {} tokens", what, k(used))
                                    : std::format("{}: {} / {} ({:.0f}%)", what, k(used), k(window), 100.0 * used / window);
  const float part = window > 0 ? std::clamp(float(used) / float(window), 0.0f, 1.0f) : 0.0f;
  const ImVec4 col = limit > 0 && used >= limit         ? ImVec4(0.75f, 0.25f, 0.2f, 1)
                     : limit > 0 && used >= limit * 0.8 ? ImVec4(0.7f, 0.5f, 0.15f, 1)
                                                        : ImVec4(0.2f, 0.5f, 0.3f, 1);
  ImGui::PushStyleColor(ImGuiCol_PlotHistogram, col);
  ImGui::ProgressBar(part, ImVec2(std::max(px(60), ImGui::GetContentRegionAvail().x - button_width("Compact") - ImGui::GetStyle().ItemSpacing.x), 0), label.c_str());
  ImGui::PopStyleColor();
  if (ImGui::IsItemHovered() && limit > 0)
    ImGui::SetTooltip("Older messages are summarised automatically from %s tokens on.", k(limit).c_str());
}

void StudioApp::compact_chat() {
  if (agent_busy_) return;
  if (agent_thread_.joinable()) agent_thread_.join();
  agent_busy_ = true;
  agent_thread_ = std::thread([this, vlm = vlm_cfg_] {
    try {
      agent::compact_history(agent::VlmClient(vlm), qa_history_);
      chat_context_ = 0;
      post_chat_async("system", "Conversation compacted: the model now works from a summary.");
    } catch (const std::exception& ex) {
      post_chat_async("system", std::string("Could not compact the conversation (nothing was changed): ") + ex.what());
    }
    agent_busy_ = false;
  });
}

void StudioApp::draw_chat() {
  if (!ImGui::Begin(kChat)) {
    ImGui::End();
    return;
  }
  if (probing_) {
    ImGui::TextColored(ImVec4(0.9f, 0.8f, 0.3f, 1), "Checking the model (text, image, tool calling)...");
  } else if (capabilities_) {
    const auto& c = *capabilities_;
    ImVec4 col = !c.online() ? ImVec4(1, 0.4f, 0.3f, 1) : (c.vision_ok && c.tools_ok ? ImVec4(0.5f, 0.9f, 0.5f, 1) : ImVec4(1, 0.75f, 0.3f, 1));
    ImGui::PushStyleColor(ImGuiCol_Text, col);
    ImGui::TextWrapped("%s", c.summary().c_str());
    ImGui::PopStyleColor();
  } else {
    ImGui::TextWrapped("Model: %s", vlm_cfg_.model.c_str());
  }
  ImGui::BeginDisabled(probing_ || agent_busy_);
  if (ImGui::SmallButton("Re-check model")) probe_agent_async();
  flow_line("New conversation");
  if (ImGui::SmallButton("New conversation")) {
    qa_history_.clear();
    chat_context_ = 0;
    post_chat("system", "Started a new conversation.");
  }
  ImGui::EndDisabled();
  if (agent_busy_) {
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.35f, 0.75f, 1, 1), "agent working...");
  }
  draw_context_meter(chat_context_, "Context");
  ImGui::SameLine();
  // agent_busy_ is checked first: while it is set, the worker owns qa_history_
  ImGui::BeginDisabled(agent_busy_ || probing_ || !capabilities_ || !capabilities_->online() || qa_history_.size() < 4);
  if (ImGui::SmallButton("Compact")) compact_chat();
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("Replace the conversation the model sees by a summary. The chat on screen stays.");
  ImGui::Separator();

  const float input_h = ImGui::GetTextLineHeightWithSpacing() * 3.5f;
  const float bar_h = composing_.empty() ? ImGui::GetFrameHeightWithSpacing() : px(56) + ImGui::GetFrameHeightWithSpacing() + px(12);
  ImGui::BeginChild("##chatlog", ImVec2(0, std::max(px(60), ImGui::GetContentRegionAvail().y - input_h - bar_h)), ImGuiChildFlags_None);
  for (std::size_t i = 0; i < chat_.size(); ++i) {
    const auto& m = chat_[i];
    if (m.role == "tool") {
      ImGui::TextColored(ImVec4(0.55f, 0.55f, 0.6f, 1), "  > %s", m.text.c_str());
      continue;
    }
    if (m.role == "edit" || m.role == "identify") {
      // screenshot-guided edit: nothing changes until Apply; only the newest card of its kind has buttons
      const bool edit = m.role == "edit";
      ImGui::PushStyleColor(ImGuiCol_ChildBg, edit ? ImVec4(0.30f, 0.20f, 0.12f, 1) : ImVec4(0.28f, 0.14f, 0.26f, 1));
      ImGui::BeginChild(ImGui::GetID((void*)(std::intptr_t)i), ImVec2(0, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_Borders);
      ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.55f, 1), edit ? "agent - proposed edit (nothing changes until you press Apply)" : "agent - is this what you meant?");
      ImGui::PushTextWrapPos(0);
      ImGui::TextUnformatted(m.text.c_str());
      ImGui::PopTextWrapPos();
      bool is_latest = true;
      for (std::size_t k = i + 1; k < chat_.size(); ++k) is_latest = is_latest && chat_[k].role != m.role;
      if (is_latest && (edit ? pending_edit_.has_value() : pending_identify_.has_value())) {
        ImGui::BeginDisabled(agent_busy_);
        if (edit) {
          if (ImGui::Button("Apply")) apply_pending_edit();
          ImGui::SameLine();
          if (ImGui::Button("Cancel")) cancel_pending_edit();
        } else {
          if (ImGui::Button("Yes")) confirm_identified(true);
          ImGui::SameLine();
          if (ImGui::Button("No")) confirm_identified(false);
        }
        ImGui::EndDisabled();
      }
      ImGui::EndChild();
      ImGui::PopStyleColor();
      ImGui::Spacing();
      continue;
    }
    if (m.role == "proposal") {
      // the agent's teaching summary: nothing is saved until the user confirms; only the newest card has buttons
      ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.17f, 0.22f, 0.30f, 1));
      ImGui::BeginChild(ImGui::GetID((void*)(std::intptr_t)i), ImVec2(0, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_Borders);
      ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.55f, 1), "agent - teaching summary");
      ImGui::PushTextWrapPos(0);
      ImGui::TextUnformatted(m.text.c_str());
      ImGui::PopTextWrapPos();
      bool is_latest = true;
      for (std::size_t k = i + 1; k < chat_.size(); ++k) is_latest = is_latest && chat_[k].role != "proposal";
      if (pending_proposal_ && is_latest) {
        ImGui::BeginDisabled(agent_busy_);
        if (ImGui::Button("Confirm and save")) confirm_proposal();
        ImGui::SameLine();
        if (ImGui::Button(revising_ ? "Editing..." : "Edit")) {
          revising_ = true;
          post_chat("system", "Tell me what to change in the summary, then Send.");
        }
        ImGui::SameLine();
        if (ImGui::Button("Reject")) {
          pending_proposal_.reset();
          revising_ = false;
          post_chat("system", "Discarded: nothing was saved.");
        }
        ImGui::EndDisabled();
      }
      ImGui::EndChild();
      ImGui::PopStyleColor();
      ImGui::Spacing();
      continue;
    }
    ImVec4 who = m.role == "you" ? ImVec4(0.55f, 0.8f, 1, 1) : m.role == "agent" ? ImVec4(0.5f, 0.9f, 0.55f, 1) : ImVec4(1, 0.75f, 0.3f, 1);
    ImGui::TextColored(who, "%s", m.role.c_str());
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(m.text.c_str());
    ImGui::PopTextWrapPos();
    if (m.role == "you") {  // [screenshot #N] -> a button that opens it
      for (std::size_t at = m.text.find("[screenshot #"); at != std::string::npos; at = m.text.find("[screenshot #", at + 1)) {
        long long id = std::atoll(m.text.c_str() + at + 13);
        if (id <= 0) continue;
        ImGui::PushID(int(i * 16 + at));
        if (ImGui::SmallButton(std::format("Open screenshot #{}", id).c_str())) view_attachment(id);
        ImGui::PopID();
        ImGui::SameLine();
      }
      ImGui::NewLine();
    }
    ImGui::Spacing();
  }
  if (chat_scroll_) {
    ImGui::SetScrollHereY(1.0f);
    chat_scroll_ = false;
  }
  ImGui::EndChild();

  draw_attachments_bar();
  const float send_w = px(56);
  bool send = ImGui::InputTextMultiline("##ask", chat_input_, sizeof chat_input_, ImVec2(-(send_w + ImGui::GetStyle().ItemSpacing.x), input_h - 8),
                                        ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CtrlEnterForNewLine);
  if (ImGui::IsItemActive() && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false)) paste_image();
  ImGui::SameLine();
  send = ImGui::Button("Send", ImVec2(send_w, input_h - 8)) || send;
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
  if (agent_busy_ && build_context_ > 0) draw_context_meter(build_context_, "Context, this item");
  if (!path_) ImGui::TextDisabled("(The project is saved automatically when a build starts, so it can resume after a crash.)");

  if (ImGui::BeginTable("##items", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV)) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, px(28));
    ImGui::TableSetupColumn("Work item", ImGuiTableColumnFlags_WidthStretch, 2.0f);
    ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, px(80));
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
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%zu open question(s). Answer one and the agent learns from it (you confirm what it learned).", open_cache_.size());
    ImGui::PopStyleColor();
    ImGui::BeginDisabled(agent_busy_);
    if (ImGui::SmallButton("Dismiss all...")) ImGui::OpenPopup("Dismiss all questions");
    ImGui::EndDisabled();
    if (ImGui::BeginPopupModal("Dismiss all questions", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
      ImGui::Text("Dismiss all %zu open questions?", open_cache_.size());
      ImGui::TextDisabled("The model does not change. Unverified elements stay orange.");
      if (ImGui::Button("Dismiss all") && jobs_) {
        for (const auto& u : open_cache_) jobs_->resolve_uncertainty(u.id, "dismissed");
        log(std::format("{} question(s) dismissed", open_cache_.size()));
        cache_time_ = -1;
        ImGui::CloseCurrentPopup();
      }
      ImGui::SameLine();
      if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
      ImGui::EndPopup();
    }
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
    if (!u.element_ids.empty() && ImGui::SmallButton(u.element_ids.size() == 1 ? "Select element" : "Select elements")) {
      std::vector<model::ElementId> ids;
      for (const auto& id : u.element_ids)
        if (id.is_number_integer()) ids.push_back(id.get<model::ElementId>());
      select(ids);
    }
    if (u.kind == agent::kReviewKind) {
      flow_line("They are right");
      ImGui::BeginDisabled(agent_busy_);
      if (ImGui::SmallButton("They are right")) {
        std::vector<model::ElementId> ids;
        for (const auto& id : u.element_ids)
          if (const auto* e = id.is_number_integer() ? doc_.find(id.get<model::ElementId>()) : nullptr; e && e->provenance.status == model::Status::Unverified) ids.push_back(e->id);
        try {
          model::set_property(doc_, ids, "status", "Verified");
          dirty_ = true;
          log(std::format("{} element(s) marked Verified. Ctrl+Z takes it back.", ids.size()));
        } catch (const std::exception& ex) {
          post_chat("system", std::string("Could not mark them: ") + ex.what());
        }
      }
      ImGui::EndDisabled();
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("You checked them against the drawing: mark all of them Verified");
    }
    const bool wants_drawing = u.kind == agent::kDrawingKind;
    if (wants_drawing) {
      ImGui::BeginDisabled(agent_busy_);
      if (ImGui::SmallButton("Add drawing...")) add_drawings(pdf_dialog());
      ImGui::EndDisabled();
      if (agent_busy_ && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Press Pause in the Progress panel first.");
    }
    std::string sheet;
    for (const auto& e : u.evidence)
      if (e.is_object() && e.contains("sheet_id")) sheet = e["sheet_id"];
    if (!sheet.empty() && drawings_.sheets.find(sheet)) {
      if (!u.element_ids.empty() || wants_drawing) flow_line("Show drawing");
      if (ImGui::SmallButton("Show drawing")) {
        viewer_.show(sheet);
        ImGui::SetWindowFocus(kDrawings);
      }
    }
    if (!u.element_ids.empty() || wants_drawing || (!sheet.empty() && drawings_.sheets.find(sheet))) flow_line("Answer");
    ImGui::BeginDisabled(agent_busy_);
    if (ImGui::SmallButton(answering_id_ == u.id ? "Answering..." : "Answer")) {
      answering_id_ = u.id;
      answer_buf_[0] = 0;
    }
    flow_line("Can't answer");
    if (ImGui::SmallButton("Can't answer")) cannot_answer(u);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("The drawings and you don't have it: keep the agent's best guess, marked Assumed (purple)");
    flow_line("Dismiss");
    if (ImGui::SmallButton("Dismiss") && jobs_) {
      jobs_->resolve_uncertainty(u.id, "dismissed");
      cache_time_ = -1;
      log(std::format("Question #{} dismissed", u.id));
    }
    ImGui::EndDisabled();
    if (answering_id_ == u.id) {
      ImGui::SetNextItemWidth(-px(70));
      bool go = ImGui::InputTextWithHint("##answer", "your answer...", answer_buf_, sizeof answer_buf_, ImGuiInputTextFlags_EnterReturnsTrue);
      ImGui::SameLine();
      go = ImGui::Button("Send") || go;
      if (go && answer_buf_[0] && agent::is_cannot_answer(answer_buf_)) {
        cannot_answer(u);
        answering_id_ = 0;
        answer_buf_[0] = 0;
      } else if (go && answer_buf_[0]) {
        // Routed through chat: the agent summarises what it learned and the user confirms before anything is saved.
        send_chat(std::format("Answer to question #{} (\"{}\"): {}", u.id, u.question, answer_buf_));
        answering_id_ = 0;
        answer_buf_[0] = 0;
        ImGui::SetWindowFocus(kChat);
      }
    }
    ImGui::PopID();
  }
  ImGui::End();
}

// Incomplete drawings (D14): the user cannot answer, so the best guess stays, marked Assumed (purple).
void StudioApp::cannot_answer(const agent::Uncertainty& u) {
  if (!jobs_ || agent_busy_) return;
  int marked = 0;
  try {
    marked = agent::mark_assumed(*mcp_, u.element_ids, std::format("assume-{}", u.id));
  } catch (const std::exception& ex) {
    post_chat("system", std::format("Could not mark the guess for question #{} as assumed: {}", u.id, ex.what()));
    return;
  }
  jobs_->resolve_uncertainty(u.id, "unanswerable", "the user could not answer; best guess kept as Assumed");
  cache_time_ = -1;
  if (marked) dirty_ = true;
  post_chat("system", marked ? std::format("Question #{}: keeping the best guess{} for {} element(s), marked Assumed (purple). "
                                           "You can still correct it later in chat.",
                                           u.id, u.best_guess.empty() ? "" : " (" + u.best_guess + ")", marked)
                             : std::format("Question #{} closed as unanswerable; nothing was built for it, so nothing is assumed.", u.id));
}

}  // namespace mcc::ui
