#include "activity_wire.hpp"

#include <stdexcept>

namespace multiplayer {

namespace {

std::optional<std::string> encode_envelope(std::string_view magic, std::size_t limit,
                                           std::uint64_t generation, std::string_view payload) {
    if (payload.empty() || payload.size() > limit - activity_header_size) return {};
    std::string result(magic);
    for (unsigned shift = 0; shift != 64; shift += 8)
        result.push_back(static_cast<char>((generation >> shift) & 255));
    result.append(payload);
    return result;
}

std::optional<ActivityPacket> decode_envelope(std::string_view magic, std::size_t limit,
                                              std::string_view bytes) {
    if (!bytes.starts_with(magic) || bytes.size() <= activity_header_size || bytes.size() > limit) return {};
    std::uint64_t generation = 0;
    for (unsigned index = 0; index != 8; ++index)
        generation |= static_cast<std::uint64_t>(static_cast<unsigned char>(bytes[4 + index])) << (index * 8);
    return ActivityPacket{generation, bytes.substr(activity_header_size)};
}

}

std::optional<std::string> activity_datagram(std::uint64_t generation, std::string_view payload) {
    return encode_envelope("VSG1", max_datagram_size, generation, payload);
}

std::optional<ActivityPacket> read_activity_datagram(std::string_view bytes) {
    return decode_envelope("VSG1", max_datagram_size, bytes);
}

std::optional<std::string> activity_stream(std::uint64_t generation, std::string_view payload) {
    return encode_envelope("VSR1", max_control_size, generation, payload);
}

std::optional<ActivityPacket> read_activity_stream(std::string_view bytes) {
    return decode_envelope("VSR1", max_control_size, bytes);
}

std::optional<std::string> activity_control(std::uint64_t generation, const Json& message) {
    if (!message.is_object()) return {};
    auto scoped = message;
    scoped["activity_generation"] = generation;
    try {
        return control(scoped);
    } catch (const std::invalid_argument&) {
        return {};
    }
}

std::optional<std::uint64_t> activity_generation(const Json& message) {
    if (!message.is_object()) return {};
    const auto value = message.find("activity_generation");
    if (value == message.end() || !value->is_number_unsigned()) return {};
    return value->get<std::uint64_t>();
}

std::optional<std::string> activity_request(std::uint64_t generation, std::string_view bytes) {
    if (bytes.starts_with('J')) {
        const auto message = read_control(bytes);
        if (!message) return {};
        if (message->contains("activity_generation")) return std::string(bytes);
        return activity_control(generation, *message);
    }
    if (bytes.starts_with("VSG1")) return read_activity_datagram(bytes) ? std::optional(std::string(bytes)) : std::nullopt;
    return activity_datagram(generation, bytes);
}

}