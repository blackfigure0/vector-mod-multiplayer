#include "authority/authority_wire.hpp"

#include <json.hpp>

#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>

using namespace multiplayer::simulation;

namespace {

nlohmann::json qualify(const SimulationAssets& assets, const LevelAssets& level, const std::map<std::uint64_t, ActionKey>& route,
                       unsigned one_way_ticks, unsigned jitter_ticks, unsigned loss_percent) {
    WorldOptions options; options.seed = 12345;
    WorldAuthority server(assets, level, options, 17);
    WorldPrediction client(assets, level, options, 17);
    SimulationRandom network{42};
    const auto lead = one_way_ticks + jitter_ticks + 2;
    for (unsigned i = 0; i < lead; ++i) if (!client.advance()) throw std::runtime_error("Prediction lead exhausted");
    std::multimap<std::uint64_t, std::string> input_packets, snapshot_packets;
    std::uint64_t input_delivery{}, confirmed_tick{}, bytes{}, reconciliations{}, obsolete{}, divergent{}, repairs{};
    std::size_t maximum_packet{};
    const auto delayed = [&](std::uint64_t wall_tick) { return wall_tick + one_way_ticks + network.index(jitter_ticks + 1); };
    for (std::uint64_t wall = 0; wall < 3000; ++wall) {
        if (const auto input = route.find(client.predicted().state().tick); input != route.end()) {
            const auto packet = write_input_command(client.press(input->second));
            input_delivery = std::max(input_delivery, delayed(wall));
            input_packets.emplace(input_delivery, packet); bytes += packet.size();
        }
        while (!input_packets.empty() && input_packets.begin()->first <= wall) {
            const auto command = read_input_command(input_packets.begin()->second);
            if (server.submit(command) != InputAdmission::accepted || server.submit(command) != InputAdmission::duplicate)
                throw std::runtime_error("Authority failed input admission/deduplication");
            input_packets.erase(input_packets.begin());
        }
        server.advance();
        if (wall % 3 == 0) {
            auto packet = write_authority_frame(server.frame(confirmed_tick));
            bytes += packet.size(); maximum_packet = std::max(maximum_packet, packet.size());
            if (network.index(100) >= loss_percent) {
                snapshot_packets.emplace(delayed(wall), packet);
                if (network.index(10) == 0) snapshot_packets.emplace(delayed(wall), packet);
            }
        }
        while (!snapshot_packets.empty() && snapshot_packets.begin()->first <= wall) {
            const auto frame = read_authority_frame(snapshot_packets.begin()->second);
            const auto result = client.receive(frame);
            if (result == Reconciliation::advanced) { ++reconciliations; confirmed_tick = client.confirmed().state().tick; }
            else if (result == Reconciliation::obsolete) ++obsolete;
            else if (result == Reconciliation::divergent) {
                ++divergent;
                throw std::runtime_error("Unexpected state divergence at wall tick " + std::to_string(wall) +
                    ", server frame " + std::to_string(frame.tick) + ", confirmed " + std::to_string(client.confirmed().state().tick));
            }
            else throw std::runtime_error("Unexpected authority journal history gap");
            snapshot_packets.erase(snapshot_packets.begin());
        }
        if (!client.advance()) throw std::runtime_error("Prediction stalled at wall tick " + std::to_string(wall) +
            ", predicted " + std::to_string(client.predicted().state().tick) + ", confirmed " +
            std::to_string(client.confirmed().state().tick) + ", network one-way ticks " + std::to_string(one_way_ticks));
        if (wall == 1000) {
            auto corrupt = server.frame(confirmed_tick); corrupt.digest ^= 1;
            if (client.receive(corrupt) != Reconciliation::divergent) throw std::runtime_error("State divergence was not detected");
            const auto checkpoint = read_world_checkpoint(save_world_checkpoint(server.world().state()));
            client.repair(server.generation(), corrupt.confirmed_sequence, checkpoint);
            confirmed_tick = checkpoint.tick; ++repairs;
        }
    }
    const auto final = server.frame(confirmed_tick);
    if (client.receive(final) != Reconciliation::advanced || client.confirmed().state() != server.world().state() ||
        !client.pending().empty() || divergent != 0 || server.world().state().outcome != WorldOutcome::won)
        throw std::runtime_error("Authoritative route prediction did not converge to the winning server state");
    auto invalid = InputCommand{18, 18, server.world().state().tick, ActionKey::up};
    if (server.submit(invalid) != InputAdmission::wrong_generation) throw std::runtime_error("Old activity command admitted");
    invalid.generation = 17; invalid.sequence = 100;
    if (server.submit(invalid) != InputAdmission::invalid_sequence) throw std::runtime_error("Input sequence gap admitted");
    return {{"one_way_ms", one_way_ticks * 1000. / 60}, {"jitter_ms", jitter_ticks * 1000. / 60}, {"loss_percent", loss_percent},
        {"ticks", server.world().state().tick}, {"outcome", static_cast<int>(server.world().state().outcome)},
        {"state_hash", final.digest}, {"reconciliations", reconciliations}, {"obsolete_packets", obsolete},
        {"unexpected_divergence", divergent}, {"intentional_repairs", repairs}, {"replayed_ticks", client.replayed_ticks()},
        {"bytes", bytes}, {"maximum_journal_packet_bytes", maximum_packet}};
}

}

int main(int argc, char** argv) {
    try {
        if (argc != 6) throw std::invalid_argument("Usage: vector-prediction-lab CATALOG CLIPS LEVEL INPUT REPORT");
        const auto assets = load_simulation_assets(argv[1], argv[2]);
        const auto level = load_level_assets(argv[3]);
        std::ifstream input(argv[4]);
        if (!input) throw std::runtime_error("Cannot open native route input");
        std::map<std::uint64_t, ActionKey> route;
        for (const auto& row : nlohmann::json::parse(input)) route.emplace(row.at("tick"), parse_action_key(row.at("key").get<std::string>()));
        nlohmann::json scenarios = nlohmann::json::array();
        scenarios.push_back(qualify(assets, level, route, 0, 0, 0));
        scenarios.push_back(qualify(assets, level, route, 2, 1, 5));
        scenarios.push_back(qualify(assets, level, route, 4, 2, 10));
        scenarios.push_back(qualify(assets, level, route, 6, 3, 20));
        std::ofstream output(argv[5]);
        if (!(output << nlohmann::json{{"scope", "shared authoritative world with predicted input, command journal and state repair"},
            {"real_transport", false}, {"native_game_qualification", false}, {"scenarios", scenarios}}.dump(2) << '\n'))
            throw std::runtime_error("Cannot write prediction qualification");
        std::cout << scenarios.size() << " authoritative route/network scenarios passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}