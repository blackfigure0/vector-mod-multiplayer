#include "ui/menu/panel.hpp"
#include "ui/menu/panel_text.hpp"
#include "debug/debug_play_run.hpp"
#include "debug/debug_companion.hpp"
#include "../test.hpp"

#include <algorithm>
#include <filesystem>
#include <limits>

using namespace multiplayer;

namespace {

vmod::Localization shipped_locales;

void companions_keep_their_match_when_the_same_lobby_leader_waits_outside() {
    Json own{{"lobby", {{"id", 3}, {"activity", 5}, {"playing", true}}},
        {"game", {{"player", 2}, {"activity", 5}, {"activity_generation", 8}, {"match_activity_generation", 8}, {"node", "local"}}}};
    auto target = own;
    for (const auto activity : {0, 1}) {
        target["game"]["activity"] = activity;
        CHECK(DebugCompanion::keeps_lobby_match(own, target));
    }
    target["game"]["node"] = "other";
    CHECK(!DebugCompanion::keeps_lobby_match(own, target));
    target["game"]["node"] = "local";
    target["lobby"]["id"] = 4;
    CHECK(!DebugCompanion::keeps_lobby_match(own, target));
    target["lobby"]["id"] = 3;
    own["lobby"]["playing"] = false;
    CHECK(!DebugCompanion::keeps_lobby_match(own, target));
    own["lobby"]["playing"] = true;
    own["game"]["activity"] = 1;
    CHECK(!DebugCompanion::keeps_lobby_match(own, target));
    own["game"]["activity"] = 5;
    own["game"]["activity_generation"] = 9;
    CHECK(!DebugCompanion::keeps_lobby_match(own, target));
    own["game"]["activity_generation"] = 8;
    own["game"]["match_activity_generation"] = 0;
    CHECK(!DebugCompanion::keeps_lobby_match(own, target));
    own["game"]["match_activity_generation"] = 8;
    own["lobby"]["activity"] = 6;
    CHECK(!DebugCompanion::keeps_lobby_match(own, target));
    own["lobby"]["activity"] = 5;
    own["game"]["player"] = 0;
    CHECK(!DebugCompanion::keeps_lobby_match(own, target));
    own["game"]["player"] = 2;
    target["lobby"] = nullptr;
    CHECK(!DebugCompanion::keeps_lobby_match(own, target));
}

void debug_play_runs_preserve_results_and_recognize_same_scene_restarts() {
    DebugPlayRun run;
    run.observe({}, 1, 0, false);
    CHECK(run.id() == 0 && run.level().empty());
    run.observe("DOWNTOWN_STORY_02.xml", 10, 0, true);
    run.observe("DOWNTOWN_STORY_02.xml", 10, 120, true);
    run.observe("DOWNTOWN_STORY_02.xml", 10, 120, false);
    run.observe("DOWNTOWN_STORY_02.xml", 10, 120, true);
    CHECK(run.id() == 1);
    run.observe({}, 11, 0, false);
    CHECK(run.id() == 1 && run.level() == "DOWNTOWN_STORY_02.xml");
    run.observe("DOWNTOWN_STORY_02.xml", 10, 0, true);
    CHECK(run.id() == 2);
    run.observe("DOWNTOWN_STORY_02.xml", 10, 30, true);
    CHECK(run.id() == 2);
    run.observe("DOWNTOWN_STORY_02.xml", 12, 0, true);
    CHECK(run.id() == 3);
    run.observe("DOWNTOWN_STORY_03.xml", 12, 0, true);
    CHECK(run.id() == 4 && run.level() == "DOWNTOWN_STORY_03.xml");
}

struct MenuHost {
    struct Control {
        std::string text;
        std::uint32_t action;
        std::uint32_t artwork;
        std::uint32_t flags;
        std::uint32_t kind;
        std::uint32_t color;
        float y, height, x, width, font_size;
    };

    std::string title;
    std::vector<Control> controls;
    vmod_menu_callback callback{};
    void* userdata{};
    unsigned shows = 0;
    uint32_t page_flags{};
    vmod_menu_surface surface{VMOD_MENU_SCREEN_MAIN, 1360.f, 768.f};
    std::array<char, 5> language{'e', 'n', 'g', 0, 0};

    vmod_api api() {
        vmod_api result{};
        result.abi_version = VMOD_ABI_VERSION;
        result.size = sizeof(result);
        result.context = this;
        result.capabilities = VMOD_CAP_MENU_LAYOUT | VMOD_CAP_MENU_PAGE | VMOD_CAP_MENU_EDIT_ON_CLICK;
        result.register_menu_art = [](void*, const vmod_menu_artwork* image, uint32_t* output) -> vmod_status {
            const std::string_view resource(image->resource.data, image->resource.size);
            CHECK(resource == "ui/player.png" || resource == "ui/discord.png");
            *output = VMOD_MENU_ART_RESOURCE + (resource == "ui/discord.png" ? 1 : 0);
            return VMOD_OK;
        };
        result.get_menu_surface = [](void* context, vmod_menu_surface* surface) -> vmod_status {
            *surface = static_cast<MenuHost*>(context)->surface;
            return VMOD_OK;
        };
        result.get_menu_language = [](void* context, char* language) -> vmod_status {
            std::ranges::copy(static_cast<MenuHost*>(context)->language, language);
            return VMOD_OK;
        };
        result.show_styled_menu_page = [](void* context, const vmod_styled_menu_page* page) -> vmod_status {
            auto& host = *static_cast<MenuHost*>(context);
            ++host.shows;
            host.controls.clear();
            host.title.clear();
            if (!page) return VMOD_OK;
            host.page_flags = page->flags;
            host.title.assign(page->title.data, page->title.size);
            host.callback = page->callback;
            host.userdata = page->userdata;
            for (const auto& control : std::span(page->controls, page->count))
                host.controls.push_back({{control.text.data, control.text.size}, control.action, control.artwork, control.flags, control.kind, control.rgba,
                                         control.y, control.height, control.x, control.width, control.font_size});
            return VMOD_OK;
        };
        return result;
    }

    bool contains(std::string_view text) const {
        return std::ranges::any_of(controls, [&](const auto& control) { return control.text.find(text) != std::string::npos; });
    }

    void choose(std::string_view text) {
        const auto control = std::ranges::find(controls, text, &Control::text);
        CHECK(control != controls.end());
        callback(userdata, control->action, {});
    }

    void choose_row(std::string_view prefix) {
        const auto control = std::ranges::find_if(controls, [prefix](const auto& value) { return value.action && value.text.starts_with(prefix); });
        CHECK(control != controls.end() && control->action);
        callback(userdata, control->action, {});
    }

    void edit(std::string_view text) {
        const auto control = std::ranges::find(controls, VMOD_MENU_EDIT, &Control::kind);
        CHECK(control != controls.end());
        callback(userdata, control->action, vmod::view(text));
    }

    const Control& artwork(std::uint32_t value) const {
        const auto control = std::ranges::find(controls, value, &Control::artwork);
        CHECK(control != controls.end());
        return *control;
    }

    void choose_artwork(std::uint32_t value) {
        callback(userdata, artwork(value).action, {});
    }
};

Json directory() {
    return Json::array({{{"id", "waw-1"}, {"name", "Warsaw Hunter"}, {"region", "eu"}, {"mode", "hunter"},
                         {"players", 0}, {"capacity", 8}, {"ping_ms", 50.}}});
}

void directory_remains_visible_until_a_server_is_selected() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    panel.open(false, true);
    panel.online_nodes(directory());
    for (unsigned frame = 0; frame < 10; ++frame) {
        panel.show(Notice::select_server, {}, false, true);
        CHECK(host.title == "Online servers");
        CHECK(host.contains("Warsaw Hunter"));
        CHECK(!host.contains("Please wait…"));
        CHECK(panel.selected_online_node() == "waw-1");
    }
    host.choose("Refresh");
    CHECK(panel.poll() == PanelAction::refresh_online);
    panel.show(Notice::loading_servers, {}, false, true);
    CHECK(host.title == "Online servers");
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    CHECK(panel.poll() == PanelAction::select_online);
    panel.show(Notice::submission_failed, {}, false, true);
    CHECK(host.title == "Online servers" && panel.selected_online_node() == "waw-1");
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    CHECK(panel.poll() == PanelAction::select_online);
    panel.submitted(PanelAction::select_online);
    panel.show(Notice::connecting, {}, false, true);
    CHECK(host.contains("Please wait…"));
    panel.online_nodes(directory());
    panel.show(Notice::connecting, {}, false, true);
    CHECK(host.contains("Please wait…") && !host.contains("Warsaw Hunter"));
    panel.show(Notice::connected, {}, true, true);
    CHECK(host.contains("Sign out"));
    panel.show(Notice::disconnected, {}, false, false);
    CHECK(host.title == "Multiplayer");
}

void server_heading_signals_loading_once_and_returns_to_idle_after_refresh() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    panel.open(false, true);
    const auto show = [&](Notice status, double now) { panel.show(status, {}, false, true, {}, 0, now); };
    show(Notice::loading_servers, 0.);
    CHECK(host.title == "Online servers" && host.contains("Servers…"));
    CHECK(!host.contains("No compatible servers are available."));
    CHECK(host.artwork(VMOD_MENU_ART_FORWARD).flags & VMOD_MENU_DISABLED);
    CHECK(std::ranges::find(host.controls, "Automatic", &MenuHost::Control::text)->flags & VMOD_MENU_DISABLED);

    panel.online_nodes(directory());
    show(Notice::none, 1.);
    CHECK(host.controls.front().text == "Servers");
    const auto idle = host.controls.front();
    host.choose("Refresh");
    CHECK(panel.poll() == PanelAction::refresh_online);
    const auto connect = host.artwork(VMOD_MENU_ART_FORWARD).action;
    const auto check_frame = [&](double now, std::string_view heading) {
        show(Notice::loading_servers, now);
        const auto& header = host.controls.front();
        CHECK(header.text == heading && header.action == 0 && header.kind == VMOD_MENU_LABEL);
        CHECK(header.x == idle.x && header.y == idle.y && header.font_size == idle.font_size && header.color == idle.color);
        CHECK(host.contains("Warsaw Hunter") && host.artwork(VMOD_MENU_ART_FORWARD).action == connect);
        CHECK(!host.contains("Refreshing online servers") && !host.contains("Loading online servers"));
    };
    check_frame(2., "Servers…");
    const auto loading_shows = host.shows;
    for (unsigned frame = 1; frame < 60; ++frame) check_frame(2. + frame / 60., "Servers…");
    CHECK(host.shows == loading_shows);
    host.language = {'r', 'u', 's', 0, 0};
    check_frame(3., "Серверы…");
    panel.online_nodes(directory());
    show(Notice::none, 3.125);
    CHECK(host.controls.front().text == "Серверы");
    check_frame(4., "Серверы…");
    show(Notice::submission_failed, 4.25);
    CHECK(!host.contains("Серверы…"));
    CHECK(host.controls.back().color == 0xffb1a8ff);
}

