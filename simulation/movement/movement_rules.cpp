#include "movement_rules.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace multiplayer::simulation {
namespace {

bool allows_slope(const std::vector<int>& slopes, const std::optional<ObstacleQuery>& obstacle, int direction) {
    if (slopes.empty() || !obstacle) return true;
    const int surface = obstacle->slope;
    const bool mirrored = direction == -1 && (surface == 1 || surface == 2);
    const int relative = mirrored ? 3 - surface : surface;
    return std::ranges::find(slopes, relative) != slopes.end();
}

float condition_value(const DeltaConstraint& constraint, const ObstacleQuery& obstacle, const ReactionContext& context) {
    auto corner = constraint.corner;
    if (context.direction == -1 && corner >= 0 && corner < 4) corner ^= 1;
    const auto point = corner >= 0 && corner < 4 ? obstacle.geometry.corners[static_cast<unsigned>(corner)] : Vector3{};
    const auto displacement = obstacle.detector_position - point;
    switch (constraint.metric) {
        case DeltaMetric::width: return obstacle.geometry.size(context.direction).x;
        case DeltaMetric::height: return obstacle.geometry.size(context.direction).y;
        case DeltaMetric::x: return displacement.x * static_cast<float>(context.direction);
        case DeltaMetric::y: return displacement.y;
        case DeltaMetric::velocity_x: return context.velocity.x;
        case DeltaMetric::velocity_y: return context.velocity.y;
    }
    throw std::invalid_argument("Invalid reaction metric");
}

}

void InputBuffer::press(ActionKey value) { key = value; age = 0; }
void InputBuffer::clear() { key = ActionKey::none; age = 0; }
void InputBuffer::tick() {
    if (key == ActionKey::none) return;
    if (age >= 21) clear(); else ++age;
}

std::uint64_t SimulationRandom::next() {
    state += 0x9e3779b97f4a7c15ull;
    auto value = state;
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
    return value ^ (value >> 31);
}

std::size_t SimulationRandom::index(std::size_t count) {
    if (count == 0) throw std::invalid_argument("Empty simulation choice");
    if (count == 1) return 0;
    const auto bound = static_cast<std::uint64_t>(count);
    const auto threshold = (0ull - bound) % bound;
    for (;;) {
        const auto value = next();
        if (value >= threshold) return static_cast<std::size_t>(value % bound);
    }
}

ActionKey parse_action_key(std::string_view key) {
    if (key == "Up") return ActionKey::up;
    if (key == "Down") return ActionKey::down;
    if (key == "Left") return ActionKey::left;
    if (key == "Right") return ActionKey::right;
    return ActionKey::none;
}

bool matches_key(ActionKey expected, ActionKey pressed, int direction) {
    if (pressed == ActionKey::none || expected == ActionKey::none) return false;
    if (direction == -1) {
        if (pressed == ActionKey::left) pressed = ActionKey::right;
        else if (pressed == ActionKey::right) pressed = ActionKey::left;
    }
    return expected == pressed;
}

bool allows_reaction(const Reaction& reaction, const ReactionContext& context) {
    if (context.direction != 1 && context.direction != -1) throw std::invalid_argument("Invalid reaction direction");
    if (!finite(context.velocity)) throw std::invalid_argument("Invalid reaction velocity");

    const auto accepts_support = [&](DeltaSource source, std::optional<bool> required, const std::vector<int>& slopes) {
        const auto& support = context.obstacles[static_cast<unsigned>(source)];
        return (!required || support.has_value() == *required) && allows_slope(slopes, support, context.direction);
    };
    if (!accepts_support(DeltaSource::horizontal, reaction.inside_horizontal, reaction.slopes_horizontal) ||
        !accepts_support(DeltaSource::vertical, reaction.inside_vertical, reaction.slopes_vertical)) return false;

    const auto& areas = context.active_areas;
    if (!reaction.trigger_name.empty() && std::ranges::find(areas, reaction.trigger_name) == areas.end()) return false;
    if (!reaction.sides.empty() && context.side != -1) {
        const bool flip = context.direction < 0 && (context.side == 1 || context.side == 3);
        const int relative = flip ? 4 - context.side : context.side;
        if (std::ranges::find(reaction.sides, relative) == reaction.sides.end()) return false;
    }
    return std::ranges::all_of(reaction.conditions, [&](const DeltaConstraint& limit) {
        const auto& obstacle = context.obstacles.at(static_cast<unsigned>(limit.source));
        if (!obstacle) return false;
        const auto sample = condition_value(limit, *obstacle, context);
        return !(limit.minimum && sample < *limit.minimum) && !(limit.maximum && sample > *limit.maximum);
    });
}

const Reaction* select_reaction(std::span<const Reaction* const> reactions, const ReactionContext& context,
                                SimulationRandom& random) {
    std::vector<const Reaction*> finalists;
    for (const auto* option : reactions) {
        const int threshold = finalists.empty() ? 0 : finalists.front()->priority;
        if (!option || option->priority < threshold) continue;
        if (!allows_reaction(*option, context)) continue;
        if (option->priority != threshold) finalists.clear();
        finalists.push_back(option);
    }
    if (finalists.empty()) return nullptr;
    return finalists[random.index(finalists.size())];
}

}