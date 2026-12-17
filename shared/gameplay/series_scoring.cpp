#include "series_scoring.hpp"

#include "levels.hpp"

#include <algorithm>
#include <cmath>

namespace multiplayer {
namespace {

constexpr double max_speed = 5400.;
constexpr double max_scoring_gap = .25;
constexpr double min_sample_interval = .045;
constexpr double spawn_tolerance = 450.;
constexpr double trick_transition_tolerance = 80.;
constexpr double site_tolerance = 2.;
constexpr double ticks_per_second = 60.;
constexpr double tick_lead_tolerance = 6.;
constexpr double coordinate_tolerance = 2.;
constexpr std::uint32_t max_award_age = 15;
constexpr std::uint32_t max_trick_confirmation_age = 18;

double distance(Point a, Point b) {
    return std::hypot(a[0] - b[0], a[1] - b[1]);
}

bool within_trick(Point position, const ScoreTrack::Trick& trick) {
    return position[0] >= trick.x - trick_transition_tolerance
        && position[0] <= trick.x + trick.width + trick_transition_tolerance
        && position[1] >= trick.y - trick_transition_tolerance
        && position[1] <= trick.y + trick.height + trick_transition_tolerance;
}

bool matching_animation(std::string_view choices, std::string_view animation) {
    for (;;) {
        const auto separator = choices.find('|');
        if (choices.substr(0, separator) == animation) return true;
        if (separator == std::string_view::npos) return false;
        choices.remove_prefix(separator + 1);
    }
}

bool reachable(Point start, Point end, std::uint32_t ticks) {
    return distance(start, end) <= ticks * (max_speed / ticks_per_second) + coordinate_tolerance;
}

bool finite(Point position) {
    return std::isfinite(position[0]) && std::isfinite(position[1]);
}

}

std::shared_ptr<const ScoreCatalog> read_score_catalog(const Json& document) {
    auto sites = std::make_shared<ScoreCatalog>();
    for (const auto& [name, data] : document.items()) {
        auto& track = (*sites)[name];
        track.spawn = data.at("spawn").get<Point>();
        for (const auto& row : data.at("cubes")) {
            track.cubes.push_back({row.at(0).get<double>(), row.at(1).get<double>(), row.at(2).get<double>()});
        }
        for (const auto& row : data.at("tricks")) {
            track.tricks.push_back({row.at(0).get<double>(), row.at(1).get<double>(), row.at(2).get<double>(),
                                    row.at(3).get<double>(), row.at(4).get<std::string>(), row.at(5).get<std::string>()});
        }
    }
    return sites;
}

ScoreCounts SeriesScoring::totals() const {
    if (!sites_ || level_ >= levels().size()) return {};
    const auto track = sites_->find(levels()[level_]);
    if (track == sites_->end()) return {};
    return {static_cast<unsigned>(track->second.cubes.size()), static_cast<unsigned>(track->second.tricks.size())};
}

void SeriesScoring::reset(std::size_t level) {
    level_ = level;
    players_.clear();
}

ScoreCounts SeriesScoring::observe(PlayerId player, double released_at, double stamp, std::uint32_t tick,
                                  Point position, std::span<const ScoreAward> awards, std::string_view animation) {
    if (!sites_ || level_ >= levels().size() || stamp < released_at || !std::isfinite(stamp) || !finite(position)) return {};
    const auto found = sites_->find(levels()[level_]);
    if (found == sites_->end()) return {};
    const auto& track = found->second;
    auto current = players_.find(player);
    if (current == players_.end()) {
        const auto spawn_distance = distance(track.spawn, position);
        if (spawn_distance <= spawn_tolerance + max_speed * std::min(stamp - released_at, .5)) {
            players_.emplace(player, Progress{stamp, tick, position,
                std::vector<bool>(track.cubes.size()), std::vector<bool>(track.tricks.size()), {}});
        }
        return {};
    }
    auto& progress = current->second;
    const auto interval = stamp - progress.stamp;
    if (tick <= progress.tick || interval <= 0. || (awards.empty() && interval < min_sample_interval)
        || !reachable(progress.position, position, tick - progress.tick)
        || tick - progress.tick > interval * ticks_per_second + tick_lead_tolerance
        || distance(progress.position, position) > max_speed * interval + coordinate_tolerance) return {};
    ScoreCounts confirmed;
    if (interval <= max_scoring_gap) {
        for (const auto& award : awards) {
            if (award.tick <= progress.tick || award.tick > tick || tick - award.tick > max_award_age
                || !finite(award.position) || !finite(award.site)
                || !reachable(progress.position, award.position, award.tick - progress.tick)
                || !reachable(award.position, position, tick - award.tick)) continue;
            if (award.kind == ScoreKind::cube) {
                for (std::size_t i = 0; i < track.cubes.size(); ++i) {
                    const auto& cube = track.cubes[i];
                    const Point center{cube.x, cube.y};
                    if (!progress.cubes[i] && distance(award.site, center) <= site_tolerance
                        && distance(award.position, center) <= cube.radius + coordinate_tolerance) {
                        progress.cubes[i] = true;
                        ++confirmed.cubes;
                        break;
                    }
                }
                continue;
            }
            for (std::size_t i = 0; i < track.tricks.size(); ++i) {
                const auto& trick = track.tricks[i];
                if (progress.tricks[i] || trick.item != award.item || !within_trick(award.position, trick)
                    || distance(award.site, {trick.x, trick.y}) > site_tolerance) continue;
                if (matching_animation(trick.animations, award.animation)) {
                    progress.tricks[i] = true;
                    ++confirmed.tricks;
                } else if (std::ranges::none_of(progress.pending_tricks,
                               [i](const auto& pending) { return pending.site == i; })) {
                    progress.pending_tricks.push_back({i, award.tick});
                }
                break;
            }
        }
    }
    std::erase_if(progress.pending_tricks, [&](const PendingTrick& pending) {
        if (progress.tricks[pending.site] || interval > max_scoring_gap
            || tick - pending.tick > max_trick_confirmation_age) return true;
        if (!matching_animation(track.tricks[pending.site].animations, animation)) return false;
        progress.tricks[pending.site] = true;
        ++confirmed.tricks;
        return true;
    });
    progress.stamp = stamp;
    progress.tick = tick;
    progress.position = position;
    return confirmed;
}

}