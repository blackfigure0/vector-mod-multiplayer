#include <cstdio>
#include <exception>
#include "panel_options.hpp"
#include "panel.hpp"
#include "protocol/route_wire.hpp"

#include "gameplay/lobbies.hpp"
#include "panel_text.hpp"
#include "ui/hud/round_hud.hpp"
#include "ui/text_layout.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <stdexcept>
#include <utility>

namespace multiplayer {
using namespace panel_detail;
using enum panel_detail::CommandKind;

void Panel::discard_actions() noexcept {
    rendered_actions_.clear();
    rendered_server_directory_.reset();
    action_ = 0;
    native_back_.reset();
    pending_edit_.reset();
}

void Panel::navigate(Page page) noexcept {
    discard_actions();
    lobby_feedback_ = {};
    if (page != Page::queue_modes && page != Page::queue_wait && page != Page::queue_offer
        && queue_notice_until_ > 0) queue_notice_ = Notice::none;
    if (page != Page::joining && page != Page::closed) online_selection_pending_ = false;
    if (page == Page::appearance) opacity_notice_ = OpacityNotice::none;
    opacity_modes_open_ = false;
    page_ = page;
    page_index_ = last_page_ = 0;
    next_directory_scan_ = last_ui_at_ + (page == Page::servers ? server_directory_refresh_seconds : 1.);
}

CommandKind Panel::back_command() const noexcept {
    switch (page_) {
    case Page::post_match: return post_match_roam;
    case Page::queue_offer: return queue_decline;
    case Page::queue_modes: case Page::queue_wait: return queue_back;
    case Page::offline: return close_page;
    case Page::servers: return cancel_online;
    case Page::joining: return online_session_ ? cancel_online : close_page;
    case Page::player_lobbies: case Page::player_lobby: case Page::lobby_settings:
    case Page::lobby_join: case Page::lobby_code_entry: case Page::lobby_code_owner: return lobby_back;
    case Page::appearance: return back_from_appearance;
    default: return close_page;
    }
}

void VMOD_CALL Panel::selected(void* context, std::uint32_t action, vmod_string text) noexcept {
    auto& panel = *static_cast<Panel*>(context);
    if (!action) {
        panel.navigate(Page::closed);
        return;
    }
    if (panel.page_ == Page::closed || panel.rendered_actions_.empty()) return;
    if (action == static_cast<std::uint32_t>(VMOD_MENU_BACK)) {
        panel.action_ = 0;
        panel.native_back_ = panel.back_command();
        return;
    }
    const auto rendered = std::ranges::find(panel.rendered_actions_, action, &RenderedAction::id);
    if (rendered == panel.rendered_actions_.end()
        || (!rendered->enabled && !(rendered->accepts_draft && panel.pending_edit_))) return;
    const auto fail = [&](const char* detail) noexcept {
        panel.pending_edit_.reset();
        panel.action_ = 0;
        if (!panel.edit_failed_ && panel.api_.log) {
            char message[384]{};
            std::snprintf(message, sizeof(message), "Could not buffer the menu edit (%s)", detail);
            panel.api_.log(panel.api_.context, vmod::view(message));
        }
        panel.edit_failed_ = true;
    };
    try {
        switch (rendered->command.kind) {
        case lobby_name: case lobby_edit_code: case edit_opacity:
            panel.pending_edit_ = PendingEdit{rendered->command.kind,
                text.data ? std::string(text.data, text.size) : std::string{}};
            panel.edit_failed_ = false;
            return;
        default: break;
        }
        panel.native_back_.reset();
        panel.action_ = action;
    } catch (const std::exception& error) {
        fail(error.what());
    } catch (...) {
        fail("Unknown exception");
    }
}

PanelAction Panel::poll() {
    const auto id = std::exchange(action_, 0u);
    const auto back = std::exchange(native_back_, std::nullopt);
    auto edit = std::exchange(pending_edit_, std::nullopt);
    if (edit) {
        switch (edit->field) {
        case lobby_name: lobby_draft_["name"] = std::move(edit->text); break;
        case lobby_edit_code: lobby_code_input_ = std::move(edit->text); break;
        case edit_opacity:
            if (const auto percent = parse_player_opacity(edit->text)) {
                player_opacity_.percentages[opacity_mode_] = *percent;
                opacity_notice_ = OpacityNotice::none;
                return PanelAction::save_opacity;
            }
            opacity_notice_ = OpacityNotice::invalid_percent;
            break;
        default: break;
        }
    }
    const auto rendered = std::ranges::find(rendered_actions_, id, &RenderedAction::id);
    if (page_ == Page::closed || (!back && (rendered == rendered_actions_.end()
        || (!rendered->enabled && !(rendered->accepts_draft && edit))))) return PanelAction::none;
    const Command command = back ? Command(*back) : rendered->command;
    const auto action = command.kind;
    switch (action) {
    case previous:
        if (page_ == Page::player_lobbies && !page_index_ && directory_page_) {
            directory_back_page_ = true;
            return lobby_action({{"type", "lobby_list"}, {"page", directory_page_ - 1}});
        }
        if (page_index_) --page_index_;
        break;
    case next:
        if (page_ == Page::player_lobbies && page_index_ == last_page_ && directory_page_ + 1 < directory_pages_) {
            directory_back_page_ = false;
            return lobby_action({{"type", "lobby_list"}, {"page", directory_page_ + 1}});
        }
        page_index_ = std::min(last_page_, page_index_ + 1);
        break;
    case close_page: close(); break;
    case open_appearance:
        appearance_return_ = page_;
        navigate(Page::appearance);
        break;
    case back_from_appearance:
        if (std::exchange(opacity_modes_open_, false)) break;
        if (appearance_return_ == Page::closed) close();
        else navigate(appearance_return_);
        break;
    case default_opacity:
        if (page_ != Page::appearance) break;
        player_opacity_ = {};
        opacity_modes_open_ = false;
        opacity_notice_ = OpacityNotice::none;
        return PanelAction::save_opacity;
    case toggle_opacity_modes:
        if (page_ == Page::appearance) opacity_modes_open_ = !opacity_modes_open_;
        break;
    case toggle_nearby_opacity:
        if (page_ != Page::appearance) break;
        player_opacity_.fade_nearby = !player_opacity_.fade_nearby;
        opacity_modes_open_ = false;
        opacity_notice_ = OpacityNotice::none;
        return PanelAction::save_opacity;
    case toggle_exclude_pursuers:
        if (page_ != Page::appearance || !player_opacity_.fade_nearby) break;
        player_opacity_.exclude_pursuers = !player_opacity_.exclude_pursuers;
        opacity_modes_open_ = false;
        opacity_notice_ = OpacityNotice::none;
        return PanelAction::save_opacity;
    case select_online:
        if (page_ == Page::servers) {
            const auto node = std::ranges::find_if(online_nodes_, [&](const Json& row) {
                return row.value("id", std::string{}) == command.key && available_online_node(row);
            });
            if (node != online_nodes_.end()) {
                selected_node_ = static_cast<std::size_t>(node - online_nodes_.begin());
                return PanelAction::select_online;
            }
        }
        break;
    case refresh_online: if (page_ == Page::servers) return PanelAction::refresh_online; break;
    case automatic_online:
        if (page_ == Page::servers) return PanelAction::automatic_online;
        break;
    case cancel_online:
        directory_received_ = false;
        navigate(session_connected_ ? Page::multiplayer : Page::offline);
        return PanelAction::cancel_online;
    case discord_login: return PanelAction::sign_in;
    case entry_find:
        navigate(Page::queue_modes);
        return queue_action({{"operation", "status"}});
    case entry_free_roam: return PanelAction::free_roam;
    case entry_lobbies:
        player_lobbies_ = Json::array();
        directory_page_ = 0;
        directory_pages_ = 1;
        navigate(Page::player_lobbies);
        return lobby_action({{"type", "lobby_list"}, {"page", 0}});
    case entry_servers:
        navigate(Page::servers);
        return PanelAction::refresh_online;
    case queue_back: navigate(Page::multiplayer); break;
    case queue_cancel:
        if (queue_reply_.is_object() && queue_reply_.value("state", "") == "searching")
            return queue_action({{"operation", "cancel"}});
        break;
    case queue_accept:
    case queue_decline:
        if (const auto result = answer_match(action == queue_accept ? MatchAnswer::accept : MatchAnswer::decline, last_ui_at_);
            result != PanelAction::none) return result;
        if (action == queue_decline && !queue_pending_) navigate(Page::queue_modes);
        break;
    case open_player_lobbies:
    case lobby_refresh: {
        auto page = action == open_player_lobbies ? 0u : directory_page_;
        directory_back_page_ = false;
        if (action == open_player_lobbies) {
            selected_lobby_ = {};
            player_lobbies_ = Json::array();
            directory_page_ = 0;
            directory_pages_ = 1;
        }
        if (page_ != Page::player_lobbies) navigate(Page::player_lobbies);
        next_directory_scan_ = last_ui_at_ + 1.;
        return lobby_action({{"type", "lobby_list"}, {"page", page}});
    }
    case lobby_create: if (session_connected_ && player_lobby_.is_null()) open_lobby_editor(false); break;
    case lobby_view: if (player_lobby_.is_object()) navigate(Page::player_lobby); break;
    case lobby_edit:
        if (player_lobby_.is_object() && player_lobby_.value("owner", 0u) == local_player_
            && !player_lobby_.value("playing", true)) open_lobby_editor(true);
        break;
    case lobby_mode: {
        const auto current = &lobby_mode_descriptor(lobby_draft_) - mode_descriptors.data();
        for (std::size_t offset = 1; offset < mode_descriptors.size(); ++offset) {
            const auto& mode = mode_descriptors[(current + offset) % mode_descriptors.size()];
            if (!mode.supports_lobby() || mode.minimum_players > server_capacity_
                || !client_supports_mode(mode, infection_available_)) continue;
            lobby_draft_["mode"] = mode.wire_name;
            lobby_draft_["capacity"] = std::max(lobby_draft_.value("capacity", 0u), mode.minimum_players);
            if (mode.single_map) lobby_draft_["route"] = route_id(Route::single);
            break;
        }
        break;
    }
    case lobby_route: {
        if (lobby_mode_descriptor(lobby_draft_).single_map) break;
        const auto current = std::ranges::find(route_ids, lobby_draft_.value("route", ""));
        const auto index = current == route_ids.end() ? 0u : static_cast<unsigned>(current - route_ids.begin() + 1);
        lobby_draft_["route"] = route_ids[index % route_ids.size()];
        break;
    }
    case lobby_levels: navigate(Page::lobby_level); break;
    case lobby_capacity: {
        const auto minimum = lobby_mode_descriptor(lobby_draft_).minimum_players;
        const auto current = lobby_draft_.value("capacity", minimum);
        const auto members = editing_lobby_ ? player_lobby_.value("players", 1u) : 1u;
        lobby_draft_["capacity"] = current >= server_capacity_ ? std::max(minimum, members) : current + 1;
        break;
    }
    case lobby_privacy: lobby_draft_["invite_only"] = !lobby_draft_.value("invite_only", false); break;
    case lobby_duration: {
        if (lobby_mode_descriptor(lobby_draft_).mode == Mode::hunter) break;
        const auto current = std::ranges::find(lobby_durations, lobby_draft_.value("duration_seconds", default_lobby_duration));
        const auto next = current == lobby_durations.end() ? 0u : static_cast<std::size_t>(current - lobby_durations.begin() + 1);
        lobby_draft_["duration_seconds"] = lobby_durations[next % lobby_durations.size()];
        break;
    }
    case lobby_apply: {
        const auto title = nickname(lobby_draft_.value("name", ""));
        if (lobby_feedback_.waiting_for_membership || !title) break;
        lobby_draft_["name"] = *title;
        auto request = Json{{"type", editing_lobby_ ? "lobby_edit" : "lobby_create"}, {"settings", lobby_draft_}};
        if (editing_lobby_) {
            if (!player_lobby_.is_object()) break;
            request["lobby"] = player_lobby_.at("id");
            request["settings_revision"] = lobby_draft_revision_;
        }
        return lobby_action(std::move(request));
    }
    case lobby_back:
        if (page_ == Page::player_lobby) return leave_player_lobby();
        if (lobby_feedback_.waiting_for_membership && ((page_ == Page::lobby_join && selected_lobby_.contains("node"))
            || (page_ == Page::lobby_code_entry && online_session_))) {
            const auto request = lobby_feedback_.request;
            lobby_code_input_.clear();
            navigate(Page::player_lobbies);
            return lobby_action({{"type", "online_cancel_lobby"}, {"lobby_request", request}});
        }
        if (page_ == Page::lobby_code_entry) lobby_code_input_.clear();
        if (page_ == Page::lobby_level) navigate(Page::lobby_settings);
        else if ((page_ == Page::lobby_settings && editing_lobby_) || page_ == Page::lobby_code_owner) navigate(Page::player_lobby);
        else if (page_ != Page::player_lobbies) navigate(Page::player_lobbies);
        else if (session_connected_) navigate(online_session_ ? Page::multiplayer : Page::lobby);
        else {
            navigate(Page::offline);
            return PanelAction::cancel_online;
        }
        break;
    case lobby_enter_code: open_code_entry(); break;
    case lobby_paste_code: clipboard_requested_ = page_ == Page::lobby_code_entry; break;
    case lobby_use_code:
        if (page_ == Page::lobby_code_entry && !lobby_feedback_.waiting_for_membership) {
            if (auto code = normalize_lobby_code(lobby_code_input_)) {
                return lobby_action({{"type", online_session_ ? "online_resolve_lobby_code" : "lobby_join_code"},
                    {"code", *code}});
            }
        }
        break;
    case lobby_show_code:
        if (player_lobby_.is_object() && player_lobby_.contains("invite_code")) navigate(Page::lobby_code_owner);
        break;
    case lobby_copy_code:
        if (player_lobby_.is_object() && player_lobby_.contains("invite_code")) {
            return lobby_action({{"type", "lobby_copy_code"}, {"code", player_lobby_.at("invite_code")}});
        }
        break;
    case lobby_rotate_code:
        if (player_lobby_.is_object() && player_lobby_.contains("invite_code")) {
            return lobby_action({{"type", "lobby_rotate_code"}, {"lobby", player_lobby_.at("id")}});
        }
        break;
    case lobby_join: return join_selected_lobby();
    case lobby_leave: return leave_player_lobby();
    case lobby_ready:
    case lobby_start: {
        if (!player_lobby_.is_object()) break;
        auto request = Json{{"type", action == lobby_ready ? "lobby_ready" : "lobby_start"},
            {"lobby", player_lobby_.at("id")}, {"settings_revision", player_lobby_.at("settings_revision")}};
        if (action == lobby_ready) {
            const auto& roster = player_lobby_.at("members");
            const auto member = std::ranges::find_if(roster, [&](const Json& entry) { return entry.value("player", 0u) == local_player_; });
            if (member == roster.end()) break;
            request["ready"] = !member->value("ready", false);
        }
        return lobby_action(std::move(request));
    }
    case leave: return PanelAction::leave;
    case network_debug: return PanelAction::debug;
    case post_match_play:
    case post_match_roam:
        if (page_ != Page::post_match || !recent_match_ || post_match_pending_) break;
        post_match_pending_ = true;
        return lobby_action({{"type", "post_match"}, {"match", recent_match_},
            {"choice", action == post_match_play ? "play" : "roam"}});
    case pick_queue_mode: {
        const auto* mode = mode_descriptor(static_cast<Mode>(command.index));
        if (mode && mode->supports_queue() && client_supports_mode(*mode, infection_available_)
            && session_connected_ && queue_available_ && !queue_pending_) {
            return queue_action({{"operation", "enqueue"}, {"mode", mode->wire_name}});
        }
        break;
    }
    case pick_lobby: {
        const auto lobby = std::ranges::find_if(player_lobbies_, [&](const Json& row) {
            return command.lobby == lobby_identity(row);
        });
        if (lobby == player_lobbies_.end() || !has_lobby_space(*lobby)) break;
        selected_lobby_ = *lobby;
        navigate(Page::lobby_join);
        return join_selected_lobby();
    }
    case pick_level:
        if (page_ == Page::lobby_level && command.index < level_count) {
            lobby_draft_["level"] = levels()[command.index];
            navigate(Page::lobby_settings);
        }
        break;
    case pick_opacity_mode:
        if (page_ == Page::appearance && opacity_modes_open_ && command.index < player_opacity_settings.size()) {
            opacity_mode_ = command.index;
            opacity_modes_open_ = false;
            opacity_notice_ = OpacityNotice::none;
        }
        break;
    case pick_node: {
        const auto node = std::ranges::find_if(online_nodes_, [&](const Json& row) {
            return row.value("id", std::string{}) == command.key && available_online_node(row);
        });
        if (node != online_nodes_.end()) selected_node_ = static_cast<std::size_t>(node - online_nodes_.begin());
        break;
    }
    case none: case lobby_name:
    case lobby_edit_code: case edit_opacity: break;
    }
    return PanelAction::none;
}

}