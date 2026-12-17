#pragma once

#include <filesystem>

namespace multiplayer {

int run_worker_bridge(const std::filesystem::path& worker_directory);

}