#include "infection_pulses.hpp"

namespace multiplayer {

void InfectionPulses::observe(const RoundSnapshot& state, double local_now, std::optional<double> server_now) {
    if ((state.phase != Phase::running && state.phase != Phase::stopping) || !state.infection) {
        *this = {};
        return;
    }
    const auto round = state.round;
    if (!round) return;
    if (round != round_) {
        started_.clear();
        round_ = round;
    }
    if (!server_now) return;

    constexpr double maximum_conversion_age = .35;
    constexpr double maximum_clock_lead = .025;
    for (const auto& [player, member] : state.players) {
        if (started_.size() == max_players) break;
        if (!member.infected_by || !member.infectious_at || started_.contains(player)) continue;
        const auto age_at_receipt = *server_now - (*member.infectious_at - infection_incubation);
        const bool recent = age_at_receipt >= -maximum_clock_lead && age_at_receipt <= maximum_conversion_age;
        started_.emplace(player, recent ? std::optional(local_now) : std::nullopt);
    }
}

std::optional<double> InfectionPulses::age(PlayerId player, double local_now) const {
    if (started_.empty()) return {};
    const auto found = started_.find(player);
    if (found == started_.end() || !found->second) return {};
    const auto age = local_now - *found->second;
    return age >= 0. && age < duration_seconds ? std::optional(age) : std::nullopt;
}

}