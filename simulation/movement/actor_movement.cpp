#include "actor_movement.hpp"
#include "world/world_transformations.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace multiplayer::simulation {
namespace {

constexpr unsigned slope_recovery_ticks = 36;
constexpr float slope_slowdown_pace = .375f;

const MoveRules& rules(const SimulationAssets& assets, const ActorMovementState& actor) {
    return assets.rules.moves.at(actor.playback.move);
}

std::vector<const MovementInterval*> active_intervals(const SimulationAssets& assets, const ActorMovementState& actor) {
    std::vector<const MovementInterval*> result;
    if (actor.playback.move.empty()) return result;
    const auto frame = current_move_frame(actor.playback);
    for (const auto& interval : rules(assets, actor).intervals) if (interval.active(frame)) result.push_back(&interval);
    return result;
}

void set_quad_velocity(ActorMovementState& actor, Vector3 velocity) {
    actor.previous_quad_velocity = actor.quad_velocity;
    actor.quad_velocity = velocity;
}

void set_detector_delta(const SimulationAssets& assets, ActorMovementState& actor) {
    const auto& move = rules(assets, actor);
    actor.horizontal.delta.x = move.detector_horizontal;
    actor.vertical.delta.y = move.detector_vertical;
}

ReactionContext context(MovementEnvironment& environment, const ActorMovementState& actor,
                        std::optional<EntityId> collision = {}, Vector3 collision_point = {}, int side = -1,
                        std::optional<EntityId> velocity_platform = {}) {
    ReactionContext result;
    result.direction = actor.playback.direction;
    result.side = side;
    result.velocity = actor_velocity(environment.assets, actor) + actor.quad_velocity;
    const auto relative_platform = velocity_platform ? velocity_platform : collision;
    if (relative_platform) result.velocity = result.velocity - environment.runners[*relative_platform].velocity;
    result.velocity.x *= static_cast<float>(result.direction);
    const auto obstacle = [&](std::optional<EntityId> id, Vector3 position) -> std::optional<ObstacleQuery> {
        if (!id) return std::nullopt;
        const auto& definition = environment.level.runners.at(*id);
        return ObstacleQuery{runner_geometry(definition, environment.runners[*id]), position,
                             definition.kind == RunnerKind::trapezoid ? definition.authored.integer("Type", 1) : 0};
    };
    const auto& skeleton = environment.assets.skeleton;
    result.obstacles[0] = obstacle(actor.horizontal.platform, actor.skeleton.nodes[skeleton.require("DetectorH")].current);
    result.obstacles[1] = obstacle(actor.vertical.platform, actor.skeleton.nodes[skeleton.require("DetectorV")].current);
    result.obstacles[2] = obstacle(collision, collision_point);
    for (const auto id : actor.active_areas) {
        const auto& area = environment.level.runners[id];
        const auto type = area.authored.text("Type");
        const auto enabled = environment.runners[id].enabled;
        if (enabled && ((type == "Trick" && actor.allow_tricks && environment.runners[id].active) ||
            (type == "Catch" && environment.runners[id].active) || (type != "Trick" && type != "Catch")))
            result.active_areas.push_back(area.name);
    }
    return result;
}

std::optional<ReactionId> choose(MovementEnvironment& environment, const std::vector<ReactionId>& candidates,
                                const ReactionContext& query) {
    std::vector<const Reaction*> choices;
    for (const auto id : candidates) choices.push_back(&environment.assets.rules.reactions.at(id));
    const auto* selected = select_reaction(choices, query, environment.random);
    if (!selected) return std::nullopt;
    return static_cast<ReactionId>(selected - environment.assets.rules.reactions.data());
}

struct ContactAxis {
    DetectorType type;
    const char* node;
    MovementEvent event;
    DetectorState ActorMovementState::*sensor;
    bool MovementInterval::*binding;
    float MoveRules::*landing;
};

constexpr ContactAxis floor_axis{DetectorType::horizontal, "DetectorH", MovementEvent::horizontal_detector,
                                 &ActorMovementState::horizontal, &MovementInterval::bound_horizontal, &MoveRules::landing_horizontal};
constexpr ContactAxis wall_axis{DetectorType::vertical, "DetectorV", MovementEvent::vertical_detector,
                                &ActorMovementState::vertical, &MovementInterval::bound_vertical, &MoveRules::landing_vertical};

void snap_corner(MovementEnvironment& env, ActorMovementState& actor, const ContactAxis& axis, int corner) {
    const auto support = (actor.*axis.sensor).platform;
    if (!support || corner < 0 || corner > 3) return;
    constexpr unsigned reflected[]{1, 0, 3, 2};
    const auto slot = actor.playback.direction < 0 ? reflected[corner] : static_cast<unsigned>(corner);
    const auto shape = runner_geometry(env.level.runners[*support], env.runners[*support]);
    const auto anchor = shape.corners[slot];
    actor.skeleton.nodes[env.assets.skeleton.require(axis.node)] = {anchor, anchor};
}

void consume_area(MovementEnvironment& env, ActorMovementState& actor, const Reaction& reaction) {
    const auto type = env.assets.moves.at(reaction.move).type;
    const bool trick = type == 3 && actor.allow_tricks;
    if (!trick && !(type == 5 && env.arrest)) return;
    const auto area = std::ranges::find_if(actor.active_areas, [&](EntityId id) {
        return env.runners[id].active && env.level.runners[id].authored.text("Type") == (trick ? "Trick" : "Catch");
    });
    if (area == actor.active_areas.end()) return;
    if (trick) {
        env.runners[*area].active = false;
        env.notices.push_back({MovementNoticeKind::trick, actor.id, *area, reaction.move});
    } else env.arrest(*area);
}

void apply_reaction(MovementEnvironment& env, ActorMovementState& actor, ReactionId id, MovementEvent cause) {
    const auto& rule = env.assets.rules.reactions.at(id);
    set_quad_velocity(actor, {});
    if (rule.move == "Death") return kill_actor(actor, env.notices);
    consume_area(env, actor, rule);
    if (rule.on_area_exit) {
        actor.delayed_reaction = id;
        return;
    }

    if (rule.corner_cling) snap_corner(env, actor, wall_axis, 0);
    snap_corner(env, actor, wall_axis, rule.corner_vertical);
    snap_corner(env, actor, floor_axis, rule.corner_horizontal);
    actor.playing_reaction = id;
    actor.horizontal.safe = rule.safe_horizontal == true;
    actor.vertical.safe = rule.safe_vertical == true;
    if (cause == MovementEvent::key) {
        actor.script_input = false;
        actor.input.clear();
    }
    std::optional<unsigned> first;
    if (rule.first_frame >= 0) first = static_cast<unsigned>(rule.first_frame);
    force_actor_move(env.assets, actor, rule.move, rule.reverse, first);
    for (const auto& name : rule.reset_nodes) {
        const auto joint = env.assets.skeleton.find(name);
        if (!joint) continue;
        auto& frames = actor.playback.frames;
        for (auto& lead : std::span(frames).first<2>()) lead[*joint] = frames[2][*joint];
    }
    env.notices.push_back({MovementNoticeKind::animation, actor.id, {}, rule.move});
}

struct EventFilter {
    MovementEvent kind;
    unsigned frame;
    int detector, collision;

