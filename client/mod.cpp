#include <cstdio>
#include <exception>
#include "ui/menu/network_debug_menu.hpp"
#include "ui/menu/panel.hpp"
#include "network/remembered_login.hpp"
#include "ui/menu/location_selection.hpp"
#include "gameplay/lobbies.hpp"
#include "gameplay/scene_client.hpp"
#include "ui/menu/server_notice_window.hpp"
#ifdef VECTOR_PERSONAL_DEBUG
#include "debug/debug_companion.hpp"
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <vmod/windows_text.hpp>
#include <functional>
#include <future>
#include <shellapi.h>
#include <objbase.h>
#include <memory>
#include <random>
#include <stdexcept>

namespace multiplayer {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

double seconds() noexcept {
    return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
}

std::string setting(const vmod_api& api, std::string_view key, std::string_view fallback) {
    if (!api.get_setting) return std::string(fallback);
    char value[513]{};
    uint32_t size{};
    if (api.get_setting(api.context, vmod::view(key), value, sizeof(value), &size) == VMOD_OK
        && size && size <= sizeof(value) && value[size - 1] == '\0') {
        return std::string(value, size - 1);
    }
    return std::string(fallback);
}

std::filesystem::path resource_path(const vmod_api& api, std::string_view resource) {
    std::uint32_t size{};
    const auto path = vmod::view(resource);
    if (!api.resource_path || api.resource_path(api.context, path, nullptr, 0, &size) != VMOD_BUFFER_TOO_SMALL
        || !size || size > 32768) {
        throw std::runtime_error("Missing multiplayer resource: " + std::string(resource));
    }
    std::u8string name(size, u8'\0');
    if (api.resource_path(api.context, path, reinterpret_cast<char*>(name.data()), size, &size) != VMOD_OK) {
        throw std::runtime_error("Could not resolve the multiplayer worker.");
    }
    if (size != name.size() || name.back() != u8'\0') throw std::runtime_error("Invalid multiplayer resource path.");
    name.pop_back();
    return std::filesystem::path(name);
}

bool copy_text(const vmod_api& api, std::string_view value) {
    uintptr_t window{};
    if (value.empty() || !vmod::supports(&api, VMOD_CAP_GAME_WINDOW) || !api.get_game_window
        || api.get_game_window(api.context, &window) != VMOD_OK) return false;
    const auto decoded = vmod::windows::utf16(value);
    if (!decoded) return false;
    const auto data = GlobalAlloc(GMEM_MOVEABLE, (decoded->size() + 1) * sizeof(wchar_t));
    if (!data) return false;
    auto* text = static_cast<wchar_t*>(GlobalLock(data));
    if (!text) {
        GlobalFree(data);
        return false;
    }
    std::copy_n(decoded->c_str(), decoded->size() + 1, text);
    GlobalUnlock(data);
    bool transferred = false;
    if (OpenClipboard(reinterpret_cast<HWND>(window))) {
        transferred = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, data);
        CloseClipboard();
    }
    if (!transferred) GlobalFree(data);
    return transferred;
}

std::string clipboard_lobby_code() {
    if (!OpenClipboard(nullptr)) return {};
    const auto data = GetClipboardData(CF_UNICODETEXT);
    const auto size = data ? GlobalSize(data) / sizeof(wchar_t) : 0;
    const auto* text = size ? static_cast<const wchar_t*>(GlobalLock(data)) : nullptr;
    std::array<char, 32> code{};
    std::size_t count = 0;
    bool complete = false;
    if (text) {
        while (count < size && count < code.size()) {
            if (!text[count]) {
                complete = true;
                break;
            }
            if (text[count] > 127) break;
            code[count] = static_cast<char>(text[count]);
            ++count;
        }
        GlobalUnlock(data);
    }
    CloseClipboard();
    if (!complete) return {};
    return normalize_lobby_code(std::string_view(code.data(), count)).value_or("");
}

