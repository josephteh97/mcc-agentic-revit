#include "mcp/json_schema.hpp"

#include <cmath>
#include <format>

namespace mcc::mcp {

using nlohmann::json;

namespace {

bool type_matches(const std::string& t, const json& v) {
  if (t == "object") return v.is_object();
  if (t == "array") return v.is_array();
  if (t == "string") return v.is_string();
  if (t == "boolean") return v.is_boolean();
  if (t == "null") return v.is_null();
  if (t == "number") return v.is_number();
  if (t == "integer")
    return v.is_number_integer() || (v.is_number_float() && std::floor(v.get<double>()) == v.get<double>());
  return true;  // unknown type keyword: do not reject
}

std::string type_name(const json& v) {
  switch (v.type()) {
    case json::value_t::object: return "object";
    case json::value_t::array: return "array";
    case json::value_t::string: return "string";
    case json::value_t::boolean: return "boolean";
    case json::value_t::null: return "null";
    case json::value_t::number_float: return "number";
    default: return v.is_number() ? "integer" : "unknown";
  }
}

}  // namespace

std::optional<std::string> validate_schema(const json& schema, const json& v, const std::string& path) {
  if (!schema.is_object()) return std::nullopt;

  if (auto it = schema.find("type"); it != schema.end()) {
    bool ok = false;
    std::string expected;
    if (it->is_string()) {
      ok = type_matches(*it, v);
      expected = *it;
    } else if (it->is_array()) {
      for (const auto& t : *it) {
        ok = ok || type_matches(t, v);
        expected += (expected.empty() ? "" : " or ") + t.get<std::string>();
      }
    }
    if (!ok) return std::format("{}: expected {}, got {}", path, expected, type_name(v));
  }

  if (auto it = schema.find("enum"); it != schema.end()) {
    bool found = false;
    for (const auto& e : *it) found = found || e == v;
    if (!found) return std::format("{}: must be one of {}", path, it->dump());
  }

  if (v.is_number()) {
    double x = v.get<double>();
    if (auto it = schema.find("minimum"); it != schema.end() && x < it->get<double>())
      return std::format("{}: must be >= {}", path, it->dump());
    if (auto it = schema.find("maximum"); it != schema.end() && x > it->get<double>())
      return std::format("{}: must be <= {}", path, it->dump());
  }

  if (v.is_string()) {
    if (auto it = schema.find("minLength"); it != schema.end() && v.get<std::string>().size() < it->get<std::size_t>())
      return std::format("{}: must be at least {} characters", path, it->get<std::size_t>());
  }

  if (v.is_array()) {
    if (auto it = schema.find("minItems"); it != schema.end() && v.size() < it->get<std::size_t>())
      return std::format("{}: needs at least {} items", path, it->get<std::size_t>());
    if (auto it = schema.find("maxItems"); it != schema.end() && v.size() > it->get<std::size_t>())
      return std::format("{}: allows at most {} items", path, it->get<std::size_t>());
    if (auto it = schema.find("items"); it != schema.end())
      for (std::size_t i = 0; i < v.size(); ++i)
        if (auto err = validate_schema(*it, v[i], std::format("{}[{}]", path, i))) return err;
  }

  if (v.is_object()) {
    if (auto it = schema.find("required"); it != schema.end())
      for (const auto& name : *it)
        if (!v.contains(name.get<std::string>()))
          return std::format("{}: missing required property '{}'", path, name.get<std::string>());
    const json* props = schema.contains("properties") ? &schema["properties"] : nullptr;
    const json* extra = schema.contains("additionalProperties") ? &schema["additionalProperties"] : nullptr;
    for (const auto& [k, val] : v.items()) {
      std::string sub = path + "." + k;
      if (props && props->contains(k)) {
        if (auto err = validate_schema((*props)[k], val, sub)) return err;
      } else if (extra) {
        if (extra->is_boolean() && !extra->get<bool>()) return std::format("{}: unknown property", sub);
        if (extra->is_object())
          if (auto err = validate_schema(*extra, val, sub)) return err;
      }
    }
  }
  return std::nullopt;
}

}  // namespace mcc::mcp
