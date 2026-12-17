#pragma once

#include "notice.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <vector>

namespace multiplayer {

class ServerNoticeWindow {
public:
    ServerNoticeWindow(const vmod_api& api, const vmod::Localization& localization)
        : api_(api), localization_(localization) {}
    ~ServerNoticeWindow();
    ServerNoticeWindow(const ServerNoticeWindow&) = delete;
    ServerNoticeWindow& operator=(const ServerNoticeWindow&) = delete;

    void enqueue(ServerNotice notice);
    void tick(double now);
    void close() noexcept;

private:
    static LRESULT CALLBACK window_message(HWND, UINT, WPARAM, LPARAM) noexcept;
    bool open(HWND owner, double now);
    void update_body(double now);
    void position(const RECT& client, POINT origin) noexcept;

    const vmod_api& api_;
    const vmod::Localization& localization_;
    std::vector<ServerNotice> pending_;
    std::array<std::string, 8> recent_warnings_{};
    std::size_t next_warning_{};
    HINSTANCE module_{};
    HWND window_{}, heading_{}, body_{}, acknowledge_{};
    RECT bounds_{};
    std::optional<std::uint64_t> displayed_seconds_;
    double next_retry_{};
    bool dismissed_{};
};

}