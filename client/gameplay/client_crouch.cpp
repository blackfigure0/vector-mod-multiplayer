#include "client_crouch.hpp"
#include "replication/runner_crouch.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace multiplayer {
namespace {

bool is_foot(std::string_view name) noexcept {
    return name == "NHeel_1" || name == "NHeel_2" || name == "NToe_1" || name == "NToe_2";
}

bool is_scene_node(std::string_view name) noexcept {
    return name == "COM" || name == "Camera" || name == "DetectorH" || name == "DetectorV";
}

constexpr std::pair<uint32_t, uint32_t> default_keys[]{
    {'W', VMOD_INPUT_UP}, {'A', VMOD_INPUT_LEFT}, {'S', VMOD_INPUT_DOWN}, {'D', VMOD_INPUT_RIGHT},
    {0x26, VMOD_INPUT_UP}, {0x25, VMOD_INPUT_LEFT}, {0x28, VMOD_INPUT_DOWN}, {0x27, VMOD_INPUT_RIGHT},
    {'E', VMOD_INPUT_CROUCH}, {'Q', VMOD_INPUT_SHOOT}
};

std::optional<std::array<Point, 2>> local_ankles(const vmod_scene_frame& frame, const Json& names, int direction) {
    const auto front = std::ranges::find(names, "NAnkle_1");
    const auto back = std::ranges::find(names, "NAnkle_2");
    if (front == names.end() || back == names.end() || names.size() != frame.point_count) return {};
    const auto local = [&](const auto joint) -> Point {
        const auto& p = frame.points[joint - names.begin()];
        return {(p[0] - frame.anchor[0]) * direction, p[1] - frame.anchor[1]};
    };
    return std::array{local(front), local(back)};
}

}

void ClientCrouch::clear_pose() noexcept {
    if (!visible_) return;
    api_.set_local_pose(api_.context, nullptr);
    visible_ = false;
}

void ClientCrouch::reset() noexcept {
    clear_pose();
    timing_.reset();
    generation_ = round_ = focus_generation_ = 0;
    mapped_mesh_ = 0;
    previous_actions_ = 0;
}

void ClientCrouch::trace(const vmod_scene_frame& frame, const vmod_scene_actor& actor, const RoundSnapshot& mode,
                          PlayerId player, bool running, bool sampled, const vmod_input_sample& input,
                          uint32_t routing, uint32_t routed_actions, uint32_t actions, std::string_view reason, vmod_status pose_status) {
    if (!debug_.enabled()) return;
    if (reason == "pose_submitted" || reason == "pose_rejected") {
        last_pose_status_ = pose_status;
        last_pose_attempt_ = frame.sequence;
    } else if (reason != "idle" && reason != "held_or_recovery") {
        last_block_reason_ = reason;
    }
    const auto now = debug_.now();
    if (now < next_trace_) return;
    next_trace_ = now + 50;
    vmod::DebugSession::Json state{{"mode", name(mode.mode)}, {"phase", unsigned(mode.phase)}, {"round", mode.round},
        {"player", player}, {"hunter", mode.hunter ? mode.hunter->hunter : 0},
        {"advertised", mode.hunter && mode.hunter->runner_crouch}, {"running", running},
        {"generation", frame.generation}, {"scene", frame.state}, {"animation", std::string_view(frame.animation, std::find(std::begin(frame.animation), std::end(frame.animation), '\0'))},
        {"actor_flags", actor.flags}, {"run_window", actor.run_window}, {"direction", actor.direction},
        {"points", frame.point_count}, {"sampled", sampled}, {"focused", input.focused},
        {"focus_generation", input.focus_generation}, {"routing", routing}, {"actions", actions},
        {"physical_e", (input.keyboard['E' / 32] & (1u << ('E' % 32))) != 0},
        {"routed_actions", routed_actions}, {"routed_crouch", (routed_actions & VMOD_INPUT_CROUCH) != 0}, {"reason", reason},
        {"last_pose_status", last_pose_status_}, {"last_pose_attempt", last_pose_attempt_},
        {"last_block_reason", last_block_reason_},
        {"pose_status", pose_status}, {"visible", visible_}, {"low", low_pose()}, {"protected", protected_pose()}};
    if (state == last_trace_) return;
    last_trace_ = state;
    state["sequence"] = frame.sequence;
    state["tick"] = frame.elapsed_ticks;
    debug_.emit("runner_crouch", std::move(state));
}

