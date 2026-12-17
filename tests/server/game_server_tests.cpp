#include "game_server.hpp"
#include "../test.hpp"

#include <algorithm>
#include <set>
#include "server_sessions.hpp"

using namespace multiplayer;

namespace {

struct Sent {
    Connection connection;
    std::string bytes;
    bool reliable;
};

class Network final : public Transport {
public:
    bool send(Connection connection, std::string_view bytes, bool reliable) override {
        sent.push_back({connection, std::string(bytes), reliable});
        return true;
    }
    void close(Connection connection, const char*) override { closed.insert(connection); }
    std::vector<Sent> sent;
    std::set<Connection> closed;
};

class ServerFixture {
public:
    ServerFixture() : server(network, 8) {}

    void join(Connection connection, bool menu = false, bool infection = false) {
        CHECK(server.join(connection, "player-" + std::to_string(connection), 0) == SessionAdmission::accepted);
        PlayerState state;
        state.name = "Player " + std::to_string(connection);
        state.menu = menu;
        state.level = menu ? "" : level_key(0);
        state.level_hash = digest(state.level);
        state.epoch = 1;
        state.level_control = state.one_life = state.hunter = true;
        state.infection = infection;
        if (!menu) {
            state.mesh = Json{{"count", 1}, {"triangles", Json::array()}, {"capsules", Json::array()}};
            state.mesh_hash = digest(control(*state.mesh));
        }
        CHECK(command(connection, {{"type", "state"}, {"state", write_state(state)}}));
    }

    bool command(Connection connection, const Json& value) {
        const auto* player = server.session(connection);
        CHECK(player);
        return server.receive(connection, activity_control(player->generation, value).value(), now);
    }

    std::string pose(Connection connection) {
        const auto* player = server.session(connection);
        CHECK(player && player->state && player->state->mesh);
        Pose pose;
        pose.player = player->player;
        pose.epoch = player->state->epoch;
        pose.sequence = 1;
        pose.stamp = now;
        pose.level = player->state->level_hash;
        pose.mesh = player->state->mesh_hash;
        pose.vertices = {{1., 1.}};
        return activity_datagram(player->generation, encode_pose(pose).value()).value();
    }

    std::set<Connection> datagram_recipients() const {
        std::set<Connection> result;
        for (const auto& packet : network.sent) if (!packet.reliable) result.insert(packet.connection);
        return result;
    }

    Json last_control(Connection connection, std::string_view type) const {
        for (auto packet = network.sent.rbegin(); packet != network.sent.rend(); ++packet) {
            if (packet->connection != connection || !packet->reliable) continue;
            const auto value = read_control(packet->bytes);
            if (value && value->value("type", Json{}) == Json(type)) return *value;
        }
        throw std::runtime_error("No matching control message");
    }

