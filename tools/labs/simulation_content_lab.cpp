#include "simulation/simulation_content.hpp"
#include "world/world_checkpoint.hpp"
#include "protocol/protocol.hpp"

#include <charconv>
#include <chrono>
#include <fstream>
#include <iostream>

using namespace multiplayer;
using namespace multiplayer::simulation;

int main(int count, char** arguments) {
    if (count != 4) {
        std::cerr << "Usage: vector-simulation-content-lab CONTENT TICKS REPORT\n";
        return 2;
    }
    try {
        unsigned ticks{};
        const std::string number(arguments[2]);
        const auto parsed = std::from_chars(number.data(), number.data() + number.size(), ticks);
        if (parsed.ec != std::errc{} || parsed.ptr != number.data() + number.size() || ticks > 360'000)
            throw std::invalid_argument("Invalid catalog qualification tick count");
        const auto started = std::chrono::steady_clock::now();
        const auto content = SimulationContent::load(arguments[1]);
        Json report{{"fingerprint", content->fingerprint}, {"levels", Json::array()},
            {"load_seconds", std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count()},
            {"native_game_qualification", false}};
        bool passed = true;
        for (const auto& [name, level] : content->levels) {
            Json row{{"level", name}};
            try {
                SimulationWorld world(content->assets, level);
                std::uint64_t hash = 14695981039346656037ull;
                unsigned restores{};
                for (unsigned tick = 0; tick < ticks; ++tick) {
                    world.tick();
                    if (tick % 30 == 0) {
                        const auto bytes = save_world_checkpoint(world.state());
                        hash = (hash ^ checkpoint_digest(bytes)) * 1099511628211ull;
                    }
                    if (tick == 37 || tick == 137 || tick == 337) {
                        auto uninterrupted = world;
                        SimulationWorld restored(content->assets, level);
                        restored.restore(read_world_checkpoint(save_world_checkpoint(world.state())));
                        for (unsigned next = 0; next < 17; ++next) {
                            uninterrupted.tick(); restored.tick();
                            if (uninterrupted.state() != restored.state() || uninterrupted.notices() != restored.notices())
                                throw std::runtime_error("Prepared-map checkpoint continuation mismatch");
                        }
                        ++restores;
                    }
                }
                row.update({{"status", "PASS"}, {"ticks", world.state().tick}, {"hash", hash}, {"restore_checks", restores},
                    {"outcome", static_cast<unsigned>(world.state().outcome)}});
            } catch (const std::exception& error) {
                passed = false;
                row.update({{"status", "FAIL"}, {"error", error.what()}});
            }
            std::cout << row.dump() << '\n';
            report["levels"].push_back(std::move(row));
        }
        report["status"] = passed ? "PASS" : "FAIL";
        std::ofstream output(arguments[3]);
        if (!(output << report.dump(2) << '\n')) throw std::runtime_error("Cannot write simulation catalog report");
        return passed ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}