class MultiplayerMod {
    struct MenuShortcut {
        vmod::Registration registration;
        std::string title;
        uint32_t revision{};
    };

public:
    explicit MultiplayerMod(const vmod_api& api)
        : api_(api), localization_(vmod::load_localization(api)), panel_(api, localization_), session_(api, localization_, worker_) {
        hunter_shock_ = setting(api_, "hide-hunter-shock", "false") != "true";
        native_models_ = setting(api_, "native-models", "true") != "false";
        session_.show_hunter_shock(hunter_shock_);
        session_.native_models(native_models_);
        for (std::size_t index = 0; index < player_opacity_settings.size(); ++index) {
            const auto& preference = player_opacity_settings[index];
            player_opacity_.percentages[index] = parse_player_opacity(setting(api_, preference.key, "")).value_or(preference.default_percent);
        }
        player_opacity_.fade_nearby = setting(api_, nearby_opacity_key, "true") != "false";
        player_opacity_.exclude_pursuers = setting(api_, exclude_pursuers_key, "true") != "false";
        apply_player_opacity();
        preferred_server_ = setting(api_, "preferred-server", "");
        panel_.infection_available(vmod::supports(&api_, VMOD_CAP_LOCAL_RUN_SPEED));
#ifdef MULTIPLAYER_SIMULATION
        panel_.simulation_pool(true);
#endif
    }

    vmod_status start() {
        const vmod_menu_artwork icon{vmod::view("ui/player-opacity.png"), 64, 64};
        auto status = api_.register_menu_art(api_.context, &icon, &opacity_entry_artwork_);
        if (status != VMOD_OK) return status;
        vmod_token token{};
        status = api_.subscribe(api_.context, VMOD_EVENT_FRAME, frame, this, &token);
        if (status != VMOD_OK) return status;
        frame_ = vmod::Registration(api_, token);
#ifdef VMOD_CAP_SCENE_BEFORE_DRAW
        if (vmod::supports(&api_, VMOD_CAP_SCENE_BEFORE_DRAW)) {
            status = api_.subscribe(api_.context, VMOD_EVENT_SCENE_BEFORE_DRAW, frame, this, &token);
            if (status != VMOD_OK) return status;
            before_draw_ = vmod::Registration(api_, token);
            session_.enable_before_draw();
        }
#endif
        status = refresh_entry(VMOD_MENU_SCREEN_MAIN);
        if (status != VMOD_OK) return status;
        status = refresh_entry(VMOD_MENU_SCREEN_OPTIONS);
        if (status != VMOD_OK) return status;
        const vmod_menu_entry invite{VMOD_MENU_SCREEN_MAIN, 0, vmod::view("discord-community"),
                                     vmod::view("Discord"), panel_.discord_artwork()};
        status = api_.add_menu_entry(api_.context, &invite, open_community, this, &token);
        if (status == VMOD_OK) community_entry_ = vmod::Registration(api_, token);
        return status;
    }

    ~MultiplayerMod() {
        community_entry_.reset();
        main_entry_.registration.reset();
        options_entry_.registration.reset();
        before_draw_.reset();
        frame_.reset();
        server_notices_.close();
#ifndef NDEBUG
        network_debug_.close();
#endif
        panel_.close();
        try {
            session_.reset();
        } catch (const std::exception& error) {
            if (api_.log) api_.log(api_.context, vmod::view(error.what()));
        } catch (...) {
            if (api_.log) api_.log(api_.context, vmod::view("Multiplayer session cleanup failed."));
        }
        worker_.stop();
    }

private:
    void apply_player_opacity() noexcept {
        panel_.player_opacity(player_opacity_);
        session_.player_opacity(player_opacity_);
    }

    void save_player_opacity() {
        const auto proposed = panel_.player_opacity();
        if (proposed == player_opacity_) return;
        auto changes = Json::object();
        for (std::size_t index = 0; index < proposed.percentages.size(); ++index) {
            if (proposed.percentages[index] != player_opacity_.percentages[index]) {
                changes[player_opacity_settings[index].key] = std::to_string(proposed.percentages[index]);
            }
        }
        if (proposed.fade_nearby != player_opacity_.fade_nearby) {
            changes[nearby_opacity_key] = proposed.fade_nearby;
        }
        if (proposed.exclude_pursuers != player_opacity_.exclude_pursuers) {
            changes[exclude_pursuers_key] = proposed.exclude_pursuers;
        }
        if (!vmod::supports(&api_, VMOD_CAP_SAVE_SETTINGS) || !api_.save_settings
            || api_.save_settings(api_.context, vmod::view(changes.dump())) != VMOD_OK) {
            panel_.player_opacity(player_opacity_, true);
            return;
        }
        player_opacity_ = proposed;
        apply_player_opacity();
    }

