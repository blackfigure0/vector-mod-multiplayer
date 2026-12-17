#pragma once

#include "gameplay/round.hpp"
#include "protocol/round_snapshot.hpp"

namespace multiplayer {

constexpr bool independent_simulation(Mode mode, Phase phase, bool participant = true) noexcept {
    return !participant || mode == Mode::free_roam || phase == Phase::idle || phase == Phase::cancelled;
}

inline bool independent_simulation(const RoundSnapshot& round, PlayerId player) noexcept {
    const auto* member = round.participant(player);
    if (round.match) {
        const auto* participant = round.match->participant(player);
        if (participant && participant->connected && round.match->phase != MatchPhase::cancelled) return false;
    }
    return independent_simulation(round.mode, round.phase, member && member->connected);
}

inline bool authoritative_simulation(const RoundSnapshot& round, PlayerId player) noexcept {
    return round.simulation_required && !independent_simulation(round, player);
}

inline bool presenting_simulation_result(const RoundSnapshot& round) noexcept {
    return round.phase == Phase::results && round.match
        && (round.match->phase == MatchPhase::between || round.match->phase == MatchPhase::results);
}

inline bool simulation_context_available(const RoundSnapshot& round, PlayerId player) noexcept {
    const auto* member = round.match ? round.match->participant(player) : nullptr;
    return !member || !member->connected || round.match->phase == MatchPhase::playing;
}

}