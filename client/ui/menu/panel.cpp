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

Panel::Panel(const vmod_api& api, const vmod::Localization& localization)
    : api_(api), localization_(localization) {
    update_language();
    if (vmod::supports(&api_, VMOD_CAP_MENU_LAYOUT) && api_.register_menu_art) {
        const vmod_menu_artwork image{vmod::view("ui/player.png"), 50, 50};
        if (api_.register_menu_art(api_.context, &image, &player_artwork_) != VMOD_OK)
            throw std::runtime_error("Could not load the player icon.");
        const vmod_menu_artwork discord{vmod::view("ui/discord.png"), 64, 48};
        if (api_.register_menu_art(api_.context, &discord, &discord_artwork_) != VMOD_OK)
            throw std::runtime_error("Could not load the Discord icon.");
    }
}

void Panel::update_language() noexcept {
    if (vmod::supports(&api_, VMOD_CAP_MENU_PAGE) && api_.get_menu_language) {
        auto language = language_;
        if (api_.get_menu_language(api_.context, language.data()) == VMOD_OK && language.front()) {
            language.back() = '\0';
            if (language_ != language) {
                language_ = language;
                recent_results_view_.reset();
            }
        }
    }
}

vmod::Translator Panel::translator() const {
    return vmod::Translator(localization_, language_.data());
}

std::string Panel::title() const {
    return caption(translator(), multiplayer_entry);
}

std::string Panel::opacity_title() const {
    return translator().text("Player opacity");
}

void Panel::open_opacity_options() noexcept {
    if (page_ != Page::closed) return;
    appearance_return_ = Page::closed;
    navigate(Page::appearance);
}

void Panel::open(bool in_room, bool connecting) {
    update_language();
    if (page_ != Page::closed) return;
    const auto queue = queue_reply_.is_object() ? queue_reply_.value("state", "") : "";
    if (in_room && recent_match_) navigate(Page::post_match);
    else if (online_session_ && connecting && queue == "offer") navigate(Page::queue_offer);
    else if (online_session_ && connecting && (queue == "searching" || queue == "joining")) navigate(Page::queue_wait);
    else if (in_room && player_lobby_.is_object()) navigate(Page::player_lobby);
    else if (in_room) navigate(online_session_ ? Page::multiplayer : Page::lobby);
    else if (!connecting) navigate(Page::offline);
    else navigate(online_session_ && directory_received_ && !online_selection_pending_ ? Page::servers : Page::joining);
}

void Panel::close() noexcept {
    if (page_ != Page::closed && api_.show_styled_menu_page
        && api_.show_styled_menu_page(api_.context, nullptr) != VMOD_OK && api_.log)
        api_.log(api_.context, vmod::view("Vector Multiplayer failed to close the menu."));
    if (page_ == Page::lobby_level) {
        lobby_draft_ = {};
        editing_lobby_ = false;
        lobby_draft_revision_ = 0;
    }
    navigate(Page::closed);
    lobby_code_input_.clear();
}

void Panel::submitted(PanelAction action) {
    if (action == PanelAction::select_online || action == PanelAction::automatic_online) {
        directory_received_ = false;
        const bool stay_connected = action == PanelAction::automatic_online && session_connected_;
        online_selection_pending_ = !stay_connected;
        navigate(stay_connected ? Page::multiplayer : Page::joining);
    }
}

void Panel::online_nodes(Json nodes, double now) {
    if (!nodes.is_array() || nodes.size() > 16) throw std::runtime_error("Invalid server directory");
    if (online_nodes_ != nodes) {
        const auto previous = selected_online_node();
        const auto candidates = online_candidates(nodes, previous);
        const auto selected = candidates.empty() ? nodes.end() : std::ranges::find_if(nodes, [&](const Json& node) {
            return node.value("id", std::string{}) == candidates.front();
        });
        selected_node_ = selected == nodes.end() ? std::nullopt
            : std::optional{static_cast<std::size_t>(selected - nodes.begin())};
        online_nodes_ = std::move(nodes);
        rendered_server_directory_.reset();
    }
    directory_received_ = true;
    if (page_ == Page::joining && !online_selection_pending_) navigate(Page::servers);
    if (page_ == Page::servers) next_directory_scan_ = now + server_directory_refresh_seconds;
}

PanelAction Panel::scan_directories(double now) {
    if (!std::isfinite(now) || now < next_directory_scan_) return PanelAction::none;
    if (page_ == Page::servers && online_session_) {
        next_directory_scan_ = now + server_directory_refresh_seconds;
        return PanelAction::refresh_online;
    }
    if (page_ == Page::player_lobbies && (session_connected_ || online_session_)) {
        next_directory_scan_ = now + 1.;
        return lobby_action({{"type", "lobby_list"}, {"page", directory_page_}}, true);
    }
    return PanelAction::none;
}

