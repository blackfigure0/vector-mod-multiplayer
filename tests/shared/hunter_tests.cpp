#include "gameplay/hunter.hpp"
#include "protocol/activity_wire.hpp"
#include "replication/hunter_presentation.hpp"
#include "room.hpp"
#include "replication/runner_crouch.hpp"
#include "../test.hpp"

#include <cmath>
#include "../round_snapshot_fixture.hpp"
#include <limits>
#include <random>
#include <set>

using namespace multiplayer;

namespace {

void binary_telemetry_matches_legacy() {
    constexpr std::string_view hex =
        "56485331abababababababababababababababab0100000002000000030000000000000000001640"
        "000000000000244000000000000034400100010000000000406f40666666666666d63f0000000000000040"
        "090000009a999999999915400000000000000040000000000000084080";
    std::string data;
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        data += static_cast<char>(std::stoi(std::string(hex.substr(i, 2)), nullptr, 16));
    }
    const auto sample = read_hunter_sample(data);
    CHECK(sample && sample->session == "abababababababababababababababab");
    CHECK(sample->round == 1 && sample->epoch == 2 && sample->pose.tick == 3);
    CHECK(sample->pose.stamp == 5.5 && sample->pose.position == Point{10, 20});
    CHECK(sample->rules && sample->rules->distance == 250.);
    CHECK(sample->contacts.size() == 1 && sample->contacts[0].tick == 9 && sample->contacts[0].flags == 128);
    CHECK(!read_hunter_sample(std::string_view(data).substr(0, data.size() - 1)));
    CHECK(!read_hunter_sample(data + std::string(1, '\0')));
}

void catch_requires_contiguous_and_eligible_native_frames() {
    ContactTracker tracker;
    const CatchRules rules;
    CHECK(rules.frames() == 20);
    for (std::uint32_t tick = 0; tick <= 48; ++tick) {
        const auto time = 5. + tick / 60.;
        const auto runner = Point{tick == 23 ? 250. : 249., 0};
        CHECK(tracker.add(3, 1, {tick, time, runner, 1}, time));
        if (tick == 8) continue;
        CHECK(tracker.add(2, 1, {tick, time, {0, 0}, 1}, time));
        const auto caught = tracker.caught(2, 3, rules);
        CHECK(caught == (tick == 44));
    }
}

void infection_uses_independent_contact_and_waits_for_incubation() {
    const std::array players{Member{1, "First", "level", true, false, true},
                             Member{2, "Second", "level", true, false, true},
                             Member{3, "Third", "level", true, false, true}};
    Round round;
    CHECK(!round.start(Mode::infection, "level", std::span(players).first(1), 0, 1));
    CHECK(round.start(Mode::infection, "level", players, 0, 1));
    for (const auto& player : players) CHECK(round.event(player.id, 1, Event::prepared, 1));
    round.tick(2);
    CHECK(round.event(2, 1, Event::released, 2));
    CHECK(round.event(3, 1, Event::released, 2));
    CHECK(!round.event(1, 1, Event::released, 2.99));
    CHECK(round.event(1, 1, Event::released, 3));
    CHECK(infection_speed_bonus(round.state()) == 0.f);

    Hunt hunt;
    CHECK(!hunt.action(round.state(), 1, {{"kind", "shoot"}}, 3.));
    for (std::uint32_t tick = 0; tick <= 250; ++tick) {
        const auto time = 3.5 + (static_cast<double>(tick) - 20.) / 60.;
        for (const auto& player : players) {
            HunterSample sample;
            sample.session = "test";
            sample.round = 1;
            sample.epoch = 1;
            sample.pose = {tick, time, {200. * (player.id - 1), 0.}, 1};
            sample.rules = CatchRules{600., .1, 2.};
            sample.contacts.push_back(sample.pose);
            CHECK(hunt.receive(round, player.id, 1, "test", sample, time));
        }
        hunt.tick(round, time);
        const auto& state = round.state();
        CHECK(state.players.at(2).infectious_at.has_value() == (tick >= 20));
        CHECK(state.players.at(3).infectious_at.has_value() == (tick == 250));
        if (tick >= 20 && tick < 250) {
            CHECK(state.players.at(2).life == Life::running);
            CHECK(state.players.at(2).infected_by == 1);
            CHECK(state.players.at(2).release_at == 2.);
            CHECK(infection_speed_bonus(state) == (tick < 230 ? .9f - 1.f : 0.f));
        }
    }
    CHECK(round.state().players.at(3).infected_by == 2);
    CHECK(round.state().outcome == Outcome::infected_win);
    CHECK(round.state().phase == Phase::stopping);
}

void infection_rear_reach_preserves_forward_and_vertical_limits() {
    const auto caught = [](double x, double y, double rear) {
        ContactTracker tracker;
        for (unsigned tick = 0; tick <= 21; ++tick) {
            const double now = tick / 60.;
            CHECK(tracker.add(1, 1, {tick, now, {0., 0.}, 1}, now));
            CHECK(tracker.add(2, 1, {tick, now, {x, y}, 1}, now));
        }
        return tracker.caught(1, 2, CatchRules{}, {0., .3, 0., rear});
    };
    CHECK(caught(-400., 0., 450.));
    CHECK(!caught(-400., 0., 0.) && !caught(400., 0., 450.));
    CHECK(!caught(-450., 0., 450.) && !caught(-200., 126., 450.));
}

void contact_breaks_on_clock_gaps_and_preserves_other_pairs_on_epoch_change() {
    ContactTracker tracker;
    const CatchRules rules;
    for (std::uint32_t tick = 0; tick <= 30; ++tick) {
        const auto stamp = 5. + tick / 60. + (tick >= 10 ? .25 : 0.);
        CHECK(tracker.add(1, 1, {tick, stamp, {0, 0}, 1}, stamp));
        CHECK(tracker.add(2, 1, {tick, stamp, {100, 0}, 1}, stamp));
        CHECK(tracker.caught(1, 2, rules) == (tick == 30));
    }
    CHECK(tracker.add(3, 1, {0, 6., {0, 0}, 1}, 6.));
    CHECK(tracker.add(3, 2, {0, 6.1, {0, 0}, 1}, 6.1));
    CHECK(!tracker.caught(1, 2, rules));
}