    bool accepts(const MovementEventRule& rule, const ActorMovementState& actor) const {
        if (kind != rule.event) return false;
        switch (kind) {
            case MovementEvent::key: return matches_key(rule.key, actor.input.key, actor.playback.direction);
            case MovementEvent::frame: return rule.frame == static_cast<std::int64_t>(frame);
            case MovementEvent::horizontal_detector:
            case MovementEvent::vertical_detector: return !rule.detector_event || rule.detector_event == detector;
            case MovementEvent::collision:
                return rule.collision_types.empty() || std::ranges::find(rule.collision_types, collision) != rule.collision_types.end();
            default: return true;
        }
    }
};

std::vector<ReactionId> event_candidates(MovementEnvironment& env, const ActorMovementState& actor,
                                         MovementEvent kind, int detector = 0, int collision = 1) {
    const EventFilter filter{kind, current_move_frame(actor.playback), detector, collision};
    const bool at_end = kind == MovementEvent::end && actor.playback.playing;
    std::vector<ReactionId> matches;
    for (const auto* window : active_intervals(env.assets, actor)) {
        if (at_end && static_cast<std::int64_t>(filter.frame) < window->last) continue;
        for (const auto& entry : window->events) {
            if (!filter.accepts(entry, actor)) continue;
            matches.insert(matches.end(), entry.reactions.begin(), entry.reactions.end());
            if (kind != MovementEvent::frame) continue;
            for (const auto& cue : entry.sounds) env.notices.push_back({MovementNoticeKind::sound, actor.id, {}, cue});
        }
    }
    return matches;
}

bool run_event(MovementEnvironment& env, ActorMovementState& actor, MovementEvent kind) {
    if (actor.playback.move.empty()) return false;
    const auto pool = event_candidates(env, actor, kind);
    const auto winner = choose(env, pool, context(env, actor));
    if (winner) apply_reaction(env, actor, *winner, kind);
    return winner.has_value();
}

struct Protection {
    bool body{};
    std::optional<bool> floor, wall;

