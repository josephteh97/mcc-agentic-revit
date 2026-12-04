// "Memory" panel: what the agent has learned from the user — lessons, the visual dictionary (with the
// example crops) and the teaching summaries. Browse, search, enable/disable, edit, delete.
#include <glad/glad.h>
#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <format>

#include "drawing/image.hpp"
#include "ui/studio_app.hpp"

namespace mcc::ui {

namespace {
constexpr const char* kMemory = "Memory";

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return s;
}

bool matches(const std::string& filter, std::initializer_list<const std::string*> fields) {
  if (filter.empty()) return true;
  const std::string f = lower(filter);
  for (const auto* s : fields)
    if (lower(*s).find(f) != std::string::npos) return true;
  return false;
}
}  // namespace

void StudioApp::release_memory_thumbs() {
  for (auto& [_, tex] : memory_thumbs_)
    if (tex) glDeleteTextures(1, &tex);
  memory_thumbs_.clear();
}

void StudioApp::draw_memory() {
  if (!ImGui::Begin(kMemory)) {
    ImGui::End();
    return;
  }
  if (!memory_) {
    ImGui::TextDisabled("Memory is not available.");
    ImGui::End();
    return;
  }
  const double now = ImGui::GetTime();
  if (memory_cache_time_ < 0 || now - memory_cache_time_ > 1.0) {
    memory_cache_time_ = now;
    lessons_cache_ = memory_->lessons();
    entries_cache_ = memory_->entries();
    summaries_cache_ = memory_->summaries();
  }
  ImGui::TextDisabled("Teach by answering a question, correcting the agent in chat, or Shift+drag a symbol on a drawing.");
  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##memfilter", "search memory...", memory_filter_, sizeof memory_filter_);
  const std::string filter = memory_filter_;
  bool changed = false;

  if (ImGui::BeginTabBar("##memtabs")) {
    // ---- lessons ----
    if (ImGui::BeginTabItem(std::format("Rules ({})###rules", lessons_cache_.size()).c_str())) {
      if (lessons_cache_.empty()) ImGui::TextDisabled("No rules yet.");
      for (auto& l : lessons_cache_) {
        if (!matches(filter, {&l.rule, &l.trigger, &l.example, &l.scope})) continue;
        ImGui::PushID(int(l.id));
        ImGui::Separator();
        bool en = l.enabled;
        if (ImGui::Checkbox("##en", &en)) {
          memory_->set_lesson_enabled(l.id, en);
          changed = true;
        }
        ImGui::SameLine();
        ImGui::TextColored(l.enabled ? ImVec4(0.5f, 0.9f, 0.55f, 1) : ImVec4(0.5f, 0.5f, 0.5f, 1), "L%lld", static_cast<long long>(l.id));
        ImGui::SameLine();
        ImGui::TextDisabled("%s%s  used %d", l.scope.c_str(), l.scope == "project" ? (" " + l.project).c_str() : "", l.use_count);
        if (editing_lesson_ == l.id) {
          ImGui::InputTextMultiline("##rule", edit_buf_, sizeof edit_buf_, ImVec2(-1, ImGui::GetTextLineHeight() * 4));
          ImGui::SetNextItemWidth(-1);
          ImGui::InputTextWithHint("##trigger", "when it applies (keywords)", edit_buf2_, sizeof edit_buf2_);
          if (ImGui::SmallButton("Save")) {
            l.rule = edit_buf_;
            l.trigger = edit_buf2_;
            memory_->update_lesson(l);
            editing_lesson_ = 0;
            changed = true;
          }
          ImGui::SameLine();
          if (ImGui::SmallButton("Cancel")) editing_lesson_ = 0;
        } else {
          ImGui::PushTextWrapPos(0);
          ImGui::TextUnformatted(l.rule.c_str());
          if (!l.trigger.empty()) ImGui::TextDisabled("when: %s", l.trigger.c_str());
          ImGui::PopTextWrapPos();
          if (ImGui::SmallButton("Edit")) {
            editing_lesson_ = l.id;
            std::snprintf(edit_buf_, sizeof edit_buf_, "%s", l.rule.c_str());
            std::snprintf(edit_buf2_, sizeof edit_buf2_, "%s", l.trigger.c_str());
          }
          ImGui::SameLine();
          if (ImGui::SmallButton("Delete")) {
            memory_->delete_lesson(l.id);
            changed = true;
          }
        }
        ImGui::PopID();
      }
      ImGui::EndTabItem();
    }

    // ---- dictionary ----
    if (ImGui::BeginTabItem(std::format("Dictionary ({})###dict", entries_cache_.size()).c_str())) {
      if (entries_cache_.empty()) ImGui::TextDisabled("No symbols yet. Shift+drag a symbol on a drawing, then tell the agent what it is.");
      for (auto& e : entries_cache_) {
        if (!matches(filter, {&e.term, &e.meaning, &e.rule})) continue;
        ImGui::PushID(int(e.id) + 1'000'000);
        ImGui::Separator();
        // thumbnail of the example crop
        unsigned tex = 0;
        if (auto it = memory_thumbs_.find(e.id); it != memory_thumbs_.end()) tex = it->second;
        else if (auto png = memory_->image_png(e)) {
          if (auto img = drawing::decode_png(*png)) {
            glGenTextures(1, &tex);
            glBindTexture(GL_TEXTURE_2D, tex);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, img->width, img->height, 0, GL_RGBA, GL_UNSIGNED_BYTE, img->rgba.data());
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            memory_thumbs_[e.id] = tex;
          } else {
            memory_thumbs_[e.id] = 0;
          }
        } else {
          memory_thumbs_[e.id] = 0;
        }
        if (tex) {
          ImGui::Image(ImTextureRef(ImTextureID(std::uintptr_t(tex))), ImVec2(72, 72));
          ImGui::SameLine();
        }
        ImGui::BeginGroup();
        bool en = e.enabled;
        if (ImGui::Checkbox("##en", &en)) {
          memory_->set_entry_enabled(e.id, en);
          changed = true;
        }
        ImGui::SameLine();
        ImGui::TextColored(e.enabled ? ImVec4(0.55f, 0.8f, 1, 1) : ImVec4(0.5f, 0.5f, 0.5f, 1), "M%lld '%s'", static_cast<long long>(e.id), e.term.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s  used %d", e.scope.c_str(), e.use_count);
        if (editing_entry_ == e.id) {
          ImGui::SetNextItemWidth(-1);
          ImGui::InputTextWithHint("##term", "term", edit_buf2_, sizeof edit_buf2_);
          ImGui::SetNextItemWidth(-1);
          ImGui::InputTextWithHint("##meaning", "meaning", edit_buf_, sizeof edit_buf_);
          ImGui::SetNextItemWidth(-1);
          ImGui::InputTextWithHint("##erule", "how to model it", edit_buf3_, sizeof edit_buf3_);
          if (ImGui::SmallButton("Save")) {
            memory_->update_entry_text(e.id, edit_buf2_, edit_buf_, edit_buf3_);
            editing_entry_ = 0;
            changed = true;
          }
          ImGui::SameLine();
          if (ImGui::SmallButton("Cancel")) editing_entry_ = 0;
        } else {
          ImGui::PushTextWrapPos(0);
          ImGui::TextUnformatted(e.meaning.c_str());
          if (!e.rule.empty()) ImGui::TextDisabled("model it: %s", e.rule.c_str());
          ImGui::PopTextWrapPos();
          const std::string sheet = e.source.value("sheet_id", "");
          if (!sheet.empty() && drawings_.sheets.find(sheet) && e.source.contains("bbox")) {
            if (ImGui::SmallButton("Show source")) {
              viewer_.show(sheet, e.source["bbox"].get<drawing::Rect>());
              ImGui::SetWindowFocus("Drawings");
            }
            ImGui::SameLine();
          }
          if (ImGui::SmallButton("Edit")) {
            editing_entry_ = e.id;
            std::snprintf(edit_buf2_, sizeof edit_buf2_, "%s", e.term.c_str());
            std::snprintf(edit_buf_, sizeof edit_buf_, "%s", e.meaning.c_str());
            std::snprintf(edit_buf3_, sizeof edit_buf3_, "%s", e.rule.c_str());
          }
          ImGui::SameLine();
          if (ImGui::SmallButton("Delete")) {
            if (auto it = memory_thumbs_.find(e.id); it != memory_thumbs_.end()) {
              if (it->second) glDeleteTextures(1, &it->second);
              memory_thumbs_.erase(it);
            }
            memory_->delete_entry(e.id);
            changed = true;
          }
        }
        ImGui::EndGroup();
        ImGui::PopID();
      }
      ImGui::EndTabItem();
    }

    // ---- summaries ----
    if (ImGui::BeginTabItem(std::format("Summaries ({})###sums", summaries_cache_.size()).c_str())) {
      if (summaries_cache_.empty()) ImGui::TextDisabled("Each confirmed teaching session leaves a summary here.");
      for (auto it = summaries_cache_.rbegin(); it != summaries_cache_.rend(); ++it) {
        const auto& s = *it;
        if (!matches(filter, {&s.text, &s.scope})) continue;
        ImGui::PushID(int(s.id) + 2'000'000);
        ImGui::Separator();
        ImGui::TextDisabled("#%lld  %s  %s  %s", static_cast<long long>(s.id), s.created.c_str(), s.scope.c_str(), s.project.c_str());
        ImGui::PushTextWrapPos(0);
        ImGui::TextUnformatted(s.text.c_str());
        ImGui::PopTextWrapPos();
        ImGui::TextDisabled("rules %s  memory %s", s.lesson_ids.dump().c_str(), s.entry_ids.dump().c_str());
        if (ImGui::SmallButton("Delete summary")) {
          memory_->delete_summary(s.id);
          changed = true;
        }
        ImGui::PopID();
      }
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }
  if (changed) memory_cache_time_ = -1;
  ImGui::End();
}

}  // namespace mcc::ui
