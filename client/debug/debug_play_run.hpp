#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace multiplayer {

class DebugPlayRun final {
public:
    void observe(std::string_view level, std::uint64_t generation, std::uint32_t tick, bool playing) {
        if (!playing || level.empty()) return;
        if (generation != generation_ || level != level_ || tick < tick_) ++id_;
        level_ = level;
        generation_ = generation;
        tick_ = tick;
    }

    std::uint64_t id() const noexcept { return id_; }
    const std::string& level() const noexcept { return level_; }

private:
    std::string level_;
    std::uint64_t id_{}, generation_{};
    std::uint32_t tick_{};
};

}