#include "worker_bridge.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <iostream>
#include <stdexcept>
#include <string_view>

namespace multiplayer {
namespace {

std::filesystem::path worker_directory() {
    std::wstring buffer(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (!length || length == buffer.size()) {
        throw std::runtime_error("Could not resolve the worker executable path");
    }
    buffer.resize(length);
    return std::filesystem::path(buffer).parent_path();
}

}
}

int main(int argc, char** argv) {
    using namespace multiplayer;
    try {
        if (argc == 2 && std::string_view(argv[1]) == "bridge") return run_worker_bridge(worker_directory());
        std::cerr << "Usage: vector-multiplayer-worker bridge\n"
                  << "The game starts the worker. Use vector-game-server to host a server.\n";
        return 2;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}