#include "online.hpp"
#include "network/online_request.hpp"
#include "network/quic.hpp"
#include "../test.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <memory>
#include <sstream>
#include <thread>

using namespace multiplayer;

namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr std::string_view endpoint = "127.0.0.1:27876";
constexpr std::string_view host = "127.0.0.1:27876";
constexpr uint64_t unix_time = 2000000000;

void deliver(OnlineServer& server, Connection connection, std::string_view bytes) {
    const auto message = read_control(bytes);
    const auto* player = server.gameplay().session(connection);
    if (!player || (message && message->value("type", Json{}) == "online_hello")) {
        server.message(connection, bytes);
        return;
    }
    const auto packet = activity_request(player->generation, bytes);
    server.message(connection, packet.value_or(std::string(bytes)));
}

OnlineNode node() {
    return {"eu-1", "eu", "alpha", *parse_node_key(std::string(64, 'b')), max_players, std::string(32, 'b')};
}

std::string ticket(const OnlineNode& room, unsigned ordinal, uint64_t expiration = unix_time + 55,
                   unsigned nonce_ordinal = 0, std::string encoded_name = {}) {
    std::stringstream nonce;
    nonce << std::hex << std::setw(32) << std::setfill('0') << (nonce_ordinal ? nonce_ordinal : ordinal);
    auto value = "v3." + room.node + "." + room.room + "." + std::to_string(protocol_version)
        + "." + std::string(online_build) + "." + std::string(online_resources) + ".tester-" + std::to_string(ordinal) + "." + std::to_string(expiration) + "." + room.instance + "." + nonce.str();
    if (!encoded_name.empty()) value += "." + encoded_name;
    return value + "." + authenticate(room.key, value);
}

void tickets() {
    auto room = node();
    TicketVerifier verifier(room);
    const auto legacy_identity = verifier.consume(ticket(room, 1), unix_time);
    CHECK(legacy_identity && legacy_identity->player == "tester-1" && legacy_identity->nickname.empty());
    CHECK(!verifier.consume(ticket(room, 1), unix_time));
    auto legacy = ticket(room, 5);
    const auto current_protocol = "." + std::to_string(protocol_version) + ".";
    const auto legacy_protocol = "." + std::to_string(protocol_version - 1) + ".";
    legacy.replace(legacy.find(current_protocol), current_protocol.size(), legacy_protocol);
    legacy.resize(legacy.size() - 65);
    legacy += "." + authenticate(room.key, legacy);
    CHECK(!verifier.consume(legacy, unix_time));
    const auto accepted = verifier.consume(ticket(room, 5), unix_time);
    CHECK(accepted && accepted->player == "tester-5");
    auto signed_name = ticket(room, 8, unix_time + 55, 8, "d098d0b32e31");
    auto tampered = signed_name;
    tampered.at(tampered.rfind('.') - 1) = '2';
    CHECK(!verifier.consume(tampered, unix_time));
    const auto named = verifier.consume(signed_name, unix_time);
    CHECK(named && named->nickname == "\xd0\x98\xd0\xb3.1");
    CHECK(!verifier.consume(signed_name, unix_time));
    CHECK(!verifier.consume(ticket(room, 9, unix_time + 55, 9, "abc"), unix_time));
    CHECK(!verifier.consume(ticket(room, 2, unix_time - 1), unix_time));
    CHECK(!verifier.consume(ticket(room, 2, unix_time + 66), unix_time));
    auto changed = ticket(room, 3);
    changed.back() = changed.back() == 'a' ? 'b' : 'a';
    CHECK(!verifier.consume(changed, unix_time));
    auto other = room;
    other.room = "other";
    CHECK(!verifier.consume(ticket(other, 3), unix_time));
    other = room;
    other.node = "eu-2";
    CHECK(!verifier.consume(ticket(other, 3), unix_time));
    other = room;
    other.instance = std::string(32, 'c');
    CHECK(!verifier.consume(ticket(other, 3), unix_time));
    for (const auto identity : {online_build, online_resources}) {
        auto incompatible = ticket(room, 4);
        incompatible.replace(incompatible.find(identity), identity.size(), std::string(64, '0'));
        incompatible.resize(incompatible.size() - 65);
        incompatible += "." + authenticate(room.key, incompatible);
        CHECK(!verifier.consume(incompatible, unix_time));
    }
}

class RoomTransport final : public Transport {
public:
    bool send(Connection connection, std::string_view bytes, bool reliable) override {
        if (!send_peer) return false;
        if (!reliable) ++datagrams;
        if (const auto message = read_control(bytes)) messages.emplace_back(connection, *message);
        if (const auto message = read_control(bytes); message && message->at("type") == "one_life") {
            snapshot = message->at("state");
        }
        return true;
    }

    void close(Connection connection, const char* reason) override {
        closed = connection;
        close_reason = reason;
    }

    bool admit(Connection) override { return admit_peer; }

    bool admit_peer = true;
    bool send_peer = true;
    unsigned datagrams{};
    Json snapshot;
    Connection closed{};
    std::string close_reason;
    std::vector<std::pair<Connection, Json>> messages;
};

void admission_name_overrides_client_state() {
    RoomTransport transport;
    OnlineServer server(transport, node());
    server.set_time(1., unix_time);
    server.connected(1);
    deliver(server, 1, control({{"type", "online_hello"}, {"a", 0},
        {"ticket", ticket(node(), 1, unix_time + 55, 1, "52756e6e65722e31")}}));
    CHECK(transport.messages.back().second.at("nickname") == "Runner.1");
    PlayerState state;
    state.menu = true;
    for (const auto name : {"Player 123456", "Impostor"}) {
        state.name = name;
        ++state.epoch;
        deliver(server, 1, control({{"type", "state"}, {"state", write_state(state)}}));
        CHECK(server.gameplay().session(1)->state->name == "Runner.1");
    }
}

void authenticated_menu_presence_is_independent_of_gameplay_membership() {
    RoomTransport transport;
    OnlineServer server(transport, node());
    server.set_time(1., unix_time);
    const auto authenticate_player = [&](Connection connection, unsigned nonce) {
        server.connected(connection);
        deliver(server, connection, control({{"type", "online_hello"},
            {"ticket", ticket(node(), 1, unix_time + 55, nonce)}, {"a", 0}}));
    };
    authenticate_player(10, 10);
    CHECK(server.player_count() == 1 && server.gameplay().public_room().player_count() == 0 && !transport.closed);
    CHECK(transport.messages.back().second.at("type") == "welcome");
    const auto identity = transport.messages.back().second.at("player");
    PlayerState state;
    state.name = "Session player";
    state.menu = true;
    const auto advertise = [&] {
        ++state.epoch;
        deliver(server, 10, control({{"type", "state"}, {"state", write_state(state)}}));
    };
    advertise();
    deliver(server, 10, control({{"type", "time_ping"}, {"token", 1}}));
    CHECK(transport.messages.back().second.at("type") == "time_pong");
    CHECK(server.player_count() == 1 && server.gameplay().public_room().player_count() == 0);
    for (unsigned cycle = 0; cycle != 3; ++cycle) {
        server.set_time(2. + cycle, unix_time);
        state.menu = false;
        state.level = level_key(0);
        state.level_hash = digest(state.level);
        advertise();
        CHECK(server.gameplay().public_room().player_count() == 1 && !transport.closed);
        const auto welcome = std::ranges::find_if(transport.messages.rbegin(), transport.messages.rend(),
            [](const auto& entry) { return entry.second.value("type", Json{}) == "welcome"; });
        CHECK(welcome != transport.messages.rend() && welcome->second.at("player") == identity);
        state.menu = true;
        state.level.clear();
        state.level_hash = digest("");
        advertise();
        CHECK(server.player_count() == 1 && server.gameplay().public_room().player_count() == 0 && !transport.closed);
    }
    deliver(server, 10, control({{"type", "activity_leave"}}));
    deliver(server, 10, control({{"type", "activity_leave"}}));
    CHECK(server.player_count() == 1 && server.gameplay().public_room().player_count() == 0 && !transport.closed);
    server.disconnected(10);
    CHECK(!server.player_count());
    authenticate_player(11, 11);
    CHECK(server.player_count() == 1 && transport.messages.back().second.at("player") == identity);
}

