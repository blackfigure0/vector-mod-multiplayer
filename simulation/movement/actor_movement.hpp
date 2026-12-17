#pragma once

#include "assets/assets.hpp"
#include "assets/level_data.hpp"
#include <functional>
#include <array>

namespace multiplayer::simulation {

using ActorId = std::uint32_t;

inline constexpr unsigned slope_slowdown_ticks = 144;

struct RunnerState {
    Vector3 position, velocity, scale{1, 1, 1};
    float width{}, height{}, right_height{};
    std::array<float, 4> color{1, 1, 1, 1};
    std::uint64_t effect_sequence{}, effect_tick{};
    bool enabled{true}, expanded{}, active{true};
    bool operator==(const RunnerState&) const = default;
};

struct PlatformMembership {
    EntityId platform{};
    DetectorType detector{};
    bool operator==(const PlatformMembership&) const = default;
};

struct ActorMovementState {
    ActorId id{};
    std::string name;
    SkeletonState skeleton;
    MovePlaybackState playback;
    InputBuffer input;
    DetectorState horizontal, vertical;
    std::vector<PlatformMembership> belongs;
    std::vector<EntityId> active_areas;
    std::optional<EntityId> bound_platform;
    std::optional<ReactionId> playing_reaction, delayed_reaction;
    std::optional<Vector3> platform_speed;
    Vector3 old_platform_speed, quad_velocity, previous_quad_velocity;
    unsigned old_frame{}, death_ticks{}, slope_slowdown{};
    float run_multiplier{1};
    int ai{};
    bool new_frame{}, dead{}, enabled{true}, allow_tricks{true}, allow_input{true}, script_input{};
    bool operator==(const ActorMovementState&) const = default;
};

enum class MovementNoticeKind { animation, sound, died, area_enter, area_exit, trick };

struct ActorDescription {
    bool active{}, blocked{}, protected_frame{}, cutscene{}, run_window{}, run_group{};
    int direction{1};
};

struct MovementNotice {
    MovementNoticeKind kind{};
    ActorId actor{};
    std::optional<EntityId> runner;
    std::string text;
};

struct MovementEnvironment {
    const SimulationAssets& assets;
    const LevelAssets& level;
    std::span<RunnerState> runners;
    SimulationRandom& random;
    std::vector<MovementNotice>& notices;
    std::function<void(EntityId)> trigger_collision;
    std::function<void(EntityId)> area_activation, area_deactivation, arrest;
};

std::vector<RunnerState> create_runner_states(const LevelAssets& level);
QuadGeometry runner_geometry(const LevelRunnerDefinition& definition, const RunnerState& state);
ActorMovementState create_actor(const SimulationAssets& assets, ActorId id, std::string name);
void force_actor_move(const SimulationAssets& assets, ActorMovementState& actor, std::string_view move,
                      bool reverse = false, std::optional<unsigned> first = std::nullopt);
void kill_actor(ActorMovementState& actor, std::vector<MovementNotice>& notices);
void ragdoll_actor(ActorMovementState& actor);
void hit_actor(MovementEnvironment& environment, ActorMovementState& actor);
Vector3 actor_velocity(const SimulationAssets& assets, const ActorMovementState& actor);
Bounds actor_collision_bounds(const SimulationAssets& assets, const ActorMovementState& actor);
Bounds actor_query_bounds(const SimulationAssets& assets, const ActorMovementState& actor);
ActorDescription describe_actor(const SimulationAssets& assets, const ActorMovementState& actor);
void advance_actor(MovementEnvironment& environment, ActorMovementState& actor);
void advance_actor_physics(MovementEnvironment& environment, ActorMovementState& actor);
void advance_actor_animation(MovementEnvironment& environment, ActorMovementState& actor);
void collide_actor(MovementEnvironment& environment, ActorMovementState& actor);
void collide_actor_with_model(MovementEnvironment& environment, ActorMovementState& actor, int model_type);

}