void shot_charge_and_cooldown() {
    Round round;
    const std::array players{Member{2, "Hunter", "level", true, true}, Member{3, "Runner", "level", true, true}};
    CHECK(round.start(Mode::hunter, "level", players, 0, 2));
    CHECK(round.event(2, 1, Event::prepared, 1));
    CHECK(round.event(3, 1, Event::prepared, 1));
    round.tick(2);
    CHECK(round.event(2, 1, Event::released, 3.5));
    CHECK(round.event(3, 1, Event::released, 3.5));

    Hunt hunt;
    hunt.set_geometry({{"level", Json::array()}}, Json::array());
    HunterPresentation hunter_view, runner_view;
    unsigned revision = 0;
    const auto snapshot = [&] {
        auto value = round_snapshot(round.state(), "test");
        value.update(hunt.snapshot());
        value["revision"] = ++revision;
        return *read_control(control(value));
    };
    auto state = snapshot();
    CHECK(hunter_view.frame(decode_round_snapshot(state).value(), 3.5).empty());
    CHECK(runner_view.frame(decode_round_snapshot(state).value(), 3.5).empty());
    const auto sample = [&](PlayerId player, double time, std::string animation, Point origin) {
        HunterSample data;
        data.session = "test";
        data.round = 1;
        data.epoch = 1;
        data.pose = {static_cast<std::uint32_t>(time * 1000), time, origin, 1};
        data.combat = CombatFrame{std::move(animation), true, 1, origin,
                                  {origin[0] - 20, -70, origin[0] + 20, 70}, origin};
        CHECK(hunt.receive(round, player, 1, "test", data, time));
    };
    const auto action = [&](std::string_view kind, double time) {
        return hunt.action(round.state(), 2, {{"kind", kind}, {"occurred_at", time}, {"elapsed", 1}}, time);
    };

    sample(2, 3.5, "RunFast", {0, 0});
    CHECK(!action("shoot", 3.5));
    sample(2, 3.6, "Jump", {0, 0});
    CHECK(!hunt.action(round.state(), 3, {{"kind", "shoot"}, {"occurred_at", 3.6}}, 3.6));
    CHECK(!hunt.action(round.state(), 2, {{"kind", "shoot"}, {"occurred_at", 3.0}}, 3.6));
    CHECK(!hunt.action(round.state(), 2, {{"kind", "shoot"}, {"occurred_at", 4.0}}, 3.6));
    CHECK(!hunt.action(round.state(), 2, {{"kind", "shoot"}, {"occurred_at", "3.6"}}, 3.6));
    CHECK(!hunt.action(round.state(), 2, {{"kind", "hit"}, {"occurred_at", 3.6},
        {"hits", {{"3", 1}}}, {"hit_times", {{"3", 3.6}}},
        {"hand_charge", {{"shooting", true}, {"serial", 1}, {"started_at", 3.6}}}}, 3.6));
    CHECK(hunt.snapshot()["hand_charge"]["serial"] == 0);
    CHECK(hunt.snapshot()["abilities"]["hits"].empty());
    CHECK(action("shoot", 3.6));
    CHECK(!action("shoot", 3.6));
    CHECK(!hunt.action(round.state(), 2, {{"kind", "shot_fire"}, {"occurred_at", 3.6}, {"elapsed", 2}}, 3.6));
    state = snapshot();
    CHECK(state["hand_charge"]["target"] == 0 && state["hand_charge"]["shooting"] == true);
    CHECK(state["hand_charge"]["started_at"] == 3.6);
    for (auto* view : {&hunter_view, &runner_view}) {
        const auto snapshot = decode_round_snapshot(state).value();
        const auto events = view->frame(snapshot, 3.6);
        CHECK(events.size() == 1 && events[0].actor == 2 && events[0].charge && events[0].sound);
        CHECK(!view->frame(snapshot, 3.7)[0].sound);
    }
    CHECK(!action("shot_fire", 4.09));
    sample(2, 4.1, "Jump", {0, 0});
    CHECK(action("shot_fire", 4.1));
    state = snapshot();
    CHECK(state["hand_charge"]["shooting"] == false);
    CHECK(hunter_view.frame(decode_round_snapshot(state).value(), 4.1).empty());
    CHECK(runner_view.frame(decode_round_snapshot(state).value(), 4.1).empty());
    CHECK(!action("shot_fire", 4.1));
    CHECK(action("ability_done", 4.1));
    CHECK(!action("shoot", 4.11));
    sample(3, 4.12, "RunForward", {120, 0});
    sample(3, 4.17, "RunForward", {120, 0});
    hunt.tick(round, 4.17);
    const auto info = hunt.snapshot().at("abilities");
    CHECK(info.at("shot_ready_at").get<double>() == 7.1);
    CHECK(info.at("hits").at("3") == 1);
    const auto hit_at = info.at("hit_times").at("3").get<double>();
    CHECK(hit_at >= 4.12 && hit_at <= 4.17);
    CHECK(round.state().players.at(3).life == Life::running);
    state = snapshot();
    for (auto* view : {&hunter_view, &runner_view}) {
        const auto snapshot = decode_round_snapshot(state).value();
        const auto events = view->frame(snapshot, 4.17);
        CHECK(events.size() == 1 && events[0].actor == 3 && !events[0].charge && events[0].sound);
        CHECK(std::abs(events[0].age - (4.17 - hit_at)) < 1e-9);
        CHECK(!view->frame(snapshot, 4.18)[0].sound);
        CHECK(view->frame(snapshot, hit_at + .961).empty());
    }
    sample(2, 7.2, "Jump", {0, 0});
    CHECK(action("shoot", 7.2));
    hunt.tick(round, 15.3);
    CHECK(round.state().phase == Phase::running);
    CHECK(hunt.snapshot().at("abilities").at("kind") == "");
    hunt.reset();
    CHECK(hunt.snapshot()["abilities"]["hits"].empty());
    CHECK(hunt.snapshot()["abilities"]["hit_times"].empty());
    CHECK(hunt.snapshot()["hand_charge"]["shooting"] == false);
}

