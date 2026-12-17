#include "../test.hpp"

#include <vmod/sdk.hpp>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <bit>
#include <cstring>
#include <filesystem>
#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <span>
#include <vector>

namespace {

std::filesystem::path resource_root;

vmod_status VMOD_CALL resource_path(void*, vmod_string resource, char* output, uint32_t capacity, uint32_t* size) {
    const std::u8string_view relative(reinterpret_cast<const char8_t*>(resource.data), resource.size);
    const auto file = resource_root / std::filesystem::path(relative);
    if (resource_root.empty() || !std::filesystem::is_regular_file(file)) return VMOD_NOT_FOUND;
    const auto text = file.u8string();
    *size = static_cast<uint32_t>(text.size() + 1);
    if (capacity < *size) return VMOD_BUFFER_TOO_SMALL;
    std::memcpy(output, text.c_str(), *size);
    return VMOD_OK;
}

struct Host {
    struct Control {
        std::uint32_t kind;
        std::string text;
        std::uint32_t action;
        std::uint32_t artwork;
        std::uint32_t flags;
        float x, y, width, height, font_size;
    };

    std::map<vmod_token, bool> registrations;
    std::map<vmod_token, std::pair<uint32_t, std::string>> entries;
    vmod_token next_token = 2;
    std::array<char, 5> language{'e', 'n', 'g', 0, 0};
    vmod_status language_status = VMOD_OK;
    unsigned entry_attempts{};
    vmod_callback search{};
    vmod_callback community{};
    vmod_callback open_opacity{};
    vmod_event_callback frame{};
    vmod_event_callback before_draw{};
    vmod_menu_callback menu{};
    void* search_context{};
    void* opacity_context{};
    void* frame_context{};
    void* menu_context{};
    std::string title;
    std::vector<Control> controls;
    vmod_menu_surface surface{VMOD_MENU_SCREEN_MAIN, 1360.f, 768.f};
    std::uint32_t page_flags{};
    bool fail_button{};
    bool fail_save{};
    std::string free_roam_opacity = "60";
    std::string hunter_opacity = "100";
    std::string fade_nearby = "false";
    std::optional<std::string> exclude_pursuers;
    std::string last_save;

    const std::string& entry_title(uint32_t screen) const {
        for (const auto& [token, entry] : entries) {
            if (entry.first == screen) return entry.second;
        }
        throw std::runtime_error("Missing native menu entry");
    }

    const Control& control(std::string_view text) const {
        for (const auto& entry : controls) {
            if (entry.text == text) return entry;
        }
        throw std::runtime_error("Missing native menu control: " + std::string(text));
    }

    void choose(std::string_view label, std::string_view value = {}) const {
        menu(menu_context, control(label).action, vmod::view(value));
    }

    const Control& artwork(std::uint32_t kind) const {
        for (const auto& entry : controls) {
            if (entry.artwork == kind) return entry;
        }
        throw std::runtime_error("Missing native menu artwork");
    }

    void choose_art(std::uint32_t kind) const {
        menu(menu_context, artwork(kind).action, {});
    }

    static vmod_status VMOD_CALL subscribe(void* context, std::uint32_t event, vmod_event_callback callback,
                                           void* data, vmod_token* token) {
        auto& host = *static_cast<Host*>(context);
#ifdef VMOD_CAP_SCENE_BEFORE_DRAW
        if (event == VMOD_EVENT_SCENE_BEFORE_DRAW) {
            host.before_draw = callback;
            *token = host.next_token++;
            host.registrations[*token] = true;
            return VMOD_OK;
        }
#endif
        CHECK(event == VMOD_EVENT_FRAME);
        host.frame = callback;
        host.frame_context = data;
        *token = 1;
        host.registrations[*token] = true;
        return VMOD_OK;
    }

    static vmod_status VMOD_CALL add(void* context, vmod_string, vmod_string label, vmod_callback callback,
                                     void* data, vmod_token* token) {
        auto& host = *static_cast<Host*>(context);
        ++host.entry_attempts;
        if (host.fail_button) return VMOD_LIMIT;
        host.search = callback;
        host.search_context = data;
        *token = host.next_token++;
        host.entries[*token] = {VMOD_MENU_SCREEN_MAIN, {label.data, label.size}};
        host.registrations[*token] = true;
        return VMOD_OK;
    }

    static vmod_status VMOD_CALL menu_surface(void* context, vmod_menu_surface* view) {
        *view = static_cast<Host*>(context)->surface;
        return VMOD_OK;
    }

