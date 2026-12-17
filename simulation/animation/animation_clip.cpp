#include "animation_clip.hpp"

#include <bit>
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace multiplayer::simulation {
namespace {

class AnimationReader {
public:
    explicit AnimationReader(std::span<const std::byte> bytes) : bytes_(bytes) {}

    std::size_t remaining() const { return bytes_.size() - offset_; }

    std::uint32_t integer() {
        require(4);
        std::uint32_t value{};
        for (unsigned shift = 0; shift < 32; shift += 8)
            value |= std::to_integer<std::uint32_t>(bytes_[offset_++]) << shift;
        return value;
    }

    float coordinate() { return std::bit_cast<float>(integer()); }

    void frame_flag() { require(1); ++offset_; }

private:
    void require(std::size_t count) const {
        if (count > remaining()) throw std::invalid_argument("Truncated animation binary");
    }

    std::span<const std::byte> bytes_;
    std::size_t offset_{};
};

}

AnimationClip decode_animation(std::span<const std::byte> bytes) {
    static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
    AnimationReader reader(bytes);
    const auto count = reader.integer();
    if (count == 0 || count > 100'000 || count > reader.remaining() / 5)
        throw std::invalid_argument("Invalid animation frame count");
    AnimationClip clip;
    clip.frames.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        reader.frame_flag();
        const auto nodes = reader.integer();
        if (nodes == 0 || nodes > 4096 || nodes > reader.remaining() / 12)
            throw std::invalid_argument("Invalid animation node count");
        auto& frame = clip.frames.emplace_back();
        frame.reserve(nodes);
        for (std::uint32_t j = 0; j < nodes; ++j) {
            const Vector3 position{reader.coordinate(), -reader.coordinate(), reader.coordinate()};
            if (!finite(position)) throw std::invalid_argument("Non-finite animation coordinate");
            frame.push_back(position);
        }
    }
    if (reader.remaining()) throw std::invalid_argument("Unexpected animation trailing data");
    return clip;
}

}