    void include(const MovementInterval& window) {
        body |= window.safe;
        if (window.safe_horizontal) floor = floor.value_or(false) || *window.safe_horizontal;
        if (window.safe_vertical) wall = wall.value_or(false) || *window.safe_vertical;
    }

    void override_with(const Reaction& rule) {
        body = rule.safe.value_or(body);
        if (rule.safe_horizontal) floor = rule.safe_horizontal;
        if (rule.safe_vertical) wall = rule.safe_vertical;
    }
};

bool protected_contact(const SimulationAssets& assets, const ActorMovementState& actor, EntityId platform) {
    Protection protection;
    for (const auto* window : active_intervals(assets, actor)) protection.include(*window);
    if (actor.playing_reaction) {
        const auto& rule = assets.rules.reactions.at(*actor.playing_reaction);
        if (rule.move == actor.playback.move) protection.override_with(rule);
    }
    return protection.body ||
        (actor.horizontal.platform == platform && protection.floor.value_or(actor.horizontal.safe)) ||
        (actor.vertical.platform == platform && protection.wall.value_or(actor.vertical.safe));
}

void carry_actor(MovementEnvironment& env, ActorMovementState& actor) {
    if (actor.bound_platform) actor.platform_speed = env.runners[*actor.bound_platform].velocity;
    if (actor.playback.move.empty() || !actor.platform_speed) return;
    auto delta = *actor.platform_speed;
    const auto windows = active_intervals(env.assets, actor);
    const auto release = std::ranges::find_if(windows, [](const auto* rule) {
        return rule->unbound_axes.x != 0 || rule->unbound_axes.y != 0;
    });
    if (release == windows.end()) actor.old_platform_speed = delta;
    else {
        const auto axes = (*release)->unbound_axes;
        if (axes.x > 0) delta.x = actor.old_platform_speed.x;
        if (axes.y > 0) delta.y = actor.old_platform_speed.y;
    }
    if (delta.x == 0 && delta.y == 0) return;
    translate_move(actor.skeleton, actor.playback, delta);
    set_quad_velocity(actor, delta);
}

void bind_platform(MovementEnvironment& env, ActorMovementState& actor, EntityId platform,
                   bool selected, bool MovementInterval::*binding) {
    if (!selected && !std::ranges::any_of(active_intervals(env.assets, actor), binding)) return;
    actor.bound_platform = platform;
    const auto& surface = env.level.runners[platform].authored;
    if (surface.integer("Sticky", 1) > 0) actor.platform_speed = env.runners[platform].velocity;
}

bool slope_platform(const MovementEnvironment& environment, EntityId platform) {
    const auto& definition = environment.level.runners[platform];
    const auto& state = environment.runners[platform];
    return definition.kind == RunnerKind::trapezoid && state.height != state.right_height;
}

ReactionId authored_reaction(const SimulationAssets& assets, std::string_view move, std::initializer_list<int> first_frames) {
    const auto found = std::ranges::find_if(assets.rules.reactions, [&](const auto& reaction) {
        return reaction.move == move && !reaction.on_area_exit && std::ranges::find(first_frames, reaction.first_frame) != first_frames.end();
    });
    if (found == assets.rules.reactions.end()) throw std::invalid_argument("Missing authored hit reaction: " + std::string(move));
    return static_cast<ReactionId>(found - assets.rules.reactions.begin());
}

bool knocked_back(const ActorMovementState& actor) {
    return actor.playback.move == "FlyObjectCollision" || actor.playback.move == "FlyObjectCollisionLanding";
}

void land_on_slope(MovementEnvironment& environment, ActorMovementState& actor, EntityId platform) {
    const auto geometry = runner_geometry(environment.level.runners[platform], environment.runners[platform]);
    const auto& left = geometry.corners[0];
    const auto& right = geometry.corners[1];
    auto& node = actor.skeleton.nodes[environment.assets.skeleton.require("DetectorH")];
    const auto fraction = std::clamp((node.current.x - left.x) / (right.x - left.x), 0.f, 1.f);
    node.current = left + (right - left) * fraction;
    node.previous = node.current;
    auto& detector = actor.horizontal;
    if (std::ranges::find(detector.memberships, platform) == detector.memberships.end()) {
        detector.memberships.push_back(platform);
        actor.belongs.push_back({platform, DetectorType::horizontal});
    }
    detector.platform = platform;
    const bool uphill = (right.y < left.y) == (actor.playback.direction == 1);
    const auto reaction = uphill ? authored_reaction(environment.assets, "SlopeLandingLow", {2})
                                 : authored_reaction(environment.assets, "SlopeSlideLanding", {25});
    bind_platform(environment, actor, platform, true, floor_axis.binding);
    apply_reaction(environment, actor, reaction, MovementEvent::horizontal_detector);
    actor.horizontal.safe = true;
    actor.slope_slowdown = slope_slowdown_ticks;
}

bool continue_fall(MovementEnvironment& environment, ActorMovementState& actor) {
    const auto& move = environment.assets.moves.at(actor.playback.move);
    const bool ballistic = move.type == 2 && move.binding;
    const bool missed_trick = move.type == 3 && !actor.horizontal.platform && actor.allow_input;
    if (actor.dead || (!ballistic && !missed_trick)) return false;
    if (run_event(environment, actor, MovementEvent::end)) return actor.playback.playing;
    if (!missed_trick && move.name != "FlyPanicReverse") return false;
    const std::string_view fall = missed_trick ? "FlyPanic" : "FlyPanicReverse";
    force_actor_move(environment.assets, actor, fall, false, 1);
    environment.notices.push_back({MovementNoticeKind::animation, actor.id, {}, std::string(fall)});
    return true;
}

float move_sampling(const ActorMovementState& actor, const MoveDefinition& move) {
    if (actor.slope_slowdown == 0) return 1;
    const auto recovery = 1.f - std::min(static_cast<float>(actor.slope_slowdown) / slope_recovery_ticks, 1.f);
    const auto pace = std::lerp(slope_slowdown_pace, 1.f, recovery * recovery * (3.f - 2.f * recovery));
    const auto middle = static_cast<float>(std::max(move.middle_frames, 1u));
    return (std::round((middle + 1.f) / pace) - .75f) / middle;
}

constexpr float detector_lead = 4.f;

void place_landing(MovementEnvironment& env, ActorMovementState& actor, const ContactAxis& axis,
                   const QuadGeometry& shape, unsigned edge) {
    auto& joint = actor.skeleton.nodes[env.assets.skeleton.require(axis.node)];
    const float distance = rules(env.assets, actor).*axis.landing;
    const auto motion = actor_velocity(env.assets, actor) + actor.quad_velocity;
    Vector3 adjustment;
    if (distance >= 0) {
        if (axis.type == DetectorType::horizontal)
            adjustment.x = distance * actor.playback.direction - detector_lead * motion.x;
        else adjustment.y = distance - detector_lead * motion.y;
    }
    const auto point = closest_on_edge(shape, joint.current, edge) + adjustment;
    joint = {point, point};
}

void sensor_transition(MovementEnvironment& env, ActorMovementState& actor, EntityId platform,
                       const ContactAxis& axis, const QuadGeometry& shape, std::optional<int> arrival) {
    if (actor.delayed_reaction || !actor.playback.playing) return;
    if (arrival == 0 && axis.type == DetectorType::horizontal && knocked_back(actor) && slope_platform(env, platform))
        return land_on_slope(env, actor, platform);

    const auto reactions = event_candidates(env, actor, axis.event, arrival ? 1 : 2);
    const auto query = context(env, actor, {}, {}, arrival.value_or(-1), platform);
    const auto choice = choose(env, reactions, query);
    if (arrival) {
        if (choice && *arrival >= 0) place_landing(env, actor, axis, shape, static_cast<unsigned>(*arrival));
        bind_platform(env, actor, platform, choice.has_value(), axis.binding);
    }
    if (choice) apply_reaction(env, actor, *choice, axis.event);
}

void track_surface(MovementEnvironment& env, ActorMovementState& actor, EntityId platform, const ContactAxis& axis) {
    auto& sensor = actor.*axis.sensor;
    auto& supports = sensor.memberships;
    const auto& surface = env.runners[platform];
    const auto shape = runner_geometry(env.level.runners[platform], surface);
    const auto contact = detector_affiliation(shape, sensor, surface.velocity);
    const auto prior = std::ranges::find(supports, platform);
    if (prior != supports.end()) {
        if (contact.hits || !contact.current_line.empty()) return;
        supports.erase(prior);
        std::erase(actor.belongs, PlatformMembership{platform, axis.type});
        if (supports.empty()) {
            sensor_transition(env, actor, platform, axis, shape, {});
            sensor.platform.reset();
        } else sensor.platform = supports.back();
        return;
    }
    if (!contact.type) return;
    const int side = detector_side(shape, sensor, contact, axis.type, actor.playback.direction);
    supports.push_back(platform);
    sensor.platform = platform;
    actor.belongs.push_back({platform, axis.type});
    sensor_transition(env, actor, platform, axis, shape, side);
}

int grid_cell(float coordinate) {
    const auto pixel = static_cast<int>(coordinate);
    return pixel / 200 - static_cast<int>(pixel < 0);
}

std::vector<EntityId> collect_quads(MovementEnvironment& env, const ActorMovementState& actor, Bounds query) {
    std::vector<EntityId> result;
    const auto history = std::span(actor.belongs);
    if (history.size() > 2) {
        const auto middle = history.subspan(1, history.size() - 2);
        for (auto it = middle.rbegin(); it != middle.rend(); ++it) result.push_back(it->platform);
    }
    using Cell = std::pair<int, int>;
    std::vector<std::pair<Cell, EntityId>> cells;
    for (const auto id : env.level.quad_order) {
        const auto& runner = env.level.runners[id];
        if (runner.factor != 1 || !env.runners[id].enabled) continue;
        const auto box = runner_geometry(runner, env.runners[id]).bounds;
        if (box.intersects(query)) {
            const Cell cell{grid_cell(std::max(query.x, box.x)), grid_cell(std::max(query.y, box.y))};
            cells.emplace_back(cell, id);
        }
    }
    std::stable_sort(cells.begin(), cells.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& entry : cells)
        if (std::ranges::find(result, entry.second) == result.end()) result.push_back(entry.second);
    return result;
}

void collide_area(MovementEnvironment& environment, ActorMovementState& actor, EntityId id) {
    const auto& runner = environment.runners[id];
    const auto& definition = environment.level.runners[id];
    const auto geometry = runner_geometry(definition, runner);
    const auto com = actor.skeleton.nodes[environment.assets.skeleton.require("COM")].current;
    const auto found = std::find(actor.active_areas.begin(), actor.active_areas.end(), id);
    if (geometry.contains(com) && found == actor.active_areas.end()) {
        actor.active_areas.push_back(id);
        if (environment.area_activation) environment.area_activation(id);
        environment.notices.push_back({MovementNoticeKind::area_enter, actor.id, id, definition.name});
        if (actor.playback.playing) run_event(environment, actor, MovementEvent::area);
    } else if (!geometry.contains(com) && found != actor.active_areas.end()) {
        if (actor.delayed_reaction && environment.assets.rules.reactions[*actor.delayed_reaction].trigger_name == definition.name) {
            const auto& reaction = environment.assets.rules.reactions[*actor.delayed_reaction];
            force_actor_move(environment.assets, actor, reaction.move, reaction.reverse,
                reaction.first_frame < 0 ? std::nullopt : std::optional<unsigned>(static_cast<unsigned>(reaction.first_frame)));
            actor.delayed_reaction.reset();
            environment.notices.push_back({MovementNoticeKind::animation, actor.id, id, reaction.move});
        }
        if (environment.area_deactivation) environment.area_deactivation(id);
        std::erase(actor.active_areas, id);
        environment.notices.push_back({MovementNoticeKind::area_exit, actor.id, id, definition.name});
    }
}

}

