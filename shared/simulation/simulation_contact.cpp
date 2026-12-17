#include "simulation_contact.hpp"
#include "authority/authority.hpp"
#include "replication/actor_skeleton.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace multiplayer {

HunterSample simulation_contact(const simulation::SimulationAssets& assets, const simulation::SimulationWorld& world,
                                std::uint32_t epoch, std::uint32_t round, double released_at, bool include_combat) {
    const auto& state = world.state();
    const auto& movement = state.actors.at(world.controlled_actor() - 1).movement;
    const auto description = simulation::describe_actor(assets, movement);
    const auto point = [&](std::string_view name) {
        const auto node = movement.skeleton.nodes.at(assets.skeleton.require(name)).current;
        return Point{node.x, node.y};
    };
    HunterSample sample;
    if (state.tick >= UINT32_MAX) throw std::invalid_argument("Authoritative contact tick overflow");
    const auto flags = (description.active ? 1u : 0u) | (description.blocked || state.control.paused ? 2u : 0u) |
        (description.protected_frame ? 4u : 0u) | (description.cutscene ? 8u : 0u);
    sample.epoch = epoch; sample.round = round;
    sample.pose = {static_cast<std::uint32_t>(state.tick), released_at + static_cast<double>(state.tick) / simulation::simulation_tick_rate,
        point("NPivot"), static_cast<std::uint8_t>(flags)};
    sample.contacts.push_back(sample.pose); sample.rules = CatchRules{};
    if (!include_combat) return sample;
    CombatFrame combat;
    combat.animation = movement.playback.move; combat.run_window = description.run_window; combat.direction = description.direction;
    combat.crouching = state.control.crouching;
    combat.authoritative_crouch = true;
    combat.origin = point("NWrist_1");
    const auto shoulder = point("NShoulder_1");
    combat.aim_origin = Point{shoulder[0] + combat.direction * 60, shoulder[1]};
    auto bottom = std::numeric_limits<double>::lowest();
    for (const auto name : {"NHeel_1", "NHeel_2", "NToe_1", "NToe_2"}) bottom = std::max(bottom, point(name)[1]);
    combat.foot = {sample.pose.position[0], bottom};
    combat.bounds = {combat.foot[0], bottom, combat.foot[0], bottom};
    for (std::size_t node = 0; node < assets.skeleton.nodes.size(); ++node) {
        if (!std::ranges::binary_search(actor_skeleton, assets.skeleton.nodes[node].name)) continue;
        const auto current = movement.skeleton.nodes[node].current;
        combat.bounds[0] = std::min(combat.bounds[0], static_cast<double>(current.x));
        combat.bounds[1] = std::min(combat.bounds[1], static_cast<double>(current.y));
        combat.bounds[2] = std::max(combat.bounds[2], static_cast<double>(current.x));
        combat.bounds[3] = std::max(combat.bounds[3], static_cast<double>(current.y));
    }
    sample.combat = std::move(combat);
    return sample;
}

}