void ClientCrouch::map_unanimated_nodes(const vmod_scene_frame& frame, const Json& names,
                                        const std::bitset<VMOD_SCENE_POINTS>& unmapped) {
    if (frame.mesh_revision == mapped_mesh_) return;
    for (uint32_t index = 0; index < frame.point_count; ++index) {
        if (!unmapped[index]) continue;
        auto nearest = std::numeric_limits<double>::infinity();
        for (uint32_t joint = 0; joint < frame.point_count; ++joint) {
            if (unmapped[joint] || is_scene_node(names[joint].get_ref<const std::string&>())) continue;
            double distance = 0;
            for (size_t axis = 0; axis < 3; ++axis) {
                const auto delta = static_cast<double>(frame.points[index][axis]) - frame.points[joint][axis];
                distance += delta * delta;
            }
            if (distance < nearest) {
                nearest = distance;
                nearest_joint_[index] = joint;
            }
        }
    }
    mapped_mesh_ = frame.mesh_revision;
}

void ClientCrouch::update(const vmod_scene_frame& frame, const vmod_scene_actor& actor, const Json& mesh,
                          MotionCatalog& motion, const RoundSnapshot& mode, PlayerId player, bool running, double now) {
    if ((!mode.hunter || !mode.hunter->runner_crouch || mode.phase != Phase::running || mode.hunter->hunter == player)
        && !debug_.enabled()) {
        reset();
        return;
    }
    if (!vmod::supports(&api_, VMOD_CAP_LOCAL_POSE | VMOD_CAP_INPUT) || !api_.set_local_pose
        || !api_.sample_input || !api_.routed_input) {
        reset();
        trace(frame, actor, mode, player, running, false, {}, 0, 0, 0, "unsupported_sdk", VMOD_NOT_SUPPORTED);
        return;
    }
    const auto round = mode.round;
    if (round != round_ || frame.generation != generation_) {
        reset();
        round_ = round;
        generation_ = frame.generation;
    }
    vmod_input_request request{};
    for (const auto& [key, action] : default_keys) request.keyboard[key / 32] |= uint32_t{1} << (key % 32);
    vmod_input_sample input{};
    uint32_t routing{}, actions{};
    const bool sampled = api_.sample_input(api_.context, &request, &input) == VMOD_OK
        && api_.routed_input(api_.context, &routing, &actions) == VMOD_OK;
    const auto routed_actions = actions;
    if (routing < VMOD_INPUT_CUSTOM) {
        actions = 0;
        for (const auto& [key, action] : default_keys) {
            if ((input.keyboard[key / 32] >> (key % 32)) & 1u) actions |= action;
        }
    }
    if (!mode.hunter || !mode.hunter->runner_crouch
        || mode.phase != Phase::running || mode.hunter->hunter == player) {
        reset();
        const auto reason = !mode.hunter ? "mode" : !mode.hunter->runner_crouch ? "not_advertised"
            : mode.phase != Phase::running ? "phase" : "hunter_role";
        trace(frame, actor, mode, player, running, sampled, input, routing, routed_actions, actions, reason);
        return;
    }
    const bool held = (actions & VMOD_INPUT_CROUCH) != 0;
    constexpr uint32_t interrupts = VMOD_INPUT_UP | VMOD_INPUT_LEFT | VMOD_INPUT_DOWN | VMOD_INPUT_RIGHT | VMOD_INPUT_SHOOT;
    const auto new_actions = actions & ~previous_actions_ & interrupts;
    previous_actions_ = actions;
    const bool focus_changed = focus_generation_ != input.focus_generation;
    focus_generation_ = input.focus_generation;
    const std::string_view animation(frame.animation, std::find(std::begin(frame.animation), std::end(frame.animation), '\0'));
    const auto was_active = timing_.active();
    const bool changed_move = was_active && (start_animation_ != animation || start_direction_ != actor.direction);
    full_protection_ = mode.hunter->runner_crouch_full;
    const bool eligible = mode.hunter->runner_crouch_grounded
        ? runner_can_crouch(animation, actor.run_window != 0)
        : actor.run_window && animation == "RunForward";
    constexpr auto prohibited = VMOD_CONTACT_BLOCKED | VMOD_CONTACT_CUTSCENE | VMOD_CONTACT_UNKNOWN;
    const bool ready = sampled && !focus_changed && (input.focused || routing == VMOD_INPUT_CUSTOM_BACKGROUND)
        && running && frame.state == VMOD_SCENE_PLAYING && eligible
        && (actor.flags & (VMOD_CONTACT_ACTIVE | prohibited)) == VMOD_CONTACT_ACTIVE
        && frame.point_count && frame.point_count <= VMOD_SCENE_POINTS;
    timing_.update(ready && !new_actions && !changed_move, !sampled || held, now);
    const auto blend = timing_.weight();
    if (!timing_.active()) {
        clear_pose();
        const auto reason = [&]() -> std::string_view {
            if (!sampled) return "input_error";
            if (focus_changed) return "focus_changed";
            if (!input.focused && routing != VMOD_INPUT_CUSTOM_BACKGROUND) return "unfocused";
            if (!running) return "round_not_released";
            if (frame.state != VMOD_SCENE_PLAYING) return "scene_not_playing";
            if (!eligible) return "native_animation";
            if ((actor.flags & (VMOD_CONTACT_ACTIVE | prohibited)) != VMOD_CONTACT_ACTIVE) return "actor_state";
            if (!frame.point_count || frame.point_count > VMOD_SCENE_POINTS) return "mesh_unavailable";
            if (new_actions) return "movement_input";
            if (changed_move) return "native_transition";
            return held ? "held_or_recovery" : "idle";
        }();
        trace(frame, actor, mode, player, running, sampled, input, routing, routed_actions, actions, reason);
        return;
    }
    const auto elapsed_phase = timing_.animation_time(now);
    if (!shape(frame, actor, mesh, motion, elapsed_phase, blend, !was_active)) {
        timing_.update(false, held, now);
        clear_pose();
        trace(frame, actor, mode, player, running, sampled, input, routing, routed_actions, actions, "motion_unavailable", VMOD_NOT_FOUND);
        return;
    }
    const vmod_local_pose pose{frame.generation, frame.sequence, frame.mesh_revision, frame.point_count, points_};
    const auto status = api_.set_local_pose(api_.context, &pose);
    if (status == VMOD_OK) {
        visible_ = true;
    } else {
        timing_.update(false, held, now);
        clear_pose();
    }
    trace(frame, actor, mode, player, running, sampled, input, routing, routed_actions, actions,
          status == VMOD_OK ? "pose_submitted" : "pose_rejected", status);
}