void online_lobby_commands_are_scoped_to_authenticated_sessions() {
    RoomTransport transport;
    OnlineServer server(transport, node());
    server.set_time(1., unix_time);
    server.connected(1);
    const Json create{{"type", "lobby_create"}, {"settings", {{"name", "Public practice"},
        {"mode", "one_life"}, {"route", "single"}, {"level", levels()[0]}, {"capacity", 4}, {"invite_only", false}}}};
    server.message(1, *activity_control(0, create));
    CHECK(transport.closed == 1 && server.player_count() == 0);

    server.connected(2);
    deliver(server, 2, control({{"type", "online_hello"}, {"ticket", ticket(node(), 1, unix_time + 55, 5)}, {"a", 0}}));
    CHECK(server.player_count() == 1);
    PlayerState menu;
    menu.name = "Owner";
    menu.menu = true;
    menu.level_control = true;
    deliver(server, 2, control({{"type", "state"}, {"state", write_state(menu)}}));
    deliver(server, 2, control(create));
    CHECK(transport.messages.back().first == 2);
    CHECK(transport.messages.back().second.at("type") == "lobby_state");
    const auto lobby = transport.messages.back().second.at("lobby");
    CHECK(lobby.at("owner") == server.gameplay().session(2)->player && lobby.at("players") == 1);
    CHECK(server.gameplay().public_room().player_count() == 0);
    deliver(server, 2, control({{"type", "lobby_list"}}));
    CHECK(transport.messages.back().second.at("type") == "lobby_directory");
    CHECK(transport.messages.back().second.at("lobbies")[0].at("id") == lobby.at("id"));
    CHECK(!transport.messages.back().second.at("lobbies")[0].contains("members"));
}

void reservations_hold_real_slots_and_only_start_the_accepted_roster() {
    auto configuration = node();
    configuration.capacity = 3;
    RoomTransport transport;
    OnlineServer server(transport, configuration);
    server.set_time(1., unix_time);
    PlayerState menu;
    menu.name = "Waiting";
    menu.menu = true;
    menu.level_control = true;
    const auto join = [&](unsigned ordinal) {
        server.connected(ordinal);
        deliver(server, ordinal, control({{"type", "online_hello"}, {"ticket", ticket(configuration, ordinal)}, {"a", 0}}));
    };
    const auto ready = [&](Connection connection) {
        deliver(server, connection, control({{"type", "state"}, {"state", write_state(menu)}}));
    };
    join(1);
    ready(1);
    Json claim{{"id", std::string(32, 'a')}, {"instance", configuration.instance}, {"mode", "versus"},
        {"level", levels()[0]}, {"expires", unix_time + 30}, {"players", {"tester-1", "tester-2"}}, {"start", false}};
    for (const auto unsupported : {"free_roam", "team", "unsupported"}) {
        auto rejected = claim;
        rejected["mode"] = unsupported;
        server.apply_reservation(rejected);
        CHECK(server.reservation_status().is_null() && server.gameplay().activity_count() == 1);
    }
    auto undersized = claim;
    undersized["mode"] = "infection";
    undersized["players"] = {"tester-1"};
    server.apply_reservation(undersized);
    CHECK(server.reservation_status().is_null() && server.gameplay().activity_count() == 1);
    server.apply_reservation(claim);
    CHECK(server.reservation_status().at("state") == "held");
    join(3);
    ready(3);
    join(4);
    CHECK(transport.closed == 4 && server.player_count() == 2);
    join(2);
    CHECK(server.player_count() == 3);
    server.tick(2., unix_time + 1);
    CHECK(server.gameplay().activity_count() == 1 && server.reservation_status().at("state") == "held");
    claim["start"] = true;
    server.apply_reservation(claim);
    server.tick(2.1, unix_time + 1);
    CHECK(server.gameplay().activity_count() == 1);
    ready(2);
    server.tick(2.2, unix_time + 1);
    CHECK(server.reservation_status().at("state") == "started");
    const auto activity = server.gameplay().session(1)->activity;
    CHECK(activity > 1 && server.gameplay().session(2)->activity == activity && server.gameplay().session(3)->activity == 0);
    server.apply_reservation(claim);
    server.tick(2.3, unix_time + 1);
    CHECK(server.gameplay().activity_count() == 2);
    server.apply_reservation({});
    CHECK(server.reservation_status().is_null() && server.gameplay().room(activity)->match_active());
}

void expired_or_foreign_reservations_do_not_block_ordinary_admission() {
    auto configuration = node();
    configuration.capacity = 2;
    RoomTransport transport;
    OnlineServer server(transport, configuration);
    server.set_time(1., unix_time);
    const auto join = [&](unsigned ordinal) {
        server.connected(ordinal);
        deliver(server, ordinal, control({{"type", "online_hello"},
            {"ticket", ticket(configuration, ordinal)}, {"a", 0}}));
    };
    Json claim{{"id", std::string(32, 'a')}, {"instance", std::string(32, 'f')}, {"mode", "versus"},
        {"level", levels()[0]}, {"expires", unix_time + 5}, {"players", {"tester-1", "tester-2"}}, {"start", false}};
    server.apply_reservation(claim);
    CHECK(server.reservation_status().is_null());
    claim["instance"] = configuration.instance;
    server.apply_reservation(claim);
    CHECK(server.reservation_status().at("state") == "held");
    join(3);
    CHECK(transport.closed == 3 && server.player_count() == 0);
    server.tick(6., unix_time + 5);
    CHECK(server.reservation_status().is_null());
    join(4);
    CHECK(server.player_count() == 1);
}

