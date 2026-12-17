#include "gameplay/levels.hpp"
#include "room.hpp"
#include "../test.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <set>
#include <span>
#include <vector>

using namespace multiplayer;

namespace {

struct Packet {
    Connection to;
    std::string data;
    bool reliable;
};

class FakeTransport final : public Transport {
public:
    bool send(Connection to, std::string_view bytes, bool reliable) override {
        sent.push_back({to, std::string(bytes), reliable});
        return true;
    }
    void close(Connection connection, const char*) override {
        closed.push_back(connection);
    }

    std::vector<Packet> sent;
    std::vector<Connection> closed;
};

const auto downtown = "downtown_story_01.xml|player";
const auto construction = "construction_story_01.xml|player";
const Json mesh{{"count", 1}, {"triangles", Json::array()}, {"capsules", Json::array()}};

Json latest_match(const FakeTransport& transport) {
    for (auto it = transport.sent.rbegin(); it != transport.sent.rend(); ++it) {
        const auto packet = read_control(it->data);
        if (packet && packet->value("type", Json{}) == "one_life") {
            const auto match = packet->at("state").value("match", Json{});
            if (match.is_object()) return match;
        }
    }
    throw std::runtime_error("No match snapshot");
}

std::string state_message(std::string_view level, unsigned epoch = 1, unsigned appearance = 0,
                          bool menu = false) {
    return control({{"type", "state"}, {"state", {{"level", level.empty() ? Json(nullptr) : Json(level)},
        {"epoch", epoch}, {"mesh", level.empty() ? Json(nullptr) : mesh}, {"nickname", "Runner"},
        {"one_life", true}, {"hunter", true}, {"level_control", true}, {"a", appearance}, {"menu", menu}}}});
}

void timeout_selection_preserves_prepared_and_delayed_participants() {
    const std::array members{Member{1, "One", downtown, true, true}, Member{2, "Two", downtown, true, true},
                             Member{3, "Three", downtown, true, true}};
    Round preparation;
    CHECK(preparation.start(Mode::hunter, downtown, members, 1., 1));
    CHECK(preparation.event(1, 1, Event::prepared, 1.1));
    CHECK(preparation.event(3, 1, Event::prepared, 1.1));
    preparation.tick(2.5);
    CHECK(preparation.unresponsive_players(2.5) == std::vector<PlayerId>{2});
    Round release;
    CHECK(release.start(Mode::hunter, downtown, members, 1., 1));
    for (PlayerId player : {1, 2, 3}) CHECK(release.event(player, 1, Event::prepared, 1.1));
    release.tick(3.1);
    CHECK(release.event(3, 1, Event::released, 3.1));
    CHECK(release.contact(3, 5.1, 5.1));
    release.tick(5.1);
    CHECK(release.unresponsive_players(5.1) == std::vector<PlayerId>{2});
}

void release_timeout_excludes_the_peer_from_automatic_replacement() {
    FakeTransport transport;
    Room room(transport);
    for (Connection connection : {1, 2, 3}) {
        CHECK(room.join(connection, static_cast<PlayerId>(connection + 1), 0));
        CHECK(room.receive(connection, state_message(downtown), 0.));
    }
    room.schedule_match(Mode::one_life, Route::single, 0, 2);
    room.tick(1.);
    for (Connection connection : {1, 2, 3}) CHECK(room.receive(connection,
        R"(J{"type":"level_loaded","sequence":1,"error":""})", 2.));
    room.tick(2.);
    for (Connection connection : {1, 2, 3}) CHECK(room.receive(connection,
        R"(J{"type":"one_life_event","round":1,"kind":"prepared"})", 2.1));
    room.tick(5.1);
    for (Connection connection : {2, 3}) CHECK(room.receive(connection,
        R"(J{"type":"one_life_event","round":1,"kind":"released"})", 5.1));
    room.tick(6.1);
    CHECK(latest_match(transport).at("phase") == "cancelled");
    room.tick(8.2);
    const auto next = latest_match(transport);
    CHECK(next.at("phase") == "loading");
    CHECK(next.at("players").size() == 2 && !next.at("players").contains("2"));
    room.disconnected(1, 8.3);
    CHECK(latest_match(transport).at("id") == next.at("id"));
    CHECK(latest_match(transport).at("phase") == "loading");
    CHECK(room.join(4, 5, 0));
    CHECK(room.receive(4, state_message(downtown), 8.4));
    for (Connection connection : {2, 3}) CHECK(room.receive(connection,
        R"(J{"type":"level_loaded","sequence":2,"error":""})", 8.5));
    room.tick(8.5);
    CHECK(room.round().players.size() == 2 && !room.round().players.contains(5));
}

void handshake_limits_and_authority() {
    FakeTransport transport;
    Room room(transport);
    CHECK(!room.receive(2, state_message(downtown), 1));
    CHECK(!room.join(2, 2, 128));
    CHECK(!room.join(2, 0, 0));
    CHECK(room.player_count() == 0);
    CHECK(room.join(3, 2, 0));
    CHECK(room.player_count() == 1);
    CHECK(read_control(transport.sent[0].data) == Json({{"type","welcome"}, {"player", 2}}));
    CHECK(!room.join(3, 2, 0));
    CHECK(!room.join(4, 2, 0));
    CHECK(room.receive(3, state_message(downtown), 1));
    CHECK(!room.receive(3, state_message(construction, 0), 1));
    CHECK(!room.receive(3, state_message(downtown, 2, 1), 1));
    CHECK(room.receive(3, state_message("", 2, 0, true), 1));
    CHECK(room.receive(3, state_message(downtown, 3, 1), 1));
}

void relay_filters_identity_level_and_duplicates() {
    FakeTransport transport;
    Room room(transport);
    for (int id = 1; id <= 3; ++id) {
        CHECK(room.join(id, static_cast<PlayerId>(id + 1), 0));
        CHECK(room.receive(id, state_message(id == 3 ? construction : downtown), 1));
    }
    transport.sent.clear();
    Pose pose;
    pose.player = 2;
    pose.epoch = 1;
    pose.sequence = 1;
    pose.level = digest(downtown);
    pose.mesh = digest(control(mesh));
    pose.vertices = {{1, 1}};
    CHECK(!room.receive(2, *encode_pose(pose), 1));
    CHECK(room.receive(1, *encode_pose(pose), 1));
    CHECK(room.receive(1, *encode_pose(pose), 1));
    CHECK(transport.sent.size() == 1 && transport.sent.front().to == 2 && !transport.sent.front().reliable);
    room.disconnected(1, 2);
    CHECK(room.player_count() == 2);
    CHECK(read_control(transport.sent.back().data)->at("type") == "remove");
}

void pause_state_reaches_peers_and_late_joiners_without_a_new_epoch() {
    FakeTransport transport;
    Room room(transport);
    CHECK(room.join(1, 1, 0) && room.join(2, 2, 0));
    auto packet = *read_control(state_message(downtown));
    CHECK(room.receive(1, control(packet), 1.));
    packet["state"]["paused"] = true;
    transport.sent.clear();
    CHECK(room.receive(1, control(packet), 2.));
    CHECK(transport.sent.size() == 1 && transport.sent[0].to == 2 && transport.sent[0].reliable);
    auto state = read_state(read_control(transport.sent[0].data)->at("state"));
    CHECK(state && state->paused && state->epoch == 1);
    transport.sent.clear();
    CHECK(room.join(3, 3, 0));
    bool received = false;
    for (const auto& sent : transport.sent) {
        const auto message = read_control(sent.data);
        if (sent.to != 3 || !message || message->value("type", "") != "peer" || message->at("player") != 1) continue;
        state = read_state(message->at("state"));
        CHECK(state && state->paused && state->epoch == 1);
        received = true;
    }
    CHECK(received);
    packet["state"].erase("paused");
    transport.sent.clear();
    CHECK(room.receive(1, control(packet), 3.));
    CHECK(transport.sent.size() == 2);
    for (const auto& sent : transport.sent) {
        state = read_state(read_control(sent.data)->at("state"));
        CHECK(state && !state->paused && state->epoch == 1);
    }
}

void terminal_reports_accept_bounded_clock_lead_without_accepting_future_results() {
    for (const auto mode : {Mode::one_life, Mode::team}) {
        for (const auto kind : {"dead", "finished"}) {
            for (const auto lead : {.001, .025, .026}) {
                FakeTransport transport;
                Room room(transport);
                for (Connection connection : {1, 2}) {
                    CHECK(room.join(connection, static_cast<PlayerId>(connection + 1), 0));
                    CHECK(room.receive(connection, state_message(downtown), 0.));
                }
                CHECK(room.start(mode, downtown, 1.));
                for (Connection connection : {1, 2}) CHECK(room.receive(connection,
                    R"(J{"type":"one_life_event","round":1,"kind":"prepared"})", 1.));
                room.tick(3.);
                for (Connection connection : {1, 2}) CHECK(room.receive(connection,
                    R"(J{"type":"one_life_event","round":1,"kind":"released"})", 5.));
                room.tick(5.);
                const PlayerId victim = 2;
                const Connection connection = 1;
                CHECK(room.round().phase == Phase::running && room.round().players.at(victim).life == Life::running);
                CHECK(room.receive(connection, control({{"type", "one_life_event"}, {"round", 1}, {"epoch", 1},
                    {"kind", kind}, {"occurred_at", 5. + lead}, {"elapsed", .5}}), 5.) == (lead <= .025));
                const auto expected = lead > .025 ? Life::running
                    : std::string_view(kind) == "dead" ? Life::dead : Life::finished;
                CHECK(room.round().players.at(victim).life == expected);
                if (lead <= .025) {
                    const auto revision = room.round().revision;
                    CHECK(room.receive(connection, control({{"type", "one_life_event"}, {"round", 1}, {"epoch", 1},
                        {"kind", kind}, {"occurred_at", 5. + lead}, {"elapsed", .5}}), 5.01));
                    CHECK(room.round().revision == revision);
                }
            }
        }
    }
}

void routes_skip_bonus_levels() {
    CHECK(level_index(construction) == 20);
    CHECK(level_key(20) == construction);
    CHECK(ordered_route(0, Route::game).size() == 33);
    CHECK(ordered_route(9, Route::location) == std::vector<std::size_t>{9, 10});
    CHECK(ordered_route(11, Route::game).empty());
}

void room_observes_round_events_and_counts() {
    FakeTransport transport;
    Room room(transport);
    CHECK(room.join(1, 2, 0));
    CHECK(room.receive(1, state_message(downtown), 0));
    CHECK(room.start(Mode::one_life, downtown, 1));
    CHECK(room.receive(1, R"(J{"type":"one_life_event","kind":"prepared","round":1})", 2));
    room.tick(3);
    CHECK(room.round().phase == Phase::running);
    CHECK(room.receive(1, R"(J{"type":"one_life_event","kind":"released","round":1})", 3));
    CHECK(room.receive(1, R"(J{"type":"one_life_event","kind":"finished","elapsed":1,"occurred_at":4,"round":1,"epoch":1})", 4));
    CHECK(room.round().phase == Phase::results);
    CHECK(std::ranges::any_of(transport.sent, [](const auto& packet) {
        const auto value = read_control(packet.data);
        return value && value->at("type") == "population" && value->at("levels") == Json::array({Json::array({0, 1})});
    }));
}

struct Delivery {
    double arrival;
    Pose pose;
};

constexpr double units_per_tick = 10.;

std::vector<Delivery> running_poses(std::uint32_t ticks, std::span<const double> latencies) {
    std::vector<Delivery> deliveries;
    for (std::uint32_t tick = 0; tick < ticks; tick += 2) {
        Pose pose;
        pose.sequence = tick / 2 + 1;
        pose.stamp = 1. + tick * SimulationClock::tick_seconds;
        pose.anchor = {units_per_tick * tick, 0.};
        pose.vertices = {{units_per_tick * tick + 3., 40.}};
        const auto sent = 10. + tick * SimulationClock::tick_seconds;
        deliveries.push_back({sent + latencies[pose.sequence % latencies.size()], pose});
    }
    return deliveries;
}

struct ReplayFrame {
    std::optional<Pose> pose;
    double newest_x{};
};

std::vector<ReplayFrame> play(Replay& replay, const std::vector<Delivery>& deliveries, std::uint32_t frames) {
    std::vector<ReplayFrame> result;
    std::size_t delivered = 0;
    double newest_x = 0.;
    for (std::uint32_t frame = 0; frame < frames; ++frame) {
        const auto now = 10.004 + frame * SimulationClock::tick_seconds;
        for (; delivered < deliveries.size() && deliveries[delivered].arrival <= now; ++delivered) {
            CHECK(replay.receive(deliveries[delivered].pose, now));
            newest_x = deliveries[delivered].pose.anchor[0];
        }
        result.push_back({replay.visible(now), newest_x});
    }
    return result;
}

void hunter_replay_leads_the_root_without_changing_the_joint_timeline() {
    Replay buffered, focused, distant;
    const auto deliveries = running_poses(120, std::array{.002, .008, .015});
    std::size_t delivered = 0;
    double previous_lead = 0.;
    for (unsigned tick = 0; tick < 150; ++tick) {
        const auto now = 10.02 + tick * SimulationClock::tick_seconds;
        for (; delivered < deliveries.size() && deliveries[delivered].arrival <= now; ++delivered) {
            for (auto* replay : {&buffered, &focused, &distant}) CHECK(replay->receive(deliveries[delivered].pose, now));
        }
        const auto local_x = units_per_tick * tick + 240.;
        const auto normal = buffered.visible(now);
        const auto nearby = focused.visible(now, HunterReplayFocus{{local_x, 0.}, 250., 2.});
        const auto far = distant.visible(now, HunterReplayFocus{{local_x, 1000.}, 250., 2.});
        CHECK(normal && nearby && far);
        CHECK(far->anchor == normal->anchor);
        CHECK(nearby->stamp == normal->stamp && nearby->anchor[1] == normal->anchor[1]);
        CHECK(std::abs(nearby->vertices[0][0] - nearby->anchor[0] - 3.) < 1e-8);
        CHECK(nearby->vertices[0][1] == normal->vertices[0][1]);
        const auto lead = nearby->anchor[0] - normal->anchor[0];
        CHECK(lead >= -1e-8 && lead <= 48. + 1e-8);
        CHECK(std::abs(lead - previous_lead) <= 2.5 + 1e-8);
        if (tick >= 30 && tick < 118) CHECK(lead > units_per_tick);
        if (tick >= 140) CHECK(lead == 0.);
        previous_lead = lead;
    }
}

void hunter_replay_drops_the_horizontal_lead_on_teleport() {
    Replay replay;
    const auto deliveries = running_poses(60, std::array{.002});
    for (const auto& delivery : deliveries) {
        CHECK(replay.receive(delivery.pose, delivery.arrival));
        const auto visible = replay.visible(delivery.arrival + SimulationClock::tick_seconds,
                                           HunterReplayFocus{{delivery.pose.anchor[0], 0.}, 250., 2.});
        CHECK(visible);
    }
    const auto& last = deliveries.back();
    const auto before = replay.visible(last.arrival);
    const auto unadjusted = replay.pose_at(before->stamp);
    CHECK(before->anchor[0] > unadjusted->anchor[0] + units_per_tick);
    auto teleported = last.pose;
    ++teleported.sequence;
    teleported.stamp += 1. / 30;
    teleported.anchor = {5000., 0.};
    CHECK(replay.receive(teleported, last.arrival + 1. / 30));
    const auto visible = replay.visible(last.arrival + 1. / 30);
    CHECK(visible && visible->anchor == teleported.anchor);
}

void replay_shows_new_history_at_once_and_expires_stale_history() {
    Replay replay;
    Pose pose;
    pose.stamp = 1.;
    pose.sequence = 1;
    pose.vertices = {{1., 1.}};
    CHECK(replay.receive(pose, 10.));
    const auto first = replay.visible(10.);
    CHECK(first && first->anchor[0] == 0. && first->vertices[0][0] == 1.);
    CHECK(!replay.receive(pose, 10.01));
    pose.stamp = 1.03;
    pose.sequence = 2;
    pose.anchor = {1000., 0.};
    pose.vertices = {{1001., 1.}};
    CHECK(replay.receive(pose, 10.03));
    const auto teleported = replay.visible(10.04);
    CHECK(teleported && teleported->anchor[0] == 1000. && teleported->vertices[0][0] == 1001.);
    CHECK(!replay.visible(10.78));
    pose.epoch = 1;
    pose.stamp = 2.;
    pose.sequence = 1;
    CHECK(replay.receive(pose, 11.));
    CHECK(replay.visible(11.).has_value());
}

void replay_samples_shape_and_position_from_the_same_moment() {
    Replay replay;
    Pose pose;
    pose.stamp = 1.;
    pose.sequence = 1;
    pose.vertices = {{0., 0.}};
    CHECK(replay.receive(pose, 10.));
    pose.stamp = 1.04;
    pose.sequence = 2;
    pose.anchor = {40., 0.};
    pose.vertices = {{43., 40.}};
    CHECK(replay.receive(pose, 10.04));

    const auto middle = replay.pose_at(10.02);
    CHECK(middle && std::abs(middle->anchor[0] - 20.) < 1e-9);
    CHECK(std::abs(middle->vertices[0][0] - 21.5) < 1e-9 && std::abs(middle->vertices[0][1] - 20.) < 1e-9);
}

void replay_resumes_at_the_first_fresh_pose_after_expiry() {
    Replay replay;
    Pose pose;
    pose.sequence = 4;
    pose.stamp = 1.;
    CHECK(replay.receive(pose, 10.));
    CHECK(replay.visible(10.));
    CHECK(!replay.visible(10.8));
    pose.sequence = 5;
    pose.stamp = 1.9;
    pose.anchor[0] = 450.;
    CHECK(replay.receive(pose, 10.9));
    CHECK(replay.visible(10.9)->anchor == pose.anchor);
}

void replay_keeps_sequence_order_when_depth_data_changes() {
    Replay replay;
    Pose pose;
    pose.vertices = {{0., 0.}};
    pose.stamp = 1.;
    pose.sequence = 5;
    CHECK(replay.receive(pose, 10.));
    pose.depths = {2.f};
    --pose.sequence;
    CHECK(!replay.receive(pose, 10.01));
    pose.sequence = 6;
    pose.stamp += .033;
    CHECK(replay.receive(pose, 10.04));
    CHECK(replay.visible(10.04)->depths == pose.depths);
}

void replay_preserves_joint_motion_between_matching_screen_positions() {
    for (const bool depth_only : {false, true}) {
        Replay replay;
        Pose pose;
        for (unsigned i = 0; i <= 5; ++i) {
            pose.sequence = i + 1;
            pose.stamp = 1. + i * .02;
            pose.vertices = {{0., !depth_only && i == 3 ? 8. : 0.}};
            pose.depths = {depth_only ? static_cast<float>(i * 4) : 0.f};
            CHECK(replay.receive(pose, 10. + i * .02));
        }
        const auto first = replay.visible(10.10);
        const auto second = replay.visible(10.11);
        CHECK(first && second);
        CHECK(second->stamp - first->stamp <= .011001);
    }
}

void replay_does_not_rewind_between_callbacks_on_the_same_tick() {
    Replay replay;
    for (const auto& delivery : running_poses(10, std::array{.01}))
        CHECK(replay.receive(delivery.pose, delivery.arrival));
    const auto first = replay.visible(10.16);
    const auto earlier = replay.visible(10.15997);
    CHECK(first && earlier && first->anchor == earlier->anchor);
}

void replay_settles_on_the_smallest_delay_that_still_interpolates() {
    constexpr std::array latencies{.012, .016, .020};
    Replay replay;
    const auto frames = play(replay, running_poses(600, latencies), 480);
    for (std::size_t frame = 120; frame < frames.size(); ++frame) {
        const auto& current = frames[frame];
        CHECK(current.pose && current.pose->anchor[0] <= current.newest_x);
        CHECK(std::abs(current.pose->anchor[0] - frames[frame - 1].pose->anchor[0] - units_per_tick) < 1e-6);
        CHECK(current.newest_x - current.pose->anchor[0] < units_per_tick / SimulationClock::tick_seconds * interpolation_delay);
    }
}

void replay_changes_playback_speed_gradually_when_packets_arrive_later() {
    constexpr std::array latencies{.012, .016, .020};
    auto deliveries = running_poses(600, latencies);
    for (auto& delivery : deliveries) {
        if (delivery.pose.stamp >= 4.) delivery.arrival += .04;
    }
    Replay replay;
    const auto frames = play(replay, deliveries, 480);
    for (std::size_t frame = 120; frame < frames.size(); ++frame) {
        CHECK(frames[frame].pose.has_value());
        const auto advance = frames[frame].pose->anchor[0] - frames[frame - 1].pose->anchor[0];
        CHECK(advance >= (1. - .1) * units_per_tick - 1e-6 && advance <= units_per_tick + 1e-6);
    }
    for (std::size_t frame = 360; frame < frames.size(); ++frame) {
        CHECK(frames[frame].pose->anchor[0] <= frames[frame].newest_x);
    }
}

void replay_returns_to_its_short_delay_after_a_single_stall() {
    constexpr std::array latencies{.012, .016, .020};
    auto deliveries = running_poses(600, latencies);
    for (auto& delivery : deliveries) {
        if (delivery.pose.stamp >= 4. && delivery.pose.stamp < 4.06) delivery.arrival = 13.08;
    }
    Replay replay;
    const auto frames = play(replay, deliveries, 480);
    const auto lag = [&](std::size_t frame) { return frames[frame].newest_x - frames[frame].pose->anchor[0]; };
    double settled_lag = 0.;
    for (std::size_t frame = 120; frame < 170; ++frame) settled_lag = std::max(settled_lag, lag(frame));
    double stalled_lag = 0.;
    for (std::size_t frame = 180; frame < 260; ++frame) stalled_lag = std::max(stalled_lag, lag(frame));
    CHECK(stalled_lag > settled_lag + 10.);
    for (std::size_t frame = 300; frame < frames.size(); ++frame) CHECK(lag(frame) <= settled_lag + 1e-6);
}

void replay_removes_excess_delay_while_the_remote_stands_still() {
    constexpr std::array latencies{.012, .016, .020};
    auto deliveries = running_poses(600, latencies);
    for (auto& delivery : deliveries) {
        const auto moving_ticks = std::max(0., (delivery.pose.stamp - 3.) / SimulationClock::tick_seconds);
        delivery.pose.anchor[0] = units_per_tick * moving_ticks;
        delivery.pose.vertices[0][0] = delivery.pose.anchor[0] + 3.;
    }
    for (auto& delivery : deliveries) {
        if (delivery.pose.stamp < 1.5) delivery.arrival += .3;
    }
    Replay replay;
    const auto frames = play(replay, deliveries, 480);
    const auto moving = std::ranges::find_if(frames, [](const auto& frame) { return frame.pose && frame.pose->anchor[0] > 0.; });
    CHECK(moving != frames.end());
    for (auto frame = std::next(moving, 2); frame != frames.end(); ++frame) {
        CHECK(std::abs(frame->pose->anchor[0] - std::prev(frame)->pose->anchor[0] - units_per_tick) < 1e-6);
        CHECK(frame->pose->anchor[0] <= frame->newest_x);
    }
}

void replay_bounds_prediction_when_packets_stop() {
    constexpr std::array latencies{.012};
    Replay replay;
    const auto frames = play(replay, running_poses(120, latencies), 180);
    const auto last_x = frames.back().newest_x;
    CHECK(!frames.front().pose);
    const auto expired = std::ranges::find_if(frames.begin() + 1, frames.end(), [](const auto& frame) { return !frame.pose; });
    CHECK(expired != frames.end() && std::all_of(expired, frames.end(), [](const auto& frame) { return !frame.pose; }));
    for (auto frame = frames.begin() + 2; frame != expired; ++frame) {
        CHECK(frame->pose->anchor[0] >= std::prev(frame)->pose->anchor[0]);
        CHECK(frame->pose->anchor[0] <= last_x + 60.);
    }

    Replay irregular;
    Pose pose;
    pose.stamp = 1.;
    pose.sequence = 1;
    CHECK(irregular.receive(pose, 10.));
    pose.stamp = 1.001;
    pose.sequence = 2;
    pose.anchor = {10., 0.};
    CHECK(irregular.receive(pose, 10.001));
    CHECK(irregular.pose_at(10.05)->anchor[0] == 10.);
}

void replay_bounds_jump_fall_stop_and_reversal_with_jitter_and_loss() {
    const auto position = [](double seconds) -> Point {
        const auto x = seconds < 1.4 ? 300. * seconds : seconds < 2. ? 420. : 420. - 300. * (seconds - 2.);
        const auto air = std::clamp(seconds - .8, 0., 1.);
        return {x, 400. * air * (1. - air)};
    };
    for (const bool impaired : {false, true}) {
        constexpr std::array jitter{0., .010, .050, .025, .005};
        std::vector<Delivery> deliveries;
        for (unsigned tick = 0; tick < 240; tick += 2) {
            if (impaired && tick % 14 == 12) continue;
            Pose pose; pose.epoch = 1; pose.sequence = tick / 2 + 1; pose.stamp = tick / 60.;
            pose.anchor = position(pose.stamp); pose.vertices = {pose.anchor};
            deliveries.push_back({10. + pose.stamp + .020 + (impaired ? jitter[pose.sequence % jitter.size()] : 0.), pose});
        }
        std::ranges::sort(deliveries, {}, &Delivery::arrival);
        Replay replay;
        std::size_t next = 0, visible = 0;
        Point newest{};
        const auto offset = deliveries.front().arrival - deliveries.front().pose.stamp;
        double maximum_error = 0.;
        for (unsigned tick = 0; tick < 285; ++tick) {
            const auto now = 10. + tick / 60.;
            while (next < deliveries.size() && deliveries[next].arrival <= now) {
                const auto& delivery = deliveries[next++];
                if (replay.receive(delivery.pose, delivery.arrival)) newest = delivery.pose.anchor;
            }
            const auto sampled = replay.visible(now);
            if (!sampled) continue;
            ++visible;
            const auto truth = position(sampled->stamp - offset);
            const auto error = std::hypot(sampled->anchor[0] - truth[0], sampled->anchor[1] - truth[1]);
            if (sampled->stamp - offset <= 3.9) maximum_error = std::max(maximum_error, error);
            CHECK(std::hypot(sampled->anchor[0] - newest[0], sampled->anchor[1] - newest[1]) <= 100.);
        }
        CHECK(visible > 200 && maximum_error < 25.);
        CHECK(!replay.visible(15.));
        Pose restarted; restarted.epoch = 2; restarted.sequence = 1; restarted.stamp = 0.;
        restarted.anchor = {1000., 500.}; restarted.vertices = {restarted.anchor};
        CHECK(replay.receive(restarted, 15.1));
        CHECK(replay.visible(15.1)->anchor == restarted.anchor);
    }
}

void simulation_clock_spaces_ticks_evenly_despite_frame_time_jitter() {
    constexpr std::array frame_delays{.006, 0., .009, .003, .012};
    SimulationClock clock;
    for (std::uint32_t tick = 0; tick < 40; ++tick) {
        const auto previous = clock.seconds();
        clock.advance(tick, 5. + tick * SimulationClock::tick_seconds + frame_delays[tick % frame_delays.size()]);
        CHECK(clock.lag() >= 0. && clock.lag() <= SimulationClock::maximum_tick_lag + 1e-12);
        if (tick > frame_delays.size()) CHECK(std::abs(clock.seconds() - previous - SimulationClock::tick_seconds) < 1e-9);
    }
}

void simulation_clock_stays_monotonic_through_pauses_and_tick_resets() {
    SimulationClock clock;
    clock.advance(100, 1.);
    auto previous = clock.seconds();
    for (int frame = 1; frame <= 30; ++frame) {
        clock.advance(100, 1. + frame * .0167);
        CHECK(clock.seconds() >= previous);
        CHECK(clock.lag() <= SimulationClock::maximum_tick_lag + 1e-12);
        previous = clock.seconds();
    }
    clock.advance(3, 1.6);
    CHECK(clock.seconds() >= previous && clock.lag() == 0.);
    previous = clock.seconds();
    clock.advance(5000, 1.62);
    CHECK(clock.seconds() > previous && clock.seconds() <= 1.62);
    previous = clock.seconds();
    clock.advance(5001, 1.61);
    CHECK(clock.seconds() == previous);
}

void simulation_clock_returns_to_the_earliest_tick_phase_after_a_pause() {
    constexpr std::array frame_delays{.006, .011, .002, .009, .014};
    SimulationClock clock;
    for (int frame = 0; frame < 30; ++frame) clock.advance(20, 3. + frame * SimulationClock::tick_seconds);
    for (std::uint32_t tick = 1; tick <= 40; ++tick) {
        clock.advance(tick, 3.6 + tick * SimulationClock::tick_seconds + frame_delays[tick % frame_delays.size()]);
    }
    CHECK(std::abs(clock.seconds() - (3.6 + 40 * SimulationClock::tick_seconds + .002)) < 1e-9);
}

void a_held_viewer_interpolates_remote_joints_on_every_frame() {
    constexpr std::array latencies{.012};
    auto deliveries = running_poses(300, latencies);
    for (auto& delivery : deliveries) {
        delivery.pose.vertices[0][1] = 100. * delivery.pose.stamp;
    }
    Replay replay;
    SimulationClock viewer;
    std::size_t delivered = 0;
    std::optional<Pose> previous;
    for (unsigned frame = 0; frame < 250; ++frame) {
        const auto now = 10.004 + frame * SimulationClock::tick_seconds;
        const bool held = frame >= 80 && frame < 200;
        const auto ticks = frame < 80 ? frame : frame - 80;
        viewer.advance(held ? std::nullopt : std::optional(ticks), now);
        while (delivered < deliveries.size() && deliveries[delivered].arrival <= now) {
            CHECK(replay.receive(deliveries[delivered++].pose, now));
        }
        auto current = replay.visible(now - viewer.lag());
        if (frame >= 70) {
            CHECK(previous && current);
            CHECK(std::abs(current->anchor[0] - previous->anchor[0] - units_per_tick) < 1e-6);
            CHECK(std::abs(current->vertices[0][1] - previous->vertices[0][1]
                - 100. * SimulationClock::tick_seconds) < 1e-6);
        }
        previous = std::move(current);
    }
}

void replay_tracks_tick_positions_despite_frame_time_jitter() {
    constexpr std::array sender_delays{.004, 0., .009, .002, .007};
    constexpr std::array receiver_delays{.003, .010, 0.};
    struct Delivery {
        double arrival;
        Pose pose;
    };
    std::vector<Delivery> deliveries;
    SimulationClock sender_clock;
    for (std::uint32_t tick = 0; tick < 420; ++tick) {
        const auto frame_seconds = 10. + tick * SimulationClock::tick_seconds + sender_delays[tick % sender_delays.size()];
        sender_clock.advance(tick, frame_seconds);
        if (tick % 2) continue;
        Pose pose;
        pose.sequence = tick + 1;
        pose.stamp = sender_clock.seconds();
        pose.anchor = {units_per_tick * tick, 0.};
        deliveries.push_back({frame_seconds + .012, pose});
    }

    Replay replay;
    SimulationClock receiver_clock;
    std::size_t delivered = 0;
    std::optional<double> previous_x;
    for (std::uint32_t tick = 0; tick < 400; ++tick) {
        const auto now = 10.005 + tick * SimulationClock::tick_seconds + receiver_delays[tick % receiver_delays.size()];
        receiver_clock.advance(tick, now);
        for (; delivered < deliveries.size() && deliveries[delivered].arrival <= now; ++delivered) {
            CHECK(replay.receive(deliveries[delivered].pose, now));
        }
        const auto visible = replay.visible(now - receiver_clock.lag());
        if (tick < 150) continue;
        CHECK(visible.has_value());
        if (previous_x) CHECK(std::abs(visible->anchor[0] - *previous_x - units_per_tick) < 1e-6);
        previous_x = visible->anchor[0];
    }
}

void population_snapshot_rejects_malformed_or_unsorted_counts() {
    const auto snapshot = read_population({{"revision", 7}, {"levels", Json::array({Json::array({0, 2}),
        Json::array({12, 1}), Json::array({59, 3})})}});
    CHECK(snapshot && snapshot->revision == 7);
    CHECK(snapshot->levels[0] == 2 && snapshot->levels[12] == 1 && snapshot->levels[59] == 3);
    CHECK(snapshot->levels[1] == 0);
    for (const auto& invalid : {R"({"revision":0,"levels":[]})", R"({"revision":1,"levels":[[0,0]]})",
            R"({"revision":1,"levels":[[60,1]]})", R"({"revision":1,"levels":[[1,65536]]})",
            R"({"revision":1,"levels":[[1,2],[1,2]]})", R"({"revision":1,"levels":[[1,2],[0,2]]})"}) {
        CHECK(!read_population(Json::parse(invalid)));
    }
}

void population_updates_each_second_and_publishes_empty_levels() {
    FakeTransport transport;
    Room room(transport);
    CHECK(room.join(1, 2, 0));
    CHECK(room.receive(1, state_message(downtown), 0.));
    room.tick(0.);
    CHECK(room.population_snapshot().at("levels") == Json::array({Json::array({0, 1})}));
    const auto revision = room.population_revision();
    CHECK(room.receive(1, state_message(construction, 2), .1));
    room.tick(.5);
    CHECK(room.population_revision() == revision);
    room.tick(1.);
    CHECK(room.population_revision() == revision + 1);
    CHECK(room.population_snapshot().at("levels") == Json::array({Json::array({20, 1})}));
    room.disconnected(1, 1.1);
    room.tick(2.);
    CHECK(room.population_snapshot().at("levels").empty());
    const auto empty_revision = room.population_revision();
    room.tick(3.);
    CHECK(room.population_revision() == empty_revision);
}

void match_waits_for_load_and_presentation_confirmations() {
    FakeTransport transport;
    Room room(transport);
    CHECK(room.join(1, 2, 0));
    CHECK(room.receive(1, state_message(downtown), 0));
    CHECK(room.join(2, 3, 0));
    CHECK(room.receive(2, state_message(downtown), 0));
    CHECK(room.start_match(Mode::one_life, Route::location, 9, 1));
    CHECK(room.receive(2, R"(J{"type":"level_loaded","sequence":1,"error":""})", 2));
    CHECK(room.receive(2, state_message(level_key(9), 2), 2));
    CHECK(room.receive(1, R"(J{"type":"level_loaded","sequence":2,"error":""})", 2));
    room.tick(2);
    CHECK(room.round().phase == Phase::idle);
    CHECK(room.receive(1, R"(J{"type":"level_loaded","sequence":1,"error":""})", 2));
    room.tick(2);
    CHECK(room.round().phase == Phase::idle);
    CHECK(room.receive(1, state_message(level_key(9), 2), 3));
    room.tick(3);
    CHECK(room.round().phase == Phase::countdown && room.round().level == level_key(9));
    CHECK(room.receive(1, R"(J{"type":"one_life_event","kind":"prepared","round":1})", 4));
    CHECK(room.receive(2, R"(J{"type":"one_life_event","kind":"prepared","round":1})", 4));
    room.tick(5);
    CHECK(room.receive(1, R"(J{"type":"one_life_event","kind":"released","round":1})", 5));
    const auto release = room.round().players.at(3).release_at;
    room.tick(release);
    CHECK(room.receive(2, R"(J{"type":"one_life_event","kind":"released","round":1})", release));
    const auto finish = release + 1.;
    for (const Connection player : {1, 2}) {
        CHECK(room.receive(player, control({{"type", "one_life_event"}, {"kind", "finished"},
            {"occurred_at", finish}, {"elapsed", finish - room.round().players.at(player + 1).release_at},
            {"round", 1}, {"epoch", 2}}), finish));
    }
    room.tick(finish);
    CHECK(read_control(transport.sent.back().data)->at("state").at("match").at("phase") == "between");
    for (const Connection player : {1, 2}) {
        CHECK(room.receive(player, R"(J{"type":"one_life_event","kind":"presented","round":1})", finish + 1.));
    }
    room.tick(finish + 1.);
    CHECK(room.round().phase == Phase::idle);
    CHECK(std::ranges::any_of(transport.sent, [](const Packet& packet) {
        const auto value = read_control(packet.data);
        return value && value->at("type") == "load_level" && value->at("sequence") == 2
            && value->at("level") == "DOWNTOWN_STORY_11";
    }));
}

void selected_match_restarts_after_a_confirmed_transfer() {
    FakeTransport transport;
    Room room(transport);
    CHECK(room.join(1, 2, 0));
    CHECK(room.receive(1, state_message(downtown), 0));
    CHECK(room.join(2, 3, 0));
    CHECK(room.receive(2, state_message(downtown), 0));
    CHECK(!room.restart_match(1));
    CHECK(room.select_match(Mode::one_life, Route::location, 9, 4));
    CHECK(room.receive(1, R"(J{"type":"level_loaded","sequence":1,"error":""})", 5));
    CHECK(room.receive(1, state_message(level_key(9), 2), 5));
    CHECK(room.receive(2, R"(J{"type":"level_loaded","sequence":1,"error":""})", 5));
    CHECK(room.receive(2, state_message(level_key(9), 2), 5));
    room.tick(5);
    CHECK(room.round().phase == Phase::countdown);
    transport.sent.clear();
    CHECK(room.restart_match(6));
    CHECK(room.round().phase == Phase::idle);
    CHECK(std::ranges::any_of(transport.sent, [](const Packet& packet) {
        const auto value = read_control(packet.data);
        return value && value->at("type") == "load_level" && value->at("sequence") == 2;
    }));
}

std::string infection_session(const FakeTransport& transport) {
    for (auto packet = transport.sent.rbegin(); packet != transport.sent.rend(); ++packet) {
        const auto message = read_control(packet->data);
        if (message && message->value("type", Json{}) == "one_life") {
            return message->at("state").at("session").get<std::string>();
        }
    }
    throw std::runtime_error("No Infection round snapshot");
}

Json infection_event(std::string_view session, std::string_view kind, uint32_t epoch = 1) {
    return {{"type", "one_life_event"}, {"kind", kind}, {"round", 1}, {"epoch", epoch}, {"session", session}};
}

Connection start_infection_match(Room& room, const FakeTransport& transport, MatchFormat format = MatchFormat::route) {
    auto supported = *read_control(state_message(downtown));
    supported["state"]["infection_v2"] = true;
    auto in_menu = *read_control(state_message("", 0, 0, true));
    in_menu["state"]["infection_v2"] = true;
    CHECK(room.join(1, 1, 0));
    CHECK(room.receive(1, control(in_menu), 0.));
    for (Connection peer : {2, 3}) {
        CHECK(room.join(peer, static_cast<PlayerId>(peer), 0));
        CHECK(room.receive(peer, control(in_menu), 0.));
    }
    CHECK(!room.select_match(Mode::infection, Route::location, 0, .1));
    if (format == MatchFormat::series) {
        CHECK(room.invite_match(Mode::infection, Route::single, 0, .1, format));
    } else {
        CHECK(room.select_match(Mode::infection, Route::single, 0, .1));
    }
    for (Connection peer : {1, 2, 3}) {
        CHECK(room.receive(peer, control(in_menu), .2));
        CHECK(room.receive(peer, control(supported), .9));
        CHECK(room.receive(peer, R"(J{"type":"level_loaded","sequence":1,"error":""})", 1.));
    }
    room.tick(1.);
    const auto infected = room.round().hunter;
    const auto session = infection_session(transport);
    CHECK(room.receive(infected, control(infection_event("", "prepared")), 1.1));
    CHECK(!room.round().players.at(static_cast<PlayerId>(infected)).prepared);
    for (Connection peer : {1, 2, 3}) {
        CHECK(room.receive(peer, control(infection_event(session, "prepared")), 1.));
    }
    room.tick(1.);
    room.tick(3.);
    for (Connection peer : {1, 2, 3}) {
        if (peer == infected) continue;
        CHECK(room.receive(peer, control(infection_event(session, "released")), 3.));
    }
    CHECK(room.receive(infected, control(infection_event(session, "released")), 3.9));
    CHECK(room.round().players.at(static_cast<PlayerId>(infected)).life == Life::waiting);
    CHECK(room.receive(infected, control(infection_event(session, "released")), 4.));
    return infected;
}

void infection_contact(Room& room, std::string_view session, Connection peer, uint32_t epoch,
                       uint32_t tick, double stamp, double x) {
    HunterSample sample;
    sample.session = session;
    sample.round = 1;
    sample.epoch = epoch;
    sample.pose = {tick + 1, stamp, {x, 0.}, 1};
    sample.rules = CatchRules{};
    sample.contacts.push_back(sample.pose);
    const auto data = encode_hunter_sample(sample);
    CHECK(data && room.receive(peer, *data, stamp));
}

void infection_advances_after_survivors_finish_or_fall_while_infected_is_still_running() {
    FakeTransport transport;
    Room room(transport, 8);
    const auto infected = start_infection_match(room, transport, MatchFormat::series);
    const auto session = infection_session(transport);
    const auto runner = infected == 1 ? Connection{2} : Connection{1};
    const auto faller = static_cast<Connection>(6) - infected - runner;
    auto finish = infection_event(session, "finished");
    finish["elapsed"] = 1.1;
    finish["occurred_at"] = 4.1;
    infection_contact(room, session, runner, 1, 1, 4.1, 700.);
    CHECK(room.receive(runner, control(finish), 4.1));
    room.tick(4.36);
    CHECK(room.round().phase == Phase::running);
    CHECK(room.round().players.at(static_cast<PlayerId>(runner)).life == Life::finished);
    CHECK(!room.round().players.at(static_cast<PlayerId>(runner)).infectious_at);
    auto death = infection_event(session, "dead");
    death["elapsed"] = 1.6;
    death["occurred_at"] = 4.6;
    infection_contact(room, session, infected, 1, 1, 4.5, 100.);
    infection_contact(room, session, faller, 1, 1, 4.6, 700.);
    CHECK(room.receive(faller, control(death), 4.6));
    CHECK(room.round().players.at(static_cast<PlayerId>(infected)).life == Life::running);
    room.tick(4.8);
    CHECK(room.match_snapshot().at("phase") == "playing");
    room.tick(4.9);
    CHECK(room.match_snapshot().at("phase") == "between");
    const auto& unfinished = room.round().players.at(static_cast<PlayerId>(infected));
    CHECK(unfinished.life == Life::survived && unfinished.infectious_at && !unfinished.finished_at);
    CHECK(room.round().players.at(static_cast<PlayerId>(faller)).life == Life::dead);
    CHECK(room.match_snapshot().at("players").at(std::to_string(runner)).at("points") == 1000);
    CHECK(room.match_snapshot().at("players").at(std::to_string(infected)).at("passed") == 0);
    CHECK(std::abs(room.match_snapshot().at("remaining").get<double>() - 298.4) < 1e-9);
    for (const auto connection : {1u, 2u, 3u}) {
        const auto epoch = connection == 3 ? 0u : 1u;
        CHECK(room.receive(connection, control(infection_event(session, "presented", epoch)), 6.));
    }
    room.tick(7.8);
    CHECK(room.match_snapshot().at("phase") == "between");
    CHECK(room.match_snapshot().at("total") == 40);
    CHECK(room.receive(3, control(infection_event(session, "presented")), 7.9));
    room.tick(7.9);
    CHECK(room.match_snapshot().at("phase") == "loading" && room.match_snapshot().at("index") == 1);
    const auto next_level = level_index(room.match_snapshot().at("level").get<std::string>());
    CHECK(next_level && *next_level != 0 && matchmaking_map(*next_level));
    auto next = *read_control(state_message(level_key(*next_level), 2));
    next["state"]["infection_v2"] = true;
    for (const auto peer : {1u, 2u, 3u}) {
        CHECK(room.receive(peer, control(next), 9.));
        CHECK(room.receive(peer, R"(J{"type":"level_loaded","sequence":2,"error":""})", 9.));
    }
    room.tick(9.);
    CHECK(room.round().phase == Phase::preparing && room.round().start_at == 0.);
    const auto next_session = infection_session(transport);
    for (const auto peer : {1u, 2u, 3u}) {
        auto ready = infection_event(next_session, "prepared", 2);
        ready["round"] = 2;
        CHECK(room.receive(peer, control(ready), 9.2));
        if (peer != 3) {
            room.tick(9.2);
            CHECK(room.round().phase == Phase::preparing && !room.round().start_at);
        }
    }
    room.tick(9.2);
    const auto& round = room.round();
    CHECK(round.phase == Phase::running && round.start_at == 9.2);
    const auto delay = [&](Connection player) {
        return round.players.at(static_cast<PlayerId>(player)).release_at - round.start_at;
    };
    CHECK(std::abs(delay(runner)) < 1e-9);
    CHECK(std::abs(delay(std::min(infected, faller)) - 1.) < 1e-9);
    CHECK(std::abs(delay(std::max(infected, faller)) - 1.25) < 1e-9);
    CHECK(round.players.at(static_cast<PlayerId>(infected)).infectious_at);
    CHECK(round.players.at(static_cast<PlayerId>(faller)).infectious_at);
    CHECK(std::abs(*round.expires_at - round.start_at - 298.4) < 1e-9);
}

std::shared_ptr<const ScoreCatalog> test_score_sites() {
    const Json track{{"spawn", {200., 50.}}, {"cubes", Json::array({{8000., 1000., 80.}})},
                     {"tricks", Json::array({{26000., 2000., 150., 200., "TEST_TRICK", "TestStart|TestFinish"}})}};
    return read_score_catalog(Json{{std::string(levels()[0]), track}});
}

void infection_overtime_records_the_finish_and_keeps_the_last_map() {
    FakeTransport transport;
    Room room(transport, 8);
    room.set_score_sites(test_score_sites());
    const auto infected = start_infection_match(room, transport, MatchFormat::series);
    const auto session = infection_session(transport);
    const auto deadline = *room.round().expires_at;
    const auto runner = infected == 1 ? Connection{2} : Connection{1};
    const auto second = static_cast<Connection>(6) - infected - runner;
    const auto sample = [&](double stamp, unsigned tick, Point at, Json awards = Json::array()) {
        CHECK(room.receive(runner, control({{"type", "series_sample"}, {"round", 1}, {"epoch", 1},
            {"stamp", stamp}, {"tick", tick}, {"at", at}, {"awards", std::move(awards)},
            {"animation", "RunForward"}}), stamp));
    };
    const Point cube{8000., 1000.};
    const Point trick{26000., 2000.};
    sample(4., 60, {200., 50.});
    sample(6., 180, {7890., 1000.});
    sample(6.1, 186, {8110., 1000.}, Json::array({{{"kind", "cube"}, {"tick", 183},
        {"at", cube}, {"site", cube}, {"item", ""}, {"animation", "RunForward"}}}));
    sample(10., 420, {25880., 2000.});
    sample(10.1, 426, trick, Json::array({{{"kind", "trick"}, {"tick", 423},
        {"at", trick}, {"site", trick}, {"item", "TEST_TRICK"}, {"animation", "TestStart"}}}));
    CHECK(room.match_snapshot().at("players").at(std::to_string(runner)).at("points") == 200);
    infection_contact(room, session, infected, 1, 1, deadline, 100.);
    infection_contact(room, session, runner, 1, 1, deadline, 700.);
    infection_contact(room, session, second, 1, 1, deadline, 700.);
    room.tick(deadline + .3);
    CHECK(room.match_snapshot().at("phase") == "playing");
    CHECK(room.round().players.at(static_cast<PlayerId>(runner)).life == Life::running);

    const auto report = [&](Connection player, std::string_view event, double stamp, double x) {
        const auto release = room.round().players.at(static_cast<PlayerId>(player)).release_at;
        auto result = infection_event(session, event);
        result["occurred_at"] = stamp;
        result["elapsed"] = stamp - release;
        infection_contact(room, session, player, 1, 2, stamp, x);
        CHECK(room.receive(player, control(result), stamp));
    };
    report(runner, "finished", deadline + .5, 700.);
    room.tick(deadline + .8);
    CHECK(room.match_snapshot().at("phase") == "playing");
    CHECK(room.round().players.at(static_cast<PlayerId>(runner)).life == Life::finished);
    report(second, "finished", deadline + 1., 700.);
    room.tick(deadline + 1.3);
    room.tick(deadline + 4.);

    const auto match = room.match_snapshot();
    CHECK(match.at("phase") == "results" && match.at("outcome") == "survivors_win");
    CHECK(match.at("remaining") == 0. && match.at("index") == 0);
    const auto& survivor = match.at("players").at(std::to_string(runner));
    CHECK(survivor.at("state") == "finished" && survivor.at("passed") == 1);
    CHECK(survivor.at("points") == 2300);
    CHECK(match.at("players").at(std::to_string(second)).at("points") == 1000);
    const auto& unfinished = match.at("players").at(std::to_string(infected));
    CHECK(unfinished.at("role") == "infected" && unfinished.at("passed") == 0);
}

void infection_keeps_a_reported_finish_when_the_last_active_survivor_leaves() {
    FakeTransport transport;
    Room room(transport, 8);
    const auto infected = start_infection_match(room, transport, MatchFormat::series);
    const auto session = infection_session(transport);
    const auto runner = infected == 1 ? Connection{2} : Connection{1};
    const auto leaver = static_cast<Connection>(6) - infected - runner;

    auto finish = infection_event(session, "finished");
    finish["elapsed"] = 1.1;
    finish["occurred_at"] = 4.1;
    infection_contact(room, session, runner, 1, 1, 4.1, 700.);
    CHECK(room.receive(runner, control(finish), 4.1));
    room.tick(4.4);
    CHECK(room.match_snapshot().at("phase") == "playing");

    finish["elapsed"] = .5;
    finish["occurred_at"] = 4.5;
    infection_contact(room, session, infected, 1, 1, 4.5, 100.);
    CHECK(room.receive(infected, control(finish), 4.5));
    room.disconnected(leaver, 4.6);
    room.tick(4.6);

    const auto match = room.match_snapshot();
    CHECK(match.at("phase") == "between");
    CHECK(std::abs(match.at("remaining").get<double>() - 298.4) < 1e-9);
    CHECK(match.at("players").at(std::to_string(infected)).at("passed") == 1);
    CHECK(match.at("players").at(std::to_string(leaver)).at("state") == "left");
    CHECK(room.round().players.at(static_cast<PlayerId>(infected)).finished_at == 4.5);
}

void infection_repeats_with_compatible_peers_and_ignores_old_scene_results() {
    FakeTransport transport;
    Room room(transport);
    const auto infected = start_infection_match(room, transport);
    const Connection runner = infected == 2 ? 3 : 2;
    const auto session = infection_session(transport);
    auto result = infection_event(session, "finished", 0);
    result["elapsed"] = 1.1;
    result["occurred_at"] = 4.1;
    CHECK(room.receive(runner, control(result), 4.1));
    CHECK(room.round().phase == Phase::running);
    CHECK(room.join(4, 5, 0));
    auto old_client = *read_control(state_message(downtown));
    old_client["state"]["infection"] = true;
    CHECK(room.receive(4, control(old_client), 4.1));
    result["epoch"] = 1;
    CHECK(room.receive(4, control(result), 4.1));
    CHECK(!room.receive(runner, control(result), 4.1));
    infection_contact(room, session, runner, 1, 1, 4.1, 700.);
    CHECK(!room.receive(runner, control(infection_event(session, "left")), 4.1));
    CHECK(!room.receive(runner, control(infection_event(session, "shoot")), 4.1));
    result["elapsed"] = 1.5;
    CHECK(!room.receive(runner, control(result), 4.1));
    result["elapsed"] = .9;
    result["occurred_at"] = 4.2;
    CHECK(!room.receive(runner, control(result), 4.1));
    result["occurred_at"] = 4.1;
    CHECK(room.round().phase == Phase::running);
    CHECK(room.receive(runner, control(result), 4.1));
    CHECK(room.round().outcome == Outcome::pending);
    room.tick(4.36);
    CHECK(std::abs(room.round().players.at(static_cast<PlayerId>(runner)).elapsed.value() - 1.1) < 1e-9);
    CHECK(room.round().players.at(static_cast<PlayerId>(runner)).life == Life::finished);
    CHECK(room.round().phase == Phase::running && !room.round().players.contains(4) && room.player_count() == 4);
}

void infection_discards_old_contacts_before_any_sample_from_the_new_scene() {
    FakeTransport transport;
    Room room(transport);
    const auto infected = start_infection_match(room, transport);
    const Connection healthy = infected == 2 ? 3 : 2;
    const auto session = infection_session(transport);
    for (uint32_t tick = 0; tick <= 20; ++tick) {
        const auto now = 4. + tick / 60.;
        infection_contact(room, session, infected, 1, tick, now, 0.);
        infection_contact(room, session, healthy, 1, tick, now, 100.);
    }
    room.tick(4.335);
    auto new_scene = *read_control(state_message(downtown, 2));
    new_scene["state"]["infection_v2"] = true;
    CHECK(room.receive(healthy, control(new_scene), 4.34));
    room.tick(4.34);
    CHECK(!room.round().players.at(static_cast<PlayerId>(healthy)).infectious_at);

    for (uint32_t tick = 0; tick <= 20; ++tick) {
        const auto now = 4.4 + tick / 60.;
        infection_contact(room, session, infected, 1, tick + 21, now, 0.);
        infection_contact(room, session, healthy, 2, tick, now, 100.);
        room.tick(now);
        CHECK(!room.round().players.at(static_cast<PlayerId>(healthy)).infectious_at);
    }
    room.tick(5.);
    CHECK(room.round().players.at(static_cast<PlayerId>(healthy)).infected_by == infected);
}

void infection_room_accepts_a_late_report_of_an_earlier_finish() {
    FakeTransport transport;
    Room room(transport);
    const auto infected = start_infection_match(room, transport);
    const auto runner = infected == 1 ? Connection{2} : Connection{1};
    const auto faller = static_cast<Connection>(6) - infected - runner;
    const auto session = infection_session(transport);
    infection_contact(room, session, faller, 1, 1, 4., 700.);
    auto death = infection_event(session, "dead");
    death["elapsed"] = 1.;
    death["occurred_at"] = 4.;
    CHECK(room.receive(faller, control(death), 4.));
    for (uint32_t tick = 0; tick <= 20; ++tick) {
        const auto now = 4. + tick / 60.;
        infection_contact(room, session, infected, 1, tick, now, 0.);
        infection_contact(room, session, runner, 1, tick, now, 100.);
    }
    room.tick(4.34);
    CHECK(room.round().phase == Phase::running);
    auto finish = infection_event(session, "finished");
    finish["elapsed"] = 1.29;
    finish["occurred_at"] = 4.29;
    CHECK(room.receive(runner, control(finish), 4.4));
    room.tick(4.6);
    const auto& survivor = room.round().players.at(static_cast<PlayerId>(runner));
    CHECK(survivor.finished_at == 4.29 && !survivor.infectious_at);
    CHECK(room.round().phase == Phase::results && room.round().outcome == Outcome::survivors_win);
    CHECK(room.match_snapshot().at("phase") == "results");
    CHECK(room.match_snapshot().at("outcome") == "survivors_win");
}

void infection_requires_contact_duration_and_fresh_telemetry() {
    FakeTransport transport;
    Room room(transport);
    const auto infected = start_infection_match(room, transport);
    const Connection healthy = infected == 2 ? 3 : 2;
    const auto distant = static_cast<Connection>(std::ranges::find_if(room.round().players, [infected, healthy](const auto& entry) {
        return entry.first != infected && entry.first != healthy;
    })->first);
    const auto session = infection_session(transport);
    const auto& runner = room.round().players.at(static_cast<PlayerId>(healthy));
    for (uint32_t tick = 0; tick <= 20; ++tick) {
        const auto now = 4. + tick / 60.;
        infection_contact(room, session, infected, 1, tick, now, 0.);
        infection_contact(room, session, healthy, 1, tick, now, 100.);
    }
    infection_contact(room, session, distant, 1, 1, 4.7, 1100.);
    room.tick(4.7);
    CHECK(!runner.infectious_at);

    for (uint32_t tick = 21; tick <= 50; ++tick) {
        const auto now = 4.8 + (tick - 21) * .01;
        infection_contact(room, session, infected, 1, tick, now, 0.);
        infection_contact(room, session, healthy, 1, tick, now, 100.);
        room.tick(now);
        CHECK(!runner.infectious_at);
    }
    infection_contact(room, session, infected, 1, 51, 5.11, 0.);
    infection_contact(room, session, healthy, 1, 51, 5.11, 100.);
    room.tick(5.11);
    CHECK(!runner.infectious_at);
    room.tick(5.37);
    CHECK(runner.confirmed_infection && runner.infected_by == infected && runner.infectious_at == 5.11 + infection_incubation);
}

void infected_finish_converts_the_last_survivor_immediately_after_settlement() {
    FakeTransport transport;
    Room room(transport);
    const auto infected = start_infection_match(room, transport);
    const std::array<Connection, 3> clients{1, 2, 3};
    const auto converted = *std::ranges::find_if(clients, [infected](Connection peer) { return peer != infected; });
    const auto healthy = *std::ranges::find_if(clients, [infected, converted](Connection peer) {
        return peer != infected && peer != converted;
    });
    const auto session = infection_session(transport);
    for (uint32_t tick = 0; tick <= 20; ++tick) {
        const auto now = 4. + tick / 60.;
        infection_contact(room, session, infected, 1, tick, now, 0.);
        infection_contact(room, session, converted, 1, tick, now, 100.);
        infection_contact(room, session, healthy, 1, tick, now, 700.);
        room.tick(now);
    }
    const auto finish = [&session](double stamp) {
        auto event = infection_event(session, "finished");
        event["elapsed"] = stamp - 3.;
        event["occurred_at"] = stamp;
        return control(event);
    };
    CHECK(room.receive(converted, finish(4.5), 4.5));
    room.tick(4.76);
    CHECK(room.round().players.at(static_cast<PlayerId>(converted)).infected_by == infected);
    CHECK(room.round().outcome == Outcome::infected_win);
    CHECK(room.round().players.at(static_cast<PlayerId>(healthy)).infected_by == converted);
    CHECK(!room.round().players.at(static_cast<PlayerId>(healthy)).confirmed_infection);
}

void one_life_departures_release_loading_preparation_and_presentation_barriers() {
    FakeTransport transport;
    Room room(transport);
    for (Connection connection : {1, 2, 3, 4}) {
        CHECK(room.join(connection, static_cast<PlayerId>(connection + 1), 0));
        CHECK(room.receive(connection, state_message(level_key(9)), 1.));
    }
    CHECK(room.invite_match(Mode::one_life, Route::location, 9, 2.));
    room.disconnected(1, 2.1);
    for (Connection connection : {2, 3, 4}) {
        CHECK(room.receive(connection, R"(J{"type":"level_loaded","sequence":1,"error":""})", 2.2));
    }
    room.tick(2.2);
    CHECK(room.round().players.size() == 3 && !room.round().players.contains(2));
    const auto release_at = room.round().players.at(4).release_at;
    CHECK(room.receive(2, state_message("", 2, 0, true), 2.3));
    CHECK(room.round().players.at(3).life == Life::left);
    for (Connection connection : {3, 4}) {
        CHECK(room.receive(connection, R"(J{"type":"one_life_event","kind":"prepared","round":1})", 2.4));
    }
    room.tick(4.2);
    CHECK(room.round().phase == Phase::running && room.round().players.at(4).release_at == release_at);
    for (Connection connection : {3, 4}) {
        CHECK(room.receive(connection, R"(J{"type":"one_life_event","kind":"released","round":1})", 5.2));
        const auto released = room.round().players.at(static_cast<PlayerId>(connection + 1)).release_at;
        CHECK(room.receive(connection, control({{"type", "one_life_event"}, {"kind", "finished"}, {"round", 1},
            {"elapsed", 5.4 - released}, {"occurred_at", 5.4}, {"epoch", 1}}), 5.4));
    }
    room.tick(5.5);
    CHECK(latest_match(transport).at("phase") == "between");
    room.disconnected(3, 5.6);
    CHECK(room.round().players.at(4).life == Life::finished);
    const auto between = latest_match(transport);
    CHECK(between.at("players").at("4").at("passed") == 1);
    CHECK(between.at("players").at("4").at("elapsed") == 5.4 - release_at);
    CHECK(between.at("players").at("4").at("result") == "defeat");
    CHECK(room.receive(4, R"(J{"type":"one_life_event","kind":"presented","round":1})", 5.7));
    room.tick(5.7);
    CHECK(latest_match(transport).at("phase") == "loading");
    CHECK(latest_match(transport).at("index") == 1);
    CHECK(std::ranges::none_of(transport.sent, [](const Packet& packet) {
        const auto value = read_control(packet.data);
        return packet.to != 4 && value && value->value("type", "") == "load_level" && value->at("sequence") == 2;
    }));
}

void hunter_departure_ends_the_round_and_the_next_stage_selects_an_eligible_hunter() {
    FakeTransport transport;
    Room room(transport);
    for (Connection connection : {1, 2, 3, 4}) {
        CHECK(room.join(connection, static_cast<PlayerId>(connection + 1), 0));
        CHECK(room.receive(connection, state_message(level_key(9)), 1.));
    }
    CHECK(room.invite_match(Mode::hunter, Route::location, 9, 2.));
    for (Connection connection : {1, 2, 3, 4}) {
        CHECK(room.receive(connection, R"(J{"type":"level_loaded","sequence":1,"error":""})", 2.2));
    }
    room.tick(2.2);
    CHECK(room.round().phase == Phase::countdown);
    const auto hunter = room.round().hunter;
    const auto runner = hunter == 2 ? PlayerId{3} : PlayerId{2};
    room.disconnected(runner - 1, 2.3);
    CHECK(room.round().phase == Phase::countdown && room.round().hunter == hunter);
    CHECK(room.round().players.at(runner).life == Life::left);
    room.disconnected(hunter - 1, 2.4);
    CHECK(room.round().phase == Phase::stopping && room.round().hunter == hunter);
    CHECK(room.round().outcome == Outcome::hunter_left && room.round().players.at(hunter).life == Life::left);
    const auto revision = room.round().revision;
    room.disconnected(hunter - 1, 2.5);
    CHECK(room.round().revision == revision);
    room.tick(4.);
    CHECK(latest_match(transport).at("phase") == "between");
    for (const auto& [id, player] : room.round().players) {
        if (id == hunter || id == runner) continue;
        CHECK(player.life == Life::survived);
        CHECK(room.receive(id - 1, R"(J{"type":"one_life_event","kind":"presented","round":1})", 4.1));
    }
    room.tick(6.);
    for (PlayerId id : {2, 3, 4, 5}) {
        if (id == hunter || id == runner) continue;
        CHECK(room.receive(id - 1, state_message(level_key(10), 2), 6.1));
        CHECK(room.receive(id - 1, R"(J{"type":"level_loaded","sequence":2,"error":""})", 6.1));
    }
    room.tick(6.1);
    CHECK(room.round().round == 2 && room.round().phase == Phase::countdown);
    CHECK(room.round().players.size() == 2 && room.round().players.contains(room.round().hunter));
    CHECK(room.round().hunter != hunter && room.round().hunter != runner);
}

void reliable_roster_delivery_failure_closes_recipient() {
    struct Backpressure final : Transport {
        std::string refused;
        std::vector<Connection> closed;
        bool send(Connection, std::string_view bytes, bool reliable) override {
            const auto packet = read_control(bytes);
            return !reliable || !packet || packet->value("type", "") != refused;
        }
        void close(Connection id, const char*) override { closed.push_back(id); }
    };
    for (const auto type : {"peer", "remove", "one_life", "game_control"}) {
        Backpressure transport;
        Room room(transport);
        CHECK(room.join(1, 2, 0));
        CHECK(room.join(2, 3, 0));
        transport.refused = type;
        if (transport.refused == "peer") CHECK(room.receive(1, state_message(downtown), 2));
        else if (transport.refused == "remove") room.disconnected(1, 2);
        else if (transport.refused == "one_life") CHECK(!room.join(3, 4, 0));
        else {
            CHECK(room.receive(1, state_message(downtown), 2));
            CHECK(room.receive(2, state_message(downtown), 2));
            CHECK(room.select_match(Mode::hunter, Route::single, 0, 3));
        }
        CHECK(!transport.closed.empty());
    }
}

void matchmaking_team_keeps_the_roster_after_a_death() {
    FakeTransport transport;
    Room room(transport, max_players);
    room.set_score_sites(test_score_sites());
    for (Connection player : {1, 2}) {
        CHECK(room.join(player, static_cast<PlayerId>(player), 0));
        CHECK(room.receive(player, state_message(downtown), 1.));
    }
    CHECK(room.invite_match(Mode::team, Route::single, 0, 2., MatchFormat::series));
    const auto id = latest_match(transport).at("id");
    const auto event = [&](Connection player, unsigned round, std::string_view kind, double now, double elapsed = 0.) {
        CHECK(room.receive(player, control({{"type", "one_life_event"}, {"round", round}, {"kind", kind},
            {"occurred_at", now}, {"elapsed", elapsed}, {"epoch", 1}}), now));
    };
    for (Connection player : {1, 2}) CHECK(room.receive(player,
        R"(J{"type":"level_loaded","sequence":1,"error":""})", 2.1));
    room.tick(2.1);
    const auto start = room.round().start_at;
    for (Connection player : {1, 2}) event(player, 1, "prepared", 2.2);
    for (Connection player : {1, 2}) {
        const auto release = room.round().players.at(static_cast<PlayerId>(player)).release_at;
        room.tick(release);
        event(player, 1, "released", release);
    }
    const auto sample = [&](double now, unsigned tick, Point position, unsigned epoch = 1, Json awards = Json::array()) {
        CHECK(room.receive(2, control({{"type", "series_sample"}, {"round", 1}, {"epoch", epoch},
            {"stamp", now}, {"tick", tick}, {"at", position}, {"awards", std::move(awards)}, {"animation", "RunForward"}}), now));
        room.tick(now);
    };
    const Point cube{8000., 1000.};
    const auto award = Json::array({{{"kind", "cube"}, {"tick", 182}, {"at", cube}, {"site", cube},
        {"item", ""}, {"animation", "RunForward"}}});
    sample(start + 1., 60, {200., 50.});
    sample(start + 3., 180, {7890., 1000.});
    sample(start + 3.1, 186, {8110., 1000.}, 2, award);
    CHECK(latest_match(transport).at("players").at("2").at("points") == 0);
    event(1, 1, "dead", start + 3.22, 3.);
    CHECK(room.receive(2, control({{"type", "series_sample"}, {"round", 1}, {"epoch", 1},
        {"stamp", start + 3.24}, {"tick", 192}, {"at", {8110., 1000.}}, {"awards", award},
        {"animation", "RunForward"}}), start + 3.26));
    room.tick(start + 3.26);
    CHECK(latest_match(transport).at("players").at("2").at("points") == 0);
    CHECK(room.receive(2, control({{"type", "series_sample"}, {"round", 1}, {"epoch", 1},
        {"stamp", start + 3.2}, {"tick", 192}, {"at", {8110., 1000.}}, {"awards", award},
        {"animation", "RunForward"}}), start + 3.27));
    room.tick(start + 3.27);
    CHECK(latest_match(transport).at("players").at("2").at("points") == 100);
    room.tick(start + 5.);
    const auto finished = latest_match(transport);
    CHECK(finished.at("phase") == "between");
    CHECK(finished.at("players").at("1").at("failures") == 1);
    CHECK(finished.at("players").at("2").at("failures") == 0);
    CHECK(finished.at("next_level") != levels()[0]);
    for (Connection player : {1, 2}) event(player, 1, "presented", start + 5.1);
    room.tick(start + 7.2);
    const auto loading = latest_match(transport);
    CHECK(loading.at("phase") == "loading" && loading.at("id") == id && loading.at("index") == 1);
    const auto next = level_key(*level_index(loading.at("level").get<std::string>()));
    for (Connection player : {1, 2}) {
        CHECK(room.receive(player, state_message(next, 2), start + 7.3));
        CHECK(room.receive(player, R"(J{"type":"level_loaded","sequence":2,"error":""})", start + 7.3));
    }
    room.tick(start + 7.4);
    CHECK(room.round().round == 2 && room.round().players.size() == 2);
    CHECK(room.round().players.at(1).life == Life::waiting);
    room.disconnected(1, start + 7.5);
    const auto ready = room.round().start_at;
    event(2, 2, "prepared", start + 7.6);
    room.tick(ready);
    event(2, 2, "released", room.round().players.at(2).release_at);
    const auto finish = ready + 2.;
    CHECK(room.receive(2, control({{"type", "one_life_event"}, {"round", 2}, {"kind", "finished"},
        {"epoch", 2}, {"occurred_at", finish}, {"elapsed", 1.}}), finish));
    room.tick(finish);
    const auto result = latest_match(transport);
    CHECK(result.at("phase") == "results" && result.at("outcome") == "series_complete");
    CHECK(result.at("players").at("1").at("result") == "defeat");
    CHECK(result.at("players").at("2").at("result") == "winner");
}

void versus_breaks_a_points_tie_with_personal_finish_times_only() {
    const std::array entries{Member{1, "A"}, Member{2, "B"}};
    Match match(Mode::versus, Route::single, {0}, entries, "duel", MatchFormat::series);
    RoundState round;
    round.mode = Mode::versus;
    round.start_at = 10.;
    round.players[1].release_at = 10.;
    round.players[2].release_at = 10.5;
    for (unsigned index = 0; index < 3; ++index) {
        round.round = index + 1;
        round.start_at = 10. + 140. * index;
        round.players[1].life = round.players[2].life = index == 1 ? Life::dead : Life::finished;
        round.players[1].elapsed = index == 0 ? 20. : index == 1 ? 1. : 22.;
        round.players[2].elapsed = index == 0 ? 19.6 : index == 1 ? 80. : 22.2;
        match.load(round.round, round.start_at - 2.);
        match.playing(round);
        match.finish_stage(round, round.start_at + 100.);
        if (index == 2) break;
        for (auto member : entries) CHECK(match.presented(member.id, round.round));
        CHECK(match.advance(round.start_at + 102.));
    }
    const auto result = match.snapshot().at("players");
    CHECK(result.at("1").at("points") == result.at("2").at("points"));
    CHECK(result.at("1").at("elapsed") == 42. && result.at("2").at("result") == "winner");
    CHECK(result.at("1").at("result") == "placed");
}

void versus_standings_and_perfect_map_conditions() {
    const std::array entries{Member{1, "A"}, Member{2, "B"}};
    const auto play = [&](Life first, Life second, ScoreCounts a, ScoreCounts b) {
        Match match(Mode::versus, Route::single, {0}, entries, "duel", MatchFormat::series);
        RoundState round;
        round.mode = Mode::versus;
        round.start_at = 10.;
        round.players[1].release_at = 10.;
        round.players[2].release_at = 10.5;
        round.players[1].life = first;
        round.players[2].life = second;
        match.playing(round, {2, 1});
        CHECK(match.match_deadline() == 310.5);
        match.record_score(1, a);
        match.record_score(2, b);
        match.finish_stage(round, 311.);
        match.finish_stage(round, 312.);
        return Json(match.snapshot().at("players"));
    };
    const auto maps = play(Life::finished, Life::dead, {}, {2, 1});
    CHECK(maps.at("1").at("result") == "winner" && maps.at("2").at("points") == 300);
    const auto deaths = play(Life::dead, Life::survived, {2, 1}, {});
    CHECK(deaths.at("2").at("result") == "winner" && deaths.at("1").at("failures") == 1);
    const auto points = play(Life::finished, Life::finished, {2, 1}, {2, 0});
    CHECK(points.at("1").at("points") == 2300 && points.at("2").at("points") == 1200);
    CHECK(points.at("1").at("result") == "winner");
    CHECK(play(Life::finished, Life::finished, {}, {}).at("2").at("result") == "draw");
}

void series_scores_each_authored_site_once_per_round() {
    SeriesScoring scoring;
    scoring.set_sites(test_score_sites());
    scoring.reset(0);
    const auto observe = [&](double time, unsigned tick, Point position, std::span<const ScoreAward> awards = {},
                             std::string_view animation = {}) {
        return scoring.observe(1, 1., time, tick, position, awards, animation).points();
    };
    const Point cube{8000., 1000.};
    const Point trick{26000., 2000.};
    CHECK(observe(1.1, 6, cube) == 0);
    CHECK(observe(1.2, 12, {200., 50.}) == 0);
    CHECK(observe(1.3, 18, cube) == 0);
    CHECK(observe(3., 120, {7890., 1000.}) == 0);
    CHECK(observe(3.1, 126, {8110., 1000.}) == 0);
    const std::array missed_cube{ScoreAward{ScoreKind::cube, 128, {8000., 1100.}, cube, {}, {}}};
    CHECK(observe(3.2, 132, {8110., 1000.}, missed_cube) == 0);
    const std::array picked_up{ScoreAward{ScoreKind::cube, 134, cube, cube, {}, {}}};
    const auto cube_score = scoring.observe(1, 1., 3.3, 138, {7890., 1000.}, picked_up);
    CHECK(cube_score.points() == 100 && cube_score.cubes == 1 && cube_score.tricks == 0);
    const std::array picked_up_again{ScoreAward{ScoreKind::cube, 140, cube, cube, {}, {}}};
    CHECK(observe(3.4, 144, {8110., 1000.}, picked_up_again) == 0);
    CHECK(observe(7., 360, {25880., 2000.}) == 0);
    const std::array different_trick{ScoreAward{ScoreKind::trick, 363, trick, trick,
        "TEST_TRICK", "ReverseVaultStart"}};
    CHECK(observe(7.1, 366, trick, different_trick) == 0);
    const std::array correct_trick{ScoreAward{ScoreKind::trick, 368, trick, trick,
        "TEST_TRICK", "TestStart"}};
    const auto trick_score = scoring.observe(1, 1., 7.2, 372, trick, {}, "TestStart");
    CHECK(trick_score.points() == 100 && trick_score.cubes == 0 && trick_score.tricks == 1);
    CHECK(observe(7.3, 378, trick, correct_trick, "TestStart") == 0);
    scoring.reset(20);
    CHECK(observe(1.2, 12, {200., 50.}) == 0);
    CHECK(observe(3., 120, {7890., 1000.}) == 0);
    CHECK(observe(3.1, 126, cube) == 0);
}

void series_repeats_short_playlists_until_the_timer_boundary() {
    const std::array players{Member{1, "One"}, Member{2, "Two"}, Member{3, "Three"}};
    for (const auto mode : {Mode::one_life, Mode::team}) {
        for (const auto& playlist : {std::vector<std::size_t>{0}, std::vector<std::size_t>{0, 1}}) {
            Match match(mode, Route::single, playlist, players, "timed-series", MatchFormat::series);
            for (unsigned index = 0; index < 3; ++index) {
                RoundState round;
                round.round = index + 1;
                round.start_at = 10. + index * 30.;
                round.outcome = Outcome::success;
                round.hunter = match.next_pursuer();
                for (const auto& player : players) round.players[player.id].life = Life::finished;
                match.load(round.round, round.start_at - 2.);
                match.playing(round);
                CHECK(match.level() == playlist[index % playlist.size()]);
                match.finish_stage(round, round.start_at + 20.);
                match.finish_stage(round, round.start_at + 20.);
                const auto between = match.snapshot();
                CHECK(match.phase() == MatchPhase::between && between.at("index") == index);
                CHECK(between.at("ends_at") == 310.);
                CHECK(between.at("next_level") == levels()[playlist[(index + 1) % playlist.size()]]);
                CHECK(between.at("players").at("1").at("passed") == index + 1);
                CHECK(!match.advance(round.start_at + 22.));
                for (const auto& player : players) {
                    CHECK(match.participates(player.id) && match.presented(player.id, round.round));
                }
                CHECK(!match.advance(round.start_at + 21.99));
                CHECK(match.advance(round.start_at + 22.));
            }
            RoundState last;
            last.round = 4;
            last.start_at = 300.;
            last.hunter = match.next_pursuer();
            for (const auto& player : players) last.players[player.id].life = Life::survived;
            match.load(4, 298.);
            match.playing(last);
            CHECK(match.match_deadline() == 310.);
            match.finish_stage(last, 500.);
            CHECK(match.phase() == MatchPhase::results && !match.advance(342.));
        }
    }
}

void timed_single_map_lobbies_repeat_rounds_and_keep_the_selected_limit() {
    const std::array players{Member{1, "One"}, Member{2, "Two"}, Member{3, "Three"}};
    for (const auto mode : {Mode::one_life, Mode::team}) {
        for (const auto duration : lobby_durations) {
            Match match(mode, Route::single, {1}, players, "timed-lobby", MatchFormat::route, duration);
            CHECK(match.series());
            RoundState round;
            round.round = 1;
            round.start_at = 10.;
            round.hunter = match.next_pursuer();
            round.outcome = Outcome::success;
            for (const auto& player : players) round.players[player.id].life = Life::finished;
            match.playing(round);
            match.finish_stage(round, 35.);
            CHECK(match.phase() == MatchPhase::between);
            CHECK(match.snapshot().at("ends_at") == 10. + duration);
            for (const auto& player : players) CHECK(match.presented(player.id, 1));
            CHECK(match.advance(37.) && match.level() == 1);
            match.load(2, 37.);
            round.round = 2;
            round.start_at = 40.;
            round.stop_at = 10. + duration;
            round.hunter = match.next_pursuer();
            for (const auto& player : players) round.players[player.id].life = Life::survived;
            match.playing(round);
            CHECK(match.match_deadline() == 10. + duration);
            match.finish_stage(round, 10. + duration);
            CHECK(match.phase() == MatchPhase::results && match.snapshot().at("outcome") == "time_limit");
        }
    }
}

void final_maps_record_finishes_past_the_match_clock() {
    const std::array players{Member{1, "Hunter"}, Member{2, "Runner"}};
    for (const auto duration : lobby_durations) {
        const auto zero = 10. + duration;
        for (const auto route : {Route::single, Route::location}) {
            for (const auto mode : {Mode::hunter, Mode::one_life}) {
                Match match(mode, route, {0, 1}, players, "final-map", MatchFormat::route, duration);
                RoundState round;
                round.round = 1;
                round.start_at = 10.;
                round.hunter = mode == Mode::hunter ? PlayerId{1} : PlayerId{};
                for (const auto& player : players) round.players[player.id].life = Life::finished;
                match.playing(round);
                match.finish_stage(round, 40.);
                for (const auto& player : players) CHECK(match.presented(player.id, 1));
                CHECK(match.advance(42.));
                match.load(2, zero - 12.);
                round.round = 2;
                round.start_at = zero - 10.;
                round.hunter = match.next_pursuer();
                for (const auto& player : players) round.players[player.id].life = Life::running;
                match.playing(round);
                if (mode == Mode::hunter) CHECK(!match.snapshot().contains("ends_at"));
                else CHECK(match.snapshot().at("ends_at") == zero);
                const PlayerId runner = round.hunter == 1 ? 2 : 1;
                round.players[runner].life = Life::finished;
                round.players[runner == 1 ? 2 : 1].life = mode == Mode::hunter ? Life::survived : Life::finished;
                round.stop_at = zero + 20.;
                match.finish_stage(round, zero + 20.);
                const auto result = match.snapshot();
                CHECK(match.phase() == MatchPhase::results);
                CHECK(result.at("outcome") == (mode == Mode::hunter ? "series_complete" : "time_limit"));
                CHECK(result.at("players").at(std::to_string(runner)).at("passed") == 2);
            }
        }
    }
}

void timed_continuous_routes_wrap_without_reviving_eliminated_players() {
    const std::array players{Member{1, "Fell"}, Member{2, "Finisher"}};
    Match match(Mode::one_life, Route::location, {0, 1}, players, "continuous", MatchFormat::route, 120);
    RoundState round;
    round.round = 1;
    round.start_at = 10.;
    round.players[1].life = Life::dead;
    round.players[2].life = Life::finished;
    match.playing(round);
    match.finish_stage(round, 30.);
    CHECK(!match.series() && !match.participates(1) && match.participates(2));
    for (const auto& player : players) CHECK(match.presented(player.id, 1));
    CHECK(match.advance(31.) && match.level() == 1);
    match.load(2, 31.);
    round.players.erase(1);
    round.round = 2;
    round.start_at = 34.;
    match.playing(round);
    match.finish_stage(round, 50.);
    CHECK(match.phase() == MatchPhase::between);
    for (const auto& player : players) CHECK(match.presented(player.id, 2));
    CHECK(match.advance(51.) && match.level() == 0);
    CHECK(!match.participates(1) && match.participates(2));
    match.load(3, 51.);
    round.round = 3;
    round.start_at = 54.;
    round.stop_at = 130.;
    round.players[2].life = Life::survived;
    match.playing(round);
    match.finish_stage(round, 130.);
    CHECK(match.phase() == MatchPhase::results && match.snapshot().at("outcome") == "time_limit");
    CHECK(match.snapshot().at("players").at("1").at("state") == "dead");
}

void series_expiring_during_presentation_do_not_load_another_map() {
    const std::array players{Member{1, "Finisher"}, Member{2, "Second"}};
    for (const auto mode : {Mode::one_life, Mode::team}) {
        Match match(mode, Route::single, {0}, players, "last-map", MatchFormat::series);
        RoundState round;
        round.round = 1;
        round.start_at = 10.;
        round.hunter = match.next_pursuer();
        for (const auto& member : players) round.players[member.id].life = Life::finished;
        match.playing(round);
        match.finish_stage(round, 309.);
        CHECK(match.phase() == MatchPhase::between);
        for (const auto& player : players) CHECK(match.presented(player.id, 1));
        CHECK(!match.advance(310.) && match.phase() == MatchPhase::results);
        CHECK(match.snapshot().at("outcome") == "series_complete" && !match.advance(311.));
    }
}

void newer_replay_samples_survive_poll_clock_jitter() {
    Replay replay;
    Pose first;
    first.epoch = 1;
    first.sequence = 1;
    first.stamp = 1.;
    first.vertices = {{0., 0.}};
    CHECK(replay.receive(first, 10.));
    auto next = first;
    next.sequence = 2;
    next.stamp = 1.01;
    next.vertices[0][0] = 10.;
    CHECK(replay.receive(next, 10. - 1e-6));
    CHECK(replay.timing(10.02).accepted == 2 && replay.timing(10.02).rejected == 0);
    auto invalid_clock = next;
    invalid_clock.sequence = 3;
    invalid_clock.stamp = 1.02;
    CHECK(!replay.receive(invalid_clock, 9.99));
    CHECK(!replay.receive(first, 10.03));
}

void repeating_series_stop_on_departure_and_preserve_explicit_cancellation() {
    const std::array players{Member{1, "One"}, Member{2, "Two"}};
    for (const auto duration : {std::optional<unsigned>{}, std::optional<unsigned>{120}}) {
        for (const bool during_presentation : {false, true}) {
            Match match(Mode::team, Route::single, {0}, players, "departing", MatchFormat::series, duration);
            RoundState round;
            round.round = 1;
            round.start_at = 10.;
            for (const auto& player : players) round.players[player.id].life = Life::finished;
            match.playing(round);
            if (during_presentation) match.finish_stage(round, 30.);
            CHECK(match.left(1));
            if (!during_presentation) match.finish_stage(round, 30.);
            CHECK(match.phase() == MatchPhase::results && !match.advance(40.));
            CHECK(match.snapshot().at("players").at("1").at("result") == "defeat");
        }
        Match aborted(Mode::one_life, Route::single, {0}, players, "aborted", MatchFormat::series, duration);
        aborted.cancel("The client failed to load.");
        CHECK(aborted.phase() == MatchPhase::cancelled && !aborted.advance(1000.));
    }
}

void timed_continuous_routes_keep_their_collective_elimination_rules() {
    const std::array players{Member{1, "One"}, Member{2, "Two"}};
    for (const auto mode : {Mode::one_life, Mode::team}) {
        Match match(mode, Route::location, {0, 1}, players, "elimination", MatchFormat::route, 600);
        RoundState round;
        round.round = 1;
        round.start_at = 10.;
        round.outcome = Outcome::defeat;
        round.players[1].life = Life::dead;
        round.players[2].life = Life::dead;
        match.playing(round);
        match.finish_stage(round, 35.);
        CHECK(match.phase() == MatchPhase::results && !match.advance(40.));
        CHECK(match.snapshot().at("outcome") == "defeat");
    }
}

void one_life_counts_finishes_ahead_of_bonus_points() {
    const std::array players{Member{1, "One"}, Member{2, "Two"}};
    Match match(Mode::one_life, Route::single, {0, 1}, players, "series", MatchFormat::series);
    RoundState round;
    round.round = 1;
    round.start_at = 10.;
    round.players[1].life = Life::dead;
    round.players[2].life = Life::finished;
    match.playing(round);
    match.award(1, 2000);
    match.finish_stage(round, 40.);
    CHECK(match.participates(1) && match.participates(2));
    for (const auto& player : players) CHECK(match.presented(player.id, 1));
    CHECK(!match.advance(41.));
    CHECK(match.advance(42.));
    match.load(2, 42.);
    round.round = 2;
    round.start_at = 290.;
    round.players[2].life = Life::dead;
    match.playing(round);
    match.finish_stage(round, 310.);
    const auto result = match.snapshot().at("players");
    CHECK(result.at("1").at("points") == 2000 && result.at("1").at("result") == "placed");
    CHECK(result.at("1").at("award") == "crash_tester");
    CHECK(result.at("2").at("points") == 1000 && result.at("2").at("result") == "winner");
}

void series_titles_use_cumulative_round_stats_and_keep_standings() {
    const std::array players{Member{1, "Winner"}, Member{2, "Tricker"}, Member{3, "Collector"},
                            Member{4, "Fast runner"}, Member{5, "Frequent falls"}, Member{6, "Runner-up"},
                            Member{7, "Departed"}};
    Match match(Mode::one_life, Route::single, {0, 1}, players, "series", MatchFormat::series);
    RoundState round;
    for (const auto& player : players) round.players[player.id].life = Life::survived;
    round.players[1].life = round.players[4].life = round.players[6].life = Life::finished;
    round.players[1].elapsed = 20.;
    round.players[4].elapsed = 18.;
    round.players[6].elapsed = 19.;
    round.players[5].life = Life::dead;
    round.round = 1;
    round.start_at = 10.;
    match.playing(round);
    match.award(1, 1000);
    match.award(6, 800);
    match.record_score(2, {0, 1});
    match.record_score(3, {2, 0});
    match.record_score(7, {0, 8});
    CHECK(match.left(7));
    round.players[7].life = Life::left;
    match.finish_stage(round, 35.);
    CHECK(!match.snapshot().at("players").at("4").contains("award"));
    for (const auto& player : players) {
        if (player.id != 7) CHECK(match.presented(player.id, 1));
    }
    CHECK(match.advance(37.));
    match.load(2, 37.);
    ++round.round;
    round.start_at = 290.;
    round.players[4].elapsed = round.players[6].elapsed;
    match.playing(round);
    match.record_score(2, {0, 1});
    match.record_score(3, {1, 0});
    match.finish_stage(round, 315.);

    const auto result = match.snapshot().at("players");
    CHECK(result.at("1").at("result") == "winner" && !result.at("1").contains("award"));
    CHECK(result.at("2").at("award") == "trickster" && result.at("2").at("points") == 200);
    CHECK(result.at("3").at("award") == "cube_hunter" && result.at("3").at("points") == 300);
    CHECK(result.at("4").at("award") == "fastest");
    CHECK(result.at("5").at("award") == "crash_tester");
    CHECK(result.at("6").at("award") == "close_call" && result.at("6").at("result") == "placed");
    CHECK(result.at("7").at("result") == "defeat" && !result.at("7").contains("award"));
}

void route_standings_keep_final_finishes_and_tie_at_hundredths() {
    const std::array players{Member{1, "First runner"}, Member{2, "Second runner"}};
    Match match(Mode::one_life, Route::location, {0, 1}, players, "route");
    RoundState round;
    for (const auto& member : players) round.players[member.id].life = Life::finished;
    round.players[1].elapsed = 19.124;
    round.players[2].elapsed = 19.125;

    match.playing(round);
    match.finish_stage(round, 24.);
    CHECK(match.participates(1) && match.participates(2));
    CHECK(match.snapshot().at("players").at("1").at("state") == "alive");
    for (const auto& member : players) CHECK(match.presented(member.id, round.round));
    CHECK(match.advance(25.));
    ++round.round;
    match.playing(round);
    match.finish_stage(round, 50.);

    const auto result = match.snapshot().at("players");
    for (const auto& member : players) {
        const auto& player = result.at(std::to_string(member.id));
        CHECK(player.at("state") == "finished" && player.at("passed") == 2);
        CHECK(!player.contains("award"));
    }
}

void failed_team_route_keeps_the_players_who_finished() {
    const std::array players{Member{1, "Finisher"}, Member{2, "Fell"}, Member{3, "Still running"}};
    Match match(Mode::team, Route::single, {0}, players, "route");
    RoundState round;
    round.outcome = Outcome::defeat;
    round.players[1].life = Life::finished;
    round.players[2].life = Life::dead;
    round.players[3].life = Life::running;
    match.playing(round);
    match.finish_stage(round, 24.);

    const auto result = match.snapshot();
    CHECK(result.at("outcome") == "defeat");
    CHECK(result.at("players").at("1").at("state") == "finished");
    CHECK(result.at("players").at("2").at("state") == "dead");
    CHECK(result.at("players").at("3").at("state") == "alive");
}

void complete_hunter_rotation(Match& match, double now) {
    for (unsigned turn = 0; match.phase() == MatchPhase::between && turn < max_players; ++turn) {
        const auto snapshot = match.snapshot();
        for (const auto& [id, player] : snapshot.at("players").items()) {
            if (player.at("state") == "alive") CHECK(match.presented(std::stoul(id), turn));
        }
        now += 3.;
        CHECK(match.advance(now));
        RoundState round;
        round.hunter = match.next_pursuer();
        round.round = turn + 1;
        round.start_at = now + 2.;
        match.load(round.round, now);
        for (const auto& [id, player] : snapshot.at("players").items())
            round.players[std::stoul(id)].life = Life::survived;
        match.playing(round);
        now += 4.;
        match.finish_stage(round, now);
    }
    CHECK(match.phase() == MatchPhase::results);
}

void tied_metrics_and_winners_do_not_pass_titles_down_the_table() {
    const std::array players{Member{1, "Winner"}, Member{2, "Second"}, Member{3, "Third"}};
    Match match(Mode::hunter, Route::single, {0}, players, "series", MatchFormat::series);
    RoundState round;
    round.hunter = 3;
    round.start_at = 10.;
    for (const auto& player : players) round.players[player.id].life = Life::survived;
    match.playing(round);
    match.record_score(1, {3, 4});
    match.record_score(2, {4, 2});
    match.record_score(3, {4, 2});
    match.finish_stage(round, 340.);
    complete_hunter_rotation(match, 340.);
    const auto result = match.snapshot().at("players");
    CHECK(result.at("1").at("result") == "winner");
    for (const auto& player : players) CHECK(!result.at(std::to_string(player.id)).contains("award"));
}

void infection_title_counts_personal_infections_only() {
    const std::array players{Member{1, "Infected"}, Member{2, "Converted"}, Member{3, "Other"},
                            Member{4, "Runner"}, Member{5, "Caught at the exit"}};
    Match match(Mode::infection, Route::location, {0}, players, "infection");
    RoundState round;
    round.start_at = 10.;
    round.stop_at = 20.;
    round.outcome = Outcome::infected_win;
    for (const auto& player : players) round.players[player.id].infectious_at = 20.;
    for (const auto id : std::array<PlayerId, 2>{2, 3}) {
        round.players[id].infected_by = 1;
        round.players[id].confirmed_infection = true;
    }
    for (const auto id : std::array<PlayerId, 2>{4, 5}) round.players[id].infected_by = 2;
    match.playing(round);
    match.finish_stage(round, 22.);
    const auto result = match.snapshot().at("players");
    CHECK(result.at("1").at("award") == "superspreader");
    CHECK(!result.at("2").contains("award"));
    CHECK(result.at("1").at("points") == 2000 && result.at("2").at("points") == 2000);
}

void hunter_titles_credit_real_captures_and_runner_finishes() {
    const std::array players{Member{1, "Catcher"}, Member{2, "Winner"}, Member{3, "Escape Artist"},
                            Member{4, "Other"}};
    Match match(Mode::hunter, Route::single, {0, 1, 2, 3}, players, "series", MatchFormat::series);
    for (unsigned index = 0; index < players.size(); ++index) {
        RoundState round;
        round.round = index + 1;
        round.start_at = 10. + index * 83.;
        match.load(round.round, round.start_at - 2.);
        round.hunter = match.next_pursuer();
        for (const auto& player : players) round.players[player.id].life = Life::caught;
        round.players[round.hunter].life = Life::finished;
        if (round.hunter != 3) round.players[3].life = Life::finished;
        if (round.hunter == 1) round.players[4].confirmed_capture = true;
        match.playing(round);
        match.award(2, 2000);
        match.finish_stage(round, round.start_at + 60.);
        if (index + 1 == players.size()) break;
        for (const auto& player : players) CHECK(match.presented(player.id, round.round));
        CHECK(match.advance(round.start_at + 62.));
    }
    const auto result = match.snapshot().at("players");
    CHECK(result.at("1").at("award") == "true_hunter" && result.at("1").at("points") == 333);
    CHECK(!result.at("2").contains("award"));
    CHECK(result.at("3").at("award") == "most_wanted");
    CHECK(!result.at("4").contains("award"));
}

void fastest_finish_bonus_rewards_only_comparable_runners() {
    const std::array players{Member{1, "Runner"}, Member{2, "Fastest"}, Member{3, "Close runner"}, Member{4, "Other role"}};
    for (const auto mode : {Mode::one_life, Mode::team, Mode::hunter, Mode::infection}) {
        for (const bool timed_lobby : {false, true}) {
            Match match(mode, Route::single, {0}, players, "fastest-bonus",
                timed_lobby ? MatchFormat::route : MatchFormat::series,
                timed_lobby ? std::optional<unsigned>{120} : std::nullopt);
            RoundState round;
            round.mode = mode;
            round.round = 1;
            round.start_at = 10.;
            round.stop_at = 40.;
            round.outcome = mode == Mode::infection ? Outcome::survivors_win : Outcome::success;
            for (const auto& player : players) round.players[player.id].life = Life::finished;
            round.players[1].elapsed = 21.;
            round.players[2].elapsed = 20.;
            round.players[3].elapsed = 20.01;
            round.players[4].elapsed = 1.;
            if (mode == Mode::hunter) round.hunter = 4;
            else if (mode == Mode::infection) round.players[4].infectious_at = 10.;
            else if (mode == Mode::team) round.players[4].elapsed = 30.;
            else round.players[4].life = Life::dead;
            match.playing(round);
            match.finish_stage(round, 340.);
            const auto result = match.snapshot().at("players");
            CHECK(result.at("1").at("points") == 1000);
            CHECK(result.at("2").at("points") == 1100);
            CHECK(result.at("3").at("points") == 1000);
            CHECK(result.at("4").at("points") == (mode == Mode::team ? 1000 : 0));
            match.finish_stage(round, 341.);
            CHECK(match.snapshot().at("players") == result);
        }
    }
}

void fastest_finish_bonus_requires_a_unique_valid_time_and_successful_team() {
    const std::array players{Member{1, "First"}, Member{2, "Second"}, Member{3, "Third"}};
    for (const auto mode : {Mode::one_life, Mode::team, Mode::hunter, Mode::infection}) {
        for (const auto scenario : {"tie", "displayed_tie", "only_finisher", "missing_time", "zero_time",
                                    "negative_time", "infinite_time", "nan_time", "failed_team", "no_finishers"}) {
            Match match(mode, Route::single, {0}, players, "no-fastest-bonus", MatchFormat::series);
            RoundState round;
            round.start_at = 10.;
            round.stop_at = 40.;
            round.outcome = mode == Mode::infection ? Outcome::survivors_win : Outcome::success;
            for (const auto& player : players) round.players[player.id].life = Life::finished;
            round.players[1].elapsed = 20.;
            round.players[2].elapsed = 20.;
            round.players[3].life = Life::dead;
            const std::string_view selected = scenario;
            if (selected == "displayed_tie") {
                round.players[1].elapsed = 20.001;
                round.players[2].elapsed = 20.004;
            } else if (selected == "only_finisher") round.players[2].life = Life::caught;
            else if (selected == "missing_time") round.players[2].elapsed.reset();
            else if (selected == "zero_time") round.players[2].elapsed = 0.;
            else if (selected == "negative_time") round.players[2].elapsed = -1.;
            else if (selected == "infinite_time") round.players[2].elapsed = std::numeric_limits<double>::infinity();
            else if (selected == "nan_time") round.players[2].elapsed = std::numeric_limits<double>::quiet_NaN();
            else if (selected == "no_finishers") round.players[1].life = round.players[2].life = Life::dead;
            else if (selected == "failed_team") {
                if (mode != Mode::team) continue;
                round.players[2].elapsed = 21.;
                round.team_failure = 3;
                round.outcome = Outcome::defeat;
            }
            match.playing(round);
            match.finish_stage(round, 340.);
            const auto result = match.snapshot().at("players");
            for (const auto& player : players) {
                const auto expected = round.players.at(player.id).life == Life::finished && selected != "failed_team" ? 1000 : 0;
                CHECK(result.at(std::to_string(player.id)).at("points") == expected);
            }
        }
    }
}

void fastest_finish_bonus_ignores_departed_finishers() {
    const std::array players{Member{1, "Departed"}, Member{2, "Fastest present"}, Member{3, "Runner"}};
    Match match(Mode::one_life, Route::single, {0}, players, "departed-time", MatchFormat::series);
    RoundState round;
    round.start_at = 10.;
    for (const auto& player : players) {
        round.players[player.id].life = Life::finished;
        round.players[player.id].elapsed = 10. + player.id;
    }
    match.playing(round);
    CHECK(match.left(1));
    match.finish_stage(round, 340.);
    const auto result = match.snapshot().at("players");
    CHECK(result.at("1").at("points") == 0 && result.at("1").at("result") == "defeat");
    CHECK(result.at("2").at("points") == 1100 && result.at("3").at("points") == 1000);
}

void fastest_finish_bonus_uses_server_elapsed_and_settled_reports() {
    for (const bool reverse_reports : {false, true}) {
        FakeTransport transport;
        Room room(transport);
        for (Connection player : {1, 2}) {
            CHECK(room.join(player, static_cast<PlayerId>(player), 0.));
            CHECK(room.receive(player, state_message(downtown), 1.));
        }
        CHECK(room.invite_match(Mode::one_life, Route::single, 0, 2., MatchFormat::series));
        for (Connection player : {1, 2}) CHECK(room.receive(player,
            R"(J{"type":"level_loaded","sequence":1,"error":""})", 2.1));
        room.tick(2.1);
        for (Connection player : {1, 2}) CHECK(room.receive(player,
            R"(J{"type":"one_life_event","round":1,"kind":"prepared"})", 2.2));
        for (PlayerId player = 1; player <= 2; ++player) {
            const auto release = room.round().players.at(player).release_at;
            room.tick(release);
            CHECK(room.receive(player, R"(J{"type":"one_life_event","round":1,"kind":"released"})", release));
        }
        const auto first_finish = room.round().players.at(1).release_at + 5.;
        const auto second_finish = room.round().players.at(2).release_at + 4.8;
        const auto received_at = std::max(first_finish, second_finish) + .1;
        const auto report = [&](Connection player) {
            return control({{"type", "one_life_event"}, {"round", 1}, {"epoch", 1}, {"kind", "finished"},
                {"occurred_at", player == 1 ? first_finish : second_finish}, {"elapsed", .01}});
        };
        const Connection first = reverse_reports ? 2 : 1;
        CHECK(room.receive(first, report(first), received_at));
        room.tick(received_at);
        CHECK(room.match_snapshot().at("players").at(std::to_string(first)).at("points") == 0);
        CHECK(room.receive(3 - first, report(3 - first), received_at));
        room.tick(received_at);
        CHECK(room.match_snapshot().at("phase") == "between");
        const auto result = room.match_snapshot().at("players");
        CHECK(std::abs(result.at("1").at("elapsed").get<double>() - 5.) < 1e-9);
        CHECK(std::abs(result.at("2").at("elapsed").get<double>() - 4.8) < 1e-9);
        CHECK(result.at("1").at("points") == 1000 && result.at("2").at("points") == 1100);
        CHECK(room.receive(first, report(first), received_at + .1));
        room.tick(received_at + .1);
        CHECK(room.match_snapshot().at("players") == result);
    }
}

void hunter_capture_rewards_outweigh_collectibles_for_every_roster_size() {
    for (unsigned runners = 1; runners < max_players; ++runners) {
        std::vector<Member> players;
        for (PlayerId id = 1; id <= runners + 1; ++id) players.push_back({id, "Player"});
        for (unsigned captures = 0; captures <= runners; ++captures) {
            Match match(Mode::hunter, Route::single, {0}, players, "capture-rewards", MatchFormat::series);
            RoundState round;
            round.start_at = 10.;
            round.hunter = 1;
            round.players[1].life = Life::finished;
            for (PlayerId id = 2; id <= runners + 1; ++id) {
                round.players[id].life = Life::caught;
                round.players[id].confirmed_capture = id <= captures + 1;
            }
            match.playing(round);
            match.record_score(2, {1, 0});
            match.finish_stage(round, 340.);
            const auto result = match.snapshot().at("players");
            const auto points = result.at("1").at("points").get<unsigned>();
            CHECK(points == 1000 * captures / runners);
            CHECK(result.at("2").at("points") == 100);
            CHECK(captures == 0 || points > result.at("2").at("points").get<unsigned>());
            if (captures) CHECK(points - 1000 * (captures - 1) / runners > 100);
        }
    }
}

void equal_cube_and_trick_counts_tie_in_the_standings() {
    const std::array players{Member{1, "Collector"}, Member{2, "Tricker"}};
    Match match(Mode::hunter, Route::single, {0}, players, "equal-collectibles", MatchFormat::series);
    RoundState round;
    round.start_at = 10.;
    round.hunter = 1;
    for (const auto& player : players) round.players[player.id].life = Life::survived;
    match.playing(round);
    match.record_score(1, {1, 0});
    match.record_score(2, {0, 1});
    match.finish_stage(round, 340.);
    complete_hunter_rotation(match, 340.);
    const auto result = match.snapshot().at("players");
    CHECK(result.at("1").at("points") == 100 && result.at("2").at("points") == 100);
    CHECK(result.at("1").at("result") == result.at("2").at("result"));
}

void close_call_uses_two_collectibles_as_the_score_gap() {
    const std::array players{Member{1, "Winner"}, Member{2, "Runner-up"}};
    for (const unsigned gap : {200u, 201u}) {
        Match match(Mode::hunter, Route::single, {0}, players, "close-call", MatchFormat::series);
        RoundState round;
        round.start_at = 10.;
        round.hunter = 1;
        for (const auto& player : players) round.players[player.id].life = Life::survived;
        match.playing(round);
        match.award(1, 1000);
        match.award(2, 1000 - gap);
        match.finish_stage(round, 340.);
        complete_hunter_rotation(match, 340.);
        const auto runner_up = match.snapshot().at("players").at("2");
        if (gap == 200) CHECK(runner_up.at("award") == "close_call");
        else CHECK(!runner_up.contains("award"));
    }
}

void hunter_rounds_allow_the_full_map_time_for_every_roster() {
    std::vector<Member> players;
    for (PlayerId id = 1; id <= max_players; ++id) {
        players.push_back(Member{id, "Player"});
        if (id < 3) continue;
        for (auto duration : {std::optional<unsigned>{}, std::optional<unsigned>{120}}) {
            Match match(Mode::hunter, Route::single, {0}, players, "full-map", MatchFormat::series, duration);
            RoundState round;
            round.round = 1;
            round.start_at = 10.;
            round.hunter = match.next_pursuer();
            match.playing(round);
            CHECK(!match.match_deadline());
            for (const auto& player : players) {
                round.players[player.id].life = player.id == round.hunter ? Life::survived : Life::finished;
            }
            match.finish_stage(round, 3600.);
            CHECK(match.phase() == MatchPhase::between && match.next_pursuer() != round.hunter);
            const auto result = match.snapshot();
            for (const auto& player : players) {
                if (player.id != round.hunter) CHECK(result.at("players").at(std::to_string(player.id)).at("passed") == 1);
            }
        }
    }
}

void hunter_series_rotates_and_counts_only_confirmed_captures() {
    const std::array players{Member{1, "One"}, Member{2, "Two"}, Member{3, "Three"}};
    Match match(Mode::hunter, Route::single, {0, 1, 2}, players, "series", MatchFormat::series);
    std::set<PlayerId> hunters;
    for (unsigned index = 0; index < 3; ++index) {
        RoundState round;
        round.round = index + 1;
        round.start_at = 10. + index * 115.;
        match.load(round.round, round.start_at - 2.);
        round.hunter = match.next_pursuer();
        CHECK(hunters.insert(round.hunter).second);
        for (const auto& player : players)
            round.players[player.id].life = player.id == round.hunter ? Life::finished : Life::caught;
        const auto caught = std::ranges::find_if(round.players, [&](const auto& entry) { return entry.first != round.hunter; });
        caught->second.confirmed_capture = true;
        match.playing(round);
        CHECK(!match.match_deadline());
        match.finish_stage(round, round.start_at + 70.);
        const auto current = match.snapshot().at("players").at(std::to_string(round.hunter));
        CHECK(current.at("points") == 500 && current.at("hunts") == 1);
        if (index == 2) break;
        for (const auto& player : players) CHECK(match.presented(player.id, round.round));
        CHECK(match.advance(round.start_at + 73.));
    }
    CHECK(match.phase() == MatchPhase::results);
    const auto result = match.snapshot().at("players");
    for (const auto& player : result) CHECK(player.at("result") == "draw");
}

void hunter_departure_awards_the_runners_and_preserves_the_series() {
    const std::array players{Member{1, "One"}, Member{2, "Two"}, Member{3, "Three"}};
    Match match(Mode::hunter, Route::single, {0, 1, 2}, players, "series", MatchFormat::series);
    RoundState round;
    round.round = 1;
    round.start_at = 10.;
    round.hunter = match.next_pursuer();
    match.playing(round);
    CHECK(match.left(round.hunter));
    round.outcome = Outcome::hunter_left;
    for (const auto& player : players)
        round.players[player.id].life = player.id == round.hunter ? Life::left : Life::survived;
    match.finish_stage(round, 20.);
    CHECK(match.phase() == MatchPhase::between && match.next_pursuer() != round.hunter);
    const auto scores = match.snapshot().at("players");
    for (const auto& player : players) {
        const auto& score = scores.at(std::to_string(player.id));
        if (player.id == round.hunter) CHECK(score.at("result") == "defeat");
        else CHECK(score.at("points") == 1000 && match.presented(player.id, 1));
    }
    CHECK(match.advance(22.));
}

void new_hunts_do_not_repeat_the_last_pursuer() {
    const std::array players{Member{1, "First"}, Member{2, "Second"}, Member{3, "Third"}};
    for (const auto& previous : players) {
        Match match(Mode::hunter, Route::single, {0}, players, "rematch", MatchFormat::series, {}, previous.id);
        CHECK(match.next_pursuer() != 0 && match.next_pursuer() != previous.id);
    }
}

void hunter_rotation_ends_after_one_turn_each_even_past_five_minutes() {
    const std::array players{Member{1, "One"}, Member{2, "Two"}, Member{3, "Three"}, Member{4, "Four"}};
    Match match(Mode::hunter, Route::single, {0, 1, 2, 3, 4, 5, 6, 7, 8}, players, "series", MatchFormat::series);
    const std::array release_times{10., 125., 240., 355.};
    std::set<PlayerId> rotation;
    for (unsigned index = 0; index < release_times.size(); ++index) {
        RoundState round;
        round.round = index + 1;
        round.start_at = release_times[index];
        round.hunter = match.next_pursuer();
        CHECK(rotation.insert(round.hunter).second);
        CHECK(round.hunter != 0);
        for (const auto& player : players) round.players[player.id].life = Life::survived;
        match.load(round.round, round.start_at - 2.);
        match.playing(round);
        const auto stop = round.start_at + 110.;
        match.finish_stage(round, stop);
        if (index + 1 == release_times.size()) break;
        CHECK(match.phase() == MatchPhase::between);
        for (const auto& player : players) CHECK(match.presented(player.id, round.round));
        CHECK(match.advance(stop + 2.));
    }
    CHECK(match.phase() == MatchPhase::results && rotation.size() == 4 && !match.next_pursuer());
    const auto result = match.snapshot();
    for (const auto& player : players)
        CHECK(result.at("players").at(std::to_string(player.id)).at("hunts") == 1);
}

void one_life_series_finishes_after_the_last_map() {
    const std::array players{Member{1, "One"}, Member{2, "Two"}};
    Match match(Mode::one_life, Route::single, {0, 1, 2, 3, 4}, players, "series", MatchFormat::series);
    RoundState round;
    round.players[1].life = Life::finished;
    round.players[2].life = Life::dead;
    for (unsigned index = 0; index < 4; ++index) {
        round.round = index + 1;
        round.start_at = 10. + 87. * index;
        match.load(round.round, round.start_at - 2.);
        match.playing(round);
        const auto stop = round.start_at + 83.;
        CHECK(match.match_deadline() == 310.);
        match.finish_stage(round, stop);
        if (index == 3) break;
        for (const auto& player : players) CHECK(match.presented(player.id, round.round));
        CHECK(match.advance(stop + 2.));
    }
    CHECK(match.phase() == MatchPhase::results && match.snapshot().at("index") == 3);
}

}