bool ClientCrouch::shape(const vmod_scene_frame& frame, const vmod_scene_actor& actor, const Json& mesh,
                         MotionCatalog& motion, double elapsed_phase, float blend, bool restart) {
    const std::string_view animation(frame.animation, std::find(std::begin(frame.animation), std::end(frame.animation), '\0'));
    const auto nodes = mesh.find("node_names");
    const auto ankles = nodes != mesh.end() && nodes->is_array() ? local_ankles(frame, *nodes, actor.direction) : std::nullopt;
    const auto stride = animation == "RunForward" && ankles ? motion.match_run_stride(*ankles) : std::nullopt;
    if (restart) {
        start_animation_ = animation;
        start_direction_ = actor.direction;
        phase_offset_ = 0.;
        if (ankles && !stride) {
            const auto& [front, back] = *ankles;
            phase_offset_ = motion.crouch_start_time({front[0] - back[0], front[1] - back[1]}, 1);
        }
    }
    if (stride) phase_offset_ = stride->crawl_time - elapsed_phase;
    const auto shape = nodes != mesh.end()
        ? motion.crouch(*nodes, phase_offset_ + elapsed_phase, actor.direction) : std::nullopt;
    const auto support = stride ? std::optional(stride->support_height)
        : motion.support_height(animation, actor.motion_frame, actor.motion_step, actor.motion_divisions);
    if (!shape || shape->points.size() != frame.point_count || !blend_pose(frame, *nodes, *shape, support, stride.has_value(), blend)) {
        return false;
    }
    return true;
}