std::vector<RunnerState> create_runner_states(const LevelAssets& level) {
    std::vector<RunnerState> states;
    for (const auto& runner : level.runners) {
        RunnerState state;
        state.position = runner.position;
        state.width = runner.authored.number("Width");
        state.height = runner.authored.number("Height");
        state.right_height = runner.authored.number("Height1", state.height);
        if (const auto* properties = runner.authored.child("Properties"))
            if (const auto* initial = properties->child("Static"))
                if (const auto* color = initial->child("StartColor"); color && runner.kind == RunnerKind::image)
                    state.color = transformation_color(color->text("Color"));
        if (runner.kind == RunnerKind::area && runner.authored.text("Type") == "Catch") state.active = false;
        states.push_back(state);
    }
    return states;
}

QuadGeometry runner_geometry(const LevelRunnerDefinition& definition, const RunnerState& state) {
    return definition.kind == RunnerKind::trapezoid
        ? trapezoid_geometry(state.position, state.width, state.height, state.right_height)
        : rectangle_geometry(state.position, state.width, state.height);
}

ActorMovementState create_actor(const SimulationAssets& assets, ActorId id, std::string name) {
    ActorMovementState actor;
    actor.id = id;
    actor.name = std::move(name);
    actor.skeleton = create_skeleton(assets.skeleton);
    reset_detector(actor.horizontal, actor.skeleton.nodes[assets.skeleton.require("DetectorH")].current);
    reset_detector(actor.vertical, actor.skeleton.nodes[assets.skeleton.require("DetectorV")].current);
    return actor;
}