    static vmod_status VMOD_CALL page(void* context, const vmod_styled_menu_page* view) {
        auto& host = *static_cast<Host*>(context);
        host.controls.clear();
        host.title.clear();
        if (!view) return VMOD_OK;
        host.title.assign(view->title.data, view->title.size);
        host.page_flags = view->flags;
        host.menu = view->callback;
        host.menu_context = view->userdata;
        for (const auto& control : std::span(view->controls, view->count)) {
            host.controls.push_back({control.kind, {control.text.data, control.text.size}, control.action,
                                     control.artwork, control.flags,
                                     control.x, control.y, control.width, control.height, control.font_size});
        }
        return VMOD_OK;
    }

    static vmod_status VMOD_CALL remove(void* context, vmod_token token) {
        auto& host = *static_cast<Host*>(context);
        host.entries.erase(token);
        return host.registrations.erase(token) ? VMOD_OK : VMOD_NOT_FOUND;
    }

    static vmod_status VMOD_CALL message(void*, vmod_string, vmod_string) { return VMOD_OK; }

    vmod_api table() {
        vmod_api callbacks{};
        callbacks.abi_version = VMOD_ABI_VERSION;
        callbacks.size = sizeof(callbacks);
        callbacks.capabilities = VMOD_CAP_TRICK_ACCESS | VMOD_CAP_MENU_LAYOUT | VMOD_CAP_GAME_UI | VMOD_CAP_INPUT | VMOD_CAP_SCENE
            | VMOD_CAP_SCENE_ACTORS | VMOD_CAP_MENU_PAGE | VMOD_CAP_STYLED_MENU
            | VMOD_CAP_TUTORIAL_SUPPRESSION | VMOD_CAP_SAVE_SETTINGS;
        callbacks.context = this;
        callbacks.set_trick_access = [](void*, uint32_t) -> vmod_status { return VMOD_OK; };
        callbacks.subscribe = subscribe;
        callbacks.add_button = add;
        callbacks.register_menu_art = [](void*, const vmod_menu_artwork* image, uint32_t* output) -> vmod_status {
            const std::string_view resource(image->resource.data, image->resource.size);
            if (resource == "ui/player.png") {
                CHECK(image->width == 50 && image->height == 50);
                *output = VMOD_MENU_ART_RESOURCE;
            } else if (resource == "ui/discord.png") {
                CHECK(image->width == 64 && image->height == 48);
                *output = VMOD_MENU_ART_RESOURCE + 2;
            } else {
                CHECK(resource == "ui/player-opacity.png" && image->width == 64 && image->height == 64);
                *output = VMOD_MENU_ART_RESOURCE + 1;
            }
            return VMOD_OK;
        };
        callbacks.add_menu_entry = [](void* context, const vmod_menu_entry* entry, vmod_callback callback,
                                      void* data, vmod_token* token) -> vmod_status {
            CHECK(entry);
            if (entry->screen == VMOD_MENU_SCREEN_MAIN && entry->artwork) {
                auto& host = *static_cast<Host*>(context);
                CHECK(entry->position == 0 && entry->artwork == VMOD_MENU_ART_RESOURCE + 2);
                CHECK(std::string_view(entry->label.data, entry->label.size) == "Discord");
                host.community = callback;
                *token = host.next_token++;
                host.registrations[*token] = true;
                return VMOD_OK;
            }
            if (entry->screen == VMOD_MENU_SCREEN_MAIN) {
                CHECK(entry->position == 1 && entry->artwork == 0);
                return add(context, entry->id, entry->label, callback, data, token);
            }
            CHECK(entry->screen == VMOD_MENU_SCREEN_OPTIONS && entry->position == 2
                && entry->artwork == VMOD_MENU_ART_RESOURCE + 1);
            auto& host = *static_cast<Host*>(context);
            ++host.entry_attempts;
            if (host.fail_button) return VMOD_LIMIT;
            host.open_opacity = callback;
            host.opacity_context = data;
            *token = host.next_token++;
            host.entries[*token] = {entry->screen, {entry->label.data, entry->label.size}};
            host.registrations[*token] = true;
            return VMOD_OK;
        };
        callbacks.get_setting = [](void* context, vmod_string key, char* output, uint32_t capacity, uint32_t* size) -> vmod_status {
            const auto& host = *static_cast<Host*>(context);
            const std::string_view name(key.data, key.size);
            const auto* value = name == "free-roam-opacity" ? &host.free_roam_opacity
                : name == "hunter-opacity" ? &host.hunter_opacity
                : name == "fade-nearby-players" ? &host.fade_nearby
                : name == "exclude-pursuers-from-nearby-fade" && host.exclude_pursuers ? &*host.exclude_pursuers : nullptr;
            if (!value) return VMOD_NOT_FOUND;
            *size = static_cast<uint32_t>(value->size() + 1);
            if (capacity < *size) return VMOD_BUFFER_TOO_SMALL;
            std::copy_n(value->c_str(), *size, output);
            return VMOD_OK;
        };
        callbacks.save_settings = [](void* context, vmod_string changes) -> vmod_status {
            auto& host = *static_cast<Host*>(context);
            host.last_save.assign(changes.data, changes.size);
            if (host.fail_save) return VMOD_NOT_SUPPORTED;
            if (host.last_save == R"({"hunter-opacity":"73"})") host.hunter_opacity = "73";
            else if (host.last_save == R"({"fade-nearby-players":true})") host.fade_nearby = "true";
            else if (host.last_save == R"({"exclude-pursuers-from-nearby-fade":false})") host.exclude_pursuers = "false";
            else CHECK(false);
            return VMOD_OK;
        };
        callbacks.show_menu_page = [](void*, const vmod_menu_page*) -> vmod_status { return VMOD_OK; };
        callbacks.show_styled_menu_page = page;
        callbacks.get_menu_surface = menu_surface;
        callbacks.get_menu_language = [](void* context, char* language) -> vmod_status {
            const auto& host = *static_cast<Host*>(context);
            if (host.language_status == VMOD_OK) std::copy(host.language.begin(), host.language.end(), language);
            return host.language_status;
        };
        callbacks.resource_path = resource_path;
        callbacks.remove = remove;
        callbacks.show_message = message;
        callbacks.get_scene_frame = [](void*, vmod_scene_frame*) -> vmod_status { return VMOD_NOT_FOUND; };
        callbacks.get_scene_mesh = [](void*, uint32_t, vmod_scene_mesh*) -> vmod_status { return VMOD_NOT_FOUND; };
        callbacks.request_scene = [](void*, uint64_t, uint32_t, vmod_string, vmod_token*) -> vmod_status { return VMOD_OK; };
        callbacks.poll_scene = [](void*, vmod_token, uint32_t*) -> vmod_status { return VMOD_OK; };
        callbacks.set_scene_control = [](void*, uint64_t, uint32_t) -> vmod_status { return VMOD_OK; };
        callbacks.draw_scene = [](void*, const vmod_scene_draw*) -> vmod_status { return VMOD_OK; };
        callbacks.get_scene_actor = [](void*, vmod_scene_actor*) -> vmod_status { return VMOD_NOT_FOUND; };
        callbacks.scene_actor_action = [](void*, uint64_t, uint32_t) -> vmod_status { return VMOD_OK; };
        callbacks.set_scene_camera = [](void*, uint64_t, const double*) -> vmod_status { return VMOD_OK; };
        callbacks.set_tutorial_suppression = [](void*, uint32_t) -> vmod_status { return VMOD_OK; };
        return callbacks;
    }
};

class Library {
public:
    explicit Library(const wchar_t* path) : handle_(LoadLibraryExW(path, nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        CHECK(handle_);
    }
    ~Library() { FreeLibrary(handle_); }
    template<class Function>
    Function function(const char* name) const {
        const auto pointer = GetProcAddress(handle_, name);
        CHECK(pointer);
        return std::bit_cast<Function>(pointer);
    }
private:
    HMODULE handle_;
};

}

int wmain(int argc, wchar_t** argv) {
    if (argc != 3) return 2;
    try {
        resource_root = argv[2];
        Library library(argv[1]);
        const auto start = library.function<vmod_start_fn>("vmod_start");
        const auto stop = library.function<vmod_stop_fn>("vmod_stop");
        Host host;
        auto api = host.table();
        CHECK(start(nullptr) == VMOD_NOT_SUPPORTED);
        api.size = 8;
        CHECK(start(&api) == VMOD_NOT_SUPPORTED);
        api = host.table();
        api.capabilities &= ~VMOD_CAP_MENU_LAYOUT;
        CHECK(start(&api) == VMOD_NOT_SUPPORTED);
        api = host.table();
        api.capabilities &= ~VMOD_CAP_TUTORIAL_SUPPRESSION;
        CHECK(start(&api) == VMOD_NOT_SUPPORTED);
        api = host.table();
        api.size = offsetof(vmod_api, set_tutorial_suppression);
        CHECK(start(&api) == VMOD_NOT_SUPPORTED);
        api = host.table();
        api.set_tutorial_suppression = nullptr;
        CHECK(start(&api) == VMOD_NOT_SUPPORTED);
        api = host.table();
        api.capabilities &= ~VMOD_CAP_TRICK_ACCESS;
        CHECK(start(&api) == VMOD_NOT_SUPPORTED);
        api = host.table();
        api.size = offsetof(vmod_api, set_trick_access);
        CHECK(start(&api) == VMOD_NOT_SUPPORTED);
        api = host.table();
        api.set_trick_access = nullptr;
        CHECK(start(&api) == VMOD_NOT_SUPPORTED);
        api = host.table();
        host.fail_button = true;
        CHECK(start(&api) == VMOD_LIMIT && host.registrations.empty());
        host.fail_button = false;
        CHECK(start(&api) == VMOD_OK);
        CHECK(start(&api) == VMOD_DUPLICATE);
        CHECK(host.community && host.community != host.search);
        CHECK(host.registrations.size() == 4);
        CHECK(host.entry_title(VMOD_MENU_SCREEN_MAIN) == "Multiplayer");
        CHECK(host.entry_title(VMOD_MENU_SCREEN_OPTIONS) == "Player opacity");
        const auto attempts = host.entry_attempts;
        for (unsigned i = 0; i < 10; ++i) host.frame(host.frame_context, nullptr);
        CHECK(host.entry_attempts == attempts);
        host.language = {'r', 'u', 's', 0, 0};
        host.surface.screen = VMOD_MENU_SCREEN_OPTIONS;
        host.frame(host.frame_context, nullptr);
        CHECK(host.entry_title(VMOD_MENU_SCREEN_MAIN) == "Multiplayer");
        CHECK(host.entry_title(VMOD_MENU_SCREEN_OPTIONS) == "Прозрачность игроков");
        host.surface.screen = VMOD_MENU_SCREEN_MAIN;
        api.capabilities &= ~VMOD_CAP_TRICK_ACCESS;
        CHECK(start(&api) == VMOD_NOT_SUPPORTED);
        api = host.table();
        api.size = offsetof(vmod_api, set_trick_access);
        CHECK(start(&api) == VMOD_NOT_SUPPORTED);
        api = host.table();
        api.set_trick_access = nullptr;
        CHECK(start(&api) == VMOD_NOT_SUPPORTED);
        api = host.table();
        host.fail_button = true;
        host.frame(host.frame_context, nullptr);
        CHECK(host.entries.size() == 2 && host.entry_title(VMOD_MENU_SCREEN_MAIN) == "Multiplayer");
        host.fail_button = false;
        Sleep(275);
        host.frame(host.frame_context, nullptr);
        CHECK(host.entries.size() == 2 && host.entry_title(VMOD_MENU_SCREEN_MAIN) == "Мультиплеер");
        CHECK(host.registrations.size() == 4);
        host.language_status = VMOD_NOT_FOUND;
        host.frame(host.frame_context, nullptr);
        CHECK(host.entry_title(VMOD_MENU_SCREEN_MAIN) == "Мультиплеер");
        host.language_status = VMOD_OK;
        host.language = {'e', 'n', 'g', 0, 0};
        host.frame(host.frame_context, nullptr);
        CHECK(host.entries.size() == 2 && host.entry_title(VMOD_MENU_SCREEN_MAIN) == "Multiplayer");

        host.surface.screen = VMOD_MENU_SCREEN_OPTIONS;
        host.open_opacity(host.opacity_context);
        host.frame(host.frame_context, nullptr);
        CHECK(host.title == "Player opacity" && host.control("60").kind == VMOD_MENU_EDIT);
        host.choose_art(VMOD_MENU_ART_DROPDOWN);
        host.frame(host.frame_context, nullptr);
        host.choose("Hunter");
        host.frame(host.frame_context, nullptr);
        host.fail_save = true;
        host.choose("100", "73");
        host.frame(host.frame_context, nullptr);
        CHECK(host.hunter_opacity == "100" && host.control("Could not save player opacity settings.").kind == VMOD_MENU_LABEL);
        host.fail_save = false;
        host.choose("100", "73");
        host.frame(host.frame_context, nullptr);
        CHECK(host.hunter_opacity == "73" && host.control("73").kind == VMOD_MENU_EDIT);
        CHECK(std::ranges::none_of(host.controls, [](const auto& control) { return control.text == "Exclude hunters and infected"; }));
        const auto checkbox = std::ranges::find_if(host.controls, [](const auto& control) {
            return control.kind == VMOD_MENU_BUTTON && control.text.empty() && control.y == .485f;
        });
        CHECK(checkbox != host.controls.end());
        host.menu(host.menu_context, checkbox->action, {});
        host.frame(host.frame_context, nullptr);
        CHECK(host.fade_nearby == "true" && host.control("X").kind == VMOD_MENU_BUTTON);
        const auto exclude_row = host.control("Exclude hunters and infected").y;
        const auto exclude_checkbox = std::ranges::find_if(host.controls, [&](const auto& control) {
            return control.kind == VMOD_MENU_BUTTON && control.text == "X" && control.y == exclude_row;
        });
        CHECK(exclude_checkbox != host.controls.end());
        host.menu(host.menu_context, exclude_checkbox->action, {});
        host.frame(host.frame_context, nullptr);
        CHECK(host.exclude_pursuers == "false");
        host.menu(host.menu_context, static_cast<uint32_t>(VMOD_MENU_BACK), {});
        host.frame(host.frame_context, nullptr);
        CHECK(host.controls.empty());
        host.surface.screen = VMOD_MENU_SCREEN_MAIN;

        host.frame(host.frame_context, nullptr);
        CHECK(host.controls.empty());
        host.search(host.search_context);
        host.frame(host.frame_context, nullptr);
        host.frame(host.frame_context, nullptr);
        CHECK(host.title == "Multiplayer");
        CHECK(host.control("Sign in with Discord").kind == VMOD_MENU_BUTTON);
        CHECK(host.artwork(VMOD_MENU_ART_RESOURCE + 2).kind == VMOD_MENU_LABEL);
        CHECK(std::ranges::none_of(host.controls, [](const auto& item) { return item.kind == VMOD_MENU_EDIT; }));
        const auto servers_id = host.page_flags >> VMOD_MENU_PAGE_ID_SHIFT;
        CHECK(servers_id != 0);
        const auto& back = host.artwork(VMOD_MENU_ART_BACK);
        CHECK(back.x == .085f && back.y == .90f && back.height == 128.f);
        host.surface.width = 1024.f;
        host.frame(host.frame_context, nullptr);
        CHECK((host.page_flags >> VMOD_MENU_PAGE_ID_SHIFT) == servers_id);
        host.menu(host.menu_context, 0, {});
        host.title.clear();
        host.controls.clear();
        host.frame(host.frame_context, nullptr);
        CHECK(host.controls.empty());
        host.search(host.search_context);
        host.frame(host.frame_context, nullptr);
        host.frame(host.frame_context, nullptr);
        CHECK(host.title == "Multiplayer");
        stop();
        CHECK(host.controls.empty());
        stop();
        CHECK(host.registrations.empty());
        CHECK(start(&api) == VMOD_OK);
        host.surface.screen = VMOD_MENU_SCREEN_OPTIONS;
        host.open_opacity(host.opacity_context);
        host.frame(host.frame_context, nullptr);
        CHECK(host.control("60").kind == VMOD_MENU_EDIT && host.control("X").kind == VMOD_MENU_BUTTON);
        host.choose_art(VMOD_MENU_ART_DROPDOWN);
        host.frame(host.frame_context, nullptr);
        host.choose("Hunter");
        host.frame(host.frame_context, nullptr);
        CHECK(host.control("73").kind == VMOD_MENU_EDIT);
        stop();
        CHECK(host.registrations.empty());
        host.language = {'r', 'u', 's', 0, 0};
        CHECK(start(&api) == VMOD_OK);
        CHECK(host.entries.size() == 2 && host.entry_title(VMOD_MENU_SCREEN_MAIN) == "Мультиплеер");
        stop();
        CHECK(host.registrations.empty() && host.entries.empty());
#ifdef VMOD_CAP_SCENE_BEFORE_DRAW
        api.capabilities |= VMOD_CAP_LOCAL_POSE;
        CHECK(start(&api) == VMOD_OK);
        CHECK(host.registrations.size() == 4 && host.entries.size() == 2 && !host.before_draw);
        stop();
        CHECK(host.registrations.empty());
        api.capabilities |= VMOD_CAP_SCENE_BEFORE_DRAW;
        CHECK(start(&api) == VMOD_OK);
        CHECK(host.registrations.size() == 5 && host.entries.size() == 2 && host.before_draw);
        const vmod_event draw{sizeof(vmod_event), VMOD_EVENT_SCENE_BEFORE_DRAW, 1, 1};
        host.before_draw(host.frame_context, &draw);
        stop();
        CHECK(host.registrations.empty());
#endif
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}