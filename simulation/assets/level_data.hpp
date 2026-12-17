#pragma once

#include "world/geometry.hpp"
#include "animation/skeleton.hpp"

#include <filesystem>
#include <map>
#include <string>
#include <string_view>

namespace multiplayer::simulation {

struct AuthoredElement {
    std::string tag;
    std::map<std::string, std::string> attributes;
    std::vector<AuthoredElement> children;
    const AuthoredElement* child(std::string_view name) const;
    std::string text(std::string_view name, std::string fallback = {}) const;
    float number(std::string_view name, float fallback = 0) const;
    int integer(std::string_view name, int fallback = 0) const;
};

enum class RunnerKind { platform, trapezoid, trigger, area, spawn, model, item, image, camera, animation, particle };

struct LevelRunnerDefinition {
    EntityId id{}, object{};
    RunnerKind kind{};
    std::string name;
    Vector3 position;
    float factor{1};
    AuthoredElement authored;
    std::optional<AuthoredElement> trigger_program;
};

struct LevelObjectDefinition {
    std::uint32_t id{};
    std::optional<std::uint32_t> parent;
    std::string name;
    std::vector<std::uint32_t> children;
    std::vector<AuthoredElement> properties;
};

struct LevelAssets {
    std::string level;
    int coin_budget{50};
    std::vector<LevelObjectDefinition> objects;
    std::vector<LevelRunnerDefinition> runners;
    std::vector<EntityId> quad_order;
    std::vector<EntityId> native_order;
    std::vector<AuthoredElement> models;
    std::map<std::string, SkeletonDefinition> primitive_skeletons;
};

LevelAssets load_level_assets(const std::filesystem::path& path);
QuadGeometry initial_runner_geometry(const LevelRunnerDefinition& runner);

}