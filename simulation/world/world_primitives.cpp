#include "world.hpp"

#include <algorithm>
#include <sstream>
#include <stdexcept>

namespace multiplayer::simulation {
namespace {

bool names_target(std::string_view names, std::string_view target) {
    while (!names.empty()) {
        const auto separator = names.find('|');
        if (names.substr(0, separator) == target) return true;
        if (separator == names.npos) break;
        names.remove_prefix(separator + 1);
    }
    return false;
}

}

void SimulationWorld::create_primitives() {
    for (const auto& runner : level_.runners) {
        if (runner.kind != RunnerKind::model || runner.factor != 1) continue;
        WorldPrimitive primitive;
        primitive.runner = runner.id;
        const auto& skeleton = level_.primitive_skeletons.at(runner.name);
        primitive.skeleton = create_skeleton(skeleton);
        position_skeleton(skeleton, primitive.skeleton, runner.position + Vector3{
            runner.authored.number("X"), runner.authored.number("Y"), 0});
        state_.primitives.push_back(std::move(primitive));
    }
}

void advance_primitive_debris(const LevelAssets& level, std::span<const RunnerState> runners, WorldPrimitive& primitive) {
    if (!primitive.struck || !primitive.lifetime) return;
    const auto& runner = level.runners.at(primitive.runner);
    const auto& definition = level.primitive_skeletons.at(runner.name);
    const auto root = primitive.skeleton.nodes[definition.require("NPivot")].current;
    const Bounds query{root.x - 200, root.y - 200, 400, 400};
    for (const auto platform : level.quad_order) {
        const auto& obstacle = level.runners[platform];
        if ((obstacle.kind != RunnerKind::platform && obstacle.kind != RunnerKind::trapezoid) ||
            obstacle.factor != 1 || !runners[platform].enabled) continue;
        const auto geometry = runner_geometry(obstacle, runners[platform]);
        if (!query.intersects(geometry.bounds)) continue;
        for (NodeId node = 0; node < definition.nodes.size(); ++node) {
            if (!definition.nodes[node].collidable) continue;
            auto& point = primitive.skeleton.nodes[node];
            if (auto pushed = push_from_quad(geometry, {point.current, point.previous})) {
                pushed->start.z = point.current.z; pushed->end.z = point.previous.z;
                point = {pushed->start, pushed->end};
            }
        }
    }
    update_macro_nodes(definition, primitive.skeleton);
    step_node_physics(definition, primitive.skeleton);
    if (--primitive.lifetime == 0) { primitive.visible = false; primitive.skeleton.ragdoll = false; }
}

void SimulationWorld::advance_primitives() {
    for (auto& primitive : state_.primitives) {
        if (!state_.runners[primitive.runner].enabled) continue;
        const auto& runner = level_.runners[primitive.runner];
        const auto& definition = level_.primitive_skeletons.at(runner.name);
        if (primitive.struck) {
            if (primitive.lifetime && --primitive.lifetime == 0) {
                primitive.visible = false; primitive.skeleton.ragdoll = false;
            }
            continue;
        }
        const bool cosmetic = runner.authored.integer("Type") != 0;
        if (!cosmetic && primitive.playback.playing) {
            const auto& move = assets_.moves.at(primitive.playback.move);
            step_move(definition, primitive.skeleton, primitive.playback, move);
        }
        if (primitive.requested_move) {
            const auto& move = assets_.moves.at(*primitive.requested_move);
            if (!cosmetic) start_move(definition, primitive.skeleton, primitive.playback, move, assets_.clips.at(move.file_name), false,
                primitive.requested_frame < 0 ? std::nullopt : std::optional<unsigned>(static_cast<unsigned>(primitive.requested_frame)));
            emit(WorldNoticeKind::primitive_animation, *primitive.requested_move, {}, primitive.runner, primitive.requested_frame);
            primitive.requested_move.reset();
        }
    }
}

namespace {

struct PrimitiveImpact {
    NodeId first, second;
    float fraction;
};

std::optional<PrimitiveImpact> find_impact(const SkeletonDefinition& rig, const SkeletonState& body,
                                           const SkeletonDefinition& prop, const SkeletonState& model) {
    const auto segment = [](const SkeletonState& state, const EdgeDefinition& edge) {
        return Segment{state.nodes[edge.first].current, state.nodes[edge.second].current};
    };
    for (const auto& limb : rig.edges) {
        if (!limb.collidable) continue;
        const auto strike = segment(body, limb);
        for (const auto& edge : prop.edges) {
            auto surface = segment(model, edge);
            const auto hit = intersect_segments(strike, surface);
            if (!hit) continue;
            surface.start.z = surface.end.z = 0;
            const auto size = length(surface.start - surface.end);
            const float t = size <= 1.e-6f ? .5f : std::clamp(length(surface.start - *hit) / size, 0.f, 1.f);
            return PrimitiveImpact{edge.first, edge.second, t};
        }
    }
    return {};
}

void break_primitive(WorldPrimitive& prop, const SkeletonDefinition& rig, PrimitiveImpact hit, Vector3 impulse) {
    auto& nodes = prop.skeleton.nodes;
    for (NodeId i = 0; i < rig.nodes.size(); ++i) {
        if (!rig.nodes[i].collidable) continue;
        auto& sample = nodes[i];
        sample.previous = midpoint(sample.previous, sample.current);
    }
    const auto displace = [&](NodeId id, float weight) {
        const auto& point = rig.nodes[id];
        if (point.fixed) return;
        if (point.mass <= 0) throw std::invalid_argument("Zero primitive impulse mass");
        auto delta = impulse * (weight / point.mass);
        delta.z = 0;
        nodes[id].current = nodes[id].current + delta;
    };
    displace(hit.first, 1.f - hit.fraction);
    displace(hit.second, hit.fraction);
    prop.lifetime = 150;
    prop.struck = prop.skeleton.ragdoll = true;
}

std::string impact_sound(const AuthoredElement& object, SimulationRandom& random) {
    std::istringstream input(object.text("Sounds"));
    std::vector<std::string> sounds;
    for (std::string sound; std::getline(input, sound, '|');)
        if (!sound.empty()) sounds.push_back(sound);
    return sounds.empty() ? std::string{} : sounds[random.index(sounds.size())];
}

bool can_pursue(const WorldActor& actor) {
    return actor.visible && actor.movement.enabled && !actor.movement.skeleton.ragdoll;
}

enum class Pursuit { idle, start, cancel, capture };

Pursuit update_contact(std::map<ActorId, unsigned>& timers, ActorId target, bool close) {
    if (!close) return timers.erase(target) ? Pursuit::cancel : Pursuit::idle;
    constexpr unsigned charge_ticks = 21;
    auto [timer, started] = timers.try_emplace(target, charge_ticks);
    if (started) return Pursuit::start;
    auto& remaining = timer->second;
    if (remaining && --remaining == 0) return Pursuit::capture;
    return Pursuit::idle;
}

}

void SimulationWorld::collide_primitives(WorldActor& target) {
    auto& actor = target.movement;
    if (actor.dead) return;
    const auto bounds = actor_query_bounds(assets_, actor);
    for (auto& prop : state_.primitives) {
        if (prop.struck || !state_.runners[prop.runner].enabled) continue;
        const auto& object = level_.runners[prop.runner];
        if (object.authored.integer("Type")) continue;
        const auto& rig = level_.primitive_skeletons.at(object.name);
        const auto origin = prop.skeleton.nodes[rig.require("NPivot")].current;
        if (!bounds.intersects({origin.x - 200, origin.y - 200, 400, 400})) continue;
        const auto hit = find_impact(assets_.skeleton, actor.skeleton, rig, prop.skeleton);
        if (!hit) continue;

        const auto& pivot = actor.skeleton.nodes[assets_.skeleton.require("NPivot")];
        break_primitive(prop, rig, *hit, (pivot.current - pivot.previous) * object.authored.number("Impuls", 30.f));
        auto env = movement_environment(target);
        collide_actor_with_model(env, actor, 2);
        emit(WorldNoticeKind::effect, "primitive-strike", actor.id, prop.runner);
        const auto sound = impact_sound(object.authored, state_.random);
        if (!sound.empty()) emit(WorldNoticeKind::sound, sound, {}, prop.runner);
    }
}

void SimulationWorld::activate_area(EntityId area, WorldActor& source) {
    const auto& region = level_.runners[area].authored;
    if (region.text("Type") != "Catch") return;
    auto& zone = state_.runners[area];
    const auto names = profile(source.movement.id).text("Arrests");
    zone.active = false;
    if (names.empty()) {
        zone.enabled = false;
        return;
    }
    auto& eligible = state_.arrest_targets[area];
    eligible.clear();
    const auto center = assets_.skeleton.require("COM");
    const auto origin = source.movement.skeleton.nodes[center].current.x;
    const bool reversed = source.movement.playback.direction < 0;
    for (const auto& candidate : state_.actors) {
        const auto& actor = candidate.movement;
        if (!names_target(names, actor.name)) continue;
        const float gap = origin - actor.skeleton.nodes[center].current.x;
        if ((gap < 0) != reversed || source.movement.playback.direction == 0) continue;
        if (std::abs(gap) > region.number("Distance", 200)) eligible.push_back(actor.id);
    }
    zone.active = !eligible.empty();
}

void SimulationWorld::deactivate_area(EntityId area) {
    if (level_.runners[area].authored.text("Type") != "Catch") return;
    state_.runners[area].active = false;
    state_.arrest_targets.erase(area);
}

void SimulationWorld::arrest(EntityId area, WorldActor& source) {
    const auto group = state_.arrest_targets.find(area);
    if (group == state_.arrest_targets.end()) return;
    if (std::ranges::find(group->second, controlled_) == group->second.end()) return;
    const auto captor = source.movement.id;
    state_.camera.follow = captor;
    apply_outcome(WorldOutcome::captured, controlled_, 60);
    emit(WorldNoticeKind::effect, "arrest", captor, area, static_cast<int>(controlled_));
}

void SimulationWorld::update_catching(WorldActor& source) {
    const auto id = source.movement.id;
    const auto names = profile(id).text("Murders");
    if (names.empty()) return;
    const auto& playback = source.movement.playback;
    const bool locked = !playback.move.empty() && std::ranges::any_of(
        assets_.rules.moves.at(playback.move).intervals, [&](const auto& rule) {
            return rule.locked && rule.active(current_move_frame(playback));
        });
    const auto in_range = [&](const WorldActor& target) {
        if (locked || !can_pursue(source) || !can_pursue(target)) return false;
        const auto center = assets_.skeleton.require("COM");
        auto separation = target.movement.skeleton.nodes[center].current - source.movement.skeleton.nodes[center].current;
        separation.z = 0;
        separation.y *= 2.f;
        return length(separation) < 250.f;
    };
    for (auto& target : state_.actors) {
        const auto other = target.movement.id;
        if (!names_target(names, target.movement.name)) continue;
        const auto notify = [&](std::string effect) {
            emit(WorldNoticeKind::effect, std::move(effect), id, {}, static_cast<int>(other));
        };
        switch (update_contact(source.taser_timers, other, in_range(target))) {
            case Pursuit::idle: break;
            case Pursuit::start: notify("taser-charge"); break;
            case Pursuit::cancel: notify("taser-stop"); break;
            case Pursuit::capture:
                kill_actor(target.movement, movement_notices_);
                notify("taser-capture");
                if (other == controlled_) apply_outcome(WorldOutcome::captured, other, 60);
                else if (id == controlled_) apply_outcome(WorldOutcome::won, id, 60);
                break;
        }
    }
}

}