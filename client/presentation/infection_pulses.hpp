#pragma once

#include "protocol/round_snapshot.hpp"

#include <map>

namespace multiplayer {

class InfectionPulses {
public:
    static constexpr double duration_seconds = .26;

    void observe(const RoundSnapshot& state, double local_now, std::optional<double> server_now);
    std::optional<double> age(PlayerId player, double local_now) const;

private:
    std::uint32_t round_{};
    std::map<PlayerId, std::optional<double>> started_;
};

}