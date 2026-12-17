#include "online.hpp"
#include "network/quic.hpp"
#include "simulation/simulation_replicas.hpp"
#include "protocol/round_snapshot.hpp"
#include "authority/authority_wire.hpp"
#include "../test.hpp"

#include <chrono>
#include <cmath>
#include <ctime>
#include <fstream>
#include <iostream>
#include <thread>

using namespace multiplayer;
using namespace multiplayer::simulation;
using Clock = std::chrono::steady_clock;

namespace {

class Client final : public TransportEvents {
public:
    Client(const char* certificate, std::shared_ptr<const SimulationContent> content, bool damage)
        : transport(certificate), replicas(content, [this](std::string bytes, bool reliable) {
            const auto packet = activity_request(activity, bytes);
            return packet && transport.send(connection, *packet, reliable);
        }), resources(content->fingerprint), corrupt(damage) {
        connection = transport.connect("127.0.0.1:39829");
    }

    bool send(Json message) { return transport.send(connection, *activity_control(activity, message), true); }
    void connected(Connection) override { CHECK(transport.send(connection, control(open_admission_hello(random_online_id(), 0)), true)); }
    void disconnected(Connection) override { closed = true; }
    void disconnected(Connection, std::string_view reason, DisconnectOrigin) override {
        closed = true; std::cerr << "Transport closed: " << reason << '\n';
    }
    void message(Connection, std::string_view bytes) override {
        std::string changed;
        if (!bytes.starts_with('J')) {
            const auto scope = bytes.starts_with("VSR1") ? read_activity_stream(bytes) : read_activity_datagram(bytes);
            CHECK(scope);
            if (scope->generation != activity) return;
            bytes = scope->payload;
            if (bytes.starts_with("VAF2")) {
                if (++frames % 7 == 0) { ++dropped; return; }
                auto frame = read_authority_frame(bytes);
                if (corrupt && !damaged && frame.tick >= 120) {
                    frame.digest ^= 1; changed = write_authority_frame(frame); bytes = changed; damaged = true;
                }
            }
            CHECK(replicas.receive(bytes)); return;
        }
        const auto body = read_control(bytes); CHECK(body);
        const auto type = body->value("type", Json{});
        if (type == "activity") { activity = *activity_generation(*body); return; }
        if (type == "welcome" && !player) {
            player = body->at("player").get<PlayerId>(); replicas.context(0, player);
            PlayerState state; state.name = "Authority probe"; state.level = "downtown_story_02.xml|player";
            state.level_hash = digest(state.level); state.epoch = 1; state.one_life = state.hunter = state.level_control = true;
            state.mesh = Json{{"count", 1}, {"triangles", Json::array()}, {"capsules", Json::array()}};
            state.mesh_hash = digest(control(*state.mesh)); CHECK(send({{"type", "state"}, {"state", write_state(state)}}));
        }
        if (type == "one_life") {
            const auto decoded = decode_round_snapshot(body->at("state")); CHECK(decoded); round = *decoded; replicas.context(round.round, player);
            if (round.simulation_required && round.phase == Phase::preparing && round.participant(player) && !requested) {
                CHECK(send({{"type", "simulation_begin"}, {"round", round.round}, {"epoch", 1}, {"resources", resources}})); requested = true;
            }
        }
        if (replicas.receive(bytes) && replicas.own() && !prepared) {
            CHECK(send({{"type", "simulation_ready"}, {"generation", replicas.own()->generation}}));
            CHECK(send({{"type", "one_life_event"}, {"round", round.round}, {"kind", "prepared"}})); prepared = true;
        }
    }

