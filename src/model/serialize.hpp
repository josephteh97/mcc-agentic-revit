#pragma once
// JSON (de)serialisation of model values. Used by the project file and by MCP tool results.
#include <nlohmann/json.hpp>

#include "model/types.hpp"

namespace mcc::model {

void to_json(nlohmann::json& j, const Vec2& v);
void from_json(const nlohmann::json& j, Vec2& v);
void to_json(nlohmann::json& j, const Profile& p);
void from_json(const nlohmann::json& j, Profile& p);
void to_json(nlohmann::json& j, const ElementType& t);
void from_json(const nlohmann::json& j, ElementType& t);
void to_json(nlohmann::json& j, const Evidence& e);
void from_json(const nlohmann::json& j, Evidence& e);
void to_json(nlohmann::json& j, const Provenance& p);
void from_json(const nlohmann::json& j, Provenance& p);
void to_json(nlohmann::json& j, const ElementData& d);
ElementData element_data_from_json(Category c, const nlohmann::json& j);
void to_json(nlohmann::json& j, const Element& e);
void from_json(const nlohmann::json& j, Element& e);

}  // namespace mcc::model
