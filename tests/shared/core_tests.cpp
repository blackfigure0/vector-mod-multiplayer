#include "gameplay/infection_stage.hpp"
#include "protocol/protocol.hpp"
#include "gameplay/round.hpp"
#include "../test.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include "protocol/round_snapshot.hpp"
#include <fstream>
#include <set>

using namespace multiplayer;

namespace {

const std::array members{Member{3, "Three", "a", true, true}, Member{1, "One", "a", true, true},
                         Member{2, "Two", "b", false, false}};

void preparation_and_staggered_release() {
    Round round;
    CHECK(round.start(Mode::one_life, "a", members, 10));
    CHECK(round.state().players.size() == 2);
    CHECK(round.state().players.at(1).release_at == 12.);
    CHECK(round.state().players.at(3).release_at == 12.5);
    CHECK(!round.event(1, 0, Event::prepared, 10.1));
    CHECK(round.event(1, 1, Event::prepared, 10.1));
    CHECK(!round.event(1, 1, Event::prepared, 10.2));
    CHECK(round.event(3, 1, Event::prepared, 10.2));
    round.tick(12.);
    CHECK(round.state().phase == Phase::running);
    CHECK(!round.event(3, 1, Event::released, 12.4));
    CHECK(round.event(3, 1, Event::released, 12.5));
    CHECK(!round.event(3, 1, Event::dead, 13., 12.4, .4));
    CHECK(round.event(3, 1, Event::dead, 13., 13., .5));
    CHECK(round.event(1, 1, Event::left, 13.));
    CHECK(round.state().phase == Phase::results);
}

void missing_preparation_cancels() {
    Round round;
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    CHECK(!round.start(Mode::one_life, "a", members, nan));
    CHECK(round.start(Mode::one_life, "a", members, 10));
    round.tick(11.49);
    CHECK(round.state().phase == Phase::countdown);
    round.tick(11.5);
    CHECK(round.state().phase == Phase::cancelled);
    CHECK(round.start(Mode::one_life, "a", members, 12));
    CHECK(round.state().round == 2);
}

void team_collects_only_deaths_before_stop() {
    Round round;
    CHECK(round.start(Mode::team, "a", members, 10));
    CHECK(round.event(1, 1, Event::prepared, 10.1));
    CHECK(round.event(3, 1, Event::prepared, 10.1));
    round.tick(12);
    CHECK(round.event(1, 1, Event::released, 12));
    CHECK(round.event(3, 1, Event::released, 12.5));
    CHECK(round.event(1, 1, Event::dead, 13., 12.99, .99));
    CHECK(round.state().phase == Phase::stopping);
    CHECK(!round.event(3, 1, Event::dead, 13.1, 13.01, .51));
    CHECK(round.event(3, 1, Event::dead, 13.15, 13., .5));
    round.tick(13.15);
    CHECK(round.state().phase == Phase::stopping);
    round.tick(13.151);
    CHECK(round.state().phase == Phase::results);
    CHECK(round.state().outcome == Outcome::defeat);
}

void hunter_delays_release_and_stops_after_a_catch() {
    Round round;
    CHECK(round.start(Mode::hunter, "a", members, 10, 1));
    CHECK(round.state().hunter == 1);
    CHECK(round.state().players.at(1).release_at == 13.5);
    CHECK(round.state().players.at(3).release_at == 12.);
    CHECK(round.event(1, 1, Event::prepared, 10.1));
    CHECK(round.event(3, 1, Event::prepared, 10.1));
    round.tick(12.);
    CHECK(round.event(3, 1, Event::released, 12.));
    CHECK(!round.caught(3, 13.));
    CHECK(round.event(1, 1, Event::released, 13.5));
    CHECK(round.contact(3, 13.6, 13.7));
    CHECK(round.caught(3, 13.8));
    CHECK(round.state().phase == Phase::stopping);
    CHECK(round.state().outcome == Outcome::runners_done);
    CHECK(round.state().players.at(1).life == Life::survived);
    CHECK(round.state().players.at(3).life == Life::caught);
    round.tick(15.3);
    CHECK(round.state().phase == Phase::results);
}

Round infection_round(const RoundStart& plan = {}) {
    const std::array participants{Member{1, "Seed", "level", true, false, true},
                                   Member{2, "Runner One", "level", true, false, true},
                                   Member{3, "Runner Two", "level", true, false, true}};
    Round round;
    CHECK(round.start(Mode::infection, "level", participants, 0., 1, plan));
    for (const auto& member : participants) CHECK(round.event(member.id, 1, Event::prepared, 1.));
    round.tick(2.);
    for (const PlayerId player : {PlayerId{2}, PlayerId{3}}) CHECK(round.event(player, 1, Event::released, 2.));
    CHECK(round.event(1, 1, Event::released, 3.));
    return round;
}

void infection_resolves_finishes_eliminations_departures_and_lost_contact() {
    auto finish = infection_round();
    CHECK(finish.infect(1, 2, 3.1));
    CHECK(finish.event(2, 1, Event::finished, 3.2, 3.2, 1.2));
    CHECK(finish.state().phase == Phase::running);
    CHECK(!finish.event(2, 1, Event::failed, 3.25));
    CHECK(finish.event(3, 1, Event::finished, 3.3, 3.3, 1.3));
    CHECK(finish.state().outcome == Outcome::survivors_win);

    auto loss = infection_round();
    CHECK(loss.event(2, 1, Event::dead, 3.2, 3.2, 1.2));
    CHECK(infection_speed_bonus(loss.state()) == 0.f);
    CHECK(!loss.event(2, 1, Event::failed, 3.25));
    CHECK(loss.event(3, 1, Event::left, 3.3));
    CHECK(loss.state().outcome == Outcome::infected_win);

    auto departure = infection_round();
    CHECK(departure.infect(1, 2, 3.1));
    CHECK(departure.event(1, 1, Event::left, 3.2));
    CHECK(departure.state().phase == Phase::running);
    CHECK(!departure.infect(2, 3, 3.7));
    CHECK(departure.event(2, 1, Event::dead, 3.8, 3.8, 1.8));
    CHECK(departure.state().outcome == Outcome::survivors_win);

    auto failed = infection_round();
    CHECK(failed.event(1, 1, Event::failed, 3.2));
    CHECK(failed.state().outcome == Outcome::interrupted);

    auto extended = infection_round();
    for (const auto& [id, member] : extended.state().players) CHECK(extended.contact(id, 3600., 3600.));
    extended.tick(3600.);
    CHECK(extended.state().phase == Phase::running);
    extended.tick(3602.1);
    CHECK(extended.state().phase == Phase::cancelled && extended.state().outcome == Outcome::interrupted);
}

void infection_enforces_capacity_and_starts_at_normal_speed() {
    std::array<Member, 9> participants;
    for (std::size_t index = 0; index < participants.size(); ++index) {
        participants[index] = {static_cast<PlayerId>(index + 1), "Runner", "level", true, false, true};
    }
    Round round;
    CHECK(!round.start(Mode::infection, "level", participants, 0., 1));
    auto supported = std::span(participants).first(8);
    supported.back().infection = false;
    CHECK(!round.start(Mode::infection, "level", supported, 0., 1));
    supported.back().infection = true;
    CHECK(round.start(Mode::infection, "level", supported, 0., 1));
    CHECK(infection_speed_bonus(round.state()) == 0.f);
    CHECK(round.event(2, 1, Event::left, 1.));
    CHECK(round.state().phase == Phase::cancelled);
}

void infection_schedule_uses_finishes_and_compresses_large_gaps() {
    const std::array finishers{InfectionFinish{4, true, 49.}, InfectionFinish{2, false, 43.},
        InfectionFinish{3, true, 46.}, InfectionFinish{1, false, 40.}};
    const auto stage = infection_next_stage(finishers);
    CHECK(stage.releases.release_at(1, 100.) == 100.);
    CHECK(stage.releases.release_at(2, 100.) == 103.);
    CHECK(stage.releases.release_at(3, 100.) == 105.);
    CHECK(stage.releases.release_at(4, 100.) == 106.);
    const std::array with_fallen{InfectionFinish{1, false, 40.}, InfectionFinish{2, true, 75.},
        InfectionFinish{3, true, 90.}, InfectionFinish{4, true, std::nullopt}};
    const auto next = infection_next_stage(with_fallen);
    CHECK(next.releases.release_at(3, 100.) < next.releases.release_at(4, 100.));
    CHECK(next.releases.release_at(4, 100.) <= 106.);
}

void infection_settles_exit_by_event_time_and_preserves_a_safe_finish() {
    const std::array players{Member{1, "Infected", "a", true, true, true},
        Member{2, "Early", "a", true, true, true}, Member{3, "Late", "a", true, true, true}};
    Round round;
    RoundStart plan;
    plan.infection_seconds = 10.;
    CHECK(round.start(Mode::infection, "a", players, 0., 1, plan));
    for (const auto& player : players) CHECK(round.event(player.id, 1, Event::prepared, 1.));
    round.tick(1.);
    round.tick(3.);
    CHECK(round.event(1, 1, Event::released, 4.));
    CHECK(round.event(2, 1, Event::released, 3.));
    CHECK(round.event(3, 1, Event::released, 3.));
    CHECK(round.event(1, 1, Event::finished, 5., 5., 1.));
    CHECK(round.event(3, 1, Event::finished, 5.15, 5.1, 2.1));
    CHECK(round.event(2, 1, Event::finished, 5.16, 4.96, 1.96));
    round.tick(5.36);
    CHECK(round.state().phase == Phase::results && round.state().outcome == Outcome::pending);
    CHECK(round.state().exit_closed_at == 5.);
    CHECK(!round.state().players.at(2).infectious_at);
    CHECK(round.state().players.at(3).infected_by == 1);
    CHECK(round.state().players.at(3).life == Life::survived);
    CHECK(!round.state().players.at(3).finished_at);
    CHECK(round.state().players.at(2).finished_at == 4.96);
    CHECK(round.start(Mode::infection, "a", players, 6., 1, plan));
    CHECK(!round.state().exit_closed_at);
}

void pursuit_respects_the_nearest_infected_after_overtakes() {
    const std::array players{Member{1, "First", "a", true, true, true}, Member{2, "Second", "a", true, true, true},
        Member{3, "Last", "a", true, true, true}, Member{4, "Leader", "a", true, true, true}};
    RoundStart plan;
    plan.infection_seconds = 300.;
    plan.infected = {1, 2};
    plan.releases.emplace();
    for (const auto& member : players) CHECK(plan.releases->assign(member.id, 0.));
    Round round;
    CHECK(round.start(Mode::infection, "a", players, 1., 0, plan));
    for (const auto& member : players) CHECK(round.event(member.id, 1, Event::prepared, 1.));
    round.tick(2.);
    for (const auto& member : players) CHECK(round.event(member.id, 1, Event::released, 2.));
    const auto speed = [&](PlayerId id) { return infection_run_bonus(round.state(), round.state().players.at(id)); };
    const auto base = infection_speed_bonus(round.state());
    const auto place = [&](double first, double second) {
        round.update_pursuit({{1, first}, {2, second}, {3, 2000.}, {4, 5000.}});
    };
    place(1101., 1100.);
    CHECK(speed(1) == base && speed(2) == base && speed(3) == 0.f);
    place(1100., 950.);
    CHECK(speed(1) == .2f && speed(2) == base);
    place(1100., 949.);
    CHECK(speed(1) == .2f && speed(2) == .2f);
    place(0., 149.);
    CHECK(speed(1) == base && speed(2) == .2f);
    place(0., 151.);
    CHECK(speed(1) == .2f && speed(2) == .2f);
    place(0., 0.);
    CHECK((speed(1) == base) != (speed(2) == base));
    const auto revision = round.state().revision;
    place(0., 0.);
    CHECK(round.state().revision == revision);
    round.update_pursuit({{1, 0.}, {2, -500.}, {4, 5000.}});
    CHECK(speed(1) == base && speed(2) == base);
    CHECK(round.infect(1, 3, 2.));
    round.tick(2.25);
    round.update_pursuit({{1, 0.}, {2, 4900.}, {3, 4850.}, {4, 5000.}});
    CHECK(speed(1) == .2f && 1.f + speed(2) == .9f && 1.f + speed(3) == .9f && speed(4) == .2f);
    const auto decoded = decode_round_snapshot(round_snapshot(round.state(), "test"));
    CHECK(decoded && decoded->players.at(1).run_bonus == static_cast<double>(speed(1))
        && decoded->players.at(2).run_bonus == static_cast<double>(speed(2))
        && decoded->players.at(4).run_bonus == static_cast<double>(speed(4)));
    round.update_recovery(2.3, 450.);
    round.update_pursuit({{1, 3450.}, {2, 3600.}, {3, 4200.}, {4, 5000.}});
    CHECK(speed(1) == 0.f && speed(2) == .2f && speed(3) == 0.f && speed(4) == 0.f);
    round.update_pursuit({{1, 3450.}, {2, 3700.}, {3, 3550.}, {4, 5000.}});
    CHECK(speed(1) == 0.f && speed(2) == .2f && speed(3) == 0.f);
}

void infection_ramps_by_track_progress_until_the_first_confirmed_catch() {
    RoundStart plan;
    plan.infection_track = InfectionTrack{-500., 9500.};
    auto delayed = infection_round(plan);
    const auto delayed_speed = [&](double gap) {
        delayed.update_pursuit({{1, -500.}, {2, gap - 500.}, {3, gap}});
        return infection_run_bonus(delayed.state(), delayed.state().players.at(1));
    };
    CHECK(delayed_speed(1400.) == 0.f && delayed_speed(1549.) == 0.f);
    CHECK(delayed_speed(1550.) == .2f);
    CHECK(delayed_speed(899.) == 0.f && delayed_speed(900.) == .2f);
    auto round = infection_round(plan);
    const auto pace = [&](double x) {
        round.update_pursuit({{1, x}, {2, x + 250.}, {3, x + 500.}});
        return infection_speed_bonus(round.state());
    };
    CHECK(pace(-500.) == 0.f && pace(3000.) == .05f);
    CHECK(pace(2500.) == .05f && pace(6500.) == .1f && pace(9000.) == .1f);
    CHECK(round.infect(1, 2, 3.5));
    round.update_recovery(4., 450.);
    CHECK(pace(9100.) == 0.f);
    round.update_pursuit({{1, 6000.}, {2, 8000.}, {3, 8400.}});
    CHECK(infection_run_bonus(round.state(), round.state().players.at(1)) == .2f);
    CHECK(infection_run_bonus(round.state(), round.state().players.at(2)) == 0.f);
    round.clear();
    const std::array players{Member{1, "Seed", "a", true, true, true},
        Member{2, "A", "a", true, true, true}, Member{3, "B", "a", true, true, true}};
    plan.infected = {1, 2};
    plan.infection_seconds = 60.;
    plan.releases.emplace();
    for (const auto& member : players) CHECK(plan.releases->assign(member.id, 0.));
    CHECK(round.start(Mode::infection, "a", players, 5., 0, plan));
    for (const auto& member : players) CHECK(round.event(member.id, 2, Event::prepared, 6.));
    round.tick(7.);
    for (const auto& member : players) CHECK(round.event(member.id, 2, Event::released, 7.));
    CHECK(infection_speed_bonus(round.state()) == 0.f);
    round.update_pursuit({{1, 2900.}, {2, 3000.}, {3, 3400.}});
    CHECK(infection_speed_bonus(round.state()) == .1f);
    round.update_pursuit({{1, 6500.}, {2, 6000.}, {3, 7000.}});
    CHECK(infection_speed_bonus(round.state()) == .2f);
}

void infection_acceleration_recovery_and_last_map_limit() {
    const std::array players{Member{1, "Seed", "a", true, true, true},
        Member{2, "A", "a", true, true, true}, Member{3, "B", "a", true, true, true},
        Member{4, "C", "a", true, true, true}};
    RoundStart plan;
    plan.infection_seconds = 5.;
    plan.infected = {1};
    plan.releases.emplace();
    for (const auto& member : players) CHECK(plan.releases->assign(member.id, 0.));
    Round round;
    CHECK(round.start(Mode::infection, "a", players, 1., 0, plan));
    for (const auto& member : players) CHECK(round.event(member.id, 1, Event::prepared, 1.));
    round.tick(2.);
    for (const auto& member : players) CHECK(round.event(member.id, 1, Event::released, 2.));
    CHECK(infection_speed_bonus(round.state()) == 0.f);
    auto extended = round;
    for (int second = 3; second <= 32; ++second) {
        for (const auto& member : players) CHECK(extended.contact(member.id, second, second));
        extended.tick(second);
        CHECK(extended.state().phase == Phase::running);
        if (second == 17) CHECK(infection_speed_bonus(extended.state()) == .1f);
    }
    CHECK(infection_speed_bonus(extended.state()) == .2f);
    round.tick(3.);
    CHECK(infection_speed_bonus(round.state()) > 0.f);
    CHECK(round.infect(1, 2, 3.) && round.infect(1, 3, 3.));
    round.tick(3.25);
    CHECK(round.state().players.at(2).infected_by == 1 && !round.state().players.at(3).infectious_at);
    CHECK(1.f + infection_speed_bonus(round.state()) == .9f && !round.infect(1, 3, 3.3));
    CHECK(1.f + infection_run_bonus(round.state(), round.state().players.at(2)) == .9f);
    CHECK(infection_run_bonus(round.state(), round.state().players.at(3)) == .2f);
    round.update_recovery(3.5, 449.);
    CHECK(round.state().recovery_speed == .9f);
    round.update_recovery(3.6, 450.);
    CHECK(infection_run_bonus(round.state(), round.state().players.at(3)) == 0.f);
    CHECK(!round.state().recovery_speed && !round.infect(1, 3, 3.59));
    CHECK(round.infect(1, 3, 3.7));
    round.tick(4.);
    round.update_recovery(7.49, 0.);
    CHECK(round.state().recovery_speed == .9f);
    round.update_recovery(7.5, 0.);
    CHECK(infection_speed_bonus(round.state()) == 0.f && round.state().stage_bonus == 0.f);
    round.tick(187.);
    CHECK(round.state().phase == Phase::results && round.state().stop_at == 187.);
    CHECK(round.state().players.at(4).life == Life::survived);
}

void infection_budget_counts_from_first_release_and_allows_overtime() {
    Round round;
    RoundStart plan;
    plan.infection_seconds = 3.;
    const std::array players{Member{1, "Infected", "a", true, true, true},
        Member{2, "Early", "a", true, true, true}, Member{3, "Late", "a", true, true, true}};
    CHECK(round.start(Mode::infection, "a", players, 10., 1, plan));
    for (const auto& player : players) CHECK(round.event(player.id, 1, Event::prepared, 13.));
    round.tick(13.);
    CHECK(round.state().expires_at == 18.);
    round.tick(15.);
    CHECK(round.event(1, 1, Event::released, 16.));
    CHECK(round.event(2, 1, Event::released, 15.));
    CHECK(round.event(3, 1, Event::released, 15.));
    for (const auto& player : players) CHECK(round.contact(player.id, 18., 18.));
    round.tick(18.25);
    CHECK(round.state().phase == Phase::running && round.state().outcome == Outcome::pending);
    CHECK(round.infect(1, 2, 18.5));
    CHECK(round.event(3, 1, Event::finished, 19., 19., 4.));
    CHECK(round.event(1, 1, Event::finished, 19.1, 19.1, 3.1));
    round.tick(19.2);
    CHECK(round.state().phase == Phase::running);
    round.tick(19.4);
    CHECK(round.state().phase == Phase::results && round.state().outcome == Outcome::survivors_win);
    CHECK(round.state().stop_at == 19.);
    CHECK(round.state().players.at(3).life == Life::finished);
    CHECK(round.state().players.at(2).life == Life::survived);
    CHECK(!round.state().players.at(1).finished_at && !round.state().exit_closed_at);
}

void infection_orders_delayed_finishes_against_confirmed_contact() {
    const std::array players{Member{1, "Infected", "a", true, true, true},
        Member{2, "Last survivor", "a", true, true, true}, Member{3, "Faller", "a", true, true, true}};
    for (const auto finish : {4.65, 4.7, 4.75}) {
        Round round;
        RoundStart plan;
        plan.infection_seconds = 3.;
        CHECK(round.start(Mode::infection, "a", players, 0., 1, plan));
        for (const auto& player : players) CHECK(round.event(player.id, 1, Event::prepared, 1.));
        round.tick(1.);
        round.tick(3.);
        CHECK(round.event(1, 1, Event::released, 4.));
        CHECK(round.event(2, 1, Event::released, 3.));
        CHECK(round.event(3, 1, Event::released, 3.));
        CHECK(round.event(3, 1, Event::dead, 4.2, 4.2, 1.2));
        round.tick(4.46);
        CHECK(round.infect(1, 2, 4.7));
        CHECK(!round.infect(1, 2, 4.71));
        round.tick(4.8);
        CHECK(round.state().phase == Phase::running && !round.state().players.at(2).infectious_at);
        CHECK(round.event(2, 1, Event::finished, 4.82, finish, finish - 3.));
        round.tick(4.96);
        if (finish <= 4.7) {
            const auto& survivor = round.state().players.at(2);
            CHECK(survivor.finished_at == finish && !survivor.infectious_at);
            CHECK(round.state().outcome == Outcome::survivors_win && *round.state().expires_at > finish);
        } else {
            CHECK(round.state().outcome == Outcome::infected_win && round.state().stop_at == 4.7);
        }
    }
}

void infection_credits_both_roles_when_they_finish_at_the_stage_cutoff() {
    const std::array players{Member{1, "Infected", "a", true, true, true},
        Member{2, "Faller", "a", true, true, true}, Member{3, "Survivor", "a", true, true, true}};
    Round round;
    RoundStart plan;
    plan.infection_seconds = 30.;
    CHECK(round.start(Mode::infection, "a", players, 0., 1, plan));
    for (const auto& player : players) CHECK(round.event(player.id, 1, Event::prepared, 1.));
    round.tick(1.);
    round.tick(3.);
    CHECK(round.event(1, 1, Event::released, 4.));
    CHECK(round.event(2, 1, Event::released, 3.));
    CHECK(round.event(3, 1, Event::released, 3.));
    CHECK(round.event(2, 1, Event::dead, 4.25, 4.25, 1.25));
    CHECK(round.event(1, 1, Event::finished, 4.5, 4.5, .5));
    CHECK(round.event(3, 1, Event::finished, 4.6, 4.5, 1.5));
    round.tick(4.75);
    CHECK(round.state().phase == Phase::results && round.state().outcome == Outcome::survivors_win);
    CHECK(round.state().stop_at == 4.5 && round.state().exit_closed_at == 4.5);
    CHECK(round.state().players.at(1).finished_at == 4.5);
    CHECK(round.state().players.at(3).finished_at == 4.5 && !round.state().players.at(3).infectious_at);
}

std::string unhex(std::string_view text) {
    std::string bytes;
    for (std::size_t i = 0; i < text.size(); i += 2) {
        bytes.push_back(static_cast<char>(std::stoi(std::string(text.substr(i, 2)), nullptr, 16)));
    }
    return bytes;
}

std::string bytes(const Digest& hash) {
    return {reinterpret_cast<const char*>(hash.data()), hash.size()};
}

void legacy_pose_round_trip() {
    const auto data = unhex("564d5032020003000000040000000000000000000c40"
                            "d9f7ccefe2f1a5455fcc134b3b4185c23b8d4cb27d62a4eee2bc90fa5644bb20"
                            "0000c842000000c002000000803f0000803f000080bf00000000003e00c0");
    const auto pose = decode_pose(data);
    CHECK(pose && pose->player == 2 && pose->epoch == 3 && pose->sequence == 4);
    CHECK(pose->stamp == 3.5 && pose->anchor == Point{100, -2});
    CHECK(pose->vertices == std::vector<Point>{{101, -1}, {99, -2}});
    CHECK(pose->depths == std::vector<float>{1.5f, -2.f});
    CHECK(encode_pose(*pose) == data);
    CHECK(!decode_pose(std::string_view(data).substr(0, data.size() - 1)));
    CHECK(bytes(digest("downtown_story_01.xml|player")) == unhex("d9f7ccefe2f1a5455fcc134b3b4185c2"));
    const auto mesh = Json::parse(R"({"count":2,"triangles":[[0,1,1]],"capsules":[[0,1,2.5,0,-1]],"node_names":["NPivot","NChest"]})");
    const auto canonical = normalize_mesh(mesh);
    CHECK(canonical && digest(control(*canonical)) == pose->mesh);
}

void wire_rejects_bad_inputs() {
    CHECK(!read_control(R"(J{"v":1,"v":2})"));
    CHECK(!read_control("J[]"));
    CHECK(!read_control("J" + std::string(40, '[') + std::string(40, ']')));
    CHECK(!read_control("{\"type\":\"hello\"}"));
    CHECK(read_control("J{\"type\":\"hello\"}"));
    CHECK(!integer(Json(true), 20) && !integer(Json(-1), 20) && !integer(Json(100), 20));
    CHECK(!normalize_mesh(Json::parse(R"({"count":1,"triangles":[[0,0,1]],"capsules":[]})")));
    CHECK(nickname("  Runner  ") == "Runner");
    CHECK(!nickname("A\x01") && !nickname(std::string(25, 'a')));
    CHECK(valid_appearance(119) && !valid_appearance(128) && !valid_appearance(24));
    CHECK(blocked_level("Downtown_Hunter.XML|PLAYER"));
    CHECK(blocked_level("a.xml|HUNTER"));
    CHECK(!blocked_level("downtown_story_01.xml|player"));
}

void appearance_codes_preserve_the_wire_contract() {
    constexpr std::array<unsigned, 57> canonical_codes{
        0, 1, 2, 3, 4, 7, 8, 11, 12, 15, 16, 18, 19, 20, 23,
        32, 34, 35, 36, 39, 40, 43, 44, 47, 48, 50, 51, 52, 55,
        64, 66, 67, 68, 71, 72, 75, 76, 79, 80, 82, 83, 84, 87,
        96, 98, 99, 100, 103, 104, 107, 108, 111, 112, 114, 115, 116, 119
    };
    for (unsigned code = 0; code <= 255; ++code) {
        CHECK(valid_appearance(code) == (std::ranges::find(canonical_codes, code) != canonical_codes.end()));
    }
    CHECK(!valid_appearance(256));
    CHECK(!valid_appearance(std::numeric_limits<unsigned>::max()));
}

void hunter_level_identifiers_are_case_insensitive() {
    for (const auto level : {"HUNTER", "downtown_hunter.xml", "Downtown_Hunter.XML|PLAYER", "a.xml|HUNTER"}) {
        CHECK(blocked_level(level));
    }
    for (const auto level : {"", "a.xml", "a.xml|player", "a.xml|hunter_extra", "a.xml|", "a.xml|player|hunter"}) {
        CHECK(!blocked_level(level));
    }
}

}