void force_actor_move(const SimulationAssets& assets, ActorMovementState& actor, std::string_view move,
                      bool reverse, std::optional<unsigned> first) {
    const auto found = assets.moves.find(std::string(move));
    if (found == assets.moves.end()) throw std::invalid_argument("Unknown actor animation: " + std::string(move));
    const auto& definition = found->second;
    const bool looping_run = move == "RunForward" && actor.playback.move == move && !reverse;
    start_move(assets.skeleton, actor.skeleton, actor.playback, definition, assets.clips.at(definition.file_name),
               reverse, first, looping_run ? actor.run_multiplier : 1.f);
    actor.old_frame = 0;
    actor.new_frame = false;
    set_detector_delta(assets, actor);
}

void ragdoll_actor(ActorMovementState& actor) {
    actor.playback = {};
    actor.skeleton.ragdoll = true;
    actor.bound_platform.reset();
    actor.platform_speed.reset();
    actor.playing_reaction.reset();
    actor.delayed_reaction.reset();
    actor.slope_slowdown = 0;
}

void hit_actor(MovementEnvironment& environment, ActorMovementState& actor) {
    if (actor.playback.playing && environment.assets.moves.at(actor.playback.move).type != 2
        && actor.horizontal.platform && slope_platform(environment, *actor.horizontal.platform)) {
        actor.slope_slowdown = slope_slowdown_ticks;
        return;
    }
    actor.slope_slowdown = 0;
    apply_reaction(environment, actor, authored_reaction(environment.assets, "FlyObjectCollision", {1, 12}), MovementEvent::collision);
}