    Network network;
    GameServer server;
    double now = 1.;
};

void menu_population_tracks_public_players_without_reopening_the_selector() {
    ServerFixture fixture;
    fixture.join(1);
    fixture.join(2, true);
    fixture.server.tick(1.);
    const auto first = fixture.last_control(2, "population");
    CHECK(first.at("levels") == Json::array({Json::array({0, 1})}));
    CHECK(first.at("activity_generation") == fixture.server.session(2)->generation);
    fixture.join(3);
    fixture.server.tick(1.5);
    CHECK(fixture.last_control(2, "population") == first);
    fixture.server.tick(2.);
    CHECK(fixture.last_control(2, "population").at("levels") == Json::array({Json::array({0, 2})}));
    fixture.server.disconnected(1, 2.1);
    fixture.server.tick(3.);
    CHECK(fixture.last_control(2, "population").at("levels") == Json::array({Json::array({0, 1})}));
    fixture.server.disconnected(3, 3.1);
    fixture.server.tick(4.);
    const auto empty = fixture.last_control(2, "population");
    CHECK(empty.at("levels").empty());
    fixture.network.sent.clear();
    fixture.server.tick(5.);
    CHECK(std::ranges::none_of(fixture.network.sent, [](const auto& packet) {
        const auto message = read_control(packet.bytes);
        return message && message->value("type", Json{}) == "population";
    }));
    CHECK(fixture.server.enter_public(2, 5.1));
    CHECK(fixture.server.leave_activity(2, 5.2));
    fixture.server.tick(5.3);
    const auto returned = fixture.last_control(2, "population");
    CHECK(returned.at("levels").empty() && returned.at("revision") == empty.at("revision"));
    CHECK(returned.at("activity_generation") == fixture.server.session(2)->generation);
    CHECK(returned.at("activity_generation") != empty.at("activity_generation"));
    fixture.join(4, true);
    fixture.server.tick(5.4);
    CHECK(fixture.last_control(4, "population").at("levels").empty());
}

void same_map_matches_free_roam_and_menu_are_independent() {
    ServerFixture fixture;
    for (Connection connection = 1; connection <= 8; ++connection) fixture.join(connection, connection == 8);
    const std::array first{1u, 2u}, second{3u, 4u};
    const auto a = fixture.server.start_match(Mode::team, Route::single, 0, first, fixture.now);
    const auto b = fixture.server.start_match(Mode::team, Route::single, 0, second, fixture.now);
    CHECK(a && b && *a != *b && fixture.server.activity_count() == 3);
    CHECK(fixture.server.public_room().player_count() == 3 && fixture.server.player_count() == 8);
    CHECK(!fixture.server.session(8)->activity);
    CHECK(fixture.command(8, {{"type", "time_ping"}, {"token", 1}}));
    const auto population = read_control(fixture.network.sent.back().bytes);
    CHECK(population && population->at("type") == "time_pong" && population->at("connected_players") == 8
        && population->at("capacity") == 8);
    CHECK(fixture.server.room(*a)->player_count() == fixture.server.room(*b)->player_count());
    fixture.server.tick(fixture.now);
    CHECK(fixture.last_control(8, "population").at("levels") == Json::array({Json::array({0, 3})}));
    CHECK(fixture.last_control(1, "population").at("levels") == Json::array({Json::array({0, 2})}));
    fixture.network.sent.clear();
    CHECK(fixture.server.receive(1, fixture.pose(1), fixture.now));
    CHECK(fixture.datagram_recipients() == std::set<Connection>{2});
    fixture.network.sent.clear();
    CHECK(fixture.server.receive(3, fixture.pose(3), fixture.now));
    CHECK(fixture.datagram_recipients() == std::set<Connection>{4});
    fixture.network.sent.clear();
    CHECK(fixture.server.receive(5, fixture.pose(5), fixture.now));
    CHECK(fixture.datagram_recipients() == std::set<Connection>({6, 7}));
    const auto b_count = fixture.server.room(*b)->player_count();
    fixture.network.sent.clear();
    CHECK(fixture.server.leave_activity(1, fixture.now));
    CHECK(fixture.server.room(*a)->player_count() == 1 && fixture.server.room(*b)->player_count() == b_count);
    CHECK(std::ranges::none_of(fixture.network.sent, [](const auto& packet) {
        return packet.connection == 3 || packet.connection == 4 || packet.connection >= 5;
    }));
    CHECK(fixture.network.closed.empty());
}

void delayed_previous_activity_packets_cannot_change_the_new_game() {
    ServerFixture fixture;
    fixture.join(1);
    fixture.join(2);
    auto old_state = *fixture.server.session(1)->state;
    old_state.name = "Stale name";
    ++old_state.epoch;
    const auto stale_state = activity_control(fixture.server.session(1)->generation,
        {{"type", "state"}, {"state", write_state(old_state)}}).value();
    const auto stale_pose = fixture.pose(1);
    const std::array roster{1u, 2u};
    CHECK(fixture.server.start_match(Mode::team, Route::single, 0, roster, fixture.now));
    fixture.network.sent.clear();
    CHECK(fixture.server.receive(1, stale_state, fixture.now));
    CHECK(fixture.server.receive(1, stale_pose, fixture.now));
    CHECK(fixture.network.sent.empty() && fixture.server.session(1)->state->name == "Player 1");
    CHECK(!fixture.server.receive(1, control({{"type", "state"}, {"state", write_state(old_state)}}), fixture.now));
}

void invalid_rosters_and_active_match_reassignment_preserve_membership() {
    ServerFixture fixture;
    fixture.join(1);
    fixture.join(2);
    const std::array duplicate{1u, 1u}, unknown{1u, 3u}, roster{1u, 2u};
    CHECK(!fixture.server.start_match(Mode::team, Route::single, 0, duplicate, fixture.now));
    CHECK(!fixture.server.start_match(Mode::team, Route::single, 0, unknown, fixture.now));
    CHECK(!fixture.server.start_match(Mode::hunter, Route::single, 0, roster, fixture.now));
    CHECK(fixture.server.public_room().player_count() == 2 && fixture.server.activity_count() == 1);
    const auto first = fixture.server.start_match(Mode::team, Route::single, 0, roster, fixture.now);
    CHECK(first && !fixture.server.start_match(Mode::team, Route::single, 0, roster, fixture.now));
    CHECK(fixture.server.session(1)->activity == *first && fixture.server.session(2)->activity == *first);
}

void online_infection_requires_four_compatible_players_and_a_single_map() {
    ServerFixture fixture;
    for (const auto connection : {1u, 2u, 3u, 4u}) fixture.join(connection, true, true);
    fixture.join(5, true);
    const std::array roster{1u, 2u, 3u, 4u}, incompatible{1u, 2u, 3u, 5u};
    CHECK(!fixture.server.start_match(Mode::infection, Route::single, 0, std::span(roster).first(1), fixture.now));
    CHECK(!fixture.server.start_match(Mode::infection, Route::single, 0, incompatible, fixture.now, MatchFormat::series));
    CHECK(!fixture.server.start_match(Mode::infection, Route::location, 0, roster, fixture.now));
    CHECK(fixture.server.activity_count() == 1);
    CHECK(!fixture.server.start_match(Mode::infection, Route::single, 0, std::span(roster).first(3), fixture.now, MatchFormat::series));
    const auto activity = fixture.server.start_match(Mode::infection, Route::single, 0, roster, fixture.now, MatchFormat::series);
    CHECK(activity && fixture.server.activity_count() == 2);
    const auto match = fixture.server.room(*activity)->match_snapshot();
    CHECK(match.at("mode") == "infection" && match.at("remaining") == 300. && match.at("players").size() == 4);
    for (const auto connection : roster) {
        CHECK(fixture.command(connection, {{"type", "level_loaded"}, {"sequence", 1}, {"error", ""}}));
        auto loaded = *fixture.server.session(connection)->state;
        loaded.menu = false;
        loaded.level = level_key(0);
        loaded.level_hash = digest(loaded.level);
        ++loaded.epoch;
        CHECK(fixture.command(connection, {{"type", "state"}, {"state", write_state(loaded)}}));
    }
    fixture.server.tick(fixture.now);
    const auto& round = fixture.server.room(*activity)->round();
    CHECK(round.phase == Phase::preparing && round.players.size() == 4);
    CHECK(std::ranges::count_if(round.players, [](const auto& entry) { return entry.second.infectious_at.has_value(); }) == 1);
    CHECK(fixture.server.session(5)->activity == 0);
}

void rejected_hunter_actions_preserve_the_match() {
    ServerFixture fixture;
    fixture.server.set_hunter_geometry(Json::object(), Json::array());
    const std::array roster{1u, 2u};
    for (const auto connection : roster) fixture.join(connection);
    const auto activity = fixture.server.start_match(Mode::hunter, Route::single, 0, roster, fixture.now);
    CHECK(activity);
    for (const auto connection : roster) {
        CHECK(fixture.command(connection, {{"type", "level_loaded"}, {"sequence", 1}, {"error", ""}}));
    }
    fixture.server.tick(fixture.now);
    const auto& round = fixture.server.room(*activity)->round();
    CHECK(round.phase == Phase::countdown);
    const Connection hunter = fixture.server.session(1)->player == round.hunter ? 1 : 2;
    const auto player = fixture.server.session(hunter)->player;
    for (const auto connection : roster) {
        CHECK(fixture.command(connection, {{"type", "one_life_event"}, {"round", round.round}, {"kind", "prepared"}}));
    }
    fixture.now = round.players.at(player).release_at;
    fixture.server.tick(fixture.now);
    for (const auto connection : roster) {
        CHECK(fixture.command(connection, {{"type", "one_life_event"}, {"round", round.round}, {"kind", "released"}}));
    }
    CHECK(round.phase == Phase::running);
    const auto* session = fixture.server.session(hunter);
    const auto snapshot = fixture.last_control(hunter, "one_life").at("state");
    HunterSample sample;
    sample.session = snapshot.at("session").get<std::string>();
    sample.round = round.round;
    sample.epoch = session->state->epoch;
    sample.pose = {1, fixture.now, {0., 0.}, 1};
    sample.combat = CombatFrame{.animation = "CornerClingHighFlyMiddle", .direction = 1,
                                .bounds = {-20., -70., 20., 0.}};
    const auto send_sample = [&] {
        const auto data = encode_hunter_sample(sample);
        CHECK(data && fixture.server.receive(hunter, activity_datagram(session->generation, *data).value(), fixture.now));
    };
    send_sample();

    Json shot{{"type", "one_life_event"}, {"round", round.round}, {"kind", "shoot"}, {"occurred_at", fixture.now}};
    CHECK(fixture.command(hunter, shot));
    CHECK(fixture.last_control(hunter, "one_life").at("state").at("abilities").at("kind") == "");
    auto malformed = shot;
    malformed["occurred_at"] = "invalid";
    CHECK(!fixture.command(hunter, malformed));
    CHECK(fixture.server.session(hunter)->player == player && fixture.server.session(hunter)->activity == *activity);

    fixture.now += .01;
    sample.pose.tick++;
    sample.pose.stamp = fixture.now;
    sample.combat->animation = "Jump";
    send_sample();
    shot["occurred_at"] = fixture.now;
    CHECK(fixture.command(hunter, shot));
    CHECK(fixture.last_control(hunter, "one_life").at("state").at("abilities").at("kind") == "shoot");
}

void infection_uses_a_separate_activity_for_compatible_players() {
    ServerFixture fixture;
    for (const auto connection : {1u, 2u, 3u}) {
        fixture.join(connection, true, true);
        CHECK(fixture.server.enter_public(connection, fixture.now));
    }
    fixture.join(4, true);
    CHECK(fixture.server.enter_public(4, fixture.now));
    const std::array roster{1u, 2u, 3u}, incompatible{1u, 2u, 4u};
    CHECK(!fixture.server.start_match(Mode::infection, Route::location, 0, roster, fixture.now));
    CHECK(!fixture.server.start_match(Mode::infection, Route::single, 0, incompatible, fixture.now));
    const auto match = fixture.server.start_match(Mode::infection, Route::single, 0, roster, fixture.now);
    CHECK(match && fixture.server.room(*match)->player_count() == roster.size());
    for (const auto connection : roster) CHECK(fixture.server.session(connection)->activity == *match);
    CHECK(fixture.server.session(4)->activity == 1);

    HunterSample delayed;
    delayed.session = std::string(32, 'a');
    delayed.round = delayed.epoch = 1;
    delayed.pose = {1, fixture.now, {0., 0.}, 0};
    const auto generation = fixture.server.session(2)->generation;
    const auto packet = encode_hunter_sample(delayed);
    CHECK(packet && !fixture.server.receive(2, activity_datagram(generation, *packet).value(), fixture.now));
    CHECK(!fixture.server.receive(2, activity_datagram(generation, "VHS1").value(), fixture.now));
    CHECK(fixture.server.room(*match)->round().phase == Phase::idle);
}

void envelopes_validate_size_generation_and_preserve_the_payload() {
    const std::string payload(max_datagram_size - activity_header_size, 'a');
    const auto bytes = activity_datagram(UINT64_MAX, payload);
    CHECK(bytes && bytes->size() == max_datagram_size);
    const auto packet = read_activity_datagram(*bytes);
    CHECK(packet && packet->generation == UINT64_MAX && packet->payload == payload);
    CHECK(!activity_datagram(1, payload + "a") && !activity_datagram(1, ""));
    CHECK(!read_activity_datagram("VSG1") && !read_activity_datagram("invalid"));
    const std::string stream_payload(max_control_size - activity_header_size, 's');
    const auto stream = activity_stream(0x0807060504030201ULL, stream_payload);
    CHECK(stream && *stream == "VSR1\x01\x02\x03\x04\x05\x06\x07\x08" + stream_payload);
    CHECK(read_activity_stream(*stream)->payload == stream_payload);
    CHECK(!read_activity_datagram(*stream) && !read_activity_stream(*bytes));
    CHECK(!activity_stream(1, "") && !activity_stream(1, stream_payload + "x"));
    CHECK(!read_activity_stream(stream->substr(0, activity_header_size)) && !read_activity_stream(*stream + "x"));
    CHECK(activity_datagram(0x0807060504030201ULL, "z") == "VSG1\x01\x02\x03\x04\x05\x06\x07\x08z");
    CHECK(!activity_generation(Json{{"activity_generation", -1}}));
    CHECK(!activity_generation(Json{{"activity_generation", "1"}}));
    const auto control_packet = activity_control(42, {{"type", "time_ping"}, {"token", 1}});
    CHECK(control_packet && activity_generation(*read_control(*control_packet)) == 42);
    CHECK(!activity_control(1, {{"large", std::string(max_control_size, 'a')}}));
}

void invited_menu_players_remain_assigned_until_the_first_level_or_real_departure() {
    ServerFixture fixture;
    fixture.join(1, true);
    fixture.join(2, true);
    const std::array roster{1u, 2u};
    const auto match = fixture.server.start_match(Mode::team, Route::single, 0, roster, fixture.now);
    CHECK(match);
    auto state = *fixture.server.session(1)->state;
    const auto advertise = [&] {
        ++state.epoch;
        CHECK(fixture.command(1, {{"type", "state"}, {"state", write_state(state)}}));
    };
    advertise();
    CHECK(fixture.server.session(1)->activity == *match && fixture.server.room(*match)->player_count() == 2);
    state.menu = false;
    advertise();
    state.menu = true;
    advertise();
    CHECK(fixture.server.session(1)->activity == *match);
    state.menu = false;
    state.level = level_key(0);
    state.level_hash = digest(state.level);
    advertise();
    CHECK(fixture.server.session(1)->entered_activity_level);
    state.menu = true;
    state.level.clear();
    state.level_hash = digest("");
    advertise();
    CHECK(fixture.server.session(1)->activity == 0 && fixture.server.player_count() == 2);
}

void team_continues_after_each_departure_path_and_reconnect_cannot_reenter() {
    ServerFixture fixture;
    for (Connection connection : {1, 2, 3, 4}) fixture.join(connection);
    const std::array roster{1u, 2u, 3u, 4u};
    const auto scope = fixture.server.start_match(Mode::team, Route::single, 0, roster, fixture.now);
    CHECK(scope);
    auto& room = *fixture.server.room(*scope);
    const auto native_return = fixture.server.session(1)->player;
    const auto explicit_leave = fixture.server.session(2)->player;
    const auto disconnected = fixture.server.session(3)->player;
    const auto remaining = fixture.server.session(4)->player;
    for (const auto connection : roster) {
        CHECK(fixture.command(connection, {{"type", "level_loaded"}, {"sequence", 1}, {"error", ""}}));
    }
    fixture.server.tick(fixture.now);
    CHECK(room.round().phase == Phase::countdown);
    const auto release = room.round().players.at(remaining).release_at;
    const auto round = room.round().round;
    for (const auto connection : roster) {
        CHECK(fixture.command(connection, {{"type", "one_life_event"}, {"round", round}, {"kind", "prepared"}}));
    }
    fixture.now = release;
    fixture.server.tick(fixture.now);
    for (const auto connection : roster) {
        CHECK(fixture.command(connection, {{"type", "one_life_event"}, {"round", round}, {"kind", "released"}}));
    }
    auto menu = *fixture.server.session(1)->state;
    ++menu.epoch;
    menu.menu = true;
    menu.level.clear();
    menu.level_hash = digest("");
    menu.mesh.reset();
    menu.mesh_hash = {};
    CHECK(fixture.command(1, {{"type", "state"}, {"state", write_state(menu)}}));
    CHECK(fixture.command(2, {{"type", "activity_leave"}}));
    fixture.server.disconnected(3, fixture.now);
    const auto revision = room.round().revision;
    fixture.server.disconnected(3, fixture.now);
    CHECK(room.round().revision == revision);
    CHECK(room.round().phase == Phase::running && room.round().outcome == Outcome::pending);
    for (const auto id : {native_return, explicit_leave, disconnected}) {
        CHECK(room.round().players.at(id).life == Life::left);
    }
    CHECK(room.round().players.at(remaining).release_at == release);
    CHECK(fixture.server.join(31, "player-3", 0) == SessionAdmission::accepted);
    CHECK(!fixture.server.session(31)->activity && fixture.server.session(31)->player == disconnected);
    CHECK(fixture.command(31, {{"type", "free_roam"}}));
    CHECK(fixture.server.session(31)->activity == 1 && room.player_count() == 1);
    fixture.now += .5;
    CHECK(fixture.command(4, {{"type", "one_life_event"}, {"round", round}, {"epoch", 1},
        {"kind", "finished"}, {"elapsed", .5}, {"occurred_at", fixture.now}}));
    CHECK(room.round().phase == Phase::results && room.round().outcome == Outcome::success);
    CHECK(fixture.command(4, {{"type", "activity_leave"}}));
    CHECK(!room.match_active());
    const auto settled = room.round().revision;
    CHECK(fixture.command(4, {{"type", "activity_leave"}}));
    CHECK(room.round().revision == settled && room.round().players.at(remaining).life == Life::finished);
}

Json lobby_settings(std::string_view name, bool private_access = false) {
    return {{"name", name}, {"mode", "team"}, {"route", "single"}, {"level", levels()[0]},
            {"capacity", 3}, {"invite_only", private_access}};
}

void lobby_readiness_counts_selected_players_in_each_mode() {
    auto settings_limit = lobby_settings("Large server");
    settings_limit["capacity"] = max_players;
    CHECK(read_lobby_settings(settings_limit, server_capacity_limit));
    settings_limit["capacity"] = max_players + 1;
    CHECK(!read_lobby_settings(settings_limit, server_capacity_limit));
    for (const auto mode : {Mode::one_life, Mode::team, Mode::hunter, Mode::infection}) {
        Lobbies lobbies(8);
        auto settings = read_lobby_settings(lobby_settings("Ready subset"), 8).value();
        settings.mode = mode;
        const auto created = lobbies.create({1, "Owner"}, settings, 0.);
        PlayerState state; state.name = "Guest"; state.infection = state.hunter = state.one_life = true;
        CHECK(lobbies.join(created.lobby, 2, state).error.empty());
        CHECK(lobbies.join(created.lobby, 3, state).error.empty());
        const auto* lobby = lobbies.find(created.lobby);
        CHECK(lobbies.can_start(*lobby, 1, 1) == "lobby_not_ready");
        CHECK(lobbies.ready(created.lobby, 2, 1, true).empty());
        CHECK(lobbies.can_start(*lobby, 1, 1) == "lobby_not_ready");
        CHECK(lobbies.ready(created.lobby, 3, 1, true).empty());
        CHECK(lobbies.can_start(*lobby, 1, 1).empty());
        CHECK(lobbies.ready(created.lobby, 1, 1, true).empty());
        CHECK(lobbies.ready(created.lobby, 3, 1, false).empty());
        CHECK(lobbies.can_start(*lobby, 1, 1).empty());
        CHECK(lobbies.ready(created.lobby, 2, 1, false).empty());
        CHECK(lobbies.can_start(*lobby, 1, 1) == "lobby_not_ready");
        CHECK(lobbies.ready(created.lobby, 2, 0, true) == "lobby_settings_changed");
        settings.name = "Changed";
        CHECK(lobbies.edit(created.lobby, 1, 1, settings, true).empty());
        CHECK(std::ranges::none_of(lobby->members, &LobbyMember::ready));
        CHECK(lobbies.can_start(*lobby, 1, 1) == "lobby_settings_changed");
    }
}

void unready_members_do_not_join_or_interrupt_the_selected_match() {
    for (const unsigned population : {3u, 4u, 8u}) {
        ServerFixture fixture;
        for (Connection connection = 1; connection <= population; ++connection) fixture.join(connection, true);
        auto settings = lobby_settings("Selected roster"); settings["capacity"] = 8;
        CHECK(fixture.command(1, {{"type", "lobby_create"}, {"settings", settings}}));
        const auto lobby = fixture.last_control(1, "lobby_state").at("lobby").at("id");
        for (Connection connection = 2; connection <= population; ++connection)
            CHECK(fixture.command(connection, {{"type", "lobby_join"}, {"lobby", lobby}}));
        const auto ready = [&](Connection connection, bool value) {
            CHECK(fixture.command(connection, {{"type", "lobby_ready"}, {"lobby", lobby},
                {"settings_revision", 1}, {"ready", value}}));
        };
        for (Connection connection = 1; connection <= population; ++connection) ready(connection, true);
        ready(1, false);
        const auto generation = fixture.server.session(2)->generation;
        CHECK(fixture.command(1, {{"type", "lobby_start"}, {"lobby", lobby}, {"settings_revision", 1}}));
        const auto activity = fixture.server.session(2)->activity;
        CHECK(activity > 1 && fixture.server.session(1)->activity <= 1);
        CHECK(fixture.server.room(activity)->player_count() == population - 1);
        ready(1, true);
        CHECK(fixture.last_control(1, "lobby_error").at("error") == "lobby_playing");
        ready(2, false);
        CHECK(fixture.last_control(2, "lobby_error").at("error") == "lobby_playing");
        CHECK(fixture.server.receive(2, activity_control(generation, {{"type", "lobby_ready"}, {"lobby", lobby},
            {"settings_revision", 1}, {"ready", false}}).value(), fixture.now));
        CHECK(fixture.server.room(activity)->match_active());
        CHECK(fixture.server.room(activity)->player_count() == population - 1);
        CHECK(fixture.server.session(3)->activity == activity);
    }
}

void lobby_duration_is_validated_and_enforced_by_the_server() {
    auto invalid = lobby_settings("Invalid duration");
    for (const auto& value : {Json(0), Json(119), Json(601), Json("120"), Json(120.5)}) {
        invalid["duration_seconds"] = value;
        CHECK(!read_lobby_settings(invalid, 8));
    }
    CHECK(read_lobby_settings(lobby_settings("Legacy"), 8)->duration_seconds == default_lobby_duration);
    for (const auto duration : lobby_durations) {
        ServerFixture fixture;
        const std::array roster{1u, 2u};
        for (const auto connection : roster) fixture.join(connection);
        auto settings = lobby_settings("Timed Team");
        settings["duration_seconds"] = duration;
        CHECK(fixture.command(1, {{"type", "lobby_create"}, {"settings", settings}}));
        const auto created = fixture.last_control(1, "lobby_state").at("lobby");
        const auto id = created.at("id");
        CHECK(created.at("duration_seconds") == duration);
        CHECK(fixture.command(2, {{"type", "lobby_join"}, {"lobby", id}}));
        for (const auto connection : roster) {
            CHECK(fixture.command(connection, {{"type", "lobby_ready"}, {"lobby", id},
                {"settings_revision", 1}, {"ready", true}}));
        }
        CHECK(fixture.command(1, {{"type", "lobby_start"}, {"lobby", id}, {"settings_revision", 1}}));
        const auto activity = fixture.server.session(1)->activity;
        CHECK(activity > 1);
        auto& room = *fixture.server.room(activity);
        for (const auto connection : roster) {
            CHECK(fixture.command(connection, {{"type", "level_loaded"}, {"sequence", 1}, {"error", ""}}));
        }
        fixture.server.tick(fixture.now);
        const auto round = room.round().round;
        const auto start = room.round().start_at;
        const auto deadline = start + duration;
        CHECK(room.match_snapshot().at("ends_at") == deadline);
        for (const auto connection : roster) {
            CHECK(fixture.command(connection, {{"type", "one_life_event"}, {"round", round}, {"kind", "prepared"}}));
        }
        fixture.now = start;
        fixture.server.tick(fixture.now);
        for (const auto connection : roster) {
            fixture.now = room.round().players.at(fixture.server.session(connection)->player).release_at;
            CHECK(fixture.command(connection, {{"type", "one_life_event"}, {"round", round}, {"kind", "released"}}));
            CHECK(room.round().players.at(fixture.server.session(connection)->player).life == Life::running);
        }
        fixture.server.tick(deadline - .01);
        CHECK(room.match_active());
        fixture.server.tick(deadline);
        CHECK(room.match_active() && room.round().phase == Phase::running);
        fixture.now = deadline + 1.;
        for (const auto connection : roster) {
            const auto release = room.round().players.at(fixture.server.session(connection)->player).release_at;
            CHECK(fixture.command(connection, {{"type", "one_life_event"}, {"round", round}, {"epoch", 1},
                {"kind", "finished"}, {"elapsed", fixture.now - release}, {"occurred_at", fixture.now}}));
        }
        fixture.server.tick(fixture.now);
        CHECK(room.match_finished());
        CHECK(room.match_snapshot().at("outcome") == "time_limit");
    }
}

void late_finishers_keep_their_attempt_and_score() {
    for (const auto mode : {"one_life", "team"}) for (const bool stalled : {false, true}) {
        ServerFixture fixture;
        for (const auto connection : {1u, 2u}) fixture.join(connection);
        auto settings = lobby_settings("Bounded round");
        settings["mode"] = mode;
        settings["duration_seconds"] = 600;
        CHECK(fixture.command(1, {{"type", "lobby_create"}, {"settings", settings}}));
        const auto lobby = fixture.last_control(1, "lobby_state").at("lobby").at("id");
        CHECK(fixture.command(2, {{"type", "lobby_join"}, {"lobby", lobby}}));
        for (const auto connection : {1u, 2u}) {
            CHECK(fixture.command(connection, {{"type", "lobby_ready"}, {"lobby", lobby},
                {"settings_revision", 1}, {"ready", true}}));
        }
        CHECK(fixture.command(1, {{"type", "lobby_start"}, {"lobby", lobby}, {"settings_revision", 1}}));
        auto& room = *fixture.server.room(fixture.server.session(1)->activity);
        for (const auto connection : {1u, 2u}) CHECK(fixture.command(connection,
            {{"type", "level_loaded"}, {"sequence", 1}, {"error", ""}}));
        fixture.server.tick(fixture.now);
        const auto round = room.round().round;
        const auto start = room.round().start_at;
        for (const auto connection : {1u, 2u}) CHECK(fixture.command(connection,
            {{"type", "one_life_event"}, {"round", round}, {"kind", "prepared"}}));
        fixture.now = start;
        fixture.server.tick(fixture.now);
        for (const auto connection : {1u, 2u}) {
            fixture.now = room.round().players.at(fixture.server.session(connection)->player).release_at;
            CHECK(fixture.command(connection, {{"type", "one_life_event"}, {"round", round}, {"kind", "released"}}));
        }
        fixture.now += 2.;
        const auto elapsed = fixture.now - room.round().players.at(fixture.server.session(1)->player).release_at;
        CHECK(fixture.command(1, {{"type", "one_life_event"}, {"round", round}, {"epoch", 1},
            {"kind", "finished"}, {"elapsed", elapsed}, {"occurred_at", fixture.now}}));
        fixture.server.tick(fixture.now);
        CHECK(room.round().players.at(fixture.server.session(2)->player).life == Life::running);
        for (const auto elapsed_time : {63., 91., 601., 779.99}) {
            fixture.now = start + elapsed_time;
            fixture.server.tick(fixture.now);
            CHECK(room.match_snapshot().at("phase") == "playing");
            CHECK(room.round().players.at(fixture.server.session(2)->player).life == Life::running);
        }
        if (stalled) {
            fixture.now = start + 780.;
            fixture.server.tick(fixture.now);
            CHECK(room.match_finished() && room.match_snapshot().at("outcome") == "time_limit");
            const auto result = room.match_snapshot().at("players");
            CHECK(result.at(std::to_string(fixture.server.session(1)->player)).at("passed") == 1);
            CHECK(result.at(std::to_string(fixture.server.session(2)->player)).at("passed") == 0);
            continue;
        }
        const auto release = room.round().players.at(fixture.server.session(2)->player).release_at;
        CHECK(fixture.command(2, {{"type", "one_life_event"}, {"round", round}, {"epoch", 1},
            {"kind", "finished"}, {"elapsed", fixture.now - release}, {"occurred_at", fixture.now}}));
        fixture.server.tick(fixture.now);
        CHECK(room.match_finished() && room.match_snapshot().at("outcome") == "time_limit");
        const auto result = room.match_snapshot();
        CHECK(result.at("players").size() == 2);
        for (const auto& player : result.at("players")) CHECK(player.at("passed") == 1);
    }
}

void infection_lobby_validates_capacity_and_retains_its_result_for_rematch() {
    ServerFixture fixture;
    for (const auto connection : {1u, 2u, 3u}) fixture.join(connection, true, true);
    fixture.join(4, true);
    auto settings = lobby_settings("Infection");
    settings["mode"] = "infection";
    settings["duration_seconds"] = 600;
    const auto create = [&](Connection connection) {
        CHECK(fixture.command(connection, {{"type", "lobby_create"}, {"settings", settings}}));
    };
    settings["capacity"] = 1;
    create(1);
    CHECK(fixture.last_control(1, "lobby_error").at("error") == "invalid_lobby_settings");
    settings["capacity"] = 2;
    settings["route"] = "location";
    create(1);
    CHECK(fixture.last_control(1, "lobby_error").at("error") == "invalid_lobby_settings");
    settings["route"] = "single";
    create(4);
    CHECK(fixture.last_control(4, "lobby_error").at("error") == "mode_requires_support");
    const auto team = lobby_settings("Practice");
    CHECK(fixture.command(1, {{"type", "lobby_create"}, {"settings", team}}));
    const auto initial = fixture.last_control(1, "lobby_state").at("lobby");
    const auto lobby = initial.at("id");
    const auto code = initial.at("invite_code");
    CHECK(fixture.command(4, {{"type", "lobby_join"}, {"lobby", lobby}}));
    const Json edit{{"type", "lobby_edit"}, {"lobby", lobby}, {"settings_revision", 1}, {"settings", settings}};
    CHECK(fixture.command(1, edit));
    CHECK(fixture.last_control(1, "lobby_error").at("error") == "lobby_members_need_mode_support");
    CHECK(fixture.last_control(1, "lobby_state").at("lobby").at("settings_revision") == 1);
    CHECK(fixture.command(4, {{"type", "lobby_leave"}, {"lobby", lobby}}));
    CHECK(fixture.command(1, edit));
    CHECK(fixture.last_control(1, "lobby_state").at("lobby").at("mode") == "infection");
    CHECK(fixture.command(4, {{"type", "lobby_join"}, {"lobby", lobby}}));
    CHECK(fixture.last_control(4, "lobby_error").at("error") == "mode_requires_support");
    CHECK(fixture.command(4, {{"type", "lobby_join_code"}, {"code", code}}));
    CHECK(fixture.last_control(4, "lobby_error").at("error") == "mode_requires_support");
    CHECK(fixture.last_control(1, "lobby_state").at("lobby").at("players") == 1);
    const Json start{{"type", "lobby_start"}, {"lobby", lobby}, {"settings_revision", 2}};
    for (const auto connection : {1u, 2u}) {
        if (connection != 1) CHECK(fixture.command(connection, {{"type", "lobby_join"}, {"lobby", lobby}}));
        CHECK(fixture.command(connection, {{"type", "lobby_ready"}, {"lobby", lobby},
            {"settings_revision", 2}, {"ready", true}}));
        CHECK(fixture.command(1, start));
        if (connection == 1) CHECK(fixture.last_control(1, "lobby_error").at("error") == "lobby_needs_players");
    }
    const auto activity = fixture.server.session(1)->activity;
    CHECK(activity > 1 && fixture.server.session(2)->activity == activity && fixture.server.session(3)->activity == 0);
    CHECK(fixture.last_control(1, "lobby_state").at("lobby").at("playing") == true);
    CHECK(fixture.server.room(activity)->match_snapshot().at("remaining") == 600);
    const auto load = fixture.last_control(1, "load_level");
    CHECK(fixture.command(1, {{"type", "level_loaded"}, {"sequence", load.at("sequence")}, {"error", "load failed"}}));
    fixture.server.tick(++fixture.now);
    const auto result = fixture.last_control(2, "post_match_ready");
    CHECK(result.at("mode") == "infection" && result.at("results").at("outcome") == "interrupted");
    CHECK(fixture.command(2, {{"type", "post_match"}, {"match", activity}, {"choice", "play"}}));
    CHECK(fixture.last_control(2, "post_match_done").at("next") == "lobby");
}

void lobbies_authorize_settings_and_start_independent_matches() {
    ServerFixture server;
    for (Connection player : {1, 2, 3, 4, 5, 6}) server.join(player);
    const auto first_settings = lobby_settings("First");
    const auto second_settings = lobby_settings("Second");
    CHECK(server.command(1, {{"type", "lobby_create"}, {"settings", first_settings}}));
    CHECK(server.command(3, {{"type", "lobby_create"}, {"settings", second_settings}}));
    CHECK(server.command(5, {{"type", "lobby_create"}, {"settings", lobby_settings("Private", true)}}));
    const auto a = server.last_control(1, "lobby_state").at("lobby").at("id");
    const auto b = server.last_control(3, "lobby_state").at("lobby").at("id");
    const auto private_lobby = server.last_control(5, "lobby_state").at("lobby").at("id");
    CHECK(a != b && b != private_lobby);
    CHECK(server.command(6, {{"type", "lobby_join"}, {"lobby", private_lobby}}));
    CHECK(server.last_control(6, "lobby_error").at("error") == "lobby_unavailable");
    CHECK(server.command(6, {{"type", "lobby_list"}}));
    const auto listed = server.last_control(6, "lobby_directory").at("lobbies");
    CHECK(listed.size() == 2 && listed[0].at("id") == a && listed[1].at("id") == b);
    CHECK(!listed[0].contains("members") && !listed[0].contains("owner"));
    CHECK(server.command(2, {{"type", "lobby_join"}, {"lobby", a}}));
    CHECK(server.command(4, {{"type", "lobby_join"}, {"lobby", b}}));

    const auto ready = [&](Connection connection, const Json& lobby, unsigned revision) {
        CHECK(server.command(connection, {{"type", "lobby_ready"}, {"lobby", lobby},
            {"settings_revision", revision}, {"ready", true}}));
    };
    const auto start = [&](Connection connection, const Json& lobby, unsigned revision) {
        CHECK(server.command(connection, {{"type", "lobby_start"}, {"lobby", lobby}, {"settings_revision", revision}}));
    };
    auto edited = lobby_settings("Edited");
    CHECK(server.command(2, {{"type", "lobby_edit"}, {"lobby", a}, {"settings_revision", 1}, {"settings", edited}}));
    CHECK(server.last_control(2, "lobby_error").at("error") == "lobby_owner_required");
    ready(1, a, 1);
    ready(2, a, 1);
    start(2, a, 1);
    CHECK(server.last_control(2, "lobby_error").at("error") == "lobby_owner_required");
    CHECK(server.command(1, {{"type", "lobby_edit"}, {"lobby", a}, {"settings_revision", 1}, {"settings", edited}}));
    start(1, a, 1);
    CHECK(server.last_control(1, "lobby_error").at("error") == "lobby_settings_changed");
    start(1, a, 2);
    CHECK(server.last_control(1, "lobby_error").at("error") == "lobby_not_ready");
    ready(1, a, 2);
    ready(2, a, 2);
    ready(3, b, 1);
    ready(4, b, 1);
    start(1, a, 2);
    start(3, b, 1);
    const auto first_match = server.server.session(1)->activity;
    const auto second_match = server.server.session(3)->activity;
    CHECK(first_match > 1 && second_match > 1 && first_match != second_match);
    CHECK(server.server.session(2)->activity == first_match && server.server.session(4)->activity == second_match);
    CHECK(server.last_control(2, "lobby_state").at("lobby").at("playing") == true);
    CHECK(server.command(6, {{"type", "lobby_join"}, {"lobby", a}}));
    CHECK(server.server.session(6)->activity == 1);
    CHECK(server.server.room(first_match)->player_count() == 2);
    CHECK(server.command(1, {{"type", "lobby_close"}, {"lobby", a}}));
    CHECK(server.last_control(1, "lobby_error").at("error") == "lobby_playing");
    CHECK(server.command(1, {{"type", "lobby_leave"}, {"lobby", a}}));
    CHECK(server.last_control(1, "lobby_state").at("lobby").is_null());
    CHECK(server.last_control(2, "lobby_state").at("lobby").at("owner") == server.server.session(2)->player);
    CHECK(server.server.session(1)->activity == first_match && server.server.room(first_match)->match_active());
    CHECK(server.command(2, {{"type", "lobby_edit"}, {"lobby", a}, {"settings_revision", 2}, {"settings", first_settings}}));
    CHECK(server.last_control(2, "lobby_error").at("error") == "lobby_playing");
    CHECK(server.command(1, {{"type", "activity_leave"}}));
    CHECK(server.command(2, {{"type", "activity_leave"}}));
    server.server.tick(server.now);
    const auto after = server.last_control(2, "lobby_state").at("lobby");
    CHECK(after.at("playing") == false && after.at("id") == a && after.at("members").size() == 2);
    CHECK(server.server.room(second_match)->match_active());
    ready(2, a, 2);
    ready(6, a, 2);
    start(2, a, 2);
    CHECK(server.server.session(2)->activity > second_match);
    CHECK(server.server.session(2)->activity == server.server.session(6)->activity);
    server.server.disconnected(2, server.now + .2);
    CHECK(server.last_control(6, "lobby_state").at("lobby").at("owner") == server.server.session(6)->player);
}

void empty_lobbies_expire_and_creation_stays_bounded() {
    ServerFixture server;
    const auto settings = lobby_settings("Practice");
    for (Connection connection = 1; connection <= 8; ++connection) server.join(connection);
    for (Connection connection = 1; connection <= 8; ++connection) {
        CHECK(server.command(connection, {{"type", "lobby_create"}, {"settings", settings}}));
        const auto id = server.last_control(connection, "lobby_state").at("lobby").at("id");
        CHECK(server.command(connection, {{"type", "lobby_leave"}, {"lobby", id}}));
    }
    CHECK(server.command(1, {{"type", "lobby_list"}}));
    CHECK(server.last_control(1, "lobby_directory").at("lobbies").empty());
    CHECK(server.command(1, {{"type", "lobby_create"}, {"settings", settings}}));
    CHECK(server.last_control(1, "lobby_error").at("error") == "lobby_create_cooldown");
    server.now += 11.;
    server.server.tick(server.now);
    CHECK(server.command(1, {{"type", "lobby_create"}, {"settings", settings}}));
    CHECK(server.last_control(1, "lobby_error").at("error") == "lobby_limit");
    server.now += 49.;
    server.server.tick(server.now);
    CHECK(server.command(1, {{"type", "lobby_create"}, {"settings", settings}}));
    CHECK(server.last_control(1, "lobby_state").at("lobby").at("id") == 9);
    CHECK(server.command(2, {{"type", "lobby_join"}, {"lobby", 1}}));
    CHECK(server.last_control(2, "lobby_error").at("error") == "lobby_unavailable");
}

void empty_lobby_codes_cannot_reclaim_ownership_before_expiry() {
    ServerFixture fixture;
    fixture.join(1, true);
    fixture.join(2, true);
    CHECK(fixture.command(1, {{"type", "lobby_create"}, {"settings", lobby_settings("Closed membership")}}));
    const auto lobby = fixture.last_control(1, "lobby_state").at("lobby");
    CHECK(fixture.command(1, {{"type", "lobby_leave"}, {"lobby", lobby.at("id")}}));
    CHECK(fixture.command(2, {{"type", "lobby_join_code"}, {"code", lobby.at("invite_code")}}));
    CHECK(fixture.last_control(2, "lobby_error").at("error") == "lobby_unavailable");
    CHECK(fixture.server.public_lobbies().empty());
}

void missing_activity_rooms_reject_stale_state_without_dereferencing_them() {
    ServerFixture fixture;
    fixture.join(1);
    fixture.join(2);
    const std::array roster{1u, 2u};
    const auto activity = fixture.server.start_match(Mode::team, Route::single, 0, roster, fixture.now);
    CHECK(activity);
    for (const auto connection : roster) fixture.server.room(*activity)->disconnected(connection, fixture.now);
    fixture.server.tick(fixture.now);
    CHECK(!fixture.server.room(*activity));
    const auto state = *fixture.server.session(1)->state;
    CHECK(!fixture.command(1, {{"type", "state"}, {"state", write_state(state)}}));
    CHECK(!fixture.server.start_match(Mode::team, Route::single, 0, roster, fixture.now));
    CHECK(fixture.server.enter_public(1, fixture.now));
}

void explicit_owner_close_revokes_membership_and_invites_without_disconnect() {
    ServerFixture fixture;
    for (const auto connection : {1u, 2u, 3u}) fixture.join(connection, true);
    CHECK(fixture.command(1, {{"type", "lobby_create"}, {"settings", lobby_settings("Closing")}}));
    const auto lobby = fixture.last_control(1, "lobby_state").at("lobby");
    const auto id = lobby.at("id");
    CHECK(fixture.command(2, {{"type", "lobby_join"}, {"lobby", id}}));
    CHECK(fixture.command(3, {{"type", "lobby_create"}, {"settings", lobby_settings("Unrelated")}}));
    CHECK(fixture.command(2, {{"type", "lobby_close"}, {"lobby", id}}));
    CHECK(fixture.last_control(2, "lobby_error").at("error") == "lobby_owner_required");
    CHECK(fixture.command(2, {{"type", "lobby_leave"}, {"lobby", id}}));
    CHECK(fixture.last_control(2, "lobby_state").at("lobby").is_null());
    CHECK(fixture.last_control(1, "lobby_state").at("lobby").at("players") == 1);
    CHECK(fixture.command(2, {{"type", "lobby_join"}, {"lobby", id}}));
    CHECK(fixture.command(1, {{"type", "lobby_close"}, {"lobby", id}}));
    for (const auto connection : {1u, 2u}) {
        CHECK(fixture.last_control(connection, "lobby_state").at("lobby").is_null());
        CHECK(fixture.server.session(connection));
    }
    CHECK(fixture.command(2, {{"type", "lobby_join_code"}, {"code", lobby.at("invite_code")}}));
    CHECK(fixture.last_control(2, "lobby_error").at("error") == "lobby_unavailable");
    CHECK(fixture.command(2, {{"type", "lobby_list"}}));
    const auto listed = fixture.last_control(2, "lobby_directory").at("lobbies");
    CHECK(listed.size() == 1 && listed[0].at("name") == "Unrelated");
    CHECK(fixture.server.player_count() == 3);
}

void private_codes_are_owner_only_and_rotation_revokes_access() {
    ServerFixture server;
    for (Connection connection : {1, 2, 3}) server.join(connection);
    auto settings = lobby_settings("Private", true);
    settings["capacity"] = 2;
    CHECK(server.command(1, {{"type", "lobby_create"}, {"settings", settings}}));
    const auto owner = server.last_control(1, "lobby_state").at("lobby");
    const auto id = owner.at("id");
    const auto code = owner.at("invite_code").get<std::string>();
    CHECK(code.size() == 8 && normalize_lobby_code(code) == code);
    CHECK(normalize_lobby_code(" abcd-efgh ") == "ABCDEFGH" && !normalize_lobby_code("BAD-0000"));
    CHECK(server.command(2, {{"type", "lobby_list"}}));
    CHECK(server.last_control(2, "lobby_directory").at("lobbies").empty());
    CHECK(server.command(2, {{"type", "lobby_join"}, {"lobby", id}}));
    CHECK(server.last_control(2, "lobby_error").at("error") == "lobby_unavailable");
    CHECK(server.command(2, {{"type", "lobby_join_code"}, {"code", code}}));
    CHECK(server.last_control(2, "lobby_state").at("lobby").at("id") == id);
    CHECK(!server.last_control(2, "lobby_state").at("lobby").contains("invite_code"));
    CHECK(server.command(3, {{"type", "lobby_join"}, {"lobby", id}, {"code", code}}));
    CHECK(server.last_control(3, "lobby_error").at("error") == "lobby_full");
    CHECK(server.command(2, {{"type", "lobby_rotate_code"}, {"lobby", id}}));
    CHECK(server.last_control(2, "lobby_error").at("error") == "lobby_owner_required");
    CHECK(server.command(1, {{"type", "lobby_rotate_code"}, {"lobby", id}}));
    const auto replacement = server.last_control(1, "lobby_state").at("lobby").at("invite_code");
    CHECK(replacement != code);
    CHECK(server.command(2, {{"type", "lobby_join"}, {"lobby", id}, {"code", code}, {"lobby_request", 7}}));
    const auto rotated = server.last_control(2, "lobby_error");
    CHECK(rotated.at("error") == "lobby_unavailable" && rotated.at("lobby_request") == 7);
    CHECK(server.command(2, {{"type", "lobby_leave"}, {"lobby", id}}));
    CHECK(server.command(3, {{"type", "lobby_join"}, {"lobby", id}, {"code", code}}));
    CHECK(server.last_control(3, "lobby_error").at("error") == "lobby_unavailable");
    CHECK(server.command(3, {{"type", "lobby_join"}, {"lobby", id}, {"code", replacement}}));
    CHECK(server.last_control(3, "lobby_state").at("lobby").at("id") == id);
    server.server.disconnected(1, server.now);
    CHECK(server.last_control(3, "lobby_state").at("lobby").at("invite_code") == replacement);
    CHECK(server.command(3, {{"type", "lobby_leave"}, {"lobby", id}}));
    CHECK(server.server.lobby_invitations().empty());
}

void finish_team(ServerFixture& fixture, std::uint32_t activity, std::span<const Connection> roster) {
    auto& room = *fixture.server.room(activity);
    for (const auto connection : roster) {
        CHECK(fixture.command(connection, {{"type", "level_loaded"}, {"sequence", 1}, {"error", ""}}));
    }
    fixture.server.tick(fixture.now);
    const auto round = room.round().round;
    CHECK(room.round().phase == Phase::countdown);
    for (const auto connection : roster) {
        CHECK(fixture.command(connection, {{"type", "one_life_event"}, {"round", round}, {"kind", "prepared"}}));
    }
    for (const auto& [id, participant] : room.round().players) {
        fixture.now = std::max(fixture.now, participant.release_at);
    }
    fixture.server.tick(fixture.now);
    for (const auto connection : roster) {
        CHECK(fixture.command(connection, {{"type", "one_life_event"}, {"round", round}, {"kind", "released"}}));
        CHECK(room.round().players.at(fixture.server.session(connection)->player).life == Life::running);
    }
    const auto match = room.match_snapshot();
    fixture.now = match.contains("ends_at") ? match.at("ends_at").get<double>() - .5 : fixture.now + .5;
    for (const auto connection : roster) {
        const auto elapsed = fixture.now - room.round().players.at(fixture.server.session(connection)->player).release_at;
        CHECK(fixture.command(connection, {{"type", "one_life_event"}, {"round", round}, {"epoch", 1},
            {"kind", "finished"}, {"elapsed", elapsed}, {"occurred_at", fixture.now}}));
    }
    fixture.server.tick(fixture.now);
    if (match.contains("ends_at")) {
        CHECK(room.match_snapshot().at("phase") == "between");
        fixture.now = match.at("ends_at");
        fixture.server.tick(fixture.now);
    }
    CHECK(room.match_finished());
}

void post_match_group_requires_each_player_to_opt_in() {
    ServerFixture fixture;
    const std::array roster{1u, 2u, 3u, 4u};
    for (Connection peer : {1, 2, 3, 4, 5}) fixture.join(peer);
    const auto activity = fixture.server.start_match(Mode::team, Route::single, 0, roster, fixture.now);
    CHECK(activity);
    const auto select = [&](Connection peer, std::string_view choice) {
        CHECK(fixture.command(peer, {{"type", "post_match"}, {"match", *activity}, {"choice", choice}}));
    };
    select(1, "stay");
    CHECK(fixture.last_control(1, "post_match_error").at("error") == "post_match_expired");
    finish_team(fixture, *activity, roster);
    CHECK(fixture.last_control(1, "post_match_ready").at("match") == *activity);
    const auto results = fixture.last_control(1, "post_match_ready").at("results");
    CHECK(results.at("phase") == "results" && results.at("players").size() == roster.size());
    CHECK(results.at("players").begin().value().contains("nickname") && results.at("players").begin().value().contains("passed"));
    select(5, "stay");
    CHECK(fixture.last_control(5, "post_match_error").at("error") == "post_match_expired");
    CHECK(fixture.command(2, {{"type", "activity_leave"}}));
    select(1, "stay");
    const auto first = fixture.last_control(1, "lobby_state").at("lobby");
    CHECK(first.at("invite_only") == true && first.at("players") == 1 && fixture.server.public_lobbies().empty());
    CHECK(fixture.last_control(1, "post_match_done").at("next") == "lobby");
    select(2, "stay");
    const auto both = fixture.last_control(2, "lobby_state").at("lobby");
    CHECK(both.at("id") == first.at("id") && both.at("players") == 2);
    CHECK(fixture.server.session(1)->activity == 1 && fixture.server.session(2)->activity == 1);
    select(3, "play");
    CHECK(fixture.last_control(3, "post_match_done").at("next") == "search");
    CHECK(fixture.server.public_match_eligible(3));
    select(4, "roam");
    CHECK(fixture.last_control(4, "post_match_done").at("next") == "roam");
    CHECK(fixture.server.session(4)->activity == 1 && fixture.server.player_count() == 5);
    select(4, "stay");
    CHECK(fixture.last_control(4, "post_match_error").at("error") == "post_match_expired");
    const auto lobby = both.at("id");
    const Json start{{"type", "lobby_start"}, {"lobby", lobby}, {"settings_revision", 1}};
    CHECK(fixture.command(1, start));
    CHECK(fixture.last_control(1, "lobby_error").at("error") == "lobby_not_ready");
    for (const auto participant : {1u, 2u}) {
        CHECK(fixture.command(participant, {{"type", "lobby_ready"}, {"lobby", lobby},
            {"settings_revision", 1}, {"ready", true}}));
    }
    CHECK(fixture.command(1, start));
    const auto repeat = fixture.server.session(1)->activity;
    CHECK(repeat > *activity && repeat == fixture.server.session(2)->activity);
    CHECK(fixture.server.session(3)->activity == 1 && fixture.server.session(4)->activity == 1);
    select(2, "roam");
    CHECK(fixture.last_control(2, "post_match_error").at("error") == "post_match_expired");
    CHECK(fixture.server.session(2)->activity == repeat);
}

void custom_rematch_retains_settings_and_requires_owner_start() {
    ServerFixture fixture;
    const std::array roster{1u, 2u};
    for (const auto connection : roster) fixture.join(connection);
    CHECK(fixture.command(1, {{"type", "lobby_create"}, {"settings", lobby_settings("Original")}}));
    const auto lobby = fixture.last_control(1, "lobby_state").at("lobby").at("id");
    CHECK(fixture.command(2, {{"type", "lobby_join"}, {"lobby", lobby}}));
    const auto ready = [&](Connection connection) {
        CHECK(fixture.command(connection, {{"type", "lobby_ready"}, {"lobby", lobby},
            {"settings_revision", 1}, {"ready", true}}));
    };
    ready(1);
    ready(2);
    const Json start{{"type", "lobby_start"}, {"lobby", lobby}, {"settings_revision", 1}};
    CHECK(fixture.command(1, start));
    const auto first = fixture.server.session(1)->activity;
    finish_team(fixture, first, roster);
    CHECK(fixture.command(1, {{"type", "post_match"}, {"match", first}, {"choice", "play"}}));
    const auto saved = fixture.last_control(1, "lobby_state").at("lobby");
    CHECK(saved.at("id") == lobby && saved.at("name") == "Original" && saved.at("capacity") == 3);
    CHECK(saved.at("members")[0].at("ready") == true && saved.at("members")[1].at("ready") == false);
    CHECK(fixture.command(1, start));
    CHECK(fixture.last_control(1, "lobby_error").at("error") == "lobby_not_ready");
    CHECK(fixture.command(2, {{"type", "post_match"}, {"match", first}, {"choice", "stay"}}));
    ready(2);
    CHECK(fixture.command(2, start));
    CHECK(fixture.last_control(2, "lobby_error").at("error") == "lobby_owner_required");
    CHECK(fixture.command(1, start));
    const auto repeat = fixture.server.session(1)->activity;
    CHECK(repeat > first && repeat == fixture.server.session(2)->activity);
    finish_team(fixture, repeat, roster);
    fixture.now += 90.;
    fixture.server.tick(fixture.now);
    CHECK(fixture.last_control(1, "post_match_clear").at("match") == repeat);
    CHECK(fixture.command(1, {{"type", "post_match"}, {"match", repeat}, {"choice", "roam"}}));
    CHECK(fixture.last_control(1, "post_match_error").at("error") == "post_match_expired");
    CHECK(fixture.server.session(1)->activity == repeat);
}

void failed_load_keeps_sessions_and_rejects_obsolete_invitation_packets() {
    ServerFixture fixture;
    const std::array roster{1u, 2u};
    for (const auto connection : {1u, 2u, 3u}) fixture.join(connection);
    const auto failed = fixture.server.start_match(Mode::team, Route::single, 0, roster, fixture.now);
    CHECK(failed);
    const auto late = activity_control(fixture.server.session(2)->generation,
        {{"type", "level_loaded"}, {"sequence", 1}, {"error", ""}}).value();
    CHECK(fixture.command(1, {{"type", "level_loaded"}, {"sequence", 1}, {"error", "Level unavailable"}}));
    fixture.server.tick(fixture.now);
    CHECK(!fixture.server.room(*failed)->match_active());
    CHECK(fixture.server.room(*failed)->match_finished());
    for (const auto connection : roster) {
        CHECK(fixture.last_control(connection, "post_match_ready").at("match") == *failed);
        CHECK(fixture.command(connection, {{"type", "free_roam"}}));
        CHECK(fixture.server.session(connection)->activity == 1);
    }
    CHECK(fixture.server.player_count() == 3);
    const auto next = fixture.server.start_match(Mode::team, Route::single, 0, roster, fixture.now);
    CHECK(next && *next != *failed);
    fixture.network.sent.clear();
    CHECK(fixture.server.receive(2, late, fixture.now));
    CHECK(fixture.network.sent.empty());
    CHECK(fixture.server.session(3)->activity == 1);
    CHECK(fixture.server.room(*next)->round().phase == Phase::idle);
}

void cancelled_lobby_can_close_and_recreate_on_the_same_sessions() {
    ServerFixture fixture;
    for (const auto connection : {1u, 2u}) fixture.join(connection, true);
    CHECK(fixture.command(1, {{"type", "lobby_create"}, {"settings", lobby_settings("Before cancellation")}, {"lobby_request", 11}}));
    const auto first = fixture.last_control(1, "lobby_state");
    const auto lobby = first.at("lobby").at("id");
    CHECK(first.at("lobby_request") == 11);
    CHECK(fixture.command(2, {{"type", "lobby_join"}, {"lobby", lobby}, {"lobby_request", 12}}));
    CHECK(fixture.last_control(2, "lobby_state").at("lobby_request") == 12);
    CHECK(!fixture.last_control(1, "lobby_state").contains("lobby_request"));
    for (const auto connection : {1u, 2u}) {
        CHECK(fixture.command(connection, {{"type", "lobby_ready"}, {"lobby", lobby},
            {"settings_revision", 1}, {"ready", true}}));
    }
    CHECK(fixture.command(1, {{"type", "lobby_start"}, {"lobby", lobby}, {"settings_revision", 1}}));
    const auto failed = fixture.server.session(1)->activity;
    const auto late = activity_control(fixture.server.session(2)->generation,
        {{"type", "lobby_join"}, {"lobby", lobby}, {"lobby_request", 13}}).value();
    CHECK(fixture.command(1, {{"type", "level_loaded"}, {"sequence", 1}, {"error", "Level unavailable"}}));
    fixture.server.tick(fixture.now);
    for (const auto connection : {1u, 2u}) {
        CHECK(fixture.last_control(connection, "post_match_ready").at("match") == failed);
        CHECK(fixture.command(connection, {{"type", "activity_leave"}}));
    }
    fixture.server.tick(fixture.now);
    CHECK(fixture.command(1, {{"type", "lobby_close"}, {"lobby", lobby}}));
    CHECK(fixture.last_control(2, "post_match_clear").at("match") == failed);
    CHECK(fixture.command(2, {{"type", "lobby_create"}, {"settings", lobby_settings("After cancellation")}, {"lobby_request", 14}}));
    const auto next = fixture.last_control(2, "lobby_state").at("lobby").at("id");
    CHECK(next != lobby);
    CHECK(fixture.server.receive(2, late, fixture.now));
    const auto stale = fixture.last_control(2, "lobby_error");
    CHECK(stale.at("lobby_request") == 13 && stale.at("error") == "lobby_session_changed");
    CHECK(activity_generation(stale) == fixture.server.session(2)->generation);
    CHECK(fixture.command(1, {{"type", "lobby_join"}, {"lobby", lobby}, {"lobby_request", 15}}));
    CHECK(fixture.last_control(1, "lobby_error").at("error") == "lobby_unavailable");
    CHECK(fixture.command(1, {{"type", "lobby_join"}, {"lobby", next}, {"lobby_request", 16}}));
    const auto joined = fixture.last_control(1, "lobby_state");
    CHECK(joined.at("lobby_request") == 16 && joined.at("lobby").at("players") == 2);
    CHECK(fixture.server.player_count() == 2);
}

}

