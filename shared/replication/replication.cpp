#include "replication.hpp"

#include <algorithm>
#include <cmath>

namespace multiplayer {
namespace {

constexpr double minimum_velocity_interval = .004;
constexpr double maximum_pose_gap = .100;
constexpr double maximum_prediction_distance = 60.;
constexpr double maximum_clock_lead = .5;
constexpr double stale_replay_seconds = .75;
constexpr double playback_margin = .005;
constexpr double maximum_playback_rate_change = .1;
constexpr double required_delay_window_seconds = 1.;
constexpr double stationary_tolerance = .5;
constexpr double maximum_lead_seconds = .065;
constexpr double maximum_horizontal_lead = 48.;
constexpr double horizontal_lead_rate = 150.;
constexpr double lead_fade_start_seconds = .070;
constexpr double lead_fade_seconds = .080;

bool read_flag(const Json& value, std::string_view key, bool& flag) {
    const auto found = value.find(key);
    if (found == value.end()) {
        return true;
    }
    if (!found->is_boolean()) {
        return false;
    }
    flag = found->get<bool>();
    return true;
}

bool same_mesh(const Pose& before, const Pose& after) noexcept {
    return before.epoch == after.epoch && before.player == after.player && before.level == after.level
        && before.mesh == after.mesh && before.vertices.size() == after.vertices.size()
        && before.depths.size() == after.depths.size();
}

Point lerp(Point a, Point b, double fraction) noexcept {
    return {std::lerp(a[0], b[0], fraction), std::lerp(a[1], b[1], fraction)};
}

Pose interpolate(const Pose& before, const Pose& after, double target) {
    const auto fraction = (target - before.stamp) / (after.stamp - before.stamp);
    auto result = before;
    result.stamp = target;
    result.anchor = lerp(before.anchor, after.anchor, fraction);
    for (std::size_t i = 0; i < result.vertices.size(); ++i) {
        result.vertices[i] = lerp(before.vertices[i], after.vertices[i], fraction);
    }
    for (std::size_t i = 0; i < result.depths.size(); ++i) {
        result.depths[i] = static_cast<float>(std::lerp(before.depths[i], after.depths[i], fraction));
    }
    return result;
}

Point predict_anchor(const Pose& before, const Pose& after, double target) noexcept {
    const auto interval = after.stamp - before.stamp;
    if (interval < minimum_velocity_interval || interval > maximum_pose_gap) return after.anchor;
    const auto scale = std::min(maximum_pose_gap, target - after.stamp) / interval;
    Point delta{(after.anchor[0] - before.anchor[0]) * scale,
                (after.anchor[1] - before.anchor[1]) * scale};
    const auto distance = std::hypot(delta[0], delta[1]);
    if (distance > maximum_prediction_distance) {
        delta[0] *= maximum_prediction_distance / distance;
        delta[1] *= maximum_prediction_distance / distance;
    }
    return {after.anchor[0] + delta[0], after.anchor[1] + delta[1]};
}

bool same_place(const Pose& before, const Pose& after) noexcept {
    const auto close = [](Point a, Point b) {
        return std::abs(a[0] - b[0]) <= stationary_tolerance && std::abs(a[1] - b[1]) <= stationary_tolerance;
    };
    return close(before.anchor, after.anchor) && std::ranges::equal(before.vertices, after.vertices, close)
        && std::ranges::equal(before.depths, after.depths, [](float a, float b) {
            return std::abs(a - b) <= stationary_tolerance;
        });
}

void place_at(Pose& pose, Point anchor) noexcept {
    const Point delta{anchor[0] - pose.anchor[0], anchor[1] - pose.anchor[1]};
    for (auto& vertex : pose.vertices) {
        vertex[0] += delta[0];
        vertex[1] += delta[1];
    }
    pose.anchor = anchor;
}

}

std::optional<PlayerState> read_state(const Json& value) {
    if (!value.is_object() || !value.contains("epoch")) {
        return {};
    }
    const auto epoch = integer(value["epoch"], UINT32_MAX);
    if (!epoch) {
        return {};
    }
    PlayerState state;
    state.epoch = *epoch;
    if (const auto scene = value.find("simulation_scene"); scene != value.end()) {
        if (!scene->is_number_unsigned() && (!scene->is_number_integer() || scene->get<std::int64_t>() < 0)) return {};
        state.simulation_scene = scene->get<std::uint64_t>();
    }
    const auto level = value.find("level");
    if (level != value.end() && !level->is_null()) {
        if (!level->is_string() || level->get_ref<const std::string&>().empty()
            || level->get_ref<const std::string&>().size() > 160) {
            return {};
        }
        state.level = level->get<std::string>();
        if (state.level.find('\0') != std::string::npos) {
            return {};
        }
    }
    const auto mesh = value.find("mesh");
    if (mesh != value.end() && !mesh->is_null()) {
        state.mesh = normalize_mesh(*mesh);
        if (!state.mesh) {
            return {};
        }
        try {
            state.mesh_hash = digest(control(*state.mesh));
        } catch (const std::invalid_argument&) {
            return {};
        }
    }
    if (!read_flag(value, "menu", state.menu) || !read_flag(value, "level_control", state.level_control)
        || !read_flag(value, "one_life", state.one_life) || !read_flag(value, "hunter", state.hunter)
        || !read_flag(value, "infection_v2", state.infection)
        || !read_flag(value, "paused", state.paused)
        || (state.simulation_scene && state.level.empty())
        || (state.menu && (!state.level.empty() || state.mesh))
        || (state.paused && (state.menu || state.level.empty()))) {
        return {};
    }
    const auto outfit = value.find("a");
    if (outfit != value.end()) {
        const auto code = integer(*outfit, 255);
        if (!code || !valid_appearance(*code)) {
            return {};
        }
        state.appearance = *code;
    }
    const auto nick = value.find("nickname");
    if (nick != value.end()) {
        const auto normalized = nick->is_string() ? nickname(nick->get_ref<const std::string&>()) : std::nullopt;
        if (!normalized) {
            return {};
        }
        state.name = *normalized;
    }
    if (blocked_level(state.level)) {
        state.level.clear();
        state.mesh.reset();
        state.one_life = false;
        state.hunter = false;
        state.infection = false;
        state.paused = false;
    }
    if (!state.level.empty()) {
        state.level_hash = digest(state.level);
    }
    if (const auto snapshot = value.find("pause_pose"); snapshot != value.end()) {
        if (!state.paused || !snapshot->is_array() || snapshot->size() > max_datagram_size) return {};
        std::string bytes;
        bytes.reserve(snapshot->size());
        for (const auto& byte : *snapshot) {
            const auto code = integer(byte, UINT8_MAX);
            if (!code) return {};
            bytes.push_back(static_cast<char>(*code));
        }
        state.pause_pose = decode_pose(bytes);
        if (!state.pause_pose || !matches(*state.pause_pose, state)) return {};
    }
    if (const auto sequence = value.find("pause_sequence"); sequence != value.end()) {
        state.pause_sequence = integer(*sequence, UINT32_MAX);
        if (!state.paused || !state.pause_sequence || (state.pause_pose && state.pause_pose->sequence != *state.pause_sequence)) return {};
    }
    try {
        if (control(write_state(state)).size() > max_control_size - 128) return {};
    } catch (const std::invalid_argument&) {
        return {};
    }
    return state;
}

Json write_state(const PlayerState& state) {
    Json value{{"level", state.level.empty() ? Json(nullptr) : Json(state.level)},
            {"epoch", state.epoch}, {"mesh", state.mesh ? *state.mesh : Json(nullptr)},
            {"a", state.appearance}, {"nickname", state.name}, {"one_life", state.one_life},
            {"hunter", state.hunter}, {"level_control", state.level_control}, {"menu", state.menu}};
    if (state.infection) value["infection_v2"] = true;
    if (state.paused) value["paused"] = true;
    if (state.paused && state.pause_sequence) value["pause_sequence"] = *state.pause_sequence;
    if (state.paused && state.pause_pose) {
        const auto bytes = encode_pose(*state.pause_pose);
        if (!bytes) throw std::invalid_argument("Invalid frozen player pose");
        value["pause_pose"] = std::vector<std::uint8_t>(bytes->begin(), bytes->end());
    }
    if (state.simulation_scene) value["simulation_scene"] = state.simulation_scene;
    return value;
}

std::optional<PopulationSnapshot> read_population(const Json& value) {
    if (!value.is_object()) return {};
    const auto revision = integer(value.value("revision", Json{}), UINT32_MAX);
    const auto rows = value.find("levels");
    if (!revision || !*revision || rows == value.end() || !rows->is_array() || rows->size() > level_count) return {};
    PopulationSnapshot result{*revision};
    std::optional<std::uint32_t> previous;
    for (const auto& row : *rows) {
        if (!row.is_array() || row.size() != 2) return {};
        const auto index = integer(row[0], level_count - 1);
        const auto count = integer(row[1], UINT16_MAX);
        if (!index || !count || !*count || (previous && *index <= *previous)) return {};
        result.levels[*index] = static_cast<std::uint16_t>(*count);
        previous = index;
    }
    return result;
}

bool valid_transition(const PlayerState& before, const PlayerState& after) {
    return after.epoch >= before.epoch && (before.simulation_scene == after.simulation_scene || after.epoch > before.epoch)
        && (before.appearance == after.appearance
        || (before.menu && !after.menu && !after.level.empty() && after.epoch > before.epoch));
}

bool matches(const Pose& pose, const PlayerState& state) {
    return !state.level.empty() && state.mesh && pose.epoch == state.epoch && pose.level == state.level_hash
        && pose.mesh == state.mesh_hash && pose.vertices.size() == (*state.mesh)["count"].get<unsigned>()
        && (pose.depths.empty() || state.mesh->contains("node_names"));
}

bool matches(const Motion& motion, const PlayerState& state) {
    return !state.level.empty() && state.mesh && motion.epoch == state.epoch
        && (!motion.nodes || motion.nodes == (*state.mesh)["count"].get<unsigned>());
}

void SimulationClock::sample_cadence(std::uint32_t tick, double seconds, double elapsed) noexcept {
    cadence_target_.reset();
    if (cadence_count_ == cadence_.size()) {
        std::move(cadence_.begin() + 1, cadence_.end(), cadence_.begin());
        --cadence_count_;
    }
    cadence_[cadence_count_++] = {tick, seconds};
    while (cadence_count_ > 3 && cadence_[1].seconds < seconds - .5) {
        std::move(cadence_.begin() + 1, cadence_.begin() + cadence_count_, cadence_.begin());
        --cadence_count_;
    }
    if (cadence_count_ < 3) return;
    const auto& origin = cadence_[0];
    const auto span = seconds - origin.seconds;
    const auto first_period = (cadence_[1].seconds - origin.seconds) / (cadence_[1].tick - origin.tick);
    const auto last_period = (seconds - cadence_[cadence_count_ - 2].seconds) / (tick - cadence_[cadence_count_ - 2].tick);
    const bool stable_start = cadence_count_ == 3 && std::abs(first_period - last_period) < .0001;
    if (span < .1 && !stable_start) return;
    double ticks{}, times{}, ticks_squared{}, products{};
    for (std::size_t index = 0; index < cadence_count_; ++index) {
        const auto x = static_cast<double>(cadence_[index].tick - origin.tick);
        const auto y = cadence_[index].seconds - origin.seconds;
        ticks += x; times += y; ticks_squared += x * x; products += x * y;
    }
    const auto count = static_cast<double>(cadence_count_);
    const auto denominator = ticks_squared - ticks * ticks / count;
    if (!(denominator > 0)) return;
    auto estimate = std::clamp((products - ticks * times / count) / denominator, .004, .1);
    if (std::abs(estimate - tick_seconds) < .0006) estimate = tick_seconds;
    const auto fraction = stable_start ? 1. : 1. - std::exp(-elapsed / .15);
    tick_period_ += (estimate - tick_period_) * fraction;
    cadence_target_ = seconds;
    for (std::size_t index = 0; index < cadence_count_; ++index)
        cadence_target_ = std::min(*cadence_target_, cadence_[index].seconds + (tick - cadence_[index].tick) * tick_period_);
}

void SimulationClock::advance(std::optional<std::uint32_t> elapsed_ticks, double frame_seconds) noexcept {
    if (!std::isfinite(frame_seconds) || (started_ && frame_seconds <= frame_seconds_)) return;
    const bool continuous = elapsed_ticks && elapsed_ticks_ && *elapsed_ticks >= *elapsed_ticks_;
    const auto elapsed = started_ ? frame_seconds - frame_seconds_ : 0.;
    if (continuous && *elapsed_ticks > *elapsed_ticks_ && *elapsed_ticks - *elapsed_ticks_ < 120 && elapsed < .25) {
        sample_cadence(*elapsed_ticks, frame_seconds, elapsed);
        const auto ticked = seconds_ + (*elapsed_ticks - *elapsed_ticks_) * tick_period_;
        const auto correction = cadence_target_ ? (*cadence_target_ - ticked) * (1. - std::exp(-elapsed / .15)) : 0.;
        seconds_ = std::max(seconds_, std::min(ticked + std::clamp(correction, -elapsed * .1, elapsed * .1), frame_seconds));
    } else {
        const auto previous_lag = started_ && (!elapsed_ticks || !elapsed_ticks_ || continuous) ? lag() : 0.;
        seconds_ = frame_seconds - previous_lag;
        cadence_count_ = 0;
        cadence_target_.reset();
        tick_period_ = tick_seconds;
        if (elapsed_ticks) cadence_[cadence_count_++] = {*elapsed_ticks, frame_seconds};
    }
    started_ = true;
    elapsed_ticks_ = elapsed_ticks;
    frame_seconds_ = frame_seconds;
}

void MotionSchedule::sent(double seconds, std::optional<std::uint32_t> tick) noexcept {
    if (!std::isfinite(seconds)) return;
    if (!next_) next_ = seconds + state_send_interval;
    else next_ += (std::floor(std::max(0., seconds - next_) / state_send_interval) + 1.) * state_send_interval;
    last_tick_ = tick;
}

bool Replay::receive(Pose pose, double arrival) {
    constexpr double maximum_arrival_clock_jitter = .001;
    if (!std::isfinite(arrival) || arrival < 0 || arrival + maximum_arrival_clock_jitter < arrival_
        || !std::isfinite(pose.stamp) || pose.stamp < 0) {
        ++rejected_;
        return false;
    }
    if (!frames_.empty() && pose.epoch < frames_.back().epoch) {
        ++rejected_;
        return false;
    }
    const bool same_epoch = !frames_.empty() && pose.epoch == frames_.back().epoch;
    if (same_epoch && pose.sequence <= frames_.back().sequence) {
        ++rejected_;
        return false;
    }
    arrival = std::max(arrival, arrival_);
    const auto offset = same_epoch ? offset_ : arrival - pose.stamp;
    pose.stamp += offset;
    if (!std::isfinite(pose.stamp) || pose.stamp > arrival + maximum_clock_lead || pose.stamp < arrival - 2
        || (same_epoch && pose.stamp <= frames_.back().stamp)) {
        ++rejected_;
        return false;
    }
    const bool reset = !frames_.empty() && (!same_mesh(frames_.back(), pose)
        || arrival - arrival_ >= stale_replay_seconds || pose.stamp - frames_.back().stamp >= stale_replay_seconds);
    const bool teleported = !frames_.empty() && std::hypot(pose.anchor[0] - frames_.back().anchor[0],
                                                           pose.anchor[1] - frames_.back().anchor[1]) > 700.;
    if (reset) playback_.reset();
    else if (teleported && playback_) playback_->horizontal_lead = 0.;
    if (reset || teleported) frames_.clear();
    const auto cutoff = pose.stamp - interpolation_delay - 1;
    frames_.push_back(std::move(pose));
    while (frames_.size() > 2 && (frames_[1].stamp < cutoff || frames_.size() > 256)) {
        frames_.pop_front();
    }
    offset_ = offset;
    arrival_ = arrival;
    ++accepted_;
    return true;
}

ReplayTiming Replay::timing(double now) const noexcept {
    ReplayTiming result{frames_.size(), 0., 0., playback_ ? playback_->delay : 0., accepted_, rejected_};
    if (!frames_.empty() && std::isfinite(now)) {
        result.arrival_age = now - arrival_;
        result.newest_age = now - frames_.back().stamp;
    }
    return result;
}

std::optional<Pose> Replay::visible(double now, std::optional<HunterReplayFocus> focus) {
    if (frames_.empty() || !std::isfinite(now) || now - arrival_ >= stale_replay_seconds) return {};
    const auto previous_time = playback_ ? playback_->now : now;
    advance_playback(now);
    auto pose = pose_at(playback_->now - playback_->delay);
    const auto target = focus ? target_horizontal_lead(*pose, *focus) : 0.;
    const auto step = horizontal_lead_rate * (playback_->now - previous_time);
    auto& lead = playback_->horizontal_lead;
    lead += std::clamp(target - lead, -step, step);
    if (lead != 0.) place_at(*pose, {pose->anchor[0] + lead, pose->anchor[1]});
    return pose;
}

double Replay::target_horizontal_lead(const Pose& pose, const HunterReplayFocus& focus) const {
    if (!(focus.catch_radius > 0) || !(focus.height_factor > 0) || playback_->delay <= 0.) return 0.;
    const auto distance = std::hypot(pose.anchor[0] - focus.local_anchor[0],
                                    (pose.anchor[1] - focus.local_anchor[1]) * focus.height_factor);
    const auto proximity = std::clamp(2.5 - distance / focus.catch_radius, 0., 1.);
    const auto age = playback_->now - arrival_;
    const auto freshness = std::clamp(1. - (age - lead_fade_start_seconds) / lead_fade_seconds, 0., 1.);
    if (!(proximity > 0.) || freshness == 0.) return 0.;
    const auto target_time = std::min(playback_->now, pose.stamp + maximum_lead_seconds);
    if (target_time <= pose.stamp) return 0.;
    const auto ahead = pose_at(target_time);
    const auto lead = std::clamp(ahead->anchor[0] - pose.anchor[0], -maximum_horizontal_lead, maximum_horizontal_lead);
    return proximity * freshness * lead;
}

std::optional<Pose> Replay::pose_at(double replay_time) const {
    if (frames_.empty() || !std::isfinite(replay_time)) return {};
    if (replay_time <= frames_.front().stamp) return frames_.front();
    const auto right = std::ranges::upper_bound(frames_, replay_time, {}, &Pose::stamp);
    if (right != frames_.end()) return interpolate(*std::prev(right), *right, replay_time);
    auto pose = frames_.back();
    if (frames_.size() >= 2) place_at(pose, predict_anchor(frames_[frames_.size() - 2], pose, replay_time));
    pose.stamp = replay_time;
    return pose;
}

void Replay::advance_playback(double now) {
    const auto behind_newest = std::min(now - frames_.back().stamp, maximum_pose_gap);
    if (!playback_) {
        playback_ = Playback{now, behind_newest + interpolation_delay, true, {{now, behind_newest}}};
        return;
    }
    if (now <= playback_->now) return;
    const auto elapsed = now - playback_->now;
    playback_->now = now;
    auto& peaks = playback_->recent_peaks;
    while (!peaks.empty() && peaks.back().behind_newest <= behind_newest) peaks.pop_back();
    peaks.push_back({now, behind_newest});
    while (peaks.front().now < now - required_delay_window_seconds) peaks.pop_front();
    const auto goal = peaks.front().behind_newest + playback_margin;
    if (std::abs(playback_->delay - goal) > playback_margin) playback_->settling = true;
    if (!playback_->settling) return;
    const auto step = maximum_playback_rate_change * elapsed;
    if (std::abs(goal - playback_->delay) <= step || stationary_between(now - playback_->delay, now - goal)) {
        playback_->delay = goal;
        playback_->settling = false;
    } else {
        playback_->delay += std::copysign(step, goal - playback_->delay);
    }
}

bool Replay::stationary_between(double from, double to) const {
    if (from > to) std::swap(from, to);
    const auto start = pose_at(from);
    if (!same_place(*start, *pose_at(to))) return false;
    for (auto it = std::ranges::upper_bound(frames_, from, {}, &Pose::stamp);
         it != frames_.end() && it->stamp < to; ++it) {
        if (!same_place(*start, *it)) return false;
    }
    return true;
}

}