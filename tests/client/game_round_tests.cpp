#include "gameplay/game_round.hpp"
#include "../round_snapshot_fixture.hpp"

#include <algorithm>
#include "ui/menu/location_selection.hpp"
#include "../test.hpp"

using namespace multiplayer;

namespace {

class Host {
public:
    Host() {
        api.context = this;
        api.abi_version = VMOD_ABI_VERSION;
        api.size = sizeof(api);
        api.capabilities = VMOD_CAP_TRICK_ACCESS | VMOD_CAP_TUTORIAL_SUPPRESSION | VMOD_CAP_HUNTER_INDICATOR;
        api.set_trick_access = [](void* entry, uint32_t enabled) -> vmod_status {
            auto& host = *static_cast<Host*>(entry);
            ++host.trick_requests;
            if (host.trick_status != VMOD_OK) return host.trick_status;
            host.tricks_available = enabled != 0;
            return VMOD_OK;
        };
        api.set_tutorial_suppression = [](void* entry, uint32_t enabled) -> vmod_status {
            auto& self = *static_cast<Host*>(entry);
            ++self.tutorial_requests;
            if (self.tutorial_status != VMOD_OK) return self.tutorial_status;
            self.suppressed = enabled != 0;
            return VMOD_OK;
        };
        api.set_hunter_indicator_hidden = [](void* entry, uint32_t hidden) -> vmod_status {
            auto& host = *static_cast<Host*>(entry);
            ++host.indicator_requests;
            if (host.indicator_status != VMOD_OK) return host.indicator_status;
            host.indicator_hidden = hidden != 0;
            return VMOD_OK;
        };
        api.set_scene_control = [](void* entry, uint64_t, uint32_t flags) -> vmod_status {
            auto& self = *static_cast<Host*>(entry);
            if (self.reject_hold && (flags & VMOD_SCENE_HOLD)) return VMOD_NOT_FOUND;
            self.flags = flags;
            return VMOD_OK;
        };
        api.request_scene = [](void* entry, uint64_t, uint32_t kind, vmod_string level, vmod_token* token) -> vmod_status {
            auto& self = *static_cast<Host*>(entry);
            if (self.require_suppression) CHECK(self.suppressed);
            if (self.request_status != VMOD_OK) return self.request_status;
            self.kind = kind;
            self.result = VMOD_SCENE_PENDING;
            if (level.size) self.level.assign(level.data, level.size);
            *token = ++self.commands;
            return VMOD_OK;
        };
        api.poll_scene = [](void* entry, vmod_token, uint32_t* result) -> vmod_status {
            *result = static_cast<Host*>(entry)->result;
            return VMOD_OK;
        };
        api.scene_actor_action = [](void* entry, uint64_t, uint32_t action) -> vmod_status {
            auto& host = *static_cast<Host*>(entry);
            host.actions.push_back(action);
            if (action == VMOD_ACTOR_PREPARE_INFECTED_MODELS) return host.prepare_status;
            if (action == VMOD_ACTOR_INFECTED_OUTFIT) return host.outfit_status;
            return action == VMOD_ACTOR_CAUGHT ? host.catch_status : VMOD_OK;
        };
        api.set_local_run_speed = [](void* entry, uint64_t generation, float multiplier) -> vmod_status {
            auto& self = *static_cast<Host*>(entry);
            CHECK(generation == (multiplier == 1.f ? 0u : 1u));
            if (self.speed_status != VMOD_OK) return self.speed_status;
            self.speed = multiplier;
            return VMOD_OK;
        };
        api.sample_input = [](void* entry, const vmod_input_request*, vmod_input_sample* sample) -> vmod_status {
            const auto& host = *static_cast<Host*>(entry);
            *sample = {};
            sample->focused = true;
            if (host.escape) sample->keyboard[0] = 1u << 27;
            return VMOD_OK;
        };
    }
    vmod_api api{};
    uint32_t flags{}, kind{}, result{};
    unsigned commands{};
    std::string level;
    std::vector<unsigned> actions;
    vmod_status tutorial_status = VMOD_OK;
    vmod_status indicator_status = VMOD_OK;
    vmod_status request_status = VMOD_OK;
    vmod_status catch_status = VMOD_OK;
    vmod_status speed_status = VMOD_OK;
    vmod_status prepare_status = VMOD_OK;
    vmod_status outfit_status = VMOD_OK;
    unsigned tutorial_requests{};
    unsigned indicator_requests{};
    bool indicator_hidden{};
    bool suppressed{};
    bool tricks_available{};
    unsigned trick_requests{};
    vmod_status trick_status = VMOD_OK;
    bool require_suppression{};
    bool escape{};
    bool reject_hold{};
    float speed = 1.f;
};

constexpr auto key = "downtown_story_01.xml|player";

Json stage(std::string_view phase, std::string_view member_state = "waiting", bool prepared = false) {
    return {{"round", 1}, {"mode", "one_life"}, {"phase", phase}, {"level", key},
            {"players", {{"2", {{"release_at", 12.}, {"state", member_state}, {"prepared", prepared}}}}}};
}


void authoritative_rounds_restart_finished_scenes_and_wait_for_the_new_generation() {
    Host host;
    GameRound round(host.api);
    vmod_scene_frame frame{}; frame.generation = 1; frame.state = VMOD_SCENE_PLAYING;
    const auto countdown = round_fixture(stage("countdown"));
    round.external_simulation(true, 0);
    round.tick(frame, key, countdown, 2, 10, 10);
    CHECK(host.commands == 1 && round.external_requested_generation() == 0);
    host.result = VMOD_SCENE_READY;
    round.tick(frame, key, countdown, 2, 10.1, 10.1);
    CHECK(round.external_requested_generation() == 1 && round.take_events().empty());
    round.external_simulation(true, 1);
    round.tick(frame, key, countdown, 2, 10.2, 10.2);
    CHECK(round.take_events().size() == 1);
    round.tick(frame, key, round_fixture(stage("running", "running", true)), 2, 12, 12);
    round.take_events();
    frame.state = VMOD_SCENE_FINISHED;
    round.tick(frame, key, round_fixture(stage("running", "running", true)), 2, 15, 15);
    round.take_events();
    auto next = stage("preparing"); next["round"] = 2;
    round.external_simulation(true, 0);
    round.tick(frame, key, round_fixture(next), 2, 16, 16);
    CHECK(host.commands == 2 && host.kind == VMOD_SCENE_RESTART && round.external_requested_generation() == 0);
    frame.state = VMOD_SCENE_PLAYING; frame.generation = 2; host.result = VMOD_SCENE_READY;
    round.tick(frame, key, round_fixture(next), 2, 16.1, 16.1);
    CHECK(round.external_requested_generation() == 2 && round.take_events().empty());
    round.external_simulation(true, 2);
    round.tick(frame, key, round_fixture(next), 2, 16.2, 16.2);
    const auto events = round.take_events();
    CHECK(events.size() == 1 && events[0]["kind"] == "prepared" && events[0]["round"] == 2);
    round.load({{"sequence", 1}, {"level", key}}, 17);
    CHECK(round.external_requested_generation() == 0);
}

void trick_access_retries_failed_changes_and_releases_on_reset() {
    Host host;
    GameRound round(host.api);
    CHECK(round.set_trick_access(true) && host.tricks_available && host.trick_requests == 1);
    CHECK(round.set_trick_access(true) && host.trick_requests == 1);
    host.trick_status = VMOD_START_FAILED;
    round.reset();
    CHECK(host.tricks_available && host.trick_requests == 2);
    host.trick_status = VMOD_OK;
    round.release_match_presentation();
    CHECK(!host.tricks_available && host.trick_requests == 3);
    host.trick_status = VMOD_DUPLICATE;
    CHECK(!round.set_trick_access(true) && !host.tricks_available);
    host.trick_status = VMOD_OK;
    CHECK(round.set_trick_access(true) && host.tricks_available);
    round.reset();
    CHECK(!host.tricks_available);
    host.api.capabilities &= ~VMOD_CAP_TRICK_ACCESS;
    CHECK(!round.set_trick_access(true));
}

void finish_round(bool reject_hold) {
    Host host;
    GameRound round(host.api);
    vmod_scene_frame frame{};
    frame.generation = 1;
    frame.state = VMOD_SCENE_PLAYING;
    auto mode = stage("countdown");
    round.tick(frame, key, round_fixture(mode), 2, 10, 10);
    CHECK(host.commands == 1 && host.kind == VMOD_SCENE_RESTART && round.restarting());
    round.tick(frame, key, round_fixture(mode), 2, 10.1, 10.1);
    CHECK(round.take_events().empty() && host.commands == 1);
    host.result = VMOD_SCENE_READY;
    round.tick(frame, key, round_fixture(mode), 2, 10.2, 10.2);
    CHECK(round.take_events().at(0).at("kind") == "prepared");
    mode = stage("countdown", "waiting", true);
    round.tick(frame, key, round_fixture(mode), 2, 11.9, 11.9);
    CHECK(round.take_events().empty());
    mode["phase"] = "running";
    round.tick(frame, key, round_fixture(mode), 2, 12, 12);
    CHECK(round.take_events().at(0).at("kind") == "released" && round.running());
    CHECK(host.flags == VMOD_SCENE_LOCK_RESTART);
    frame.state = VMOD_SCENE_FINISHED;
    frame.elapsed_ticks = 90;
    round.tick(frame, key, round_fixture(mode), 2, 13.5, 13.5);
    auto events = round.take_events();
    CHECK(events.at(0).at("kind") == "finished" && events.at(0).at("elapsed") == 1.5);
    round.tick(frame, key, round_fixture(mode), 2, 13.6, 13.6);
    CHECK(round.take_events().empty());
    mode["phase"] = "results";
    mode["match"] = {{"phase", "between"}, {"players", {{"2", {{"connected", true}}}}}};
    host.reject_hold = reject_hold;
    round.tick(frame, key, round_fixture(mode), 2, 15, 15);
    if (reject_hold) {
        CHECK(round.take_events().at(0).at("kind") == "failed");
        round.tick(frame, key, round_fixture(mode), 2, 15.1, 15.1);
        CHECK(round.take_events().empty());
        return;
    }
    CHECK(round.take_events().at(0).at("kind") == "presented");
    CHECK(round.spectating(15) && host.flags == (VMOD_SCENE_LOCK_RESTART | VMOD_SCENE_HOLD));
    round.reset();
    CHECK(host.flags == 0);
}

void completed_match_returns_to_menu_from_every_terminal_scene() {
    for (const auto scene : {VMOD_SCENE_PLAYING, VMOD_SCENE_PAUSED, VMOD_SCENE_DEAD, VMOD_SCENE_FINISHED}) {
        Host host;
        GameRound round(host.api);
        vmod_scene_frame frame{};
        frame.generation = 1;
        frame.state = scene;
        auto mode = stage("results");
        mode["match"] = {{"phase", "results"}, {"mode", "team"}, {"players", {{"2", {{"connected", true}}}}}};
        round.tick(frame, key, round_fixture(mode), 2, 10, 10);
        round.tick(frame, key, round_fixture(mode), 2, 11.2, 11.2);
        CHECK(host.commands == 0);
        round.tick(frame, key, round_fixture(mode), 2, 11.3, 11.3);
        CHECK(host.commands == 1 && host.kind == VMOD_SCENE_RETURN);
        round.tick(frame, key, round_fixture(mode), 2, 15.2, 15.2);
        CHECK(host.commands == 1);
        host.result = VMOD_SCENE_READY;
        frame.state = VMOD_SCENE_MENU;
        round.reset();
        CHECK(host.flags == 0 && !host.suppressed);
        round.tick(frame, {}, {}, 2, 16, 16);
        CHECK(host.commands == 1);
    }
}

void repeated_map_round_presents_then_loads_without_returning_to_the_menu() {
    for (const auto life : {"dead", "finished"}) {
        Host host;
        GameRound round(host.api);
        vmod_scene_frame frame{};
        frame.generation = 1;
        frame.state = life == std::string_view("dead") ? VMOD_SCENE_DEAD : VMOD_SCENE_FINISHED;
        auto mode = stage("results", life);
        mode["match"] = {{"phase", "between"}, {"series", true}, {"index", 3}, {"total", 1},
            {"ends_at", 310.}, {"players", {{"2", {{"connected", true}}}}}};
        round.tick(frame, key, round_fixture(mode), 2, 20., 20.);
        round.tick(frame, key, round_fixture(mode), 2, 21.2, 21.2);
        CHECK(host.commands == 0 && round.scene_held());
        CHECK(round.take_events().at(0).at("kind") == "presented");
        round.load({{"sequence", 2}, {"level", "DOWNTOWN_STORY_01"}}, 22.);
        mode["match"]["phase"] = "loading";
        round.tick(frame, key, round_fixture(mode), 2, 22.1, 22.1);
        CHECK(host.commands == 1 && host.kind == VMOD_SCENE_LOAD);
        host.result = VMOD_SCENE_READY;
        frame.generation = 2;
        frame.state = VMOD_SCENE_PLAYING;
        round.tick(frame, key, round_fixture(mode), 2, 22.2, 22.2);
        const auto loaded = round.take_events();
        CHECK(loaded.size() == 1 && loaded[0].at("type") == "level_loaded" && loaded[0].at("error") == "");
        mode = stage("countdown");
        mode["round"] = 2;
        mode["players"]["2"]["release_at"] = 25.;
        mode["match"] = {{"phase", "playing"}, {"series", true}, {"index", 4}, {"total", 1},
            {"players", {{"2", {{"connected", true}}}}}};
        round.tick(frame, key, round_fixture(mode), 2, 23., 23.);
        CHECK(host.kind == VMOD_SCENE_RESTART && host.commands == 2);
        host.result = VMOD_SCENE_READY;
        round.tick(frame, key, round_fixture(mode), 2, 23.1, 23.1);
        CHECK(round.take_events().at(0).at("kind") == "prepared");
        mode["players"]["2"]["prepared"] = true;
        mode["phase"] = "running";
        round.tick(frame, key, round_fixture(mode), 2, 25., 25.);
        CHECK(round.take_events().at(0).at("kind") == "released" && round.running());
    }
}

void queued_results_return_does_not_hold_the_scene_again() {
    Host host;
    GameRound round(host.api);
    vmod_scene_frame frame{};
    frame.generation = 1;
    frame.state = VMOD_SCENE_PLAYING;
    auto mode = stage("results");
    mode["match"] = {{"phase", "results"}, {"players", {{"2", Json::object()}}}};
    const auto results = round_fixture(mode);
    round.tick(frame, key, results, 2, 10., 10.);
    round.tick(frame, key, results, 2, 11.3, 11.3);
    CHECK(host.commands == 1 && host.kind == VMOD_SCENE_RETURN);
    host.flags = 0;
    round.tick(frame, key, results, 2, 11.5, 11.5);
    CHECK(host.commands == 1 && host.flags == 0);

    frame.state = VMOD_SCENE_MENU;
    round.tick(frame, {}, results, 2, 12., 12.);
    frame.state = VMOD_SCENE_PLAYING;
    ++frame.generation;
    host.result = VMOD_SCENE_EXPIRED;
    round.tick(frame, key, results, 2, 13., 13.);
    round.tick(frame, key, results, 2, 14., 14.);
    CHECK(host.commands == 1 && host.flags == 0);
}

void authoritative_hunter_catch_survives_a_temporarily_unavailable_native_actor() {
    Host host;
    GameRound round(host.api);
    vmod_scene_frame frame{};
    frame.generation = 1;
    frame.state = VMOD_SCENE_PLAYING;
    auto mode = stage("countdown");
    mode["mode"] = "hunter";
    mode["hunter"] = "1";
    mode["session"] = "hunt";
    round.tick(frame, key, round_fixture(mode), 2, 10., 10.);
    host.result = VMOD_SCENE_READY;
    round.tick(frame, key, round_fixture(mode), 2, 10.1, 10.1);
    round.take_events();
    mode["phase"] = "running";
    mode["players"]["2"]["prepared"] = true;
    round.tick(frame, key, round_fixture(mode), 2, 12., 12.);
    round.take_events();

    mode["phase"] = "results";
    mode["match"] = {{"phase", "results"}, {"players", {{"2", Json::object()}}}};
    mode["players"]["2"]["state"] = "caught";
    mode["players"]["2"]["command"] = 2;
    const auto caught = round_fixture(mode);
    host.catch_status = VMOD_NOT_FOUND;
    round.tick(frame, key, caught, 2, 13., 13.);
    CHECK(host.actions.back() == VMOD_ACTOR_CAUGHT && round.take_events().empty());
    round.tick(frame, key, caught, 2, 14.3, 14.3);
    CHECK(host.commands == 1 && round.take_events().empty());
    host.catch_status = VMOD_OK;
    round.tick(frame, key, caught, 2, 14.5, 14.5);
    const auto events = round.take_events();
    CHECK(events.size() == 1 && events[0].at("type") == "hunter_ack" && events[0].at("round") == 1
          && events[0].at("session") == "hunt" && events[0].at("command") == 2);
    round.tick(frame, key, caught, 2, 15., 15.);
    CHECK(host.commands == 1 && round.take_events().empty());
    round.tick(frame, key, caught, 2, 15.4, 15.4);
    CHECK(host.commands == 2 && host.kind == VMOD_SCENE_RETURN);
    CHECK(std::ranges::count(host.actions, VMOD_ACTOR_CAUGHT) == 3 && round.take_events().empty());
}

void infection_acknowledges_the_next_map_as_soon_as_the_scene_is_held() {
    Host host;
    GameRound round(host.api);
    vmod_scene_frame frame{};
    frame.generation = 1;
    frame.state = VMOD_SCENE_PLAYING;
    auto mode = stage("results", "survived", true);
    mode["mode"] = "infection";
    mode["match"] = {{"mode", "infection"}, {"phase", "between"}, {"players", {{"2", Json::object()}}}};
    round.tick(frame, key, round_fixture(mode), 2, 10., 10.);
    const auto events = round.take_events();
    CHECK(events.size() == 1 && events.front().at("kind") == "presented");
    CHECK(host.flags == (VMOD_SCENE_LOCK_RESTART | VMOD_SCENE_HOLD));
    round.tick(frame, key, round_fixture(mode), 2, 10.1, 10.1);
    CHECK(round.take_events().empty());
}

void completed_infection_match_returns_to_menu() {
    Host host;
    GameRound round(host.api);
    vmod_scene_frame frame{};
    frame.generation = 1;
    frame.state = VMOD_SCENE_PLAYING;
    auto mode = stage("results");
    mode["mode"] = "infection";
    mode["match"] = {{"phase", "results"}, {"mode", "infection"}, {"players", {{"2", {{"connected", true}}}}}};
    round.tick(frame, key, round_fixture(mode), 2, 10., 10.);
    round.tick(frame, key, round_fixture(mode), 2, 11.3, 11.3);
    CHECK(host.commands == 1 && host.kind == VMOD_SCENE_RETURN);
}

void terminal_reports_use_the_authoritative_release_clock() {
    for (const auto scene : {VMOD_SCENE_DEAD, VMOD_SCENE_FINISHED}) {
        Host host;
        GameRound round(host.api);
        vmod_scene_frame frame{};
        frame.generation = 1;
        frame.state = VMOD_SCENE_PLAYING;
        auto mode = stage("countdown");
        round.tick(frame, key, round_fixture(mode), 2, 10., 10.);
        host.result = VMOD_SCENE_READY;
        round.tick(frame, key, round_fixture(mode), 2, 10.1, 10.1);
        round.take_events();
        mode["phase"] = "running";
        mode["players"]["2"]["prepared"] = true;
        round.tick(frame, key, round_fixture(mode), 2, 12., 12.);
        round.take_events();
        frame.state = scene;
        frame.elapsed_ticks = 60000;
        round.tick(frame, key, round_fixture(mode), 2, 14., 14.);
        const auto events = round.take_events();
        CHECK(events.size() == 1 && events[0].at("occurred_at") == 14.);
        CHECK(events[0].at("elapsed") == 2.);
    }
}

void cancelled_match_returns_to_menu() {
    Host host;
    GameRound round(host.api);
    vmod_scene_frame frame{};
    frame.generation = 1;
    frame.state = VMOD_SCENE_DEAD;
    auto mode = stage("results");
    mode["match"] = {{"phase", "cancelled"}, {"players", {{"2", Json::object()}}}};
    const auto cancelled = round_fixture(mode);
    round.tick(frame, key, cancelled, 2, 10, 10);
    round.tick(frame, key, cancelled, 2, 16, 16);
    CHECK(host.kind == VMOD_SCENE_RETURN && host.commands == 1);
}

void escape_does_not_request_a_menu_return_after_a_local_outcome() {
    auto mode = stage("results");
    mode["match"] = {{"phase", "between"}, {"players", {{"2", Json::object()}}}};
    const auto between_rounds = round_fixture(mode);
    for (const auto scene : {VMOD_SCENE_DEAD, VMOD_SCENE_FINISHED}) {
        Host host;
        host.api.capabilities |= VMOD_CAP_INPUT;
        GameRound round(host.api);
        vmod_scene_frame frame{};
        frame.generation = 1;
        frame.state = scene;
        round.tick(frame, key, between_rounds, 2, 10, 10);
        host.escape = true;
        round.tick(frame, key, between_rounds, 2, 11, 11);
        round.tick(frame, key, between_rounds, 2, 13, 13);
        CHECK(host.commands == 0);
    }
}

void final_return_does_not_interrupt_another_stage_or_retry_an_old_match() {
    Host host;
    GameRound round(host.api);
    vmod_scene_frame frame{};
    frame.generation = 1;
    frame.state = VMOD_SCENE_DEAD;
    auto mode = stage("results");
    mode["match"] = {{"phase", "between"}, {"players", {{"2", {{"connected", true}}}}}};
    round.tick(frame, key, round_fixture(mode), 2, 10, 10);
    round.tick(frame, key, round_fixture(mode), 2, 20, 20);
    CHECK(host.commands == 0);
    mode["match"]["phase"] = "results";
    round.tick(frame, key, round_fixture(mode), 2, 21, 21);
    frame.state = VMOD_SCENE_LOADING;
    round.tick(frame, key, round_fixture(mode), 2, 27, 27);
    CHECK(host.commands == 0);
    round.reset();
    frame.state = VMOD_SCENE_PLAYING;
    round.tick(frame, key, {}, 2, 28, 28);
    CHECK(host.commands == 0);
}

void completed_match_retries_a_busy_menu_return_without_restarting_the_level() {
    Host host;
    GameRound round(host.api);
    vmod_scene_frame frame{};
    frame.generation = 1;
    frame.state = VMOD_SCENE_DEAD;
    auto mode = stage("results");
    mode["match"] = {{"phase", "results"}, {"players", {{"2", {{"connected", true}}}}}};
    round.tick(frame, key, round_fixture(mode), 2, 10, 10);
    host.request_status = VMOD_LIMIT;
    round.tick(frame, key, round_fixture(mode), 2, 15, 15);
    CHECK(host.commands == 0);
    host.request_status = VMOD_OK;
    round.tick(frame, key, round_fixture(mode), 2, 15.2, 15.2);
    CHECK(host.commands == 0);
    round.tick(frame, key, round_fixture(mode), 2, 15.6, 15.6);
    CHECK(host.commands == 1 && host.kind == VMOD_SCENE_RETURN);
    host.result = VMOD_SCENE_FAILED;
    round.tick(frame, key, round_fixture(mode), 2, 16, 16);
    round.tick(frame, key, round_fixture(mode), 2, 16.6, 16.6);
    CHECK(host.commands == 2 && host.kind == VMOD_SCENE_RETURN);
    round.reset();
    CHECK(host.flags == 0);
}
void handles_round_once() { finish_round(false); }

void rejects_presentation_when_the_scene_cannot_be_held() { finish_round(true); }

void level_receipt_requires_observed_destination() {
    Host host;
    GameRound round(host.api);
    vmod_scene_frame frame{};
    frame.generation = 1;
    frame.state = VMOD_SCENE_PLAYING;
    const Json load{{"type", "load_level"}, {"sequence", 1}, {"level", "DOWNTOWN_STORY_02"}};
    round.load(load, 1.);
    round.tick(frame, key, {}, 1, 2., 2.);
    CHECK(host.kind == VMOD_SCENE_LOAD && host.level == "DOWNTOWN_STORY_02");
    host.result = VMOD_SCENE_READY;
    round.tick(frame, key, {}, 1, 3., 3.);
    CHECK(round.take_events().empty());
    round.tick(frame, "downtown_story_02.xml|player", {}, 1, 4., 4.);
    CHECK(round.take_events().at(0).at("error") == "");
    round.load(load, 5.);
    round.tick(frame, key, {}, 1, 6., 6.);
    CHECK(host.commands == 1 && round.take_events().empty());
}

void level_load_keeps_control_until_platform_accepts_the_request() {
    Host host;
    GameRound round(host.api);
    vmod_scene_frame frame{};
    frame.generation = 1;
    frame.state = VMOD_SCENE_PLAYING;
    round.tick(frame, key, round_fixture(stage("countdown")), 2, 10., 10.);
    CHECK(host.flags == (VMOD_SCENE_HOLD | VMOD_SCENE_LOCK_RESTART));
    const auto previous_commands = host.commands;
    round.load({{"sequence", 1}, {"level", "DOWNTOWN_STORY_02"}}, 11.);
    CHECK(host.flags == (VMOD_SCENE_HOLD | VMOD_SCENE_LOCK_RESTART));
    host.request_status = VMOD_LIMIT;
    round.tick(frame, key, {}, 2, 11.1, 11.1);
    CHECK(host.commands == previous_commands && host.flags == (VMOD_SCENE_HOLD | VMOD_SCENE_LOCK_RESTART));
    host.request_status = VMOD_OK;
    frame.state = VMOD_SCENE_LOADING;
    round.tick(frame, {}, {}, 2, 11.2, 11.2);
    CHECK(host.commands == previous_commands);
    frame.state = VMOD_SCENE_PLAYING;
    round.tick(frame, key, {}, 2, 11.3, 11.3);
    CHECK(host.commands == previous_commands + 1 && host.kind == VMOD_SCENE_LOAD);
    CHECK(host.flags == (VMOD_SCENE_HOLD | VMOD_SCENE_LOCK_RESTART));
    host.flags = 0;
    frame.state = VMOD_SCENE_LOADING;
    round.tick(frame, {}, {}, 2, 11.4, 11.4);
    CHECK(host.flags == 0);
    round.reset();
    CHECK(host.flags == 0);
}

void infection_restores_outfit_after_the_next_load_is_accepted() {
    Host host;
    host.api.capabilities |= VMOD_CAP_LOCAL_RUN_SPEED | VMOD_CAP_INFECTED_OUTFIT;
    GameRound round(host.api);
    vmod_scene_frame frame{};
    frame.generation = 1;
    frame.state = VMOD_SCENE_PLAYING;
    auto mode = stage("countdown");
    mode["mode"] = "infection";
    mode["players"]["2"]["role"] = "infected";
    mode["players"]["2"]["infectious_at"] = 12.;
    round.tick(frame, key, round_fixture(mode), 2, 10., 10.);
    host.result = VMOD_SCENE_READY;
    round.tick(frame, key, round_fixture(mode), 2, 10.1, 10.1);
    CHECK(host.actions == std::vector<unsigned>{VMOD_ACTOR_BOT_DISABLE, VMOD_ACTOR_INFECTED_OUTFIT});
    CHECK(host.flags == (VMOD_SCENE_HOLD | VMOD_SCENE_LOCK_RESTART));

    mode["phase"] = "running";
    mode["players"]["2"]["prepared"] = true;
    mode["players"]["2"]["state"] = "running";
    mode["speed_bonus"] = .125;
    round.tick(frame, key, round_fixture(mode), 2, 12., 12.);
    CHECK(host.speed == 1.f);
    frame.elapsed_ticks = 18;
    round.tick(frame, key, round_fixture(mode), 2, 12.3, 12.3);
    CHECK(host.speed == 1.0625f);
    frame.elapsed_ticks = 36;
    round.tick(frame, key, round_fixture(mode), 2, 12.6, 12.6);
    CHECK(host.speed == 1.125f);
    mode["players"]["2"]["run_bonus"] = .2;
    round.tick(frame, key, round_fixture(mode), 2, 12.61, 12.61);
    CHECK(host.speed == 1.2f);
    mode["players"]["2"]["run_bonus"] = -.1;
    round.tick(frame, key, round_fixture(mode), 2, 12.62, 12.62);
    CHECK(host.speed == .9f);
    mode["phase"] = "stopping";
    round.tick(frame, key, round_fixture(mode), 2, 12.7, 12.7);
    CHECK(host.speed == 1.f);
    round.tick(frame, key, round_fixture(mode), 2, 13.9, 13.9);

    round.load({{"sequence", 1}, {"level", "DOWNTOWN_STORY_02"}}, 14.);
    CHECK(host.flags == (VMOD_SCENE_HOLD | VMOD_SCENE_LOCK_RESTART));
    host.request_status = VMOD_LIMIT;
    round.tick(frame, key, {}, 2, 14.1, 14.1);
    CHECK(host.actions.size() == 2 && host.flags == (VMOD_SCENE_HOLD | VMOD_SCENE_LOCK_RESTART));
    host.request_status = VMOD_OK;
    round.tick(frame, key, {}, 2, 14.2, 14.2);
    CHECK(host.kind == VMOD_SCENE_LOAD && host.actions.back() == VMOD_ACTOR_RESTORE_OUTFIT);
    CHECK(host.flags == (VMOD_SCENE_HOLD | VMOD_SCENE_LOCK_RESTART));
    round.tick(frame, key, {}, 2, 14.3, 14.3);
    CHECK(host.actions.size() == 3);
}

bool reported_failure(GameRound& round) {
    return std::ranges::any_of(round.take_events(), [](const Json& event) { return event.value("kind", "") == "failed"; });
}

void infection_speed_retries_while_the_scene_is_unavailable() {
    Host host;
    host.api.capabilities |= VMOD_CAP_LOCAL_RUN_SPEED;
    GameRound round(host.api);
    vmod_scene_frame frame{};
    frame.generation = 1;
    frame.state = VMOD_SCENE_PLAYING;
    auto mode = stage("countdown");
    mode["mode"] = "infection";
    mode["players"]["2"]["role"] = "infected";
    round.tick(frame, key, round_fixture(mode), 2, 10., 10.);
    host.result = VMOD_SCENE_READY;
    round.tick(frame, key, round_fixture(mode), 2, 10.1, 10.1);
    CHECK(host.actions == std::vector<unsigned>{VMOD_ACTOR_BOT_DISABLE});
    mode["phase"] = "running";
    mode["players"]["2"]["prepared"] = true;
    mode["players"]["2"]["state"] = "running";
    mode["speed_bonus"] = .125;
    round.tick(frame, key, round_fixture(mode), 2, 12., 12.);
    round.take_events();

    host.speed_status = VMOD_NOT_FOUND;
    frame.elapsed_ticks = 18;
    round.tick(frame, key, round_fixture(mode), 2, 12.3, 12.3);
    CHECK(host.speed == 1.f && !reported_failure(round));
    host.speed_status = VMOD_OK;
    frame.elapsed_ticks = 36;
    round.tick(frame, key, round_fixture(mode), 2, 12.6, 12.6);
    CHECK(host.speed == 1.125f && !reported_failure(round));

    host.speed_status = VMOD_INVALID_ARGUMENT;
    mode["speed_bonus"] = .15;
    frame.elapsed_ticks = 54;
    round.tick(frame, key, round_fixture(mode), 2, 12.9, 12.9);
    CHECK(!reported_failure(round));
    frame.elapsed_ticks = 63;
    round.tick(frame, key, round_fixture(mode), 2, 13.05, 13.05);
    CHECK(reported_failure(round));
}

void infection_waits_for_optional_native_model_preparation() {
    for (const auto status : {VMOD_LIMIT, VMOD_NOT_FOUND, VMOD_START_FAILED}) {
        Host host;
        host.api.capabilities |= VMOD_CAP_INFECTED_MODEL_PREPARE;
        GameRound round(host.api);
        vmod_scene_frame frame{};
        frame.generation = 1;
        frame.state = VMOD_SCENE_PLAYING;
        auto mode = stage("countdown");
        mode["mode"] = "infection";
        round.tick(frame, key, round_fixture(mode), 2, 10., 10.);
        host.result = VMOD_SCENE_READY;
        host.prepare_status = status;
        round.tick(frame, key, round_fixture(mode), 2, 10.1, 10.1);
        CHECK(host.actions.back() == VMOD_ACTOR_PREPARE_INFECTED_MODELS);
        const auto events = round.take_events();
        if (status == VMOD_START_FAILED) {
            CHECK(events.size() == 1 && events[0]["kind"] == "failed");
            continue;
        }
        CHECK(events.empty());
        CHECK(host.flags == (VMOD_SCENE_HOLD | VMOD_SCENE_LOCK_RESTART));
        host.prepare_status = VMOD_OK;
        round.tick(frame, key, round_fixture(mode), 2, 10.2, 10.2);
        CHECK(round.take_events().at(0).at("kind") == "prepared");
    }
}

void live_infection_retries_native_outfit_without_stopping_the_running_world() {
    for (const auto pending : {VMOD_LIMIT, VMOD_NOT_FOUND}) {
        Host host;
        host.api.capabilities |= VMOD_CAP_INFECTED_OUTFIT;
        GameRound round(host.api);
        round.external_simulation(true, 1);
        vmod_scene_frame frame{}; frame.generation = 1; frame.state = VMOD_SCENE_PLAYING;
        auto mode = stage("countdown"); mode["mode"] = "infection";
        round.tick(frame, key, round_fixture(mode), 2, 10., 10.);
        host.result = VMOD_SCENE_READY;
        round.tick(frame, key, round_fixture(mode), 2, 10.1, 10.1);
        mode["phase"] = "running"; mode["players"]["2"]["prepared"] = true;
        mode["players"]["2"]["state"] = "running";
        round.tick(frame, key, round_fixture(mode), 2, 12., 12.);
        round.take_events();
        mode["players"]["2"]["role"] = "infected";
        host.outfit_status = pending;
        round.tick(frame, key, round_fixture(mode), 2, 12.1, 12.1);
        CHECK(round.running() && !(host.flags & VMOD_SCENE_HOLD) && !reported_failure(round));
        host.outfit_status = VMOD_OK;
        round.tick(frame, key, round_fixture(mode), 2, 12.2, 12.2);
        CHECK(round.running() && !(host.flags & VMOD_SCENE_HOLD) && !reported_failure(round));
        CHECK(host.actions.back() == VMOD_ACTOR_INFECTED_OUTFIT);
        const auto actions = host.actions.size();
        round.tick(frame, key, round_fixture(mode), 2, 12.3, 12.3);
        CHECK(host.actions.size() == actions);
    }
}

void contact_modes_disable_native_bots_only_without_external_simulation() {
    for (const auto name : {"hunter", "infection"}) for (const bool authoritative : {false, true}) {
        Host host;
        GameRound round(host.api);
        round.external_simulation(authoritative, 1);
        vmod_scene_frame frame{};
        frame.generation = 1;
        frame.state = VMOD_SCENE_PLAYING;
        auto mode = stage("countdown");
        mode["mode"] = name;
        mode["hunter"] = 1;
        mode["players"]["2"]["role"] = "runner";
        round.tick(frame, key, round_fixture(mode), 2, 10., 10.);
        host.result = VMOD_SCENE_READY;
        round.tick(frame, key, round_fixture(mode), 2, 10.1, 10.1);
        if (authoritative) CHECK(host.actions.empty());
        else CHECK(host.actions == std::vector<unsigned>{VMOD_ACTOR_BOT_DISABLE});
        CHECK(round.take_events().size() == 1);
    }
}

void infection_retries_a_release_rejected_by_the_server_clock() {
    Host host;
    GameRound game(host.api);
    vmod_scene_frame frame{};
    frame.generation = 1;
    frame.state = VMOD_SCENE_PLAYING;
    Round authority;
    const std::array roster{Member{1, "Survivor", key, true, true, true},
        Member{2, "Infected", key, true, true, true}, Member{3, "Other survivor", key, true, true, true}};
    RoundStart plan;
    plan.infection_seconds = 300.;
    CHECK(authority.start(Mode::infection, key, roster, 8., 2, plan));
    const auto snapshot = [&] { return round_fixture(round_snapshot(authority.state(), "infection")); };
    game.tick(frame, key, snapshot(), 2, 8., 8.);
    host.result = VMOD_SCENE_READY;
    game.tick(frame, key, snapshot(), 2, 8.1, 8.1);
    CHECK(game.take_events().at(0).at("kind") == "prepared");
    for (const auto& player : roster) CHECK(authority.event(player.id, 1, Event::prepared, 9.));
    authority.tick(9.);
    authority.tick(11.);
    const auto release = authority.state().players.at(2).release_at;
    game.tick(frame, key, snapshot(), 2, release - .02, release - .01);
    CHECK(game.take_events().empty() && game.scene_held());
    game.tick(frame, key, snapshot(), 2, release - .01, release);
    CHECK(game.take_events().at(0).at("kind") == "released" && game.running());
    CHECK(!authority.event(2, 1, Event::released, release - .01));

    frame.state = VMOD_SCENE_FINISHED;
    game.tick(frame, key, snapshot(), 2, release + .04, release + .05);
    CHECK(game.take_events().empty());
    game.tick(frame, key, snapshot(), 2, release + .1, release + .11);
    const auto retry = game.take_events();
    CHECK(retry.size() == 1 && retry.front().at("kind") == "released");
    CHECK(authority.event(2, 1, Event::released, release + .1));
    game.tick(frame, key, snapshot(), 2, release + .13, release + .14);
    const auto finished = game.take_events();
    CHECK(finished.size() == 1 && finished.front().at("kind") == "finished");
    game.tick(frame, key, snapshot(), 2, release + .25, release + .26);
    CHECK(game.take_events().empty());
}

void competitive_tutorial_policy_covers_all_modes_and_transitions() {
    for (const auto name : {"one_life", "team", "hunter", "infection"}) {
        Host host;
        host.require_suppression = true;
        GameRound round(host.api);
        vmod_scene_frame frame{};
        frame.generation = 1;
        frame.state = VMOD_SCENE_MENU;
        auto mode = stage("idle");
        mode["match"] = {{"mode", name}, {"phase", "loading"},
            {"players", {{"2", {{"connected", true}}}}}};
        round.load({{"sequence", 1}, {"level", "DOWNTOWN_STORY_01"}}, 0.);
        round.tick(frame, {}, round_fixture(mode), 2, 1., {});
        CHECK(host.suppressed && host.kind == VMOD_SCENE_LOAD && host.tutorial_requests == 1);
        CHECK(host.indicator_hidden && host.indicator_requests == 1);
        frame.state = VMOD_SCENE_LOADING;
        round.tick(frame, {}, round_fixture(mode), 2, 2., {});
        CHECK(host.suppressed && host.tutorial_requests == 1);
        host.result = VMOD_SCENE_READY;
        frame.state = VMOD_SCENE_PLAYING;
        round.tick(frame, key, round_fixture(mode), 2, 3., 3.);
        round.take_events();
        mode["mode"] = name;
        for (const auto phase : {"preparing", "countdown", "running", "stopping", "results"}) {
            mode["phase"] = phase;
            mode["match"]["phase"] = phase == std::string_view("results") ? "between" : "playing";
            round.tick(frame, key, round_fixture(mode), 2, 4., 4.);
            CHECK(host.suppressed && host.tutorial_requests == 1);
            CHECK(host.indicator_hidden && host.indicator_requests == 1);
        }
        round.load({{"sequence", 2}, {"level", "DOWNTOWN_STORY_02"}}, 5.);
        mode["match"]["phase"] = "loading";
        round.tick(frame, key, round_fixture(mode), 2, 6., 6.);
        CHECK(host.suppressed && host.tutorial_requests == 1);
        CHECK(host.indicator_hidden && host.indicator_requests == 1);
        mode["match"]["phase"] = "cancelled";
        round.tick(frame, key, round_fixture(mode), 2, 7., 7.);
        CHECK(!host.suppressed && host.tutorial_requests == 2);
        CHECK(!host.indicator_hidden && host.indicator_requests == 2);
        round.reset();
    }
}

void tutorial_policy_preserves_free_roam_and_releases_on_reset() {
    Host host;
    GameRound round(host.api);
    vmod_scene_frame frame{};
    frame.generation = 1;
    frame.state = VMOD_SCENE_LOADING;
    round.tick(frame, {}, {}, 2, 1., {});
    CHECK(!host.suppressed && host.tutorial_requests == 0);
    CHECK(!host.indicator_hidden && !host.indicator_requests);
    auto mode = stage("preparing");
    round.tick(frame, {}, round_fixture(mode), 0, 2., {});
    CHECK(!host.suppressed);
    round.tick(frame, {}, round_fixture(mode), 2, 3., {});
    CHECK(host.suppressed);
    CHECK(host.indicator_hidden);
    mode["mode"] = "free_roam";
    mode["phase"] = "idle";
    round.tick(frame, {}, round_fixture(mode), 2, 4., {});
    CHECK(!host.suppressed);
    CHECK(!host.indicator_hidden);
    mode["mode"] = "team";
    mode["phase"] = "preparing";
    round.tick(frame, {}, round_fixture(mode), 2, 5., {});
    CHECK(host.suppressed);
    round.reset();
    CHECK(!host.suppressed);
    CHECK(!host.indicator_hidden);
    round.reset();
    CHECK(host.tutorial_requests == 4);
    mode["match"] = {{"mode", "hunter"}, {"phase", "playing"}, {"players", Json::object()}};
    round.tick(frame, {}, round_fixture(mode), 3, 6., {});
    CHECK(host.suppressed);
    CHECK(!host.indicator_hidden);
    mode["match"]["players"]["3"] = {{"connected", false}};
    round.tick(frame, {}, round_fixture(mode), 3, 7., {});
    CHECK(!host.suppressed);
}

void hunter_indicator_handles_short_api_tables_and_retries_release() {
    vmod_scene_frame frame{};
    frame.generation = 1;
    frame.state = VMOD_SCENE_LOADING;
    const auto mode = round_fixture(stage("preparing"));
    {
        Host host;
        host.api.size = offsetof(vmod_api, set_hunter_indicator_hidden);
        GameRound round(host.api);
        round.tick(frame, {}, mode, 2, 1., {});
        CHECK(host.suppressed && host.indicator_requests == 0);
    }

    Host host;
    GameRound round(host.api);
    round.tick(frame, {}, mode, 2, 1., {});
    CHECK(host.indicator_hidden && host.indicator_requests == 1);
    host.indicator_status = VMOD_START_FAILED;
    round.reset();
    CHECK(host.indicator_hidden && host.indicator_requests == 2);
    host.indicator_status = VMOD_OK;
    round.release_match_presentation();
    CHECK(!host.indicator_hidden && host.indicator_requests == 3);
    round.release_match_presentation();
    CHECK(host.indicator_requests == 3);
}

void tutorial_failures_block_loading_and_retry_without_losing_ownership() {
    Host host;
    GameRound round(host.api);
    vmod_scene_frame frame{};
    frame.generation = 1;
    frame.state = VMOD_SCENE_PLAYING;
    auto mode = stage("preparing");
    round.load({{"sequence", 1}, {"level", "DOWNTOWN_STORY_01"}}, 0.);
    const auto rejected = [&] {
        round.tick(frame, key, round_fixture(mode), 2, 1., 1.);
        CHECK(!round.tutorial_policy_ready() && !host.suppressed && host.commands == 0);
    };
    host.api.capabilities &= ~VMOD_CAP_TUTORIAL_SUPPRESSION;
    rejected();
    host.api.capabilities |= VMOD_CAP_TUTORIAL_SUPPRESSION;
    host.tutorial_status = VMOD_DUPLICATE;
    rejected();
    host.tutorial_status = VMOD_OK;
    round.tick(frame, key, round_fixture(mode), 2, 2., 2.);
    CHECK(host.suppressed && host.commands == 1);
    host.tutorial_status = VMOD_START_FAILED;
    round.reset();
    CHECK(host.suppressed);
    host.tutorial_status = VMOD_OK;
    round.reset();
    CHECK(!host.suppressed);
}

}