void server_directory_submits_only_new_visible_content() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    panel.open(false, true);
    panel.online_nodes(directory());
    const auto show = [&](double now) { panel.show(Notice::none, {}, false, true, {}, 0, now); };

    show(0.);
    CHECK(host.shows == 1);
    for (unsigned frame = 1; frame <= 120; ++frame) show(frame / 60.);
    panel.online_nodes(directory(), 2.);
    show(2.);
    CHECK(host.shows == 1);
    CHECK(host.contains("Warsaw Hunter"));

    host.surface.width = 1024.f;
    show(2.1);
    CHECK(host.shows == 2);
    auto nodes = directory();
    nodes.front()["ping_ms"] = 32.;
    panel.online_nodes(std::move(nodes), 2.2);
    show(2.2);
    CHECK(host.shows == 3 && host.contains("32 ms"));

    const auto connect = host.artwork(VMOD_MENU_ART_FORWARD).action;
    panel.discard_actions();
    show(2.3);
    CHECK(host.shows == 4 && host.artwork(VMOD_MENU_ART_FORWARD).action != connect);
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    CHECK(panel.poll() == PanelAction::select_online);
}

void empty_directory_shows_an_empty_state_and_allows_cancellation() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    panel.open(false, true);
    panel.online_nodes(Json::array());
    panel.show(Notice::select_server, {}, false, true);
    CHECK(host.title == "Online servers");
    CHECK(host.contains("No compatible servers are available."));
    CHECK(host.artwork(VMOD_MENU_ART_FORWARD).flags & VMOD_MENU_DISABLED);
    host.choose_artwork(VMOD_MENU_ART_BACK);
    CHECK(panel.poll() == PanelAction::cancel_online);
    panel.show(Notice::none, {}, false, false);
    CHECK(host.title == "Multiplayer");
    panel.online_nodes(directory());
    panel.show(Notice::disconnected, {}, false, false);
    CHECK(host.title == "Multiplayer");
}

void online_automatic_choice_can_be_cancelled_and_connected_status_uses_server_totals() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    panel.open(false, true);
    panel.online_nodes(directory());
    panel.show(Notice::none, {}, false, true);
    host.choose("Automatic");
    CHECK(panel.poll() == PanelAction::automatic_online);
    panel.show(Notice::submission_failed, {}, false, true);
    CHECK(host.title == "Online servers");
    host.choose("Automatic");
    CHECK(panel.poll() == PanelAction::automatic_online);
    panel.submitted(PanelAction::automatic_online);
    panel.show(Notice::finding_server, {}, false, true);
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    CHECK(panel.poll() == PanelAction::cancel_online);

    OnlineConnectionSummary server{"waw-1", "Warsaw", false, 34, 5, 8};
    panel.show(Notice::connected, {}, true, true, server);
    CHECK(host.contains("Warsaw · 34 ms · 5/8 players"));
    server.connected_players.reset();
    server.ping_ms.reset();
    panel.show(Notice::connected, {}, true, true, server);
    CHECK(host.contains("Ping unavailable") && host.contains("Player count unavailable"));
    CHECK(!host.contains("0/8"));
}

void lobby_name_is_validated_before_create() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    panel.open(true, true);
    const auto show = [&] { panel.show(Notice::connected, {}, true, true); };
    show();
    host.choose("Lobbies");
    panel.poll();
    panel.take_lobby_command();
    show();
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    panel.poll();
    show();
    CHECK(host.title == "Create lobby");
    std::string unicode_name;
    for (unsigned index = 0; index < 24; ++index) unicode_name += "\xD0\xAF";
    host.edit(unicode_name);
    panel.poll();
    show();
    CHECK(!(host.artwork(VMOD_MENU_ART_FORWARD).flags & VMOD_MENU_DISABLED));
    host.edit(unicode_name + "\xD0\xAF");
    panel.poll();
    show();
    CHECK(host.artwork(VMOD_MENU_ART_FORWARD).flags & VMOD_MENU_DISABLED);
    for (const auto& value : {std::string(25, 'A'), std::string("   "), std::string("Bad\nName")}) {
        host.edit(value);
        panel.poll();
        show();
        CHECK(host.artwork(VMOD_MENU_ART_FORWARD).flags & VMOD_MENU_DISABLED);
        host.choose_artwork(VMOD_MENU_ART_FORWARD);
        CHECK(panel.poll() == PanelAction::none);
    }
    host.edit("  Valid lobby  ");
    panel.poll();
    show();
    CHECK(!(host.artwork(VMOD_MENU_ART_FORWARD).flags & VMOD_MENU_DISABLED));
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    CHECK(panel.poll() == PanelAction::lobby_command);
    CHECK(panel.take_lobby_command().at("settings").at("name") == "Valid lobby");
}

void lobby_map_picker_mouse_back_keeps_the_editor_and_escape_dismisses_it() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    panel.open(true, true);
    const auto show = [&] { panel.show(Notice::connected, {}, true, true); };
    show();
    host.choose("Lobbies");
    CHECK(panel.poll() == PanelAction::lobby_command);
    panel.take_lobby_command();
    show();
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    CHECK(panel.poll() == PanelAction::none);
    show();
    host.choose_row("Level ");
    CHECK(panel.poll() == PanelAction::none);
    show();
    CHECK(host.title == "Choose start level");
    host.choose_artwork(VMOD_MENU_ART_BACK);
    CHECK(panel.poll() == PanelAction::none);
    show();
    CHECK(host.title == "Create lobby");
    host.choose_row("Level ");
    CHECK(panel.poll() == PanelAction::none);
    show();
    host.callback(host.userdata, VMOD_MENU_BACK, {});
    CHECK(panel.poll() == PanelAction::none && !panel.visible());
    CHECK(panel.take_lobby_command().is_null());
}

void delayed_directory_does_not_open_the_menu_during_a_level() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    panel.open(false, true);
    panel.show(Notice::connecting, {}, false, true);
    host.choose_artwork(VMOD_MENU_ART_BACK);
    CHECK(panel.poll() == PanelAction::none);
    const auto shows = host.shows;
    panel.online_nodes(directory());
    panel.show(Notice::select_server, {}, false, true);
    CHECK(host.shows == shows);
    panel.open(false, true);
    panel.show(Notice::none, {}, false, true);
    CHECK(host.title == "Online servers");
}

Json player_lobby() {
    return {{"id", 3}, {"name", "Practice"}, {"mode", "team"}, {"route", "single"}, {"level", levels()[0]},
        {"capacity", 8}, {"players", 1}, {"invite_only", false}, {"playing", false}, {"settings_revision", 2},
        {"owner", 7}, {"members", Json::array({{{"player", 7}, {"nickname", "Host"}, {"ready", false}}})}};
}

void lobby_start_control_uses_ready_population_without_enrolling_the_owner() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    auto lobby = player_lobby();
    lobby["members"].push_back({{"player", 8}, {"nickname", "Ready one"}, {"ready", true}});
    lobby["members"].push_back({{"player", 9}, {"nickname", "Ready two"}, {"ready", true}});
    panel.lobby_message({{"type", "lobby_state"}, {"lobby", lobby}});
    panel.open(true, false);
    const auto show = [&] { panel.show(Notice::none, {}, true, true, {}, 7); };
    show();
    CHECK(!(host.artwork(VMOD_MENU_ART_FORWARD).flags & VMOD_MENU_DISABLED));
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    CHECK(panel.poll() == PanelAction::lobby_command);
    CHECK(panel.take_lobby_command().at("type") == "lobby_start");
    lobby["members"][2]["ready"] = false;
    panel.lobby_message({{"type", "lobby_state"}, {"lobby", lobby}});
    show();
    CHECK(host.artwork(VMOD_MENU_ART_FORWARD).flags & VMOD_MENU_DISABLED);
    lobby["members"][0]["ready"] = true;
    panel.lobby_message({{"type", "lobby_state"}, {"lobby", lobby}});
    show();
    CHECK(!(host.artwork(VMOD_MENU_ART_FORWARD).flags & VMOD_MENU_DISABLED));
}

