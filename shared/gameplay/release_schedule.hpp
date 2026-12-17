#pragma once

#include <cmath>
#include <cstdint>
#include <map>

namespace multiplayer {

using PlayerId = std::uint16_t;

class ReleaseSchedule {
public:
    bool assign(PlayerId player, double delay) {
        if (!player || !std::isfinite(delay) || delay < 0.) return false;
        return delays_.try_emplace(player, delay).second;
    }

    double release_at(PlayerId player, double start_at) const {
        return start_at + delays_.at(player);
    }

    bool contains(PlayerId player) const { return delays_.contains(player); }

private:
    std::map<PlayerId, double> delays_;
};

}