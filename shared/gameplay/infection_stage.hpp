#pragma once

#include "round.hpp"

namespace multiplayer {

struct InfectionStage {
    ReleaseSchedule releases;
    std::vector<PlayerId> infected;
};

struct InfectionFinish {
    PlayerId player;
    bool infected;
    std::optional<double> finish_at;
};

InfectionStage infection_next_stage(std::span<const InfectionFinish> finishers);

}