namespace snapshots {
using namespace multiplayer;

namespace {

std::string capture_path;

void authoritative_results_keep_the_role_until_the_scene_changes() {
    for (const auto mode : {Mode::hunter, Mode::infection}) {
        RoundState round;
        round.mode = mode;
        round.phase = Phase::results;
        round.round = 1;
        round.hunter = 1;
        round.players[1].life = Life::survived;
        round.players[2].life = Life::finished;
        if (mode == Mode::infection) round.players[1].infectious_at = 3.;
        auto snapshot = decode_round_snapshot(round_snapshot(round, "test"));
        CHECK(snapshot && snapshot->presentation_role(1) == RoundRole::runner);
        snapshot->simulation_required = true;
        for (const auto phase : {Phase::running, Phase::stopping, Phase::results}) {
            snapshot->phase = phase;
            CHECK(snapshot->presentation_role(1) == (mode == Mode::hunter ? RoundRole::hunter : RoundRole::infected));
            CHECK(snapshot->presentation_role(2) == RoundRole::runner);
        }
        snapshot->phase = Phase::idle;
        CHECK(snapshot->presentation_role(1) == RoundRole::runner);
    }
}

void infection_round_snapshot_carries_the_exit_timestamp_when_closed() {
    RoundState round;
    round.mode = Mode::infection;
    round.phase = Phase::stopping;
    round.round = 2;
    round.level = "downtown_story_01.xml|player";
    round.start_at = 5.;
    const auto old = decode_round_snapshot(round_snapshot(round, "test"));
    CHECK(old && old->infection && !old->infection->exit_closed_at);

    round.exit_closed_at = 15.;
    const auto current = decode_round_snapshot(round_snapshot(round, "test"));
    CHECK(current && current->infection && current->infection->exit_closed_at == 15.);
}

void all_level_indices_preserve_keys_and_route_boundaries() {
    constexpr std::array chapters{"DOWNTOWN", "CONSTRUCTION", "TECHPARK"};
    static_assert(level_count == 60);
    for (std::size_t index = 0; index < level_count; ++index) {
        const auto chapter = index / 20;
        const auto number = index % 20;
        const bool story = number < 11;
        const auto ordinal = story ? number + 1 : number - 10;
        const auto legacy = std::string(chapters[chapter]) + (story ? "_STORY_" : "_BONUS_")
            + (ordinal < 10 ? "0" : "") + std::to_string(ordinal);
        const auto* level = level_descriptor(index);
        CHECK(level && level->wire_index == index && level->name == legacy && levels()[index] == legacy);
        CHECK(static_cast<std::size_t>(level->chapter) == chapter + 1 && level->ordinal == ordinal);
        CHECK(level->kind == (story ? TrackKind::story : TrackKind::bonus));
        CHECK(level_index(legacy) == index);
        auto native_key = legacy;
        std::ranges::transform(native_key, native_key.begin(), [](char letter) {
            return letter >= 'A' && letter <= 'Z' ? static_cast<char>(letter + 'a' - 'A') : letter;
        });
        native_key += ".xml|player";
        CHECK(level_key(index) == native_key && level_index(native_key) == index);
        CHECK(ordered_route(index, Route::single) == std::vector{index});
        std::vector<std::size_t> location, game;
        if (story) {
            for (auto next = index; next < 20 * chapter + 11; ++next) location.push_back(next);
            for (auto next = index; next < level_count; ++next) {
                if (next % 20 < 11) game.push_back(next);
            }
        }
        CHECK(ordered_route(index, Route::location) == location);
        CHECK(ordered_route(index, Route::game) == game);
        CHECK(matchmaking_map(index) == (chapter < 2));
        const auto playlist = matchmaking_playlist(index);
        if (chapter == 2) {
            CHECK(playlist.empty());
            CHECK(infection_playlist(index, true).empty());
            const auto custom = infection_playlist(index);
            CHECK(!custom.empty() && custom.front() == index);
            continue;
        }
        const auto chase = infection_playlist(index, true);
        CHECK(chase.size() == 40);
        for (std::size_t step = 0; step < chase.size(); ++step) {
            CHECK(chase[step] == (index + step) % 40);
        }
        CHECK(playlist.size() == 40 && playlist.front() == index);
        CHECK(std::set(playlist.begin(), playlist.end()).size() == 40);
        CHECK(std::ranges::all_of(playlist, [](auto map) { return map < 40; }));
    }
    CHECK(!level_descriptor(level_count) && !matchmaking_map(level_count));
    CHECK(ordered_route(level_count, Route::single).empty());
    CHECK(!level_index("TECHPARK_BONUS_10"));
}

void legacy_captures_retain_common_and_mode_specific_state() {
    std::ifstream captures(capture_path);
    CHECK(captures);
    std::set<Mode> modes;
    std::set<Phase> phases;
    std::set<MatchPhase> match_phases;
    bool caught = false, shot = false, converted = false, series = false;
    unsigned count = 0;
    for (std::string line; std::getline(captures, line); ++count) {
        const auto capture = Json::parse(line);
        const auto message = read_control(control(capture.at("packet")));
        CHECK(message && message->at("type") == "one_life");
        const auto& state = message->at("state");
        const auto snapshot = decode_round_snapshot(state);
        CHECK(snapshot);
        const auto& round = *snapshot;
        modes.insert(round.mode);
        phases.insert(round.phase);
        CHECK(state.at("mode").get<std::string_view>() == name(round.mode));
        CHECK(state.at("phase").get<std::string_view>() == name(round.phase));
        CHECK(round.selected_mode && state.at("selected_mode").get<std::string_view>() == name(*round.selected_mode));
        CHECK(state.at("round") == round.round && state.at("revision") == round.revision);
        CHECK(state.at("level").is_null() ? round.level.empty() : state.at("level") == round.level);
        CHECK(round.start_at && state.at("start_at") == *round.start_at);
        CHECK(round.players.size() == state.at("players").size());
        for (const auto& [id, member] : round.players) {
            const auto& wire = state.at("players").at(std::to_string(id));
            CHECK(wire.at("state").get<std::string_view>() == name(member.life) && wire.at("nickname") == member.nickname);
            CHECK(wire.at("prepared") == member.prepared && member.release_at && wire.at("release_at") == *member.release_at);
            CHECK(wire.at("elapsed").is_null() ? !member.elapsed : member.elapsed && wire.at("elapsed") == *member.elapsed);
            if (member.life == Life::caught) {
                CHECK(round.hunter && member.catch_command && *member.catch_command == id && member.caught_at);
                caught = true;
            }
            if (wire.contains("infected_by")) {
                CHECK(round.infection && member.infected() && member.infectious_at);
                CHECK(wire.at("infected_by") == std::to_string(member.infected_by));
                converted = true;
            }
        }
        CHECK(round.hunter.has_value() == (round.mode == Mode::hunter));
        CHECK(round.infection.has_value() == (round.mode == Mode::infection));
        if (round.hunter) {
            CHECK(round.hunter->hunter && round.session && round.hunter->hand_charge && round.hunter->abilities);
            const auto& shots = round.hunter->abilities->shots;
            CHECK(shots.size() == state.at("abilities").at("shots").size());
            shot |= !shots.empty();
        }
        if (round.match) {
            match_phases.insert(round.match->phase);
            const auto& match = state.at("match");
            CHECK(match.at("mode").get<std::string_view>() == name(round.match->mode));
            CHECK(match.at("phase") == match_phase_names.at(static_cast<std::size_t>(round.match->phase)));
            CHECK(match.at("index") == round.match->index && match.at("total") == round.match->total);
            CHECK(match.at("players").size() == round.match->players.size());
            series |= round.match->series;
        }
    }
    CHECK(count == 41 && modes == std::set{Mode::free_roam, Mode::one_life, Mode::team, Mode::hunter, Mode::infection});
    CHECK(phases == std::set{Phase::idle, Phase::countdown, Phase::running, Phase::stopping, Phase::results});
    CHECK(match_phases == std::set{MatchPhase::loading, MatchPhase::playing, MatchPhase::between, MatchPhase::results});
    CHECK(caught && shot && converted && series);
}

void snapshot_validation_keeps_compatible_optional_fields() {
    auto state = Json::parse(R"({"mode":"hunter","phase":"running","round":3,"revision":7,
        "level":"downtown_story_01.xml|player","start_at":14,"players":{"2":{"state":"running","prepared":true,
        "release_at":15.5},"3":{"state":"caught","command":3,"caught_at":16}},"hunter":"2","session":"test",
        "future_extension":{"extra":true},"previous_results":{"phase":"results"}})");
    const auto legacy = decode_round_snapshot(state);
    CHECK(legacy && legacy->hunter && !legacy->hunter->hand_charge && !legacy->hunter->abilities);
    CHECK(legacy->participant(3)->life == Life::caught && legacy->participant(3)->catch_command == 3);
    for (const auto field : {"mode", "phase", "round", "revision", "players", "level", "start_at"}) {
        auto incomplete = state;
        incomplete.erase(field);
        CHECK(!decode_round_snapshot(incomplete));
    }
    for (const auto field : {"mode", "phase"}) {
        auto unsupported = state;
        unsupported[field] = "future";
        CHECK(!decode_round_snapshot(unsupported));
    }
    auto bad_life = state;
    bad_life["players"]["2"].erase("state");
    CHECK(!decode_round_snapshot(bad_life));
    state["abilities"] = Json::array();
    state["hand_charge"] = {{"target", 2}, {"serial", "invalid"}, {"started_at", 14}};
    const auto incomplete_abilities = decode_round_snapshot(state);
    CHECK(incomplete_abilities && !incomplete_abilities->hunter->abilities && !incomplete_abilities->hunter->hand_charge);
    state["phase"] = "preparing";
    CHECK(decode_round_snapshot(state)->phase == Phase::preparing);
    state["phase"] = "cancelled";
    state["match"] = {{"phase", "cancelled"}, {"players", Json::object()}};
    const auto cancelled = decode_round_snapshot(state);
    CHECK(cancelled && cancelled->phase == Phase::cancelled && cancelled->match->phase == MatchPhase::cancelled);
}

void mode_ids_and_eligibility_are_stable() {
    static_assert(protocol_version == 34);
    CHECK(mode_from_name("free_roam") == Mode::free_roam && !online_match_mode("free_roam"));
    CHECK(online_match_mode("one_life") == Mode::one_life && online_match_mode("team") == Mode::team);
    CHECK(online_match_mode("hunter") == Mode::hunter);
    CHECK(online_match_mode("infection") == Mode::infection);
    CHECK(mode_descriptor(Mode::infection)->single_map && mode_descriptor(Mode::infection)->client_support);
    CHECK(mode_descriptor(Mode::team)->supports_lobby() && !queue_roster_size(Mode::team, 2));
    CHECK(!mode_descriptor(Mode::versus)->supports_lobby() && queue_roster_size(Mode::versus, 2));
    CHECK(!queue_roster_size(Mode::versus, 1) && !queue_roster_size(Mode::versus, 3));
    for (const auto mode : {Mode::one_life, Mode::hunter, Mode::infection}) {
        const unsigned minimum = mode == Mode::infection ? 4 : 3;
        const unsigned maximum = mode == Mode::infection ? 6 : 4;
        for (unsigned count = 1; count <= 9; ++count)
            CHECK(queue_roster_size(mode, count) == (minimum <= count && count <= maximum));
        CHECK(mode_descriptor(mode)->minimum_players == 2);
    }
    CHECK(!mode_from_name("unsupported") && !mode_descriptor(static_cast<Mode>(99)));
    CHECK(mode_descriptor(Mode::team)->minimum_round_players == 1);
    CHECK(mode_descriptor(Mode::infection)->minimum_round_players == 2);
}

}

