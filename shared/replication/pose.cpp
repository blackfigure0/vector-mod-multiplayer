#include "protocol/protocol.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <type_traits>

namespace multiplayer {
namespace {

constexpr std::size_t pose_header = 64;
constexpr std::size_t motion_header = 42;
constexpr double coordinate_limit = 1e7;
constexpr std::uint16_t motion_frames[] = {
#include "motion_frames.inc"
};

class Reader {
public:
    explicit Reader(std::string_view data) noexcept : data_(data) {}

    template<class T>
    T read() noexcept {
        using Word = std::conditional_t<sizeof(T) == 8, std::uint64_t,
                     std::conditional_t<sizeof(T) == 4, std::uint32_t,
                     std::conditional_t<sizeof(T) == 2, std::uint16_t, std::uint8_t>>>;
        std::uint64_t word{};
        for (std::size_t i = 0; i < sizeof(T); ++i) {
            word |= static_cast<std::uint64_t>(static_cast<unsigned char>(data_[i])) << (8 * i);
        }
        data_.remove_prefix(sizeof(T));
        return std::bit_cast<T>(static_cast<Word>(word));
    }

    Digest token() noexcept {
        Digest result{};
        for (auto& byte : result) {
            byte = read<std::uint8_t>();
        }
        return result;
    }

