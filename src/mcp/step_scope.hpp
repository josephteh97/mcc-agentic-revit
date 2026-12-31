#pragma once
#include <atomic>
#include <format>
#include <string>

#include <nlohmann/json.hpp>

#include "mcp/server.hpp"
#include "model/document.hpp"

namespace mcc::mcp {

// Opens a step if none is open; commits it on success, rolls back if the tool throws.
class StepScope {
 public:
  StepScope(model::Document& d, const nlohmann::json& args) : d_(d) {
    static std::atomic<int> counter{0};
    std::string requested = args.value("step_id", std::string{});
    if (d_.in_step()) {
      if (!requested.empty() && requested != d_.open_step_id())
        throw ToolError(std::format("step '{}' is open; commit or roll it back before using step '{}'",
                                    d_.open_step_id(), requested));
      return;
    }
    d_.begin_step(requested.empty() ? std::format("mcp-{}", ++counter) : requested);
    owned_ = true;
  }
  ~StepScope() {
    if (owned_ && d_.in_step()) d_.rollback_step();
  }
  std::string id() const { return d_.open_step_id(); }
  void commit() {
    if (owned_) d_.commit_step();
    owned_ = false;
  }

 private:
  model::Document& d_;
  bool owned_ = false;
};

// The level an element stands on; "" for levels and grid lines.
inline const char* level_of(const model::Element& e) {
  if (auto* c = std::get_if<model::Column>(&e.data)) return c->base_level.c_str();
  if (auto* b = std::get_if<model::Beam>(&e.data)) return b->level.c_str();
  if (auto* s = std::get_if<model::Slab>(&e.data)) return s->level.c_str();
  if (auto* w = std::get_if<model::Wall>(&e.data)) return w->base_level.c_str();
  return "";
}

}  // namespace mcc::mcp
