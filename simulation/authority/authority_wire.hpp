#pragma once

#include "authority.hpp"

namespace multiplayer::simulation {

std::string write_input_command(const InputCommand& command);
InputCommand read_input_command(std::string_view packet);
std::string write_world_directive(const WorldDirective& directive);
WorldDirective read_world_directive(std::string_view packet);
std::string write_authority_frame(const AuthorityFrame& frame);
AuthorityFrame read_authority_frame(std::string_view packet);

inline constexpr std::size_t maximum_repair_chunk_bytes = 8192;
struct WorldAcknowledgement { std::uint64_t generation{}, tick{}; };
struct RepairAcknowledgement { std::uint64_t generation{}, transfer{}, offset{}; };
struct RepairChunk {
    std::uint64_t generation{}, transfer{}, offset{};
    std::span<const std::uint8_t> bytes;
};

std::string write_authority_acknowledgements(std::span<const WorldAcknowledgement> acknowledgements);
std::vector<WorldAcknowledgement> read_authority_acknowledgements(std::string_view packet);
std::string write_repair_request(std::uint64_t generation);
std::string write_repair_acknowledgement(const RepairAcknowledgement& acknowledgement);
std::string write_repair_chunk(const RepairChunk& chunk);
RepairChunk read_repair_chunk(std::string_view packet);

}