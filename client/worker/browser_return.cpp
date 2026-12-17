#include "browser_return.hpp"

#include <httplib.h>

#include "protocol/online_wire.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace multiplayer {

struct BrowserReturn::State {
    httplib::Server server;
    std::thread listener;
    std::mutex gate;
    std::optional<BrowserResult> result;
    std::string path = "/discord/" + random_online_id();
    std::string host;
    std::atomic<bool> ended{};

    ~State() {
        server.stop();
        if (listener.joinable()) listener.join();
    }

    void start() {
        server.new_task_queue = [] { return new httplib::ThreadPool(1, 0, 2); };
        server.set_socket_options([](auto socket) {
            httplib::set_socket_opt(socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
        });
        server.set_read_timeout(2, 0);
        server.set_write_timeout(2, 0);
        server.set_payload_max_length(0);
        server.Get(path, [this](const httplib::Request& request, httplib::Response& response) {
            response.set_header("Cache-Control", "no-store");
            response.set_header("Referrer-Policy", "no-referrer");
            response.set_header("Content-Security-Policy", "default-src 'none'; frame-ancestors 'none'");
            response.set_header("Connection", "close");
            const auto code = request.get_param_value("code");
            const auto error = request.get_param_value("error");
            const bool failed = error == "denied" || error == "failed";
            const bool valid = code.size() == 64 && std::ranges::all_of(code, [](char value) {
                return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f');
            });
            if (request.remote_addr != "127.0.0.1" || request.get_header_value("Host") != host ||
                (!valid && !failed) || request.target != path + (failed ? "?error=" + error : "?code=" + code)) {
                response.status = 400;
                return;
            }
            std::lock_guard lock(gate);
            if (result) {
                response.status = 409;
                return;
            }
            result = BrowserResult{code, error};
            response.set_content("Return to Vector Multiplayer to finish signing in. You may close this tab.", "text/plain; charset=utf-8");
        });
        const auto port = server.bind_to_any_port("127.0.0.1");
        if (port < 1024) throw std::runtime_error("Cannot open the local browser sign-in callback.");
        host = "127.0.0.1:" + std::to_string(port);
        listener = std::thread([this] {
            server.listen_after_bind();
            ended = true;
        });
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!server.is_running()) {
            if (ended || std::chrono::steady_clock::now() >= deadline)
                throw std::runtime_error("Cannot start the local browser sign-in callback.");
            std::this_thread::yield();
        }
    }
};

BrowserReturn::BrowserReturn() : state_(std::make_unique<State>()) { state_->start(); }
BrowserReturn::~BrowserReturn() = default;
std::string BrowserReturn::address() const { return "http://" + state_->host + state_->path; }
std::optional<BrowserResult> BrowserReturn::take() {
    std::lock_guard lock(state_->gate);
    return state_->result;
}

}