    vmod_status refresh_entry(uint32_t screen) {
        panel_.update_language();
        const bool options = screen == VMOD_MENU_SCREEN_OPTIONS;
        auto& shortcut = options ? options_entry_ : main_entry_;
        const auto title = options ? panel_.opacity_title() : panel_.title();
        if (title == shortcut.title) return VMOD_OK;
        const auto id = (options ? "player-opacity-" : "multiplayer-") + std::to_string(shortcut.revision + 1);
        const vmod_menu_entry entry{screen, options ? 2u : 1u, vmod::view(id), vmod::view(title),
                                    options ? opacity_entry_artwork_ : 0u};
        vmod_token token{};
        const auto status = api_.add_menu_entry(api_.context, &entry, options ? open_opacity : open, this, &token);
        if (status != VMOD_OK) return status;
        shortcut.registration = vmod::Registration(api_, token);
        shortcut.title = title;
        ++shortcut.revision;
        return VMOD_OK;
    }

    static void VMOD_CALL open(void* context) noexcept {
        static_cast<MultiplayerMod*>(context)->open_requested_ = true;
    }

    static void VMOD_CALL open_community(void* context) noexcept {
        static_cast<MultiplayerMod*>(context)->community_requested_ = true;
    }

    static void VMOD_CALL open_opacity(void* context) noexcept {
        static_cast<MultiplayerMod*>(context)->opacity_requested_ = true;
    }

    static void VMOD_CALL frame(void* context, const vmod_event* event) noexcept {
        auto& mod = *static_cast<MultiplayerMod*>(context);
        bool* failed = &mod.frame_failed_;
        const char* operation = "update";
        try {
#ifdef VMOD_CAP_SCENE_BEFORE_DRAW
            if (event && event->kind == VMOD_EVENT_SCENE_BEFORE_DRAW) {
                failed = &mod.draw_failed_;
                operation = "before draw";
                mod.session_.before_draw(event->generation, seconds());
                *failed = false;
                return;
            }
#else
            static_cast<void>(event);
#endif
            mod.update();
            *failed = false;
        } catch (const std::exception& error) {
            mod.frame_failure(*failed, operation, error.what());
        } catch (...) {
            mod.frame_failure(*failed, operation, "Unknown exception");
        }
    }

    void receive_bridge_notice(const Json& message, Notice fallback) {
        const auto diagnostic = message.value("text", std::string{});
        notice_ = diagnostic.empty() ? fallback : legacy_notice(diagnostic, fallback);
        if (!diagnostic.empty() && api_.log) api_.log(api_.context, vmod::view(diagnostic));
    }

    void discord_prompt(std::string url) {
        if (!panel_.signing_in()) return;
        if (url.empty()) {
            panel_.signing_in(false);
            return;
        }
        if (browser_.valid()) return;
        auto prefix = master_url_;
        if (prefix.ends_with('/')) prefix.pop_back();
        if (!url.starts_with(prefix + "/v3/discord/login?request=")) {
            session_.cancel_connection();
            notice_ = Notice::browser_failed;
            return;
        }
        browser_ = open_browser(std::move(url));
    }