int main() {
    return run_tests({pause_state_reaches_peers_and_late_joiners_without_a_new_epoch,
                      timeout_selection_preserves_prepared_and_delayed_participants, release_timeout_excludes_the_peer_from_automatic_replacement, terminal_reports_accept_bounded_clock_lead_without_accepting_future_results,
                      reliable_roster_delivery_failure_closes_recipient, handshake_limits_and_authority, relay_filters_identity_level_and_duplicates,
                      routes_skip_bonus_levels, replay_shows_new_history_at_once_and_expires_stale_history,
                      replay_samples_shape_and_position_from_the_same_moment,
                      hunter_replay_leads_the_root_without_changing_the_joint_timeline,
                      hunter_replay_drops_the_horizontal_lead_on_teleport,
                      replay_resumes_at_the_first_fresh_pose_after_expiry, replay_keeps_sequence_order_when_depth_data_changes,
                      replay_preserves_joint_motion_between_matching_screen_positions,
                      replay_does_not_rewind_between_callbacks_on_the_same_tick,
                      replay_settles_on_the_smallest_delay_that_still_interpolates,
                      replay_changes_playback_speed_gradually_when_packets_arrive_later,
                      replay_returns_to_its_short_delay_after_a_single_stall,
                      replay_removes_excess_delay_while_the_remote_stands_still,
                      replay_bounds_prediction_when_packets_stop,
                      replay_bounds_jump_fall_stop_and_reversal_with_jitter_and_loss, simulation_clock_spaces_ticks_evenly_despite_frame_time_jitter,
                      simulation_clock_stays_monotonic_through_pauses_and_tick_resets,
                      simulation_clock_returns_to_the_earliest_tick_phase_after_a_pause,
                      a_held_viewer_interpolates_remote_joints_on_every_frame,
                      replay_tracks_tick_positions_despite_frame_time_jitter,
                      room_observes_round_events_and_counts,
                      population_snapshot_rejects_malformed_or_unsorted_counts,
                      population_updates_each_second_and_publishes_empty_levels,
                      match_waits_for_load_and_presentation_confirmations,
                      infection_advances_after_survivors_finish_or_fall_while_infected_is_still_running,
                      infection_overtime_records_the_finish_and_keeps_the_last_map,
                      infection_keeps_a_reported_finish_when_the_last_active_survivor_leaves,
                      infection_repeats_with_compatible_peers_and_ignores_old_scene_results,
                      infection_discards_old_contacts_before_any_sample_from_the_new_scene,
                      infection_room_accepts_a_late_report_of_an_earlier_finish,
                      infection_requires_contact_duration_and_fresh_telemetry,
                      infected_finish_converts_the_last_survivor_immediately_after_settlement,
                      selected_match_restarts_after_a_confirmed_transfer,
                      one_life_departures_release_loading_preparation_and_presentation_barriers,
                      hunter_departure_ends_the_round_and_the_next_stage_selects_an_eligible_hunter,
                      versus_breaks_a_points_tie_with_personal_finish_times_only, versus_standings_and_perfect_map_conditions,
                      matchmaking_team_keeps_the_roster_after_a_death, series_scores_each_authored_site_once_per_round,
                      series_repeats_short_playlists_until_the_timer_boundary,
                      timed_single_map_lobbies_repeat_rounds_and_keep_the_selected_limit,
                      series_expiring_during_presentation_do_not_load_another_map,
                      newer_replay_samples_survive_poll_clock_jitter,
                      final_maps_record_finishes_past_the_match_clock, timed_continuous_routes_wrap_without_reviving_eliminated_players,
                      repeating_series_stop_on_departure_and_preserve_explicit_cancellation,
                      timed_continuous_routes_keep_their_collective_elimination_rules,
                      one_life_counts_finishes_ahead_of_bonus_points, series_titles_use_cumulative_round_stats_and_keep_standings,
                      route_standings_keep_final_finishes_and_tie_at_hundredths, failed_team_route_keeps_the_players_who_finished,
                      tied_metrics_and_winners_do_not_pass_titles_down_the_table, infection_title_counts_personal_infections_only,
                      hunter_titles_credit_real_captures_and_runner_finishes,
                      fastest_finish_bonus_rewards_only_comparable_runners,
                      fastest_finish_bonus_requires_a_unique_valid_time_and_successful_team,
                      fastest_finish_bonus_ignores_departed_finishers,
                      fastest_finish_bonus_uses_server_elapsed_and_settled_reports,
                      hunter_capture_rewards_outweigh_collectibles_for_every_roster_size,
                      equal_cube_and_trick_counts_tie_in_the_standings,
                      close_call_uses_two_collectibles_as_the_score_gap,
                      hunter_series_rotates_and_counts_only_confirmed_captures,
                      hunter_departure_awards_the_runners_and_preserves_the_series,
                      hunter_rounds_allow_the_full_map_time_for_every_roster,
                      new_hunts_do_not_repeat_the_last_pursuer, hunter_rotation_ends_after_one_turn_each_even_past_five_minutes, one_life_series_finishes_after_the_last_map});
}