void authority_fires_and_finishes_a_shot_without_client_completion_messages() {
    Round round; Hunt hunt;
    const std::array players{Member{2, "Hunter", "level", true, true}, Member{3, "Runner", "level", true, true}};
    CHECK(round.start(Mode::hunter, "level", players, 0, 2));
    for (PlayerId player : {2, 3}) CHECK(round.event(player, 1, Event::prepared, 1));
    round.tick(2);
    for (PlayerId player : {2, 3}) CHECK(round.event(player, 1, Event::released, 3.5));
    hunt.set_geometry({{"level", Json::array()}}, Json::array());
    unsigned impacts{}; bool fired{};
    for (unsigned tick = 0; tick <= 60; ++tick) {
        const auto now = 3.5 + tick / 60.;
        for (PlayerId player : {2, 3}) {
            const auto x = player == 2 ? 0. : 120.;
            HunterSample sample; sample.session = "test"; sample.round = sample.epoch = 1;
            sample.pose = {tick + 1, now, {x, 0}, 1};
            sample.combat = CombatFrame{"Jump", true, 1, {x, 0}, {x - 20, -70, x + 20, 70}, Point{x, 0}};
            CHECK(hunt.receive(round, player, 1, "test", sample, now));
        }
        if (tick == 6) CHECK(hunt.action(round.state(), 2, {{"kind", "shoot"}, {"occurred_at", now}}, now));
        hunt.tick(round, now, true);
        fired = fired || hunt.snapshot()["abilities"]["fired"].get<bool>();
        for (const auto& impact : hunt.take_impacts()) { CHECK(impact.player == 3 && impact.serial == 1); ++impacts; }
    }
    CHECK(fired && impacts == 1 && hunt.snapshot()["abilities"]["kind"] == "");
    CHECK(hunt.snapshot()["abilities"]["hits"]["3"] == 1);
}

void crouch_tap_finishes_before_another_press_is_accepted() {
    RunnerCrouchTiming timing;
    timing.update(true, true, 1.);
    CHECK(timing.weight() == 0);
    timing.update(true, false, 2.);
    timing.update(true, true, 3.);
    timing.update(true, false, 3.05);
    CHECK(std::abs(timing.weight() - .103515625f) < .000001f && !timing.low_pose());
    CHECK(std::abs(timing.animation_time(3.05) - .0375) < .000001);
    CHECK(simulation::crouch_weight(.95) == 0.f);
    CHECK(std::abs(simulation::crouch_weight(.8375) - .103515625f) < .000001f);
    timing.update(true, false, 3.10);
    CHECK(std::abs(timing.weight() - .5f) < .001f);
    timing.update(true, false, 3.22);
    CHECK(timing.weight() == 1 && timing.low_pose());
    timing.update(true, true, 3.43);
    CHECK(timing.started_at() == 3. && timing.low_pose());
    timing.update(true, true, 3.49);
    CHECK(timing.weight() == 1 && !timing.rising() && timing.low_pose());
    timing.update(true, true, 3.725);
    CHECK(std::abs(timing.weight() - .5f) < .001f && timing.rising() && !timing.low_pose());
    CHECK(timing.animation_time(3.80) < timing.animation_time(3.92));
    timing.update(true, true, 3.92);
    CHECK(timing.weight() > 0 && timing.weight() < .25f && !timing.low_pose());
    timing.update(true, true, 3.98);
    CHECK(timing.weight() == 0 && !timing.rising());
    timing.update(true, true, 5.4);
    CHECK(timing.started_at() == 3. && timing.weight() == 0);
    timing.update(true, false, 5.81);
    timing.update(true, true, 5.83);
    timing.update(true, true, 6.06);
    CHECK(timing.started_at() == 5.83 && timing.low_pose());
}

void crouch_cancels_on_native_transition() {
    RunnerCrouchTiming timing;
    timing.update(true, false, 1.);
    timing.update(true, true, 1.1);
    timing.update(true, false, 1.32);
    CHECK(timing.low_pose());
    timing.update(false, false, 1.35);
    CHECK(timing.weight() == 0 && !timing.low_pose());
    timing.update(false, true, 3.2);
    timing.update(true, true, 3.3);
    CHECK(timing.weight() == 0);
    timing.update(true, false, 3.31);
    timing.update(true, true, 3.32);
    timing.update(true, false, 3.55);
    CHECK(timing.low_pose());
}

void grounded_crouch_eligibility_preserves_air_and_impact_exclusions() {
    for (const auto move : {"RunForward", "SlopeRun", "Stand", "StandToRun", "RunFromInhibition", "SlideSimple"}) {
        CHECK(runner_can_crouch(move, false));
    }
    for (const auto move : {"Jump", "JumpOff", "FlyFromSlope", "CrawlingFly", "RunFastFly", "WallRun",
                            "WallRunLanding", "WallRunLandingToRun", "WallCollisionFromRun", "FlyCollisionLanding",
                            "CS00RunForward", "Stumble", "Loose"}) {
        CHECK(!runner_can_crouch(move, true));
    }
    CHECK(!runner_can_crouch("LandingLow", false));
    CHECK(runner_can_crouch("LandingLow", true));
    CHECK(hunter_can_shoot("Jump", false) && hunter_can_shoot("SlopeRun", false));
}