void lobby_menu_creates_a_group_and_exposes_authorized_controls() {
    MenuHost host;
    host.surface = {VMOD_MENU_SCREEN_MAIN, 1024.f, 768.f};
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.open(true, false);
    const auto show = [&] { panel.show(Notice::none, {}, true, true, {}, 7); };
    show();
    host.choose("Lobbies");
    CHECK(panel.poll() == PanelAction::lobby_command);
    const auto list = panel.take_lobby_command();
    CHECK(list.at("type") == "lobby_list");
    panel.lobby_message({{"type", "lobby_directory"}, {"lobbies", Json::array()}, {"lobby", nullptr},
        {"lobby_request", list.at("lobby_request")}});
    show();
    CHECK(host.contains("No public lobbies are available."));
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    CHECK(panel.poll() == PanelAction::none);
    show();
    CHECK(host.title == "Create lobby" && host.contains("Capacity 8") && host.contains("Public"));
    CHECK(host.contains("Match duration") && host.contains("5 min"));
    for (const auto& [current, next] : {std::pair{"5 min", "10 min"}, std::pair{"10 min", "2 min"},
                                        std::pair{"2 min", "5 min"}}) {
        host.choose(current);
        CHECK(panel.poll() == PanelAction::none);
        show();
        CHECK(host.contains(next));
    }
    host.choose("Public");
    CHECK(panel.poll() == PanelAction::none);
    show();
    CHECK(host.contains("Invite only"));
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    CHECK(panel.poll() == PanelAction::lobby_command);
    const auto create = panel.take_lobby_command();
    CHECK(create.at("type") == "lobby_create" && create.at("settings").at("invite_only") == true);
    CHECK(create.at("settings").at("duration_seconds") == 300);
    auto lobby = player_lobby();
    lobby["invite_only"] = true;
    lobby["invite_code"] = "ABCDEFGH";
    lobby["duration_seconds"] = 120;
    panel.lobby_message({{"type", "lobby_state"}, {"lobby", lobby}, {"lobby_request", create.at("lobby_request")}});
    show();
    CHECK(host.title == "Practice" && host.contains("Host (You)") && host.contains("Owner \u00b7 Not ready"));
    CHECK(std::ranges::count(host.controls, VMOD_MENU_ART_RESOURCE, &MenuHost::Control::artwork) == 1);
    host.choose("Lobby code");
    CHECK(panel.poll() == PanelAction::none);
    show();
    CHECK(host.contains("ABCD-EFGH"));
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    CHECK(panel.poll() == PanelAction::lobby_command);
    const auto copy = panel.take_lobby_command();
    CHECK(copy.at("type") == "lobby_copy_code" && copy.at("code") == "ABCDEFGH");
    host.choose_artwork(VMOD_MENU_ART_BACK);
    CHECK(panel.poll() == PanelAction::none);
    show();
    host.choose("Ready");
    CHECK(panel.poll() == PanelAction::lobby_command);
    const auto ready = panel.take_lobby_command();
    CHECK(ready.at("type") == "lobby_ready" && ready.at("settings_revision") == 2 && ready.at("ready") == true);
    host.choose("Lobby settings");
    CHECK(panel.poll() == PanelAction::none);
    show();
    CHECK(host.title == "Lobby settings");
    CHECK(host.contains("2 min"));
    host.choose("2 min");
    CHECK(panel.poll() == PanelAction::none);
    show();
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    CHECK(panel.poll() == PanelAction::lobby_command);
    const auto edit = panel.take_lobby_command();
    CHECK(edit.at("type") == "lobby_edit" && edit.at("lobby") == 3 && edit.at("settings").size() == 7);
    CHECK(edit.at("settings").at("invite_only") == true && edit.at("settings").at("duration_seconds") == 300);
}

void lobby_code_input_normalizes_case_and_separators() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    panel.open(true, true);
    const auto show = [&] { panel.show(Notice::none, {}, true, true, {}, 8); };
    show();
    host.choose("Lobbies");
    CHECK(panel.poll() == PanelAction::lobby_command);
    show();
    host.choose("Join by code");
    CHECK(panel.poll() == PanelAction::none);
    CHECK(panel.take_clipboard_request() && !panel.take_clipboard_request());
    panel.paste_lobby_code("unrelated clipboard text");
    show();
    CHECK(host.artwork(VMOD_MENU_ART_FORWARD).flags & VMOD_MENU_DISABLED);
    CHECK(host.artwork(VMOD_MENU_ART_FORWARD).flags & VMOD_MENU_ACCEPTS_DRAFT);
    host.edit("short");
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    CHECK(panel.poll() == PanelAction::none);
    panel.paste_lobby_code("abcd-efgh");
    show();
    CHECK(host.contains("ABCD-EFGH"));
    panel.paste_lobby_code("unrelated clipboard text");
    show();
    CHECK(host.contains("ABCD-EFGH"));
    host.edit(" jklm-npqr ");
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    CHECK(panel.poll() == PanelAction::lobby_command);
    const auto join = panel.take_lobby_command();
    CHECK(join.at("type") == "online_resolve_lobby_code" && join.at("code") == "JKLMNPQR");
    CHECK(join.at("lobby_request") != 0);
    show();
    const auto flags = host.artwork(VMOD_MENU_ART_FORWARD).flags;
    CHECK(flags & VMOD_MENU_DISABLED);
    CHECK(!(flags & VMOD_MENU_ACCEPTS_DRAFT));
}

void global_lobby_menu_joins_on_click_and_keeps_errors_actionable() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    panel.open(true, true);
    const OnlineConnectionSummary connected{"local", "Home node"};
    const auto show = [&](double now = 1.) { panel.show(Notice::none, {}, true, true, connected, 8, now); };
    show();
    host.choose("Lobbies");
    CHECK(panel.poll() == PanelAction::lobby_command);
    auto lobby = player_lobby();
    lobby["playing"] = true;
    const Json listing{{"node", "other"}, {"server", "Another node"}, {"instance", std::string(32, 'a')}, {"lobby", lobby}};
    panel.lobby_message({{"type", "bridge_lobbies"}, {"lobbies", Json::array({listing})}, {"page", 0}, {"pages", 2}});
    show();
    CHECK(host.contains("Practice · Team · 1/8 · Playing") && host.contains("Next") && !host.contains("Ping"));
    host.choose_row("Practice");
    CHECK(panel.poll() == PanelAction::lobby_command);
    const auto join = panel.take_lobby_command();
    CHECK(join.at("type") == "online_join_lobby" && join.at("node") == "other" && join.at("lobby") == 3);
    show();
    CHECK(host.contains("Switch to server · Another node") && host.contains("Join for the next match"));
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    CHECK(panel.poll() == PanelAction::none);
    show();
    CHECK(host.artwork(VMOD_MENU_ART_FORWARD).flags & VMOD_MENU_DISABLED);
    const Json rejection{{"type", "bridge_lobby_error"}, {"lobby_request", join.at("lobby_request")},
        {"text", "Lobby unavailable. Refresh the list."}};
    panel.lobby_message(rejection);
    show();
    CHECK(host.contains("Lobby unavailable. Refresh the list."));
    CHECK(!(host.artwork(VMOD_MENU_ART_FORWARD).flags & VMOD_MENU_DISABLED));
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    CHECK(panel.poll() == PanelAction::lobby_command);
    const auto retry = panel.take_lobby_command();
    CHECK(retry.at("lobby_request") != join.at("lobby_request"));
    panel.lobby_message(rejection);
    panel.lobby_message({{"type", "bridge_lobbies"}, {"lobbies", Json::array({listing})}, {"page", 0}, {"pages", 2}});
    show();
    CHECK(host.contains("Joining lobby…") && !host.contains("Lobby unavailable. Refresh the list."));
    CHECK(host.artwork(VMOD_MENU_ART_FORWARD).flags & VMOD_MENU_DISABLED);
    host.choose_artwork(VMOD_MENU_ART_BACK);
    CHECK(panel.poll() == PanelAction::lobby_command);
    const auto cancel = panel.take_lobby_command();
    CHECK(cancel.at("type") == "online_cancel_lobby" && cancel.at("lobby_request") == retry.at("lobby_request"));
    show();
    CHECK(!host.contains("Joining lobby…") && !host.contains("Lobby unavailable. Refresh the list."));
    host.choose_row("Practice");
    CHECK(panel.poll() == PanelAction::lobby_command);
    const auto reopened = panel.take_lobby_command();
    panel.lobby_message({{"type", "lobby_error"}, {"lobby_request", retry.at("lobby_request")},
        {"error", "lobby_unavailable"}});
    show();
    CHECK(host.contains("Joining lobby…"));
    panel.lobby_message({{"type", "lobby_error"}, {"lobby_request", reopened.at("lobby_request")},
        {"error", "lobby_unavailable"}});
    show();
    CHECK(host.contains("Lobby unavailable. Refresh the list."));
    show(7.);
    CHECK(!host.contains("Lobby unavailable. Refresh the list."));
}