namespace sessions {
using namespace multiplayer;

namespace {

void admission_does_not_create_gameplay_membership() {
    ServerSessions sessions(2);
    CHECK(sessions.admit(10, "player-a", 0) == SessionAdmission::accepted);
    const auto* session = sessions.find(10);
    CHECK(session && session->identity == "player-a" && session->player == 2);
    CHECK(!session->activity && !session->state && session->generation == 0);
    CHECK(sessions.size() == 1);
}

void reconnect_retains_identity_without_duplicating_a_live_player() {
    ServerSessions sessions(2);
    CHECK(sessions.admit(10, "player-a", 0) == SessionAdmission::accepted);
    const auto player = sessions.find(10)->player;
    CHECK(sessions.admit(11, "player-a", 0) == SessionAdmission::duplicate_identity);
    CHECK(sessions.size() == 1);
    sessions.disconnected(10);
    sessions.disconnected(10);
    CHECK(!sessions.find(10) && sessions.size() == 0);
    CHECK(sessions.admit(11, "player-a", 0) == SessionAdmission::accepted);
    CHECK(sessions.find(11)->player == player);
    CHECK(sessions.admit(12, "player-b", 0) == SessionAdmission::accepted);
    CHECK(sessions.find(12)->player != player);
}

void connection_capacity_and_input_validation_are_independent_of_activity() {
    ServerSessions sessions(1);
    CHECK(sessions.admit(0, "player-a", 0) == SessionAdmission::invalid);
    CHECK(sessions.admit(1, "", 0) == SessionAdmission::invalid);
    CHECK(sessions.admit(1, "../player", 0) == SessionAdmission::invalid);
    CHECK(sessions.admit(1, "player-a", 256) == SessionAdmission::invalid);
    CHECK(sessions.admit(1, "player-a", 0) == SessionAdmission::accepted);
    CHECK(sessions.admit(2, "player-b", 0) == SessionAdmission::full);
    sessions.disconnected(1);
    CHECK(sessions.admit(2, "player-b", 0) == SessionAdmission::accepted);
    CHECK(sessions.find(2)->player == 3);
}

}

int run() {
    return run_tests({admission_does_not_create_gameplay_membership,
        reconnect_retains_identity_without_duplicating_a_live_player,
        connection_capacity_and_input_validation_are_independent_of_activity});
}
}