void matchmaking_departures_count_only_after_release_and_ignore_service_removal() {
    enum class Departure { menu, peer, lost, service, ban, countdown, custom, finished };
    for (const auto how : {Departure::menu, Departure::peer, Departure::lost, Departure::service, Departure::ban,
                           Departure::countdown, Departure::custom, Departure::finished}) {
        RoomTransport transport;
        OnlineServer server(transport, node());
        server.set_time(1., unix_time);
        server.apply_departure_policy(true, {}, {});
        const std::array<Connection, 3> roster{1, 2, 3};
        PlayerState state;
        state.name = "Competitive player";
        state.level = level_key(0);
        state.level_hash = digest(state.level);
        state.one_life = state.level_control = true;
        state.epoch = 1;
        for (const auto connection : roster) {
            server.connected(connection);
            deliver(server, connection, control({{"type", "online_hello"},
                {"ticket", ticket(node(), connection)}, {"a", 0}}));
            deliver(server, connection, control({{"type", "state"}, {"state", write_state(state)}}));
        }
        const auto format = how == Departure::custom ? MatchFormat::route : MatchFormat::series;
        const auto activity = server.gameplay().start_match(Mode::one_life, Route::single, 0, roster, 2., format);
        CHECK(activity);
        for (const auto connection : roster)
            deliver(server, connection, control({{"type", "level_loaded"}, {"sequence", 1}, {"error", ""}}));
        server.tick(2.1, unix_time + 1);
        auto& room = *server.gameplay().room(*activity);
        CHECK(room.round().phase == Phase::countdown);
        for (const auto connection : roster)
            deliver(server, connection, control({{"type", "one_life_event"},
                {"round", room.round().round}, {"kind", "prepared"}}));
        const auto started = room.round().start_at;
        if (how != Departure::countdown) {
            server.tick(started, unix_time + 2);
            CHECK(room.round().phase == Phase::running);
            for (const auto connection : roster)
                deliver(server, connection, control({{"type", "one_life_event"},
                    {"round", room.round().round}, {"kind", "released"}}));
        }
        if (how == Departure::finished) {
            server.tick(started + 331., unix_time + 333);
            CHECK(room.match_finished());
        }
        if (how == Departure::menu) {
            state.menu = true;
            state.level.clear();
            state.level_hash = digest("");
            ++state.epoch;
            deliver(server, 1, control({{"type", "state"}, {"state", write_state(state)}}));
            CHECK(server.gameplay().session(1)->activity == 0);
            CHECK(server.active_players()[0].at("eligible") == false);
        } else if (how == Departure::ban) {
            server.ban("tester-1");
        } else {
            const auto origin = how == Departure::service ? DisconnectOrigin::service
                : how == Departure::lost ? DisconnectOrigin::transport : DisconnectOrigin::peer;
            server.disconnected(1, {}, origin);
        }
        server.disconnected(1, {}, DisconnectOrigin::peer);
        const auto reports = server.departure_reports();
        const bool penalized = how == Departure::menu || how == Departure::peer || how == Departure::lost;
        CHECK(reports.size() == (penalized ? 1u : 0u));
        if (penalized) {
            CHECK(reports[0].at("player") == "tester-1" && reports[0].at("occurred_at") == unix_time + 2);
            OnlineServer restarted(transport, node());
            restarted.restore_departures(reports);
            CHECK(restarted.departure_reports() == reports);
            restarted.apply_departure_policy(true, Json::array({reports[0].at("id")}), {});
            CHECK(restarted.departure_reports().empty());
        }
    }
}

void session_control_delivery_failure_releases_admission() {
    for (const auto type : {"time_ping", "activity_leave"}) {
        RoomTransport transport;
        OnlineServer server(transport, node());
        server.set_time(1., unix_time);
        server.connected(1);
        deliver(server, 1, control({{"type", "online_hello"}, {"ticket", ticket(node(), 1)}, {"a", 0}}));
        CHECK(server.player_count() == 1 && !transport.closed);
        transport.send_peer = false;
        deliver(server, 1, control({{"type", type}, {"token", 1}}));
        CHECK(server.player_count() == 0 && server.gameplay().public_room().player_count() == 0 && transport.closed == 1);
        CHECK(transport.close_reason.starts_with("Reliable"));
    }
}

void admission_requires_a_transport_slot() {
    RoomTransport transport;
    OnlineServer server(transport, node());
    server.set_time(1., unix_time);
    server.connected(1);
    transport.admit_peer = false;
    deliver(server, 1, control({{"type", "online_hello"}, {"ticket", ticket(node(), 1)}, {"a", 0}}));
    CHECK(server.player_count() == 0 && transport.closed == 1);

    transport.admit_peer = true;
    server.connected(2);
    deliver(server, 2, control({{"type", "online_hello"}, {"ticket", ticket(node(), 2)}, {"a", 0}}));
    CHECK(server.player_count() == 1 && transport.closed == 1);
}

void admission_distinguishes_a_previous_identity_from_closed_and_full_rooms() {
    RoomTransport transport;
    auto config = node();
    config.capacity = 2;
    OnlineServer server(transport, config);
    server.set_time(1., unix_time);
    const auto join = [&](Connection connection, unsigned player, unsigned nonce) {
        deliver(server, connection, control({{"type", "online_hello"}, {"ticket", ticket(config, player, unix_time + 55, nonce)}, {"a", 0}}));
    };
    server.connected(1);
    join(1, 1, 1);
    server.connected(2);
    join(2, 1, 2);
    CHECK(transport.closed == 2 && transport.close_reason == "Online identity is already connected");
    CHECK(server.player_count() == 1);
    server.connected(3);
    server.connected(4);
    join(3, 3, 3);
    join(4, 4, 4);
    CHECK(transport.closed == 4 && transport.close_reason == "Room full");
    CHECK(server.player_count() == 2);
    server.disconnected(1);
    server.connected(5);
    join(5, 1, 5);
    CHECK(server.player_count() == 2);
    server.disconnected(3);
    server.connected(6);
    server.accepting(false);
    join(6, 6, 6);
    CHECK(transport.closed == 6 && transport.close_reason == "Room admission closed");
    CHECK(server.player_count() == 1);
}

void obsolete_hunter_replies_do_not_disconnect_a_player() {
    RoomTransport transport;
    OnlineServer server(transport, node());
    server.set_time(1., unix_time);
    server.connected(1);
    deliver(server, 1, control({{"type", "online_hello"}, {"ticket", ticket(node(), 1)}, {"a", 0}}));
    CHECK(server.player_count() == 1);
    for (unsigned sequence = 1; sequence <= 15; ++sequence) {
        server.set_time(1. + sequence, unix_time);
        deliver(server, 1, control({{"type", "one_life_event"}, {"round", sequence},
                                  {"kind", "shot_fire"}, {"occurred_at", 1. + sequence}, {"elapsed", 1}}));
    }
    CHECK(server.player_count() == 1 && transport.closed == 0);
}

void reordered_pose_epochs_do_not_disconnect_a_player() {
    RoomTransport transport;
    OnlineServer server(transport, node());
    server.set_time(1., unix_time);
    PlayerState state;
    state.name = "Tester";
    state.level = level_key(0);
    state.level_hash = digest(state.level);
    state.epoch = 1;
    state.mesh = Json{{"count", 1}, {"triangles", Json::array()}, {"capsules", Json::array()}};
    state.mesh_hash = digest(control(*state.mesh));
    for (const auto connection : {1u, 2u}) {
        server.connected(connection);
        deliver(server, connection, control({{"type", "online_hello"}, {"ticket", ticket(node(), connection)}, {"a", 0}}));
        deliver(server, connection, control({{"type", "state"}, {"state", write_state(state)}}));
    }
    Pose pose;
    pose.player = 2;
    pose.sequence = 1;
    pose.stamp = 1.;
    pose.level = state.level_hash;
    pose.mesh = state.mesh_hash;
    pose.vertices = {{1., 1.}};
    const auto send_pose = [&] { deliver(server, 1, encode_pose(pose).value()); };
    for (unsigned sequence = 1; sequence <= 15; ++sequence) {
        server.set_time(1. + sequence * .1, unix_time);
        pose.epoch = 2;
        send_pose();
    }
    CHECK(server.gameplay().public_room().player_count() == 2 && !transport.closed && !transport.datagrams);
    state.epoch = 2;
    deliver(server, 1, control({{"type", "state"}, {"state", write_state(state)}}));
    for (unsigned sequence = 1; sequence <= 15; ++sequence) {
        server.set_time(3. + sequence * .1, unix_time);
        pose.epoch = 1;
        send_pose();
    }
    CHECK(server.gameplay().public_room().player_count() == 2 && !transport.closed && !transport.datagrams);
    pose.epoch = 2;
    send_pose();
    CHECK(transport.datagrams == 1 && !transport.closed);
    for (unsigned sequence = 1; sequence <= 12; ++sequence) {
        server.set_time(5. + sequence * .1, unix_time);
        pose.player = 3;
        pose.epoch = 1;
        send_pose();
    }
    CHECK(transport.closed == 1 && server.gameplay().public_room().player_count() == 1 && transport.datagrams == 1);
}

