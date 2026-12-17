#include "room.hpp"
#include "authority/authority_wire.hpp"
#include "protocol/activity_wire.hpp"
#include "simulation/simulation_replicas.hpp"
#include "game_server.hpp"
#include "simulation/simulation_contact.hpp"
#include "simulation/simulation_lifecycle.hpp"
#include "../test.hpp"

#include <algorithm>
#include <cmath>
#include <map>

using namespace multiplayer;
using namespace multiplayer::simulation;

namespace {

struct Packet { Connection to; std::string bytes; bool reliable; };

void match_loading_suspends_competitors_without_stopping_independent_players() {
    RoundSnapshot round;
    round.simulation_required = true;
    CHECK(!authoritative_simulation(round, 2));
    round.match.emplace(); round.match->mode = Mode::hunter;
    round.match->players.emplace(2, MatchPlayerSnapshot{});
    CHECK(independent_simulation(round.mode, round.phase));
    for (const auto phase : {MatchPhase::loading, MatchPhase::between, MatchPhase::results, MatchPhase::cancelled}) {
        round.match->phase = phase;
        CHECK(!simulation_context_available(round, 2));
        CHECK(simulation_context_available(round, 3));
        CHECK(authoritative_simulation(round, 2) == (phase != MatchPhase::cancelled));
        CHECK(!authoritative_simulation(round, 3));
        round.match->players[2].connected = false;
        CHECK(simulation_context_available(round, 2));
        CHECK(!authoritative_simulation(round, 2));
        round.match->players[2].connected = true;
    }
    round.match->phase = MatchPhase::playing;
    CHECK(simulation_context_available(round, 2));
    round.match.reset();
    CHECK(simulation_context_available(round, 2));
}

class Network final : public Transport {
public:
    std::vector<Packet> sent;
    std::vector<Connection> closed;
    std::optional<Connection> unavailable;
    bool send(Connection to, std::string_view bytes, bool reliable) override {
        if (to == unavailable) return false;
        sent.push_back({to, std::string(bytes), reliable});
        return true;
    }
    void close(Connection connection, const char*) override { closed.push_back(connection); }
    Json latest(Connection to, std::string_view type, PlayerId player = 0) const {
        for (auto packet = sent.rbegin(); packet != sent.rend(); ++packet) if (packet->to == to) {
            const auto body = read_control(packet->bytes);
            if (body && body->value("type", Json{}) == std::string(type) && (!player || body->value("player", PlayerId{}) == player)) return *body;
        }
        throw std::runtime_error("Expected simulation control message");
    }
    std::string chunk(Connection to) const {
        for (auto packet = sent.rbegin(); packet != sent.rend(); ++packet)
            if (packet->to == to && packet->bytes.starts_with("VAC1")) { CHECK(packet->reliable); return packet->bytes; }
        throw std::runtime_error("Expected reliable simulation chunk");
    }
};

AuthoredElement element(std::string tag, std::map<std::string, std::string> attributes = {}, std::vector<AuthoredElement> children = {}) {
    return {std::move(tag), std::move(attributes), std::move(children)};
}

std::shared_ptr<const SimulationContent> content() {
    auto result = std::make_shared<SimulationContent>();
    result->fingerprint = "0123456789abcdef0123456789abcdef";
    const std::string names[]{"NPivot", "COM", "DetectorH", "DetectorV", "Camera", "NToe_1", "NToe_2", "NHeel_1", "NHeel_2"};
    for (const auto& name : names) {
        NodeDefinition node; node.name = name; node.mass = 1; node.collidable = name == "COM";
        result->assets.skeleton.nodes.push_back(node);
    }
    MoveDefinition idle; idle.name = "idle"; idle.file_name = "idle.bin"; idle.pivot_node = "NPivot";
    result->assets.moves.emplace(idle.name, idle);
    const AnimationFrame pose(9);
    result->assets.clips.emplace(idle.file_name, AnimationClip{{pose, pose, pose}});
    result->assets.rules.moves.emplace("idle", MoveRules{});
    LevelAssets level; level.level = "DOWNTOWN_STORY_02";
    level.objects.push_back({0, {}, "test", {}, {}});
    level.models.push_back(element("Model", {{"Name", "Player"}, {"Type", "1"}, {"AI", "0"}, {"BirthSpawn", "DefaultSpawn"}}));
    LevelRunnerDefinition spawn; spawn.name = "DefaultSpawn"; spawn.kind = RunnerKind::spawn;
    spawn.authored = element("Spawn", {{"Animation", "idle|0"}}); level.runners.push_back(spawn);
    LevelRunnerDefinition trigger; trigger.id = 1; trigger.name = "FinishTimer"; trigger.kind = RunnerKind::trigger;
    trigger.position = {1000, 1000, 0}; trigger.authored = element("Trigger", {{"Width", "10"}, {"Height", "10"}});
    trigger.trigger_program = element("TriggerProgram", {}, {
        element("Loop", {}, {element("Events", {}, {element("OnStartGame")}),
            element("Actions", {}, {element("SetTimer", {{"Frames", "30"}})})}),
        element("Loop", {}, {element("Events", {}, {element("Timeout")}),
            element("Actions", {}, {element("EndGame", {{"Model", "Player"}, {"Result", "Win"}, {"Frames", "60"}})})})});
    level.runners.push_back(trigger); level.quad_order = {1};
    result->levels.emplace(level.level, std::move(level));
    return result;
}

void append(std::string& packet, std::uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) packet.push_back(static_cast<char>(value >> (i * 8)));
}

std::uint64_t field(std::string_view packet, std::size_t offset) {
    CHECK(packet.size() >= offset + 8);
    std::uint64_t value{};
    for (unsigned i = 0; i < 8; ++i) value |= static_cast<std::uint64_t>(static_cast<unsigned char>(packet[offset + i])) << (i * 8);
    return value;
}

std::string state() {
    const Json mesh{{"count", 1}, {"triangles", Json::array()}, {"capsules", Json::array()}};
    return control({{"type", "state"}, {"state", {{"level", "downtown_story_02.xml|player"}, {"epoch", 1}, {"mesh", mesh},
        {"nickname", "Runner"}, {"one_life", true}, {"hunter", true}, {"level_control", true}, {"a", 0}, {"menu", false}}}});
}

void authority_owns_results_commands_and_checkpoint_recovery(Mode mode) {
    Network network;
    Room room(network); const auto assets = content(); room.set_simulation(assets);
    CHECK(assets->find("downtown_story_02.xml|player") && !assets->find("../DOWNTOWN_STORY_02.json"));
    for (Connection connection : {1, 2}) { CHECK(room.join(connection, static_cast<PlayerId>(connection), 0)); CHECK(room.receive(connection, state(), 100)); }
    CHECK(room.start(mode, "downtown_story_02.xml|player", 100));
    CHECK(room.round().phase == Phase::preparing);
    CHECK(!room.receive(1, R"(J{"type":"one_life_event","round":1,"kind":"prepared"})", 100.1));
    std::array<std::uint64_t, 2> generations{};
    for (Connection connection : {1, 2}) {
        CHECK(room.receive(connection, control({{"type", "simulation_begin"}, {"round", 1}, {"epoch", 1}, {"resources", assets->fingerprint}}), 100.1));
        const auto start = network.latest(connection, "simulation_start", static_cast<PlayerId>(connection));
        generations[connection - 1] = start.at("generation");
        CHECK(room.receive(connection, control({{"type", "simulation_ready"}, {"generation", generations[connection - 1]}}), 100.1));
        CHECK(room.receive(connection, R"(J{"type":"one_life_event","round":1,"kind":"prepared"})", 100.1));
    }
    room.tick(100.2);
    CHECK(room.round().phase == Phase::countdown);
    const auto release = room.round().players.at(1).release_at;
    CHECK(room.receive(1, R"(J{"type":"one_life_event","round":1,"kind":"finished","elapsed":0,"occurred_at":100})", 100.3));
    CHECK(room.round().players.at(1).life == Life::waiting);
    CHECK(!room.receive(1, write_world_directive({generations[0], 1, 0, {WorldControlKind::pause, 1}}), 100.3));
    const InputCommand input{generations[0], 1, 0, ActionKey::up};
    CHECK(room.receive(1, write_input_command(input), 100.3));
    CHECK(room.receive(1, write_input_command(input), 100.3));
    CHECK(!room.receive(2, write_input_command(input), 100.3));
    for (unsigned tick = 0; tick <= 120; ++tick) room.tick(release + static_cast<double>(tick) / 120);
    CHECK(room.round().players.at(1).life == Life::finished && room.round().players.at(2).life == Life::finished);
    CHECK(room.round().players.at(1).elapsed && std::abs(*room.round().players.at(1).elapsed - .5) < 1e-9);
    CHECK(network.closed.empty());
    std::string request("VAX1"); append(request, generations[0]);
    CHECK(room.receive(1, request, release + 1.1));
    const auto repair = network.latest(1, "simulation_repair");
    const auto transfer = repair.at("transfer").get<std::uint64_t>();
    const auto total = repair.at("bytes").get<std::size_t>();
    std::vector<std::uint8_t> bytes;
    while (bytes.size() < total) {
        const auto chunk = network.chunk(1);
        CHECK(field(chunk, 4) == generations[0] && field(chunk, 12) == transfer && field(chunk, 20) == bytes.size());
        bytes.insert(bytes.end(), chunk.begin() + 28, chunk.end());
        std::string acknowledgement("VAK1"); append(acknowledgement, generations[0]); append(acknowledgement, transfer); append(acknowledgement, bytes.size());
        CHECK(room.receive(1, acknowledgement, release + 1.1));
    }
    CHECK(bytes.size() == total);
    const auto restored = read_world_checkpoint(decode_checkpoint_delta(bytes));
    CHECK(restored.outcome == WorldOutcome::won && restored.tick == repair.at("tick"));
    SimulationWorld replica(assets->assets, *assets->find("downtown_story_02.xml|player")); replica.restore(restored);
    CHECK(restored.actors[0].movement.input.key == ActionKey::up);
    CHECK(room.start(Mode::one_life, "downtown_story_02.xml|player", release + 5));
    room.tick(release + 5.01);
    CHECK(room.receive(1, write_input_command(input), release + 5.02));
    CHECK(!room.start(Mode::hunter, "downtown_story_02.xml|player", release + 5.03));
}

