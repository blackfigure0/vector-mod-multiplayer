#include "gameplay/lobbies.hpp"
#include "room.hpp"
#include "../test.hpp"
#include <algorithm>
#include <cstdlib>

using namespace multiplayer;

namespace {

void set_pool(const char* value) {
#ifdef _WIN32
    _putenv_s("VECTOR_DEBUG_LEVELS", value ? value : "");
#else
    if (value) setenv("VECTOR_DEBUG_LEVELS", value, 1);
    else unsetenv("VECTOR_DEBUG_LEVELS");
#endif
}

struct RestorePool {
    std::optional<std::string> previous;
    RestorePool() {
        if (const auto* value = std::getenv("VECTOR_DEBUG_LEVELS")) previous = value;
    }
    ~RestorePool() { set_pool(previous ? previous->c_str() : nullptr); }
};

void restricted_pool_controls_admission_and_every_route() {
    RestorePool restore;
    set_pool("DOWNTOWN_STORY_02,CONSTRUCTION_STORY_03");
    CHECK(default_lobby_level() == 1);
    CHECK(!debug_map_allowed(0) && !matchmaking_map(0));
    CHECK(matchmaking_playlist(0).empty() && infection_playlist(0).empty());
    CHECK(ordered_route(0, Route::single).empty());
    for (const auto& route : {matchmaking_playlist(1), infection_playlist(1), ordered_route(1, Route::game)}) {
        CHECK(route.size() == 2 && route.front() == 1);
        CHECK(std::ranges::all_of(route, [](auto level) { return level == 1 || level == 22; }));
    }
    Json settings{{"name", "Debug test"}, {"mode", "one_life"}, {"route", "single"},
                  {"level", "DOWNTOWN_STORY_01"}, {"capacity", 8}, {"invite_only", false}};
    CHECK(!read_lobby_settings(settings, 8));
    settings["level"] = "DOWNTOWN_STORY_02";
    CHECK(read_lobby_settings(settings, 8)->level == 1);
    set_pool("NOT_A_SUPPORTED_LEVEL");
    CHECK(!read_lobby_settings(settings, 8));
    bool rejected = false;
    try { default_lobby_level(); } catch (const std::runtime_error&) { rejected = true; }
    CHECK(rejected);
    set_pool(nullptr);
    CHECK(matchmaking_playlist(1).size() == level_count);
}

void one_map_pool_loads_a_fresh_round_after_real_finish_reports() {
    RestorePool restore;
    set_pool("DOWNTOWN_STORY_02");
    struct TransportProbe final : Transport {
        std::vector<Json> loads;
        bool send(Connection, std::string_view bytes, bool) override {
            const auto packet = read_control(bytes);
            if (packet && packet->value("type", "") == "load_level") loads.push_back(*packet);
            return true;
        }
        void close(Connection, const char*) override { throw std::runtime_error("Unexpected transport close"); }
    };
    for (const auto mode : {Mode::one_life, Mode::team}) {
        for (const auto duration : {std::optional<unsigned>{}, std::optional<unsigned>{120}}) {
            for (const auto boundary : {"continue", "presentation", "loading", "preparation", "departure", "timer"}) {
                TransportProbe transport;
                Room room(transport);
                for (Connection id : {1, 2}) {
                    CHECK(room.join(id, static_cast<PlayerId>(id), 0));
                    CHECK(room.receive(id, control({{"type", "state"}, {"state", {
                        {"level", level_key(1)}, {"epoch", 1}, {"nickname", "Runner"},
                        {"one_life", true}, {"level_control", true}}}}), 1.));
                }
                CHECK(room.invite_match(mode, Route::single, 1, 2.,
                    duration ? MatchFormat::route : MatchFormat::series, duration));
                const auto match_id = room.match_snapshot().at("id");
                const auto event = [&](Connection id, unsigned round, std::string_view kind, double now) {
                    const auto member = room.round().players.find(static_cast<PlayerId>(id));
                    const auto release = member == room.round().players.end() ? 0. : member->second.release_at;
                    CHECK(room.receive(id, control({{"type", "one_life_event"}, {"round", round},
                        {"kind", kind}, {"occurred_at", now}, {"elapsed", std::max(0., now - release)},
                        {"epoch", round}}), now));
                };
                for (Connection id : {1, 2}) CHECK(room.receive(id,
                    R"(J{"type":"level_loaded","sequence":1,"error":""})", 2.1));
                room.tick(2.1);
                for (Connection id : {1, 2}) event(id, 1, "prepared", 2.2);
                for (Connection id : {1, 2}) {
                    const auto release = room.round().players.at(static_cast<PlayerId>(id)).release_at;
                    room.tick(release);
                    event(id, 1, "released", release);
                }
                event(1, 1, "finished", 5.);
                room.tick(5.);
                CHECK(room.round().players.at(1).life == Life::finished);
                CHECK(room.round().players.at(2).life == Life::running);
                CHECK(room.match_snapshot().at("phase") == "playing");
                event(2, 1, "finished", 5.1);
                room.tick(5.1);
                CHECK(room.match_snapshot().at("phase") == "between");
                CHECK(room.match_snapshot().at("next_level") == "DOWNTOWN_STORY_02");
                CHECK(room.match_snapshot().at("players").at("1").at("passed") == 1);
                CHECK(room.match_snapshot().at("players").at("2").at("points") == 1100);
                const auto deadline = room.match_snapshot().at("ends_at");
                if (boundary == std::string_view("presentation")) {
                    room.tick(13.1);
                    CHECK(room.match_snapshot().at("phase") == "cancelled");
                    continue;
                }
                if (boundary == std::string_view("departure")) {
                    room.disconnected(1, 5.2);
                    CHECK(room.match_snapshot().at("phase") == "results");
                    CHECK(transport.loads.size() == 2);
                    continue;
                }
                for (Connection id : {1, 2}) event(id, 1, "presented", 6.3);
                room.tick(7.1);
                CHECK(room.match_snapshot().at("phase") == "loading");
                CHECK(room.match_snapshot().at("id") == match_id && room.match_snapshot().at("index") == 1);
                CHECK(transport.loads.size() == 4 && transport.loads.back().at("sequence") == 2);
                CHECK(transport.loads.back().at("level") == "DOWNTOWN_STORY_02");
                if (boundary == std::string_view("loading")) {
                    room.tick(27.1);
                    CHECK(room.match_snapshot().at("phase") == "cancelled");
                    continue;
                }
                for (Connection id : {1, 2}) {
                    CHECK(room.receive(id, control({{"type", "state"}, {"state", {
                        {"level", level_key(1)}, {"epoch", 2}, {"nickname", "Runner"},
                        {"one_life", true}, {"level_control", true}}}}), 7.2));
                    CHECK(room.receive(id, R"(J{"type":"level_loaded","sequence":2,"error":""})", 7.2));
                }
                room.tick(7.2);
                CHECK(room.round().round == 2 && room.round().players.at(1).life == Life::waiting);
                CHECK(room.match_snapshot().at("ends_at") == deadline);
                event(1, 1, "finished", 7.3);
                CHECK(room.round().players.at(1).life == Life::waiting);
                if (boundary == std::string_view("preparation")) {
                    room.tick(9.2);
                    CHECK(room.match_snapshot().at("phase") == "cancelled");
                    continue;
                }
                for (Connection id : {1, 2}) event(id, 2, "prepared", 7.3);
                for (Connection id : {1, 2}) {
                    const auto release = room.round().players.at(static_cast<PlayerId>(id)).release_at;
                    room.tick(release);
                    event(id, 2, "released", release);
                }
                if (boundary == std::string_view("timer")) {
                    const auto zero = deadline.get<double>();
                    room.tick(zero);
                    CHECK(room.round().phase == Phase::running);
                    for (Connection id : {1, 2}) event(id, 2, "finished", zero + 5.);
                    room.tick(zero + 5.);
                    CHECK(room.match_snapshot().at("phase") == "results");
                    CHECK(room.match_snapshot().at("outcome") == (duration ? "time_limit" : "series_complete"));
                    CHECK(transport.loads.size() == 4);
                    continue;
                }
                event(1, 2, mode == Mode::team ? "finished" : "dead", 10.);
                event(2, 2, "finished", 10.1);
                room.tick(10.1);
                CHECK(room.match_snapshot().at("phase") == "between");
                CHECK(room.match_snapshot().at("players").at("2").at("passed") == 2);
                CHECK(room.match_snapshot().at("players").at("2").at("points") == (mode == Mode::team ? 2200 : 2100));
            }
        }
    }
}

}

int main() {
    return run_tests({restricted_pool_controls_admission_and_every_route,
                      one_map_pool_loads_a_fresh_round_after_real_finish_reports});
}