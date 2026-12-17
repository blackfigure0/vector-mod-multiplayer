#include "network/worker_link.hpp"
#include "protocol/protocol.hpp"
#include "../test.hpp"

#include <chrono>
#include <fstream>
#include <thread>

using namespace multiplayer;
using namespace std::chrono_literals;

namespace {

Json wait_for(WorkerLink& worker, std::string_view type) {
    const auto deadline = std::chrono::steady_clock::now() + 20s;
    while (std::chrono::steady_clock::now() < deadline) {
        while (const auto bytes = worker.next_message()) {
            const auto message = read_control(*bytes);
            if (!message) continue;
            if (message->value("type", std::string{}) == type) return *message;
            if (message->value("type", Json{}) == "bridge_status")
                throw std::runtime_error(message->value("text", std::string("Worker error")));
        }
        if (!worker.live()) {
            const auto failure = worker.take_failure();
            throw std::runtime_error(failure ? failure->diagnostic : "Worker stopped before the expected reply");
        }
        std::this_thread::sleep_for(2ms);
    }
    throw std::runtime_error("Online worker reply timed out");
}

void connect(WorkerLink& worker, const std::filesystem::path& executable, const std::string& origin,
             const std::string& invite, std::string_view node) {
    worker.start(executable, control({{"type", "attach"}, {"role", "online"}, {"master", origin}, {"invite", invite}, {"a", 0}}), true);
    const auto directory = wait_for(worker, "bridge_directory");
    CHECK(directory.at("nodes").is_array());
    bool found = false;
    for (const auto& entry : directory.at("nodes")) if (entry.value("id", std::string{}) == node) found = true;
    CHECK(found);
    CHECK(worker.send(control({{"type", "online_select"}, {"node", node}})));
    CHECK(integer(wait_for(worker, "welcome").at("player"), UINT16_MAX).value_or(0) >= 2);
    CHECK(worker.send(control({{"type", "time_ping"}, {"token", 91}})));
    CHECK(wait_for(worker, "time_pong").at("token") == 91);
}

void cancel_discovery(const std::filesystem::path& executable, std::string_view origin) {
    WorkerLink worker;
    worker.start(executable, control({{"type", "attach"}, {"role", "online"}, {"master", origin},
        {"invite", std::string(64, '0')}, {"a", 0}, {"automatic", true}}), true);
    std::string command;
    CHECK(std::getline(std::cin, command) && command == "cancel" && worker.live());
    const auto started = std::chrono::steady_clock::now();
    worker.stop();
    CHECK(!worker.live() && std::chrono::steady_clock::now() - started < 2s);
    std::cout << "Cancelled a stalled HTTPS discovery and released the worker\n";
}

}

int main(int argc, char** argv) {
    try {
        if (argc == 4 && std::string_view(argv[1]) == "--cancel") {
            cancel_discovery(argv[2], argv[3]);
            return 0;
        }
        if (argc != 5) throw std::runtime_error("Usage: online-worker-tests WORKER HTTPS_ORIGIN CREDENTIAL_FILE NODE");
        std::ifstream input(argv[3]);
        std::string invite;
        std::getline(input, invite);
        CHECK(invite.size() == 64);
        WorkerLink worker;
        connect(worker, argv[1], argv[2], invite, argv[4]);
        CHECK(worker.disconnect());
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (worker.live() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(10ms);
        CHECK(!worker.live());
        worker.stop();
        std::this_thread::sleep_for(500ms);
        connect(worker, argv[1], argv[2], invite, argv[4]);
        worker.stop();
        std::cout << "Restricted worker HTTPS directory, QUIC admission, time exchange, disconnect and reconnect passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}