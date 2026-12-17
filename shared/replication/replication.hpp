#pragma once

#include "client_clock.hpp"
#include "gameplay/levels.hpp"
#include "protocol/protocol.hpp"

#include <deque>

namespace multiplayer {

struct PlayerState {
    std::string level;
    std::uint32_t epoch{};
    std::optional<Json> mesh;
    Digest level_hash{};
    Digest mesh_hash{};
    std::string name = "Player";
    unsigned appearance{};
    bool one_life{};
    bool hunter{};
    bool infection{};
    bool level_control{};
    bool menu{};
    bool paused{};
    std::optional<Pose> pause_pose;
    std::optional<std::uint32_t> pause_sequence;
    std::uint64_t simulation_scene{};
};

inline bool supports_mode(const PlayerState& player, Mode mode) noexcept {
    const auto* descriptor = mode_descriptor(mode);
    return descriptor && client_supports_mode(*descriptor, player.infection);
}

std::optional<PlayerState> read_state(const Json& value);
Json write_state(const PlayerState& state);
bool valid_transition(const PlayerState& before, const PlayerState& after);
bool matches(const Pose& pose, const PlayerState& state);
bool matches(const Motion& motion, const PlayerState& state);

struct PopulationSnapshot {
    std::uint32_t revision{};
    std::array<std::uint16_t, level_count> levels{};
};

std::optional<PopulationSnapshot> read_population(const Json& value);

class SimulationClock {
public:
    static constexpr double tick_seconds = native_elapsed_seconds(1);
    static constexpr double maximum_tick_lag = .05;

    void advance(std::optional<std::uint32_t> elapsed_ticks, double frame_seconds) noexcept;
    [[nodiscard]] double seconds() const noexcept { return seconds_; }
    [[nodiscard]] double lag() const noexcept { return frame_seconds_ - seconds_; }

private:
    struct CadenceSample { std::uint32_t tick; double seconds; };
    void sample_cadence(std::uint32_t tick, double seconds, double elapsed) noexcept;
    std::array<CadenceSample, 64> cadence_{};
    std::size_t cadence_count_{};
    double tick_period_{tick_seconds};
    std::optional<double> cadence_target_;
    bool started_{};
    std::optional<std::uint32_t> elapsed_ticks_;
    double frame_seconds_{};
    double seconds_{};
};

struct HunterReplayFocus {
    Point local_anchor{};
    double catch_radius{};
    double height_factor{};
};

class MotionSchedule {
public:
    bool due(double seconds, std::optional<std::uint32_t> tick = {}) const noexcept {
        return seconds + 1e-6 >= next_ && (!tick || !last_tick_ || *tick <= *last_tick_ || *tick - *last_tick_ >= 2);
    }
    void sent(double seconds, std::optional<std::uint32_t> tick = {}) noexcept;
    void reset() noexcept { next_ = 0.; last_tick_.reset(); }
private:
    double next_{};
    std::optional<std::uint32_t> last_tick_;
};

struct ReplayTiming {
    std::size_t frames{};
    double arrival_age{}, newest_age{}, playback_delay{};
    std::uint64_t accepted{}, rejected{};
};

class Replay {
public:
    bool receive(Pose pose, double arrival);
    [[nodiscard]] std::optional<Pose> visible(double now, std::optional<HunterReplayFocus> focus = {});
    [[nodiscard]] std::optional<Pose> pose_at(double replay_time) const;
    [[nodiscard]] ReplayTiming timing(double now) const noexcept;

private:
    struct DelaySample {
        double now{};
        double behind_newest{};
    };

    struct Playback {
        double now{};
        double delay{};
        bool settling{};
        std::deque<DelaySample> recent_peaks;
        double horizontal_lead{};
    };

    void advance_playback(double now);
    double target_horizontal_lead(const Pose& pose, const HunterReplayFocus& focus) const;
    bool stationary_between(double from, double to) const;
    std::deque<Pose> frames_;
    double offset_{};
    std::optional<Playback> playback_;
    double arrival_{};
    std::uint64_t accepted_{}, rejected_{};
};

}