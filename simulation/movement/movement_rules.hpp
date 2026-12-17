#pragma once

#include "world/geometry.hpp"

#include <map>
#include <string>
#include <string_view>

namespace multiplayer::simulation {

enum class ActionKey { none, up, down, left, right, crouch, pause, resume };
enum class MovementEvent { key, end, frame, horizontal_detector, vertical_detector, collision, area };
enum class DeltaMetric { width, height, x, y, velocity_x, velocity_y };
enum class DeltaSource { horizontal, vertical, collision };
using ReactionId = std::uint32_t;

struct InputBuffer {
    ActionKey key{ActionKey::none};
    unsigned age{};
    void press(ActionKey value);
    void tick();
    void clear();
    bool operator==(const InputBuffer&) const = default;
};

struct SimulationRandom {
    std::uint64_t state{};
    std::uint64_t next();
    std::size_t index(std::size_t count);
    bool operator==(const SimulationRandom&) const = default;
};

struct DeltaConstraint {
    DeltaMetric metric{};
    DeltaSource source{};
    int corner{-1};
    std::optional<float> minimum, maximum;
};

struct Reaction {
    std::string move, trigger_name, pivot_node;
    int first_frame{}, priority{}, corner_horizontal{-1}, corner_vertical{-1};
    bool reverse{}, corner_cling{}, on_area_exit{};
    std::optional<bool> safe, safe_horizontal, safe_vertical;
    std::optional<bool> inside_horizontal, inside_vertical;
    std::vector<int> sides, slopes_horizontal, slopes_vertical;
    std::vector<std::string> reset_nodes;
    std::vector<DeltaConstraint> conditions;
};

struct MovementEventRule {
    MovementEvent event{};
    ActionKey key{ActionKey::none};
    int frame{}, detector_event{};
    std::vector<int> collision_types;
    std::vector<ReactionId> reactions;
    std::vector<std::string> sounds;
};

struct MovementInterval {
    int first{}, last{};
    bool safe{}, locked{}, action{};
    std::optional<bool> safe_horizontal, safe_vertical;
    bool bound_horizontal{}, bound_vertical{}, bound_collision{};
    Vector3 unbound_axes;
    std::optional<Bounds> collision_bounds;
    std::vector<MovementEventRule> events;
    bool run_group{};
    bool active(unsigned frame) const { return static_cast<std::int64_t>(frame) >= first && static_cast<std::int64_t>(frame) <= last; }
};

struct MoveRules {
    std::vector<MovementInterval> intervals;
    float detector_horizontal{}, detector_vertical{};
    float auto_horizontal{-1}, auto_vertical{-1}, landing_horizontal{-1}, landing_vertical{-1};
    int platform_anticipation_frames{};
};

struct RuleCatalog {
    std::map<std::string, MoveRules> moves;
    std::vector<Reaction> reactions;
    std::vector<std::string> diagnostics;
};

struct ObstacleQuery {
    QuadGeometry geometry;
    Vector3 detector_position;
    int slope{};
};

struct ReactionContext {
    int direction{1};
    int side{-1};
    Vector3 velocity;
    std::array<std::optional<ObstacleQuery>, 3> obstacles;
    std::vector<std::string> active_areas;
};

ActionKey parse_action_key(std::string_view key);
bool matches_key(ActionKey expected, ActionKey pressed, int direction);
bool allows_reaction(const Reaction& reaction, const ReactionContext& context);
const Reaction* select_reaction(std::span<const Reaction* const> reactions, const ReactionContext& context,
                                SimulationRandom& random);

}