void one_life_authority_owns_results_commands_and_checkpoint_recovery() {
    authority_owns_results_commands_and_checkpoint_recovery(Mode::one_life);
}

void native_scene_identity_is_separate_from_the_network_epoch() {
    auto packet = *read_control(state());
    packet["state"]["simulation_scene"] = UINT64_C(0x100000001);
    const auto original = read_state(packet.at("state"));
    CHECK(original && original->simulation_scene == UINT64_C(0x100000001));
    CHECK(read_state(write_state(*original))->simulation_scene == original->simulation_scene);
    auto changed = *original; ++changed.simulation_scene;
    CHECK(!valid_transition(*original, changed));
    ++changed.epoch;
    CHECK(valid_transition(*original, changed));
    for (const auto& invalid : Json::array({-1, true, "100", nullptr, 1.5})) {
        packet["state"]["simulation_scene"] = invalid;
        CHECK(!read_state(packet.at("state")));
    }
    packet["state"]["simulation_scene"] = 1;
    packet["state"]["level"] = nullptr;
    CHECK(!read_state(packet.at("state")));
}

std::optional<std::string> compact_packet(const Motion& motion) {
    std::string bytes("VMS1");
    const auto put = [&](auto value) { bytes.append(reinterpret_cast<const char*>(&value), sizeof(value)); };
    put(motion.player); put(motion.epoch); put(motion.sequence); put(motion.stamp);
    for (const auto coordinate : motion.root) put(static_cast<std::int32_t>(coordinate * 64));
    put(motion.animation); put(motion.frame); put(motion.step); put(motion.divisions); put(motion.direction); put(motion.nodes);
    return decode_motion(bytes) ? std::optional(std::move(bytes)) : std::nullopt;
}

void free_roam_relays_native_motion_without_creating_authoritative_worlds() {
    Network network; const auto assets = content(); Room room(network); room.set_simulation(assets);
    CHECK(room.join(1, 1, 0) && room.join(2, 2, 0));
    CHECK(room.receive(1, state(), 100) && room.receive(2, state(), 100));
    CHECK(room.receive(1, control({{"type", "simulation_begin"}, {"round", 0}, {"epoch", 1}, {"scene", 10},
        {"resources", assets->fingerprint}}), 100));
    network.sent.clear();
    Motion motion; motion.player = 1; motion.epoch = 1; motion.sequence = 1; motion.stamp = 100;
    motion.frame = motion.step = motion.divisions = 1; motion.direction = 1;
    const auto packet = compact_packet(motion); CHECK(packet);
    CHECK(room.receive(1, *packet, 100));
    CHECK(network.sent.size() == 1 && network.sent.front().to == 2 && !network.sent.front().reliable
        && network.sent.front().bytes == *packet);
    network.sent.clear();
    CHECK(room.receive(1, *packet, 100.1));
    CHECK(network.sent.empty());
    room.tick(101);
    CHECK(std::ranges::none_of(network.sent, [](const auto& sent) { return sent.bytes.starts_with("VAF2"); }));

    SimulationServer server(network, assets);
    RoundState round;
    std::array members{SimulationMember{1, 1, 1, "downtown_story_02.xml|player", 10},
        SimulationMember{2, 2, 1, "downtown_story_02.xml|player", 20}};
    server.synchronize(members, round);
    CHECK(server.receive(1, control({{"type", "simulation_begin"}}), round, 100));
    CHECK(!server.owns(1));
    round.round = 1; round.mode = Mode::team; round.phase = Phase::running; round.level = members[0].level;
    auto& competitor = round.players[1]; competitor.life = Life::running; competitor.prepared = true; competitor.release_at = 100;
    server.synchronize(members, round);
    CHECK(server.receive(1, control({{"type", "simulation_begin"}, {"round", 1}, {"epoch", 1},
        {"resources", assets->fingerprint}}), round, 100));
    const auto generation = network.latest(1, "simulation_start", 1).at("generation").get<std::uint64_t>();
    CHECK(server.owns(1) && !server.owns(2));
    CHECK(server.receive(1, control({{"type", "simulation_ready"}, {"generation", generation}}), round, 100));
    server.tick(round, 100.2);
    CHECK(std::ranges::any_of(network.sent, [](const auto& sent) { return sent.bytes.starts_with("VAF2"); }));
    round.phase = Phase::cancelled;
    server.synchronize(members, round);
    CHECK(!server.owns(1) && !server.owns(2));
    CHECK(server.receive(1, write_input_command({generation, 1, 1, ActionKey::up}), round, 101));
    CHECK(server.receive(1, control({{"type", "simulation_ready"}, {"generation", generation}}), round, 101));
    CHECK(server.receive(1, control({{"type", "simulation_begin"}, {"round", 1}}), round, 101));
    CHECK(!server.owns(1));
    members[0].scene = 11; members[0].epoch = 2;
    server.synchronize(members, round); server.tick(round, 102);
    CHECK(!server.owns(1) && server.take_results().empty() && server.take_observations().empty());
    CHECK(network.closed.empty());
}

void failed_world_stops_replication_and_keeps_diagnostics_local() {
    const auto assets = content();
    Network network;
    SimulationServer server(network, assets);
    RoundState round;
    round.round = 1;
    round.mode = Mode::team;
    round.phase = Phase::running;
    round.level = "downtown_story_02.xml|player";
    auto& runner = round.players[1];
    runner.prepared = true;
    runner.life = Life::running;
    runner.release_at = 100;
    std::array members{SimulationMember{1, 1, 1, round.level}};
    server.synchronize(members, round);
    CHECK(server.receive(1, control({{"type", "simulation_begin"}, {"round", 1}, {"epoch", 1},
        {"resources", assets->fingerprint}}), round, 100));
    const auto generation = network.latest(1, "simulation_start", 1).at("generation");
    CHECK(server.receive(1, control({{"type", "simulation_ready"}, {"generation", generation}}), round, 100));
    network.sent.clear();
    server.tick(round, 103.);
    server.tick(round, 103.1);
    const auto results = server.take_results();
    CHECK(results.size() == 1 && results.front().event == Event::failed);
    CHECK(network.sent.size() == 1 && network.sent.front().reliable);
    CHECK(network.latest(1, "simulation_error").at("error") == "Server simulation failed");

    SimulationReplicas client(assets, [](std::string, bool) { return true; });
    try {
        client.receive(control({{"type", "simulation_error"}, {"error", "Internal diagnostic"}}));
    } catch (const std::runtime_error& error) {
        CHECK(std::string_view(error.what()) == "Server simulation failed");
        return;
    }
    CHECK(false);
}