void kill_actor(ActorMovementState& actor, std::vector<MovementNotice>& notices) {
    if (actor.dead) return;
    actor.dead = true;
    actor.death_ticks = 120;
    ragdoll_actor(actor);
    notices.push_back({MovementNoticeKind::died, actor.id, {}, {}});
}

Vector3 actor_velocity(const SimulationAssets& assets, const ActorMovementState& actor) {
    const auto& node = actor.skeleton.nodes[assets.skeleton.require("COM")];
    if (actor.playback.move.empty()) return node.current - node.previous;
    const auto& definition = assets.moves.at(actor.playback.move);
    const auto scale = (static_cast<float>(actor.playback.middle_frames) + 1.f) /
        (static_cast<float>(std::max(definition.middle_frames, 1u)) + 1.f);
    return (node.current - node.previous) * scale;
}

Bounds actor_collision_bounds(const SimulationAssets& assets, const ActorMovementState& actor) {
    auto min_x = std::numeric_limits<float>::max(), min_y = min_x;
    auto max_x = std::numeric_limits<float>::lowest(), max_y = max_x;
    for (NodeId i = 0; i < assets.skeleton.nodes.size(); ++i) {
        if (!assets.skeleton.nodes[i].collidable) continue;
        const auto p = actor.skeleton.nodes[i].current;
        min_x = std::min(min_x, p.x); min_y = std::min(min_y, p.y);
        max_x = std::max(max_x, p.x); max_y = std::max(max_y, p.y);
    }
    return {min_x, min_y, max_x - min_x, max_y - min_y};
}