void Panel::open_code_entry() {
    lobby_code_input_.clear();
    clipboard_requested_ = true;
    navigate(Page::lobby_code_entry);
}

void Panel::paste_lobby_code(std::string_view text) {
    if (page_ != Page::lobby_code_entry) return;
    if (auto code = normalize_lobby_code(text)) {
        code->insert(4, "-");
        lobby_code_input_ = std::move(*code);
    }
}

PanelAction Panel::join_selected_lobby() {
    if (lobby_feedback_.waiting_for_membership || !selected_lobby_.is_object()) return PanelAction::none;
    const auto identity = lobby_identity(selected_lobby_);
    const auto row = std::ranges::find_if(player_lobbies_, [&](const Json& lobby) {
        return identity == lobby_identity(lobby);
    });
    if (row == player_lobbies_.end() || !has_lobby_space(*row)) return PanelAction::none;
    selected_lobby_ = *row;
    if (selected_lobby_.contains("node")) {
        return lobby_action({{"type", "online_join_lobby"}, {"lobby", selected_lobby_.at("id")},
            {"node", selected_lobby_.at("node")}, {"server", selected_lobby_.at("server")},
            {"instance", selected_lobby_.at("instance")}});
    }
    return lobby_action({{"type", "lobby_join"}, {"lobby", selected_lobby_.at("id")}});
}

PanelAction Panel::leave_player_lobby() {
    if (!player_lobby_.is_object()) return PanelAction::none;
    const bool owner = player_lobby_.value("owner", 0u) == local_player_;
    return lobby_action({{"type", owner ? "lobby_close" : "lobby_leave"}, {"lobby", player_lobby_.at("id")}});
}

std::string Panel::selected_online_node() const {
    if (!selected_node_ || *selected_node_ >= online_nodes_.size()) return {};
    return online_nodes_[*selected_node_].value("id", std::string{});
}

void Panel::signing_in(bool pending) {
    signing_in_ = pending;
    if (page_ == Page::closed) return;
    if (pending) navigate(Page::joining);
}

PanelAction Panel::lobby_action(Json command, bool automatic) {
    const auto type = command.value("type", std::string{});
    if (!automatic && type != "post_match" && type != "online_cancel_lobby") {
        const bool joining = type == "lobby_join" || type == "lobby_join_code"
            || type == "online_join_lobby" || type == "online_resolve_lobby_code";
        const bool directory = type == "lobby_list";
        if (!next_lobby_request_) ++next_lobby_request_;
        lobby_feedback_ = {next_lobby_request_++,
            joining ? Notice::joining_lobby : directory ? Notice::loading_lobbies : Notice::none,
            last_ui_at_ + 35., joining || type == "lobby_create" || type == "lobby_edit"};
        command["lobby_request"] = lobby_feedback_.request;
    }
    lobby_command_ = std::move(command);
    return PanelAction::lobby_command;
}

PanelAction Panel::queue_action(Json command) {
    queue_pending_ = command.value("operation", "") != "status";
    if (queue_pending_) queue_notice_ = Notice::none;
    queue_command_ = std::move(command);
    return PanelAction::queue_command;
}

bool Panel::queue_visible() const noexcept {
    return page_ == Page::queue_modes || page_ == Page::queue_wait || page_ == Page::queue_offer;
}

std::optional<MatchPrompt> Panel::match_prompt(double now) const {
    if (!queue_available_ || !queue_reply_.is_object() || queue_reply_.value("state", "") != "offer") return {};
    const auto offer = queue_reply_.find("offer");
    if (offer == queue_reply_.end() || !offer->is_object()) return {};
    const auto id = offer->find("id");
    const auto mode = offer->find("mode");
    const auto stamp = number(queue_reply_.value("server_now", Json{}));
    const auto deadline = number(offer->value("deadline", Json{}));
    if (id == offer->end() || !id->is_string() || mode == offer->end() || !mode->is_string() || !stamp || !deadline) return {};
    const auto left = std::min(15., *deadline - *stamp - std::max(0., now - queue_received_at_));
    if (left <= 0) return {};
    return MatchPrompt{id->get_ref<const std::string&>(), mode->get_ref<const std::string&>(),
        left, queue_reply_.value("accepted", false), queue_pending_};
}

std::string_view Panel::searching_mode() const {
    if (!queue_reply_.is_object() || queue_reply_.value("state", "") != "searching") return {};
    const auto mode = queue_reply_.find("mode");
    return mode != queue_reply_.end() && mode->is_string() ? mode->get_ref<const std::string&>() : std::string_view{};
}

PanelAction Panel::answer_match(MatchAnswer answer, double now) {
    const auto offer = match_prompt(now);
    if (!offer || offer->pending || answer == MatchAnswer::none || (answer == MatchAnswer::accept && offer->accepted))
        return PanelAction::none;
    return queue_action({{"operation", answer == MatchAnswer::accept ? "accept" : "decline"}, {"assignment", offer->id}});
}

