#include "simulation_content.hpp"
#include "protocol/protocol.hpp"

#include <fstream>
#include <algorithm>
#include <cmath>
#include <set>
#include <stdexcept>

namespace multiplayer {
namespace {

std::string read_simulation_file(const std::filesystem::path& file) {
    std::ifstream input(file, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size <= 0 || size > 64 * 1024 * 1024) throw std::invalid_argument("Invalid simulation content file: " + file.string());
    std::string bytes(static_cast<std::size_t>(size), '\0');
    input.seekg(0);
    if (!input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) throw std::runtime_error("Cannot read simulation content");
    return bytes;
}

void hash_file(std::string& manifest, const std::filesystem::path& file, std::string_view label) {
    manifest.append(label); manifest.push_back('\0');
    const auto hash = digest(read_simulation_file(file));
    manifest.append(reinterpret_cast<const char*>(hash.data()), hash.size());
}

}

std::shared_ptr<const SimulationContent> SimulationContent::load(const std::filesystem::path& directory, float coin_spawn_chance) {
    if (!std::isfinite(coin_spawn_chance) || coin_spawn_chance < 0 || coin_spawn_chance > 1)
        throw std::invalid_argument("Coin spawn chance must be between zero and one");
    auto content = std::make_shared<SimulationContent>();
    content->coin_spawn_chance = coin_spawn_chance;
    content->assets = simulation::load_simulation_assets(directory / "catalog.json", directory / "clips");
    std::string manifest("Vector-authority-content-v1");
    hash_file(manifest, directory / "catalog.json", "catalog.json");
    std::set<std::string> clips;
    for (const auto& [name, move] : content->assets.moves) clips.insert(move.file_name);
    for (const auto& clip : clips) hash_file(manifest, directory / "clips" / clip, "clips/" + clip);
    std::set<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(directory / "levels"))
        if (entry.is_regular_file() && entry.path().extension() == ".json") files.insert(entry.path().filename());
    for (const auto& file : files) {
        auto level = simulation::load_level_assets(directory / "levels" / file);
        if (file.stem().string() != level.level || content->levels.contains(level.level)) throw std::invalid_argument("Invalid simulation level identity");
        simulation::SimulationWorld validate(content->assets, level);
        hash_file(manifest, directory / "levels" / file, "levels/" + file.string());
        content->levels.emplace(level.level, std::move(level));
    }
    if (content->levels.empty()) throw std::invalid_argument("Simulation level pool is empty");
    constexpr char hex[] = "0123456789abcdef";
    for (const auto byte : digest(manifest)) { content->fingerprint += hex[byte >> 4]; content->fingerprint += hex[byte & 15]; }
    return content;
}

const simulation::LevelAssets* SimulationContent::find(std::string_view native_level) const {
    if (!native_level.ends_with(".xml|player")) return nullptr;
    std::string level(native_level.substr(0, native_level.size() - 11));
    for (auto& character : level) if (character >= 'a' && character <= 'z') character -= 'a' - 'A';
    const auto found = levels.find(level);
    return found == levels.end() ? nullptr : &found->second;
}

ScoreCounts SimulationContent::score_totals(std::string_view native_level) const {
    ScoreCounts totals;
    if (const auto* level = find(native_level)) {
        for (const auto& runner : level->runners) {
            if (runner.factor != 1) continue;
            if (runner.kind == simulation::RunnerKind::item && runner.authored.integer("Type") == 0) ++totals.cubes;
            if (runner.kind == simulation::RunnerKind::area && runner.authored.text("Type") == "Trick") ++totals.tricks;
        }
    }
    return totals;
}

bool SimulationContent::supports_mode(Mode mode) const noexcept {
    const auto* descriptor = mode_descriptor(mode);
    return descriptor && descriptor->simulation_support;
}

bool SimulationContent::supports_route(Mode mode, Route route, std::size_t first) const {
    if (!supports_mode(mode) || first >= level_count) return false;
    const auto playlist = ordered_route(first, route);
    return !playlist.empty() && std::ranges::all_of(playlist, [&](const auto level) { return find(level_key(level)); });
}

bool SimulationContent::supports_series(Mode mode, std::size_t first) const {
    if (!supports_mode(mode) || first >= level_count) return false;
    const auto playlist = mode == Mode::infection ? infection_playlist(first, true) : matchmaking_playlist(first);
    return !playlist.empty() && std::ranges::all_of(playlist, [&](const auto level) { return find(level_key(level)); });
}

}