    std::size_t remaining() const noexcept { return data_.size(); }
    std::string_view view() const noexcept { return data_; }

private:
    std::string_view data_;
};

template<class T>
void append(std::string& data, T value) {
    static_assert(std::endian::native == std::endian::little);
    data.append(reinterpret_cast<const char*>(&value), sizeof(value));
}

bool valid_coordinate(double value) noexcept {
    return std::abs(value) <= coordinate_limit;
}

bool valid_motion_header(const Motion& motion) noexcept {
    return motion.player && motion.step && motion.step <= motion.divisions && motion.divisions <= 16
        && (motion.direction == -1 || motion.direction == 1) && motion.frame && motion.nodes <= max_vertices
        && motion.animation < std::size(motion_frames) && motion.frame < motion_frames[motion.animation] - 1
        && std::isfinite(motion.stamp) && motion.stamp >= 0
        && std::ranges::all_of(motion.root, valid_coordinate);
}

float half_to_float(std::uint16_t value) noexcept {
    const auto exponent = (value >> 10) & 31;
    const auto mantissa = value & 1023;
    const float sign = value & 0x8000 ? -1.f : 1.f;
    if (exponent == 31) {
        return std::numeric_limits<float>::infinity();
    }
    if (!exponent) {
        return sign * std::ldexp(static_cast<float>(mantissa), -24);
    }
    return sign * std::ldexp(static_cast<float>(mantissa + 1024), exponent - 25);
}

std::uint16_t to_half(float value) noexcept {
    const auto word = std::bit_cast<std::uint32_t>(value);
    const auto sign = (word >> 16) & 0x8000;
    const int exponent = static_cast<int>((word >> 23) & 255) - 127;
    const auto mantissa = word & 0x7fffff;
    if (exponent < -25) {
        return static_cast<std::uint16_t>(sign);
    }
    if (exponent < -14) {
        const unsigned shift = static_cast<unsigned>(-exponent - 1);
        const auto significant = mantissa | 0x800000;
        const auto rounded = (significant + (1u << (shift - 1)) - 1 + ((significant >> shift) & 1)) >> shift;
        return static_cast<std::uint16_t>(sign | rounded);
    }
    const auto rounded = (mantissa + 4095 + ((mantissa >> 13) & 1)) >> 13;
    return static_cast<std::uint16_t>(sign | (static_cast<unsigned>(exponent + 15) * 1024 + rounded));
}

class PackedValues {
public:
    explicit PackedValues(std::string_view bytes = {}) : input_(bytes) {}
    void put(std::uint32_t value, unsigned count) {
        for (unsigned bit = 0; bit < count; ++bit, ++position_) {
            if (position_ / 8 == bytes_.size()) bytes_ += '\0';
            bytes_[position_ / 8] |= static_cast<char>(((value >> bit) & 1u) << (position_ % 8));
        }
    }
    std::optional<std::uint32_t> take(unsigned count) noexcept {
        if (count > input_.size() * 8 - position_) return {};
        std::uint32_t value{};
        for (unsigned bit = 0; bit < count; ++bit, ++position_)
            value |= ((static_cast<unsigned char>(input_[position_ / 8]) >> (position_ % 8)) & 1u) << bit;
        return value;
    }
    bool finished() noexcept {
        const auto remaining = input_.size() * 8 - position_;
        return remaining < 8 && take(static_cast<unsigned>(remaining)) == 0;
    }
    const std::string& bytes() const noexcept { return bytes_; }
private:
    std::string_view input_;
    std::string bytes_;
    std::size_t position_{};
};

bool read_corrections(Reader& reader, Motion& motion, bool packed) {
    if (!motion.nodes) {
        return reader.remaining() == 0;
    }
    const auto bytes = (motion.nodes + 7u) / 8u;
    if (reader.remaining() < bytes * (packed ? 1u : 2u)) {
        return false;
    }
    Digest mask{}, wide{};
    for (unsigned i = 0; i < bytes; ++i) {
        mask[i] = reader.read<std::uint8_t>();
    }
    for (unsigned i = 0; !packed && i < bytes; ++i) {
        wide[i] = reader.read<std::uint8_t>();
        if ((wide[i] & ~mask[i]) != 0) {
            return false;
        }
    }
    if (motion.nodes % 8 && (mask[bytes - 1] >> (motion.nodes % 8))) {
        return false;
    }
    PackedValues values(packed ? reader.view() : std::string_view{});
    for (unsigned i = 0; i < motion.nodes; ++i) {
        const auto bit = 1u << (i % 8);
        if ((mask[i / 8] & bit) == 0) {
            continue;
        }
        if (packed) {
            const auto code = values.take(4);
            if (!code) return false;
            const auto bits = *code + 1;
            std::array<double, 3> delta{};
            for (auto& component : delta) {
                const auto raw = values.take(bits);
                if (!raw) return false;
                const auto signed_value = (*raw & (1u << (bits - 1)))
                    ? static_cast<std::int32_t>(*raw) - (1 << bits) : static_cast<std::int32_t>(*raw);
                component = signed_value / 4.;
            }
            motion.corrections.emplace_back(static_cast<std::uint8_t>(i), delta);
            continue;
        }
        const bool shorts = (wide[i / 8] & bit) != 0;
        if (reader.remaining() < (shorts ? 6u : 3u)) {
            return false;
        }
        std::array<double, 3> delta{};
        for (auto& component : delta) {
            component = (shorts ? reader.read<std::int16_t>() : reader.read<std::int8_t>()) / 4.;
        }
        motion.corrections.emplace_back(static_cast<std::uint8_t>(i), delta);
    }
    return !motion.corrections.empty() && (packed ? values.finished() : reader.remaining() == 0);
}

}

std::optional<Pose> decode_pose(std::string_view data) {
    const bool spatial = data.starts_with("VMP2");
    if ((!spatial && !data.starts_with("VMP1")) || data.size() < pose_header || data.size() > max_datagram_size) {
        return {};
    }
    Reader reader(data.substr(4));
    Pose pose;
    pose.player = reader.read<PlayerId>();
    pose.epoch = reader.read<std::uint32_t>();
    pose.sequence = reader.read<std::uint32_t>();
    pose.stamp = reader.read<double>();
    pose.level = reader.token();
    pose.mesh = reader.token();
    pose.anchor = {reader.read<float>(), reader.read<float>()};
    const auto count = reader.read<std::uint16_t>();
    if (count == 0 || count > max_vertices || reader.remaining() != count * (spatial ? 10u : 8u)
        || !std::isfinite(pose.stamp) || pose.stamp < 0
        || !std::ranges::all_of(pose.anchor, valid_coordinate)) {
        return {};
    }
    pose.vertices.reserve(count);
    for (unsigned i = 0; i < count; ++i) {
        const auto x = reader.read<float>();
        const auto y = reader.read<float>();
        if (!valid_coordinate(x) || !valid_coordinate(y)) {
            return {};
        }
        pose.vertices.push_back({pose.anchor[0] + x, pose.anchor[1] + y});
    }
    if (spatial) {
        pose.depths.reserve(count);
        for (unsigned i = 0; i < count; ++i) {
            const auto depth = half_to_float(reader.read<std::uint16_t>());
            if (!std::isfinite(depth)) {
                return {};
            }
            pose.depths.push_back(depth);
        }
    }
    return pose;
}

std::optional<std::string> encode_pose(const Pose& pose) {
    const auto count = pose.vertices.size();
    const bool has_depths = !pose.depths.empty();
    if (!count || count > max_vertices || !std::isfinite(pose.stamp) || pose.stamp < 0
        || !std::ranges::all_of(pose.anchor, valid_coordinate)
        || (has_depths && (pose.depths.size() != count || !std::ranges::all_of(pose.depths, valid_coordinate)))) {
        return {};
    }
    const bool spatial = has_depths && pose_header + count * 10 <= max_datagram_size
        && std::ranges::all_of(pose.depths, [](float value) { return std::abs(value) <= 65504.f; });
    std::string data = spatial ? "VMP2" : "VMP1";
    data.reserve(pose_header + count * (spatial ? 10 : 8));
    append(data, pose.player);
    append(data, pose.epoch);
    append(data, pose.sequence);
    append(data, pose.stamp);
    data.append(reinterpret_cast<const char*>(pose.level.data()), pose.level.size());
    data.append(reinterpret_cast<const char*>(pose.mesh.data()), pose.mesh.size());
    append(data, static_cast<float>(pose.anchor[0]));
    append(data, static_cast<float>(pose.anchor[1]));
    append(data, static_cast<std::uint16_t>(count));
    for (const auto& vertex : pose.vertices) {
        const auto x = vertex[0] - pose.anchor[0];
        const auto y = vertex[1] - pose.anchor[1];
        if (!valid_coordinate(x) || !valid_coordinate(y)) {
            return {};
        }
        append(data, static_cast<float>(x));
        append(data, static_cast<float>(y));
    }
    if (spatial) {
        for (const auto depth : pose.depths) {
            append(data, to_half(depth));
        }
    }
    return data;
}

std::optional<Motion> decode_motion(std::string_view data) {
    if (data.size() < motion_header || data.size() > max_datagram_size || !motion_packet(data)) {
        return {};
    }
    Reader reader(data.substr(4));
    Motion motion;
    motion.player = reader.read<PlayerId>();
    motion.epoch = reader.read<std::uint32_t>();
    motion.sequence = reader.read<std::uint32_t>();
    motion.stamp = reader.read<double>();
    for (auto& coordinate : motion.root) {
        coordinate = reader.read<std::int32_t>() / 64.;
    }
    motion.animation = reader.read<std::uint16_t>();
    motion.frame = reader.read<std::uint16_t>();
    motion.step = reader.read<std::uint8_t>();
    motion.divisions = reader.read<std::uint8_t>();
    motion.direction = reader.read<std::int8_t>();
    motion.nodes = reader.read<std::uint8_t>();
    if (!valid_motion_header(motion) || !read_corrections(reader, motion, data.starts_with("VMS2"))) {
        return {};
    }
    return motion;
}

std::optional<std::string> encode_motion(const Motion& motion, bool packed) {
    if (!valid_motion_header(motion) || (motion.nodes == 0) != motion.corrections.empty()) return {};
    std::string header("VMS1");
    append(header, motion.player); append(header, motion.epoch); append(header, motion.sequence); append(header, motion.stamp);
    for (const auto coordinate : motion.root) append(header, static_cast<std::int32_t>(std::nearbyint(coordinate * 64.)));
    append(header, motion.animation); append(header, motion.frame); append(header, motion.step); append(header, motion.divisions);
    append(header, motion.direction); append(header, motion.nodes);
    const auto mask_bytes = (motion.nodes + 7u) / 8u;
    std::string mask(mask_bytes, '\0'), wide(mask_bytes, '\0'), legacy_values;
    PackedValues packed_values;
    int previous = -1;
    for (const auto& [index, delta] : motion.corrections) {
        if (index >= motion.nodes || index <= previous) return {};
        previous = index;
        std::array<std::int32_t, 3> values{};
        unsigned bits = 1;
        for (unsigned axis = 0; axis < 3; ++axis) {
            const auto quantized = delta[axis] * 4.;
            if (!std::isfinite(quantized) || quantized < -32768 || quantized > 32767 || quantized != std::nearbyint(quantized)) return {};
            values[axis] = static_cast<std::int32_t>(quantized);
            while (values[axis] < -(1 << (bits - 1)) || values[axis] >= (1 << (bits - 1))) ++bits;
        }
        mask[index / 8] |= static_cast<char>(1u << (index % 8));
        const bool large = bits > 8;
        if (large) wide[index / 8] |= static_cast<char>(1u << (index % 8));
        for (const auto value : values) {
            if (large) append(legacy_values, static_cast<std::int16_t>(value));
            else append(legacy_values, static_cast<std::int8_t>(value));
        }
        if (packed) {
            packed_values.put(bits - 1, 4);
            for (const auto value : values) packed_values.put(static_cast<std::uint32_t>(value), bits);
        }
    }
    auto encoded = header + mask + wide + legacy_values;
    if (packed && !motion.corrections.empty()) {
        auto candidate = header + mask + packed_values.bytes();
        if (candidate.size() < encoded.size()) { candidate[3] = '2'; encoded = std::move(candidate); }
    }
    return encoded.size() <= max_datagram_size ? std::optional(std::move(encoded)) : std::nullopt;
}

}