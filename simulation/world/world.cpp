#include "world.hpp"
#include "movement/crouch_rules.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace multiplayer::simulation {

void SimulationWorld::select_coin_spawns() {
    if (!std::isfinite(options_.coin_spawn_chance) || options_.coin_spawn_chance < 0 || options_.coin_spawn_chance > 1)
        throw std::invalid_argument("Invalid world coin spawn chance");
    std::map<int, std::vector<EntityId>> groups;
    for (const auto& runner : level_.runners) {
        if (runner.kind != RunnerKind::item || runner.authored.integer("Type") != 1) continue;
        if (runner.authored.integer("Score") <= 0) throw std::invalid_argument("Invalid authored coin value");
        state_.runners[runner.id].active = state_.runners[runner.id].enabled = false;
        if (runner.factor == 1) groups[runner.authored.integer("GroupId")].push_back(runner.id);
    }
    auto random = state_.random;
    const auto shuffle = [&](auto& values) {
        for (auto size = values.size(); size > 1; --size) std::swap(values[size - 1], values[random.index(size)]);
    };
    std::vector<int> order;
    for (auto& [group, candidates] : groups) { order.push_back(group); shuffle(candidates); }
    shuffle(order);
    auto remaining = level_.coin_budget;
    while (remaining > 0) {
        bool selected = false;
        for (const auto group : order) {
            auto& candidates = groups.at(group);
            const auto found = std::find_if(candidates.begin(), candidates.end(), [&](EntityId id) {
                return level_.runners[id].authored.integer("Score") <= remaining;
            });
            if (found == candidates.end()) continue;
            const auto id = *found;
            candidates.erase(found);
            remaining -= level_.runners[id].authored.integer("Score");
            selected = true;
            const auto spawn = options_.coin_spawn_chance >= 1.f ||
                (options_.coin_spawn_chance > 0 && random.index(1'000'000) < static_cast<std::size_t>(options_.coin_spawn_chance * 1'000'000.f));
            state_.runners[id].active = state_.runners[id].enabled = spawn;
        }
        if (!selected) break;
    }
}

SimulationWorld::SimulationWorld(const SimulationAssets& assets, const LevelAssets& level, WorldOptions options)
    : assets_(assets), level_(level), options_(std::move(options)) {
    if (level.models.empty() || level.models.size() > 64) throw std::invalid_argument("Invalid world actor profiles");
    state_.random.state = options_.seed;
    state_.runners = create_runner_states(level_);
    select_coin_spawns();
    transformations_ = compile_transformations(level_);
    compile_triggers();
    if (options_.shared_stage) prepare_exits();
    for (const auto& model : level_.models) {
        const auto id = static_cast<ActorId>(state_.actors.size() + 1);
        WorldActor actor;
        actor.movement = create_actor(assets_, id, model.text("Name"));
        actor.movement.ai = model.integer("AI");
        actor.movement.allow_tricks = model.integer("Trick") > 0;
        if ((!options_.controlled_model.empty() && model.text("Name") == options_.controlled_model) ||
            (options_.controlled_model.empty() && model.integer("Type") != 0)) controlled_ = id;
        state_.actors.push_back(std::move(actor));
    }
    if (controlled_ == 0) throw std::invalid_argument("No controlled actor in level");
    for (auto& actor : state_.actors) {
        const auto spawn_name = profile(actor.movement.id).text("BirthSpawn");
        if (spawn_name.empty() && actor.movement.id != controlled_) {
            actor.movement.enabled = false;
            actor.release_tick = std::numeric_limits<std::uint64_t>::max();
            continue;
        }
        const auto found = std::find_if(level_.runners.begin(), level_.runners.end(), [&](const auto& runner) {
            return runner.kind == RunnerKind::spawn && runner.name == spawn_name;
        });
        if (found == level_.runners.end()) {
            if (actor.movement.id == controlled_) throw std::invalid_argument("Missing controlled actor spawn: " + spawn_name);
            actor.movement.enabled = false;
            actor.release_tick = std::numeric_limits<std::uint64_t>::max();
            continue;
        }
        spawn(actor.movement.id, found->id, true);
    }
    create_primitives();
    const auto camera = std::find_if(level_.runners.begin(), level_.runners.end(), [](const auto& runner) {
        return runner.kind == RunnerKind::camera;
    });
    if (camera != level_.runners.end()) state_.camera.current = state_.camera.previous = camera->position;
    state_.camera.target_current = state_.camera.target_previous = state_.camera.current;
    for (const auto& [id, program] : programs_) fire(id, "OnStartGame");
}