void hunter_round_transitions_keep_online_players_connected() {
    RoomTransport transport;
    OnlineServer server(transport, node());
    auto& room = server.gameplay().public_room();
    const auto level = level_key(0);
    const auto send = [&](Connection connection, const Json& message) {
        deliver(server, connection, control(message));
    };
    const auto join = [&](Connection connection, const std::string& credential) {
        server.connected(connection);
        send(connection, {{"type", "online_hello"}, {"ticket", credential}, {"a", 0}});
    };
    PlayerState player;
    player.name = "Tester";
    player.level = level;
    player.level_hash = digest(level);
    player.one_life = player.hunter = player.level_control = true;
    player.epoch = 1;

    server.tick(1., unix_time);
    for (const auto connection : {1u, 2u}) {
        join(connection, ticket(node(), connection));
        send(connection, {{"type", "state"}, {"state", write_state(player)}});
    }
    CHECK(room.player_count() == 2 && room.select_match(Mode::hunter, Route::single, 0, 1.));

    PlayerId previous_hunter{};
    for (unsigned round = 1; round <= 3; ++round) {
        const double loaded = 20. * round;
        server.tick(loaded, unix_time);
        for (const auto connection : {1u, 2u}) {
            send(connection, {{"type", "level_loaded"}, {"sequence", round}, {"error", ""}});
        }
        server.tick(loaded, unix_time);
        CHECK(room.round().phase == Phase::countdown && room.round().round == round);
        const auto hunter = room.round().hunter;
        CHECK(hunter != previous_hunter);
        previous_hunter = hunter;
        const Connection runner_connection = hunter == 2 ? 2 : 1;
        for (const auto connection : {1u, 2u}) {
            send(connection, {{"type", "one_life_event"}, {"kind", "prepared"}, {"round", round}});
        }
        server.tick(loaded + countdown_seconds, unix_time);
        send(runner_connection, {{"type", "one_life_event"}, {"kind", "released"}, {"round", round}});
        const auto finish = loaded + countdown_seconds + hunter_delay + .1;
        server.tick(finish, unix_time);
        send(hunter - 1, {{"type", "one_life_event"}, {"kind", "released"}, {"round", round}});
        auto terminal = Json{{"type", "one_life_event"}, {"kind", round == 2 ? "dead" : "finished"},
                             {"round", round}, {"epoch", player.epoch}, {"occurred_at", finish}, {"elapsed", hunter_delay + .1}};
        send(runner_connection, terminal);
        CHECK(room.round().phase == Phase::running);
        HunterSample evidence;
        evidence.session = transport.snapshot.at("session").get<std::string>();
        evidence.round = round;
        evidence.epoch = player.epoch;
        evidence.pose = {1, finish, {100., 100.}, 1};
        evidence.rules = CatchRules{};
        evidence.contacts.push_back(evidence.pose);
        deliver(server, runner_connection, encode_hunter_sample(evidence).value());
        for (const auto& invalid : {Json{{"epoch", 2}}, Json{{"occurred_at", finish + 1}},
                                   Json{{"elapsed", 100}}, Json{{"elapsed", -1}}}) {
            auto forged = terminal;
            forged.update(invalid);
            send(runner_connection, forged);
            CHECK(room.round().phase == Phase::running);
        }
        send(runner_connection, terminal);
        CHECK(room.round().phase == Phase::stopping && room.round().outcome == Outcome::runners_done);
        CHECK(room.round().players.at(static_cast<PlayerId>(runner_connection + 1)).life == (round == 2 ? Life::dead : Life::finished));
        send(runner_connection, terminal);
        CHECK(room.round().phase == Phase::stopping);

        const auto session = transport.snapshot.at("session").get<std::string>();
        for (const auto connection : {1u, 2u}) {
            for (unsigned sequence = 1; sequence <= 4; ++sequence) {
                HunterSample late;
                late.session = session;
                late.round = round;
                late.epoch = player.epoch;
                late.pose = {sequence, finish - .03, {100., 100.}, 0};
                deliver(server, connection, encode_hunter_sample(late).value());
            }
        }
        CHECK(!transport.closed);
        server.tick(finish + 1.6, unix_time);
        CHECK(room.round().phase == Phase::results);
        CHECK(room.restart_match(finish + 2.8));
        CHECK(room.round().phase == Phase::idle);
    }

    server.tick(80., unix_time);
    for (const auto connection : {1u, 2u}) {
        send(connection, {{"type", "level_loaded"}, {"sequence", 4}, {"error", ""}});
    }
    server.tick(80., unix_time);
    CHECK(room.round().phase == Phase::countdown);
    PlayerState menu;
    menu.name = player.name;
    menu.menu = true;
    menu.epoch = 2;
    const auto menu_outcome = room.round().hunter == 2 ? Outcome::hunter_left : Outcome::runners_done;
    send(1, {{"type", "state"}, {"state", write_state(menu)}});
    CHECK(room.round().phase == Phase::stopping && room.round().outcome == menu_outcome);
    CHECK(room.round().players.at(2).life == Life::left && room.player_count() == 1 && server.player_count() == 2);

    server.disconnected(1);
    CHECK(room.player_count() == 1);
    join(3, ticket(node(), 1, unix_time + 55, 3));
    CHECK(room.player_count() == 1 && server.player_count() == 2);
    send(3, {{"type", "state"}, {"state", write_state(player)}});
    server.tick(80.1, unix_time);
    CHECK(room.restart_match(82.2));
    for (const auto connection : {2u, 3u}) {
        send(connection, {{"type", "level_loaded"}, {"sequence", 5}, {"error", ""}});
    }
    server.tick(82.2, unix_time);
    CHECK(room.round().phase == Phase::countdown && room.round().round == 5);
    CHECK(room.round().players.contains(2) && !room.round().players.contains(4));

    const auto loss_outcome = room.round().hunter == 3 ? Outcome::hunter_left : Outcome::runners_done;
    for (unsigned count = 0; count < 12; ++count) deliver(server, 2, "VHS1");
    CHECK(transport.closed == 2 && transport.close_reason == "Too many invalid game messages");
    CHECK(room.round().phase == Phase::stopping && room.round().outcome == loss_outcome);
    CHECK(room.round().players.at(3).life == Life::left && room.player_count() == 1);
}