void free_roam_pause_snapshot_is_bounded_and_bound_to_the_sender_and_epoch() {
    auto message = *read_control(state());
    auto player = *read_state(message.at("state"));
    Pose pose; pose.player = 1; pose.epoch = player.epoch; pose.level = player.level_hash; pose.mesh = player.mesh_hash;
    pose.anchor = {100, 300}; pose.vertices = {{100, 300}};
    player.paused = true; player.pause_pose = pose;
    const auto snapshot = write_state(player);
    const auto decoded = read_state(snapshot);
    CHECK(decoded && decoded->pause_pose && decoded->pause_pose->anchor == pose.anchor);
    auto invalid = snapshot; invalid["paused"] = false; CHECK(!read_state(invalid));
    invalid = snapshot; invalid["pause_sequence"] = 1; CHECK(!read_state(invalid));
    invalid = snapshot; invalid["pause_sequence"] = -1; CHECK(!read_state(invalid));
    invalid = snapshot; invalid["epoch"] = 2; CHECK(!read_state(invalid));
    invalid = snapshot; invalid["pause_pose"][0] = 256; CHECK(!read_state(invalid));
    invalid = snapshot; invalid["pause_pose"] = Json::array(); CHECK(!read_state(invalid));
    invalid = snapshot; invalid["pause_pose"] = std::vector<unsigned>(max_datagram_size + 1); CHECK(!read_state(invalid));
    Network network; Room room(network); room.set_simulation(content());
    CHECK(room.join(1, 1, 0) && room.join(2, 2, 0));
    CHECK(room.receive(1, state(), 100) && room.receive(2, state(), 100));
    CHECK(room.receive(1, control({{"type", "state"}, {"state", snapshot}}), 100.1));
    CHECK(network.latest(2, "peer", 1).at("state").at("pause_pose") == snapshot.at("pause_pose"));
    CHECK(!room.receive(2, control({{"type", "state"}, {"state", snapshot}}), 100.1));
    player.paused = false; player.pause_pose.reset();
    CHECK(room.receive(1, control({{"type", "state"}, {"state", write_state(player)}}), 110));
    CHECK(!network.latest(2, "peer", 1).at("state").contains("pause_pose"));
    CHECK(network.closed.empty());
}

void independent_members_do_not_receive_competitor_worlds_or_trigger_repairs() {
    Network network; const auto assets = content(); SimulationServer server(network, assets);
    RoundState round; round.round = 1; round.mode = Mode::team; round.phase = Phase::running;
    round.level = "downtown_story_02.xml|player";
    auto& competitor = round.players[1]; competitor.life = Life::running; competitor.prepared = true; competitor.release_at = 100;
    const std::array members{SimulationMember{1, 1, 1, round.level, 10}, SimulationMember{2, 2, 1, round.level, 20}};
    server.synchronize(members, round);
    CHECK(server.receive(1, control({{"type", "simulation_begin"}, {"round", 1}, {"epoch", 1},
        {"resources", assets->fingerprint}}), round, 100));
    const auto generation = network.latest(1, "simulation_start", 1).at("generation");
    CHECK(server.receive(1, control({{"type", "simulation_ready"}, {"generation", generation}}), round, 100));
    for (unsigned tick = 0; tick < 1500; ++tick) server.tick(round, 100. + tick / 60.);
    CHECK(server.apply_control(1, {WorldControlKind::speed_bonus, 1.f}));
    auto changed = members;
    ++changed[0].epoch; ++changed[0].scene;
    server.synchronize(changed, round);
    ++round.round;
    server.synchronize(changed, round);
    CHECK(std::ranges::none_of(network.sent, [](const auto& packet) { return packet.to == 2; }));
    CHECK(!server.owns(2) && network.closed.empty());

    Network relayed; Room room(relayed); room.set_simulation(assets);
    for (unsigned player = 1; player <= 2; ++player) {
        CHECK(room.join(player, static_cast<PlayerId>(player), 0)); CHECK(room.receive(player, state(), 100));
    }
    CHECK(room.start(Mode::team, round.level, 100));
    for (unsigned player = 3; player <= 4; ++player) {
        CHECK(room.join(player, static_cast<PlayerId>(player), 0)); CHECK(room.receive(player, state(), 100));
    }
    Motion motion; motion.player = 3; motion.epoch = 1; motion.sequence = 1; motion.stamp = 100;
    motion.frame = motion.step = motion.divisions = 1; motion.direction = 1;
    const auto packet = encode_motion(motion); CHECK(packet);
    relayed.sent.clear();
    CHECK(room.receive(3, *packet, 101));
    CHECK(relayed.sent.size() == 1 && relayed.sent.front().to == 4 && relayed.sent.front().bytes == *packet);
}

struct CompetitiveAuthoritySession {
    Network network;
    std::shared_ptr<SimulationContent> assets = std::make_shared<SimulationContent>(*content());
    SimulationServer server{network, assets};
    RoundState round;
    std::array<SimulationMember, 3> members{{
        {1, 1, 1, "downtown_story_02.xml|player", 10},
        {2, 2, 1, "downtown_story_02.xml|player", 20},
        {3, 3, 1, "downtown_story_02.xml|player", 30}}};

    CompetitiveAuthoritySession() {
        round.round = 1; round.mode = Mode::team; round.phase = Phase::running; round.level = members[0].level;
        for (const auto& member : members) {
            auto& player = round.players[member.player];
            player.life = Life::running; player.prepared = true; player.release_at = 100;
        }
    }

    std::uint64_t begin(const SimulationMember& member, double now) {
        CHECK(server.receive(member.connection, control({{"type", "simulation_begin"}, {"round", round.round}, {"epoch", member.epoch},
            {"scene", member.scene}, {"resources", assets->fingerprint}}), round, now));
        const auto generation = network.latest(member.connection, "simulation_start", member.player).at("generation").get<std::uint64_t>();
        CHECK(server.receive(member.connection, control({{"type", "simulation_ready"}, {"generation", generation}}), round, now));
        return generation;
    }
};

void glass_breaks_are_relayed_once_to_the_other_worlds() {
    CompetitiveAuthoritySession session;
    auto& level = session.assets->levels.begin()->second;
    auto& pane = level.runners[1];
    pane.authored.attributes["Statistic"] = "Glass";
    pane.trigger_program = element("TriggerProgram", {}, {
        element("Loop", {}, {element("Events", {}, {element("OnStartGame")}),
            element("Actions", {}, {element("SetTimer", {{"Frames", "3"}})})}),
        element("Loop", {}, {element("Events", {}, {element("Timeout"), element("Collision")}),
            element("Actions", {}, {element("SetVariable", {{"Name", "$Active"}, {"Value", "0"}}), element("Execute")})})});
    auto& server = session.server;
    auto& round = session.round;
    round.players.at(2).release_at = round.players.at(3).release_at = 101.;
    server.synchronize(session.members, round);
    for (const auto& member : session.members) session.begin(member, 100.);
    server.tick(round, 100.1);
    server.tick(round, 101.1);
    std::set<std::uint64_t> recipients;
    for (const auto& packet : session.network.sent) {
        if (packet.to != 1 || !packet.bytes.starts_with("VAD1")) continue;
        const auto directive = read_world_directive(packet.bytes);
        CHECK(directive.control.kind == WorldControlKind::break_glass && directive.control.value == 1.f);
        CHECK(recipients.insert(directive.generation).second);
    }
    CHECK(recipients.size() == 2 && !recipients.contains(1));
}

void the_exit_closes_once_for_each_world_after_the_last_escape_or_pursuer_finish() {
    for (const auto mode : {Mode::hunter, Mode::infection, Mode::team}) {
        CompetitiveAuthoritySession session;
        auto& round = session.round;
        round.mode = mode;
        if (uses_contact(mode)) round.hunter = 1;
        if (mode == Mode::infection) round.players.at(1).infectious_at = 0.;
        auto& server = session.server;
        server.synchronize(session.members, round);
        for (const auto& member : session.members) session.begin(member, 100.);
        const auto closures = [&] {
            return std::ranges::count_if(session.network.sent, [](const Packet& packet) {
                return packet.to == 1 && packet.bytes.starts_with("VAD1")
                    && read_world_directive(packet.bytes).control.kind == WorldControlKind::close_exit;
            });
        };
        round.players.at(2).life = Life::finished;
        server.synchronize_rules(round);
        CHECK(closures() == 0);
        round.phase = Phase::results;
        round.players.at(1).life = Life::finished;
        if (mode == Mode::hunter) round.outcome = Outcome::hunter_finished;
        if (mode == Mode::infection) round.exit_closed_at = 102.;
        if (mode == Mode::team) round.players.at(3).life = Life::finished;
        server.synchronize_rules(round);
        server.synchronize_rules(round);
        CHECK(closures() == 3);
    }
}

