#pragma once

#include "movement/movement_rules.hpp"
#include <json.hpp>

namespace multiplayer::simulation {

RuleCatalog compile_movement_rules(const nlohmann::json& document);

}