int run(int argc, char** argv) {
    if (argc != 2) return 2;
    capture_path = argv[1];
    return run_tests({all_level_indices_preserve_keys_and_route_boundaries, legacy_captures_retain_common_and_mode_specific_state,
                      authoritative_results_keep_the_role_until_the_scene_changes,
                      infection_round_snapshot_carries_the_exit_timestamp_when_closed,
                      snapshot_validation_keeps_compatible_optional_fields, mode_ids_and_eligibility_are_stable});
}
}

int main(int argc, char** argv) {
    const auto snapshots_result = snapshots::run(argc, argv);
    return (run_tests({preparation_and_staggered_release, missing_preparation_cancels,
                      team_collects_only_deaths_before_stop, hunter_delays_release_and_stops_after_a_catch,
                      infection_resolves_finishes_eliminations_departures_and_lost_contact,
                      infection_enforces_capacity_and_starts_at_normal_speed,
                      infection_schedule_uses_finishes_and_compresses_large_gaps,
                      infection_settles_exit_by_event_time_and_preserves_a_safe_finish,
                      infection_ramps_by_track_progress_until_the_first_confirmed_catch,
                      pursuit_respects_the_nearest_infected_after_overtakes, infection_acceleration_recovery_and_last_map_limit,
                      infection_budget_counts_from_first_release_and_allows_overtime,
                      infection_orders_delayed_finishes_against_confirmed_contact,
                      infection_credits_both_roles_when_they_finish_at_the_stage_cutoff,
                      legacy_pose_round_trip, wire_rejects_bad_inputs,
                      appearance_codes_preserve_the_wire_contract, hunter_level_identifiers_are_case_insensitive})) | snapshots_result;
}