void hunter_contact_results_repeat_and_rotate_roles() {
    RoomTransport transport;
    OnlineServer server(transport, node());
    PlayerState player;
    player.name = "Tester";
    player.level = level_key(0);
    player.level_hash = digest(player.level);
    player.one_life = player.hunter = player.level_control = true;
    player.epoch = 1;
    server.set_time(1., unix_time);
    for (Connection connection : {1u, 2u}) {
        server.connected(connection);
        deliver(server, connection, control({{"type", "online_hello"}, {"ticket", ticket(node(), connection)}, {"a", 0}}));
        deliver(server, connection, control({{"type", "state"}, {"state", write_state(player)}}));
    }
    server.gameplay().public_room().schedule_match(Mode::hunter, Route::single, 0, 2);
    double loaded = 1.;
    PlayerId previous_hunter{};
    server.tick(loaded, unix_time);
    for (unsigned sequence = 1; sequence <= 2; ++sequence) {
        for (Connection connection : {1u, 2u})
            deliver(server, connection, control({{"type", "level_loaded"}, {"sequence", sequence}, {"error", ""}}));
        server.tick(loaded, unix_time);
        CHECK(server.gameplay().public_room().round().phase == Phase::countdown);
        const auto hunter = server.gameplay().public_room().round().hunter;
        CHECK(hunter != previous_hunter);
        previous_hunter = hunter;
        for (Connection connection : {1u, 2u})
            deliver(server, connection, control({{"type", "one_life_event"}, {"kind", "prepared"}, {"round", sequence}}));
        server.tick(loaded + countdown_seconds, unix_time);
        const Connection hunter_connection = hunter - 1;
        const Connection runner_connection = hunter_connection == 1 ? 2 : 1;
        deliver(server, runner_connection, control({{"type", "one_life_event"}, {"kind", "released"}, {"round", sequence}}));
        server.tick(loaded + countdown_seconds + hunter_delay, unix_time);
        deliver(server, hunter_connection, control({{"type", "one_life_event"}, {"kind", "released"}, {"round", sequence}}));
        const auto session = transport.snapshot.at("session").get<std::string>();
        double now = loaded + countdown_seconds + hunter_delay;
        for (unsigned tick = 1; tick <= 40 && server.gameplay().public_room().round().phase == Phase::running; ++tick) {
            now += 1. / 60;
            server.set_time(now, unix_time);
            for (Connection connection : {1u, 2u}) {
                HunterSample sample;
                sample.session = session;
                sample.round = sequence;
                sample.epoch = 1;
                sample.pose = {tick, now, {connection == hunter_connection ? 0. : 100., 0.}, 1};
                sample.rules = CatchRules{1000., 1. / 60., 10.};
                sample.contacts.push_back(sample.pose);
                deliver(server, connection, encode_hunter_sample(sample).value());
            }
            server.tick(now, unix_time);
        }
        CHECK(transport.snapshot.at("catch_radius") == 250.);
        CHECK(transport.snapshot.at("contact_seconds") == CatchRules{}.time);
        CHECK(now >= loaded + countdown_seconds + hunter_delay + .3);
        CHECK(server.gameplay().public_room().round().phase == Phase::stopping);
        CHECK(server.gameplay().public_room().round().outcome == Outcome::runners_done);
        server.tick(now + 1.5, unix_time);
        CHECK(server.gameplay().public_room().round().phase == Phase::results);
        const auto& match = transport.snapshot.at("match");
        CHECK(!match.contains("ends_at") && match.at("total") == 2);
        if (sequence == 1) {
            CHECK(match.at("phase") == "between");
            for (Connection connection : {1u, 2u})
                deliver(server, connection, control({{"type", "one_life_event"}, {"kind", "presented"}, {"round", sequence}}));
        } else {
            CHECK(match.at("outcome") == "series_complete");
            for (const auto& player_result : match.at("players")) CHECK(player_result.at("hunts") == 1);
        }
        loaded = now + 3.6;
        server.tick(loaded, unix_time);
        CHECK(server.gameplay().public_room().round().phase == Phase::idle);
        CHECK(server.gameplay().public_room().player_count() == 2 && !transport.closed);
    }
}

struct Client final : TransportEvents {
    Client(const std::string& trust, std::string credential, std::string_view address = host)
        : transport(trust), invitation(std::move(credential)), connection(transport.connect(address)) {}

    void connected(Connection id) override {
        CHECK(id == connection);
        CHECK(transport.send(connection, control({{"type", "online_hello"}, {"ticket", invitation}, {"a", 0}}), true));
    }

    void disconnected(Connection) override { closed = true; }
    void disconnected(Connection id, std::string_view reason) override { close_reason = reason; disconnected(id); }

    bool send(std::string_view bytes, bool reliable) {
        const auto packet = activity_request(generation, bytes);
        return packet && transport.send(connection, *packet, reliable);
    }

    void message(Connection, std::string_view bytes) override {
        if (const auto packet = read_activity_datagram(bytes)) {
            if (packet->generation != generation) return;
            bytes = packet->payload;
        }
        if (!bytes.starts_with('J')) {
            ++poses_received;
            return;
        }
        const auto parsed = read_control(bytes);
        if (parsed && parsed->value("type", Json{}) == "activity") {
            const auto next = activity_generation(*parsed);
            if (next && *next > generation) generation = *next;
            return;
        }
        if (parsed && parsed->value("type", Json{}) == "one_life") {
            round_state = parsed->at("state");
            ++round_messages;
            round_bytes += bytes.size();
            const auto phase = round_state.value("phase", "");
            if (play_series && phase == "countdown") {
                const auto round = round_state.at("round").get<unsigned>();
                if (round != prepared_round) {
                    prepared_round = round;
                    CHECK(send(control({{"type", "one_life_event"}, {"round", round}, {"kind", "prepared"}}), true));
                }
            }
            if (play_series && phase == "running") {
                const auto round = round_state.at("round").get<unsigned>();
                if (round != released_round) {
                    released_round = round;
                    CHECK(send(control({{"type", "one_life_event"}, {"round", round}, {"kind", "released"}}), true));
                }
            }
        }
        if (parsed && parsed->value("type", Json{}) == "welcome") {
            player = static_cast<PlayerId>(parsed->at("player").get<unsigned>());
        }
        if (parsed && parsed->value("type", Json{}) == "time_pong") got_pong = true;
        if (parsed && parsed->value("type", Json{}) == "session_ready") session_ready = true;
        if (parsed && parsed->value("type", Json{}) == "lobby_state") lobby = parsed->at("lobby");
        if (parsed && parsed->value("type", Json{}) == "lobby_error") lobby_error = parsed->at("error").get<std::string>();
        if (parsed && parsed->value("type", Json{}) == "server_notice") notice = *parsed;
        if (parsed && parsed->value("type", Json{}) == "load_level") {
            const auto level = level_index(parsed->at("level").get<std::string>());
            if (expected_level.empty()) CHECK(level && matchmaking_map(*level));
            else CHECK(parsed->at("level") == expected_level);
            loaded_match = parsed->value("match", std::string{});
            if (play_series) {
                CHECK(level);
                state(*level, ++scene_epoch);
            }
            CHECK(send(control({{"type", "level_loaded"}, {"sequence", parsed->at("sequence")},
                                                       {"error", ""}}), true));
        }
    }

    void state(std::size_t level = 1, unsigned epoch = 1, bool infection = false) {
        PlayerState current;
        current.name = "Tester";
        current.level = level_key(level);
        current.level_hash = digest(current.level);
        current.epoch = epoch;
        current.one_life = current.hunter = current.level_control = true;
        current.infection = infection;
        current.mesh = Json{{"count", 1}, {"triangles", Json::array()}, {"capsules", Json::array()}};
        current.mesh_hash = digest(control(*current.mesh));
        CHECK(send(control({{"type", "state"}, {"state", write_state(current)}}), true));

        Pose pose;
        pose.player = player;
        pose.epoch = epoch;
        pose.sequence = 1;
        pose.stamp = 1.0;
        pose.level = current.level_hash;
        pose.mesh = current.mesh_hash;
        pose.vertices.push_back({100., 100.});
        datagram = encode_pose(pose).value();
    }

