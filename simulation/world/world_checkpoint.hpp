#pragma once

#include "world.hpp"

#include <span>

namespace multiplayer::simulation {

inline constexpr std::size_t maximum_world_checkpoint_bytes = 8 * 1024 * 1024;

std::vector<std::uint8_t> save_world_checkpoint(const WorldState& state);
WorldState read_world_checkpoint(std::span<const std::uint8_t> bytes);
std::uint64_t checkpoint_digest(std::span<const std::uint8_t> bytes);
std::vector<std::uint8_t> encode_checkpoint_delta(std::span<const std::uint8_t> current,
                                                 std::span<const std::uint8_t> baseline = {});
std::vector<std::uint8_t> decode_checkpoint_delta(std::span<const std::uint8_t> delta,
                                                 std::span<const std::uint8_t> baseline = {});

}