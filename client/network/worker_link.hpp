#pragma once

#include "bridge_pipe.hpp"

#include <atomic>
#include <chrono>
#include <deque>
#include <filesystem>
#include <mutex>
#include <memory>
#include <stop_token>
#include <thread>
#include <vector>

namespace multiplayer {

struct WorkerFailure {
    std::string diagnostic;
    std::string reason;
};

struct WorkerQueueDiagnostics {
    std::size_t controls{}, poses{}, outgoing{};
    std::uint64_t coalesced{}, dropped{}, reordered{};
    double oldest_seconds{}, maximum_residence_seconds{};
};

class WorkerLink {
public:
    WorkerLink() = default;
    WorkerLink(const WorkerLink&) = delete;
    WorkerLink& operator=(const WorkerLink&) = delete;
    ~WorkerLink() { stop(); }
    void start(const std::filesystem::path& worker, std::string attach, bool restricted = false,
               std::string login_origin = {}, std::string saved_login = {});
    bool ready_to_start() noexcept;
    void request_stop() noexcept;
    void stop() noexcept;
    bool send(std::string data);
    bool send_batch(std::vector<std::string> messages);
    bool disconnect(bool sign_out = false);
    void pose(std::string data);
    std::optional<std::string> next_message(double* queued_seconds = nullptr);
    WorkerQueueDiagnostics queue_diagnostics();
    std::optional<WorkerFailure> take_failure();
    std::uint64_t launch_generation() const noexcept { return launch_generation_; }
    bool live() const noexcept { return state_->live_.load(std::memory_order_acquire); }
    bool reconnecting() const noexcept { return state_->reconnecting_.load(std::memory_order_acquire); }

private:
    void terminate_worker() noexcept;
    void close_pipes() noexcept;
    struct Launch;
    static DWORD WINAPI run_thread(void*) noexcept;

    struct PoseSample {
        bool scoped{};
        std::uint64_t generation{};
        std::uint64_t simulation_generation{};
        std::uint16_t player{};
        std::uint32_t epoch{}, sequence{};

        bool same_stream(const PoseSample& other) const noexcept {
            return scoped == other.scoped && generation == other.generation && player == other.player && simulation_generation == other.simulation_generation;
        }
    };

    struct Incoming {
        std::string bytes;
        std::chrono::steady_clock::time_point received;
        std::optional<PoseSample> pose;
    };

    static std::optional<PoseSample> pose_sample(std::string_view);

    struct Session {
        void run(std::string origin, std::string saved) noexcept;
        Handle process_, request_, response_;
        std::stop_source cancellation;
        std::mutex mutex_;
        std::deque<std::string> outgoing_;
        std::deque<Incoming> controls_, poses_;
        WorkerQueueDiagnostics queue_diagnostics_;
        std::string latest_pose_;
        std::optional<WorkerFailure> failure_;
        std::atomic<bool> live_{};
        std::atomic<bool> reconnecting_{};
        bool departing_{};
        bool signing_out_{};
    };

    std::shared_ptr<Session> state_ = std::make_shared<Session>();
    Handle job_, io_;
    std::uint64_t launch_generation_{};
};

}