namespace location_selection {
using namespace multiplayer;

namespace {

struct Host {
    vmod_api api{};
    unsigned requests{}, polls{};
    vmod_status request_status = VMOD_OK;
    uint32_t result = VMOD_SCENE_PENDING;

    Host() {
        api.context = this;
        api.request_scene = [](void* context, uint64_t generation, uint32_t kind, vmod_string, vmod_token* token) -> vmod_status {
            auto& host = *static_cast<Host*>(context);
            CHECK(generation == 7 && kind == VMOD_SCENE_SELECT_LOCATION);
            ++host.requests;
            if (host.request_status == VMOD_OK) *token = host.requests;
            return host.request_status;
        };
        api.poll_scene = [](void* context, vmod_token token, uint32_t* result) -> vmod_status {
            auto& host = *static_cast<Host*>(context);
            CHECK(token > 0);
            ++host.polls;
            *result = host.result;
            return VMOD_OK;
        };
    }
};

vmod_scene_frame menu() {
    vmod_scene_frame frame{};
    frame.generation = 7;
    frame.state = VMOD_SCENE_MENU;
    return frame;
}

void pending_requests_expire_and_do_not_reopen_after_failure() {
    for (const auto pending : {VMOD_SCENE_PENDING, VMOD_SCENE_CALLED}) {
        Host host;
        host.result = pending;
        LocationSelection selection(host.api);
        selection.start(10.);
        CHECK(selection.tick(menu(), 10., true, 0) == LocationSelection::Result::pending);
        CHECK(selection.tick(menu(), 21., true, 1) == LocationSelection::Result::pending);
        CHECK(selection.tick(menu(), 22., true, 1) == LocationSelection::Result::failed);
        CHECK(selection.tick(menu(), 23., true, 1) == LocationSelection::Result::idle);
        CHECK(host.requests == 1 && host.polls == 1);
    }
}

void match_admission_and_disconnect_retire_obsolete_frontend_requests() {
    for (const bool connected : {false, true}) {
        Host host;
        LocationSelection selection(host.api);
        selection.start(0.);
        selection.tick(menu(), 0., true, 0);
        CHECK(selection.tick(menu(), .1, connected, connected ? 2 : 0) == LocationSelection::Result::idle);
        CHECK(selection.tick(menu(), .2, true, 0) == LocationSelection::Result::idle);
        CHECK(host.requests == 1 && !host.polls);
    }
}

void readiness_transient_retries_and_permanent_failures_remain_distinct() {
    Host host;
    LocationSelection selection(host.api);
    selection.start(0.);
    host.request_status = VMOD_LIMIT;
    selection.tick(menu(), 0., true, 1);
    selection.tick(menu(), .1, true, 1);
    CHECK(host.requests == 1);
    host.request_status = VMOD_OK;
    selection.tick(menu(), .25, true, 1);
    host.result = VMOD_SCENE_READY;
    CHECK(selection.tick(menu(), .3, true, 1) == LocationSelection::Result::ready);
    CHECK(selection.tick(menu(), .4, true, 1) == LocationSelection::Result::idle);
    selection.start(2.);
    host.request_status = VMOD_NOT_SUPPORTED;
    CHECK(selection.tick(menu(), 2., true, 1) == LocationSelection::Result::failed);
    CHECK(host.requests == 3);
}

}

int run() {
    return run_tests({pending_requests_expire_and_do_not_reopen_after_failure,
        match_admission_and_disconnect_retire_obsolete_frontend_requests,
        readiness_transient_retries_and_permanent_failures_remain_distinct});
}
}

