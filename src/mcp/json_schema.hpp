#pragma once
// Validator for the JSON Schema subset used by our tool input schemas:
// type, enum, required, properties, additionalProperties(false|schema), items, minItems, maxItems,
// minimum, maximum, minLength.
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

namespace mcc::mcp {

// Returns a human-readable error for the first violation, or nullopt when valid.
std::optional<std::string> validate_schema(const nlohmann::json& schema, const nlohmann::json& value,
                                           const std::string& path = "arguments");

}  // namespace mcc::mcp