void projectiles_pass_the_low_runner_and_hit_the_next_runner() {
    for (const auto [low_start, low_end, move, expected] : {
             std::tuple{4.60, 4.9, "RunForward", "4"}, std::tuple{3.55, 5., "RunForward", "3"},
             std::tuple{4.4, 4.625, "RunForward", "3"}, std::tuple{4.60, 4.9, "SlopeRun", "4"},
             std::tuple{3.80, 5., "RunForward", "4"},
             std::tuple{4.60, 4.9, "Jump", "3"}, std::tuple{4.60, 4.9, "WallCollisionFromRun", "3"}}) {
        Round round;
        const std::array players{Member{2, "Hunter", "level", true, true}, Member{3, "Front", "level", true, true},
            Member{4, "Back", "level", true, true}};
        CHECK(round.start(Mode::hunter, "level", players, 0, 2));
        for (PlayerId player : {2, 3, 4}) CHECK(round.event(player, 1, Event::prepared, 1.));
        round.tick(2.);
        for (PlayerId player : {2, 3, 4}) CHECK(round.event(player, 1, Event::released, 3.5));
        Hunt hunt;
        hunt.set_geometry({{"level", Json::array()}}, Json::array());
        for (unsigned step = 0; step <= 60; ++step) {
            const auto time = 3.5 + .025 * step;
            for (const auto [player, x] : {std::pair{2, 0.}, std::pair{3, 120.}, std::pair{4, 280.}}) {
                HunterSample data;
                data.session = std::string(32, 'a');
                data.round = data.epoch = 1;
                data.pose = {step + 1, time, {x, 0}, 1};
                data.combat = CombatFrame{player == 3 ? move : "RunForward", player != 3,
                                          1, {x, 0}, {x - 20, -70, x + 20, 70}, Point{x, 0}};
                data.combat->crouching = player == 3 && time >= low_start && time < low_end;
                const auto encoded = encode_hunter_sample(data);
                const auto sample = encoded ? read_hunter_sample(*encoded) : std::nullopt;
                CHECK(sample && sample->combat && sample->combat->crouching == data.combat->crouching);
                CHECK(hunt.receive(round, static_cast<PlayerId>(player), 1, data.session, *sample, time));
            }
            if (step == 24 || step == 44) {
                CHECK(hunt.action(round.state(), 2,
                    {{"kind", step == 24 ? "shoot" : "shot_fire"}, {"occurred_at", time}, {"elapsed", 1}}, time));
            }
            hunt.tick(round, time);
        }
        const auto hits = hunt.snapshot()["abilities"]["hits"];
        CHECK(hits.size() == 1 && hits.at(expected) == 1);
    }
}

class CrouchCombatScenario {
public:
    CrouchCombatScenario() {
        const std::array players{Member{2, "Hunter", "level", true, true}, Member{3, "Runner", "level", true, true}};
        CHECK(round_.start(Mode::hunter, "level", players, 0, 2));
        for (const PlayerId player : {PlayerId{2}, PlayerId{3}}) CHECK(round_.event(player, 1, Event::prepared, 1.));
        round_.tick(2.);
        for (const PlayerId player : {PlayerId{2}, PlayerId{3}}) CHECK(round_.event(player, 1, Event::released, 3.5));
        hunt_.set_geometry({{"level", Json::array()}}, Json::array());
    }

    HunterSample packet(double stamp, bool crouching, std::string move = "RunForward", int direction = 1) {
        HunterSample sample;
        sample.session = std::string(32, 'a');
        sample.round = sample.epoch = 1;
        sample.pose = {++sequence_, stamp, {120., 0.}, 1};
        sample.combat = CombatFrame{std::move(move), true, direction, {120., 0.},
                                    {100., -70., 140., 70.}, Point{120., 0.}};
        sample.combat->crouching = crouching;
        return sample;
    }

    bool receive(const HunterSample& sample, double now) {
        const auto bytes = encode_hunter_sample(sample);
        const auto decoded = bytes ? read_hunter_sample(*bytes) : std::nullopt;
        CHECK(decoded);
        return hunt_.receive(round_, 3, 1, std::string(32, 'a'), *decoded, now);
    }

    void runner(double stamp, bool crouching, std::string move = "RunForward", int direction = 1) {
        CHECK(receive(packet(stamp, crouching, std::move(move), direction), stamp));
    }

    void check_shot(double fired_at, bool crouching, bool expected_hit,
                    std::string move = "RunForward", int direction = 1) {
        for (const auto stamp : {fired_at - .5, fired_at}) {
            auto sample = packet(stamp, false);
            sample.pose.position = {0., 0.};
            sample.combat = CombatFrame{"RunForward", true, 1, {0., 0.}, {-20., -70., 20., 70.}, Point{0., 0.}};
            CHECK(hunt_.receive(round_, 2, 1, sample.session, sample, stamp));
            CHECK(hunt_.action(round_.state(), 2,
                {{"kind", stamp == fired_at ? "shot_fire" : "shoot"}, {"occurred_at", stamp}, {"elapsed", 1}}, stamp));
        }
        for (const auto stamp : {fired_at, fired_at + .075}) {
            runner(stamp, crouching, move, direction);
            hunt_.tick(round_, stamp);
        }
        CHECK(hunt_.snapshot()["abilities"]["hits"].contains("3") == expected_hit);
    }

private:
    Round round_;
    Hunt hunt_;
    uint32_t sequence_{};
};

void crouch_survives_sample_gaps_without_extending_its_deadline() {
    for (const bool expired : {false, true}) {
        CrouchCombatScenario scenario;
        scenario.runner(4., true);
        scenario.runner(4.0625, true);
        scenario.runner(4.25, true);
        scenario.check_shot(expired ? 5. : 4.5, true, expired);
    }
}

void crouch_recovery_rejects_early_pulses_and_accepts_a_fresh_press() {
    for (const bool interrupted : {false, true}) {
        for (const bool recovered : {false, true}) {
            CrouchCombatScenario scenario;
            scenario.runner(4., true);
            const auto ended_at = interrupted ? 4.25 : 4.95;
            scenario.runner(ended_at, false);
            const auto press = ended_at + 1.5 + (recovered ? .025 : -.025);
            scenario.runner(press, true);
            scenario.check_shot(press + .025, true, !recovered);
        }
    }
}