void matchmaking_menu_uses_live_counts_and_a_current_confirmation() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    panel.open(true, true);
    const OnlineConnectionSummary server{"local", "Current node", false, 10, 7, 8};
    const auto show = [&](double now) { panel.show(Notice::none, {}, true, true, server, 8, now); };
    show(10.);
    CHECK(host.title == "Multiplayer");
    CHECK(!host.contains("Join by code"));
    CHECK(std::ranges::count(host.controls, VMOD_MENU_ART_MAIN_ACTION, &MenuHost::Control::artwork) == 4);
    for (const auto label : {"Find a match", "Free roam", "Lobbies", "Pick a server"}) {
        CHECK(host.contains(label));
        const auto control = std::ranges::find(host.controls, label, &MenuHost::Control::text);
        CHECK(control != host.controls.end() && control->height >= 65 && control->font_size >= 30);
        CHECK(control->artwork == VMOD_MENU_ART_MAIN_ACTION);
        CHECK(control->width * host.surface.width / control->height > 3.f);
        CHECK(control->width * host.surface.width / control->height < 3.5f);
        CHECK((host.page_flags & VMOD_MENU_MAIN_BACKGROUND) && !(host.page_flags & VMOD_MENU_LEGACY_FRAME));
    }
    host.choose("Find a match");
    CHECK(panel.poll() == PanelAction::queue_command);
    CHECK(panel.take_queue_command().at("operation") == "status");
    show(11.);
    CHECK(host.contains("Queue counts unavailable"));
    const Json counts{{"one_life", 2}, {"versus", 0}, {"hunter", 5}};
    panel.queue_message({{"type", "bridge_queue"}, {"state", "idle"}, {"waiting", counts}, {"server_now", 100}}, 11.);
    show(11.);
    CHECK(host.contains("Survival · 2") && host.contains("Versus · 0") && host.contains("Hunter · 5"));
    CHECK(std::ranges::count(host.controls, VMOD_MENU_ART_MODE_CLASSIC, &MenuHost::Control::artwork) == 2);
    CHECK(std::ranges::count(host.controls, VMOD_MENU_ART_MODE_HUNTER, &MenuHost::Control::artwork) == 1);
    const auto versus_card = std::ranges::find(host.controls, "Versus \u00b7 0", &MenuHost::Control::text);
    const auto life_card = std::ranges::find(host.controls, "Survival \u00b7 2", &MenuHost::Control::text);
    CHECK(versus_card != host.controls.end() && life_card != host.controls.end());
    const auto debug = panel.debug_state();
    for (const auto& action : debug.at("actions")) {
        if (action.at("id") == versus_card->action) CHECK(action.at("key") == "versus");
        if (action.at("id") == life_card->action) CHECK(action.at("key") == "one_life");
    }
    CHECK(versus_card->height == 250 && versus_card->x < life_card->x);
    CHECK(std::ranges::count(host.controls, VMOD_MENU_ART_PLAYERS, &MenuHost::Control::artwork) == 3);
    CHECK(host.artwork(VMOD_MENU_ART_PLAYERS).height == 88);
    panel.show(Notice::select_server, {}, true, true, server, 8, 11.);
    CHECK(!host.contains("Select an online server."));


    host.choose("Versus · 0");
    CHECK(panel.poll() == PanelAction::queue_command);
    CHECK(panel.take_queue_command() == Json({{"operation", "enqueue"}, {"mode", "versus"}}));
    panel.queue_message({{"type", "bridge_queue"}, {"state", "searching"}, {"mode", "versus"},
                         {"waiting", counts}, {"server_now", 101}}, 12.);
    show(12.);
    CHECK(host.title == "Finding a match" && host.contains("Cancel search"));
    panel.show(Notice::select_server, {}, true, true, server, 8, 12.);
    CHECK(!host.contains("Select an online server."));
    CHECK(host.contains("Players waiting") && host.contains("Search time"));
    CHECK(std::ranges::find(host.controls, "0", &MenuHost::Control::text) != host.controls.end());
    CHECK(host.artwork(VMOD_MENU_ART_MODE_CLASSIC).kind == VMOD_MENU_LABEL);
    CHECK(!host.contains("Waiting in all modes") && !host.contains("Connected server"));
    const Json offer{{"id", "assignment"}, {"node", "guest"}, {"server", "Other node"}, {"mode", "versus"},
                     {"players", 2}, {"deadline", 120}};
    panel.queue_message({{"type", "bridge_queue"}, {"state", "offer"}, {"accepted", false},
                         {"offer", offer}, {"server_now", 106}}, 13.);
    show(15.);
    CHECK(host.title == "Match found" && host.contains("Other node") && host.contains("12 seconds"));
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    panel.queue_message({{"type", "bridge_queue"}, {"state", "offer"}, {"accepted", false},
                         {"offer", offer}, {"server_now", 108}}, 15.);
    CHECK(panel.poll() == PanelAction::queue_command);
    CHECK(panel.take_queue_command() == Json({{"operation", "accept"}, {"assignment", "assignment"}}));
    panel.queue_message({{"type", "bridge_queue"}, {"state", "offer"}, {"accepted", true},
                         {"offer", offer}, {"server_now", 107}}, 16.);
    show(16.);
    CHECK(host.contains("Waiting for the other players") && (host.artwork(VMOD_MENU_ART_FORWARD).flags & VMOD_MENU_DISABLED));
    host.choose_artwork(VMOD_MENU_ART_BACK);
    CHECK(panel.poll() == PanelAction::queue_command);
    CHECK(panel.take_queue_command() == Json({{"operation", "decline"}, {"assignment", "assignment"}}));
    panel.queue_message({{"type", "bridge_queue"}, {"state", "offer"}, {"accepted", false},
                         {"offer", offer}, {"server_now", 119}}, 17.);
    show(19.);
    CHECK(host.contains("Offer expired") && (host.artwork(VMOD_MENU_ART_FORWARD).flags & VMOD_MENU_DISABLED));
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    CHECK(panel.poll() == PanelAction::none);
    host.choose_artwork(VMOD_MENU_ART_BACK);
    CHECK(panel.poll() == PanelAction::none);
    show(19.);
    CHECK(host.title == "Find a match");
    panel.queue_message({{"type", "bridge_queue_error"}}, 20.);
    show(20.);
    CHECK(host.contains("Queue counts unavailable") && !host.contains("Hunter · 5"));
}

void queue_notices_expire_and_follow_the_current_context() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    panel.open(true, true);
    const auto show = [&](double now) { panel.show(Notice::none, {}, true, true, {}, 7, now); };
    show(10.); host.choose("Find a match");
    CHECK(panel.poll() == PanelAction::queue_command); panel.take_queue_command();
    const Json expired{{"type", "bridge_queue"}, {"state", "idle"}, {"error", "stale_assignment"}};
    const auto expired_text = notice_text(Notice::stale_assignment).english;
    panel.queue_message(expired, 11.); show(11.);
    CHECK(host.contains(expired_text));
    panel.queue_message(expired, 15.); show(16.);
    CHECK(!host.contains(expired_text));
    panel.queue_message(expired, 20.); show(20.);
    CHECK(!host.contains(expired_text));
    panel.queue_message({{"type", "bridge_queue"}, {"state", "idle"}}, 21.);
    panel.queue_message(expired, 22.); show(22.);
    CHECK(host.contains(expired_text));
    const Json offer{{"id", "replacement"}, {"mode", "versus"}, {"deadline", 40.}, {"players", 2}};
    panel.queue_message({{"type", "bridge_queue"}, {"state", "offer"}, {"offer", offer}, {"server_now", 25.}}, 25.);
    show(25.); CHECK(!host.contains(expired_text) && panel.match_prompt(25.));
    show(41.); CHECK(!panel.match_prompt(41.));
    CHECK(panel.answer_match(MatchAnswer::accept, 41.) == PanelAction::none);
    panel.queue_message(expired, 42.); show(42.); CHECK(host.contains(expired_text));
    panel.lobby_message({{"type", "lobby_state"}, {"lobby", player_lobby()}});
    show(42.); CHECK(!host.contains(expired_text));
    panel.queue_message({{"type", "bridge_queue_error"}}, 43.); show(100.);
    CHECK(host.contains(notice_text(Notice::queue_failed).english));
    panel.show(Notice::online_incompatible, {}, true, true, {}, 7, 101.);
    CHECK(host.contains(notice_text(Notice::online_incompatible).english));
    CHECK(!host.contains(notice_text(Notice::queue_failed).english));
    panel.queue_message({{"type", "bridge_queue"}, {"state", "idle"}}, 102.); show(102.);
    CHECK(!host.contains(notice_text(Notice::queue_failed).english));
    panel.queue_message(expired, 103.);
    panel.lobby_message({{"type", "bridge_reconnecting"}}); show(103.);
    CHECK(!host.contains(expired_text));
    panel.queue_message(expired, 104.);
    panel.show(Notice::disconnected, {}, false, false, {}, 0, 105.);
    show(106.); CHECK(!host.contains(expired_text));
}

void infection_queue_card_and_lobby_settings_share_the_catalog_rules() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    panel.infection_available(true);
    panel.open(true, true);
    const OnlineConnectionSummary server{"local", "Node", false, 10, 3, 8};
    const auto show = [&] { panel.show(Notice::none, {}, true, true, server, 1, 10.); };
    show();
    host.choose("Find a match");
    CHECK(panel.poll() == PanelAction::queue_command);
    CHECK(panel.take_queue_command().at("operation") == "status");
    panel.queue_message({{"type", "bridge_queue"}, {"state", "idle"},
        {"waiting", {{"one_life", 2}, {"versus", 0}, {"hunter", 5}, {"infection", 3}}}}, 10.);
    for (const auto dimensions : {std::array{1280.f, 960.f}, std::array{1360.f, 768.f}}) {
        host.surface.width = dimensions[0];
        host.surface.height = dimensions[1];
        show();
        float previous_right = 0.f;
        for (const auto label : {"Versus \u00b7 0", "Survival \u00b7 2", "Hunter \u00b7 5", "Infection \u00b7 3"}) {
            const auto found = std::ranges::find(host.controls, label, &MenuHost::Control::text);
            CHECK(found != host.controls.end() && !(found->flags & VMOD_MENU_DISABLED));
            CHECK(found->x - found->width / 2 > previous_right);
            previous_right = found->x + found->width / 2;
        }
        CHECK(previous_right < 1.f);
    }
    host.choose("Infection \u00b7 3");
    CHECK(panel.poll() == PanelAction::queue_command && panel.take_queue_command().at("mode") == "infection");
    panel.queue_message({{"type", "bridge_queue"}, {"state", "idle"}, {"waiting", Json::object()}}, 10.);
    show();
    host.choose_artwork(VMOD_MENU_ART_BACK);
    panel.poll();
    show();
    host.choose("Lobbies");
    CHECK(panel.poll() == PanelAction::lobby_command);
    panel.take_lobby_command();
    show();
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    panel.poll();
    show();
    host.choose("One map");
    panel.poll();
    show();
    CHECK(host.contains("Location"));
    host.choose("Team");
    panel.poll();
    show();
    host.choose("Hunter");
    panel.poll();
    show();
    CHECK(host.contains("Infection") && !host.contains("Location"));
    const auto route = std::ranges::find(host.controls, "One map", &MenuHost::Control::text);
    CHECK(route != host.controls.end() && (route->flags & VMOD_MENU_DISABLED));
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    CHECK(panel.poll() == PanelAction::lobby_command);
    const auto settings = panel.take_lobby_command().at("settings");
    CHECK(settings.at("mode") == "infection" && settings.at("route") == "single");
}

void search_details_preserve_elapsed_time_and_hide_stale_counts() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    panel.open(true, true);
    const auto show = [&](double now) { panel.show(Notice::none, {}, true, true, {}, 8, now); };
    show(1.);
    host.choose("Find a match");
    CHECK(panel.poll() == PanelAction::queue_command);
    panel.take_queue_command();
    const Json counts{{"one_life", 2}, {"versus", 0}, {"hunter", 5}};
    const Json searching{{"type", "bridge_queue"}, {"state", "searching"}, {"mode", "versus"}, {"waiting", counts}};
    panel.queue_message(searching, 10.);
    show(71.);
    CHECK(host.contains("1:01") && host.contains("Players waiting"));
    CHECK(std::ranges::find(host.controls, "0", &MenuHost::Control::text) != host.controls.end());
    panel.queue_message(searching, 72.);
    show(73.);
    CHECK(host.contains("1:03"));
    panel.queue_message({{"type", "bridge_queue_error"}}, 74.);
    show(75.);
    CHECK(host.contains("Queue counts unavailable"));
    CHECK(std::ranges::find(host.controls, "0", &MenuHost::Control::text) == host.controls.end());
    CHECK(host.contains("1:05"));
    panel.queue_message({{"type", "bridge_queue"}, {"state", "idle"}, {"waiting", counts}}, 76.);
    show(76.);
    host.choose("Versus \u00b7 0");
    CHECK(panel.poll() == PanelAction::queue_command);
    panel.take_queue_command();
    panel.queue_message(searching, 80.);
    show(80.);
    CHECK(host.contains("0:00"));
}

