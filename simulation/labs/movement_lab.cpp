#include "movement/actor_movement.hpp"

#include <json.hpp>

#include <charconv>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>

using namespace multiplayer::simulation;

int main(int argc, char** argv) {
    if (argc != 7) {
        std::cerr << "Usage: vector-movement-lab CATALOG CLIPS LEVEL INPUT TICKS REPORT\n";
        return 2;
    }
    try {
        const auto assets = load_simulation_assets(argv[1], argv[2]);
        const auto level = load_level_assets(argv[3]);
        auto runners = create_runner_states(level);
        auto actor = create_actor(assets, 1, "Player");
        const auto spawn = std::find_if(level.runners.begin(), level.runners.end(), [](const auto& runner) {
            return runner.kind == RunnerKind::spawn && runner.name == "DefaultSpawn";
        });
        if (spawn == level.runners.end()) throw std::invalid_argument("No DefaultSpawn in level");
        position_skeleton(assets.skeleton, actor.skeleton, spawn->position);
        reset_detector(actor.horizontal, actor.skeleton.nodes[assets.skeleton.require("DetectorH")].current);
        reset_detector(actor.vertical, actor.skeleton.nodes[assets.skeleton.require("DetectorV")].current);
        std::stringstream spawn_animation(spawn->authored.text("Animation"));
        std::string move, frame, reverse;
        std::getline(spawn_animation, move, '|'); std::getline(spawn_animation, frame, '|'); std::getline(spawn_animation, reverse, '|');
        unsigned start{};
        if (!frame.empty()) {
            const auto parsed = std::from_chars(frame.data(), frame.data() + frame.size(), start);
            if (parsed.ec != std::errc{}) throw std::invalid_argument("Invalid spawn animation frame");
        }
        force_actor_move(assets, actor, move, reverse == "1", start);
        std::map<unsigned, ActionKey> inputs;
        std::ifstream input(argv[4]);
        if (!input) throw std::runtime_error("Cannot open movement input recording");
        for (const auto& row : nlohmann::json::parse(input)) {
            const auto key = parse_action_key(row.at("key").get<std::string>());
            if (key == ActionKey::none) throw std::invalid_argument("Unknown recorded movement key");
            inputs.emplace(row.at("tick").get<unsigned>(), key);
        }
        unsigned ticks{};
        const std::string count(argv[5]);
        const auto parsed = std::from_chars(count.data(), count.data() + count.size(), ticks);
        if (parsed.ec != std::errc{} || ticks > 360'000) throw std::invalid_argument("Invalid simulation tick count");
        SimulationRandom random{12345};
        std::vector<MovementNotice> notices;
        MovementEnvironment environment{assets, level, runners, random, notices};
        nlohmann::json trajectory = nlohmann::json::array(), events = nlohmann::json::array();
        for (unsigned tick = 0; tick < ticks && actor.enabled; ++tick) {
            notices.clear();
            if (const auto command = inputs.find(tick); command != inputs.end()) actor.input.press(command->second);
            advance_actor(environment, actor);
            collide_actor(environment, actor);
            const auto position = actor.skeleton.nodes[assets.skeleton.require("COM")].current;
            if (tick % 3 == 0) trajectory.push_back({{"tick", tick}, {"position", {position.x, position.y, position.z}},
                {"move", actor.playback.move}, {"frame", current_move_frame(actor.playback)}, {"dead", actor.dead}});
            for (const auto& notice : notices) events.push_back({{"tick", tick}, {"kind", static_cast<int>(notice.kind)},
                {"text", notice.text}, {"runner", notice.runner ? nlohmann::json(*notice.runner) : nlohmann::json()}});
        }
        const auto position = actor.skeleton.nodes[assets.skeleton.require("COM")].current;
        const nlohmann::json report{{"scope", "actor movement rules and world terrain/area collisions"},
            {"level_scripts", false}, {"network_authority", false}, {"level", level.level},
            {"dead", actor.dead}, {"final_position", {position.x, position.y, position.z}},
            {"trajectory", trajectory}, {"events", events}};
        std::ofstream output(argv[6]);
        if (!(output << report.dump(2) << '\n')) throw std::runtime_error("Cannot write movement report");
        std::cout << "Level " << level.level << ", x=" << position.x << ", y=" << position.y
                  << ", dead=" << actor.dead << ", events=" << events.size() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}