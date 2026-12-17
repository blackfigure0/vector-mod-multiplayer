#pragma once

#include "gameplay/hunter.hpp"
#include "world/world.hpp"

namespace multiplayer {

HunterSample simulation_contact(const simulation::SimulationAssets&, const simulation::SimulationWorld&,
                                std::uint32_t epoch, std::uint32_t round, double released_at, bool combat);

}