void crouch_cannot_restart_from_held_or_out_of_order_samples() {
    CrouchCombatScenario held;
    held.runner(4., true);
    held.runner(4.95, true);
    held.check_shot(6.75, true, true);
    CrouchCombatScenario reordered;
    const auto start = reordered.packet(4., true);
    CHECK(reordered.receive(start, 4.));
    reordered.runner(4.0625, false);
    CHECK(reordered.receive(start, 4.1));
    reordered.runner(4.125, true);
    reordered.check_shot(4.5, true, true);
}

void crouch_cancels_when_the_reported_move_or_direction_changes() {
    for (const bool reversed : {false, true}) {
        CrouchCombatScenario scenario;
        scenario.runner(4., true);
        scenario.runner(4.0625, true, reversed ? "RunForward" : "SlopeRun", reversed ? -1 : 1);
        scenario.check_shot(4.1, true, true, reversed ? "RunForward" : "SlopeRun", reversed ? -1 : 1);
    }
}

void crouch_rejects_samples_from_other_rounds_epochs_sessions_and_clocks() {
    for (unsigned invalid = 0; invalid != 6; ++invalid) {
        CrouchCombatScenario scenario;
        auto sample = scenario.packet(4., true);
        if (invalid == 0) sample.round = 2;
        if (invalid == 1) sample.epoch = 2;
        if (invalid == 2) sample.session = std::string(32, 'b');
        if (invalid == 3) sample.pose.stamp = 3.79;
        if (invalid == 4) sample.pose.stamp = 4.03;
        if (invalid == 5) sample.pose.stamp = 3.49;
        CHECK(!scenario.receive(sample, 4.));
        scenario.check_shot(4.1, false, true);
    }
    CrouchCombatScenario delayed;
    CHECK(delayed.receive(delayed.packet(4., true), 4.18));
    delayed.check_shot(4.5, true, false);
}

void combat_flags_reject_reserved_bits() {
    CrouchCombatScenario scenario;
    auto packet = encode_hunter_sample(scenario.packet(4., true));
    CHECK(packet && read_hunter_sample(*packet));
    constexpr size_t combat_flags_offset = 60;
    for (const unsigned flags : {2, 3, 6, 7, 255}) {
        (*packet)[combat_flags_offset] = static_cast<char>(flags);
        CHECK(!read_hunter_sample(*packet));
    }
}

void contact_history_keeps_recent_frames_inside_the_activity_limit() {
    auto sample = CrouchCombatScenario{}.packet(4., true);
    sample.rules = CatchRules{};
    sample.contacts.clear();
    for (uint32_t tick = 1; tick <= 96; ++tick) {
        sample.contacts.push_back({tick, 2. + tick / 60., {0., 0.}, 1});
    }
    sample.pose = sample.contacts.back();
    const auto limit = max_datagram_size - activity_header_size;
    const auto encoded = encode_hunter_sample(sample, limit);
    CHECK(encoded && encoded->size() <= limit && activity_datagram(1, *encoded));
    const auto decoded = read_hunter_sample(*encoded);
    CHECK(decoded && decoded->combat && decoded->rules);
    CHECK(!decoded->contacts.empty() && decoded->contacts.size() < sample.contacts.size());
    CHECK(decoded->contacts.back().tick == sample.contacts.back().tick);
    CHECK(decoded->contacts.front().tick == 97 - decoded->contacts.size());
}

}