    QuicTransport transport;
    std::string invitation;
    Connection connection;
    PlayerId player{};
    std::uint64_t generation{};
    bool closed{};
    std::string close_reason;
    bool got_pong{};
    bool session_ready{};
    std::string expected_level = "DOWNTOWN_STORY_02";
    std::string loaded_match;
    Json lobby;
    std::string lobby_error;
    Json notice;
    bool play_series{};
    unsigned prepared_round{};
    unsigned released_round{};
    unsigned scene_epoch = 1;
    uint32_t poses_received{};
    std::string datagram;
    Json round_state;
    std::uint32_t round_messages{};
    std::uint64_t round_bytes{};
};

void pump(QuicTransport& listener, OnlineServer& room, std::span<std::unique_ptr<Client>> clients,
          const auto& ready) {
    const auto deadline = Clock::now() + 8s;
    do {
        const auto now = std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
        room.tick(now, unix_time);
        listener.poll(room);
        for (auto& client : clients) client->transport.poll(*client);
        if (ready()) return;
        std::this_thread::sleep_for(2ms);
    } while (Clock::now() < deadline);
    CHECK(ready());
}

void multiple_quic_probes(const std::string& certificate, const std::string& key) {
    struct Events final : TransportEvents {
        std::vector<Connection> connected_ids;
        void connected(Connection id) override { connected_ids.push_back(id); }
        void disconnected(Connection) override {}
        void message(Connection, std::string_view) override {}
    };
    QuicTransport listener;
    listener.listen("127.0.0.1:27875", certificate, key, 8);
    QuicTransport probes(certificate, 8);
    Events client, server;
    probes.connect("127.0.0.1:27874");
    const auto reachable = probes.connect("127.0.0.1:27875");
    const auto deadline = Clock::now() + 3s;
    while (client.connected_ids.empty() && Clock::now() < deadline) {
        listener.poll(server);
        probes.poll(client);
        std::this_thread::sleep_for(2ms);
    }
    CHECK(client.connected_ids == std::vector<Connection>{reachable});
}

void stress_hunter_effects(QuicTransport& listener, OnlineServer& room,
                         std::span<std::unique_ptr<Client>> clients) {
    const auto& state = room.gameplay().public_room().round();
    const auto round = state.round;
    pump(listener, room, clients, [&] {
        return std::ranges::all_of(clients, [&](const auto& client) {
            return !client->player || (client->round_state.value("round", Json{}) == round
                && client->round_state.value("mode", Json{}) == "hunter"
                && client->round_state.value("phase", Json{}) == "countdown"
                && client->round_state.value("session", Json{}).is_string());
        });
    });
    const auto session = clients.front()->round_state.at("session").get<std::string>();
    for (const auto& client : clients) {
        if (!client->player || client->closed) continue;
        CHECK(client->send(
            control({{"type", "one_life_event"}, {"round", round}, {"kind", "prepared"}}), true));
    }
    pump(listener, room, clients, [&] {
        const auto now = std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
        return room.gameplay().public_room().round().phase == Phase::running && now >= state.start_at + hunter_delay;
    });
    for (const auto& client : clients) {
        if (!client->player || client->closed) continue;
        CHECK(client->send(
            control({{"type", "one_life_event"}, {"round", round}, {"kind", "released"}}), true));
    }
    pump(listener, room, clients, [&] {
        return std::ranges::all_of(room.gameplay().public_room().round().players, [](const auto& member) {
            return member.second.life == Life::running;
        });
    });
    std::array<std::uint32_t, max_players + 1> before_messages{};
    std::array<std::uint64_t, max_players + 1> before_bytes{};
    for (std::size_t index = 0; index < clients.size(); ++index) {
        before_messages[index] = clients[index]->round_messages;
        before_bytes[index] = clients[index]->round_bytes;
    }
    const auto hunter = state.hunter;
    auto next = Clock::now();
    for (std::uint32_t tick = 1; tick <= 90; ++tick) {
        const auto now = std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
        for (const auto& client : clients) {
            if (!client->player || client->closed) continue;
            HunterSample sample;
            sample.session = session;
            sample.round = round;
            sample.epoch = 1;
            sample.pose = {tick, now, {client->player == hunter ? 0. : (tick % 2 ? 100. : 1000.), 0}, 1};
            sample.rules = CatchRules{};
            sample.contacts.push_back(sample.pose);
            const auto telemetry = encode_hunter_sample(sample);
            CHECK(telemetry && client->send(*telemetry, true));
            auto pose = decode_pose(client->datagram).value();
            pose.sequence = 61 + tick;
            CHECK(client->send(encode_pose(pose).value(), false));
            if (tick % 15 == 0) {
                client->got_pong = false;
                CHECK(client->send(control({{"type", "time_ping"}, {"token", tick}}), true));
            }
        }
        next += 33333us;
        pump(listener, room, clients, [&] { return Clock::now() >= next; });
    }
    pump(listener, room, clients, [&] {
        return std::ranges::all_of(clients, [](const auto& client) { return !client->player || client->got_pong; });
    });
    for (std::size_t index = 0; index < clients.size(); ++index) {
        const auto& client = clients[index];
        if (!client->player) continue;
        CHECK(!client->closed && client->poses_received >= 800);
        const auto messages = client->round_messages - before_messages[index];
        const auto bytes = client->round_bytes - before_bytes[index];
        CHECK(messages >= 30 && messages <= 100);
        CHECK(client->round_state.at("round") == round);
        std::cout << "Hunter effect stress peer " << client->player << ": " << messages
                  << " reliable states, " << bytes << " state payload bytes in three seconds\n";
    }
    CHECK(room.gameplay().public_room().round().phase == Phase::running);
}

void full_server_quic(const std::string& certificate, const std::string& key) {
    auto config = node();
    config.capacity = server_capacity_limit;
    CHECK(config.capacity == 50);
    QuicTransport listener;
    listener.listen(endpoint, certificate, key, config.capacity);
    OnlineServer server(listener, config);
    std::vector<std::unique_ptr<Client>> clients;
    for (unsigned index = 1; index <= config.capacity; ++index) {
        clients.push_back(std::make_unique<Client>(certificate, ticket(config, index)));
        pump(listener, server, clients, [&] { return clients.back()->player != 0; });
        CHECK(server.player_count() == index);
        const auto next = Clock::now() + 100ms;
        pump(listener, server, clients, [&] { return Clock::now() >= next; });
    }
    clients.push_back(std::make_unique<Client>(certificate, ticket(config, 51)));
    pump(listener, server, clients, [&] { return clients.back()->closed; });
    CHECK(!clients.back()->player && clients.back()->close_reason == "Online server capacity exhausted.");
    CHECK(server.player_count() == 50);
    clients.front()->transport.close(clients.front()->connection, "Leaving room");
    pump(listener, server, clients, [&] { return server.player_count() == 49; });
    clients.push_back(std::make_unique<Client>(certificate, ticket(config, 51, unix_time + 55, 52)));
    pump(listener, server, clients, [&] { return clients.back()->player != 0; });
    CHECK(server.player_count() == 50);
    std::cout << "Admitted 50, refused player 51 and reused a released slot" << std::endl;
}