    static std::future<bool> open_browser(std::string url) {
        return std::async(std::launch::async, [url = std::move(url)] {
            const std::wstring address(url.begin(), url.end());
            const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            if (FAILED(initialized)) return false;
            const auto result = ShellExecuteW(nullptr, L"open", address.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            CoUninitialize();
            return reinterpret_cast<INT_PTR>(result) > 32;
        });
    }

    void prepare_connection(std::function<void()> connect) {
        session_.set_motion(resource_path(api_, "motion/catalog.json"), resource_path(api_, "motion/clips.bin"));
#ifdef MULTIPLAYER_SIMULATION
        if (vmod::supports(&api_, VMOD_CAP_SIMULATED_SCENE)) session_.set_simulation(resource_path(api_, "simulation/catalog.json").parent_path());
#endif
        pending_connection_ = std::move(connect);
        start_prepared_connection();
    }

    void start_prepared_connection() {
        if (!pending_connection_) return;
        try {
            if (session_.motion_ready()) std::exchange(pending_connection_, {})();
        } catch (...) {
            pending_connection_ = {};
            throw;
        }
    }

    PlayerState identify_session(std::string_view nickname) {
        vmod_scene_actor player{};
        static_cast<void>(api_.get_scene_actor(api_.context, &player));
        const auto outfit = SceneClient::wardrobe_code(player);
        session_.identify(std::string(nickname), outfit);
        PlayerState profile;
        profile.name = nickname;
        profile.appearance = outfit;
        profile.menu = profile.level_control = profile.one_life = true;
        profile.hunter = player.can_disable_bot;
        profile.infection = vmod::supports(&api_, VMOD_CAP_LOCAL_RUN_SPEED);
        return profile;
    }

    void request_login(bool allow_browser) {
        if (!panel_.awaiting_login() || master_url_.empty()) {
            if (allow_browser) notice_ = Notice::online_unavailable;
            return;
        }
#ifdef VECTOR_PERSONAL_DEBUG
        if (debug_companion_.enabled()) {
            if (allow_browser) join_online(true);
            return;
        }
#endif
        allow_browser_ = allow_browser;
        if (!saved_login_.valid()) saved_login_ = std::async(std::launch::async, read_login, master_url_);
    }

    void join_online(bool automatic, std::string invite = {}, std::string saved = {}) {
        if (worker_.live() || pending_connection_) return;
        if (master_url_.empty()) {
            notice_ = Notice::online_unavailable;
            return;
        }
        if (!worker_.ready_to_start()) {
            notice_ = Notice::worker_stopping;
            return;
        }
#ifdef VECTOR_PERSONAL_DEBUG
        if (invite.empty() && debug_companion_.enabled()) invite = debug_companion_.invitation(true);
#endif
        notice_ = Notice::connecting;
        prepare_connection([this, automatic, invite = std::move(invite), saved = std::move(saved)] {
            const auto profile = identify_session("Player " + std::to_string(100000 + std::random_device{}() % 900000));
            worker_.start(resource_path(api_, "worker/vector-multiplayer-worker.exe"),
                control({{"type", "attach"}, {"role", "online"}, {"master", master_url_}, {"invite", invite},
                         {"a", profile.appearance}, {"profile", write_state(profile)}, {"automatic", automatic},
                         {"preferred_node", preferred_server_}, {"remember", invite.empty()}, {"remembered", saved}}),
                true, invite.empty() ? master_url_ : std::string{}, saved);
            panel_.online_session(true);
            if (invite.empty() && saved.empty()) panel_.signing_in(true);
            notice_ = automatic ? Notice::finding_server : Notice::loading_servers;
        });
    }

    void remember_server(std::string_view node) {
        if (node == preferred_server_) return;
        preferred_server_ = node;
        if (!api_.save_settings || !vmod::supports(&api_, VMOD_CAP_SAVE_SETTINGS)) return;
        const auto settings = Json{{"preferred-server", preferred_server_}}.dump();
        if (api_.save_settings(api_.context, vmod::view(settings)) != VMOD_OK && api_.log) {
            api_.log(api_.context, vmod::view("Could not save the preferred online server."));
        }
    }

    bool submit(const Json& message) {
        const auto queued = session_.request(message);
        notice_ = Notice::none;
        return queued;
    }

#ifndef NDEBUG
    void debug_command(DebugAction action) {
        if (action == DebugAction::none) return;
        if (action == DebugAction::copy_report) {
            auto report = session_.diagnostics();
            report["pid"] = GetCurrentProcessId();
            report["worker_running"] = worker_.live();
            network_debug_.report_copied(copy_text(api_, report.dump(2, ' ', true)));
            return;
        }
        const auto use_models = action == DebugAction::toggle_models ? !native_models_ : native_models_;
        const auto use_shock = action == DebugAction::toggle_shock ? !hunter_shock_ : hunter_shock_;
        if (api_.save_settings && vmod::supports(&api_, VMOD_CAP_SAVE_SETTINGS)) {
            const auto values = Json{{"native-models", use_models}, {"hide-hunter-shock", !use_shock}}.dump();
            if (api_.save_settings(api_.context, vmod::view(values)) != VMOD_OK) {
                network_debug_.settings_failed();
                return;
            }
        }
        native_models_ = use_models;
        hunter_shock_ = use_shock;
        session_.native_models(native_models_);
        session_.show_hunter_shock(hunter_shock_);
        network_debug_.visuals(native_models_, hunter_shock_);
    }
#endif

    void update() {
        if (community_requested_) {
            community_requested_ = false;
            if (!community_browser_.valid()) community_browser_ = open_browser("https://discord.gg/5YR2dDsfBg");
        }
        if (community_browser_.valid() && community_browser_.wait_for(0s) == std::future_status::ready
            && !community_browser_.get() && api_.log)
            api_.log(api_.context, vmod::view("Could not open the Discord community invitation."));
        const auto now = seconds();
        vmod_menu_surface surface{};
        if (api_.get_menu_surface && api_.get_menu_surface(api_.context, &surface) == VMOD_OK
            && (surface.screen == VMOD_MENU_SCREEN_MAIN || surface.screen == VMOD_MENU_SCREEN_OPTIONS)
            && now >= next_entry_refresh_) {
            const auto status = refresh_entry(surface.screen);
            if (status != VMOD_OK && !entry_refresh_failed_ && api_.log)
                api_.log(api_.context, vmod::view("Could not update the Multiplayer menu entry; retaining its previous caption."));
            entry_refresh_failed_ = status != VMOD_OK;
            next_entry_refresh_ = entry_refresh_failed_ ? now + .25 : 0.;
        }
        const auto before = session_.player();
        const auto previous_scope = session_.activity_scope();
        const auto was_live = last_live_;
        const auto previous_status = session_.notice();
        session_.poll(now);
        for (auto& notice : session_.take_server_notices()) server_notices_.enqueue(std::move(notice));
        server_notices_.tick(now);
        if (previous_status != session_.notice()) notice_ = Notice::none;
        if (auto directory = session_.take_directory()) {
            panel_.online_nodes(std::move(directory->at("nodes")), now);
            if (notice_ == Notice::loading_servers || notice_ == Notice::select_server) notice_ = Notice::none;
        }
        for (const auto& message : session_.take_menu_messages()) {
            const auto type = message.value("type", std::string{});
            if (type == "bridge_discord") {
                discord_prompt(message.value("url", ""));
                continue;
            }
            if (type.starts_with("post_match_")) {
                const auto match = message.value("match", 0u);
                if (match && match == panel_.post_match()) {
                    if (type == "post_match_error") notice_ = lobby_notice(message.value("error", std::string{}));
                    else if (type == "post_match_done") notice_ = Notice::none;
                }
                handle(panel_.post_match_message(message));
                continue;
            }
            if (type == "bridge_queue" || type == "bridge_queue_error") {
                panel_.queue_message(message, now);
                continue;
            }
            if (type == "bridge_server_error") {
                receive_bridge_notice(message, Notice::online_connection_failed);
                continue;
            }
            panel_.lobby_message(message);
        }
        const auto player = session_.player();
        const auto& server = session_.online_server();
        if (!before && player && server.manual && !server.node.empty()) remember_server(server.node);
        const bool live = worker_.live();
        if (before != player || (was_live && !live)) notice_ = Notice::none;
        if (!player || (session_.activity_scope() > 1 && session_.activity_scope() != previous_scope)) {
            panel_.clear_post_match();
            last_post_match_menu_ = 0;
            if (session_.activity_scope() > 1) panel_.close();
        }
        if (std::exchange(open_requested_, false)) {
            panel_.open(player != 0, live);
            request_login(false);
        }
        if (saved_login_.valid() && saved_login_.wait_for(0s) == std::future_status::ready) {
            std::string saved;
            try {
                saved = saved_login_.get();
            } catch (const std::exception& error) {
                if (api_.log) api_.log(api_.context, vmod::view(error.what()));
                notice_ = Notice::credential_error;
                allow_browser_ = false;
            }
            if (panel_.awaiting_login() && (allow_browser_ || !saved.empty()))
                join_online(true, {}, std::move(saved));
        }
        if (std::exchange(opacity_requested_, false) && surface.screen == VMOD_MENU_SCREEN_OPTIONS) {
            panel_.open_opacity_options();
        }
        if ((before && before != player) || (was_live && !live)) panel_.discard_actions();
        if (browser_.valid() && browser_.wait_for(0s) == std::future_status::ready &&
            !browser_.get() && panel_.signing_in()) {
            session_.cancel_connection();
            notice_ = Notice::browser_failed;
        }
        handle(panel_.poll());
        start_prepared_connection();
        if (panel_.take_clipboard_request()) panel_.paste_lobby_code(clipboard_lobby_code());
        if (worker_.live()) handle(panel_.scan_directories(now));
#ifndef NDEBUG
        network_debug_.tick();
        debug_command(network_debug_.take_command());
        if (network_debug_.dismissed()) {
            panel_.open(player != 0, live);
        }
#endif

        vmod_scene_frame scene{};
        if (api_.get_scene_frame(api_.context, &scene) == VMOD_OK) {
#ifdef VECTOR_PERSONAL_DEBUG
            if (debug_companion_.enabled() && !worker_.live() && !pending_connection_
                && surface.screen == VMOD_MENU_SCREEN_MAIN) {
                if (auto invitation = debug_companion_.invitation(); !invitation.empty()) {
                    join_online(true, std::move(invitation));
                }
            }
#endif
            tick_location_menu(scene, now);
            if (scene.state == VMOD_SCENE_MENU && surface.screen == VMOD_MENU_SCREEN_MAIN
                && panel_.post_match() && panel_.post_match() != last_post_match_menu_ && !panel_.visible()) {
                last_post_match_menu_ = panel_.post_match();
                panel_.open(player != 0, live);
            }
            handle_match_offer(scene, now);
            session_.tick(scene, now, panel_.visible() ? std::nullopt : panel_.match_prompt(now),
                          panel_.visible() ? std::string_view{} : panel_.searching_mode(),
                          !panel_.visible() && panel_.post_match() != 0);
        }
        last_live_ = worker_.live();
        const bool watch_queue = last_live_ && panel_.queue_visible();
        if (watch_queue != watching_queue_) {
            if (!last_live_ || worker_.send(control({{"type", "online_queue_watch"}, {"enabled", watch_queue}}))) {
                watching_queue_ = watch_queue;
            }
        }
        const auto status = notice_ == Notice::none ? session_.notice() : notice_;
        const auto roster = panel_.visible() ? session_.roster() : std::span<const std::string>{};
        if (panel_.visible()) panel_.room_mode(session_.room_mode());
        const auto current_player = session_.player();
        panel_.show(status, roster, current_player != 0, last_live_ || static_cast<bool>(pending_connection_),
                    server, current_player, now);
#ifdef VECTOR_PERSONAL_DEBUG
        if (debug_companion_.due()) debug_companion_.update(panel_, session_.debug_state(now), scene);
#endif
    }

    void handle_match_offer(const vmod_scene_frame& scene, double now) {
        const auto prompt = panel_.match_prompt(now);
        if (!prompt || !session_.player() || panel_.visible() || session_.activity_scope() > 1) {
            offer_keys_.update({}, false, false, false);
            return;
        }
        if (scene.state == VMOD_SCENE_MENU && prompt->id != last_menu_offer_ && api_.get_menu_surface) {
            vmod_menu_surface surface{};
            if (api_.get_menu_surface(api_.context, &surface) == VMOD_OK && surface.screen == VMOD_MENU_SCREEN_MAIN) {
                last_menu_offer_ = prompt->id;
                panel_.open(true, worker_.live());
            }
        }
        if (scene.state != VMOD_SCENE_PLAYING || !api_.sample_input || !vmod::supports(&api_, VMOD_CAP_INPUT)) {
            offer_keys_.update({}, false, false, false);
            return;
        }
        vmod_input_request request{};
        constexpr unsigned accept = VK_F6, decline = VK_F7;
        for (const auto key : {accept, decline}) request.keyboard[key / 32] |= 1u << (key % 32);
        vmod_input_sample sample{};
        if (api_.sample_input(api_.context, &request, &sample) != VMOD_OK) {
            offer_keys_.update({}, false, false, false);
            return;
        }
        const auto down = [&](unsigned key) { return (sample.keyboard[key / 32] & (1u << (key % 32))) != 0; };
        bool focused = sample.focused;
#ifdef VECTOR_PERSONAL_DEBUG
        focused = focused || debug_companion_.enabled();
#endif
        const auto answer = offer_keys_.update(prompt->id, focused && sample.playing,
                                              down(accept), down(decline), sample.focus_generation);
        if (answer != MatchAnswer::none) handle(panel_.answer_match(answer, now));
    }

    void begin_free_roam(double now) {
        if (!worker_.send(control({{"type", "free_roam"}}))) {
            notice_ = Notice::free_roam_failed;
            return;
        }
        panel_.close();
        location_selection_.start(now);
    }

    void tick_location_menu(const vmod_scene_frame& scene, double now) {
        const auto result = location_selection_.tick(scene, now, session_.player() && worker_.live(), session_.activity_scope());
        if (result != LocationSelection::Result::failed) return;
        notice_ = Notice::location_menu_failed;
        vmod_menu_surface surface{};
        if (api_.get_menu_surface(api_.context, &surface) == VMOD_OK && surface.screen == VMOD_MENU_SCREEN_MAIN)
            panel_.open(true, true);
    }

    void handle(PanelAction action) {
        switch (action) {
        case PanelAction::save_opacity: save_player_opacity(); break;
        case PanelAction::sign_in: request_login(true); break;
        case PanelAction::free_roam:
            begin_free_roam(seconds());
            break;
        case PanelAction::queue_command: {
            auto command = panel_.take_queue_command();
            command["type"] = "online_queue";
            if (!worker_.send(control(command))) {
                panel_.queue_message({{"type", "bridge_queue_error"}}, seconds());
            }
            break;
        }
        case PanelAction::lobby_command: {
            auto command = panel_.take_lobby_command();
            const auto type = command.value("type", std::string{});
            const auto request = command.value("lobby_request", Json{});
            if (type == "lobby_copy_code") {
                panel_.lobby_result(request, copy_text(api_, command.value("code", std::string{}))
                    ? Notice::copy_succeeded : Notice::copy_failed);
                break;
            }
            if (type == "lobby_list") command["type"] = "online_lobbies";
            if (!worker_.send(control(command))) {
                if (type == "post_match") {
                    panel_.post_match_send_failed();
                    notice_ = Notice::lobby_send_failed;
                } else panel_.lobby_result(request, Notice::lobby_send_failed);
            } else if (type != "lobby_list") {
                session_.dismiss_match_cancellation();
            }
            break;
        }
        case PanelAction::select_online: {
            const auto selected = panel_.selected_online_node();
            if (submit({{"type", "online_select"}, {"node", selected}})) {
                notice_ = Notice::connecting_server;
                panel_.submitted(action);
                if (session_.player() && selected == session_.online_server().node) remember_server(selected);
            }
            break;
        }
        case PanelAction::refresh_online:
            if (notice_ != Notice::loading_servers && submit({{"type", "online_refresh"}}))
                notice_ = Notice::loading_servers;
            break;
        case PanelAction::automatic_online:
            if (submit({{"type", "online_automatic"}})) {
                remember_server({});
                notice_ = Notice::finding_server;
                panel_.submitted(action);
            }
            break;
        case PanelAction::cancel_online:
            pending_connection_ = {};
            if (session_.player()) {
                submit({{"type", "online_cancel_lobby"}});
            } else if (worker_.live()) {
                session_.leave(seconds());
            } else {
                session_.cancel_connection();
            }
            notice_ = Notice::none;
            break;
        case PanelAction::leave:
            pending_connection_ = {};
            if (session_.player()) session_.leave(seconds(), true);
            else session_.cancel_connection();
            notice_ = Notice::none;
            break;
        case PanelAction::debug:
#ifndef NDEBUG
            panel_.close();
            network_debug_.visuals(native_models_, hunter_shock_);
            network_debug_.open();
#endif
            break;
        case PanelAction::none: break;
        }
    }

    void frame_failure(bool& failed, const char* operation, const char* detail) noexcept {
        notice_ = Notice::update_failed;
        if (failed) return;
        failed = true;
        char message[384]{};
        std::snprintf(message, sizeof(message), "Vector Multiplayer %s failed (%s)", operation, detail);
        if (api_.log) api_.log(api_.context, vmod::view(message));
    }

    bool frame_failed_{}, draw_failed_{};
    const vmod_api& api_;
    vmod::Localization localization_;
    Panel panel_;
#ifdef VECTOR_PERSONAL_DEBUG
    DebugCompanion debug_companion_;
#endif
    WorkerLink worker_;
    SceneClient session_;
    ServerNoticeWindow server_notices_{api_, localization_};
    std::function<void()> pending_connection_;
#ifndef NDEBUG
    NetworkDebugMenu network_debug_{api_, localization_};
#endif
    const std::string master_url_ = MULTIPLAYER_MASTER_URL;
    std::string preferred_server_;
    Notice notice_ = Notice::none;
    vmod::Registration frame_, before_draw_, community_entry_;
    bool community_requested_{};
    std::future<bool> community_browser_;
    MenuShortcut main_entry_, options_entry_;
    uint32_t opacity_entry_artwork_{};
    double next_entry_refresh_{};
    bool entry_refresh_failed_{};
    bool open_requested_{};
    bool opacity_requested_{};
    bool last_live_{};
    std::future<bool> browser_;
    std::future<std::string> saved_login_;
    bool allow_browser_{};
    bool watching_queue_{};
    LocationSelection location_selection_{api_};
    MatchOfferKeys offer_keys_;
    std::string last_menu_offer_;
    std::uint32_t last_post_match_menu_{};
    bool native_models_ = true;
    PlayerOpacity player_opacity_;
    bool hunter_shock_ = true;
};

MultiplayerMod* active_mod{};

}
}

