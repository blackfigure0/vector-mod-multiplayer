#include "hunter.hpp"

#include <algorithm>
#include <cmath>

namespace multiplayer {
namespace {

constexpr unsigned activity = 1;
constexpr unsigned blocked = 2;
constexpr unsigned immunity = 4;
constexpr unsigned cutscene = 8;
constexpr double maximum_contact_gap_seconds = .100000001;

bool eligible(std::uint8_t hunter, std::uint8_t runner) noexcept {
    return hunter < 16 && runner < 16
        && (hunter & (activity | blocked | immunity | cutscene)) == activity
        && (runner & (activity | blocked | cutscene)) == activity;
}

bool within(Point hunter, Point runner, const CatchRules& rules, double rear_distance = 0.) noexcept {
    const auto quantize = [](double delta) { return std::floor(std::abs(delta) * 1e7 + .5) / 1e7; };
    const auto reach = hunter[0] > runner[0] ? std::max(rules.distance, rear_distance) : rules.distance;
    const auto x = quantize((hunter[0] - runner[0]) * (rules.distance / reach));
    const auto y = quantize((hunter[1] - runner[1]) * rules.height_factor);
    return x*x + y*y < rules.distance * rules.distance;
}

std::optional<Point> target_at(const std::deque<ContactFrame>& frames, double stamp, std::uint8_t& flags) {
    const auto right = std::ranges::lower_bound(frames, stamp, {}, &ContactFrame::stamp);
    if (right != frames.end() && right->stamp == stamp) {
        flags = right->flags;
        return right->position;
    }
    if (right == frames.begin() || right == frames.end()) {
        return {};
    }
    const auto left = std::prev(right);
    const auto dt = right->stamp - left->stamp;
    if (dt > maximum_contact_gap_seconds) {
        return {};
    }
    flags = left->flags;
    const auto fraction = (stamp - left->stamp) / dt;
    return Point{std::lerp(left->position[0], right->position[0], fraction),
                 std::lerp(left->position[1], right->position[1], fraction)};
}

}

bool ContactTracker::add(PlayerId player, std::uint32_t epoch, const ContactFrame& frame, double now) {
    if (!player || !std::isfinite(now) || !std::isfinite(frame.stamp)
        || frame.stamp < now - 2. || frame.stamp > now + .025 || frame.tick == UINT32_MAX
        || std::abs(frame.position[0]) > 1e7 || std::abs(frame.position[1]) > 1e7
        || !std::isfinite(frame.position[0]) || !std::isfinite(frame.position[1]) || (frame.flags > 15 && frame.flags != 128)) {
        return false;
    }
    auto& track = tracks_[player];
    if (!track.frames.empty() && (epoch < track.epoch || (epoch == track.epoch
        && (frame.tick <= track.frames.back().tick || frame.stamp <= track.frames.back().stamp)))) {
        return false;
    }
    if (!track.frames.empty() && epoch != track.epoch) {
        track.frames.clear();
        clear_progress(player);
    }
    track.epoch = epoch;
    track.frames.push_back(frame);
    if (track.frames.size() > 96) track.frames.pop_front();
    return frame.flags < 16;
}

void ContactTracker::forget(PlayerId player) {
    tracks_.erase(player);
    clear_progress(player);
}

void ContactTracker::clear_progress(PlayerId player) {
    std::erase_if(progress_, [player](const auto& entry) {
        return entry.first.first == player || entry.first.second == player;
    });
}

bool ContactTracker::caught(PlayerId hunter, PlayerId runner, const CatchRules& rules, ContactTiming timing) {
    const auto source = tracks_.find(hunter);
    const auto target = tracks_.find(runner);
    if (source == tracks_.end() || target == tracks_.end() || !valid_rules(rules)) return false;
    auto& progress = progress_[{hunter, runner}];
    for (const auto& frame : source->second.frames) {
        if (frame.stamp < timing.eligible_after || (progress.cursor && frame.tick <= *progress.cursor)) continue;
        if (frame.stamp > target->second.frames.back().stamp) break;
        if (progress.cursor && (frame.tick != *progress.cursor + 1
            || frame.stamp - progress.stamp > maximum_contact_gap_seconds)) progress.remaining.reset();
        progress.cursor = frame.tick;
        progress.stamp = frame.stamp;
        std::uint8_t flags{};
        const auto position = target_at(target->second.frames, frame.stamp, flags);
        if (!position || !eligible(frame.flags, flags) || !within(frame.position, *position, rules, timing.rear_distance)) {
            progress.remaining.reset();
        } else if (!progress.remaining) {
            progress.remaining = rules.frames();
            progress.started_at = frame.stamp;
        } else {
            if (*progress.remaining) --*progress.remaining;
            if (*progress.remaining == 0 && frame.stamp >= timing.completed_after
                && frame.stamp - progress.started_at >= timing.minimum_duration) {
                progress.remaining.reset();
                return true;
            }
        }
    }
    return false;
}

std::optional<double> ContactTracker::horizontal_position(PlayerId id, double now) const noexcept {
    const auto track = tracks_.find(id);
    if (track == tracks_.end() || track->second.frames.empty()) return {};
    const auto& frame = track->second.frames.back();
    if (frame.stamp < now - .2 || frame.flags >= 16) return {};
    return frame.position[0];
}

double ContactTracker::horizontal_gap(PlayerId source, PlayerId target, double now) const noexcept {
    const auto a = tracks_.find(source), b = tracks_.find(target);
    if (a == tracks_.end() || b == tracks_.end() || a->second.frames.empty() || b->second.frames.empty()) return 0.;
    const auto stamp = std::min(a->second.frames.back().stamp, b->second.frames.back().stamp);
    if (stamp < now - .2) return 0.;
    std::uint8_t flags{};
    const auto first = target_at(a->second.frames, stamp, flags);
    const auto second = target_at(b->second.frames, stamp, flags);
    return first && second ? std::abs((*first)[0] - (*second)[0]) : 0.;
}

bool ContactTracker::in_catch_range(PlayerId hunter, PlayerId runner, const CatchRules& rules, double now) const noexcept {
    const auto source = tracks_.find(hunter);
    const auto target = tracks_.find(runner);
    if (source == tracks_.end() || target == tracks_.end() || source->second.frames.empty()
        || target->second.frames.empty() || !valid_rules(rules) || !std::isfinite(now)) return false;
    const auto stamp = std::min(source->second.frames.back().stamp, target->second.frames.back().stamp);
    if (stamp < now - .2 || stamp > now + .025) return false;
    std::uint8_t hunter_flags{}, runner_flags{};
    const auto a = target_at(source->second.frames, stamp, hunter_flags);
    const auto b = target_at(target->second.frames, stamp, runner_flags);
    return a && b && eligible(hunter_flags, runner_flags) && within(*a, *b, rules);
}

}