#include "authority_wire.hpp"

#include <stdexcept>
#include <bit>

namespace multiplayer::simulation {
namespace {

void append(std::string& bytes, std::uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) bytes.push_back(static_cast<char>(value >> (i * 8)));
}

std::uint64_t take(std::string_view& bytes) {
    if (bytes.size() < 8) throw std::invalid_argument("Truncated simulation packet");
    std::uint64_t value{};
    for (unsigned i = 0; i < 8; ++i) value |= static_cast<std::uint64_t>(static_cast<unsigned char>(bytes[i])) << (i * 8);
    bytes.remove_prefix(8);
    return value;
}

void append_command(std::string& bytes, const InputCommand& command) {
    append(bytes, command.sequence); append(bytes, command.tick);
    bytes.push_back(static_cast<char>(command.key));
}

InputCommand take_command(std::string_view& bytes, std::uint64_t generation) {
    InputCommand command{generation, take(bytes), take(bytes)};
    if (bytes.empty()) throw std::invalid_argument("Truncated simulation key");
    command.key = static_cast<ActionKey>(static_cast<unsigned char>(bytes.front())); bytes.remove_prefix(1);
    if (!command.sequence || command.key <= ActionKey::none || command.key > ActionKey::resume)
        throw std::invalid_argument("Invalid simulation command");
    return command;
}

void append_directive(std::string& bytes, const WorldDirective& directive) {
    if (!directive.sequence || !valid_world_control(directive.control)) throw std::invalid_argument("Invalid world directive");
    append(bytes, directive.sequence); append(bytes, directive.tick);
    bytes.push_back(static_cast<char>(directive.control.kind));
    append(bytes, std::bit_cast<std::uint32_t>(directive.control.value));
}

WorldDirective take_directive(std::string_view& bytes, std::uint64_t generation) {
    WorldDirective directive{generation, take(bytes), take(bytes)};
    if (bytes.empty()) throw std::invalid_argument("Truncated world directive kind");
    directive.control.kind = static_cast<WorldControlKind>(static_cast<unsigned char>(bytes.front())); bytes.remove_prefix(1);
    const auto value = take(bytes);
    if (value > UINT32_MAX) throw std::invalid_argument("Invalid world directive value width");
    directive.control.value = std::bit_cast<float>(static_cast<std::uint32_t>(value));
    if (!directive.sequence || !valid_world_control(directive.control)) throw std::invalid_argument("Invalid world directive");
    return directive;
}

}

std::string write_input_command(const InputCommand& command) {
    if (!command.generation || !command.sequence || command.key <= ActionKey::none || command.key > ActionKey::resume)
        throw std::invalid_argument("Invalid simulation command");
    std::string bytes("VAI1");
    append(bytes, command.generation); append_command(bytes, command);
    return bytes;
}

InputCommand read_input_command(std::string_view packet) {
    if (!packet.starts_with("VAI1") || packet.size() != 29) throw std::invalid_argument("Invalid input command packet");
    packet.remove_prefix(4);
    const auto generation = take(packet);
    if (!generation) throw std::invalid_argument("Invalid input command generation");
    return take_command(packet, generation);
}

std::string write_world_directive(const WorldDirective& directive) {
    if (!directive.generation) throw std::invalid_argument("Invalid world directive generation");
    std::string bytes("VAD1"); append(bytes, directive.generation); append_directive(bytes, directive);
    return bytes;
}

WorldDirective read_world_directive(std::string_view packet) {
    if (!packet.starts_with("VAD1") || packet.size() != 37) throw std::invalid_argument("Invalid world directive packet");
    packet.remove_prefix(4);
    const auto generation = take(packet);
    if (!generation) throw std::invalid_argument("Invalid world directive generation");
    return take_directive(packet, generation);
}

std::string write_authority_frame(const AuthorityFrame& frame) {
    if (!frame.generation || frame.base_tick > frame.tick || frame.commands.size() > authority_history_ticks * 4 ||
        frame.directives.size() > authority_history_ticks * 4)
        throw std::invalid_argument("Invalid authority frame");
    std::string bytes("VAF2");
    for (const auto value : {frame.generation, frame.base_tick, frame.tick, frame.confirmed_sequence, frame.digest,
                            static_cast<std::uint64_t>(frame.commands.size()), frame.confirmed_directive,
                            static_cast<std::uint64_t>(frame.directives.size())}) append(bytes, value);
    for (const auto& command : frame.commands) {
        if (command.generation != frame.generation) throw std::invalid_argument("Authority command generation mismatch");
        append_command(bytes, command);
    }
    for (const auto& directive : frame.directives) {
        if (directive.generation != frame.generation) throw std::invalid_argument("Authority directive generation mismatch");
        append_directive(bytes, directive);
    }
    return bytes;
}

