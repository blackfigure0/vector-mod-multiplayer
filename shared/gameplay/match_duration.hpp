#pragma once

#include <array>

namespace multiplayer {

inline constexpr std::array lobby_durations{120u, 300u, 600u};
inline constexpr unsigned default_lobby_duration = lobby_durations[1];

}