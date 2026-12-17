#pragma once

#include <cstdint>
#include <string>

namespace multiplayer::simulation {

enum class WorldControlKind : std::uint8_t { speed_bonus = 1, hit = 3, caught, pause, crouch_enabled, close_exit, break_glass };

struct WorldControl {
    WorldControlKind kind{};
    float value{};
    bool operator==(const WorldControl&) const = default;
};

struct WorldControlState {
    float speed_bonus{}, speed_from{1}, speed_target{1}, speed_applied{1};
    std::uint64_t speed_transition_tick{};
    std::uint64_t paused_ticks{};
    std::uint64_t crouch_started{}, crouch_ready{};
    std::string crouch_animation;
    int crouch_direction{1};
    bool crouch_enabled{}, crouching{};
    bool paused{};
    bool exit_closed{}, escaped{}, door_impact{};
    std::uint64_t exit_tick{};
    bool operator==(const WorldControlState&) const = default;
};

bool valid_world_control(WorldControl control) noexcept;

}