void late_join_recovery_waits_for_the_replica_to_acknowledge_its_world() {
    CompetitiveAuthoritySession session;
    auto& [network, assets, server, round, members] = session;
    auto earlier = members;
    earlier[1].connection = 4;
    server.synchronize(std::span(earlier).first(2), round);
    const auto first = session.begin(earlier[0], 100);
    session.begin(earlier[1], 100);
    for (unsigned step = 1; step <= authority_history_ticks / 6 + 2; ++step) server.tick(round, 100.1 + step * .1);
    server.synchronize(members, round);
    server.tick(round, 110.4);
    CHECK(std::ranges::none_of(network.sent, [](const Packet& packet) { return packet.to == 2 && packet.bytes.starts_with("VAC1"); }));
    const std::array acknowledgements{WorldAcknowledgement{first, 0}};
    CHECK(!server.receive(2, write_authority_acknowledgements(acknowledgements), round, 110.4));
    CHECK(!server.receive(2, write_repair_request(first), round, 110.4));
    session.begin(members[1], 110.5);
    server.tick(round, 110.6);
    CHECK(std::ranges::none_of(network.sent, [](const Packet& packet) { return packet.to == 2 && packet.bytes.starts_with("VAC1"); }));
    CHECK(server.receive(2, write_authority_acknowledgements(acknowledgements), round, 110.7));
    server.tick(round, 110.8);
    CHECK(read_repair_chunk(network.chunk(2)).generation == first);
    CHECK(network.latest(2, "simulation_repair").at("tick").get<std::uint64_t>() > authority_history_ticks);
}

void competing_repair_requests_preserve_the_active_transfer() {
    CompetitiveAuthoritySession session;
    auto& [network, assets, server, round, members] = session;
    server.synchronize(members, round);
    const auto first = session.begin(members[0], 100);
    const auto second = session.begin(members[1], 100);
    CHECK(server.receive(1, write_repair_request(first), round, 101));
    CHECK(server.receive(1, write_repair_request(second), round, 101.1));
    CHECK(network.latest(1, "simulation_repair").at("generation") == first);
    CHECK(!server.receive(1, write_repair_request(second + 1), round, 101.2));
    const auto total = network.latest(1, "simulation_repair").at("bytes").get<std::size_t>();
    std::size_t received{};
    while (received < total) {
        const auto packet = network.chunk(1);
        const auto chunk = read_repair_chunk(packet);
        CHECK(chunk.generation == first && chunk.offset == received);
        received += chunk.bytes.size();
        CHECK(server.receive(1, write_repair_acknowledgement({first, chunk.transfer, received}), round, 101.3));
    }
    CHECK(server.receive(1, write_repair_request(second), round, 102.2));
    CHECK(network.latest(1, "simulation_repair").at("generation") == second);
}

void delivery_failure_does_not_interrupt_other_players() {
    CompetitiveAuthoritySession session;
    auto& [network, assets, server, round, members] = session;
    server.synchronize(members, round);
    network.unavailable = 1;
    const auto generation = session.begin(members[1], 100);
    CHECK(server.ready(2));
    CHECK(network.latest(3, "simulation_start", 2).at("generation") == generation);
    CHECK(server.receive(2, write_input_command({generation, 1, 0, ActionKey::up}), round, 100.2));
    CHECK(network.sent.back().to == 3 && network.sent.back().bytes.starts_with("VAI1"));
    CHECK(server.apply_control(2, {WorldControlKind::speed_bonus, 1.f}));
    CHECK(network.sent.back().to == 3 && network.sent.back().bytes.starts_with("VAD1"));
    ++members[1].epoch; ++members[1].scene;
    server.synchronize(members, round);
    CHECK(network.latest(3, "simulation_epoch", 2).at("generation") == generation);
    ++round.round;
    server.synchronize(members, round);
    CHECK(network.latest(3, "simulation_stop").at("generation") == generation);
    CHECK(!network.closed.empty() && std::ranges::all_of(network.closed, [](Connection id) { return id == 1; }));
}

void competitive_release_reaches_available_players_after_delivery_failure() {
    Network network; Room room(network); const auto assets = content(); room.set_simulation(assets);
    for (Connection connection : {1, 2, 3}) {
        CHECK(room.join(connection, static_cast<PlayerId>(connection), 0));
        CHECK(room.receive(connection, state(), 100));
    }
    CHECK(room.start(Mode::team, "downtown_story_02.xml|player", 100));
    for (Connection connection : {1, 2, 3}) {
        CHECK(room.receive(connection, control({{"type", "simulation_begin"}, {"round", 1}, {"epoch", 1},
            {"resources", assets->fingerprint}}), 100.1));
        const auto generation = network.latest(connection, "simulation_start", static_cast<PlayerId>(connection)).at("generation");
        CHECK(room.receive(connection, control({{"type", "simulation_ready"}, {"generation", generation}}), 100.1));
        CHECK(room.receive(connection, R"(J{"type":"one_life_event","round":1,"kind":"prepared"})", 100.1));
    }
    network.unavailable = 1;
    room.tick(100.2);
    CHECK(room.round().phase == Phase::countdown);
    const auto release = room.round().players.at(2).release_at;
    CHECK(release > 100.2);
    room.tick(release + .01);
    CHECK(room.round().phase == Phase::running);
    CHECK(network.latest(3, "one_life").at("state").at("phase") == "running");
    CHECK(!network.closed.empty() && std::ranges::all_of(network.closed, [](Connection id) { return id == 1; }));
}

std::shared_ptr<SimulationContent> combat_content() {
    auto assets = std::make_shared<SimulationContent>(*content());
    for (const auto& name : {"NHead", "NHeadF", "NWrist_1", "NShoulder_1"}) {
        NodeDefinition node; node.name = name; node.mass = 1;
        node.position = {name == std::string_view("NWrist_1") ? 50.f : -10.f, -100, 0};
        assets->assets.skeleton.nodes.push_back(node);
    }
    for (auto& frame : assets->assets.clips.at("idle.bin").frames) {
        frame.resize(assets->assets.skeleton.nodes.size());
        for (std::size_t node = 0; node < frame.size(); ++node) frame[node] = assets->assets.skeleton.nodes[node].position;
    }
    return assets;
}

void verify_hunter_request_tick(std::string_view kind) {
    auto assets = combat_content();
    auto& level = assets->levels.begin()->second;
    level.runners.resize(1); level.quad_order.clear();
    auto& clip = assets->assets.clips.at("idle.bin");
    clip.frames.resize(40, clip.frames.front());
    assets->assets.moves.at("idle").end_frame = 39;
    MovementInterval window; window.first = window.last = 3;
    MovementEventRule right; right.event = MovementEvent::key; right.key = ActionKey::right; right.reactions = {0};
    window.events.push_back(right); assets->assets.rules.moves.at("idle").intervals.push_back(window);
    assets->assets.rules.reactions.push_back(Reaction{.move = "idle"});
    WorldAuthority probe(assets->assets, *assets->find("downtown_story_02.xml|player"), {}, 1);
    while (probe.world().state().tick < 24 && !describe_actor(assets->assets, probe.world().state().actors.front().movement).run_window)
        probe.advance();
    const auto input_tick = probe.world().state().tick;
    CHECK(input_tick > 3 && input_tick < 24);

    Network network; Room room(network); room.set_simulation(assets);
    for (Connection connection : {1, 2}) {
        CHECK(room.join(connection, static_cast<PlayerId>(connection), 0));
        CHECK(room.receive(connection, state(), 100));
    }
    CHECK(room.start(Mode::hunter, "downtown_story_02.xml|player", 100));
    const auto hunter = room.round().hunter;
    std::uint64_t generation{};
    for (Connection connection : {1, 2}) {
        CHECK(room.receive(connection, control({{"type", "simulation_begin"}, {"round", 1}, {"epoch", 1}, {"resources", assets->fingerprint}}), 100.1));
        const auto start = network.latest(connection, "simulation_start", static_cast<PlayerId>(connection));
        if (connection == hunter) generation = start.at("generation");
        CHECK(room.receive(connection, control({{"type", "simulation_ready"}, {"generation", start.at("generation")}}), 100.1));
        CHECK(room.receive(connection, control({{"type", "one_life_event"}, {"round", 1}, {"kind", "prepared"}}), 100.1));
    }
    room.tick(100.2);
    const auto release = room.round().players.at(hunter).release_at;
    for (std::uint64_t tick = 0; tick <= input_tick - 3; ++tick) room.tick(release + static_cast<double>(tick) / simulation_tick_rate);
    const auto arrival = release + static_cast<double>(input_tick - 3) / simulation_tick_rate;
    const auto request = control({{"type", "one_life_event"}, {"round", 1}, {"kind", kind}, {"occurred_at", arrival},
        {"simulation", {{"generation", generation}, {"sequence", 1}, {"tick", input_tick}}}});
    CHECK(room.receive(hunter, request, arrival));
    CHECK(room.receive(hunter, request, arrival));
    CHECK(network.latest(hunter, "one_life").at("state").at("abilities").at("serial") == 0);
    for (auto tick = input_tick - 2; tick <= input_tick; ++tick) room.tick(release + static_cast<double>(tick) / simulation_tick_rate);
    const auto granted = network.latest(hunter, "one_life").at("state").at("abilities");
    if (kind == "shoot") {
        CHECK(granted.at("kind").get<std::string>() == kind && granted.at("serial") == 1);
        const auto charge = network.latest(hunter, "one_life").at("state").at("hand_charge").at("started_at").get<double>();
        CHECK(std::abs(charge - (release + static_cast<double>(input_tick) / simulation_tick_rate)) < 1e-9);
    } else {
        CHECK(granted.at("serial") == 0);
        CHECK(!valid_world_control({static_cast<WorldControlKind>(2)}));
    }
    CHECK(network.closed.empty());
}

