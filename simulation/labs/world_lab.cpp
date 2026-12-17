#include "world/world.hpp"
#include "world/world_checkpoint.hpp"

#include <json.hpp>

#include <charconv>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>

using namespace multiplayer::simulation;

int main(int argc, char** argv) {
    if (argc != 7 && argc != 8) {
        std::cerr << "Usage: vector-world-lab CATALOG CLIPS LEVEL INPUT TICKS REPORT [--no-npcs]\n";
        return 2;
    }
    try {
        const auto assets = load_simulation_assets(argv[1], argv[2]);
        const auto level = load_level_assets(argv[3]);
        WorldOptions options;
        options.seed = 12345;
        if (argc == 8) {
            if (std::string_view(argv[7]) != "--no-npcs") throw std::invalid_argument("Unknown world lab option");
            options.simulate_npcs = false;
        }
        SimulationWorld world(assets, level, options);
        std::ifstream input(argv[4]);
        if (!input) throw std::runtime_error("Cannot open world input recording");
        std::map<std::uint64_t, ActionKey> inputs;
        for (const auto& row : nlohmann::json::parse(input)) {
            const auto key = parse_action_key(row.at("key").get<std::string>());
            if (key == ActionKey::none) throw std::invalid_argument("Unknown recorded world key");
            inputs.emplace(row.at("tick").get<std::uint64_t>(), key);
        }
        unsigned ticks{};
        const std::string count(argv[5]);
        const auto parsed = std::from_chars(count.data(), count.data() + count.size(), ticks);
        if (parsed.ec != std::errc{} || ticks > 360'000) throw std::invalid_argument("Invalid world tick count");
        nlohmann::json trajectory = nlohmann::json::array(), events = nlohmann::json::array(), commands = nlohmann::json::array();
        unsigned replay_checks{};
        std::vector<std::uint8_t> baseline;
        std::size_t checkpoint_bytes{}, delta_bytes{}, maximum_delta{};
        std::uint64_t state_hash = 14695981039346656037ull;
        const auto command = [&](SimulationWorld& simulation, std::uint64_t tick) {
            if (const auto input = inputs.find(tick); input != inputs.end()) simulation.press(simulation.controlled_actor(), input->second);
        };
        for (unsigned tick = 0; tick < ticks; ++tick) {
            if (inputs.contains(tick)) {
                const auto& movement = world.state().actors[world.controlled_actor() - 1].movement;
                const auto anchor = movement.skeleton.nodes[assets.skeleton.require("NPivot")].current;
                commands.push_back({{"tick", tick}, {"anchor", {anchor.x, anchor.y}}, {"move", movement.playback.move},
                                    {"frame", current_move_frame(movement.playback)}});
            }
            command(world, tick);
            world.tick();
            const auto encoded = save_world_checkpoint(world.state());
            const auto delta = encode_checkpoint_delta(encoded, baseline);
            if (decode_checkpoint_delta(delta, baseline) != encoded) throw std::runtime_error("World delta continuation mismatch");
            baseline = encoded;
            checkpoint_bytes += encoded.size(); delta_bytes += delta.size(); maximum_delta = std::max(maximum_delta, delta.size());
            state_hash = (state_hash ^ checkpoint_digest(encoded)) * 1099511628211ull;
            const auto& controlled = world.state().actors[world.controlled_actor() - 1].movement;
            const auto position = controlled.skeleton.nodes[assets.skeleton.require("COM")].current;
            if (tick % 3 == 0) trajectory.push_back({{"tick", tick}, {"position", {position.x, position.y, position.z}},
                {"move", controlled.playback.move}, {"frame", current_move_frame(controlled.playback)}, {"dead", controlled.dead}});
            for (const auto& notice : world.notices()) events.push_back({{"tick", notice.tick}, {"kind", static_cast<int>(notice.kind)},
                {"text", notice.text}, {"actor", notice.actor ? nlohmann::json(*notice.actor) : nlohmann::json()},
                {"runner", notice.runner ? nlohmann::json(*notice.runner) : nlohmann::json()}, {"value", notice.value}});
            if (tick == 37 || tick == 137 || tick == 337) {
                auto uninterrupted = world;
                SimulationWorld restored(assets, level, options);
                restored.restore(read_world_checkpoint(encoded));
                for (unsigned next = tick + 1; next <= tick + 37; ++next) {
                    command(uninterrupted, next); command(restored, next);
                    uninterrupted.tick(); restored.tick();
                    if (uninterrupted.state() != restored.state() || uninterrupted.notices() != restored.notices())
                        throw std::runtime_error("World checkpoint continuation mismatch");
                }
                ++replay_checks;
            }
            if (world.state().outcome != WorldOutcome::running && world.state().outcome_delay == 0) break;
        }
        const auto& controlled = world.state().actors[world.controlled_actor() - 1].movement;
        const auto position = controlled.skeleton.nodes[assets.skeleton.require("COM")].current;
        const nlohmann::json report{{"scope", "shared world with actor collisions, level scripts and physical primitives"},
            {"network_authority", false}, {"native_game_qualification", false}, {"level", level.level},
            {"ticks", world.state().tick}, {"outcome", static_cast<int>(world.state().outcome)},
            {"checkpoint_checks", replay_checks}, {"final_position", {position.x, position.y, position.z}},
            {"state_hash", state_hash}, {"checkpoint_bytes", checkpoint_bytes}, {"delta_bytes", delta_bytes},
            {"maximum_delta_bytes", maximum_delta},
            {"trajectory", trajectory}, {"events", events}, {"commands", commands}};
        std::ofstream output(argv[6]);
        if (!(output << report.dump(2) << '\n')) throw std::runtime_error("Cannot write world report");
        std::cout << "Level " << level.level << ", ticks=" << world.state().tick << ", x=" << position.x
                  << ", y=" << position.y << ", outcome=" << static_cast<int>(world.state().outcome)
                  << ", events=" << events.size() << ", checkpoint checks=" << replay_checks << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}