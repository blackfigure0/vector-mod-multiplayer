#pragma once

#include "skeleton.hpp"
#include <json.hpp>

namespace multiplayer::simulation {

SkeletonDefinition decode_skeleton(const nlohmann::json& encoded);

}