void hunter_shoot_uses_the_predicted_input_tick_instead_of_the_arrival_frame() { verify_hunter_request_tick("shoot"); }
void legacy_sprint_request_has_no_effect() { verify_hunter_request_tick("sprint"); }

void ability_requests_are_bounded_ordered_and_bound_to_the_gameplay_generation() {
    const auto assets = combat_content(); Network network; SimulationServer server(network, assets);
    RoundState round; round.round = 1; round.mode = Mode::hunter; round.phase = Phase::running; round.hunter = 1;
    round.level = "downtown_story_02.xml|player";
    auto& participant = round.players[1]; participant.prepared = true; participant.life = Life::running; participant.release_at = 100;
    std::array members{SimulationMember{1, 1, 1, round.level}};
    server.synchronize(members, round);
    CHECK(server.receive(1, control({{"type", "simulation_begin"}, {"round", 1}, {"epoch", 1}, {"resources", assets->fingerprint}}), round, 100));
    const auto description = network.latest(1, "simulation_start", 1);
    const auto generation = description.at("generation").get<std::uint64_t>();
    CHECK(server.receive(1, control({{"type", "simulation_ready"}, {"generation", generation}}), round, 100));
    server.tick(round, 100.1); server.take_observations();
    const auto request = [&](std::uint64_t sequence, std::uint64_t tick, std::uint64_t selected = 0) {
        return Json{{"kind", "shoot"}, {"simulation", {{"generation", selected ? selected : generation}, {"sequence", sequence}, {"tick", tick}}}};
    };
    CHECK(!server.request_ability(1, request(0, 9), round));
    CHECK(!server.request_ability(1, request(1, 31), round));
    CHECK(!server.request_ability(1, {{"kind", "shoot"}}, round));
    CHECK(server.request_ability(1, request(1, 9), round));
    CHECK(server.request_ability(1, request(1, 9), round));
    CHECK(server.request_ability(1, request(3, 8), round));
    members[0].epoch = 2; server.synchronize(members, round);
    std::vector<SimulationAbilityRequest> observed;
    server.tick(round, 100.15, [&](const auto& sample) {
        if (!sample.abilities.empty()) CHECK(sample.sample.pose.tick == 9 && sample.sample.epoch == 2);
        observed.insert(observed.end(), sample.abilities.begin(), sample.abilities.end());
    });
    CHECK(observed.size() == 2 && observed[0].sequence == 1 && observed[1].sequence == 3);
    CHECK(observed[0].tick == 9 && observed[1].tick == 9);
    server.take_observations();
    CHECK(server.request_ability(1, request(4, 7), round));
    server.tick(round, 100.15);
    const auto late = server.take_observations();
    CHECK(late.size() == 1 && late[0].sample.pose.tick == 9 && late[0].abilities.size() == 1 && late[0].abilities[0].tick == 9);
    for (unsigned tick = 10; tick <= 40; ++tick) server.tick(round, 100 + tick / 60.);
    server.take_observations();
    CHECK(server.request_ability(1, request(5, 1), round));
    for (std::uint64_t sequence = 6; sequence < 134; ++sequence) CHECK(server.request_ability(1, request(sequence, 45), round));
    CHECK(!server.request_ability(1, request(134, 45), round));
    round.phase = Phase::stopping; server.tick(round, 100.7);
    for (const auto& sample : server.take_observations()) CHECK(sample.abilities.empty());
    ++round.round; server.synchronize(members, round);
    CHECK(server.request_ability(1, request(135, 45), round));
    CHECK(server.take_observations().empty() && network.closed.empty());
}

void contact_modes_use_server_geometry_and_replicated_rules() {
    auto assets = combat_content();
    Network network; SimulationServer server(network, assets);
    RoundState round; round.round = 1; round.mode = Mode::hunter; round.phase = Phase::running;
    round.level = "downtown_story_02.xml|player"; round.hunter = 1;
    for (PlayerId player : {1, 2, 3}) {
        auto& member = round.players[player]; member.life = Life::running; member.prepared = true; member.release_at = 100;
    }
    const std::array members{SimulationMember{1, 1, 3, round.level}, SimulationMember{2, 2, 4, round.level},
        SimulationMember{3, 3, 5, round.level}};
    server.synchronize(members, round);
    for (const auto& member : members) {
        CHECK(server.receive(member.connection, control({{"type", "simulation_begin"}, {"round", 1}, {"epoch", member.epoch},
            {"resources", assets->fingerprint}}), round, 100));
        const auto description = network.latest(member.connection, "simulation_start", member.player);
        CHECK(description.at("suppress_pursuer") == true);
        CHECK(server.receive(member.connection, control({{"type", "simulation_ready"}, {"generation", description.at("generation")}}), round, 100));
    }
    server.synchronize_rules(round); server.tick(round, 100.1);
    const auto observations = server.take_observations();
    CHECK(observations.size() == 18);
    for (const auto& observation : observations) {
        CHECK(observation.sample.combat && valid_combat_geometry(*observation.sample.combat));
        CHECK(observation.sample.pose.tick > 0 && observation.sample.pose.stamp > 100 && observation.sample.pose.stamp <= 100.1);
        CHECK(observation.sample.contacts.size() == 1);
    }
    const auto policy = std::ranges::find_if(network.sent, [](const auto& packet) {
        return packet.bytes.starts_with("VAD1") && read_world_directive(packet.bytes).control.kind == WorldControlKind::crouch_enabled;
    });
    CHECK(policy != network.sent.end() && policy->reliable);
    const auto track = server.infection_track(round.level);
    CHECK(track && track->start_x == 0. && track->finish_x == 1000.);
    CHECK(!server.infection_track("missing.xml|player"));
    round.mode = Mode::infection; round.players.at(1).infectious_at = 100;
    round.stage_bonus = .05f;
    server.synchronize_rules(round); server.tick(round, 100.2);
    const auto infection = server.take_observations();
    CHECK(!infection.empty() && std::ranges::none_of(infection, [](const auto& sample) { return sample.sample.combat.has_value(); }));
    const auto speed = std::ranges::find_if(network.sent, [](const auto& packet) {
        return packet.bytes.starts_with("VAD1") && read_world_directive(packet.bytes).control.kind == WorldControlKind::speed_bonus;
    });
    CHECK(speed != network.sent.end() && read_world_directive(speed->bytes).control.value == infection_speed_bonus(round));
    const auto packets = network.sent.size();
    server.synchronize_rules(round);
    CHECK(network.sent.size() == packets);
    round.recovery_speed = .9f;
    round.survivor_bonus = .2f;
    round.players.at(2).infectious_at = 101.;
    server.synchronize_rules(round);
    std::map<float, unsigned> speeds;
    for (std::size_t index = packets; index < network.sent.size(); ++index) {
        const auto& packet = network.sent[index];
        if (packet.to == 1 && packet.bytes.starts_with("VAD1")) {
            const auto update = read_world_directive(packet.bytes).control;
            if (update.kind == WorldControlKind::speed_bonus) ++speeds[update.value];
        }
    }
    CHECK(speeds.size() == 2 && speeds[.9f - 1.f] == 2 && speeds[.2f] == 1);
    CHECK(network.closed.empty());
}

