#include "infection_stage.hpp"

#include <algorithm>
#include <tuple>

namespace multiplayer {
namespace {

constexpr double survivor_spread = 3.;
constexpr double minimum_chase_gap = 1.;
constexpr double maximum_chase_gap = 2.;
constexpr double maximum_delay = 6.;
constexpr double unfinished_spacing = .25;

void schedule_finishers(ReleaseSchedule& schedule, const std::vector<InfectionFinish>& group,
                        double start, double spread) {
    if (group.empty()) return;
    const auto first = *group.front().finish_at;
    const auto interval = *group.back().finish_at - first;
    const auto scale = interval > spread ? spread / interval : 1.;
    for (const auto& player : group) {
        schedule.assign(player.player, start + (*player.finish_at - first) * scale);
    }
}

}

InfectionStage infection_next_stage(std::span<const InfectionFinish> finishers) {
    InfectionStage result;
    std::vector<InfectionFinish> survivors, infected;
    std::vector<PlayerId> unfinished;
    for (const auto& player : finishers) {
        if (player.infected) result.infected.push_back(player.player);
        if (player.finish_at) {
            (player.infected ? infected : survivors).push_back(player);
        } else if (player.infected) {
            unfinished.push_back(player.player);
        }
    }
    const auto by_finish = [](const InfectionFinish& player) {
        return std::tuple{*player.finish_at, player.player};
    };
    std::ranges::sort(survivors, {}, by_finish);
    std::ranges::sort(infected, {}, by_finish);
    std::ranges::sort(unfinished);
    if (survivors.empty()) return result;

    schedule_finishers(result.releases, survivors, 0., survivor_spread);
    const auto last_survivor = *survivors.back().finish_at;
    const auto survivor_end = std::min(survivor_spread, last_survivor - *survivors.front().finish_at);
    const auto gap = infected.empty() ? minimum_chase_gap
        : std::clamp(*infected.front().finish_at - last_survivor, minimum_chase_gap, maximum_chase_gap);
    const auto infected_start = survivor_end + gap;
    const auto unfinished_interval = unfinished.empty() ? 0.
        : std::min(unfinished_spacing, (maximum_delay - infected_start) / static_cast<double>(unfinished.size()));
    const auto infected_budget = maximum_delay - infected_start
        - static_cast<double>(unfinished.size()) * unfinished_interval;
    schedule_finishers(result.releases, infected, infected_start, infected_budget);
    auto next = infected.empty() ? infected_start - unfinished_interval : result.releases.release_at(infected.back().player, 0.);
    for (const auto player : unfinished) {
        next += unfinished_interval;
        result.releases.assign(player, next);
    }
    return result;
}

}