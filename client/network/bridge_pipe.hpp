#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace multiplayer {

inline constexpr unsigned bridge_packet_limit = 32768;

class Handle {
public:
    Handle() = default;
    explicit Handle(HANDLE value) noexcept : value_(value) {}
    ~Handle() { reset(); }
    Handle(Handle&& other) noexcept;
    Handle& operator=(Handle&& other) noexcept;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    explicit operator bool() const noexcept { return value_ && value_ != INVALID_HANDLE_VALUE; }
    HANDLE get() const noexcept { return value_; }
    void reset(HANDLE value = nullptr) noexcept;

private:
    HANDLE value_{};
};

class PipeReader {
public:
    std::optional<std::string> next(HANDLE pipe);
    bool closed() const noexcept { return closed_; }

private:
    std::string pending_;
    bool closed_{};
};

bool write_packet(HANDLE pipe, std::string_view data) noexcept;

class PollTimer {
public:
    explicit PollTimer(std::chrono::duration<double> interval) noexcept;
    void wait() const;

private:
    std::chrono::nanoseconds interval_;
    Handle timer_;
};

}