#pragma once

#include <algorithm>
#include <cmath>
#include <limits>
#include <cstdint>
#include <optional>

namespace multiplayer {

struct LocalTime {
    double seconds;
};

struct ServerTime {
    double seconds;
};

struct ServerClockOffset {
    double seconds;

    [[nodiscard]] ServerTime to_server(LocalTime local) const noexcept { return {local.seconds + seconds}; }
    [[nodiscard]] LocalTime to_local(ServerTime server) const noexcept { return {server.seconds - seconds}; }
};

class ServerClock {
public:
    double observe(LocalTime sent, LocalTime received, ServerTime server) noexcept {
        const auto round_trip_seconds = received.seconds - sent.seconds;
        constexpr double jitter_tolerance_seconds = .002;
        if (std::isfinite(round_trip_seconds) && round_trip_seconds >= 0
            && round_trip_seconds <= best_round_trip_seconds_ + jitter_tolerance_seconds) {
            const auto offset = server.seconds - (sent.seconds + round_trip_seconds / 2.);
            if (std::isfinite(offset)) {
                best_round_trip_seconds_ = std::min(best_round_trip_seconds_, round_trip_seconds);
                offset_ = ServerClockOffset{offset};
            }
        }
        return round_trip_seconds;
    }

    [[nodiscard]] std::optional<ServerClockOffset> offset() const noexcept { return offset_; }

    [[nodiscard]] std::optional<ServerTime> at(LocalTime local) const noexcept {
        if (!offset_) return {};
        return offset_->to_server(local);
    }

private:
    std::optional<ServerClockOffset> offset_;
    double best_round_trip_seconds_ = std::numeric_limits<double>::infinity();
};

inline constexpr double native_ticks_per_second = 60.;

[[nodiscard]] constexpr double native_elapsed_seconds(std::uint32_t elapsed_ticks) noexcept {
    return elapsed_ticks / native_ticks_per_second;
}

}