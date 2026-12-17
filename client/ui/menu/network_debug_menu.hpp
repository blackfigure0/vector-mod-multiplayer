#pragma once

#ifndef NDEBUG

#include <vmod/localization.hpp>
#include <vmod/sdk.hpp>

#include <cstdint>
#include <utility>

namespace multiplayer {

enum class DebugAction { none, toggle_models, toggle_shock, copy_report };

class NetworkDebugMenu final {
public:
    NetworkDebugMenu(const vmod_api& api, const vmod::Localization& localization)
        : api_(api), localization_(localization) {}
    ~NetworkDebugMenu() { close(); }
    NetworkDebugMenu(const NetworkDebugMenu&) = delete;
    NetworkDebugMenu& operator=(const NetworkDebugMenu&) = delete;

    void open() noexcept;
    void close() noexcept;
    void tick();
    bool dismissed() noexcept;
    DebugAction take_command() noexcept { return std::exchange(command_, DebugAction::none); }
    void visuals(bool native_models, bool hunter_shock) noexcept;
    void report_copied(bool copied) noexcept;
    void settings_failed() noexcept;

private:
    enum class Notice { idle, copied, copy_failed, save_failed };

    static void VMOD_CALL select(void*, std::uint32_t action, vmod_string text) noexcept;
    void present();

    const vmod_api& api_;
    const vmod::Localization& localization_;
    std::uint32_t action_{};
    Notice notice_ = Notice::idle;
    DebugAction command_ = DebugAction::none;
    bool native_models_ = true;
    bool hunter_shock_ = true;
    bool visible_{};
    bool dirty_{};
    bool closed_{};
};

}

#endif