int main() {
    trick_access_retries_failed_changes_and_releases_on_reset();
    const auto location_selection_result = location_selection::run();
    return (run_tests({handles_round_once, completed_match_returns_to_menu_from_every_terminal_scene,
        authoritative_rounds_restart_finished_scenes_and_wait_for_the_new_generation,
                      repeated_map_round_presents_then_loads_without_returning_to_the_menu,
                      infection_acknowledges_the_next_map_as_soon_as_the_scene_is_held,
                      completed_infection_match_returns_to_menu, queued_results_return_does_not_hold_the_scene_again,
                      authoritative_hunter_catch_survives_a_temporarily_unavailable_native_actor,
        terminal_reports_use_the_authoritative_release_clock,
        cancelled_match_returns_to_menu, escape_does_not_request_a_menu_return_after_a_local_outcome,
        final_return_does_not_interrupt_another_stage_or_retry_an_old_match,
        completed_match_retries_a_busy_menu_return_without_restarting_the_level, level_receipt_requires_observed_destination,
        rejects_presentation_when_the_scene_cannot_be_held, level_load_keeps_control_until_platform_accepts_the_request,
        infection_restores_outfit_after_the_next_load_is_accepted,
        infection_speed_retries_while_the_scene_is_unavailable, infection_waits_for_optional_native_model_preparation,
        live_infection_retries_native_outfit_without_stopping_the_running_world,
        contact_modes_disable_native_bots_only_without_external_simulation,
        infection_retries_a_release_rejected_by_the_server_clock,
        competitive_tutorial_policy_covers_all_modes_and_transitions,
        tutorial_policy_preserves_free_roam_and_releases_on_reset,
        hunter_indicator_handles_short_api_tables_and_retries_release,
        tutorial_failures_block_loading_and_retry_without_losing_ownership})) | location_selection_result;
}