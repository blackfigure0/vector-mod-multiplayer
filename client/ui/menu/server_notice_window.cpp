#include "server_notice_window.hpp"
#include <vmod/windows_text.hpp>

#include <algorithm>
#include <utility>

namespace multiplayer {
namespace {

constexpr auto notice_class = L"VectorMultiplayer.ServerNotice";
constexpr int acknowledge_id = IDOK;

std::wstring wide(std::string_view value) {
    return vmod::windows::utf16(value).value_or(L"");
}

}

ServerNoticeWindow::~ServerNoticeWindow() {
    close();
    if (module_) UnregisterClassW(notice_class, module_);
}

void ServerNoticeWindow::enqueue(ServerNotice notice) {
    if (!notice.id.empty()) {
        if (std::ranges::find(recent_warnings_, notice.id) != recent_warnings_.end()) return;
        recent_warnings_[next_warning_] = notice.id;
        next_warning_ = (next_warning_ + 1) % recent_warnings_.size();
    }
    const auto existing = std::ranges::find_if(pending_, [&](const ServerNotice& item) {
        return item.kind == notice.kind;
    });
    if (existing == pending_.end()) {
        if (pending_.size() < 4) pending_.push_back(std::move(notice));
    } else if (notice.kind == Notice::matchmaking_restricted) {
        *existing = std::move(notice);
    }
}

void ServerNoticeWindow::close() noexcept {
    if (window_) DestroyWindow(window_);
    pending_.clear();
}

void ServerNoticeWindow::tick(double now) {
    if (std::exchange(dismissed_, false) && !pending_.empty()) {
        if (window_) DestroyWindow(window_);
        pending_.erase(pending_.begin());
        next_retry_ = 0.;
    }
    if (pending_.empty() || now < next_retry_) return;
    if (!vmod::supports(&api_, VMOD_CAP_GAME_WINDOW) || !api_.get_game_window) return;
    std::uintptr_t handle{};
    if (api_.get_game_window(api_.context, &handle) != VMOD_OK || !handle) return;
    const auto owner = reinterpret_cast<HWND>(handle);
    RECT client{};
    POINT origin{};
    if (IsIconic(owner) || !IsWindowVisible(owner) || !GetClientRect(owner, &client)
        || client.right < 240 || client.bottom < 160 || !ClientToScreen(owner, &origin)) {
        if (window_ && IsWindowVisible(window_)) ShowWindow(window_, SW_HIDE);
        return;
    }
    if (window_ && GetWindow(window_, GW_OWNER) != owner) DestroyWindow(window_);
    if (!window_) {
        if (!open(owner, now)) {
            next_retry_ = now + 1.;
            return;
        }
    } else {
        update_body(now);
    }
    position(client, origin);
}

bool ServerNoticeWindow::open(HWND owner, double now) {
    if (!module_) {
        HINSTANCE instance{};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&window_message), &instance)) return false;
        WNDCLASSW descriptor{};
        descriptor.lpfnWndProc = window_message;
        descriptor.hInstance = instance;
        descriptor.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        descriptor.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
        descriptor.lpszClassName = notice_class;
        if (!RegisterClassW(&descriptor)) return false;
        module_ = instance;
    }
    const vmod::Translator translator(localization_, vmod::menu_language(api_));
    const auto& notice = pending_.front();
    const auto title = wide(caption(translator, {"notice.server_title", "Server notification"}));
    const auto remaining = notice.seconds_left(now);
    const auto message = wide(server_notice_caption(translator, notice.kind, remaining));
    const auto okay = wide(caption(translator, {"notice.server_ok", "OK"}));
    window_ = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, notice_class, L"Vector Multiplayer",
                             WS_POPUP | WS_DLGFRAME, 0, 0, 0, 0, owner, nullptr, module_, this);
    if (!window_) return false;
    heading_ = CreateWindowExW(0, L"STATIC", title.c_str(), WS_CHILD | WS_VISIBLE | SS_LEFT,
                               0, 0, 0, 0, window_, nullptr, module_, nullptr);
    body_ = CreateWindowExW(0, L"STATIC", message.c_str(), WS_CHILD | WS_VISIBLE | SS_LEFT,
                            0, 0, 0, 0, window_, nullptr, module_, nullptr);
    acknowledge_ = CreateWindowExW(0, L"BUTTON", okay.c_str(), WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
                                  0, 0, 0, 0, window_, reinterpret_cast<HMENU>(acknowledge_id), module_, nullptr);
    if (!heading_ || !body_ || !acknowledge_) {
        DestroyWindow(window_);
        return false;
    }
    const auto font = reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT));
    for (const auto control : {heading_, body_, acknowledge_}) SendMessageW(control, WM_SETFONT, font, FALSE);
    displayed_seconds_ = remaining;
    return true;
}

void ServerNoticeWindow::update_body(double now) {
    const auto& notice = pending_.front();
    const auto remaining = notice.seconds_left(now);
    if (remaining == displayed_seconds_) return;
    const vmod::Translator translator(localization_, vmod::menu_language(api_));
    const auto message = wide(server_notice_caption(translator, notice.kind, remaining));
    if (SetWindowTextW(body_, message.c_str())) displayed_seconds_ = remaining;
}

void ServerNoticeWindow::position(const RECT& client, POINT origin) noexcept {
    const auto width = std::min(440L, client.right - 20);
    const auto height = std::min(170L, client.bottom - 20);
    const auto x = origin.x + (client.right - width) / 2;
    const auto y = origin.y + (client.bottom - height) / 2;
    const RECT bounds{x, y, x + width, y + height};
    if (EqualRect(&bounds_, &bounds) && IsWindowVisible(window_)) return;
    SetWindowPos(window_, HWND_TOP, x, y, width, height, SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    RECT area{};
    if (!GetClientRect(window_, &area)) return;
    MoveWindow(heading_, 16, 14, area.right - 32, 20, TRUE);
    MoveWindow(body_, 16, 39, area.right - 32, area.bottom - 81, TRUE);
    MoveWindow(acknowledge_, area.right - 104, area.bottom - 38, 88, 25, TRUE);
    bounds_ = bounds;
    if (!IsWindowVisible(window_)) ShowWindow(window_, SW_SHOWNOACTIVATE);
}

LRESULT CALLBACK ServerNoticeWindow::window_message(HWND window, UINT message, WPARAM word, LPARAM value) noexcept {
    if (message == WM_NCCREATE) {
        const auto* creation = reinterpret_cast<const CREATESTRUCTW*>(value);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(creation->lpCreateParams));
    }
    auto* notice = reinterpret_cast<ServerNoticeWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (notice && (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(word) == acknowledge_id
        && HIWORD(word) == BN_CLICKED && reinterpret_cast<HWND>(value) == notice->acknowledge_))) {
        notice->dismissed_ = true;
        ShowWindow(window, SW_HIDE);
        return 0;
    }
    if (notice && message == WM_NCDESTROY) {
        notice->window_ = notice->heading_ = notice->body_ = notice->acknowledge_ = nullptr;
        notice->bounds_ = {};
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
    }
    return DefWindowProcW(window, message, word, value);
}

}