void master_login_is_cancellable() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.open(false, true);
    panel.online_session(true);
    panel.signing_in(true);
    panel.show(Notice::finding_server, {}, false, true);
    CHECK(host.contains("Complete sign-in in your browser") && host.contains("Cancel"));
    CHECK(!host.contains("Enter this code in your browser"));
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    CHECK(panel.poll() == PanelAction::cancel_online);
    CHECK(online_notice("device_store_full", "") == Notice::device_store_full);
    panel.show(Notice::discord_expired, {}, false, false);
    CHECK(!host.contains("Complete sign-in in your browser") && host.contains("Sign in with Discord"));
}

void local_server_connection_transitions_from_waiting_to_the_server_page() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.open(false, false);
    panel.show(Notice::connecting, {}, false, true);
    CHECK(host.contains("Please wait…"));
    const OnlineConnectionSummary server{"192.168.1.20:27897", "Home server", true, 4, 2, 8};
    panel.show(Notice::connected, {}, true, true, server);
    CHECK(host.contains("Home server · 4 ms · 2/8 players") && host.contains("Lobbies"));
    CHECK(host.contains("Disconnect") && !host.contains("Match settings"));
}

void offline_menu_waits_for_explicit_discord_sign_in() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.open(false, false);
    panel.show(Notice::none, {}, false, false);
    CHECK(host.contains("Sign in with Discord") && !host.contains("Find a match") && !host.contains("Direct connect"));
    CHECK(!host.contains("Nickname") && !host.contains("Server address"));
    CHECK(std::ranges::none_of(host.controls, [](const auto& control) { return control.kind == VMOD_MENU_EDIT; }));
    CHECK(panel.poll() == PanelAction::none);
    const auto& icon = host.artwork(VMOD_MENU_ART_RESOURCE + 1);
    const auto& button = host.artwork(VMOD_MENU_ART_ACTION);
    CHECK(button.kind == VMOD_MENU_BUTTON && button.action && button.y == icon.y);
    CHECK(icon.x - icon.width / 2 > button.x - button.width / 2 && icon.x + icon.width / 2 < button.x);
    CHECK(icon.kind == VMOD_MENU_LABEL && !icon.action && icon.height == 33);
    host.choose("Sign in with Discord");
    CHECK(panel.poll() == PanelAction::sign_in);
    panel.online_session(true);
    panel.signing_in(true);
    panel.show(Notice::finding_server, {}, false, true);
    CHECK(host.contains("Complete sign-in in your browser"));
    CHECK(panel.poll() == PanelAction::none);
    panel.signing_in(false);
    panel.show(Notice::connected, {}, true, true);
    CHECK(host.contains("Find a match") && host.contains("Sign out"));
    CHECK(!host.contains("Sign in with Discord"));
}

void appearance_uses_a_separate_page_for_hosts_and_guests() {
    for (const auto width : {640.f, 1024.f, 1360.f}) {
        {
            MenuHost host;
            host.surface.width = width;
            host.surface.height = width == 640.f ? 360.f : 768.f;
            const auto api = host.api();
            Panel panel(api, shipped_locales);
            panel.open(true, false);
            const std::array<std::string, 2> roster{"Tester", "Runner"};
            panel.show(Notice::connected, roster, true, false);
            host.choose("Player opacity");
            CHECK(panel.poll() == PanelAction::none);
            const auto show = [&] { panel.show(Notice::connected, roster, true, false); };
            show();
            CHECK(host.title == "Player opacity" && host.contains("Free roam"));
            CHECK(!host.contains("Hunter") && !host.contains("Runner") && !host.contains("Match settings"));
            const auto input = std::ranges::find(host.controls, VMOD_MENU_EDIT, &MenuHost::Control::kind);
            const auto& dropdown = host.artwork(VMOD_MENU_ART_DROPDOWN);
            CHECK(input != host.controls.end() && input->text == "50" && input->y == dropdown.y);
            CHECK(dropdown.x + dropdown.width / 2 < input->x - input->width / 2);
            host.edit("19");
            CHECK(panel.poll() == PanelAction::none && panel.player_opacity() == PlayerOpacity{});
            show();
            CHECK(host.contains("Enter a whole number from 20 to 100."));
            host.edit("63");
            CHECK(panel.poll() == PanelAction::save_opacity && panel.player_opacity().percentages[0] == 63);
            show();
            host.choose_artwork(VMOD_MENU_ART_DROPDOWN);
            CHECK(panel.poll() == PanelAction::none);
            show();
            CHECK(host.contains("Survival") && host.contains("Team") && host.contains("Hunter") && host.contains("Infection"));
            host.choose("Infection");
            CHECK(panel.poll() == PanelAction::none);
            show();
            host.edit("20");
            CHECK(panel.poll() == PanelAction::save_opacity && panel.player_opacity().percentages[4] == 20);
            show();
            const auto checkbox = [&](std::string_view label, std::string_view mark) {
                const auto row = std::ranges::find(host.controls, label, &MenuHost::Control::text);
                CHECK(row != host.controls.end());
                const auto button = std::ranges::find_if(host.controls, [&](const auto& control) {
                    return control.kind == VMOD_MENU_BUTTON && control.y == row->y && control.text == mark;
                });
                CHECK(button != host.controls.end());
                return button->action;
            };
            const auto exclude = checkbox("Exclude hunters and infected", "X");
            host.callback(host.userdata, exclude, {});
            CHECK(panel.poll() == PanelAction::save_opacity && !panel.player_opacity().exclude_pursuers);
            show();
            host.callback(host.userdata, checkbox("Fade nearby players", "X"), {});
            CHECK(panel.poll() == PanelAction::save_opacity && !panel.player_opacity().fade_nearby);
            show();
            CHECK(!host.contains("Exclude hunters and infected"));
            host.callback(host.userdata, exclude, {});
            CHECK(panel.poll() == PanelAction::none && !panel.player_opacity().exclude_pursuers);
            host.callback(host.userdata, checkbox("Fade nearby players", ""), {});
            CHECK(panel.poll() == PanelAction::save_opacity && panel.player_opacity().fade_nearby);
            show();
            CHECK(checkbox("Exclude hunters and infected", ""));
            host.choose("Defaults");
            CHECK(panel.poll() == PanelAction::save_opacity && panel.player_opacity() == PlayerOpacity{});
            show();
            CHECK(checkbox("Fade nearby players", "X"));
            CHECK(checkbox("Exclude hunters and infected", "X"));
            host.choose_artwork(VMOD_MENU_ART_BACK);
            CHECK(panel.poll() == PanelAction::none);
            panel.show(Notice::connected, roster, true, false);
            CHECK(host.contains("Runner"));
        }
    }
}

void opacity_settings_follow_the_current_mode() {
    const PlayerOpacity values{{50, 60, 70, 80, 90}, true};
    CHECK(values.for_mode("") == .5f);
    CHECK(values.for_mode("free_roam") == .5f);
    CHECK(values.for_mode("one_life") == .6f);
    CHECK(values.for_mode("team") == .7f);
    CHECK(values.for_mode("hunter") == .8f);
    CHECK(values.for_mode("infection") == .9f);
    CHECK(values.for_mode("unknown") == 1.f);
    CHECK(nearby_player_opacity(.8f, 0., 0.) == .4f);
    CHECK(nearby_player_opacity(.8f, -60., 80.) == .4f);
    CHECK(std::abs(nearby_player_opacity(.8f, 120., -160.) - .6f) < .0001f);
    CHECK(nearby_player_opacity(.8f, 180., 240.) == .8f);
    CHECK(nearby_player_opacity(.8f, 0., 1000.) == .8f);
    CHECK(nearby_player_opacity(.3f, 0., 0.) == .2f);
    CHECK(nearby_player_opacity(.2f, 150., 0.) == .2f);
    CHECK(nearby_player_opacity(.8f, std::numeric_limits<double>::quiet_NaN(), 0.) == .8f);
    CHECK(parse_player_opacity("20") == 20 && parse_player_opacity("100") == 100);
    for (const auto invalid : {"", "19", "101", "-35", "20.5", "20%", "99999999999999999"}) {
        CHECK(!parse_player_opacity(invalid));
    }
}

void roster_separates_identity_status_and_local_marker() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.open(true, false);
    const std::array<std::string, 2> players{"UI player-1 (You)  -  Menu", "UI player-2  -  DOWNTOWN_STORY_02"};
    panel.show(Notice::connected, players, true, true);
    CHECK(host.contains("UI player-1") && host.contains("You") && host.contains("Main menu"));
    CHECK(!host.contains("Room address"));
    CHECK(host.artwork(VMOD_MENU_ART_RESOURCE).height == 30);
    CHECK(!host.contains("Match settings"));
    panel.room_mode("hunter");
    panel.show(Notice::connected, players, true, true);
    CHECK(host.contains("Hunter") && !host.contains("Free roam"));
    CHECK(std::ranges::none_of(host.controls, [](const auto& control) {
        return control.text.find("UI player-1") != std::string::npos && control.text.find("Main menu") != std::string::npos;
    }));
}

void roster_paging_and_forced_dismissal_preserve_navigation() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.open(true, false);
    std::array<std::string, 8> roster;
    for (size_t i = 0; i < roster.size(); ++i) roster[i] = "Player " + std::to_string(i + 1) + "  -  Menu";
    panel.show(Notice::connected, roster, true, true);
    CHECK(host.contains("8/8") && host.contains("Player 1") && !host.contains("Player 5"));
    host.choose("Next");
    CHECK(panel.poll() == PanelAction::none);
    panel.show(Notice::connected, roster, true, true);
    CHECK(host.contains("Player 5") && host.contains("Player 8") && !host.contains("Player 1"));
    const auto shows = host.shows;
    host.callback(host.userdata, 0, {});
    CHECK(panel.poll() == PanelAction::none);
    panel.show(Notice::connected, roster, true, true);
    CHECK(host.shows == shows);
}

