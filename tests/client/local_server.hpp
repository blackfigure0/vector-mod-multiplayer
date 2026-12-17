#pragma once

#include "protocol/protocol.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>

namespace multiplayer::testing {

class LocalServer {
public:
    LocalServer(std::filesystem::path executable, std::uint16_t port, const std::filesystem::path& hunter_resources = {})
        : executable_(std::move(executable)), port_(port),
          directory_(std::filesystem::temp_directory_path()
              / ("vector-local-server-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(port))) {
        std::filesystem::remove_all(directory_);
        std::filesystem::create_directories(directory_);
        Json configuration{{"admission", "open"}, {"listen", address()}, {"name", "Integration test"},
                           {"status", "status.json"}};
        if (!hunter_resources.empty()) {
            configuration["hunter_geometry"] = (hunter_resources / "hunter_geometry.json").string();
            configuration["hunter_immunity"] = (hunter_resources / "hunter_immunity.json").string();
        }
        std::ofstream(directory_ / "server.json") << configuration.dump();
        start();
    }

    ~LocalServer() {
        stop();
        std::error_code ignored;
        std::filesystem::remove_all(directory_, ignored);
    }

    LocalServer(const LocalServer&) = delete;
    LocalServer& operator=(const LocalServer&) = delete;

    std::string address() const { return "127.0.0.1:" + std::to_string(port_); }

    void start() {
        if (process_.hProcess) throw std::logic_error("The local test server is already running");
        std::filesystem::remove(directory_ / "status.json");
        auto command = L"\"" + executable_.wstring() + L"\" \"" + (directory_ / "server.json").wstring() + L"\"";
        STARTUPINFOW startup{sizeof(startup)};
        if (!CreateProcessW(executable_.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                            nullptr, directory_.c_str(), &startup, &process_)) {
            throw std::runtime_error("Could not start the local test server");
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        while (!std::filesystem::exists(directory_ / "status.json")) {
            if (WaitForSingleObject(process_.hProcess, 0) == WAIT_OBJECT_0) {
                stop();
                throw std::runtime_error("The local test server exited during startup");
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                stop();
                throw std::runtime_error("The local test server did not report its status");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }

    bool wait_for_players(unsigned expected, std::chrono::seconds timeout) const {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        do {
            if (std::ifstream input{directory_ / "status.json"}) {
                const auto status = Json::parse(input, nullptr, false);
                if (status.is_object() && status.value("players", Json{}) == expected) return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    }

    void stop() noexcept {
        if (!process_.hProcess) return;
        TerminateProcess(process_.hProcess, 0);
        WaitForSingleObject(process_.hProcess, 5000);
        CloseHandle(process_.hThread);
        CloseHandle(process_.hProcess);
        process_ = {};
    }

private:
    std::filesystem::path executable_;
    std::uint16_t port_;
    std::filesystem::path directory_;
    PROCESS_INFORMATION process_{};
};

}