std::shared_ptr<SimulationContent> struck_landing_content(unsigned finish_tick) {
    auto assets = combat_content();
    auto& simulation = assets->assets;
    auto& pose = simulation.clips.at("idle.bin").frames;
    pose.resize(31, pose.front());
    auto running = simulation.clips.at("idle.bin");
    for (std::size_t frame = 0; frame < running.frames.size(); ++frame)
        for (auto& node : running.frames[frame]) node.x += 30.f * static_cast<float>(frame);
    simulation.clips.emplace("landing.bin", std::move(running));
    const auto move = [&](std::string name, unsigned last, bool binding) {
        MoveDefinition definition; definition.name = name; definition.file_name = "idle.bin"; definition.pivot_node = "NPivot";
        definition.type = 2; definition.end_frame = last; definition.binding = binding; definition.mirror = false;
        if (binding) { definition.velocity = {30, -18, 0}; definition.gravity = {0, 2.5f, 0}; }
        simulation.moves.emplace(name, definition); simulation.rules.moves.emplace(name, MoveRules{});
    };
    move("WallRunLanding", 30, false); move("FlyObjectCollision", 20, true); move("FlyPanic", 12, true);
    simulation.moves.at("WallRunLanding").file_name = "landing.bin";
    for (const auto& name : {"WallRunLanding", "FlyObjectCollision", "FlyPanic"}) {
        Reaction reaction; reaction.move = name; reaction.first_frame = 1; simulation.rules.reactions.push_back(reaction);
    }
    const auto after = [&](std::string name, int last, ReactionId next) {
        MovementInterval interval; interval.last = last;
        MovementEventRule end; end.event = MovementEvent::end; end.reactions = {next}; interval.events.push_back(end);
        if (name == "WallRunLanding") {
            MovementEventRule run; run.event = MovementEvent::key; run.key = ActionKey::right; run.reactions = {next}; interval.events.push_back(run);
        }
        simulation.rules.moves.at(name).intervals.push_back(interval);
    };
    after("WallRunLanding", 29, 0); after("FlyObjectCollision", 55, 2); after("FlyPanic", 11, 2);
    auto level = assets->levels.begin()->second;
    level.runners[0].authored.attributes["Animation"] = "WallRunLanding|0";
    if (finish_tick) level.runners[1].trigger_program->children[0].children[1].children[0].attributes["Frames"] = std::to_string(finish_tick);
    else { level.runners.resize(1); level.quad_order.clear(); }
    assets->levels.clear();
    for (const auto& name : levels()) { level.level = name; assets->levels.emplace(name, level); }
    return assets;
}

struct HunterMatch {
    std::shared_ptr<SimulationContent> assets;
    Network network;
    Room room{network};
    std::uint32_t begun{};
    std::uint32_t loaded{};
    std::uint32_t presented{};
    std::map<PlayerId, std::uint64_t> generations;
    std::uint64_t ability{};
    unsigned impacts{};
    double now{100};
    double loading_held_until{}, presentation_held_until{};

    HunterMatch(unsigned finish_tick, std::optional<unsigned> duration, Mode mode = Mode::hunter, Route route = Route::single) : assets(struck_landing_content(finish_tick)) {
        room.set_simulation(assets);
        auto walls = Json::object();
        for (std::size_t level = 0; level < level_count; ++level) walls[level_key(level)] = Json::array();
        room.set_hunter_geometry(walls, Json::array());
        for (Connection connection : {1, 2}) {
            CHECK(room.join(connection, static_cast<PlayerId>(connection), 0));
            auto description = *read_control(state()); description["state"]["level"] = level_key(0);
            CHECK(room.receive(connection, control(description), now));
        }
        CHECK(room.invite_match(mode, route, 0, now, MatchFormat::route, duration));
    }

    void step() {
        now += 1. / simulation_tick_rate;
        const auto match = room.match_snapshot();
        if (match.at("phase") == "loading" && now >= loading_held_until) {
            const auto command = network.latest(1, "load_level");
            if (command.at("sequence") > loaded) {
                loaded = command.at("sequence");
                const auto level = static_cast<std::size_t>(std::ranges::find(levels(), command.at("level").get<std::string>()) - levels().begin());
                auto description = *read_control(state()); description["state"]["level"] = level_key(level);
                for (Connection connection : {1, 2})
                    CHECK(room.receive(connection, control(description), now));
                for (Connection connection : {1, 2})
                    CHECK(room.receive(connection, control({{"type", "level_loaded"}, {"sequence", loaded}, {"error", ""}}), now));
            }
        }
        const auto round = room.round().round;
        if (room.round().phase == Phase::preparing && round > begun) {
            begun = round; ability = 0;
            for (Connection connection : {1, 2}) {
                const auto player = static_cast<PlayerId>(connection);
                CHECK(room.receive(connection, control({{"type", "simulation_begin"}, {"round", round}, {"epoch", 1}, {"resources", assets->fingerprint}}), now));
                generations[player] = network.latest(connection, "simulation_start", player).at("generation");
                CHECK(room.receive(connection, control({{"type", "simulation_ready"}, {"generation", generations[player]}}), now));
                CHECK(room.receive(connection, control({{"type", "one_life_event"}, {"round", round}, {"kind", "prepared"}}), now));
            }
        }
        if (match.at("phase") == "between" && round > presented && now >= presentation_held_until) {
            presented = round;
            for (Connection connection : {1, 2})
                CHECK(room.receive(connection, control({{"type", "one_life_event"}, {"round", round}, {"kind", "presented"}}), now));
        }
        const auto delivered = network.sent.size();
        room.tick(now);
        CHECK(room.match_snapshot().at("phase") != "cancelled");
        for (auto packet = network.sent.begin() + static_cast<std::ptrdiff_t>(delivered); packet != network.sent.end(); ++packet)
            if (packet->to == 1 && packet->bytes.starts_with("VAD1") && read_world_directive(packet->bytes).control.kind == WorldControlKind::hit) ++impacts;
        if (network.sent.size() > 4096) network.sent.erase(network.sent.begin(), network.sent.begin() + 2048);
    }

    void shoot() {
        const auto hunter = room.round().hunter;
        const auto tick = static_cast<std::uint64_t>(std::floor((now - room.round().players.at(hunter).release_at) * simulation_tick_rate + .5));
        CHECK(room.receive(hunter, control({{"type", "one_life_event"}, {"round", room.round().round}, {"kind", "shoot"}, {"occurred_at", now},
            {"simulation", {{"generation", generations.at(hunter)}, {"sequence", ++ability}, {"tick", tick}}}}), now));
    }

    PlayerId runner() const { return room.round().hunter == 1 ? 2 : 1; }
};

double projectile_delay() {
    HunterMatch match(0, {});
    const auto hunter = [&] { return match.room.round().players.at(match.room.round().hunter).release_at; };
    while (match.room.round().phase != Phase::running) match.step();
    while (match.now < hunter() + 1) match.step();
    const auto requested = match.now;
    match.shoot();
    while (!match.impacts && match.now < requested + 4) match.step();
    CHECK(match.impacts == 1);
    return match.now - requested;
}

void a_hit_during_the_final_map_keeps_the_match_until_the_real_finish() {
    HunterMatch match(600, {});
    while (match.room.round().phase != Phase::running) match.step();
    const auto first_hunter = match.room.round().hunter;
    while (match.begun < 2 && match.now < 140.) match.step();
    CHECK(match.begun == 2 && match.room.round().hunter != first_hunter);
    while (match.room.round().phase != Phase::running) match.step();
    const auto release = match.room.round().players.at(match.room.round().hunter).release_at;
    while (match.now < release + 1) match.step();
    CHECK(match.room.match_snapshot().at("phase") == "playing");
    match.shoot();
    while (match.now < release + 5) match.step();
    CHECK(match.impacts == 1);
    CHECK(match.room.round().players.at(match.runner()).life == Life::running);
    CHECK(match.room.match_snapshot().at("phase") == "playing");
    while (match.now < release + 12 && match.room.match_snapshot().at("phase") == "playing") match.step();
    const auto result = match.room.match_snapshot();
    CHECK(result.at("phase") == "results" && result.at("outcome") != "interrupted");
    CHECK(match.room.round().players.at(match.runner()).elapsed.has_value());
    for (unsigned tick = 0; tick < 120; ++tick) match.step();
    CHECK(match.room.match_snapshot().at("outcome") == result.at("outcome"));
}