void local_quic(const std::string& certificate, const std::string& key) {
    QuicTransport listener;
    listener.listen(endpoint, certificate, key, max_players);
    OnlineServer room(listener, node());
    std::vector<std::unique_ptr<Client>> clients;

    std::cout << "Reject untrusted certificate" << std::endl;
    clients.push_back(std::make_unique<Client>("", ticket(node(), 20)));
    pump(listener, room, clients, [&] { return clients.front()->closed; });
    CHECK(room.gameplay().public_room().player_count() == 0);
    clients.clear();

    std::cout << "Reject expired ticket" << std::endl;
    clients.push_back(std::make_unique<Client>(certificate, ticket(node(), 21, unix_time - 1)));
    pump(listener, room, clients, [&] { return clients.front()->closed; });
    CHECK(room.gameplay().public_room().player_count() == 0);
    CHECK(clients.front()->close_reason == "Online admission rejected or expired.");
    clients.clear();

    std::cout << "Admit eight clients" << std::endl;
    for (unsigned index = 1; index <= max_players; ++index) {
        clients.push_back(std::make_unique<Client>(certificate, ticket(node(), index)));
    }
    pump(listener, room, clients, [&] { return std::ranges::all_of(clients, [](const auto& client) { return client->player != 0; }); });
    CHECK(room.player_count() == max_players && room.gameplay().public_room().player_count() == 0);
    for (auto& client : clients) {
        client->state();
    }
    pump(listener, room, clients, [&] { return std::ranges::all_of(clients, [](const auto& client) { return client->generation > 0; }); });
    for (auto& client : clients) CHECK(client->send(control({{"type", "time_ping"}, {"token", 11}}), true));
    pump(listener, room, clients, [&] { return std::ranges::all_of(clients, [](const auto& client) { return client->got_pong; }); });
    std::cout << "Relay unreliable pose" << std::endl;
    auto& sender = *clients.front();
    CHECK(sender.send(sender.datagram, false));
    pump(listener, room, clients, [&] { return clients[1]->poses_received != 0; });

    const auto frame_period = 33333us;
    auto next_frame = Clock::now();
    for (uint32_t frame = 2; frame <= 61; ++frame) {
        for (auto& client : clients) {
            const auto pose = decode_pose(client->datagram);
            CHECK(pose);
            auto update = *pose;
            update.sequence = frame;
            CHECK(client->send(encode_pose(update).value(), false));
        }
        next_frame += frame_period;
        pump(listener, room, clients, [&] { return Clock::now() >= next_frame; });
    }
    CHECK(std::ranges::all_of(clients, [](const auto& client) { return client->poses_received >= 300 && !client->closed; }));

    std::cout << "Reject ninth client" << std::endl;
    clients.push_back(std::make_unique<Client>(certificate, ticket(node(), 11)));
    pump(listener, room, clients, [&] { return clients.back()->closed; });
    CHECK(room.gameplay().public_room().player_count() == max_players);

    std::cout << "Start Hunter with eight clients" << std::endl;
    room.gameplay().public_room().schedule_match(Mode::hunter, Route::single, 1, max_players);
    pump(listener, room, clients, [&] { return room.gameplay().public_room().round().phase == Phase::countdown; });
    CHECK(room.gameplay().public_room().round().players.size() == max_players);
    stress_hunter_effects(listener, room, clients);
    const auto roster = room.admin_players();
    const auto target = std::ranges::find_if(roster, [](const Json& player) { return player.at("id") == "tester-1"; });
    CHECK(target != roster.end());
    const auto session = target->at("session").get<Connection>();
    const std::string warning_id(32, 'a');
    CHECK(room.warn_match_departure("tester-2", session, warning_id) == OnlineServer::NoticeDelivery::session_gone);
    CHECK(room.warn_match_departure("tester-1", session, warning_id) == OnlineServer::NoticeDelivery::sent);
    pump(listener, room, clients, [&] { return sender.notice.is_object(); });
    CHECK(sender.notice.at("code") == "match_departure_warning" && sender.notice.at("id") == warning_id);
    CHECK(std::ranges::count_if(clients, [](const auto& client) { return client->notice.is_object(); }) == 1);
    CHECK(!sender.closed);
    room.ban("tester-1");
    pump(listener, room, clients, [&] { return sender.closed; });
    CHECK(sender.close_reason == "Online access banned.");
    CHECK(room.gameplay().public_room().player_count() == max_players - 1);
    clients.push_back(std::make_unique<Client>(certificate, ticket(node(), 2)));
    pump(listener, room, clients, [&] { return clients.back()->closed; });
    CHECK(room.gameplay().public_room().player_count() == max_players - 1);

    room.accepting(false);
    clients.push_back(std::make_unique<Client>(certificate, ticket(node(), 12)));
    pump(listener, room, clients, [&] { return clients.back()->closed; });
    CHECK(room.gameplay().public_room().player_count() == max_players - 1);
}

void connect_probe(const char* certificate, const char* path) {
    std::ifstream input(path);
    std::string target, grant;
    std::getline(input, target);
    std::getline(input, grant);
    CHECK(!target.empty() && !grant.empty());
    Client client(certificate, std::move(grant), target);
    const auto deadline = Clock::now() + 8s;
    while (!client.closed && !client.player && Clock::now() < deadline) {
        client.transport.poll(client);
        std::this_thread::sleep_for(2ms);
    }
    CHECK(client.player != 0);
}

void hold_probe(const char* certificate, const char* path, bool publish_state) {
    std::ifstream input(path);
    std::string target, grant;
    std::getline(input, target);
    std::getline(input, grant);
    CHECK(!target.empty() && !grant.empty());
    Client client(certificate, std::move(grant), target);
    const auto deadline = Clock::now() + (publish_state ? 5min : 15s);
    bool admitted = false;
    while (!client.closed && Clock::now() < deadline) {
        client.transport.poll(client);
        if (publish_state && !admitted && client.player && !client.closed) client.state();
        admitted = admitted || client.player != 0;
        std::this_thread::sleep_for(2ms);
    }
    CHECK(admitted && client.closed);
    std::cout << "Removed after admission\n";
}

void close_client(Client& client) {
    client.transport.close(client.connection, "Leaving room");
    const auto deadline = Clock::now() + 1s;
    while (!client.closed && Clock::now() < deadline) {
        client.transport.poll(client);
        std::this_thread::sleep_for(2ms);
    }
}

