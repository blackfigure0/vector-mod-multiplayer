#include "online_server.hpp"

#include <csignal>
#include <cstdio>
#include <exception>

namespace {

volatile std::sig_atomic_t stop_requested = 0;

void stop(int) { stop_requested = 1; }

}

int main(int argc, char** args) {
    if (argc != 2) {
        std::fputs("Usage: vector-game-server CONFIG.json\n", stderr);
        return 2;
    }
    std::signal(SIGINT, stop);
    std::signal(SIGTERM, stop);
    try {
        multiplayer::serve_online(args[1], [] { return stop_requested != 0; });
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "vector-game-server: %s\n", error.what());
        return 1;
    }
}