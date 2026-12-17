#include "bridge_pipe.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>
#include <thread>
#include <utility>

namespace multiplayer {
namespace {

bool write(HANDLE pipe, const void* data, unsigned size) noexcept {
    DWORD wrote{};
    return WriteFile(pipe, data, size, &wrote, nullptr) && wrote == size;
}

}

Handle::Handle(Handle&& other) noexcept : value_(std::exchange(other.value_, nullptr)) {}

Handle& Handle::operator=(Handle&& other) noexcept {
    if (this != &other) reset(std::exchange(other.value_, nullptr));
    return *this;
}

void Handle::reset(HANDLE value) noexcept {
    if (*this) CloseHandle(value_);
    value_ = value;
}

std::optional<std::string> PipeReader::next(HANDLE pipe) {
    const auto unpack = [&]() -> std::optional<std::string> {
        if (pending_.size() < sizeof(std::uint32_t)) return {};
        std::uint32_t length{};
        std::memcpy(&length, pending_.data(), sizeof(length));
        if (!length || length > bridge_packet_limit) throw std::runtime_error("Invalid worker packet size");
        if (pending_.size() < sizeof(length) + length) return {};
        auto packet = pending_.substr(sizeof(length), length);
        pending_.erase(0, sizeof(length) + length);
        return packet;
    };
    if (auto ready = unpack()) return ready;
    DWORD available{};
    if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) {
        closed_ = true;
        return {};
    }
    if (!available) return {};
    std::array<char, 16384> buffer;
    DWORD read{};
    if (!ReadFile(pipe, buffer.data(), std::min(available, static_cast<DWORD>(buffer.size())), &read, nullptr)) {
        closed_ = true;
        return {};
    }
    pending_.append(buffer.data(), read);
    return unpack();
}

bool write_packet(HANDLE pipe, std::string_view data) noexcept {
    if (data.empty() || data.size() > bridge_packet_limit) return false;
    const auto length = static_cast<std::uint32_t>(data.size());
    return write(pipe, &length, sizeof(length)) && write(pipe, data.data(), length);
}

PollTimer::PollTimer(std::chrono::duration<double> interval) noexcept
    : interval_(std::chrono::duration_cast<std::chrono::nanoseconds>(interval)),
      timer_(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS)) {}

void PollTimer::wait() const {
    using WindowsTimerTicks = std::chrono::duration<LONGLONG, std::ratio<1, 10'000'000>>;
    if (timer_) {
        LARGE_INTEGER relative_due_time{};
        relative_due_time.QuadPart = -std::chrono::ceil<WindowsTimerTicks>(interval_).count();
        if (SetWaitableTimer(timer_.get(), &relative_due_time, 0, nullptr, nullptr, FALSE)
            && WaitForSingleObject(timer_.get(), INFINITE) == WAIT_OBJECT_0) return;
    }
    std::this_thread::sleep_for(interval_);
}

}