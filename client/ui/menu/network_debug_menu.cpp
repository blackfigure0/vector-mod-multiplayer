#include "network_debug_menu.hpp"

#include "panel_text.hpp"

#ifndef NDEBUG

#include <array>
#include <string_view>

namespace multiplayer {
namespace {

constexpr std::uint32_t toggle_models = 1;
constexpr std::uint32_t toggle_shock = 2;
constexpr std::uint32_t copy_report = 3;

vmod_menu_control control_view(std::uint32_t kind, std::uint32_t action, std::string_view text,
                              float x, float y, float width) noexcept {
    return {kind, action, vmod::view(text), x, y, width};
}

}

void NetworkDebugMenu::open() noexcept {
    visible_ = dirty_ = true;
    closed_ = false;
}

void NetworkDebugMenu::close() noexcept {
    if (std::exchange(visible_, false)) {
        api_.show_menu_page(api_.context, nullptr);
    }
    action_ = 0;
}

bool NetworkDebugMenu::dismissed() noexcept {
    return std::exchange(closed_, false);
}

void NetworkDebugMenu::select(void* context, std::uint32_t action, vmod_string) noexcept {
    auto& page = *static_cast<NetworkDebugMenu*>(context);
    if (!action) {
        page.visible_ = false;
        page.closed_ = true;
    }
    page.action_ = action;
}

void NetworkDebugMenu::tick() {
    if (!visible_) return;
    switch (std::exchange(action_, 0u)) {
    case toggle_models:
        command_ = DebugAction::toggle_models;
        break;
    case toggle_shock:
        command_ = DebugAction::toggle_shock;
        break;
    case copy_report:
        command_ = DebugAction::copy_report;
        break;
    default:
        break;
    }
    if (std::exchange(dirty_, false)) present();
}

void NetworkDebugMenu::visuals(bool native_models, bool hunter_shock) noexcept {
    native_models_ = native_models;
    hunter_shock_ = hunter_shock;
    dirty_ = true;
}

void NetworkDebugMenu::report_copied(bool copied) noexcept {
    notice_ = copied ? Notice::copied : Notice::copy_failed;
    dirty_ = true;
}

void NetworkDebugMenu::settings_failed() noexcept {
    notice_ = Notice::save_failed;
    dirty_ = true;
}

void NetworkDebugMenu::present() {
    const vmod::Translator translator(localization_, vmod::menu_language(api_));
    constexpr std::array notices{"Choose a display option or copy the network status.",
        "Network status copied as JSON.", "Could not copy the network status.", "Could not save display settings."};
    const auto notice = translator.text(notices[static_cast<std::size_t>(notice_)]);
    const auto models = translator.text(native_models_ ? "Native models" : "Mesh models");
    const auto shock = translator.text(hunter_shock_ ? "Hunter shock: On" : "Hunter shock: Off");
    const auto copy_caption = translator.text("Copy status");
    const auto title = caption(translator, network_debug_title);
    const std::array controls{
        control_view(VMOD_MENU_BUTTON, toggle_models, models, .18f, .30f, .27f),
        control_view(VMOD_MENU_BUTTON, toggle_shock, shock, .50f, .30f, .27f),
        control_view(VMOD_MENU_BUTTON, copy_report, copy_caption, .82f, .30f, .27f),
        control_view(VMOD_MENU_LABEL, 0, notice, .50f, .55f, .90f)};
    const vmod_menu_page page{vmod::view(title), controls.data(),
                              static_cast<std::uint32_t>(controls.size()), select, this};
    if (api_.show_menu_page(api_.context, &page) != VMOD_OK) {
        close();
        closed_ = true;
    }
}

}

#endif