AuthorityFrame read_authority_frame(std::string_view packet) {
    if (!packet.starts_with("VAF2") || packet.size() < 68 || packet.size() > 68 + authority_history_ticks * 4 * (17 + 25))
        throw std::invalid_argument("Invalid authority frame packet");
    packet.remove_prefix(4);
    AuthorityFrame frame;
    frame.generation = take(packet); frame.base_tick = take(packet); frame.tick = take(packet);
    frame.confirmed_sequence = take(packet); frame.digest = take(packet);
    const auto count = take(packet);
    frame.confirmed_directive = take(packet);
    const auto directives = take(packet);
    if (!frame.generation || frame.base_tick > frame.tick || count > authority_history_ticks * 4 ||
        directives > authority_history_ticks * 4 || packet.size() != count * 17 + directives * 25)
        throw std::invalid_argument("Invalid authority frame header");
    for (std::uint64_t i = 0; i < count; ++i) frame.commands.push_back(take_command(packet, frame.generation));
    for (std::uint64_t i = 0; i < directives; ++i) frame.directives.push_back(take_directive(packet, frame.generation));
    return frame;
}

std::string write_authority_acknowledgements(std::span<const WorldAcknowledgement> acknowledgements) {
    if (acknowledgements.empty() || acknowledgements.size() > 8) throw std::invalid_argument("Invalid world acknowledgement count");
    std::string packet("VAB1"); packet.push_back(static_cast<char>(acknowledgements.size()));
    for (const auto& entry : acknowledgements) {
        if (!entry.generation) throw std::invalid_argument("Invalid acknowledgement generation");
        append(packet, entry.generation); append(packet, entry.tick);
    }
    return packet;
}

std::vector<WorldAcknowledgement> read_authority_acknowledgements(std::string_view packet) {
    if (!packet.starts_with("VAB1") || packet.size() < 5) throw std::invalid_argument("Invalid acknowledgement batch");
    const auto count = static_cast<unsigned char>(packet[4]); packet.remove_prefix(5);
    if (count == 0 || count > 8 || packet.size() != count * 16) throw std::invalid_argument("Invalid acknowledgement batch size");
    std::vector<WorldAcknowledgement> result;
    for (unsigned index = 0; index < count; ++index) {
        const WorldAcknowledgement acknowledgement{take(packet), take(packet)};
        if (!acknowledgement.generation) throw std::invalid_argument("Invalid acknowledgement generation");
        for (const auto& prior : result) if (prior.generation == acknowledgement.generation) throw std::invalid_argument("Duplicate world acknowledgement");
        result.push_back(acknowledgement);
    }
    return result;
}

std::string write_repair_request(std::uint64_t generation) {
    if (!generation) throw std::invalid_argument("Invalid repair generation");
    std::string packet("VAX1"); append(packet, generation); return packet;
}

std::string write_repair_acknowledgement(const RepairAcknowledgement& acknowledgement) {
    if (!acknowledgement.generation || !acknowledgement.transfer) throw std::invalid_argument("Invalid repair acknowledgement");
    std::string packet("VAK1"); append(packet, acknowledgement.generation); append(packet, acknowledgement.transfer); append(packet, acknowledgement.offset);
    return packet;
}

std::string write_repair_chunk(const RepairChunk& chunk) {
    if (!chunk.generation || !chunk.transfer || chunk.bytes.empty() || chunk.bytes.size() > maximum_repair_chunk_bytes)
        throw std::invalid_argument("Invalid world repair chunk");
    std::string packet("VAC1"); append(packet, chunk.generation); append(packet, chunk.transfer); append(packet, chunk.offset);
    packet.append(reinterpret_cast<const char*>(chunk.bytes.data()), chunk.bytes.size()); return packet;
}

RepairChunk read_repair_chunk(std::string_view packet) {
    if (!packet.starts_with("VAC1") || packet.size() <= 28 || packet.size() > 28 + maximum_repair_chunk_bytes)
        throw std::invalid_argument("Invalid world repair chunk packet");
    packet.remove_prefix(4);
    const auto generation = take(packet), transfer = take(packet), offset = take(packet);
    if (!generation || !transfer) throw std::invalid_argument("Invalid world repair chunk identity");
    return {generation, transfer, offset, {reinterpret_cast<const std::uint8_t*>(packet.data()), packet.size()}};
}

}