ActorDescription describe_actor(const SimulationAssets& assets, const ActorMovementState& actor) {
    ActorDescription description;
    description.active = actor.enabled && !actor.dead;
    description.blocked = !actor.allow_input;
    description.direction = actor.playback.direction;
    const auto& animation = actor.playback.move;
    description.cutscene = animation.size() >= 2 && (animation[0] == 'C' || animation[0] == 'c') &&
        (animation[1] == 'S' || animation[1] == 's');
    for (const auto* interval : active_intervals(assets, actor)) {
        description.protected_frame |= interval->safe;
        if (!actor.allow_input || !actor.playback.playing || actor.delayed_reaction) continue;
        description.run_group |= interval->run_group;
        description.run_window |= std::ranges::any_of(interval->events, [](const auto& event) {
            return event.event == MovementEvent::key && event.key == ActionKey::right && !event.reactions.empty();
        });
    }
    return description;
}

Bounds actor_query_bounds(const SimulationAssets& assets, const ActorMovementState& actor) {
    Bounds bounds{-200, -200, 400, 400};
    for (const auto* interval : active_intervals(assets, actor)) {
        if (interval->collision_bounds) {
            bounds = *interval->collision_bounds;
            if (actor.playback.direction == -1) bounds.x = -(bounds.x + bounds.width);
            break;
        }
    }
    const auto com = actor.skeleton.nodes[assets.skeleton.require("COM")].current;
    bounds.x += com.x; bounds.y += com.y;
    return bounds;
}

void advance_actor_physics(MovementEnvironment& environment, ActorMovementState& actor) {
    if (!actor.enabled) return;
    carry_actor(environment, actor);
    step_node_physics(environment.assets.skeleton, actor.skeleton);
}

namespace {

void dispatch_input(MovementEnvironment& env, ActorMovementState& actor) {
    actor.input.tick();
    if (actor.input.key == ActionKey::none) actor.script_input = false;
    const bool accepts_keys = actor.allow_input || actor.script_input;
    if (accepts_keys && !actor.delayed_reaction) run_event(env, actor, MovementEvent::key);
    if (!actor.new_frame || !actor.playback.playing) return;
    if (!actor.delayed_reaction) run_event(env, actor, MovementEvent::frame);
    if (actor.playback.playing) run_event(env, actor, MovementEvent::end);
    actor.new_frame = false;
}

bool sample_actor(const SimulationAssets& assets, ActorMovementState& actor) {
    const auto& move = assets.moves.at(actor.playback.move);
    const bool supported = actor.horizontal.platform || (actor.vertical.platform && move.type != 2);
    if (!supported) actor.slope_slowdown = 0;
    const auto action_rate = std::clamp(actor.run_multiplier, .95f, 1.1f);
    const auto rate = move.name == "RunFast" ? 1.f : move.name == "RunForward" ? actor.run_multiplier : action_rate;
    return step_move(assets.skeleton, actor.skeleton, actor.playback, move, move_sampling(actor, move), rate);
}

void advance_pose(MovementEnvironment& env, ActorMovementState& actor) {
    const auto old = actor.playback.animation_frame;
    if (!sample_actor(env.assets, actor) && continue_fall(env, actor)) sample_actor(env.assets, actor);
    if (actor.slope_slowdown) --actor.slope_slowdown;
    if (actor.playback.animation_frame == old) return;
    const auto current = current_move_frame(actor.playback);
    if (current == actor.old_frame) return;
    actor.old_frame = current;
    actor.new_frame = true;
}

void anticipate_contact(const SimulationAssets& assets, ActorMovementState& actor) {
    const auto& config = rules(assets, actor);
    const auto point = [&](std::string_view name) -> Vector3& {
        return actor.skeleton.nodes[assets.skeleton.require(name)].current;
    };
    const auto lead = (actor_velocity(assets, actor) + actor.quad_velocity) * detector_lead;
    const auto center = point("COM");
    const int facing = actor.playback.direction;
    if (config.auto_vertical >= 0) {
        auto& wall = point(wall_axis.node);
        wall.x = center.x + lead.x + facing * config.auto_vertical;
        wall.y = center.y + lead.y;
    }
    if (config.auto_horizontal > 0) {
        const float left = point("NToe_1").x;
        const float right = point("NToe_2").x;
        point(floor_axis.node).x = (facing == 1 ? std::max(left, right) : std::min(left, right)) + lead.x;
    }
}

void resolve_impact(MovementEnvironment& env, ActorMovementState& actor, EntityId id,
                    std::span<const EdgeCrossing> hits) {
    if (protected_contact(env.assets, actor, id)) return;
    const auto pool = event_candidates(env, actor, MovementEvent::collision);
    auto reaction = choose(env, pool, context(env, actor, id, hits.front().point));
    bind_platform(env, actor, id, reaction.has_value(), &MovementInterval::bound_collision);
    if (!reaction && knocked_back(actor) && std::ranges::find(hits, 0u, &EdgeCrossing::side) != hits.end()) {
        if (slope_platform(env, id)) return land_on_slope(env, actor, id);
        if (actor.horizontal.platform == id) reaction = authored_reaction(env.assets, "FlyObjectCollisionLanding", {8});
    }
    if (reaction) apply_reaction(env, actor, *reaction, MovementEvent::collision);
    else kill_actor(actor, env.notices);
}

void collide_surface(MovementEnvironment& env, ActorMovementState& actor, EntityId id, Bounds query, Bounds body) {
    const auto shape = runner_geometry(env.level.runners[id], env.runners[id]);
    if (!shape.bounds.intersects(query)) return;
    const auto& rig = env.assets.skeleton;
    auto& nodes = actor.skeleton.nodes;
    if (!actor.playback.playing) {
        for (NodeId i = 0; i < rig.nodes.size(); ++i) {
            if (!rig.nodes[i].collidable) continue;
            auto& [now, last] = nodes[i];
            const auto response = push_from_quad(shape, {now, last});
            if (!response) continue;
            now.x = response->start.x;
            now.y = response->start.y;
            last.x = response->end.x;
            last.y = response->end.y;
        }
        return;
    }

    for (const auto* axis : {&floor_axis, &wall_axis}) track_surface(env, actor, id, *axis);
    if (actor.dead || !shape.bounds.intersects(body)) return;
    for (const auto& link : rig.edges) {
        if (!link.collidable) continue;
        const Segment limb{nodes[link.first].current, nodes[link.second].current};
        const auto hits = cross_quad(shape, limb);
        if (!hits.empty()) return resolve_impact(env, actor, id, hits);
    }
}

}