void compact_roster_keeps_localized_identity_and_location_together() {
    for (const auto dimensions : {std::array{1280.f, 960.f}, std::array{1360.f, 768.f},
                                 std::array{1920.f, 1080.f}, std::array{1024.f, 768.f}}) {
        for (const bool russian : {false, true}) {
            MenuHost host;
            host.surface.width = dimensions[0];
            host.surface.height = dimensions[1];
            if (russian) host.language = {'r', 'u', 's', 0, 0};
            const auto api = host.api();
            Panel panel(api, shipped_locales);
            panel.open(true, false);
            std::array<std::string, 8> roster;
            roster[0] = "Local (You)  -  Menu";
            for (size_t i = 1; i < roster.size(); ++i)
                roster[i] = "ОченьДлинноеИмяИгрокаНомер" + std::to_string(i) + "  -  DOWNTOWN_STORY_02";
            panel.show(Notice::connected, roster, true, true);
            CHECK(host.contains(russian ? "Режим игры: Свободный бег" : "Game mode: Free roam"));
            CHECK(host.contains(russian ? "Сейчас: Уровень 1-2" : "Now: Level 1-2"));
            const auto find = [&](std::string_view text) -> const MenuHost::Control& {
                const auto match = std::ranges::find(host.controls, text, &MenuHost::Control::text);
                CHECK(match != host.controls.end());
                return *match;
            };
            const auto& identity = find(russian ? "Local (Вы)" : "Local (You)");
            const auto& location = find(russian ? "Сейчас: Главное меню" : "Now: Main menu");
            CHECK(identity.x == location.x && identity.width == location.width);
            CHECK(identity.flags & VMOD_MENU_ALIGN_LEFT);
            CHECK(location.flags & VMOD_MENU_ALIGN_LEFT);
            CHECK(location.y > identity.y && location.y - identity.y < .04f);
            CHECK(identity.width < .6f);
            CHECK(std::ranges::none_of(host.controls, [&](const auto& control) {
                return control.text == (russian ? "Вы" : "You");
            }));
            const auto& hint = find(russian ? "Вернитесь в игру и выберите уровень через «Играть»"
                                            : "Return to the game and choose a level with PLAY");
            CHECK(hint.font_size >= 27);
            const auto scale = std::min(dimensions[0] / 1360.f, dimensions[1] / 768.f);
            CHECK((location.y - identity.y) * dimensions[1]
                > (location.font_size + identity.font_size) * scale * (70.f / 60.f) / 2);
            for (const auto& control : host.controls) {
                if (!control.font_size || control.y >= .8f) continue;
                const auto half_height = control.font_size * scale * (70.f / 60.f) / 2;
                CHECK(control.y * dimensions[1] - half_height > .30f * dimensions[1]);
                CHECK(control.y * dimensions[1] + half_height < .8f * dimensions[1]);
            }
            host.choose(russian ? "Далее" : "Next");
            CHECK(panel.poll() == PanelAction::none);
            panel.show(Notice::connected, roster, true, true);
            CHECK(host.contains("2 / 2") && !host.contains("Local"));
            panel.show(Notice::connected, std::span(roster).first(2), true, true);
            CHECK(host.contains(russian ? "Local (Вы)" : "Local (You)"));
            CHECK(!host.contains("2 / 2"));
            CHECK(!host.contains(russian ? "Настройки матча" : "Match settings"));
            panel.show(Notice::reconnecting, std::span(roster).first(2), true, true);
            CHECK(host.contains(russian ? "Связь потеряна" : "Connection lost. Reconnecting…"));
            CHECK(!host.contains(russian ? "Вернитесь в игру" : "Return to the game and choose a level with PLAY"));
        }
    }
}

void online_pages_follow_language_changes_and_preserve_server_data() {
    MenuHost host;
    host.language = {'r', 'u', 's', 0, 0};
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    panel.open(false, true);
    panel.online_nodes(directory());
    panel.show(Notice::select_server, {}, false, true);
    CHECK(host.title == "Онлайн-серверы");
    CHECK(host.contains("Warsaw Hunter") && host.contains("eu"));
    CHECK(host.contains("Охотник") && host.contains("50 мс"));
    CHECK(host.contains("Выберите онлайн-сервер."));
    host.choose("Обновить");
    CHECK(panel.poll() == PanelAction::refresh_online);
    panel.online_nodes(Json::array());
    panel.show(Notice::loading_servers, {}, false, true);
    CHECK(host.contains("Подходящих серверов нет."));
    host.choose_artwork(VMOD_MENU_ART_BACK);
    CHECK(panel.poll() == PanelAction::cancel_online);
    panel.show(Notice::none, {}, false, false);
    CHECK(host.title == "Мультиплеер" && host.contains("Войти через Discord"));
    CHECK(!host.contains("My nickname"));
    host.language = {'e', 'n', 'g', 0, 0};
    panel.show(Notice::none, {}, false, false);
    CHECK(host.title == "Multiplayer" && host.contains("Sign in with Discord") && !host.contains("My nickname"));
    const auto russian = vmod::Translator(shipped_locales, "rus");
    CHECK(caption(russian, notice_text(Notice::participation_ended)) == "Вы в комнате. Участие в матче завершено.");
    CHECK(caption(russian, notice_text(online_notice("room_full", "private host and status 503"))) == "Сетевая комната заполнена.");
    const auto generic = caption(russian, notice_text(legacy_notice("opaque backend diagnostic #7")));
    CHECK(generic == "Не удалось выполнить запрос мультиплеера.");
    CHECK(online_notice("unrecognized_reason", "Room rejected the connection.") == Notice::online_connection_failed);
    CHECK(queue_notice("queue_full") == Notice::queue_full && lobby_notice("lobby_full") == Notice::lobby_full);
}

void server_row_actions_follow_identity_across_refresh_and_discard_stale_targets() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    panel.open(false, true);
    panel.online_nodes(directory());
    auto nodes = directory();
    auto other = nodes.front();
    other["id"] = "lon-1";
    other["name"] = "London";
    nodes.push_back(other);
    panel.online_nodes(nodes);
    const auto show = [&] { panel.show(Notice::none, {}, false, true); };
    show();
    host.choose_row("London");
    std::reverse(nodes.begin(), nodes.end());
    panel.online_nodes(nodes);
    show();
    CHECK(panel.poll() == PanelAction::none && panel.selected_online_node() == "lon-1");

    show();
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    panel.online_nodes(directory());
    CHECK(panel.poll() == PanelAction::none && panel.selected_online_node() == "waw-1");

    show();
    const auto previous_page = host.artwork(VMOD_MENU_ART_FORWARD).action;
    host.callback(host.userdata, static_cast<std::uint32_t>(VMOD_MENU_BACK), {});
    CHECK(panel.poll() == PanelAction::cancel_online);
    host.callback(host.userdata, previous_page, {});
    CHECK(panel.poll() == PanelAction::none);
}

void lobby_rows_recheck_membership_capacity_and_node_incarnation() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    panel.open(true, true);
    const auto show = [&] { panel.show(Notice::none, {}, true, true); };
    show();
    host.choose("Lobbies");
    CHECK(panel.poll() == PanelAction::lobby_command);
    panel.take_lobby_command();
    auto lobby = player_lobby();
    auto second = lobby;
    second["name"] = "Second lobby";
    const Json first_row{{"node", "first"}, {"server", "First server"}, {"instance", "first instance"}, {"lobby", lobby}};
    Json second_row{{"node", "second"}, {"server", "Second server"}, {"instance", "second instance"}, {"lobby", second}};
    const auto update = [&](Json rows) {
        panel.lobby_message({{"type", "bridge_lobbies"}, {"lobbies", std::move(rows)}});
    };
    update(Json::array({first_row, second_row}));
    show();
    host.choose_row("Second lobby");
    second_row["instance"] = "replacement instance";
    update(Json::array({first_row, second_row}));
    CHECK(panel.poll() == PanelAction::none);
    CHECK(panel.take_lobby_command().is_null());

    show();
    host.choose_row("Second lobby");
    update(Json::array({second_row, first_row}));
    CHECK(panel.poll() == PanelAction::lobby_command);
    const auto command = panel.take_lobby_command();
    CHECK(command.at("node") == "second" && command.at("instance") == "replacement instance");
    panel.lobby_message({{"type", "bridge_lobby_error"}, {"lobby_request", command.at("lobby_request")}});
    show();

    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    second_row["lobby"]["players"] = second_row["lobby"]["capacity"];
    update(Json::array({second_row, first_row}));
    CHECK(panel.poll() == PanelAction::none);
    CHECK(panel.take_lobby_command().is_null());

    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    panel.show(Notice::disconnected, {}, false, false);
    CHECK(panel.poll() == PanelAction::none);
    CHECK(panel.take_lobby_command().is_null());
}

void stable_captions_survive_english_edits_and_fit_a_narrow_page() {
    constexpr auto long_translation =
        "Diese Meldung beschreibt eine vorübergehende Verbindungsst?rung mit ausf?hrlichen Hinweisen zur Wiederherstellung.";
    vmod::Localization catalog;
    std::vector<std::string> problems;
    catalog.add_language("ger", {{std::string(multiplayer_entry.key), "Mehrspieler-Einstieg"},
        {std::string(multiplayer_title.key), "Mehrspielermen?"},
        {"notice.select_server", long_translation}}, problems);
    CHECK(problems.empty());
    const auto german = vmod::Translator(catalog, "ger");
    CHECK(caption(german, {multiplayer_entry.key, "New English wording"}) == "Mehrspieler-Einstieg");
    CHECK(caption(german, route_captions[2]) == "Story");
    CHECK(caption(vmod::Translator(shipped_locales, "ger"), multiplayer_entry) == "Mehrspieler");

    MenuHost host;
    host.language = {'g', 'e', 'r', 0, 0};
    host.surface.width = 520;
    const auto api = host.api();
    Panel panel(api, catalog);
    panel.online_session(true);
    panel.open(false, true);
    panel.online_nodes(directory());
    panel.show(Notice::select_server, {}, false, true);
    const auto item = std::ranges::find(host.controls, long_translation, &MenuHost::Control::text);
    CHECK(item != host.controls.end() && item->kind == VMOD_MENU_LABEL);
    CHECK(item->x - item->width / 2 >= 0 && item->x + item->width / 2 <= 1);
    CHECK(!(host.artwork(VMOD_MENU_ART_FORWARD).flags & VMOD_MENU_DISABLED));
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    CHECK(panel.poll() == PanelAction::select_online);
}

void post_match_actions_wait_for_the_current_server_response() {
    MenuHost host;
    auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    CHECK(panel.post_match_message({{"type", "post_match_ready"}, {"match", 7}}) == PanelAction::none);
    panel.open(true, true);
    panel.show(Notice::connected, {}, true, true);
    CHECK(host.title == "Match complete" && host.contains("Play again") && host.contains("Leave match"));
    CHECK(!host.contains("Stay with this group"));
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    CHECK(panel.poll() == PanelAction::lobby_command);
    CHECK(panel.take_lobby_command() == Json({{"type", "post_match"}, {"match", 7}, {"choice", "play"}}));
    CHECK(panel.post_match_message({{"type", "post_match_done"}, {"match", 6}, {"next", "search"}}) == PanelAction::none);
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    CHECK(panel.poll() == PanelAction::none);
    CHECK(panel.post_match_message({{"type", "post_match_done"}, {"match", 7},
        {"next", "search"}, {"mode", "versus"}}) == PanelAction::queue_command);
    CHECK(panel.take_queue_command() == Json({{"operation", "enqueue"}, {"mode", "versus"}}));
    CHECK(!panel.post_match());
}

