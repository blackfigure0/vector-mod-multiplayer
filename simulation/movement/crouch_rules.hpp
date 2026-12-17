#pragma once

#include "../tick_rate.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace multiplayer::simulation {

inline constexpr unsigned crouch_ticks = 57;
inline constexpr unsigned crouch_recovery_ticks = 90;
inline constexpr unsigned crouch_interval_ticks = crouch_ticks + crouch_recovery_ticks;
inline constexpr double crouch_duration = double(crouch_ticks) / simulation_tick_rate;
inline constexpr double crouch_recovery = double(crouch_recovery_ticks) / simulation_tick_rate;
inline constexpr double crouch_transition = .20;
inline constexpr double crouch_low_end = .50;
inline constexpr double crouch_rise = crouch_duration - crouch_low_end;

inline bool grounded_crouch(std::string_view animation, bool run_window) noexcept {
    constexpr std::string_view grounded[]{
        "RunForward", "RunForwardFromFailReverse", "RunFromInhibition", "RunInhibition", "RunReverse",
        "RunReverseFromInhibition", "SlopeRun", "Stand", "StandAfterInhibition", "StandToRun",
        "RunFast", "RunFastFromRun", "RunFastInhibition", "SlideSimple", "FastSlideSimple", "Sliding",
        "SlidingSlide", "SlidingSlideLoop", "SlopeSlide", "SlopeSlideRunOff", "SlopeFromSlideSimple", "Crawling",
        "CrawlingFromRun", "CrawlingFromRunToRun", "CrawlingFromSlideSimple", "CrawlingToRun"
    };
    constexpr std::string_view landings[]{
        "LandingLow", "LandingMiddle", "LandingStop", "LowVelocityLandingLow", "LowVelocityLandingMiddle",
        "LowVelocityLandingVeryLow", "JumpOneLegLanding", "JumpOffLanding", "SlopeLandingLow",
        "SlopeJumpOffLanding", "WallJumpLanding", "FastRunLanding", "SlopeSlideLanding"
    };
    return std::ranges::find(grounded, animation) != std::end(grounded)
        || (run_window && std::ranges::find(landings, animation) != std::end(landings));
}

inline float crouch_weight(double elapsed) noexcept {
    if (!(elapsed >= 0 && elapsed < crouch_duration)) return 0;
    const auto progress = elapsed < crouch_low_end ? elapsed / crouch_transition : (crouch_duration - elapsed) / crouch_rise;
    const auto t = std::clamp(progress, 0., 1.);
    return static_cast<float>(t * t * t * (10. + t * (6. * t - 15.)));
}

}