void advance_actor_animation(MovementEnvironment& environment, ActorMovementState& actor) {
    if (!actor.enabled) return;
    if (actor.playback.playing) {
        dispatch_input(environment, actor);
        if (actor.playback.playing) advance_pose(environment, actor);
        if (!actor.playback.move.empty()) anticipate_contact(environment.assets, actor);
    }
    const auto& rig = environment.assets.skeleton;
    update_macro_nodes(rig, actor.skeleton);
    for (const auto* axis : {&floor_axis, &wall_axis})
        update_detector(actor.*axis->sensor, actor.skeleton.nodes[rig.require(axis->node)].current);
    if (actor.dead && actor.death_ticks && --actor.death_ticks == 0) actor.enabled = false;
}

void advance_actor(MovementEnvironment& environment, ActorMovementState& actor) {
    advance_actor_physics(environment, actor);
    advance_actor_animation(environment, actor);
}

void collide_actor(MovementEnvironment& environment, ActorMovementState& actor) {
    if (!actor.enabled) return;
    const auto query = actor_query_bounds(environment.assets, actor);
    const auto body = actor_collision_bounds(environment.assets, actor);
    const auto surfaces = collect_quads(environment, actor, query);
    for (const auto id : surfaces) {
        const auto& runner = environment.level.runners[id];
        if (runner.factor != 1 || !environment.runners[id].enabled) continue;
        switch (runner.kind) {
            case RunnerKind::trigger:
                if (environment.trigger_collision) environment.trigger_collision(id);
                break;
            case RunnerKind::area: collide_area(environment, actor, id); break;
            case RunnerKind::platform:
            case RunnerKind::trapezoid: collide_surface(environment, actor, id, query, body); break;
            default: break;
        }
    }
}

void collide_actor_with_model(MovementEnvironment& environment, ActorMovementState& actor, int model_type) {
    if (!actor.playback.playing) return;
    const auto candidates = event_candidates(environment, actor, MovementEvent::collision, 0, model_type);
    const auto selected = choose(environment, candidates, context(environment, actor));
    if (selected) apply_reaction(environment, actor, *selected, MovementEvent::collision);
}

}