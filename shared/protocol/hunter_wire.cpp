#include "gameplay/hunter.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <type_traits>

namespace multiplayer {
namespace {

constexpr std::string_view animations[] = {
#include "replication/motion_names.inc"
};
constexpr std::uint8_t run_window = 1;
constexpr std::uint8_t crouching_flag = 4;

struct TruncatedPacket {};

class Reader {
public:
    explicit Reader(std::string_view data) : data_(data) {}

    std::string_view take(std::size_t bytes) {
        if (bytes > data_.size()) throw TruncatedPacket{};
        const auto result = data_.substr(0, bytes);
        data_.remove_prefix(bytes);
        return result;
    }

    template<class T>
    T read() {
        static_assert(std::endian::native == std::endian::little);
        const auto data = take(sizeof(T));
        std::array<std::byte, sizeof(T)> bytes{};
        std::memcpy(bytes.data(), data.data(), bytes.size());
        return std::bit_cast<T>(bytes);
    }

    bool finished() const noexcept { return data_.empty(); }

private:
    std::string_view data_;
};

std::string hex(std::string_view raw) {
    std::string result;
    result.reserve(raw.size() * 2);
    for (const unsigned char c : raw) {
        result += "0123456789abcdef"[c >> 4];
        result += "0123456789abcdef"[c & 15];
    }
    return result;
}

Point point(Reader& reader) {
    return {reader.read<double>(), reader.read<double>()};
}

bool coordinate(double value) noexcept { return std::abs(value) <= 1e7; }

std::optional<ContactFrame> read_frame(Reader& reader, std::uint32_t tick) {
    ContactFrame frame{tick, reader.read<double>(), point(reader), reader.read<std::uint8_t>()};
    if (!std::isfinite(frame.stamp) || !std::ranges::all_of(frame.position, coordinate)
        || (frame.flags > 15 && frame.flags != 128)) {
        return {};
    }
    return frame;
}

std::optional<CombatFrame> read_combat(Reader& reader, bool aim) {
    const auto animation = reader.read<std::uint16_t>();
    const auto run = reader.read<std::uint8_t>();
    const auto direction = reader.read<std::int8_t>();
    if ((run & ~(run_window | crouching_flag)) != 0 || (direction != 1 && direction != -1)) {
        throw TruncatedPacket{};
    }
    CombatFrame result;
    if (animation == UINT16_MAX) {
        const auto raw = reader.take(reader.read<std::uint8_t>());
        if (raw.empty() || raw.size() > 128) throw TruncatedPacket{};

        if (!std::ranges::all_of(raw, [](unsigned char c) { return c >= 32 && c < 127; })) return {};
        result.animation = raw;
    } else if (animation < std::size(animations)) {
        result.animation = animations[animation];
    } else {
        throw TruncatedPacket{};
    }
    result.run_window = (run & run_window) != 0;
    result.crouching = (run & crouching_flag) != 0;
    result.direction = direction;
    result.foot = point(reader);
    result.origin = point(reader);
    for (auto& edge : result.bounds) edge = reader.read<double>();
    if (aim) result.aim_origin = point(reader);
    if (!valid_combat_geometry(result)) return {};
    return result;
}

}

bool valid_combat_geometry(const CombatFrame& combat) noexcept {
    constexpr double max_extent = 400.;
    const auto& [left, top, right, bottom] = combat.bounds;
    return std::ranges::all_of(combat.foot, coordinate) && std::ranges::all_of(combat.origin, coordinate)
        && std::ranges::all_of(combat.bounds, coordinate)
        && (!combat.aim_origin || std::ranges::all_of(*combat.aim_origin, coordinate))
        && right > left && bottom > top && right - left < max_extent && bottom - top < max_extent;
}

bool valid_rules(const CatchRules& rules) noexcept {
    return rules.distance > 0 && rules.distance <= 1000 && rules.time >= 1. / 60. && rules.time <= 5.
        && rules.height_factor > 0 && rules.height_factor <= 10.;
}

std::optional<HunterSample> read_hunter_sample(std::string_view bytes) {
    if (!bytes.starts_with("VHS1") || bytes.size() > 4096) return {};
    try {
        Reader reader(bytes.substr(4));
        HunterSample sample;
        sample.session = hex(reader.take(16));
        sample.round = reader.read<std::uint32_t>();
        sample.epoch = reader.read<std::uint32_t>();
        const auto sequence = reader.read<std::uint32_t>();
        if (!sample.round || !sequence) return {};
        const auto pose = read_frame(reader, sequence);
        if (!pose) return {};
        sample.pose = *pose;
        const auto combat = reader.read<std::uint8_t>();
        if (combat > 2) return {};
        if (combat) {
            sample.combat = read_combat(reader, combat == 2);
            if (!sample.combat) return {};
        }
        const auto count = reader.read<std::uint8_t>();
        if (count != 255) {
            const CatchRules rules{reader.read<double>(), reader.read<double>(), reader.read<double>()};
            if (count > 96 || !valid_rules(rules)) return {};
            sample.rules = rules;
            sample.contacts.reserve(count);
            for (unsigned i = 0; i < count; ++i) {
                const auto tick = reader.read<std::uint32_t>();
                const auto frame = read_frame(reader, tick);
                if (!frame || tick == UINT32_MAX) return {};
                sample.contacts.push_back(*frame);
            }
        }
        if (reader.finished()) return sample;
    } catch (const TruncatedPacket&) {
        return {};
    }
    return {};
}

std::optional<std::string> encode_hunter_sample(const HunterSample& sample, std::size_t max_bytes) {
    if (sample.session.size() != 32 || !sample.round || !sample.pose.tick || sample.contacts.size() > 96
        || (!sample.contacts.empty() && !sample.rules)) return {};
    std::string data = "VHS1";
    const auto nibble = [](char digit) -> int {
        if (digit >= '0' && digit <= '9') return digit - '0';
        if (digit >= 'a' && digit <= 'f') return digit - 'a' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < sample.session.size(); i += 2) {
        const auto high = nibble(sample.session[i]), low = nibble(sample.session[i + 1]);
        if (high < 0 || low < 0) return {};
        data += static_cast<char>(high * 16 + low);
    }
    const auto append = [&data](auto value) { data.append(reinterpret_cast<const char*>(&value), sizeof(value)); };
    const auto frame = [&](const ContactFrame& value) {
        append(value.tick);
        append(value.stamp);
        append(value.position[0]);
        append(value.position[1]);
        append(value.flags);
    };
    append(sample.round);
    append(sample.epoch);
    frame(sample.pose);
    append(static_cast<uint8_t>(sample.combat ? (sample.combat->aim_origin ? 2 : 1) : 0));
    if (sample.combat) {
        const auto& combat = *sample.combat;
        const auto found = std::ranges::find(animations, combat.animation);
        const auto id = found == std::end(animations) ? UINT16_MAX : static_cast<uint16_t>(found - animations);
        append(static_cast<uint16_t>(id));
        append(static_cast<uint8_t>((combat.run_window ? run_window : 0) | (combat.crouching ? crouching_flag : 0)));
        append(static_cast<int8_t>(combat.direction));
        if (id == UINT16_MAX) {
            if (combat.animation.empty() || combat.animation.size() > 128) return {};
            append(static_cast<uint8_t>(combat.animation.size()));
            data += combat.animation;
        }
        for (const auto value : combat.foot) append(value);
        for (const auto value : combat.origin) append(value);
        for (const auto value : combat.bounds) append(value);
        if (combat.aim_origin) {
            for (const auto value : *combat.aim_origin) append(value);
        }
    }
    if (data.size() >= max_bytes) return {};
    if (sample.rules) {
        constexpr auto frame_bytes = sizeof(ContactFrame::tick) + sizeof(ContactFrame::stamp)
            + 2 * sizeof(double) + sizeof(ContactFrame::flags);
        constexpr auto rules_bytes = 3 * sizeof(double);
        const auto remaining = max_bytes - data.size() - 1;
        if (remaining < rules_bytes) return {};
        const auto available = (remaining - rules_bytes) / frame_bytes;
        const auto contacts = std::span(sample.contacts).last(std::min(sample.contacts.size(), available));
        append(static_cast<uint8_t>(contacts.size()));
        append(sample.rules->distance);
        append(sample.rules->time);
        append(sample.rules->height_factor);
        for (const auto& value : contacts) frame(value);
    } else append(uint8_t{255});
    return data;
}

}