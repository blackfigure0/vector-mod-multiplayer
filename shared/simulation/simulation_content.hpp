#pragma once

#include "authority/authority.hpp"
#include "gameplay/levels.hpp"
#include "gameplay/modes.hpp"
#include "gameplay/series_scoring.hpp"

#include <memory>

namespace multiplayer {

struct SimulationContent {
    simulation::SimulationAssets assets;
    std::map<std::string, simulation::LevelAssets> levels;
    std::string fingerprint;
    float coin_spawn_chance{1.f};

    static std::shared_ptr<const SimulationContent> load(const std::filesystem::path& directory, float coin_spawn_chance = 1.f);
    const simulation::LevelAssets* find(std::string_view native_level) const;
    ScoreCounts score_totals(std::string_view native_level) const;
    bool supports_mode(Mode mode) const noexcept;
    bool supports_route(Mode mode, Route route, std::size_t first) const;
    bool supports_series(Mode mode, std::size_t first) const;
};

}