void hunter_final_turn_finishes_independently_of_the_old_clock() {
    const auto delay = projectile_delay();
    for (const auto offset : {-1., -1. / simulation_tick_rate, 0., 1. / simulation_tick_rate, 1.}) {
        HunterMatch match(540, 120);
        while (match.room.round().phase != Phase::running) match.step();
        CHECK(!match.room.match_snapshot().contains("ends_at"));
        while (match.begun < 2 && match.now < 140.) match.step();
        CHECK(match.begun == 2);
        while (match.room.round().phase != Phase::running) match.step();
        const auto deadline = match.room.round().players.at(match.room.round().hunter).release_at + 3.;
        const auto final_round = match.room.round().round;
        bool requested{};
        match.impacts = 0;
        while (match.room.match_snapshot().at("phase") != "results" && match.now < deadline + 60) {
            if (!requested && match.now >= deadline + offset - delay) { requested = true; match.shoot(); }
            match.step();
        }
        const auto result = match.room.match_snapshot();
        CHECK(requested && match.impacts == 1 && match.now > deadline + 1);
        CHECK(result.at("phase") == "results" && result.at("outcome") == "series_complete");
        CHECK(final_round > 1 && match.room.round().round == final_round);
        CHECK(match.room.round().players.at(match.runner()).life == Life::finished);
        CHECK(result.at("players").at(std::to_string(match.runner())).at("points") > 0);
        CHECK(match.network.closed.empty());
    }
}

void zero_admits_no_map_after_the_result_presentation() {
    for (const auto mode : {Mode::one_life, Mode::team}) for (const auto route : {Route::single, Route::location, Route::game}) {
        std::set<std::string> crossed, expected{"loading", "countdown", "running", "between"};
        for (const std::string hold : {"loading", "between", ""}) for (unsigned finish = 480; finish <= 1400 && (hold.empty() ? crossed != expected : !crossed.contains(hold)); finish += 23) {
            HunterMatch match(finish, 120, mode, route);
            while (match.room.round().phase != Phase::running) match.step();
            const auto zero = match.room.match_snapshot().at("ends_at").get<double>();
            const auto commands = [&] { return match.network.latest(1, "load_level").at("sequence").get<std::uint32_t>(); };
            const auto observe = [&] {
                const auto phase = match.room.match_snapshot().at("phase").get<std::string>();
                const auto state = match.room.round().phase;
                return phase != "playing" ? phase : state == Phase::running ? "running" : state == Phase::stopping ? "stopping" : "countdown";
            };
            while (match.now < zero - 1. / simulation_tick_rate) {
                if (hold == "loading" && match.now >= zero - 18) match.loading_held_until = zero + .5;
                if (hold == "between" && match.now >= zero - 7) match.presentation_held_until = zero + .5;
                match.step();
            }
            const auto phase = observe();
            const auto maps = commands();
            const auto round = match.room.round().round;
            CHECK(phase != "results" && (hold != "loading" || phase == "loading"));
            crossed.insert(phase);
            match.step();
            while (match.now < zero) match.step();
            match.step();
            CHECK((match.room.match_snapshot().at("phase") == "results") == (phase == "between"));
            while (match.room.match_snapshot().at("phase") != "results" && match.now < zero + 60) match.step();
            const auto result = match.room.match_snapshot();
            CHECK(result.at("phase") == "results" && result.at("outcome") == "time_limit" && commands() == maps);
            if (phase != "between" && phase != "stopping") {
                CHECK(match.now > zero + 1. / simulation_tick_rate && (phase == "loading" || match.room.round().round == round));
                for (const auto& [id, member] : match.room.round().players) {
                    CHECK(member.life == Life::finished && member.elapsed.has_value());
                }
            }
            for (unsigned tick = 0; tick < 300; ++tick) match.step();
            CHECK(commands() == maps && match.room.match_snapshot().at("phase") == "results");
        }
        CHECK(crossed == expected);
    }
}

void a_live_hunt_continues_past_the_match_clock() {
    HunterMatch idle(0, 120);
    while (idle.room.round().phase != Phase::running) idle.step();
    CHECK(!idle.room.match_snapshot().contains("ends_at"));
    const auto deadline = idle.room.round().start_at + 120.;
    while (idle.now < deadline + 91 && idle.room.match_snapshot().at("phase") != "results") idle.step();
    CHECK(idle.now >= deadline + 91 && idle.room.match_snapshot().at("phase") == "playing");
    CHECK(idle.room.round().round == 1 && idle.room.round().players.at(idle.runner()).life == Life::running);
}

void team_authority_owns_results_commands_and_checkpoint_recovery() {
    authority_owns_results_commands_and_checkpoint_recovery(Mode::team);
}

void authority_checks_every_route_and_series_map_before_admission() {
    auto complete = std::make_shared<SimulationContent>(*content());
    const auto source = complete->levels.begin()->second;
    for (const auto& name : levels()) {
        auto level = source; level.level = name;
        complete->levels.insert_or_assign(name, std::move(level));
    }
    CHECK(complete->supports_route(Mode::one_life, Route::game, 0));
    CHECK(complete->supports_route(Mode::team, Route::location, 0));
    CHECK(complete->supports_series(Mode::team, 0));
    CHECK(complete->supports_route(Mode::hunter, Route::single, 0));
    CHECK(complete->supports_series(Mode::infection, 0));
    auto removed = complete->levels.extract("TECHPARK_STORY_01");
    CHECK(!complete->supports_route(Mode::one_life, Route::game, 0));
    CHECK(complete->supports_route(Mode::team, Route::location, 0));
    CHECK(complete->supports_series(Mode::one_life, 0));
    CHECK(complete->supports_series(Mode::infection, 0));
    complete->levels.insert(std::move(removed));
    CHECK(complete->supports_series(Mode::one_life, 0));
    CHECK(!complete->supports_series(Mode::infection, 40));
    CHECK(complete->supports_route(Mode::infection, Route::single, 40));
    complete->levels.erase("DOWNTOWN_BONUS_06");
    CHECK(!complete->supports_series(Mode::infection, 0));
    CHECK(!complete->supports_series(Mode::one_life, 0));
    CHECK(!complete->supports_route(Mode::team, Route::single, level_count));
}

void reliable_activity_snapshots_preserve_the_scoped_payload_limit() {
    const std::string payload(max_control_size - activity_header_size, 'a');
    const auto packet = activity_stream(UINT64_MAX, payload);
    CHECK(packet && packet->size() == max_control_size);
    const auto decoded = read_activity_stream(*packet);
    CHECK(decoded && decoded->generation == UINT64_MAX && decoded->payload == payload);
    CHECK(!activity_stream(1, payload + "x") && !read_activity_stream(packet->substr(0, 12)));
    CHECK(!read_activity_datagram(*packet));
}

void server_sessions_route_authority_preparation_inputs_and_repairs() {
    Network network; GameServer server(network); const auto assets = content(); server.set_simulation(assets);
    const auto request = [&](Connection connection, Json body, double now) {
        return server.receive(connection, *activity_control(server.session(connection)->generation, body), now);
    };
    for (Connection connection : {1, 2}) {
        CHECK(server.join(connection, connection == 1 ? "runner-one" : "runner-two", 0) == SessionAdmission::accepted);
        CHECK(request(connection, *read_control(state()), 100));
        CHECK(server.session(connection)->activity == 1);
    }
    CHECK(server.public_room().start(Mode::one_life, "downtown_story_02.xml|player", 100));
    for (Connection connection : {1, 2}) {
        CHECK(request(connection, {{"type", "simulation_begin"}, {"round", 1}, {"epoch", 1}, {"resources", assets->fingerprint}}, 100.1));
        const auto start = network.latest(connection, "simulation_start", server.session(connection)->player);
        CHECK(request(connection, {{"type", "simulation_ready"}, {"generation", start.at("generation")}}, 100.1));
        CHECK(request(connection, {{"type", "one_life_event"}, {"round", 1}, {"kind", "prepared"}}, 100.1));
    }
    const auto start = network.latest(1, "simulation_start", server.session(1)->player);
    const auto generation = start.at("generation").get<std::uint64_t>();
    CHECK(server.receive(1, *activity_request(server.session(1)->generation, write_input_command({generation, 1, 0, ActionKey::up})), 100.2));
    server.tick(100.2);
    CHECK(server.public_room().round().phase == Phase::countdown);
    const auto release = server.public_room().round().players.at(server.session(1)->player).release_at;
    for (unsigned tick = 0; tick <= 120; ++tick) server.tick(release + static_cast<double>(tick) / 120);
    CHECK(server.public_room().round().players.at(server.session(1)->player).life == Life::finished);
    CHECK(server.receive(1, *activity_request(server.session(1)->generation, write_repair_request(generation)), release + 1.1));
    const auto chunk = std::ranges::find_if(network.sent.rbegin(), network.sent.rend(), [](const auto& packet) {
        const auto scoped = read_activity_stream(packet.bytes);
        return packet.to == 1 && packet.reliable && scoped && scoped->payload.starts_with("VAC1");
    });
    CHECK(chunk != network.sent.rend() && network.closed.empty());
}

