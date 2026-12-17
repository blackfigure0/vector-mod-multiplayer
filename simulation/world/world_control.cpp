#include "world.hpp"
#include "movement/crouch_rules.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace multiplayer::simulation {

bool valid_world_control(WorldControl control) noexcept {
    if (!std::isfinite(control.value)) return false;
    switch (control.kind) {
    case WorldControlKind::speed_bonus: return control.value >= -.75f && control.value <= 1;
    case WorldControlKind::break_glass: return control.value >= 0 && control.value < 100000 && std::floor(control.value) == control.value;
    case WorldControlKind::close_exit:
    case WorldControlKind::pause:
    case WorldControlKind::crouch_enabled: return control.value == 0 || control.value == 1;
    case WorldControlKind::hit:
    case WorldControlKind::caught: return control.value == 0;
    default: return false;
    }
}

void SimulationWorld::control(WorldControl command) {
    if (!valid_world_control(command)) throw std::invalid_argument("Invalid world control");
    auto& target = actor(controlled_);
    switch (command.kind) {
    case WorldControlKind::break_glass: {
        const auto id = static_cast<EntityId>(command.value);
        if (id >= level_.runners.size() || level_.runners[id].kind != RunnerKind::trigger
            || level_.runners[id].authored.text("Statistic") != "Glass") throw std::invalid_argument("Invalid shared glass trigger");
        fire(id, "Collision");
        break;
    }
    case WorldControlKind::close_exit:
        if (!options_.shared_stage) throw std::invalid_argument("Exit closure requires a shared stage");
        if (!state_.control.exit_closed) {
            state_.control.exit_closed = true;
            state_.control.escaped = command.value != 0;
            state_.control.exit_tick = state_.tick;
            for (const auto& door : exits_) {
                if (door.trigger) fire(*door.trigger, "Collision");
                else emit(WorldNoticeKind::sound, "door_close");
            }
        }
        break;
    case WorldControlKind::speed_bonus: state_.control.speed_bonus = command.value; break;
    case WorldControlKind::pause: state_.control.paused = command.value != 0; break;
    case WorldControlKind::crouch_enabled:
        state_.control.crouch_enabled = command.value != 0;
        if (!state_.control.crouch_enabled) state_.control.crouching = false;
        break;
    case WorldControlKind::hit:
        if (!target.movement.dead && state_.outcome == WorldOutcome::running) {
            auto environment = movement_environment(target);
            hit_actor(environment, target.movement);
        }
        break;
    case WorldControlKind::caught:
        if (!target.movement.dead && state_.outcome == WorldOutcome::running) {
            ragdoll_actor(target.movement);
            apply_outcome(WorldOutcome::captured, controlled_, 60);
        }
        break;
    }
}

void SimulationWorld::prepare_exits() {
    for (const auto& finish : level_.runners) {
        if (finish.kind != RunnerKind::trigger || finish.name != "TriggerVictory") continue;
        const auto bounds = initial_runner_geometry(finish).bounds;
        ExitDoor door{{bounds.x + std::min(120.f, bounds.width), bounds.y, 50.f, bounds.height}, {}};
        float nearest = 750.f;
        for (const auto& trigger : level_.runners) {
            if (trigger.kind != RunnerKind::trigger || trigger.name != "TriggerDoor") continue;
            const auto distance = std::hypot(trigger.position.x - bounds.x, trigger.position.y - bounds.y);
            if (distance >= nearest || std::abs(trigger.position.y - bounds.y) > 160.f) continue;
            const auto model = std::ranges::find_if(level_.runners, [&](const auto& runner) {
                return runner.object == trigger.object && runner.kind == RunnerKind::model && runner.name == "door_3";
            });
            if (model == level_.runners.end()) continue;
            nearest = distance;
            door = {{model->position.x, model->position.y, 50.f, 300.f}, trigger.id};
        }
        exits_.push_back(door);
    }
}

void SimulationWorld::collide_exit(WorldActor& target) {
    auto& movement = target.movement;
    auto& control = state_.control;
    if (control.escaped || movement.dead || movement.skeleton.ragdoll) return;
    const auto& center = movement.skeleton.nodes[assets_.skeleton.require("COM")];
    for (const auto& door : exits_) {
        const auto& panel = door.panel;
        if (center.current.y < panel.y || center.current.y > panel.y + panel.height) continue;
        const auto direction = movement.playback.direction;
        const auto face = direction > 0 ? panel.x : panel.x + panel.width;
        const auto gap = (face - center.current.x) * direction;
        constexpr float contact_distance = 48.f;
        if (gap > contact_distance || (gap < -panel.width && (face - center.previous.x) * direction < 0)) continue;
        translate_move(movement.skeleton, movement.playback, {direction * (gap - contact_distance), 0, 0});
        if (control.door_impact) return;
        control.door_impact = true;
        control.crouching = false;
        movement.allow_input = movement.script_input = false;
        movement.delayed_reaction.reset();
        movement.playing_reaction.reset();
        for (auto& node : movement.skeleton.nodes) node.previous.x = node.current.x;
        force_actor_move(assets_, movement, "Loose", false, 20);
        return;
    }
}

void SimulationWorld::start_crouch() {
    auto& control = state_.control;
    const auto& movement = actor(controlled_).movement;
    const auto description = describe_actor(assets_, movement);
    if (!control.crouch_enabled || control.crouching || state_.tick < control.crouch_ready || !description.active
        || description.blocked || description.cutscene || (!description.run_group && !grounded_crouch(movement.playback.move, description.run_window))) return;
    control.crouching = true; control.crouch_started = state_.tick; control.crouch_ready = state_.tick + crouch_interval_ticks;
    control.crouch_animation = movement.playback.move; control.crouch_direction = movement.playback.direction;
}

bool SimulationWorld::advance_control() {
    auto& control = state_.control;
    if (control.paused) {
        ++control.paused_ticks;
        for (auto& actor : state_.actors)
            if (actor.release_tick >= state_.tick && actor.release_tick != std::numeric_limits<std::uint64_t>::max()) ++actor.release_tick;
        ++control.speed_transition_tick;
        if (control.crouching) ++control.crouch_started;
        if (control.crouch_ready > state_.tick) ++control.crouch_ready;
        ++state_.tick;
        return false;
    }
    auto& movement = actor(controlled_).movement;
    if (control.crouching) {
        const auto description = describe_actor(assets_, movement);
        if (movement.playback.move == "RunForward" || movement.playback.move == "RunFast")
            control.crouch_animation = movement.playback.move;
        if (state_.tick >= control.crouch_started + crouch_ticks) control.crouching = false;
        else if (!description.active || description.blocked || description.cutscene || movement.playback.move != control.crouch_animation
            || movement.playback.direction != control.crouch_direction || state_.outcome != WorldOutcome::running) {
            control.crouching = false; control.crouch_ready = state_.tick + crouch_recovery_ticks;
        }
    }
    const auto target = 1.f + control.speed_bonus;
    if (target != control.speed_target) {
        const bool immediate = target < 1.f || target >= 1.2f || control.speed_target >= 1.2f || control.speed_target < 1.f;
        control.speed_from = immediate ? target : control.speed_applied;
        control.speed_target = target;
        control.speed_transition_tick = state_.tick;
    }
    const auto fraction = std::min(static_cast<float>(state_.tick - control.speed_transition_tick) / 36.f, 1.f);
    control.speed_applied = std::lerp(control.speed_from, control.speed_target, fraction * fraction * (3.f - 2.f * fraction));
    movement.run_multiplier = control.speed_applied;
    return true;
}

}