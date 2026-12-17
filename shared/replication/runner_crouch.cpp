#include "runner_crouch.hpp"

namespace multiplayer {

bool runner_can_crouch(std::string_view animation, bool run_window) noexcept {
    return simulation::grounded_crouch(animation, run_window);
}

void RunnerCrouchTiming::update(bool ready, bool held, double now) noexcept {
    const bool pressed = held && armed_;
    armed_ = !held;
    if (!ready) {
        if (active_) ready_at_ = std::min(ready_at_, now + crouch_recovery);
        active_ = false;
    } else if (pressed && now >= ready_at_) {
        started_at_ = now;
        ready_at_ = started_at_ + crouch_duration + crouch_recovery;
        active_ = true;
    }

    const auto elapsed = now - started_at_;
    active_ = active_ && elapsed < crouch_duration;
    low_ = active_ && elapsed >= crouch_transition && elapsed < crouch_low_end;
    rising_ = active_ && elapsed >= crouch_low_end;
    weight_ = active_ ? simulation::crouch_weight(elapsed) : 0.f;
}

double RunnerCrouchTiming::animation_time(double now) const noexcept {
    return crouch_animation_time(now - started_at_);
}

}