vmod_status ClientCrouch::present_authoritative(const vmod_scene_frame& frame, const vmod_scene_actor& actor,
                                               const Json& mesh, MotionCatalog& motion, std::optional<double> elapsed) {
    if (!elapsed) { clear_pose(); return VMOD_OK; }
    const auto weight = simulation::crouch_weight(*elapsed);
    if (!weight) { clear_pose(); return VMOD_OK; }
    const bool restart = !visible_ || frame.generation != generation_ || frame.mesh_revision != mapped_mesh_;
    generation_ = frame.generation;
    const auto phase = crouch_animation_time(*elapsed);
    if (!shape(frame, actor, mesh, motion, phase, weight, restart)) return VMOD_NOT_SUPPORTED;
    const vmod_local_pose pose{frame.generation, frame.sequence, frame.mesh_revision, frame.point_count, points_};
    const auto result = api_.set_local_pose(api_.context, &pose);
    visible_ = result == VMOD_OK;
    return result;
}

bool ClientCrouch::blend_pose(const vmod_scene_frame& frame, const Json& names, const MotionCatalog::CrouchShape& shape,
                             std::optional<double> support_height, bool matched_stride, float weight) {
    std::bitset<VMOD_SCENE_POINTS> unmapped;
    for (const auto index : shape.unmapped) unmapped.set(index);
    constexpr double no_floor = -std::numeric_limits<double>::infinity();
    double foot_floor = no_floor;
    double depth = 0;
    double native_hips = 0., crouch_hips = 0.;
    unsigned hips = 0;
    bool has_head = false;
    for (uint32_t index = 0; index < frame.point_count; ++index) {
        if (unmapped[index]) continue;
        const std::string_view name = names[index].get_ref<const std::string&>();
        if (name == "NHead") has_head = true;
        if (name == "NPivot") depth = frame.points[index][2];
        if (name == "NHip_1" || name == "NHip_2") {
            native_hips += frame.points[index][1];
            crouch_hips += shape.points[index][1];
            ++hips;
        }
        if (!is_foot(name)) continue;
        foot_floor = std::max(foot_floor, static_cast<double>(frame.points[index][1]));
    }
    if (!has_head || foot_floor == no_floor) return false;

    double floor = foot_floor;
    if (support_height) {
        const auto authored_floor = frame.anchor[1] + *support_height;
        constexpr double max_support_deviation = 48.;
        const auto error = std::abs(authored_floor - foot_floor);
        floor = matched_stride ? authored_floor
            : std::lerp(authored_floor, foot_floor, pose_ease((error - 16.) / (max_support_deviation - 16.)));
    }

    double vertical_scale = 1.;
    if (hips) {
        const auto crawl_hip_height = shape.support_height - crouch_hips / hips;
        const auto native_hip_height = floor - native_hips / hips;
        constexpr double minimum_scale = .8;
        if (crawl_hip_height > 0) vertical_scale = std::clamp(native_hip_height / crawl_hip_height, minimum_scale, 1.);
    }
    const MotionCatalog::Position origin{frame.anchor[0], floor - shape.support_height * vertical_scale, depth};
    const MotionCatalog::Position scale{1., vertical_scale, 1.};
    map_unanimated_nodes(frame, names, unmapped);
    for (uint32_t index = 0; index < frame.point_count; ++index) {
        if (unmapped[index]) continue;
        const auto& original = frame.points[index];
        if (is_scene_node(names[index].get_ref<const std::string&>())) {
            std::ranges::copy(original, points_[index]);
            continue;
        }
        for (size_t axis = 0; axis < 3; ++axis) {
            const auto target = static_cast<float>(origin[axis] + scale[axis] * shape.points[index][axis]);
            points_[index][axis] = std::lerp(original[axis], target, weight);
        }
    }
    for (const auto index : shape.unmapped) {
        const auto joint = nearest_joint_[index];
        for (size_t axis = 0; axis < 3; ++axis) {
            points_[index][axis] = frame.points[index][axis] + (points_[joint][axis] - frame.points[joint][axis]);
        }
    }
    return true;
}

}