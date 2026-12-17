#pragma once

#include "ui/hud/round_hud.hpp"

#include "gameplay/levels.hpp"
#include "gameplay/match_prompt.hpp"
#include "notice.hpp"
#include "network/online_request.hpp"
#include "ui/player_opacity.hpp"
#include "gameplay/round.hpp"
#include "protocol/protocol.hpp"

#include <vmod/localization.hpp>
#include <vmod/sdk.hpp>

#include <span>

namespace multiplayer {

enum class PanelAction { none, leave, debug, sign_in, select_online, refresh_online, automatic_online, cancel_online,
                         lobby_command, free_roam, queue_command, save_opacity };

namespace panel_detail {

enum class CommandKind {
    none, previous, next,
    leave = 8, network_debug = 11,
    select_online = 15, refresh_online, cancel_online, automatic_online = 19,
    close_page,
    open_player_lobbies, lobby_refresh, lobby_create, lobby_view, lobby_edit, lobby_name, lobby_mode, lobby_route,
    lobby_levels, lobby_capacity, lobby_privacy, lobby_duration, lobby_apply, lobby_back, lobby_ready, lobby_start, lobby_leave,
    lobby_join,
    lobby_enter_code, lobby_edit_code, lobby_use_code, lobby_show_code, lobby_copy_code, lobby_rotate_code, lobby_paste_code,
    entry_find, entry_free_roam, entry_lobbies, entry_servers, discord_login,
    queue_cancel, queue_accept, queue_decline, queue_back,
    post_match_play, post_match_roam,
    open_appearance, back_from_appearance, default_opacity,
    toggle_opacity_modes, edit_opacity, toggle_nearby_opacity, toggle_exclude_pursuers, pick_opacity_mode,
    pick_level = 68, pick_node, pick_lobby, pick_queue_mode
};

struct LobbyIdentity {
    std::uint32_t id{};
    std::string node;
    std::string instance;

    bool operator==(const LobbyIdentity&) const = default;
};

struct Command {
    CommandKind kind;
    std::size_t index{};
    std::string key;
    LobbyIdentity lobby;

    Command(CommandKind kind, std::size_t index = 0) : kind(kind), index(index) {}
    Command(CommandKind kind, std::string_view key) : kind(kind), key(key) {}
    Command(CommandKind kind, LobbyIdentity lobby) : kind(kind), lobby(std::move(lobby)) {}

    bool operator==(const Command&) const = default;
};

}

class Panel {
public:
    Panel(const vmod_api& api, const vmod::Localization& localization);
    std::string title() const;
    std::string opacity_title() const;
    uint32_t discord_artwork() const noexcept { return discord_artwork_; }
    void update_language() noexcept;
    ~Panel() { close(); }

    void open(bool in_room, bool connecting);
    void open_opacity_options() noexcept;
    void close() noexcept;
    void discard_actions() noexcept;
    PanelAction poll();
    PanelAction scan_directories(double now);
    bool take_clipboard_request() noexcept { return std::exchange(clipboard_requested_, false); }
    void paste_lobby_code(std::string_view);
    void submitted(PanelAction action);
    void signing_in(bool pending);
    bool signing_in() const noexcept { return signing_in_; }
    void online_session(bool value) noexcept {
        online_session_ = value;
        online_selection_pending_ = false;
        directory_received_ = queue_available_ = queue_pending_ = false;
        queue_reply_ = {};
        queue_started_at_.reset();
    }
    void infection_available(bool value) noexcept { infection_available_ = value; }
    void simulation_pool(bool value) noexcept { simulation_pool_ = value; }
    void room_mode(std::string_view value) { room_mode_ = value; }
    void online_nodes(Json nodes, double now = 0.);
    std::string selected_online_node() const;
    Json take_lobby_command() { return std::exchange(lobby_command_, {}); }
    void lobby_message(const Json&);
    void lobby_result(const Json& request, Notice);
    PanelAction post_match_message(const Json&);
    void clear_post_match();
    void post_match_send_failed() noexcept { post_match_pending_ = false; }
    std::uint32_t post_match() const noexcept { return recent_match_; }
    Json take_queue_command() { return std::exchange(queue_command_, {}); }
    void queue_message(const Json&, double now);
    bool queue_visible() const noexcept;
    bool awaiting_login() const noexcept { return page_ == Page::offline; }
    bool visible() const noexcept { return page_ != Page::closed; }
    Json debug_state() const;
    std::optional<MatchPrompt> match_prompt(double now) const;
    std::string_view searching_mode() const;
    PanelAction answer_match(MatchAnswer, double now);
    void show(Notice status, std::span<const std::string> roster, bool in_room, bool connecting,
              const OnlineConnectionSummary& server = {}, PlayerId local_player = 0, double now = 0.);