extern "C" vmod_status VMOD_CALL vmod_start(const vmod_api* api) noexcept {
    using namespace multiplayer;
    if (!vmod::supports(api, VMOD_CAP_MENU_LAYOUT) || !api->add_menu_entry || !api->register_menu_art) return VMOD_NOT_SUPPORTED;
    if (!vmod::supports(api, VMOD_CAP_GAME_UI | VMOD_CAP_SCENE | VMOD_CAP_SCENE_ACTORS | VMOD_CAP_STYLED_MENU
        | VMOD_CAP_TUTORIAL_SUPPRESSION | VMOD_CAP_TRICK_ACCESS)
        || !api->add_button || !api->show_styled_menu_page || !api->get_menu_surface || !api->remove || !api->subscribe
        || !api->get_scene_frame || !api->get_scene_mesh || !api->request_scene
        || !api->poll_scene || !api->set_scene_control || !api->draw_scene || !api->get_scene_actor
        || !api->scene_actor_action || !api->set_scene_camera || !api->set_tutorial_suppression || !api->set_trick_access) {
        return VMOD_NOT_SUPPORTED;
    }
    if (active_mod) return VMOD_DUPLICATE;
    try {
        auto candidate = std::make_unique<MultiplayerMod>(*api);
        const auto status = candidate->start();
        if (status == VMOD_OK) active_mod = candidate.release();
        return status;
    } catch (...) {
        return VMOD_START_FAILED;
    }
}

extern "C" void VMOD_CALL vmod_stop() noexcept {
    delete std::exchange(multiplayer::active_mod, nullptr);
}