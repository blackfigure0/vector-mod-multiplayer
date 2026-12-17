#pragma once

#include <filesystem>
#include <functional>

namespace multiplayer {

void serve_online(const std::filesystem::path& settings, const std::function<bool()>& stopping);

}