void post_match_results_page_all_players_and_leave_through_the_footer() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    Json players = Json::object();
    for (unsigned index = 1; index <= 8; ++index) {
        players[std::to_string(index)] = {{"nickname", "Result player " + std::to_string(index)},
            {"state", "dead"}, {"passed", 8 - index}, {"elapsed", 10. + index}};
    }
    const Json results{{"phase", "results"}, {"outcome", "defeat"}, {"players", players}};
    panel.post_match_message({{"type", "post_match_ready"}, {"match", 9}, {"results", results}});
    panel.open(true, true);
    panel.show(Notice::connected, {}, true, true);
    CHECK(host.contains("Defeat") && host.contains("Result player 1") && host.contains("Result player 4"));
    CHECK(host.contains("11.00 s") && !host.contains("Results unavailable"));
    host.choose("Next");
    CHECK(panel.poll() == PanelAction::none);
    panel.show(Notice::connected, {}, true, true);
    CHECK(host.contains("Result player 5") && host.contains("Result player 8"));
    host.choose_artwork(VMOD_MENU_ART_BACK);
    CHECK(panel.poll() == PanelAction::lobby_command);
    CHECK(panel.take_lobby_command() == Json({{"type", "post_match"}, {"match", 9}, {"choice", "roam"}}));
}

void infection_post_match_ranks_survivors_by_score_in_both_languages() {
    const Json results{{"mode", "infection"}, {"phase", "results"}, {"outcome", "survivors_win"}, {"players", {
        {"1", {{"nickname", "Patient Zero"}, {"state", "finished"}, {"role", "infected"}, {"passed", 3}, {"elapsed", 126.},
               {"points", 91}, {"award", "superspreader"}}},
        {"2", {{"nickname", "Fast Survivor"}, {"state", "finished"}, {"role", "runner"}, {"passed", 3}, {"elapsed", 128.}, {"points", 32}}},
        {"3", {{"nickname", "Top Scorer"}, {"state", "finished"}, {"role", "runner"}, {"passed", 3}, {"elapsed", 131.}, {"points", 36}}},
        {"4", {{"nickname", "Departed Player"}, {"state", "left"}, {"role", "runner"}, {"points", 120}}}
    }}};
    for (std::string_view language : {"eng", "rus"}) {
        MenuHost host;
        std::ranges::copy(language, host.language.begin());
        const auto api = host.api();
        Panel panel(api, shipped_locales);
        panel.online_session(true);
        panel.post_match_message({{"type", "post_match_ready"}, {"match", 9}, {"results", results}});
        panel.open(true, true);
        panel.show(Notice::connected, {}, true, true);
        const vmod::Translator translator(shipped_locales, language);
        const auto points = std::ranges::find(host.controls, translator.text("Points"), &MenuHost::Control::text);
        CHECK(points != host.controls.end());
        const auto check_row = [&](std::string_view nickname, std::string_view status, std::string_view score) {
            const auto player = std::ranges::find(host.controls, nickname, &MenuHost::Control::text);
            CHECK(player != host.controls.end());
            CHECK(std::ranges::any_of(host.controls, [&](const MenuHost::Control& control) {
                return control.y == player->y && control.text == translator.text(status);
            }));
            CHECK(std::ranges::any_of(host.controls, [&](const MenuHost::Control& control) {
                return control.y == player->y && control.x == points->x && control.text == score;
            }));
            return player->y;
        };
        const auto top = check_row("Top Scorer", "Survived", "36");
        const auto second = check_row("Fast Survivor", "Survived", "32");
        const auto infected = check_row("Patient Zero", "Infected", "91");
        const auto departed = check_row("Departed Player", "Left", "120");
        CHECK(top < second && second < infected && infected < departed);
        const auto result = std::ranges::find(host.controls, translator.text("Result"), &MenuHost::Control::text);
        const auto comment = std::ranges::find(host.controls, translator.text("Comment"), &MenuHost::Control::text);
        const auto award = std::ranges::find(host.controls, translator.text("Superspreader"), &MenuHost::Control::text);
        CHECK(result != host.controls.end() && comment != host.controls.end() && award != host.controls.end());
        CHECK(result->x + result->width / 2 < comment->x - comment->width / 2 && comment->x + comment->width / 2 <= 1);
        CHECK(award->x == comment->x && award->y == infected);
        CHECK(host.contains(translator.format("{time} s", {{"time", "128.00"}})));
        CHECK(!host.contains(translator.text("Finished")));
    }
}

void series_post_match_separates_places_from_comments() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    const Json results{{"mode", "team"}, {"series", true}, {"phase", "results"}, {"players", {
        {"1", {{"nickname", "Winner"}, {"result", "winner"}, {"points", 3}}},
        {"2", {{"nickname", "Tricker"}, {"result", "placed"}, {"points", 8}, {"failures", 1}, {"award", "trickster"}}},
        {"3", {{"nickname", "Second tricker"}, {"result", "placed"}, {"points", 8}, {"failures", 1}, {"award", "unknown"}}},
        {"4", {{"nickname", "Runner"}, {"result", "placed"}, {"points", 7}, {"failures", 1}}}
    }}};
    panel.post_match_message({{"type", "post_match_ready"}, {"match", 9}, {"results", results}});
    panel.open(true, true);
    panel.show(Notice::connected, {}, true, true);
    CHECK(host.contains("Round losses") && host.contains("Finished maps") && host.contains("Comment"));
    CHECK(host.contains("Trickster") && host.contains("Place 4") && !host.contains("unknown"));
    CHECK(std::ranges::count(host.controls, "Place 2", &MenuHost::Control::text) == 2);
    host.language = {'r', 'u', 's', 0, 0};
    panel.show(Notice::connected, {}, true, true);
    CHECK(host.contains("4-е место") && host.contains("Победитель"));
    CHECK(std::ranges::count(host.controls, "2-е место", &MenuHost::Control::text) == 2);
}

void post_match_refreshes_cached_rows_for_language_and_match_changes() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    Json players = Json::object();
    for (unsigned index = 1; index <= 8; ++index) {
        players[std::to_string(index)] = {{"nickname", "Runner " + std::to_string(index)}, {"state", "finished"},
            {"passed", 1}, {"elapsed", index}};
    }
    players.at("5")["award"] = "fastest";
    Json results{{"mode", "one_life"}, {"phase", "results"}, {"outcome", "success"}, {"players", players}};
    panel.post_match_message({{"type", "post_match_ready"}, {"match", 8}, {"results", results}});
    panel.open(true, true);
    const auto show = [&] { panel.show(Notice::connected, {}, true, true); };
    show();
    host.choose("Next");
    CHECK(panel.poll() == PanelAction::none);
    show();
    CHECK(host.contains("Runner 5") && host.contains("Fastest"));

    host.language = {'r', 'u', 's', 0, 0};
    show();
    const vmod::Translator russian(shipped_locales, "rus");
    CHECK(host.contains("Runner 5") && host.contains(russian.text("Fastest")) && !host.contains("Fastest"));

    results.at("players").at("1")["award"] = "crash_tester";
    panel.post_match_message({{"type", "post_match_ready"}, {"match", 9}, {"results", results}});
    show();
    CHECK(host.contains("Runner 1") && !host.contains("Runner 5"));
    CHECK(host.contains(russian.text("Crash Tester")) && !host.contains(russian.text("Fastest")));
}

void lobby_pager_crosses_directory_chunks_without_extra_navigation_buttons() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    panel.open(true, true);
    const auto show = [&] { panel.show(Notice::none, {}, true, true, {}, 8); };
    show();
    host.choose("Lobbies");
    panel.poll();
    panel.take_lobby_command();
    auto entries = Json::array();
    for (unsigned index = 1; index <= 5; ++index) {
        auto lobby = player_lobby();
        lobby["id"] = index;
        lobby["name"] = "Paged lobby " + std::to_string(index);
        entries.push_back({{"node", "test"}, {"server", "Test server"}, {"lobby", lobby}});
    }
    const Json first{{"type", "bridge_lobbies"}, {"lobbies", entries}, {"page", 0}, {"pages", 2}};
    panel.lobby_message(first);
    show();
    CHECK(host.contains("Paged lobby 1") && host.contains("Paged lobby 2") && !host.contains("Paged lobby 3"));
    for (unsigned page = 0; page < 2; ++page) {
        host.choose("Next");
        CHECK(panel.poll() == PanelAction::none);
        show();
    }
    CHECK(host.contains("Paged lobby 5"));
    panel.lobby_message(first);
    show();
    CHECK(host.contains("Paged lobby 5") && !host.contains("Paged lobby 1"));
    host.choose("Next");
    CHECK(panel.poll() == PanelAction::lobby_command);
    const auto next = panel.take_lobby_command();
    CHECK(next.at("type") == "lobby_list" && next.at("page") == 1);
    panel.lobby_message({{"type", "bridge_lobbies"}, {"lobbies", Json::array()}, {"page", 1}, {"pages", 2}});
    show();
    host.choose("Previous");
    CHECK(panel.poll() == PanelAction::lobby_command);
    const auto previous = panel.take_lobby_command();
    CHECK(previous.at("type") == "lobby_list" && previous.at("page") == 0);
    panel.lobby_message(first);
    show();
    CHECK(host.contains("Paged lobby 5") && !host.contains("Paged lobby 1"));
}