    void tick(double now, const Json& inputs) {
        const auto* member = round.participant(player);
        if (member && member->prepared && member->release_at && now >= *member->release_at && round.phase != Phase::preparing) {
            auto* own = replicas.own(); CHECK(own);
            const auto target = static_cast<std::uint64_t>(std::floor((now - *member->release_at) * simulation_tick_rate)) + 10;
            for (unsigned step = 0; step < 16 && own->prediction->predicted().state().tick < target; ++step) {
                const auto tick = own->prediction->predicted().state().tick;
                while (next_input < inputs.size() && inputs[next_input].at("tick").get<std::uint64_t>() <= tick) {
                    const auto key = inputs[next_input++].at("key").get<std::string>();
                    CHECK(key == "Up" || key == "Right"); replicas.press(key == "Up" ? ActionKey::up : ActionKey::right);
                }
                if (!own->prediction->advance()) break;
            }
        }
        replicas.acknowledge(now);
        CHECK(!closed);
    }

    QuicTransport transport;
    SimulationReplicas replicas;
    std::string resources;
    Connection connection{};
    PlayerId player{};
    std::uint64_t activity{};
    RoundSnapshot round;
    std::size_t next_input{};
    unsigned frames{}, dropped{};
    bool corrupt{}, damaged{}, prepared{}, requested{}, closed{};
};

}

int main(int argc, char** argv) {
    if (argc != 5) { std::cerr << "Usage: multiplayer-simulation-quic-tests CERT KEY CONTENT INPUTS\n"; return 2; }
    try {
        const auto content = SimulationContent::load(argv[3]);
        std::ifstream input(argv[4]); const auto commands = Json::parse(input);
        QuicTransport listener; listener.listen("127.0.0.1:39829", argv[1], argv[2], max_players);
        OnlineNode node; node.node = "authority-probe"; node.region = "local"; node.room = "mixed"; node.instance = random_online_id(); node.admission = NodeAdmission::open;
        OnlineServer server(listener, node); server.gameplay().set_simulation(content);
        std::array clients{std::make_unique<Client>(argv[1], content, true), std::make_unique<Client>(argv[1], content, false),
                           std::make_unique<Client>(argv[1], content, false)};
        const auto start = Clock::now(); bool started{}; bool finished{};
        while (Clock::now() - start < std::chrono::seconds(40)) {
            const auto now = 1000. + std::chrono::duration<double>(Clock::now() - start).count() * 2.;
            server.set_time(now, static_cast<uint64_t>(std::time(nullptr))); listener.poll(server);
            for (const auto& client : clients) client->transport.poll(*client);
            if (!started && server.gameplay().public_room().player_count() == 3 &&
                std::ranges::all_of(clients, [](const auto& client) { return client->activity > 0; })) {
                CHECK(server.gameplay().public_room().start(Mode::one_life, "downtown_story_02.xml|player", now)); started = true;
            }
            server.tick(now, static_cast<uint64_t>(std::time(nullptr)));
            for (const auto& client : clients) client->tick(now, commands);
            finished = started && std::ranges::all_of(clients, [](const auto& client) {
                const auto* own = client->replicas.own();
                return own && own->prediction->confirmed().state().tick >= 2800 && own->prediction->confirmed().state().outcome == WorldOutcome::won;
            });
            if (finished) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(finished && clients[0]->damaged);
        Json report = Json::array();
        for (const auto& client : clients) {
            unsigned repairs{};
            for (const auto& [generation, entry] : client->replicas.entries()) { repairs += entry.repairs; CHECK(!entry.needs_repair); }
            CHECK(repairs == (client->corrupt ? 1u : 0u) && client->next_input == commands.size() && client->dropped > 0);
            const auto* own = client->replicas.own();
            CHECK(server.gameplay().public_room().round().players.at(client->player).life == Life::finished);
            report.push_back({{"player", client->player}, {"repairs", repairs}, {"dropped_snapshots", client->dropped},
                {"confirmed_tick", own->prediction->confirmed().state().tick}, {"commands", client->next_input}});
        }
        std::cout << Json{{"status", "PASS"}, {"real_quic", true}, {"clients", report}}.dump(2) << '\n';
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}