namespace presentation {
using namespace multiplayer;

namespace {

RoundSnapshot visual_snapshot(const Json& packet) {
    return decode_round_snapshot(round_wire_fixture(packet)).value_or(RoundSnapshot{});
}

Json running() {
    return {{"mode", "hunter"}, {"phase", "running"}, {"session", "one"}, {"round", 1}, {"revision", 1},
        {"hunter", "2"}, {"players", {{"2", {{"state", "running"}}}, {"3", {{"state", "running"}}}}},
        {"hand_charge", {{"target", 0}, {"serial", 0}, {"started_at", 0}}}};
}

void charge_and_catch_are_deduplicated_and_expire() {
    HunterPresentation presentation;
    auto state = running();
    CHECK(presentation.frame(visual_snapshot(state), 10).empty());
    state["revision"] = 2;
    state["hand_charge"] = {{"target", 3}, {"serial", 1}, {"started_at", 10.1}};
    auto events = presentation.frame(visual_snapshot(state), 10.1);
    CHECK(events.size() == 1 && events[0].actor == 2 && events[0].charge && events[0].sound);
    CHECK(!presentation.frame(visual_snapshot(state), 10.12)[0].sound);
    state["revision"] = 3;
    state["players"]["3"] = {{"state", "caught"}, {"caught_at", 10.35}};
    state["hand_charge"]["target"] = 0;
    events = presentation.frame(visual_snapshot(state), 10.4);
    CHECK(events.size() == 1 && events[0].actor == 3 && !events[0].charge && events[0].sound);
    CHECK(!presentation.frame(visual_snapshot(state), 10.41)[0].sound);
    CHECK(presentation.frame(visual_snapshot(state), 11.32).empty());
}

void snapshots_without_hand_charge_do_not_acquire_the_new_presentation_path() {
    auto state = running();
    CHECK(HunterPresentation::available(visual_snapshot(state)));
    state.erase("hand_charge");
    CHECK(!HunterPresentation::available(visual_snapshot(state)));
    HunterPresentation presentation;
    CHECK(presentation.frame(visual_snapshot(state), 10).empty());
    state["hand_charge"] = {{"target", 3}};
    CHECK(!HunterPresentation::available(visual_snapshot(state)));
}

void admission_reconnect_and_stale_delivery_do_not_replay_audio() {
    auto state = running();
    state["revision"] = 5;
    state["hand_charge"] = {{"target", 3}, {"serial", 2}, {"started_at", 9.9}};
    HunterPresentation presentation;
    auto events = presentation.frame(visual_snapshot(state), 10);
    CHECK(events.size() == 1 && !events[0].sound && events[0].age > 0);
    state["revision"] = 4;
    state["hand_charge"]["target"] = 0;
    CHECK(presentation.frame(visual_snapshot(state), 10.1).size() == 1);
    presentation.reset();
    state["revision"] = 6;
    state["hand_charge"]["target"] = 3;
    CHECK(!presentation.frame(visual_snapshot(state), 10.2)[0].sound);
    state["round"] = 2;
    state["revision"] = 1;
    state["hand_charge"]["started_at"] = 10.3;
    const auto old_scope = presentation.scope();
    CHECK(!presentation.frame(visual_snapshot(state), 10.3)[0].sound);
    CHECK(presentation.scope() > old_scope);
    state["phase"] = "results";
    state["revision"] = 2;
    CHECK(presentation.frame(visual_snapshot(state), 10.4).empty());
    CHECK(presentation.frame(visual_snapshot(state), 10.5).empty());
}

void delayed_catches_and_invalid_inputs_are_bounded() {
    HunterPresentation presentation;
    auto state = running();
    CHECK(presentation.frame(visual_snapshot(state), 10).empty());
    state["revision"] = 2;
    state["players"]["3"] = {{"state", "caught"}, {"caught_at", 10.1}};
    auto events = presentation.frame(visual_snapshot(state), 10.5);
    CHECK(events.size() == 1 && !events[0].sound);
    CHECK(presentation.frame(visual_snapshot(state), std::numeric_limits<double>::quiet_NaN()).empty());
    state["revision"] = 3;
    state["players"]["3"]["caught_at"] = 100;
    CHECK(presentation.frame(visual_snapshot(state), 10.5).empty());
    for (unsigned id = 4; id < 20; ++id) state["players"][std::to_string(id)] = {{"state", "caught"}, {"caught_at", 10.4}};
    state["revision"] = 4;
    CHECK(presentation.frame(visual_snapshot(state), 10.5).empty());
}

void charge_churn_does_not_evict_simultaneous_catch_identities() {
    auto state = running();
    for (unsigned id = 4; id <= 9; ++id) state["players"][std::to_string(id)] = {{"state", "running"}};
    HunterPresentation presentation;
    CHECK(presentation.frame(visual_snapshot(state), 10).empty());
    for (unsigned id = 4; id <= 9; ++id) state["players"][std::to_string(id)] = {{"state", "caught"}, {"caught_at", 10.1}};
    state["hand_charge"] = {{"target", 3}, {"serial", 1}, {"started_at", 10.1}};
    state["revision"] = 2;
    CHECK(presentation.frame(visual_snapshot(state), 10.1).size() == 7);
    for (unsigned serial = 2; serial <= 16; ++serial) {
        state["revision"] = serial + 1;
        state["hand_charge"]["serial"] = serial;
        state["hand_charge"]["started_at"] = 10.1 + serial * .005;
        const auto events = presentation.frame(visual_snapshot(state), 10.1 + serial * .005);
        CHECK(events.size() == 7 && events[0].charge && events[0].sound);
        for (const auto& event : events.subspan(1)) CHECK(!event.sound);
    }
}

void proximity_matches_contact_eligibility_freshness_and_epoch() {
    ContactTracker contacts;
    const CatchRules rules;
    CHECK(contacts.add(2, 1, {1, 10, {0, 0}, 1}, 10));
    CHECK(contacts.add(3, 1, {1, 10, {249, 0}, 1}, 10));
    CHECK(contacts.in_catch_range(2, 3, rules, 10));
    CHECK(!contacts.in_catch_range(2, 3, rules, 10.21));
    CHECK(contacts.add(3, 1, {2, 10.02, {250, 0}, 1}, 10.02));
    CHECK(contacts.add(2, 1, {2, 10.02, {0, 0}, 1}, 10.02));
    CHECK(!contacts.in_catch_range(2, 3, rules, 10.02));
    CHECK(contacts.add(3, 2, {0, 10.03, {0, 0}, 1}, 10.03));
    CHECK(!contacts.in_catch_range(2, 3, rules, 10.03));
    CHECK(contacts.add(2, 1, {3, 10.04, {0, 0}, 5}, 10.04));
    CHECK(contacts.add(3, 2, {1, 10.04, {0, 0}, 1}, 10.04));
    CHECK(!contacts.in_catch_range(2, 3, rules, 10.04));
}

void proximity_target_switches_and_shooting_share_one_charge_lifetime() {
    Round round;
    const std::array players{Member{2, "Hunter", "level", true, true},
        Member{3, "Runner", "level", true, true}, Member{4, "Other", "level", true, true}};
    CHECK(round.start(Mode::hunter, "level", players, 0, 2));
    for (const auto& member : players) CHECK(round.event(member.id, 1, Event::prepared, 1));
    round.tick(2);
    for (const auto& member : players) CHECK(round.event(member.id, 1, Event::released, 3.5));
    Hunt hunt;
    const auto sample = [&](PlayerId id, unsigned tick, double now, double x) {
        HunterSample data;
        data.session = "one";
        data.round = 1;
        data.epoch = 1;
        data.pose = {tick, now, {x, 0}, 1};
        data.contacts.push_back(data.pose);
        data.rules = CatchRules{};
        CHECK(hunt.receive(round, id, 1, "one", data, now));
    };
    sample(2, 1, 4, 0); sample(3, 1, 4, 100); sample(4, 1, 4, 50);
    hunt.tick(round, 4);
    CHECK(hunt.snapshot()["hand_charge"]["target"] == 3);
    CHECK(hunt.snapshot()["hand_charge"]["serial"] == 1);
    sample(2, 2, 4.02, 0); sample(3, 2, 4.02, 500); sample(4, 2, 4.02, 50);
    hunt.tick(round, 4.02);
    CHECK(hunt.snapshot()["hand_charge"]["target"] == 4);
    CHECK(hunt.snapshot()["hand_charge"]["serial"] == 1);
    const auto combat_sample = [&](double now, std::string animation) {
        HunterSample data;
        data.session = "one";
        data.round = 1;
        data.epoch = 1;
        data.pose = {static_cast<unsigned>(now * 1000), now, {0, 0}, 1};
        data.combat = CombatFrame{std::move(animation), true, 1, {0, 0}, {-20, -70, 20, 70}};
        CHECK(hunt.receive(round, 2, 1, "one", data, now));
    };
    const auto action = [&](std::string_view kind, double now, unsigned serial) {
        return hunt.action(round.state(), 2, {{"kind", kind}, {"occurred_at", now}, {"elapsed", serial}}, now);
    };
    combat_sample(4.021, "Jump");
    CHECK(action("shoot", 4.021, 0));
    CHECK(hunt.snapshot()["hand_charge"]["serial"] == 2);
    CHECK(hunt.snapshot()["hand_charge"]["shooting"] == true);
    CHECK(action("ability_cancel", 4.03, 1));
    CHECK(hunt.snapshot()["hand_charge"]["serial"] == 2);
    CHECK(hunt.snapshot()["hand_charge"]["target"] == 4);
    CHECK(hunt.snapshot()["hand_charge"]["shooting"] == false);
    hunt.tick(round, 4.3);
    CHECK(hunt.snapshot()["hand_charge"]["target"] == 0);
    combat_sample(4.3, "Jump");
    CHECK(action("shoot", 4.3, 0));
    CHECK(hunt.snapshot()["hand_charge"]["serial"] == 3);
    CHECK(hunt.snapshot()["hand_charge"]["shooting"] == true);
    combat_sample(4.301, "RunFast");
    hunt.tick(round, 4.301);
    CHECK(hunt.snapshot()["hand_charge"]["shooting"] == false);
    CHECK(hunt.snapshot()["abilities"]["kind"] == "");
    sample(2, 3, 4.31, 0); sample(4, 3, 4.31, 50);
    hunt.tick(round, 4.31);
    CHECK(hunt.snapshot()["hand_charge"]["serial"] == 4);
    hunt.reset();
    CHECK(hunt.snapshot()["hand_charge"]["target"] == 0);
    CHECK(hunt.snapshot()["hand_charge"]["shooting"] == false);
}

void repeated_hits_and_a_catch_have_distinct_temporary_body_events() {
    HunterPresentation presentation;
    auto state = running();
    CHECK(presentation.frame(visual_snapshot(state), 10).empty());
    state["revision"] = 2;
    state["abilities"] = {{"hits", {{"3", 1}}}, {"hit_times", {{"3", 10.1}}}};
    auto events = presentation.frame(visual_snapshot(state), 10.1);
    CHECK(events.size() == 1 && events[0].actor == 3 && !events[0].charge && events[0].sound);
    const auto first = events[0].serial;
    CHECK(!presentation.frame(visual_snapshot(state), 10.2)[0].sound);
    state["revision"] = 3;
    CHECK(!presentation.frame(visual_snapshot(state), 10.3)[0].sound);
    CHECK(presentation.frame(visual_snapshot(state), 11.061).empty());
    state["revision"] = 4;
    state["abilities"] = {{"hits", {{"3", 2}}}, {"hit_times", {{"3", 12.}}}};
    events = presentation.frame(visual_snapshot(state), 12.);
    CHECK(events.size() == 1 && events[0].sound && events[0].serial != first);
    const auto second = events[0].serial;
    state["revision"] = 5;
    state["players"]["3"] = {{"state", "caught"}, {"caught_at", 12.1}};
    events = presentation.frame(visual_snapshot(state), 12.1);
    CHECK(events.size() == 1 && events[0].sound && events[0].serial != first && events[0].serial != second);
    CHECK(presentation.frame(visual_snapshot(state), 13.061).empty());
}

void late_hits_do_not_replay_sound_or_survive_round_cleanup() {
    auto state = running();
    state["revision"] = 2;
    state["abilities"] = {{"hits", {{"3", 1}}}, {"hit_times", {{"3", 10.1}}}};
    HunterPresentation presentation;
    CHECK(!presentation.frame(visual_snapshot(state), 10.2)[0].sound);
    state["revision"] = 1;
    state["abilities"]["hit_times"]["3"] = 10.2;
    CHECK(!presentation.frame(visual_snapshot(state), 10.3)[0].sound);
    CHECK(presentation.frame(visual_snapshot(state), 11.061).empty());
    state["round"] = 2;
    state["abilities"] = Json::object();
    CHECK(presentation.frame(visual_snapshot(state), 12).empty());
    state["revision"] = 2;
    state["abilities"] = {{"hits", {{"3", 1}}}, {"hit_times", {{"3", 12.1}}}};
    CHECK(presentation.frame(visual_snapshot(state), 12.5).size() == 1);
    CHECK(!presentation.frame(visual_snapshot(state), 12.6)[0].sound);
    state["revision"] = 3;
    state["abilities"]["hit_times"]["3"] = 100;
    CHECK(presentation.frame(visual_snapshot(state), 12.6).empty());
    state["revision"] = 4;
    state["abilities"]["hit_times"]["3"] = 12.6;
    state["abilities"]["hits"]["3"] = 2;
    CHECK(presentation.frame(visual_snapshot(state), 12.6)[0].sound);
    state["revision"] = 5;
    state["phase"] = "results";
    CHECK(presentation.frame(visual_snapshot(state), 12.7).empty());
    presentation.reset();
    state["phase"] = "running";
    CHECK(!presentation.frame(visual_snapshot(state), 12.7)[0].sound);
}

void hit_electricity_finishes_when_the_target_dies_or_finishes() {
    for (const auto life : {"dead", "finished", "survived"}) {
        HunterPresentation presentation;
        auto state = running();
        CHECK(presentation.frame(visual_snapshot(state), 10.).empty());
        state["revision"] = 2;
        state["abilities"] = {{"hits", {{"3", 1}}}, {"hit_times", {{"3", 10.1}}}};
        const auto first = presentation.frame(visual_snapshot(state), 10.1);
        CHECK(first.size() == 1 && first[0].sound);
        const auto serial = first[0].serial;
        state["revision"] = 3;
        state["phase"] = "stopping";
        state["players"]["3"]["state"] = life;
        const auto remaining = presentation.frame(visual_snapshot(state), 10.3);
        CHECK(remaining.size() == 1 && remaining[0].serial == serial && !remaining[0].sound);
        CHECK(presentation.frame(visual_snapshot(state), 11.061).empty());
        state["revision"] = 4;
        state["players"]["3"]["state"] = "left";
        CHECK(presentation.frame(visual_snapshot(state), 10.4).empty());
    }
}

void malformed_actor_aliases_cannot_create_duplicate_native_effects() {
    HunterPresentation presentation;
    auto state = running();
    CHECK(presentation.frame(visual_snapshot(state), 10.).empty());
    state["revision"] = 2;
    state["players"]["03"] = {{"state", "caught"}, {"caught_at", 10.1}};
    state["players"]["3"] = {{"state", "caught"}, {"caught_at", 10.1}};
    const auto events = presentation.frame(visual_snapshot(state), 10.1);
    CHECK(events.size() == 1 && events[0].actor == 3 && events[0].sound);
}

void full_room_effects_fit_the_native_budget() {
    HunterPresentation presentation;
    auto state = running();
    for (unsigned id = 4; id <= 9; ++id) state["players"][std::to_string(id)] = {{"state", "running"}};
    CHECK(presentation.frame(visual_snapshot(state), 10.).empty());
    state["revision"] = 2;
    state["hand_charge"] = {{"target", 0}, {"serial", 1}, {"started_at", 10.1}, {"shooting", true}};
    for (unsigned id = 3; id <= 9; ++id) {
        state["abilities"]["hits"][std::to_string(id)] = id;
        state["abilities"]["hit_times"][std::to_string(id)] = 10.1;
    }
    const auto events = presentation.frame(visual_snapshot(state), 10.1);
    CHECK(events.size() == max_players && events[0].charge);
    for (const auto& event : events) CHECK(event.sound && event.age == 0);
    const auto repeated = presentation.frame(visual_snapshot(state), 10.2);
    CHECK(repeated.size() == max_players);
    for (const auto& event : repeated) CHECK(!event.sound);
}

void adversarial_snapshot_corpus_preserves_native_contracts() {
    std::mt19937 random(40261201);
    const std::array<Json, 14> values{nullptr, false, true, -1, 0, 1, UINT32_MAX,
        1e100, "3", "invalid", Json::array(), Json::object(),
        Json::array({1, 2}), Json{{"state", "caught"}, {"caught_at", 10.1}}};
    const std::array<std::string_view, 7> fields{"hand_charge", "players", "abilities",
        "hunter", "phase", "session", "round"};
    HunterPresentation presentation;
    CHECK(presentation.frame(round_fixture(running()), 10.).empty());
    for (unsigned index = 0; index < 20000; ++index) {
        auto state = running();
        state["revision"] = index + 2;
        state["hand_charge"] = {{"target", 3}, {"serial", index + 1}, {"started_at", 10.1}, {"shooting", true}};
        state["abilities"] = {{"hits", {{"3", index + 1}}}, {"hit_times", {{"3", 10.1}}}};
        state[std::string(fields[random() % fields.size()])] = values[random() % values.size()];
        const auto events = presentation.frame(visual_snapshot(state), 10.2);
        CHECK(events.size() <= max_players + 1);
        unsigned hands = 0;
        std::set<std::pair<PlayerId, bool>> identities;
        for (const auto& event : events) {
            CHECK(event.actor && event.serial && std::isfinite(event.age) && event.age >= 0 && event.age <= 86400);
            CHECK(event.charge || event.age < .96);
            CHECK(identities.emplace(event.actor, event.charge).second);
            if (event.charge) ++hands;
        }
        CHECK(hands <= 1);
        for (const auto& event : presentation.frame(visual_snapshot(state), 10.21)) CHECK(!event.sound);
    }
}

}

int run() {
    return run_tests({charge_and_catch_are_deduplicated_and_expire, snapshots_without_hand_charge_do_not_acquire_the_new_presentation_path,
        admission_reconnect_and_stale_delivery_do_not_replay_audio, delayed_catches_and_invalid_inputs_are_bounded,
        charge_churn_does_not_evict_simultaneous_catch_identities,
        proximity_matches_contact_eligibility_freshness_and_epoch, proximity_target_switches_and_shooting_share_one_charge_lifetime,
        repeated_hits_and_a_catch_have_distinct_temporary_body_events,
        late_hits_do_not_replay_sound_or_survive_round_cleanup,
        hit_electricity_finishes_when_the_target_dies_or_finishes,
        malformed_actor_aliases_cannot_create_duplicate_native_effects,
        full_room_effects_fit_the_native_budget, adversarial_snapshot_corpus_preserves_native_contracts});
}
}

