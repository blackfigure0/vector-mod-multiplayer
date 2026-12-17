#pragma once

#include "assets/level_data.hpp"
#include <array>

namespace multiplayer::simulation {

struct TransformationInterval {
    std::vector<Vector3> steps;
    unsigned delay{};
};

struct TransformationMotion {
    std::vector<TransformationInterval> intervals;
    int cycles{};
    unsigned cycle_from{};
};

struct TransformationDefinition {
    std::string name;
    std::uint32_t object{};
    std::optional<EntityId> runner;
    std::vector<TransformationMotion> motions;
    struct Color {
        unsigned frames{};
        std::optional<std::array<float, 4>> start;
        std::array<float, 4> finish{1, 1, 1, 1};
    };
    std::vector<Color> colors;
    unsigned frames{};
};

struct TransformationMotionState {
    unsigned interval{}, step{}, delay{};
    int remaining_cycles{};
    bool complete{};
    bool operator==(const TransformationMotionState&) const = default;
};

struct TransformationState {
    std::uint32_t definition{};
    EntityId runner{};
    std::vector<TransformationMotionState> motions;
    struct Color {
        unsigned frame{};
        std::array<float, 4> start{};
        bool operator==(const Color&) const = default;
    };
    std::vector<Color> colors;
    bool operator==(const TransformationState&) const = default;
};

std::vector<TransformationDefinition> compile_transformations(const LevelAssets& level);
std::array<float, 4> transformation_color(std::string_view hex);

}