void Panel::queue_message(const Json& message, double now) {
    queue_pending_ = false;
    const bool failed = message.value("type", Json{}) == "bridge_queue_error";
    const auto error = message.value("error", Json{});
    auto notice = failed
        ? online_notice(message.value("reason", std::string{}), message.value("text", std::string{}), Notice::queue_failed)
        : error.is_string() ? queue_notice(error.get_ref<const std::string&>()) : Notice::none;
    if (notice == Notice::none && failed) notice = Notice::queue_failed;
    if (notice != queue_notice_) {
        queue_notice_ = notice;
        const bool transient = notice == Notice::stale_assignment || notice == Notice::assignment_committed
            || notice == Notice::already_assigned || notice == Notice::queue_full;
        queue_notice_until_ = transient ? now + 5. : 0.;
    }
    if (failed) {
        const auto diagnostic = message.value("text", std::string{});
        if (!diagnostic.empty() && api_.log) api_.log(api_.context, vmod::view(diagnostic));
        queue_available_ = false;
        return;
    }
    const auto state = message.value("state", "");
    const auto previous_mode = queue_reply_.is_object() ? queue_reply_.value("mode", Json{}) : Json{};
    if (state == "searching" && (!queue_started_at_ || previous_mode != message.value("mode", Json{})))
        queue_started_at_ = now;
    if (state == "idle" || state == "started") queue_started_at_.reset();
    const auto previous_offer = match_prompt(now);
    queue_reply_ = message;
    queue_available_ = true;
    queue_received_at_ = now;
    if (!queue_visible()) return;
    if (state == "offer") {
        const auto current = match_prompt(now);
        if (page_ != Page::queue_offer || !previous_offer || !current || current->id != previous_offer->id)
            navigate(Page::queue_offer);
    }
    else if (state == "searching" || state == "joining" || state == "started") navigate(Page::queue_wait);
    else navigate(Page::queue_modes);
}

void Panel::open_lobby_editor(bool editing) {
    editing_lobby_ = editing;
    if (editing) {
        lobby_draft_ = Json::object();
        for (const auto key : {"name", "mode", "route", "level", "capacity", "invite_only"}) {
            lobby_draft_[key] = player_lobby_.at(key);
        }
        lobby_draft_["duration_seconds"] = player_lobby_.value("duration_seconds", default_lobby_duration);
        lobby_draft_revision_ = player_lobby_.at("settings_revision").get<std::uint32_t>();
    } else {
        lobby_draft_ = {{"name", "Practice"}, {"mode", server_capacity_ == 1 ? "one_life" : "team"},
            {"route", route_id(Route::single)}, {"level", levels()[default_lobby_level()]}, {"capacity", server_capacity_}, {"invite_only", false},
            {"duration_seconds", default_lobby_duration}};
    }
    navigate(Page::lobby_settings);
}

void Panel::clear_post_match() {
    recent_match_ = 0;
    recent_results_.reset();
    recent_results_view_.reset();
    post_match_pending_ = false;
    if (page_ == Page::post_match) navigate(online_session_ ? Page::multiplayer : Page::lobby);
}

PanelAction Panel::post_match_message(const Json& message) {
    const auto id = integer(message.value("match", Json{}), UINT32_MAX);
    if (!id || !*id) return PanelAction::none;
    const auto type = message.value("type", Json{});
    if (type == "post_match_ready") {
        if (page_ == Page::post_match && *id != recent_match_) page_index_ = 0;
        recent_match_ = *id;
        recent_results_ = decode_match_snapshot(message.value("results", Json{}));
        recent_results_view_.reset();
        post_match_pending_ = false;
        return PanelAction::none;
    }
    if (*id != recent_match_) return PanelAction::none;
    if (type == "post_match_clear") {
        clear_post_match();
        return PanelAction::none;
    }
    if (!post_match_pending_) return PanelAction::none;
    post_match_pending_ = false;
    if (type == "post_match_error") {
        if (message.value("error", Json{}) == "post_match_expired") clear_post_match();
        return PanelAction::none;
    }
    if (type != "post_match_done") return PanelAction::none;
    const auto next = message.value("next", Json{});
    clear_post_match();
    if (next == "lobby") {
        navigate(Page::player_lobby);
    } else if (next == "roam") {
        close();
    } else if (next == "search") {
        navigate(Page::queue_wait);
        return queue_action({{"operation", "enqueue"}, {"mode", message.value("mode", Json{})}});
    }
    return PanelAction::none;
}

void Panel::clear_lobby_membership() {
    player_lobby_ = {};
    if (page_ == Page::player_lobby || page_ == Page::lobby_code_owner
        || (editing_lobby_ && (page_ == Page::lobby_settings || page_ == Page::lobby_level)))
        navigate(Page::player_lobbies);
    editing_lobby_ = false;
    lobby_draft_revision_ = 0;
}