int main() {
    const auto presentation_result = presentation::run();
    return (run_tests({binary_telemetry_matches_legacy, catch_requires_contiguous_and_eligible_native_frames,
                      infection_uses_independent_contact_and_waits_for_incubation,
                      infection_rear_reach_preserves_forward_and_vertical_limits, contact_breaks_on_clock_gaps_and_preserves_other_pairs_on_epoch_change,
                      shot_charge_and_cooldown, crouch_tap_finishes_before_another_press_is_accepted,
                      authority_fires_and_finishes_a_shot_without_client_completion_messages,
                      crouch_cancels_on_native_transition, grounded_crouch_eligibility_preserves_air_and_impact_exclusions,
                      projectiles_pass_the_low_runner_and_hit_the_next_runner,
                      crouch_survives_sample_gaps_without_extending_its_deadline,
                      crouch_recovery_rejects_early_pulses_and_accepts_a_fresh_press,
                      crouch_cannot_restart_from_held_or_out_of_order_samples,
                      crouch_cancels_when_the_reported_move_or_direction_changes,
                      crouch_rejects_samples_from_other_rounds_epochs_sessions_and_clocks,
                      combat_flags_reject_reserved_bits, contact_history_keeps_recent_frames_inside_the_activity_limit})) | presentation_result;
}