int main() {
    const auto sessions_result = sessions::run();
    return (run_tests({menu_population_tracks_public_players_without_reopening_the_selector,
        same_map_matches_free_roam_and_menu_are_independent,
        delayed_previous_activity_packets_cannot_change_the_new_game,
        invalid_rosters_and_active_match_reassignment_preserve_membership,
        rejected_hunter_actions_preserve_the_match,
        online_infection_requires_four_compatible_players_and_a_single_map,
        infection_uses_a_separate_activity_for_compatible_players,
        envelopes_validate_size_generation_and_preserve_the_payload,
        invited_menu_players_remain_assigned_until_the_first_level_or_real_departure,
        team_continues_after_each_departure_path_and_reconnect_cannot_reenter,
        lobbies_authorize_settings_and_start_independent_matches,
        lobby_readiness_counts_selected_players_in_each_mode,
        unready_members_do_not_join_or_interrupt_the_selected_match,
        lobby_duration_is_validated_and_enforced_by_the_server,
        late_finishers_keep_their_attempt_and_score,
        infection_lobby_validates_capacity_and_retains_its_result_for_rematch,
        empty_lobbies_expire_and_creation_stays_bounded,
        empty_lobby_codes_cannot_reclaim_ownership_before_expiry,
        missing_activity_rooms_reject_stale_state_without_dereferencing_them,
        explicit_owner_close_revokes_membership_and_invites_without_disconnect,
        private_codes_are_owner_only_and_rotation_revokes_access,
        post_match_group_requires_each_player_to_opt_in,
        custom_rematch_retains_settings_and_requires_owner_start,
        failed_load_keeps_sessions_and_rejects_obsolete_invitation_packets,
        cancelled_lobby_can_close_and_recreate_on_the_same_sessions})) | sessions_result;
}