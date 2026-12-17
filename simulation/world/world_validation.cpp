#include "world.hpp"
#include "movement/crouch_rules.hpp"
#include "authority/checkpoint.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace multiplayer::simulation {
namespace {

void require_checkpoint(bool condition) {
    if (!condition) throw std::invalid_argument("Invalid world checkpoint state");
}

void validate_scalar(const ScriptScalar& value) {
    if (const auto* number = std::get_if<float>(&value)) require_checkpoint(std::isfinite(*number));
    if (const auto* text = std::get_if<std::string>(&value)) require_checkpoint(text->size() <= 16384);
}

}

void SimulationWorld::restore(const WorldState& state) {
    require_checkpoint(state.tick <= 60ull * 60 * 24 * 60);
    require_checkpoint(valid_world_control({WorldControlKind::speed_bonus, state.control.speed_bonus}) && state.control.speed_transition_tick <= state.tick);
    require_checkpoint(state.control.paused_ticks <= state.tick);
    require_checkpoint(state.control.exit_tick <= state.tick && !(state.control.escaped && state.control.door_impact)
        && (state.control.exit_closed ? options_.shared_stage
            : !state.control.escaped && !state.control.door_impact && state.control.exit_tick == 0));
    require_checkpoint(state.control.crouch_started <= state.tick && state.control.crouch_ready <= state.tick + crouch_interval_ticks
        && (state.control.crouch_direction == 1 || state.control.crouch_direction == -1)
        && (state.control.crouch_animation.empty() || assets_.moves.contains(state.control.crouch_animation)));
    if (state.control.crouching) require_checkpoint(state.control.crouch_enabled && !state.control.crouch_animation.empty()
        && state.tick <= state.control.crouch_started + crouch_ticks);
    for (const auto speed : {state.control.speed_from, state.control.speed_target, state.control.speed_applied})
        require_checkpoint(std::isfinite(speed) && speed >= .25f && speed <= 2);
    require_checkpoint(state.runners.size() == level_.runners.size() && state.actors.size() == level_.models.size() &&
        state.triggers.size() == programs_.size() && state.primitives.size() == state_.primitives.size());
    const auto actor_id = [&](ActorId id) { require_checkpoint(id > 0 && id <= state.actors.size()); };
    const auto runner_id = [&](EntityId id) { require_checkpoint(id < level_.runners.size()); };
    const auto runner_kind = [&](EntityId id, RunnerKind kind) { runner_id(id); require_checkpoint(level_.runners[id].kind == kind); };
    require_checkpoint(state.presentation.size() <= 512);
    std::uint64_t presentation_sequence{}, presentation_tick{};
    for (const auto& event : state.presentation) {
        require_checkpoint(event.sequence > presentation_sequence && event.sequence <= state.presentation_sequence
            && event.tick >= presentation_tick && event.tick <= state.tick - state.control.paused_ticks
            && event.notice.tick <= state.tick && (event.notice.kind == WorldNoticeKind::sound || event.notice.kind == WorldNoticeKind::message
                || event.notice.kind == WorldNoticeKind::effect || event.notice.kind == WorldNoticeKind::primitive_animation));
        if (event.notice.kind == WorldNoticeKind::primitive_animation) {
            require_checkpoint(event.notice.runner.has_value() && assets_.moves.contains(event.notice.text) && event.notice.value >= -1);
            runner_id(*event.notice.runner);
            require_checkpoint(level_.runners[*event.notice.runner].kind == RunnerKind::model);
        }
        if (event.notice.actor) actor_id(*event.notice.actor);
        if (event.notice.runner) runner_id(*event.notice.runner);
        require_checkpoint(event.notice.parameters.size() <= 32 && event.notice.text.size() <= 4096);
        presentation_sequence = event.sequence; presentation_tick = event.tick;
    }
    const auto platform_id = [&](EntityId id) {
        runner_id(id);
        require_checkpoint(level_.runners[id].kind == RunnerKind::platform || level_.runners[id].kind == RunnerKind::trapezoid);
    };
    const auto reaction_id = [&](const std::optional<ReactionId>& id) {
        if (id) require_checkpoint(*id < assets_.rules.reactions.size());
    };
    const auto playback = [&](const SkeletonDefinition& definition, const MovePlaybackState& move) {
        require_checkpoint(move.direction == 1 || move.direction == -1);
        if (move.move.empty()) {
            require_checkpoint(!move.playing && move.frames.empty() && move.buffer.empty() && move.target_path.empty() && move.velocities.empty());
        } else {
            const auto found = assets_.moves.find(move.move);
            require_checkpoint(found != assets_.moves.end());
            validate_playback_state(definition, found->second, move);
        }
    };
    const auto detector = [&](const DetectorState& detector) {
        for (const auto* segment : {&detector.current, &detector.previous, &detector.perpendicular})
            require_checkpoint(finite(segment->start) && finite(segment->end));
        require_checkpoint(finite(detector.delta));
        if (detector.platform) platform_id(*detector.platform);
        for (const auto id : detector.memberships) platform_id(id);
    };
    for (std::size_t index = 0; index < state.runners.size(); ++index) {
        const auto& runner = state.runners[index];
        require_checkpoint(runner.effect_sequence <= state.presentation_sequence && runner.effect_tick <= state.tick - state.control.paused_ticks);
        if (runner.effect_sequence) require_checkpoint(level_.runners[index].kind == RunnerKind::animation || level_.runners[index].kind == RunnerKind::particle);
        require_checkpoint(finite(runner.position) && finite(runner.velocity) && finite(runner.scale) &&
            std::isfinite(runner.width) && std::isfinite(runner.height) && std::isfinite(runner.right_height) &&
            runner.width >= 0 && runner.height >= 0 && runner.right_height >= 0);
        for (const auto channel : runner.color) require_checkpoint(std::isfinite(channel) && channel >= 0 && channel <= 1);
    }
    for (std::size_t i = 0; i < state.actors.size(); ++i) {
        const auto& actor = state.actors[i];
        const auto& movement = actor.movement;
        require_checkpoint(std::isfinite(movement.run_multiplier) && movement.run_multiplier >= .25f && movement.run_multiplier <= 2);
        require_checkpoint(movement.slope_slowdown <= slope_slowdown_ticks);
        require_checkpoint(movement.id == i + 1 && movement.name == level_.models[i].text("Name") &&
            movement.ai == level_.models[i].integer("AI"));
        validate_skeleton(assets_.skeleton, movement.skeleton);
        playback(assets_.skeleton, movement.playback);
        detector(movement.horizontal); detector(movement.vertical);
        require_checkpoint(movement.input.key >= ActionKey::none && movement.input.key <= ActionKey::right && movement.input.age <= 22);
        require_checkpoint(finite(movement.old_platform_speed) && finite(movement.quad_velocity) && finite(movement.previous_quad_velocity));
        if (movement.platform_speed) require_checkpoint(finite(*movement.platform_speed));
        if (movement.bound_platform) platform_id(*movement.bound_platform);
        reaction_id(movement.playing_reaction); reaction_id(movement.delayed_reaction);
        for (const auto& membership : movement.belongs) {
            platform_id(membership.platform);
            require_checkpoint(membership.detector == DetectorType::horizontal || membership.detector == DetectorType::vertical);
        }
        for (const auto id : movement.active_areas) runner_kind(id, RunnerKind::area);
        for (const auto id : actor.active_triggers) runner_kind(id, RunnerKind::trigger);
        for (const auto id : actor.collected_items) runner_kind(id, RunnerKind::item);
        for (const auto id : actor.collected_tricks) {
            runner_kind(id, RunnerKind::area); require_checkpoint(level_.runners[id].authored.text("Type") == "Trick");
        }
        for (const auto [id, ticks] : actor.taser_timers) { actor_id(id); require_checkpoint(ticks <= 21); }
    }
    for (std::size_t i = 0; i < state.primitives.size(); ++i) {
        const auto& primitive = state.primitives[i];
        require_checkpoint(primitive.runner == state_.primitives[i].runner);
        runner_kind(primitive.runner, RunnerKind::model);
        const auto& definition = level_.primitive_skeletons.at(level_.runners[primitive.runner].name);
        validate_skeleton(definition, primitive.skeleton);
        playback(definition, primitive.playback);
        if (primitive.requested_move) require_checkpoint(assets_.moves.contains(*primitive.requested_move));
        require_checkpoint(primitive.requested_frame >= -1 && primitive.requested_frame <= 100'000 && primitive.lifetime <= 150);
    }
    for (const auto& [id, trigger] : state.triggers) {
        require_checkpoint(programs_.contains(id));
        const auto& variables = programs_.at(id).variables;
        require_checkpoint(variables.size() == trigger.variables.size());
        for (const auto& [name, variable] : trigger.variables) {
            require_checkpoint(variables.contains(name) && variable.formula.size() <= 8192);
            validate_scalar(variable.scalar);
        }
        for (const auto& [key, value] : trigger.watched_values) validate_scalar(value);
    }
    const auto progress = [&](auto&& recurse, const TriggerProgram& program, const ScriptProgress& action, unsigned depth) -> void {
        require_checkpoint(depth <= 64 && action.action < program.actions.size() && action.cursor <= action.children.size() &&
            action.elapsed <= 360'001 && action.duration <= 360'000);
        const auto& definition = program.actions[action.action];
        require_checkpoint(action.children.size() <= definition.children.size());
        for (const auto& child : action.children) {
            require_checkpoint(std::ranges::find(definition.children, child.action) != definition.children.end());
            recurse(recurse, program, child, depth + 1);
        }
    };
    const auto job = [&](const ScriptJob& job) {
        require_checkpoint(programs_.contains(job.trigger) && job.cursor <= job.actions.size());
        for (const auto& action : job.actions) progress(progress, programs_.at(job.trigger), action, 0);
    };
    for (const auto& pending : state.pending_jobs) job(pending);
    for (const auto& delayed : state.delayed_jobs) job(delayed);
    require_checkpoint(state.transformations.size() <= 100'000);
    for (const auto& active : state.transformations) {
        require_checkpoint(active.definition < transformations_.size());
        runner_id(active.runner);
        const auto& definition = transformations_[active.definition];
        require_checkpoint(definition.runner ? active.runner == *definition.runner : in_object(active.runner, definition.object, true));
        require_checkpoint(active.motions.size() == definition.motions.size());
        require_checkpoint(active.colors.size() == definition.colors.size());
        for (std::size_t index = 0; index < active.colors.size(); ++index) {
            require_checkpoint(active.colors[index].frame <= definition.colors[index].frames);
            for (const auto channel : active.colors[index].start)
                require_checkpoint(std::isfinite(channel) && channel >= 0 && channel <= 1);
        }
        for (std::size_t index = 0; index < active.motions.size(); ++index) {
            const auto& motion = active.motions[index];
            const auto& source = definition.motions[index];
            require_checkpoint(motion.interval <= source.intervals.size() && motion.remaining_cycles >= -1 &&
                motion.remaining_cycles <= source.cycles && motion.delay <= 360'000);
            if (motion.interval < source.intervals.size())
                require_checkpoint(motion.step < source.intervals[motion.interval].steps.size() &&
                    motion.delay <= source.intervals[motion.interval].delay);
            else require_checkpoint(motion.step == 0 && motion.delay == 0);
        }
    }
    for (const auto& [id, targets] : state.arrest_targets) {
        runner_kind(id, RunnerKind::area);
        for (const auto target : targets) actor_id(target);
    }
    require_checkpoint(finite(state.camera.current) && finite(state.camera.previous) && finite(state.camera.target_current) &&
        finite(state.camera.target_previous) && std::isfinite(state.camera.zoom) && state.camera.zoom > 0 &&
        std::isfinite(state.camera.fluency) && state.camera.fluency >= 0 && std::isfinite(state.camera.max_speed) && state.camera.max_speed >= 0);
    if (state.camera.follow) actor_id(*state.camera.follow);
    if (state.outcome_actor) actor_id(*state.outcome_actor);
    require_checkpoint(state.outcome >= WorldOutcome::running && state.outcome <= WorldOutcome::captured && state.outcome_delay <= 360'000);
    state_ = state;
    notices_.clear(); movement_notices_.clear(); processing_jobs_ = false; action_budget_ = 0;
}

}