void timed_matches_wait_for_the_preparation_barrier_before_scheduling_expiry() {
    std::array members{Member{1, "First", "downtown_story_02.xml|player", true},
                       Member{2, "Second", "downtown_story_02.xml|player", true}};
    Match match(Mode::one_life, Route::single, {1}, members, "authority-clock", MatchFormat::route, 120);
    match.load(1, 1000);
    CHECK(match.acknowledge(1, 1, "") && match.acknowledge(2, 1, ""));
    RoundState round; round.round = 1; round.phase = Phase::preparing;
    match.playing(round);
    CHECK(!match.match_deadline());
    round.start_at = 1005; round.phase = Phase::countdown; match.observe_round(round);
    CHECK(match.match_deadline() == 1125);
    round.start_at = 2000; match.observe_round(round);
    CHECK(match.match_deadline() == 1125);
}

void client_ability_stamps_follow_prediction_and_preserve_cosmetic_epochs() {
    const auto assets = content();
    SimulationReplicas client(assets, [](std::string, bool) { return true; });
    client.context(1, 1);
    Json description{{"type", "simulation_start"}, {"round", 1}, {"player", 1}, {"epoch", 1}, {"generation", 1},
        {"seed", 1}, {"resources", assets->fingerprint}, {"level", "downtown_story_02.xml|player"}};
    CHECK(client.receive(control(description)));
    for (unsigned tick = 0; tick < 8; ++tick) CHECK(client.own()->prediction->advance());
    Json request{{"kind", "shoot"}}; client.stamp_ability(request);
    CHECK(request.at("simulation") == Json({{"generation", 1}, {"sequence", 1}, {"tick", 8}}));
    CHECK(client.receive(control({{"type", "simulation_epoch"}, {"round", 1}, {"player", 1}, {"generation", 1}, {"epoch", 2}})));
    client.stamp_ability(request);
    CHECK(request.at("simulation").at("sequence") == 2 && client.own()->epoch == 2);
    client.own()->prediction->repair(1, 0, client.own()->prediction->confirmed().state());
    client.stamp_ability(request);
    CHECK(request.at("simulation").at("sequence") == 3 && request.at("simulation").at("tick") == 8);
    client.own()->ability_sequence = UINT64_MAX;
    bool overflow{};
    try { client.stamp_ability(request); } catch (const std::runtime_error&) { overflow = true; }
    CHECK(overflow);
    description["generation"] = 2;
    CHECK(client.receive(control(description)));
    client.stamp_ability(request);
    CHECK(request.at("simulation") == Json({{"generation", 2}, {"sequence", 1}, {"tick", 0}}));
}

void client_replicas_predict_accepted_commands_and_repair_a_divergent_journal() {
    Network network; const auto assets = content(); Room room(network); room.set_simulation(assets);
    std::vector<std::string> outgoing;
    SimulationReplicas client(assets, [&](std::string bytes, bool) { outgoing.push_back(std::move(bytes)); return true; });
    client.context(1, 1);
    std::size_t delivered{};
    const auto pump = [&](double now) {
        unsigned iterations{};
        while (delivered < network.sent.size() || !outgoing.empty()) {
            CHECK(++iterations < 1000);
            while (delivered < network.sent.size()) {
                const auto packet = network.sent[delivered++];
                if (packet.to == 1) client.receive(packet.bytes);
            }
            auto requests = std::exchange(outgoing, {});
            for (const auto& packet : requests) CHECK(room.receive(1, packet, now));
        }
    };
    for (Connection connection : {1, 2}) { CHECK(room.join(connection, static_cast<PlayerId>(connection), 0)); CHECK(room.receive(connection, state(), 100)); }
    CHECK(room.start(Mode::one_life, "downtown_story_02.xml|player", 100));
    for (Connection connection : {1, 2}) {
        CHECK(room.receive(connection, control({{"type", "simulation_begin"}, {"round", 1}, {"epoch", 1}, {"resources", assets->fingerprint}}), 100.1));
        const auto start = network.latest(connection, "simulation_start", static_cast<PlayerId>(connection));
        CHECK(room.receive(connection, control({{"type", "simulation_ready"}, {"generation", start.at("generation")}}), 100.1));
        CHECK(room.receive(connection, R"(J{"type":"one_life_event","round":1,"kind":"prepared"})", 100.1));
    }
    pump(100.1); CHECK(client.entries().size() == 2 && client.own());
    client.press(ActionKey::up); pump(100.15);
    CHECK(client.own()->prediction->pending().size() == 1);
    for (unsigned tick = 0; tick < 8; ++tick) CHECK(client.own()->prediction->advance());
    room.tick(100.2); const auto release = room.round().players.at(1).release_at;
    for (unsigned tick = 0; tick <= 120; ++tick) {
        const auto now = release + static_cast<double>(tick) / 120;
        room.tick(now); pump(now); client.acknowledge(now); pump(now);
        if (tick == 40) {
            const auto generation = client.own()->generation;
            const auto confirmed = client.own()->prediction->confirmed().state();
            auto updated = *read_control(state()); updated["state"]["epoch"] = 2;
            CHECK(room.receive(1, control(updated), now));
            room.tick(now); pump(now);
            CHECK(client.own()->generation == generation && client.own()->epoch == 2);
            CHECK(client.own()->prediction->confirmed().state() == confirmed);
        }
    }
    CHECK(client.own()->prediction->confirmed().state().outcome == WorldOutcome::won);
    CHECK(client.own()->prediction->pending().empty() && !client.own()->needs_repair);
    room.tick(release + 1.1);
    bool corrupted{};
    while (delivered < network.sent.size()) {
        auto packet = network.sent[delivered++];
        if (packet.to != 1) continue;
        if (!corrupted && packet.bytes.starts_with("VAF2")) {
            auto frame = read_authority_frame(packet.bytes);
            if (frame.generation == client.own()->generation) { frame.digest ^= 1; packet.bytes = write_authority_frame(frame); corrupted = true; }
        }
        client.receive(packet.bytes);
    }
    CHECK(corrupted && client.own()->needs_repair);
    client.acknowledge(release + 1.2); pump(release + 1.2);
    CHECK(!client.own()->needs_repair && client.own()->repairs == 1 && client.repairing() == 0);
    CHECK(client.own()->prediction->confirmed().state().outcome == WorldOutcome::won);
    CHECK(network.closed.empty());
}

}

int main() { return run_tests({a_hit_during_the_final_map_keeps_the_match_until_the_real_finish,
    hunter_final_turn_finishes_independently_of_the_old_clock, zero_admits_no_map_after_the_result_presentation, a_live_hunt_continues_past_the_match_clock, one_life_authority_owns_results_commands_and_checkpoint_recovery,
    glass_breaks_are_relayed_once_to_the_other_worlds, the_exit_closes_once_for_each_world_after_the_last_escape_or_pursuer_finish,
    late_join_recovery_waits_for_the_replica_to_acknowledge_its_world,
    competing_repair_requests_preserve_the_active_transfer, delivery_failure_does_not_interrupt_other_players,
    competitive_release_reaches_available_players_after_delivery_failure,
    hunter_shoot_uses_the_predicted_input_tick_instead_of_the_arrival_frame,
    legacy_sprint_request_has_no_effect,
    ability_requests_are_bounded_ordered_and_bound_to_the_gameplay_generation,
    client_ability_stamps_follow_prediction_and_preserve_cosmetic_epochs,
    match_loading_suspends_competitors_without_stopping_independent_players,
    native_scene_identity_is_separate_from_the_network_epoch,
    free_roam_relays_native_motion_without_creating_authoritative_worlds,
    failed_world_stops_replication_and_keeps_diagnostics_local,
    free_roam_pause_snapshot_is_bounded_and_bound_to_the_sender_and_epoch,
    independent_members_do_not_receive_competitor_worlds_or_trigger_repairs,
    contact_modes_use_server_geometry_and_replicated_rules,
    team_authority_owns_results_commands_and_checkpoint_recovery, authority_checks_every_route_and_series_map_before_admission,
    reliable_activity_snapshots_preserve_the_scoped_payload_limit, server_sessions_route_authority_preparation_inputs_and_repairs,
    timed_matches_wait_for_the_preparation_barrier_before_scheduling_expiry,
    client_replicas_predict_accepted_commands_and_repair_a_divergent_journal}); }