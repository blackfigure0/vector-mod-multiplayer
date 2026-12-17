#include "assets/assets.hpp"
#include "authority/checkpoint.hpp"

#include <json.hpp>

#include <fstream>
#include <bit>
#include <cstdint>
#include <iostream>
#include <stdexcept>

using namespace multiplayer::simulation;

namespace {

using LabState = PlaybackCheckpoint;

void advance(const SkeletonDefinition& definition, LabState& state, const MoveDefinition& move) {
    step_node_physics(definition, state.skeleton);
    step_move(definition, state.skeleton, state.playback, move);
    update_macro_nodes(definition, state.skeleton);
}

void hash_node_trace(std::uint64_t& hash, const SkeletonState& state) {
    for (const auto& node : state.nodes) {
        for (const auto point : {node.current, node.previous}) {
            for (const auto coordinate : {point.x, point.y, point.z}) {
                const auto bits = std::bit_cast<std::uint32_t>(coordinate);
                for (unsigned shift = 0; shift < 32; shift += 8) {
                    hash ^= (bits >> shift) & 255;
                    hash *= 1099511628211ull;
                }
            }
        }
    }
}

}

int main(int argc, char** argv) {
    if (argc != 4 && argc != 5) {
        std::cerr << "Usage: vector-simulation-lab CATALOG ANIMATION_DIRECTORY REPORT [--catalog-only]\n";
        return 2;
    }
    try {
        const auto assets = load_simulation_assets(argv[1], argv[2]);
        if (argc == 5) {
            if (std::string_view(argv[4]) != "--catalog-only") throw std::invalid_argument("Unknown simulation lab option");
            std::size_t intervals{}, events{}, reactions{};
            for (const auto& [name, rules] : assets.rules.moves) {
                intervals += rules.intervals.size();
                for (const auto& interval : rules.intervals) {
                    events += interval.events.size();
                    for (const auto& event : interval.events) reactions += event.reactions.size();
                }
            }
            const nlohmann::json report{{"moves", assets.moves.size()}, {"clips", assets.clips.size()},
                {"intervals", intervals}, {"events", events}, {"reactions", reactions},
                {"diagnostics", assets.rules.diagnostics}};
            std::ofstream output(argv[3]);
            if (!(output << report.dump(2) << '\n')) throw std::runtime_error("Cannot write simulation catalog report");
            std::cout << report.dump() << '\n';
            return 0;
        }
        nlohmann::json results = nlohmann::json::array();
        std::size_t failures{};
        for (const auto& [name, move] : assets.moves) {
            for (const auto reversed : {false, true}) {
                nlohmann::json row{{"move", name}, {"reversed", reversed}};
                try {
                    LabState state{create_skeleton(assets.skeleton), {}};
                    start_move(assets.skeleton, state.skeleton, state.playback, move,
                               assets.clips.at(move.file_name), reversed);
                    std::size_t ticks{};
                    std::uint64_t trace = 14695981039346656037ull;
                    while (state.playback.playing) {
                        if (++ticks > 100'000) throw std::runtime_error("Move failed to terminate");
                        advance(assets.skeleton, state, move);
                        hash_node_trace(trace, state.skeleton);
                        if (ticks == 1 || ticks == 13 || ticks == 47) {
                            auto replay = restore_playback_checkpoint(save_playback_checkpoint(state), assets.skeleton, move);
                            auto uninterrupted = state;
                            for (int i = 0; i < 17; ++i) advance(assets.skeleton, uninterrupted, move);
                            for (int i = 0; i < 17; ++i) advance(assets.skeleton, replay, move);
                            if (replay != uninterrupted) throw std::runtime_error("Checkpoint continuation mismatch");
                        }
                    }
                    row["ticks"] = ticks;
                    row["node_trace_fnv1a64"] = std::to_string(trace);
                    row["clip_nodes"] = assets.clips.at(move.file_name).frames.front().size();
                    row["simulated_nodes"] = state.skeleton.nodes.size();
                    row["result"] = "passed";
                } catch (const std::exception& error) {
                    row["result"] = "failed";
                    row["error"] = error.what();
                    ++failures;
                }
                results.push_back(std::move(row));
            }
        }
        const nlohmann::json report{{"scope", "isolated skeletal move playback and checkpoint continuation"},
            {"original_game_equivalence", "unverified"}, {"world_simulation", false},
            {"authoritative_networking", false}, {"moves", assets.moves.size()},
            {"clips", assets.clips.size()}, {"failures", failures}, {"results", results}};
        std::ofstream output(argv[3]);
        if (!(output << report.dump(2) << '\n')) throw std::runtime_error("Cannot write simulation report");
        std::cout << "Moves: " << assets.moves.size() << ", cases: " << results.size()
                  << ", failures: " << failures << '\n';
        return failures ? 1 : 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}