void directory_scans_are_periodic_and_late_replies_preserve_navigation() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    panel.open(true, true);
    const auto show = [&](double now) { panel.show(Notice::none, {}, true, true, {}, 8, now); };
    show(0);
    host.choose("Pick a server");
    CHECK(panel.poll() == PanelAction::refresh_online);
    panel.show(Notice::loading_servers, {}, true, true, {}, 8, .25);
    CHECK(host.contains("Servers…") && !host.contains("No compatible servers are available."));
    auto nodes = directory();
    for (unsigned index = 2; index <= 5; ++index) {
        auto node = nodes[0];
        node["id"] = "node-" + std::to_string(index);
        node["name"] = "Server " + std::to_string(index);
        nodes.push_back(node);
    }
    panel.online_nodes(nodes, .5);
    show(.5);
    host.choose("Next");
    panel.poll();
    show(.9);
    CHECK(host.contains("Server 3"));
    CHECK(panel.scan_directories(5.49) == PanelAction::none);
    CHECK(panel.scan_directories(5.5) == PanelAction::refresh_online);
    CHECK(panel.scan_directories(5.6) == PanelAction::none);
    panel.online_nodes(nodes, 6.);
    show(6.);
    CHECK(host.contains("Server 3") && !host.contains("Warsaw Hunter"));
    CHECK(panel.scan_directories(10.99) == PanelAction::none);
    host.choose("Refresh");
    CHECK(panel.poll() == PanelAction::refresh_online);
    host.choose_artwork(VMOD_MENU_ART_BACK);
    panel.poll();
    show(11.);
    host.choose("Lobbies");
    panel.poll();
    panel.take_lobby_command();
    panel.online_nodes(nodes, 11.1);
    show(11.1);
    CHECK(host.title == "Player lobbies");
    CHECK(panel.scan_directories(12.1) == PanelAction::lobby_command);
    CHECK(panel.take_lobby_command() == Json({{"type", "lobby_list"}, {"page", 0}}));
    host.choose_artwork(VMOD_MENU_ART_FORWARD);
    panel.poll();
    show(12.2);
    CHECK(host.title == "Create lobby" && panel.scan_directories(100.) == PanelAction::none);
}

void lobby_footer_leaves_members_and_closes_for_the_owner() {
    for (const auto player : {7u, 8u}) {
        MenuHost host;
        const auto api = host.api();
        Panel panel(api, shipped_locales);
        panel.online_session(true);
        auto lobby = player_lobby();
        lobby["members"].push_back({{"player", 8}, {"nickname", "Guest"}, {"ready", false}});
        panel.lobby_message({{"type", "lobby_state"}, {"lobby", lobby}});
        panel.open(true, true);
        panel.show(Notice::none, {}, true, true, {}, player);
        CHECK(host.title == "Practice" && !host.contains("Back"));
        CHECK(host.contains(player == 7 ? "Close lobby" : "Leave lobby"));
        const auto retained = panel.debug_state().at("lobby");
        host.choose("Return to game");
        CHECK(panel.poll() == PanelAction::none && !panel.visible());
        CHECK(panel.debug_state().at("lobby") == retained && panel.take_lobby_command().empty());
        panel.open(true, true);
        panel.show(Notice::none, {}, true, true, {}, player);
        CHECK(host.title == "Practice" && panel.debug_state().at("lobby") == retained);
        host.callback(host.userdata, static_cast<uint32_t>(VMOD_MENU_BACK), {});
        CHECK(panel.poll() == PanelAction::lobby_command);
        const auto command = panel.take_lobby_command();
        CHECK(command.at("type") == (player == 7 ? "lobby_close" : "lobby_leave") && command.at("lobby") == 3);
    }
}

void hidden_disconnect_discards_the_old_lobby_before_same_identity_reconnects() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    const Json lobby{{"id", 3}, {"name", "Old lobby"}, {"owner", 7}, {"mode", "hunter"},
        {"route", "single"}, {"level", levels()[0]},
        {"capacity", 8}, {"players", 1}, {"invite_only", false}, {"playing", true}, {"settings_revision", 1},
        {"members", Json::array({{{"player", 7}, {"nickname", "Owner"}, {"ready", false}}})}};
    panel.lobby_message({{"type", "lobby_state"}, {"lobby", lobby}});
    panel.close();
    panel.open(true, true);
    panel.show(Notice::none, {}, true, true, {}, 7);
    CHECK(host.title == "Old lobby");
    panel.lobby_message({{"type", "bridge_server_switch"}});
    panel.show(Notice::none, {}, false, true);
    CHECK(host.title == "Player lobbies");
    auto editable = lobby;
    editable["playing"] = false;
    panel.lobby_message({{"type", "lobby_state"}, {"lobby", editable}});
    panel.close();
    panel.open(true, true);
    panel.show(Notice::none, {}, true, true, {}, 7);
    host.choose("Lobby settings");
    panel.poll();
    panel.show(Notice::none, {}, true, true, {}, 7);
    panel.lobby_message({{"type", "lobby_state"}, {"lobby", nullptr}});
    panel.show(Notice::none, {}, true, true, {}, 7);
    CHECK(host.title == "Player lobbies");
    panel.lobby_message({{"type", "lobby_state"}, {"lobby", lobby}});
    panel.close();
    panel.open(true, true);
    panel.show(Notice::none, {}, true, true, {}, 7);
    panel.close();
    panel.show(Notice::none, {}, false, false);
    panel.show(Notice::none, {}, true, true, {}, 7);
    panel.close();
    panel.open(true, true);
    panel.show(Notice::none, {}, true, true, {}, 7);
    CHECK(host.title == "Multiplayer");
    host.choose("Lobbies");
    panel.poll();
    panel.show(Notice::none, {}, true, true, {}, 7);
    CHECK(host.contains("Create lobby") && !host.contains("My lobby"));
}

void delayed_directory_replies_cannot_cancel_an_inflight_lobby_join() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    panel.open(true, true);
    panel.show(Notice::none, {}, true, true, {}, 2);
    host.choose("Lobbies");
    panel.poll();
    panel.take_lobby_command();
    const Json lobby{{"id", 3}, {"name", "Joining target"}, {"owner", 7}, {"mode", "team"},
        {"capacity", 8}, {"players", 2}, {"invite_only", false}, {"playing", false}, {"settings_revision", 1},
        {"members", Json::array({{{"player", 7}, {"nickname", "Owner"}, {"ready", false}},
            {{"player", 2}, {"nickname", "Visitor"}, {"ready", false}}})}};
    panel.lobby_message({{"type", "lobby_directory"}, {"lobbies", Json::array({lobby})}, {"lobby", nullptr}});
    panel.show(Notice::none, {}, true, true, {}, 2);
    host.choose_row("Joining target");
    CHECK(panel.poll() == PanelAction::lobby_command);
    const auto join = panel.take_lobby_command();
    CHECK(join.at("type") == "lobby_join");
    panel.lobby_message({{"type", "lobby_directory"}, {"lobbies", Json::array({lobby})}, {"lobby", nullptr}});
    panel.lobby_message({{"type", "lobby_state"}, {"lobby", lobby}, {"lobby_request", join.at("lobby_request")}});
    panel.show(Notice::none, {}, true, true, {}, 2);
    CHECK(host.title == "Joining target");
}

void global_lobby_scanning_starts_after_admission() {
    MenuHost host;
    const auto api = host.api();
    Panel panel(api, shipped_locales);
    panel.online_session(true);
    panel.open(true, true);
    panel.show(Notice::none, {}, true, true);
    host.choose("Lobbies");
    CHECK(panel.poll() == PanelAction::lobby_command);
    panel.take_lobby_command();
    panel.show(Notice::none, {}, true, true);
    CHECK(panel.scan_directories(1.) == PanelAction::lobby_command);
    CHECK(panel.take_lobby_command().at("type") == "lobby_list");
}

}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    std::vector<std::string> problems;
    shipped_locales = vmod::Localization::load_directory(std::filesystem::path(argv[1]) / "locales", problems);
    for (const auto& problem : problems) std::cerr << problem << '\n';
    if (!problems.empty()) return 1;
    return run_tests({debug_play_runs_preserve_results_and_recognize_same_scene_restarts,
                      directory_remains_visible_until_a_server_is_selected,
                      companions_keep_their_match_when_the_same_lobby_leader_waits_outside,
                      server_heading_signals_loading_once_and_returns_to_idle_after_refresh,
                      server_directory_submits_only_new_visible_content,
                      empty_directory_shows_an_empty_state_and_allows_cancellation,
                      online_automatic_choice_can_be_cancelled_and_connected_status_uses_server_totals,
                      lobby_name_is_validated_before_create,
                      lobby_map_picker_mouse_back_keeps_the_editor_and_escape_dismisses_it,
                      delayed_directory_does_not_open_the_menu_during_a_level,
                      lobby_menu_creates_a_group_and_exposes_authorized_controls,
                      lobby_start_control_uses_ready_population_without_enrolling_the_owner,
                      lobby_code_input_normalizes_case_and_separators,
                      global_lobby_menu_joins_on_click_and_keeps_errors_actionable,
                      matchmaking_menu_uses_live_counts_and_a_current_confirmation,
                      queue_notices_expire_and_follow_the_current_context,
                      master_login_is_cancellable,
                      infection_queue_card_and_lobby_settings_share_the_catalog_rules,
                      search_details_preserve_elapsed_time_and_hide_stale_counts,
                      local_server_connection_transitions_from_waiting_to_the_server_page,
                      offline_menu_waits_for_explicit_discord_sign_in,
                      appearance_uses_a_separate_page_for_hosts_and_guests,
                      opacity_settings_follow_the_current_mode,
                      roster_separates_identity_status_and_local_marker,
                      roster_paging_and_forced_dismissal_preserve_navigation,
                      compact_roster_keeps_localized_identity_and_location_together,
                      online_pages_follow_language_changes_and_preserve_server_data,
                      server_row_actions_follow_identity_across_refresh_and_discard_stale_targets,
                      lobby_rows_recheck_membership_capacity_and_node_incarnation,
                      stable_captions_survive_english_edits_and_fit_a_narrow_page,
                      post_match_actions_wait_for_the_current_server_response,
                      post_match_results_page_all_players_and_leave_through_the_footer,
                      infection_post_match_ranks_survivors_by_score_in_both_languages,
                      series_post_match_separates_places_from_comments,
                      post_match_refreshes_cached_rows_for_language_and_match_changes,
                      lobby_pager_crosses_directory_chunks_without_extra_navigation_buttons,
                      directory_scans_are_periodic_and_late_replies_preserve_navigation,
                      lobby_footer_leaves_members_and_closes_for_the_owner,
                      hidden_disconnect_discards_the_old_lobby_before_same_identity_reconnects,
                      delayed_directory_replies_cannot_cancel_an_inflight_lobby_join,
                      global_lobby_scanning_starts_after_admission});
}