void lobby_probe(const char* certificate, const char* path) {
    std::ifstream input(path);
    const auto request = Json::parse(input);
    Client client(certificate, request.at("ticket").get<std::string>(), request.at("endpoint").get<std::string>());
    const auto wait = [&](const auto& predicate) {
        const auto deadline = Clock::now() + 8s;
        while (!predicate() && !client.closed && Clock::now() < deadline) {
            client.transport.poll(client);
            std::this_thread::sleep_for(2ms);
        }
        CHECK(predicate() && !client.closed);
    };
    wait([&] { return client.player != 0; });
    client.state();
    wait([&] { return client.session_ready; });
    if (request.contains("lobby")) {
        Json join{{"type", "lobby_join"}, {"lobby", request.at("lobby")}};
        if (request.contains("code")) join["code"] = request.at("code");
        CHECK(client.send(control(join), true));
        wait([&] { return client.lobby.is_object() || !client.lobby_error.empty(); });
        if (const auto rejection = request.find("expected_error"); rejection != request.end()) {
            CHECK(client.lobby.is_null() && client.lobby_error == rejection->get<std::string>());
            close_client(client);
            std::cout << "Closed public lobby rejected after node admission\n";
            return;
        }
        CHECK(client.lobby_error.empty());
        CHECK(client.lobby.at("id") == request.at("lobby") && client.lobby.at("players") == 2);
        CHECK(!client.lobby.contains("invite_code"));
        std::cout << (request.contains("code") ? "Joined a private lobby through its code\n"
                                              : "Joined the advertised public lobby\n");
        close_client(client);
        return;
    }
    CHECK(client.send(control({{"type", "lobby_create"}, {"settings", {{"name", request.at("name")},
        {"mode", "team"}, {"route", "single"}, {"level", levels()[0]},
        {"capacity", 8}, {"invite_only", request.at("invite_only")}}}}), true));
    wait([&] { return client.lobby.is_object(); });
    CHECK(client.lobby.at("players") == 1);
    if (const auto file = request.find("code_file"); file != request.end()) {
        std::ofstream output(file->get<std::string>());
        output << client.lobby.at("invite_code").get<std::string>();
        CHECK(output.good());
    }
    std::cout << "Lobby created" << std::endl;
    const std::filesystem::path release(request.at("release").get<std::string>());
    const auto deadline = Clock::now() + 25s;
    while (!client.closed && !std::filesystem::exists(release) && Clock::now() < deadline) {
        client.transport.poll(client);
        std::this_thread::sleep_for(5ms);
    }
    CHECK(std::filesystem::exists(release) && !client.closed);
    CHECK(client.send(control({{"type", "lobby_leave"}, {"lobby", client.lobby.at("id")}}), true));
    wait([&] { return client.lobby.is_null(); });
    close_client(client);
}

void queue_probe(const char* certificate, const char* path) {
    std::ifstream input(path);
    const auto request = Json::parse(input);
    Client client(certificate, request.at("ticket").get<std::string>(), request.at("endpoint").get<std::string>());
    client.expected_level.clear();
    const std::filesystem::path release(request.at("release").get<std::string>());
    const std::filesystem::path loaded(request.at("loaded").get<std::string>());
    const auto notice_path = request.value("notice", std::string{});
    const std::filesystem::path playing(request.value("playing", std::string{}));
    const std::filesystem::path leave(request.value("leave", std::string{}));
    client.play_series = !playing.empty();
    const auto deadline = Clock::now() + 45s;
    bool advertised = false, recorded = false, entered_play = false, left = false;
    std::string last_notice;
    while (!client.closed && !std::filesystem::exists(release) && Clock::now() < deadline) {
        client.transport.poll(client);
        if (client.player && !advertised) {
            client.state(1, 1, request.value("infection", false));
            advertised = true;
        }
        if (!recorded && !client.loaded_match.empty()) {
            std::ofstream output(loaded);
            output << client.loaded_match;
            CHECK(output.good());
            recorded = true;
        }
        if (!notice_path.empty() && client.notice.is_object() &&
            client.notice.at("id").get_ref<const std::string&>() != last_notice) {
            std::ofstream output(notice_path);
            output << client.notice.dump();
            CHECK(output.good());
            last_notice = client.notice.at("id").get<std::string>();
        }
        if (client.play_series && !entered_play && client.round_state.is_object()
            && client.round_state.value("phase", "") == "running") {
            std::ofstream output(playing);
            output << client.loaded_match;
            CHECK(output.good());
            entered_play = true;
        }
        if (entered_play && !left && !leave.empty() && std::filesystem::exists(leave)) {
            CHECK(client.send(control({{"type", "activity_leave"}}), true));
            left = true;
        }
        std::this_thread::sleep_for(4ms);
    }
    CHECK(client.session_ready && !client.closed && std::filesystem::exists(release));
    close_client(client);
}

void load_room(const char* certificate, const char* path) {
    std::ifstream input(path);
    std::string target, grant;
    std::getline(input, target);
    CHECK(!target.empty());
    std::vector<std::unique_ptr<Client>> clients;
    while (std::getline(input, grant)) clients.push_back(std::make_unique<Client>(certificate, grant, target));
    CHECK(clients.size() == max_players);

    const auto poll_clients = [&] {
        for (const auto& client : clients) client->transport.poll(*client);
    };
    const auto wait_for_clients = [&](const auto& ready) {
        const auto deadline = Clock::now() + 8s;
        do {
            poll_clients();
            if (std::ranges::all_of(clients, ready)) return true;
            std::this_thread::sleep_for(1ms);
        } while (Clock::now() < deadline);
        return false;
    };
    CHECK(wait_for_clients([](const auto& client) { return client->player != 0; }));
    for (const auto& client : clients) {
        client->state();
    }
    CHECK(wait_for_clients([](const auto& client) { return client->generation > 0; }));
    for (const auto& client : clients) CHECK(client->send(control({{"type", "time_ping"}, {"token", 11}}), true));
    CHECK(wait_for_clients([](const auto& client) { return client->got_pong; }));

    auto next_frame = Clock::now();
    for (uint32_t frame = 1; frame <= 360; ++frame) {
        for (const auto& client : clients) {
            auto pose = decode_pose(client->datagram).value();
            pose.sequence = frame;
            CHECK(client->send(encode_pose(pose).value(), false));
        }
        next_frame += 33333us;
        while (Clock::now() < next_frame) {
            poll_clients();
            std::this_thread::sleep_for(1ms);
        }
    }
    CHECK(std::ranges::all_of(clients, [](const auto& client) { return client->poses_received >= 1800 && !client->closed; }));
    std::cout << "Standalone room relayed poses for eight clients at 30 Hz\n";
}

}

int main(int argc, char** args) {
    const auto mode = argc == 4 ? std::string_view(args[1]) : std::string_view{};
    if (mode == "--candidates") {
        try {
            std::ifstream input(args[2]);
            std::cout << Json(online_candidates(Json::parse(input), args[3])).dump() << '\n';
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (mode == "--probe" || mode == "--load" || mode == "--hold" || mode == "--hold-with-state" || mode == "--lobby" || mode == "--queue-peer") {
        try {
            if (mode == "--probe") connect_probe(args[2], args[3]);
            else if (mode == "--hold" || mode == "--hold-with-state")
                hold_probe(args[2], args[3], mode == "--hold-with-state");
            else if (mode == "--lobby") lobby_probe(args[2], args[3]);
            else if (mode == "--queue-peer") queue_probe(args[2], args[3]);
            else load_room(args[2], args[3]);
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (argc != 3) return run_tests({admission_name_overrides_client_state, authenticated_menu_presence_is_independent_of_gameplay_membership,
                                    online_lobby_commands_are_scoped_to_authenticated_sessions,
                                    reservations_hold_real_slots_and_only_start_the_accepted_roster,
                                    expired_or_foreign_reservations_do_not_block_ordinary_admission,
                                    matchmaking_departures_count_only_after_release_and_ignore_service_removal,
                                    session_control_delivery_failure_releases_admission,
                                    admission_distinguishes_a_previous_identity_from_closed_and_full_rooms, tickets, admission_requires_a_transport_slot, obsolete_hunter_replies_do_not_disconnect_a_player,
                                    reordered_pose_epochs_do_not_disconnect_a_player,
                                    hunter_round_transitions_keep_online_players_connected, hunter_contact_results_repeat_and_rotate_roles});
    try {
        tickets();
        multiple_quic_probes(args[1], args[2]);
        local_quic(args[1], args[2]);
        full_server_quic(args[1], args[2]);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}