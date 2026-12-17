#pragma once

#include "../../simulation/movement/crouch_rules.hpp"
#include "pose_easing.hpp"

namespace multiplayer {

using simulation::crouch_duration;
using simulation::crouch_low_end;
using simulation::crouch_recovery;
using simulation::crouch_transition;

inline double crouch_animation_time(double elapsed) noexcept {
    constexpr double entry_phase_delay = .08;
    return std::max(elapsed, 0.) - entry_phase_delay * pose_ease(elapsed / crouch_transition);
}

bool runner_can_crouch(std::string_view animation, bool run_window) noexcept;

class RunnerCrouchTiming {
public:
    void update(bool ready, bool held, double now) noexcept;
    void reset() noexcept { *this = {}; }
    float weight() const noexcept { return weight_; }
    bool active() const noexcept { return active_; }
    bool low_pose() const noexcept { return low_; }
    bool rising() const noexcept { return rising_; }
    double started_at() const noexcept { return started_at_; }
    double animation_time(double now) const noexcept;

private:
    double started_at_{}, ready_at_{};
    float weight_{};
    bool armed_{}, active_{}, low_{}, rising_{};
};

}