WorldActor* SimulationWorld::model(std::string_view name) {
    if (name.empty()) return nullptr;
    for (auto& actor : state_.actors) if (actor.movement.name == name) return &actor;
    throw std::invalid_argument("Unknown scripted actor: " + std::string(name));
}

WorldActor& SimulationWorld::actor(ActorId id) {
    if (id == 0 || id > state_.actors.size()) throw std::invalid_argument("Invalid world actor identity");
    return state_.actors[id - 1];
}

const AuthoredElement& SimulationWorld::profile(ActorId id) const { return level_.models.at(id - 1); }

void SimulationWorld::withdraw(ActorId id) {
    auto& target = actor(id);
    target = {};
    target.movement = create_actor(assets_, id, profile(id).text("Name"));
    target.movement.ai = profile(id).integer("AI");
    target.movement.allow_tricks = profile(id).integer("Trick") > 0;
    target.movement.enabled = false;
    target.release_tick = std::numeric_limits<std::uint64_t>::max();
}

void SimulationWorld::spawn(ActorId id, EntityId spawn_id, bool initial) {
    const auto& definition = level_.runners.at(spawn_id);
    if (definition.kind != RunnerKind::spawn) throw std::invalid_argument("Script target is not a spawn");
    withdraw(id);
    auto& target = actor(id);
    if ((!options_.simulate_npcs || (options_.suppress_pursuer && target.movement.name == "Hunter")) && id != controlled_) return;
    target.movement.enabled = true;
    position_skeleton(assets_.skeleton, target.movement.skeleton, state_.runners[spawn_id].position);
    reset_detector(target.movement.horizontal, target.movement.skeleton.nodes[assets_.skeleton.require("DetectorH")].current);
    reset_detector(target.movement.vertical, target.movement.skeleton.nodes[assets_.skeleton.require("DetectorV")].current);
    std::stringstream source(definition.authored.text("Animation"));
    std::string move, frame, reverse;
    std::getline(source, move, '|'); std::getline(source, frame, '|'); std::getline(source, reverse, '|');
    int start{};
    if (!frame.empty()) {
        const auto parsed = std::from_chars(frame.data(), frame.data() + frame.size(), start);
        if (parsed.ec != std::errc{} || parsed.ptr != frame.data() + frame.size()) throw std::invalid_argument("Invalid spawn animation frame");
    }
    if (!move.empty()) force_actor_move(assets_, target.movement, move, reverse == "1",
        start < 0 ? std::nullopt : std::optional<unsigned>(static_cast<unsigned>(start)));
    const auto delay = initial ? profile(id).number("Time") * 60.f : 0.f;
    if (delay < 0 || delay > 360'000) throw std::invalid_argument("Invalid actor release delay");
    target.release_tick = state_.tick + static_cast<std::uint64_t>(std::ceil(delay));
    target.visible = delay == 0;
}

void SimulationWorld::emit(WorldNoticeKind kind, std::string text, std::optional<ActorId> actor,
                            std::optional<EntityId> runner, int value) {
    notices_.push_back({state_.tick, kind, actor, runner, std::move(text), value, {}});
    if (kind == WorldNoticeKind::runner_execution || kind == WorldNoticeKind::effect || kind == WorldNoticeKind::sound
        || kind == WorldNoticeKind::message || kind == WorldNoticeKind::primitive_animation) {
        if (state_.presentation_sequence == UINT64_MAX) throw std::runtime_error("World presentation event counter exhausted");
        const auto sequence = ++state_.presentation_sequence;
        const auto tick = state_.tick - state_.control.paused_ticks;
        if (kind == WorldNoticeKind::runner_execution) {
            if (!runner) throw std::logic_error("World effect has no authored runner");
            state_.runners.at(*runner).effect_sequence = sequence;
            state_.runners.at(*runner).effect_tick = tick;
        } else {
            state_.presentation.push_back({sequence, tick, notices_.back()});
            while (state_.presentation.size() > 512) state_.presentation.pop_front();
        }
    }
}

bool SimulationWorld::in_object(EntityId runner, std::uint32_t object, bool recursive) const {
    auto current = level_.runners.at(runner).object;
    for (;;) {
        if (current == object) return true;
        const auto parent = level_.objects.at(current).parent;
        if (!recursive || !parent) return false;
        current = *parent;
    }
}

void SimulationWorld::press(ActorId id, ActionKey key) {
    auto& target = actor(id);
    if (key == ActionKey::pause || key == ActionKey::resume) {
        if (options_.allows_pause && id == controlled_) state_.control.paused = key == ActionKey::pause;
        return;
    }
    if (state_.control.paused || !target.movement.allow_input || target.movement.dead || state_.outcome != WorldOutcome::running) return;
    if (key == ActionKey::crouch) {
        if (id == controlled_) start_crouch();
        return;
    }
    if (state_.control.crouching) {
        state_.control.crouching = false;
        state_.control.crouch_ready = state_.tick + crouch_recovery_ticks;
    }
    if (id == controlled_ && target.movement.playback.move == "WallRun" && key != ActionKey::none)
        state_.wall_input = true;
    target.movement.input.press(key);
    target.movement.script_input = false;
    const char* text = key == ActionKey::up ? "Up" : key == ActionKey::down ? "Down"
        : key == ActionKey::left ? "Left" : key == ActionKey::right ? "Right" : "";
    const auto active = target.active_triggers;
    for (const auto trigger : active) fire(trigger, "KeyPressed", id, text);
}

namespace {

Vector3 bounded_step(Vector3 origin, Vector3 desired, float limit) {
    const auto delta = desired - origin;
    const auto speed = length(delta);
    return speed > limit ? origin + delta * (limit / speed) : desired;
}

Vector3 follow_position(const WorldCamera& camera) {
    constexpr float attraction = .15f;
    const auto coast = camera.current + (camera.current - camera.previous);
    const auto matched = camera.current + camera.target_current - camera.target_previous;
    const auto pull = (matched - coast) + (camera.target_current - coast) * attraction;
    const auto steering = bounded_step({}, {pull.x, pull.y, 0}, camera.fluency);
    return bounded_step(camera.current, coast + steering, camera.max_speed);
}

}

void SimulationWorld::advance_camera() {
    auto& view = state_.camera;
    if (view.follow) {
        const auto& body = actor(*view.follow).movement.skeleton;
        const auto& anchor = body.nodes[assets_.skeleton.require("Camera")];
        view.target_previous = anchor.previous;
        view.target_current = anchor.current;
    }
    const auto next = follow_position(view);
    view.previous = view.current;
    view.current = next;
}

void SimulationWorld::collect_items(WorldActor& target) {
    if (profile(target.movement.id).integer("Item") == 0 || target.movement.dead) return;
    const auto com = target.movement.skeleton.nodes[assets_.skeleton.require("COM")].current;
    for (const auto& item : level_.runners) {
        if (item.kind != RunnerKind::item || item.factor != 1 || !state_.runners[item.id].enabled
            || !state_.runners[item.id].active || target.collected_items.contains(item.id)) continue;
        const auto position = state_.runners[item.id].position;
        const auto delta = com - position;
        if (std::sqrt(delta.x * delta.x + delta.y * delta.y) >= item.authored.number("Radius", 80.f)) continue;
        target.collected_items.insert(item.id);
        if (item.authored.integer("Type") == 0) ++target.bonuses; else ++target.coins;
        state_.runners[item.id].active = false;
        emit(WorldNoticeKind::item, item.authored.integer("Type") == 0 ? "bonus" : "coin", target.movement.id, item.id,
             item.authored.integer("Score"));
    }
}

void SimulationWorld::apply_outcome(WorldOutcome outcome, ActorId id, unsigned delay) {
    if (state_.outcome != WorldOutcome::running) return;
    state_.outcome = outcome;
    state_.outcome_actor = id;
    state_.outcome_delay = delay;
    actor(id).movement.allow_input = false;
    if (outcome == WorldOutcome::dead || outcome == WorldOutcome::captured)
        kill_actor(actor(id).movement, movement_notices_);
    else if (outcome == WorldOutcome::lost) {
        actor(id).movement.dead = true;
        actor(id).movement.death_ticks = 120;
    }
    emit(WorldNoticeKind::outcome, {}, id, {}, static_cast<int>(outcome));
}

void SimulationWorld::tick() {
    notices_.clear();
    movement_notices_.clear();
    action_budget_ = 0;
    if (!advance_control()) return;
    const auto presentation_tick = state_.tick - state_.control.paused_ticks;
    while (!state_.presentation.empty() && presentation_tick - state_.presentation.front().tick > 600)
        state_.presentation.pop_front();
    advance_transformations();
    advance_camera();
    tick_delayed_jobs();
    for (auto& target : state_.actors) {
        if (state_.tick < target.release_tick || !target.movement.enabled) continue;
        target.visible = true;
        auto environment = movement_environment(target);
        const bool landing = target.movement.playback.move == "WallRunLanding";
        advance_actor_physics(environment, target.movement);
        trigger_edges(target);
        advance_actor_animation(environment, target.movement);
        collide_actor(environment, target.movement);
        if (target.movement.id == controlled_ && state_.outcome == WorldOutcome::running && !target.movement.dead) {
            const auto& move = target.movement.playback.move;
            if (landing && (move == "WallRunFromFail" || move == "WallRunFromFailReverse")) {
                if (state_.missed_wall_jump && !state_.wall_input) {
                    force_actor_move(assets_, target.movement, "StandLose");
                    apply_outcome(WorldOutcome::lost, controlled_, 90);
                }
                state_.missed_wall_jump = !state_.wall_input;
                state_.wall_input = false;
            } else if (move != "WallRun" && move != "WallRunFail" && move != "WallRunFly"
                       && move != "WallRunLanding" && move != "WallRunFromFail" && move != "WallRunFromFailReverse") {
                state_.missed_wall_jump = state_.wall_input = false;
            }
        }
        collect_items(target);
        collide_primitives(target);
        if (state_.control.exit_closed && target.movement.id == controlled_) collide_exit(target);
        update_catching(target);
        if (target.movement.dead && target.movement.id == controlled_ && state_.outcome == WorldOutcome::running)
            apply_outcome(WorldOutcome::dead, controlled_, 60);
    }
    advance_primitives();
    for (auto& [id, trigger] : state_.triggers) {
        if (!trigger.timer) continue;
        if (*trigger.timer <= 1) { trigger.timer.reset(); fire(id, "Timeout"); }
        else --*trigger.timer;
    }
    trigger_visibility();
    for (const auto& notice : movement_notices_) {
        emit(notice.kind == MovementNoticeKind::sound ? WorldNoticeKind::sound : WorldNoticeKind::movement,
             notice.text, notice.actor, notice.runner, static_cast<int>(notice.kind));
        if (notice.kind == MovementNoticeKind::trick) {
            if (!notice.runner) throw std::logic_error("Trick award has no authored area");
            auto& target = actor(notice.actor); ++target.tricks; target.collected_tricks.insert(*notice.runner);
        }
    }
    if (state_.outcome_delay > 0) --state_.outcome_delay;
    ++state_.tick;
}

MovementEnvironment SimulationWorld::movement_environment(WorldActor& target) {
    return {assets_, level_, state_.runners, state_.random, movement_notices_,
        [&](EntityId id) { collide_trigger(id, target); }, [&](EntityId id) { activate_area(id, target); },
        [&](EntityId id) { deactivate_area(id); }, [&](EntityId id) { arrest(id, target); }};
}

}