    const PlayerOpacity& player_opacity() const noexcept { return player_opacity_; }
    void player_opacity(const PlayerOpacity& value, bool save_failed = false) noexcept {
        player_opacity_ = value;
        opacity_notice_ = save_failed ? OpacityNotice::save_failed : OpacityNotice::none;
    }

private:
    class Layout;
    struct RenderedAction {
        std::uint32_t id;
        panel_detail::Command command;
        bool enabled;
        bool accepts_draft;
    };

    struct ServerDirectoryView {
        std::array<char, 5> language;
        std::uint32_t screen;
        float width, height;
        Notice status;
        std::size_t page;
        std::optional<std::size_t> selected;
        bool loading;
        bool has_directory;
        bool show_empty;

        bool operator==(const ServerDirectoryView&) const = default;
    };

    enum class Page { closed, offline = 2, joining, lobby, servers = 6,
                      player_lobbies, player_lobby, lobby_settings, lobby_level, lobby_join, lobby_code_entry, lobby_code_owner,
                      multiplayer, queue_modes, queue_wait, queue_offer, post_match, appearance };
    enum class OpacityNotice { none, invalid_percent, save_failed };

    struct LobbyFeedback {
        std::uint32_t request{};
        Notice notice{};
        double expires_at{};
        bool waiting_for_membership{};
    };

    static void VMOD_CALL selected(void*, std::uint32_t action, vmod_string text) noexcept;
    void navigate(Page page) noexcept;
    vmod::Translator translator() const;
    void open_lobby_editor(bool editing);
    void open_code_entry();
    panel_detail::CommandKind back_command() const noexcept;
    PanelAction join_selected_lobby();
    PanelAction leave_player_lobby();
    void clear_lobby_membership();
    PanelAction lobby_action(Json, bool automatic = false);
    PanelAction queue_action(Json);

    const vmod_api& api_;
    const vmod::Localization& localization_;
    uint32_t player_artwork_ = 0;
    uint32_t discord_artwork_ = 0;
    std::string room_mode_;
    std::array<char, 5> language_{'e', 'n', 'g', 0, 0};
    Page page_ = Page::closed;
    Page appearance_return_ = Page::offline;
    PlayerOpacity player_opacity_;
    std::size_t opacity_mode_{};
    bool opacity_modes_open_{};
    OpacityNotice opacity_notice_{};
    std::vector<RenderedAction> rendered_actions_;
    std::uint32_t next_action_id_ = 1;
    std::uint32_t action_{};
    std::optional<panel_detail::CommandKind> native_back_;
    struct PendingEdit {
        panel_detail::CommandKind field;
        std::string text;
    };
    std::optional<PendingEdit> pending_edit_;
    bool edit_failed_{};
    Json online_nodes_ = Json::array();
    std::optional<ServerDirectoryView> rendered_server_directory_;
    std::optional<std::size_t> selected_node_;
    std::size_t page_index_{};
    std::size_t last_page_{};
    bool signing_in_{};
    bool online_session_{};
    bool online_selection_pending_{};
    bool infection_available_{};
    bool simulation_pool_{};
    bool directory_received_{};
    bool session_connected_{};
    std::string connected_node_;
    Json player_lobbies_ = Json::array();
    Json player_lobby_;
    Json selected_lobby_;
    Json lobby_draft_;
    Json lobby_command_;
    std::string lobby_code_input_;
    unsigned directory_page_{};
    unsigned directory_pages_ = 1;
    bool directory_back_page_{};
    double next_directory_scan_{};
    bool clipboard_requested_{};
    bool editing_lobby_{};
    LobbyFeedback lobby_feedback_;
    std::uint32_t next_lobby_request_{1};
    PlayerId local_player_{};
    unsigned server_capacity_ = max_players;
    std::uint32_t lobby_draft_revision_{};
    std::uint32_t recent_match_{};
    std::optional<MatchSnapshot> recent_results_;
    std::optional<MatchResults> recent_results_view_;
    bool post_match_pending_{};
    Json queue_reply_;
    Json queue_command_;
    bool queue_available_{};
    bool queue_pending_{};
    Notice queue_notice_ = Notice::none;
    double queue_notice_until_{};
    double queue_received_at_{};
    std::optional<double> queue_started_at_;
    double offer_seconds_left_{};
    double last_ui_at_{};
};

}