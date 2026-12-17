#pragma once

#include "protocol/round_snapshot.hpp"

namespace multiplayer {

struct HunterVisualEvent {
    PlayerId actor{};
    std::uint32_t serial{};
    bool charge{};
    bool sound{};
    double age{};
};

class HunterPresentation final {
public:
    static bool available(const RoundSnapshot& mode) noexcept;
    void reset() noexcept;
    std::span<const HunterVisualEvent> frame(const RoundSnapshot& mode, double server_now);
    std::uint64_t scope() const noexcept { return scope_; }

private:
    struct Observed {
        PlayerId actor{};
        std::uint32_t serial{};
        bool charge{};
        bool impact{};
        std::uint32_t presentation_serial{};
    };
    std::array<HunterVisualEvent, max_players + 1> events_{};
    std::array<HunterVisualEvent, max_players + 1> active_{};
    std::size_t active_count_{};
    std::array<Observed, max_players + 1> observed_{};
    std::size_t next_observed_{};
    std::string session_;
    std::uint32_t round_{};
    std::uint32_t revision_{};
    std::uint64_t scope_{};
    bool baseline_{};
};

}