#pragma once

#include "animation/animation_player.hpp"
#include "movement/movement_rules.hpp"

#include <filesystem>
#include <map>

namespace multiplayer::simulation {

struct SimulationAssets {
    SkeletonDefinition skeleton;
    std::map<std::string, MoveDefinition> moves;
    std::map<std::string, AnimationClip> clips;
    RuleCatalog rules;
    std::map<std::string, SkeletonPart> render_parts;
    std::map<std::string, std::map<std::string, std::string>> messages;
};

SimulationAssets load_simulation_assets(const std::filesystem::path& catalog,
                                      const std::filesystem::path& animation_directory);

}