void Panel::lobby_message(const Json& message) {
    const auto type = message.value("type", std::string{});
    if (type == "bridge_server_switch" || type == "bridge_reconnecting") {
        queue_notice_ = Notice::none;
        discard_actions();
        clear_lobby_membership();
        clear_post_match();
        if (type == "bridge_reconnecting") {
            queue_available_ = queue_pending_ = false;
            queue_reply_ = {};
            queue_started_at_.reset();
            if (queue_visible()) navigate(Page::queue_modes);
        }
    }
    const auto request = message.value("lobby_request", Json{});
    const bool current = lobby_feedback_.request && request == lobby_feedback_.request;
    if (type == "lobby_error" || type == "bridge_lobby_error") {
        if (const auto error = message.find("error"); error != message.end() && error->is_string()) {
            lobby_result(request, lobby_notice(error->get_ref<const std::string&>()));
        } else {
            const auto notice = online_notice(message.value("reason", std::string{}),
                message.value("text", std::string{}), Notice::lobby_failed);
            lobby_result(request, notice == Notice::none ? Notice::lobby_failed : notice);
        }
        return;
    }
    if (type == "lobby_state") {
        if (queue_notice_until_ > 0) queue_notice_ = Notice::none;
        const bool open_lobby = current && lobby_feedback_.waiting_for_membership;
        if (current) lobby_feedback_ = {};
        auto updated = message.value("lobby", Json{});
        if (player_lobby_.is_object() && updated.is_object() && lobby_identity(player_lobby_) != lobby_identity(updated)) {
            discard_actions();
            clear_lobby_membership();
        }
        player_lobby_ = std::move(updated);
        if (player_lobby_.is_object() && open_lobby
            && (page_ == Page::lobby_settings || page_ == Page::lobby_join || page_ == Page::lobby_code_entry)) {
            lobby_code_input_.clear();
            navigate(Page::player_lobby);
        }
        if (player_lobby_.is_null()) clear_lobby_membership();
        if (page_ == Page::lobby_code_owner && !player_lobby_.contains("invite_code")) navigate(Page::player_lobby);
    }
    if (type == "lobby_directory" || type == "bridge_lobbies") {
        if (current) lobby_feedback_ = {};
        player_lobbies_ = Json::array();
        if (const auto entries = message.find("lobbies"); entries != message.end() && entries->is_array()) {
            for (const auto& entry : *entries) {
                if (!entry.is_object()) continue;
                auto row = type == "bridge_lobbies" ? entry.value("lobby", Json{}) : entry;
                if (!row.is_object() || row.value("invite_only", true)) continue;
                if (type == "bridge_lobbies") {
                    row["node"] = entry.value("node", std::string{});
                    row["server"] = entry.value("server", std::string{});
                    row["instance"] = entry.value("instance", std::string{});
                }
                player_lobbies_.push_back(std::move(row));
            }
        }
        const auto previous_directory_page = directory_page_;
        directory_page_ = message.value("page", 0u);
        directory_pages_ = message.value("pages", 1u);
        if (page_ == Page::player_lobbies && previous_directory_page != directory_page_)
            page_index_ = directory_back_page_ && !player_lobbies_.empty() ? (player_lobbies_.size() - 1) / directory_rows : 0;
        directory_back_page_ = false;
    }
}

void Panel::lobby_result(const Json& request, Notice notice) {
    if (!lobby_feedback_.request || request != lobby_feedback_.request) return;
    lobby_feedback_ = {0, notice, last_ui_at_ + 5.};
}

Json Panel::debug_state() const {
    static constexpr std::array pages{"closed", "", "offline", "joining", "lobby", "", "servers",
        "player_lobbies", "player_lobby", "lobby_settings", "lobby_level", "lobby_join", "lobby_code_entry", "lobby_code_owner",
        "multiplayer", "queue_modes", "queue_wait", "queue_offer", "post_match", "appearance"};
    Json actions = Json::array();
    for (const auto& action : rendered_actions_) {
        auto key = action.command.key;
        if (action.command.kind == panel_detail::CommandKind::pick_queue_mode) {
            if (const auto* mode = mode_descriptor(static_cast<Mode>(action.command.index))) key = mode->wire_name;
        }
        actions.push_back({{"id", action.id}, {"kind", unsigned(action.command.kind)}, {"key", key},
            {"index", action.command.index}, {"lobby", action.command.lobby.id}, {"enabled", action.enabled}});
    }
    return {{"page", pages.at(unsigned(page_))}, {"actions", std::move(actions)}, {"lobby", player_lobby_},
        {"queue", queue_reply_}, {"local_player", local_player_}, {"pending", queue_pending_}};
}

}