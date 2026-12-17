#include "client_hunter.hpp"
#include "replication/actor_skeleton.hpp"
#include "protocol/activity_wire.hpp"
#include "replication/pose_easing.hpp"

#include <algorithm>
#include <cmath>

namespace multiplayer {
namespace {

std::optional<std::size_t> name_index(const Json& mesh, std::string_view name) {
    const auto names = mesh.find("node_names");
    if (names == mesh.end()) return {};
    const auto sought = std::ranges::find(*names, Json(name));
    if (sought == names->end()) return {};
    return static_cast<std::size_t>(sought - names->begin());
}

std::string_view animation_name(const vmod_scene_frame& frame) noexcept {
    return {frame.animation, std::find(std::begin(frame.animation), std::end(frame.animation), '\0')};
}

}

std::uint32_t ClientHunter::action_edges() noexcept {
    constexpr uint32_t shoot_key = 'Q';
    constexpr auto fire = VMOD_INPUT_SHOOT;
    if (!vmod::supports(&api_, VMOD_CAP_INPUT) || !api_.sample_input || !api_.routed_input) return 0;
    vmod_input_request request{};
    request.keyboard[shoot_key / 32] |= uint32_t{1} << (shoot_key % 32);
    vmod_input_sample input{};
    if (api_.sample_input(api_.context, &request, &input) != VMOD_OK) {
        fallback_needs_baseline_ = true;
        return 0;
    }
    uint32_t mode{}, routed{};
    if (api_.routed_input(api_.context, &mode, &routed) == VMOD_OK && mode >= VMOD_INPUT_CUSTOM) {
        fallback_needs_baseline_ = true;
        const auto pressed = input.focused || mode == VMOD_INPUT_CUSTOM_BACKGROUND ? routed & fire : 0;
        return pressed & ~std::exchange(keys_, pressed);
    }
    if (!input.focused) {
        fallback_needs_baseline_ = true;
        return 0;
    }
    const auto pressed = [&](uint32_t key) { return (input.keyboard[key / 32] >> (key % 32) & 1) != 0; };
    const auto held = pressed(shoot_key) ? static_cast<uint32_t>(fire) : 0u;
    const bool reset_baseline = fallback_needs_baseline_ || (fallback_focus_ && *fallback_focus_ != input.focus_generation);
    fallback_needs_baseline_ = false;
    fallback_focus_ = input.focus_generation;
    const auto edge = held & ~std::exchange(keys_, held);
    return reset_baseline ? 0 : edge;
}

namespace {

std::optional<CombatFrame> combat(const vmod_scene_frame& frame, const vmod_scene_actor& actor, const Json& mesh) {
    const auto names = mesh.find("node_names");
    if (names == mesh.end() || !names->is_array() || names->size() != frame.point_count) return {};
    const auto point = [&](std::string_view name) -> std::optional<Point> {
        const auto index = name_index(mesh, name);
        if (!index || *index >= frame.point_count) return {};
        const auto& point = frame.points[*index];
        return Point{point[0], point[1]};
    };
    std::optional<Point> lowest_foot;
    for (const auto name : {"NHeel_1", "NHeel_2", "NToe_1", "NToe_2"}) {
        if (const auto foot = point(name); foot && (!lowest_foot || (*foot)[1] > (*lowest_foot)[1])) {
            lowest_foot = foot;
        }
    }
    if (!lowest_foot) return {};
    CombatFrame combat;
    combat.animation = animation_name(frame);
    combat.run_window = actor.run_window != 0;
    combat.direction = actor.direction < 0 ? -1 : 1;
    if (const auto head = point("NHead"), front = point("NHeadF"); head && front) {
        combat.direction = (*front)[0] >= (*head)[0] ? 1 : -1;
    }
    combat.foot = {frame.anchor[0], (*lowest_foot)[1]};
    combat.origin = point("NWrist_1").value_or(Point{frame.anchor[0], frame.anchor[1]});
    if (const auto shoulder = point("NShoulder_1")) {
        combat.aim_origin = Point{(*shoulder)[0] + combat.direction * 60., (*shoulder)[1]};
    }
    const auto [foot_x, foot_y] = *lowest_foot;
    auto& [left, top, right, bottom] = combat.bounds;
    combat.bounds = {foot_x, foot_y, foot_x, foot_y};
    for (uint32_t index = 0; index < frame.point_count; ++index) {
        const auto* name = (*names)[index].get_ptr<const std::string*>();
        if (!name || !std::ranges::binary_search(actor_skeleton, std::string_view(*name))) continue;
        const auto& position = frame.points[index];
        if (!std::isfinite(position[0]) || !std::isfinite(position[1])) return {};
        left = std::min(left, static_cast<double>(position[0]));
        top = std::min(top, static_cast<double>(position[1]));
        right = std::max(right, static_cast<double>(position[0]));
        bottom = std::max(bottom, static_cast<double>(position[1]));
    }
    if (!valid_combat_geometry(combat)) return {};
    return combat;
}

}

void ClientHunter::reset() noexcept {
    local_aim(0, 0);
    round_ = serial_ = hit_ = sequence_ = epoch_ = keys_ = 0;
    sampled_frame_ = 0;
    sampled_crouch_ = false;
    next_sample_ = granted_ = lowered_ = 0;
    last_contact_.reset();
    armed_ = fire_sent_ = completed_ = false;
}

void ClientHunter::respond(std::vector<Json>& out, std::string_view event, double stamp, uint32_t serial) const {
    Json value{{"type", "one_life_event"}, {"round", round_}, {"kind", event}, {"occurred_at", stamp}};
    if (serial) value["elapsed"] = serial;
    out.push_back(std::move(value));
}

std::vector<Json> ClientHunter::actions(const vmod_scene_frame& frame, const vmod_scene_actor& actor, const RoundSnapshot& mode,
                                       PlayerId id, bool running, double now, double server) {
    auto result = collect_actions(frame, actor, mode, id, running, now, server);
    if (!mode.simulation_required) local_aim(frame.generation, static_cast<float>(aim_weight(actor.run_window != 0, animation_name(frame), now)));
    return result;
}

std::vector<Json> ClientHunter::collect_actions(const vmod_scene_frame& frame, const vmod_scene_actor& actor,
                                                const RoundSnapshot& mode, PlayerId id, bool running, double now, double server) {
    std::vector<Json> result;
    if (!uses_contact(mode.mode) || mode.phase != Phase::running || !running) {
        reset();
        return result;
    }
    const auto round = mode.round;
    if (round != round_) {
        reset();
        round_ = round;
    }
    if (!mode.hunter || !mode.hunter->abilities) return result;
    const auto& abilities = *mode.hunter->abilities;
    if (const auto* hit = abilities.hit(id); hit && hit->serial != hit_) {
        hit_ = hit->serial;
        if (!mode.simulation_required) api_.scene_actor_action(api_.context, frame.generation, VMOD_ACTOR_HIT);
    }
    if (mode.hunter->hunter != id) return result;
    const auto edge = action_edges();
    const auto animation = animation_name(frame);
    const auto kind = abilities.kind;
    const auto serial = abilities.serial;
    if (kind == HunterAbility::none) {
        if (armed_) {
            armed_ = false;
            lowered_ = 0;
        }
        if (edge & VMOD_INPUT_SHOOT && hunter_can_shoot(animation, actor.run_window != 0)
            && server >= abilities.shot_ready_at) respond(result, "shoot", server);
        return result;
    }
    if (!serial) return result;
    if (serial_ != serial) {
        serial_ = serial;
        granted_ = now;
        completed_ = fire_sent_ = false;
        armed_ = kind == HunterAbility::shoot;
    }
    if (completed_) return result;
    if (kind == HunterAbility::shoot) {
        if (abilities.fired) {
            respond(result, "ability_done", server, serial_);
            armed_ = false;
            lowered_ = now;
            completed_ = true;
        } else if (!fire_sent_ && !hunter_can_shoot(animation, actor.run_window != 0)) {
            respond(result, "ability_cancel", server, serial_);
            armed_ = false;
            completed_ = true;
        } else if (!fire_sent_ && now >= granted_ + .5) {
            respond(result, "shot_fire", server, serial_);
            fire_sent_ = true;
        }
    }
    return result;
}

std::optional<std::string> ClientHunter::sample(const vmod_scene_frame& frame, const vmod_scene_actor& actor,
                                                 const Json& mesh, const RoundSnapshot& mode, uint32_t epoch,
                                                 ServerClockOffset offset, double now, bool crouching, bool action_pending) {
    const bool waiting_for_cadence = !action_pending && now < next_sample_ && crouching == sampled_crouch_;
    if (!round_ || waiting_for_cadence || frame.sequence == sampled_frame_ || !frame.point_count
        || frame.point_count > VMOD_SCENE_POINTS || actor.contact_count > VMOD_CONTACT_CAPACITY) return {};
    if (epoch != epoch_) {
        epoch_ = epoch;
        last_contact_.reset();
    }
    HunterSample report;
    if (mode.session) report.session = *mode.session;
    report.round = round_;
    report.epoch = epoch;
    report.pose = {++sequence_, offset.to_server(LocalTime{frame.seconds}).seconds, {frame.anchor[0], frame.anchor[1]},
                   static_cast<uint8_t>(actor.flags)};
    if (mode.hunter.has_value()) report.combat = combat(frame, actor, mesh);
    if (report.combat) report.combat->crouching = crouching;
    report.rules = CatchRules{};
    for (const auto& sample : std::span(actor.contacts).first(actor.contact_count)) {
        if (!last_contact_ || sample.tick > *last_contact_) {
            report.contacts.push_back({sample.tick, offset.to_server(LocalTime{sample.seconds}).seconds, {sample.x, sample.y},
                                       static_cast<uint8_t>(sample.flags)});
        }
    }
    if (!report.contacts.empty()) last_contact_ = report.contacts.back().tick;
    sampled_frame_ = frame.sequence;
    sampled_crouch_ = crouching;
    next_sample_ = now + state_send_interval;
    return encode_hunter_sample(report, max_datagram_size - activity_header_size);
}

double ClientHunter::aim_weight(bool window, std::string_view animation, double now) const noexcept {
    if ((!armed_ && (!lowered_ || now > lowered_ + .3)) || !hunter_can_shoot(animation, window)) return 0.;
    return pose_ease(armed_ ? (now - granted_) / .5 : 1. - (now - lowered_) / .3);
}

void ClientHunter::local_aim(std::uint64_t generation, float weight) noexcept {
    if ((weight || local_aim_active_) && vmod::supports(&api_, VMOD_CAP_LOCAL_AIM) && api_.set_local_aim) {
        const auto result = api_.set_local_aim(api_.context, generation, weight);
        local_aim_active_ = weight > 0 && result == VMOD_OK;
    }
}

vmod_status ClientHunter::present_aim(const vmod_scene_frame& frame, const vmod_scene_actor& actor, const Json& mesh, double now) const {
    if (!aim_weight(actor.run_window != 0, animation_name(frame), now)) return VMOD_OK;
    if (!api_.set_local_pose || !frame.point_count || frame.point_count > VMOD_SCENE_POINTS) return VMOD_NOT_SUPPORTED;
    Pose visual;
    for (uint32_t node = 0; node < frame.point_count; ++node) {
        visual.vertices.push_back({frame.points[node][0], frame.points[node][1]}); visual.depths.push_back(frame.points[node][2]);
    }
    aim(visual, mesh, actor.run_window != 0, animation_name(frame), now);
    float points[VMOD_SCENE_POINTS][3]{};
    for (uint32_t node = 0; node < frame.point_count; ++node) {
        points[node][0] = static_cast<float>(visual.vertices[node][0]);
        points[node][1] = static_cast<float>(visual.vertices[node][1]); points[node][2] = visual.depths[node];
    }
    const vmod_local_pose pose{frame.generation, frame.sequence, frame.mesh_revision, frame.point_count, points};
    return api_.set_local_pose(api_.context, &pose);
}

void ClientHunter::aim(Pose& pose, const Json& mesh, bool window, std::string_view animation, double now) const {
    const auto weight = aim_weight(window, animation, now);
    if (!weight) return;
    const auto shoulder = name_index(mesh, "NShoulder_1");
    const auto head = name_index(mesh, "NHead");
    const auto front = name_index(mesh, "NHeadF");
    if (!shoulder || !head || !front || std::max({*shoulder, *head, *front}) >= pose.vertices.size()) return;
    const auto direction = pose.vertices[*front][0] >= pose.vertices[*head][0] ? 1. : -1.;
    const auto origin = pose.vertices[*shoulder];
    struct Joint { std::string_view name; double x, y; };
    constexpr std::array joints{Joint{"NElbow_1", 30., 0.}, Joint{"NWrist_1", 60., 0.},
        Joint{"NKnuckles_1", 70., 0.}, Joint{"NFingertips_1", 80., 0.}, Joint{"NKnucklesS_1", 70., 8.75}};
    for (const auto& joint : joints) {
        const auto index = name_index(mesh, joint.name);
        if (!index || *index >= pose.vertices.size()) continue;
        auto& point = pose.vertices[*index];
        point[0] = std::lerp(point[0], origin[0] + direction * joint.x, weight);
        point[1] = std::lerp(point[1], origin[1] + joint.y, weight);
        if (pose.depths.size() == pose.vertices.size()) {
            pose.depths[*index] = static_cast<float>(std::lerp(pose.depths[*index], pose.depths[*shoulder], weight));
        }
    }
}

}