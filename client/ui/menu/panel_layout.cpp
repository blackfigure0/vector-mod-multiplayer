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

namespace {
std::uint32_t mode_artwork(const ModeDescriptor& mode) {
    return mode.artwork == ModeArtwork::hunter ? VMOD_MENU_ART_MODE_HUNTER : VMOD_MENU_ART_MODE_CLASSIC;
}

std::string duration_caption(const vmod::Translator& translator, unsigned seconds) {
    return translator.format("{minutes} min", {{"minutes", std::to_string(seconds / 60)}});
}

std::string selection(bool selected, std::string_view name) {
    return (selected ? "› " : "") + std::string(name);
}

std::string level_label(std::size_t index) {
    const auto number = index % 20;
    return std::to_string(index / 20 + 1) + "-" + std::to_string(number < 11 ? number + 1 : number - 10)
        + (number < 11 ? "" : " ★");
}

std::string_view visible_name(std::string_view name, std::size_t limit) {
    for (std::size_t i = 0; i < name.size(); ++i) {
        if ((static_cast<unsigned char>(name[i]) & 0xc0) == 0x80) continue;
        if (limit == 0) return name.substr(0, i);
        --limit;
    }
    return name;
}

struct PlayerRow {
    std::string name, status;
};

PlayerRow room_player(std::string_view row, bool local, const vmod::Translator& translator) {
    constexpr std::string_view separator = "  -  ";
    const auto split = row.rfind(separator);
    auto name = row.substr(0, split);
    constexpr std::string_view local_suffix = " (You)";
    if (local && name.ends_with(local_suffix)) name.remove_suffix(local_suffix.size());
    const auto level = split == std::string_view::npos ? std::string_view{} : row.substr(split + separator.size());
    const auto index = level_index(level);
    return {std::string(visible_name(name, 24)), index
        ? translator.text("Level") + " " + level_label(*index)
        : translator.text("Main menu")};
}


}

class Panel::Layout {
public:
    std::string title = "Multiplayer";
    bool main_background = false;

    Layout(Panel& panel, const vmod_menu_surface& surface)
        : panel_(panel), width_(surface.width >= 100 ? surface.width : 1360.f),
          height_(surface.height >= 100 ? surface.height : 768.f),
          scale_(std::min(width_ / 1360.f, height_ / 768.f)) {}

    void label(std::string_view value, float x, float y, float width = .88f, float font_size = 28, uint32_t flags = 0, uint32_t color = 0) {
        const auto text_width = bounded_text_width(width, x, .5f, 1.f);
        put(VMOD_MENU_LABEL, none, value, x, y, text_width, 0, font_size, VMOD_MENU_ART_NONE, flags);
        controls_.back().rgba = color;
    }
    void button(const Command& action, std::string_view value, float x, float y, float width = .25f,
                bool enabled = true, float height = 52, std::uint32_t art = VMOD_MENU_ART_ACTION, float font_size = 24,
                bool accepts_draft = false) {
        const auto flags = (enabled ? 0u : VMOD_MENU_DISABLED)
            | (accepts_draft && commit_on_click ? VMOD_MENU_ACCEPTS_DRAFT : 0u);
        put(VMOD_MENU_BUTTON, action, value, x, y, width, height, font_size, art, flags);
    }
    void main_button(const Command& action, std::string_view caption, float y, float x = .5f) {
        const auto height = height_units(.095f);
        const auto width = width_fraction(height * 636.f / 198.f);
        button(action, caption, x, y, width, true, height, VMOD_MENU_ART_MAIN_ACTION, 32);
    }
    void population_count(std::string_view count, float x, float y, float scale) {
        const auto icon_size = 88 * scale;
        const auto font_size = 88 * scale;
        const auto gap = 12 * scale;
        const auto digits = count == "\u2014" ? 1u : count.size();
        const auto text_width = font_size * .64f * static_cast<float>(digits);
        const auto left = x - width_fraction(icon_size + gap + text_width) * .5f;
        art(left + width_fraction(icon_size * .5f), y, width_fraction(icon_size), icon_size, VMOD_MENU_ART_PLAYERS);
        label(count, left + width_fraction(icon_size + gap + text_width * .5f), y,
            width_fraction(text_width + 16), font_size, 0, 0xb5deefff);
    }
    void mode_card(const Command& action, std::string_view caption, float x, std::uint32_t artwork,
                   float spacing, bool enabled, bool selected = false, std::string_view detail = {}) {
        const auto identity = std::string(caption) + (detail.empty() ? "" : " \u00b7 " + std::string(detail));
        const auto width = std::min(width_fraction(250), spacing * .88f);
        const auto scale = width / width_fraction(250);
        button(action, identity, x, detail.empty() ? .51f : .49f, width, enabled, 250 * scale, artwork, 0);
        label(caption, x, detail.empty() ? .68f : .665f, std::min(.23f, spacing), 32, 0,
            selected ? 0xffe589ff : 0xffffffff);
        if (!detail.empty()) population_count(detail, x, .725f, scale);
    }
    void edit(const Command& action, std::string_view value, float x, float y, float width, float height = 52, float font_size = 24) {
        put(VMOD_MENU_EDIT, action, value, x, y, width, height, font_size, VMOD_MENU_ART_ACTION, 0);
    }
    void setting(const Command& action, std::string_view caption, std::string_view value, float x, float y, bool enabled = true) {
        label(caption, x, y - .055f, .40f, 26, VMOD_MENU_ALIGN_LEFT, 0xb5deefff);
        button(action, value, x, y, .40f, enabled, height_units(.075f), VMOD_MENU_ART_ACTION, 34);
    }
    void list_header(std::string_view heading) {
        label(heading, .34f, .33f, .56f, 30, VMOD_MENU_ALIGN_LEFT, 0xb5deefff);
    }
    void actions_header(std::string_view heading) {
        label(heading, .81f, .33f, .26f, 30, VMOD_MENU_ALIGN_LEFT, 0xb5deefff);
    }
    void list_row(const Command& action, std::string_view heading, std::string_view detail, float row,
                  bool enabled = true, bool selected = false) {
        const auto y = row_position(.435f, .19f, row);
        const auto caption = std::string(heading) + " \u00b7 " + std::string(detail);
        button(action, caption, .34f, y, .56f, enabled, height_units(.14f), VMOD_MENU_ART_DROPDOWN_ROW, 0);
        label(heading, .34f, y - .025f, .51f, 36, VMOD_MENU_ALIGN_LEFT, selected ? 0xffe589ff : 0xffffffff);
        label(detail, .34f, y + .023f, .51f, 26, VMOD_MENU_ALIGN_LEFT, 0xb5deefff);
    }
    void side_action(const Command& action, std::string_view caption, unsigned row, bool enabled = true) {
        button(action, caption, .81f, row_position(.435f, .15f, static_cast<float>(row)),
            .25f, enabled, height_units(.115f), VMOD_MENU_ART_MAIN_ACTION, 32);
    }
    void list_pager(std::string_view previous_caption, std::string_view next_caption, bool can_previous, bool can_next) {
        button(previous, previous_caption, .19f, .755f, .25f, can_previous, height_units(.075f), VMOD_MENU_ART_ACTION, 30);
        button(next, next_caption, .49f, .755f, .25f, can_next, height_units(.075f), VMOD_MENU_ART_ACTION, 30);
    }
    void art(float x, float y, float width, float height, std::uint32_t artwork) {
        put(VMOD_MENU_LABEL, none, {}, x, y, width, height, 0, artwork, 0);
    }
    void footer(const Command& action, std::string_view value, bool left, bool enabled = true, bool accepts_draft = false) {
        constexpr float icon_size = 128;
        button(action, {}, left ? .085f : .915f, .90f, width_fraction(icon_size),
               enabled, icon_size, left ? VMOD_MENU_ART_BACK : VMOD_MENU_ART_FORWARD, 24, accepts_draft);
        label(value, left ? .25f : .75f, .90f, .22f, 32);
    }
    void player(std::string_view name, std::string_view status, bool local, float y, uint32_t artwork,
                std::string_view local_caption, float x = .5f) {
        const auto left = x - width_fraction(360);
        const auto identity_width = width_fraction(672);
        const auto identity_x = left + width_fraction(48) + identity_width / 2;
        if (artwork) art(left + width_fraction(15), y + height_fraction(14.5f), width_fraction(30), 30, artwork);
        const auto caption = std::string(name) + (local ? " (" + std::string(local_caption) + ")" : "");
        label(caption, identity_x, y, identity_width, 26, VMOD_MENU_ALIGN_LEFT, local ? 0xffe589ff : 0);
        label(status, identity_x, y + height_fraction(29), identity_width, 22, VMOD_MENU_ALIGN_LEFT, 0xb5deefff);
    }
    bool wide() const { return width_ / height_ >= 1.55f; }
    float page_gap() const { return std::min(.098f, 125 * scale_ / width_); }
    float height_units(float fraction) const { return height_ * fraction / scale_; }
    float width_fraction(float units) const { return units * scale_ / width_; }
    float height_fraction(float units) const { return units * scale_ / height_; }
    auto page(vmod_menu_callback callback, void* context, std::uint32_t id) const {
        const auto flags = (main_background ? VMOD_MENU_MAIN_BACKGROUND : VMOD_MENU_LEGACY_FRAME) | VMOD_MENU_NO_BACK
            | VMOD_MENU_CUSTOM_BACK | (commit_on_click ? VMOD_MENU_COMMIT_EDIT_ON_CLICK : 0u)
            | (id << VMOD_MENU_PAGE_ID_SHIFT);
        return vmod_styled_menu_page{vmod::view(title), controls_.data(), static_cast<std::uint32_t>(controls_.size()),
                                     callback, context, flags};
    }

    std::vector<RenderedAction> take_actions() { return std::move(actions_); }
    bool commit_on_click = false;

private:
    std::uint32_t bind(const Command& command, bool enabled, bool accepts_draft) {
        const auto existing = std::ranges::find(panel_.rendered_actions_, command, &RenderedAction::command);
        if (existing != panel_.rendered_actions_.end()) {
            actions_.push_back({existing->id, command, enabled, accepts_draft});
        } else {
            if (panel_.next_action_id_ >= static_cast<std::uint32_t>(VMOD_MENU_PREVIOUS)) throw std::runtime_error("Multiplayer menu action IDs exhausted.");
            actions_.push_back({panel_.next_action_id_++, command, enabled, accepts_draft});
        }
        return actions_.back().id;
    }

    void put(std::uint32_t kind, const Command& action, std::string_view value, float x, float y, float width,
             float height, float font_size, std::uint32_t artwork, std::uint32_t flags) {
        strings_.emplace_back(value);
        const auto id = action.kind == none ? 0 : bind(action, !(flags & VMOD_MENU_DISABLED), flags & VMOD_MENU_ACCEPTS_DRAFT);
        controls_.push_back({kind, id, vmod::view(strings_.back()), x, y, width, height, font_size, artwork, flags, 0});
    }

    Panel& panel_;
    std::vector<RenderedAction> actions_;
    float width_, height_, scale_;
    std::deque<std::string> strings_;
    std::vector<vmod_styled_menu_control> controls_;
};

void Panel::show(Notice status, std::span<const std::string> roster, bool in_room, bool connecting, const OnlineConnectionSummary& server, PlayerId local_player, double now) {
    if (session_connected_ && !in_room) {
        queue_notice_ = Notice::none;
        discard_actions();
        clear_lobby_membership();
        clear_post_match();
        queue_available_ = queue_pending_ = false;
        queue_reply_ = {};
        queue_started_at_.reset();
        if (!connecting) {
            lobby_feedback_ = {};
            lobby_command_ = {};
            queue_command_ = {};
        }
    }
    session_connected_ = in_room;
    connected_node_ = server.node;
    local_player_ = local_player;
    server_capacity_ = server.capacity ? std::min(server.capacity, max_players) : max_players;
    last_ui_at_ = now;
    if (now >= lobby_feedback_.expires_at) {
        lobby_feedback_ = lobby_feedback_.waiting_for_membership
            ? LobbyFeedback{0, Notice::lobby_failed, now + 5.} : LobbyFeedback{};
    }
    const auto prompt = match_prompt(now);
    offer_seconds_left_ = prompt ? prompt->seconds_left : 0.;
    if (!connecting) {
        signing_in_ = false;
    }
    if (page_ == Page::closed) return;
    update_language();
    const bool lobby_page = page_ == Page::player_lobbies || page_ == Page::player_lobby || page_ == Page::lobby_settings
        || page_ == Page::lobby_level || page_ == Page::lobby_join || page_ == Page::lobby_code_entry || page_ == Page::lobby_code_owner;
    const bool loading_servers = status == Notice::loading_servers;
    if (!in_room && connecting) {
        if (!signing_in_ && loading_servers && (page_ == Page::offline || page_ == Page::joining)) navigate(Page::servers);
        else if (!lobby_page && !queue_visible() && page_ != Page::servers && page_ != Page::joining && page_ != Page::appearance) navigate(Page::joining);
    } else if (in_room && (page_ == Page::joining || page_ == Page::offline)) {
        navigate(online_session_ ? Page::multiplayer : Page::lobby);
    } else if (!in_room && (page_ == Page::joining || page_ == Page::multiplayer || page_ == Page::lobby || page_ == Page::servers
                           || lobby_page || queue_visible())) {
        player_lobby_ = {};
        queue_available_ = false;
        queue_reply_ = {};
        queue_started_at_.reset();
        queue_pending_ = false;
        navigate(Page::offline);
    }

    vmod_menu_surface surface{};
    if (api_.get_menu_surface) api_.get_menu_surface(api_.context, &surface);
    if (status == Notice::none || status == Notice::connected) {
        if (queue_visible() && queue_notice_ != Notice::none
            && (!queue_notice_until_ || now < queue_notice_until_)) status = queue_notice_;
    }
    if (lobby_feedback_.notice != Notice::none) status = lobby_feedback_.notice;
    const bool show_status = status != Notice::none && status != Notice::connected
        && !signing_in_ && status != Notice::connecting
        && !loading_servers && (status != Notice::select_server || page_ == Page::servers);
    std::optional<ServerDirectoryView> server_directory;
    if (page_ == Page::servers) {
        const bool has_directory = directory_received_ || in_room;
        const auto row_count = has_directory ? online_nodes_.size() : 0;
        last_page_ = row_count ? (row_count - 1) / directory_rows : 0;
        page_index_ = std::min(page_index_, last_page_);
        const bool show_empty = !row_count && (directory_received_ || !loading_servers);
        server_directory = ServerDirectoryView{language_, surface.screen, surface.width, surface.height,
            show_status ? status : Notice::none, page_index_, selected_node_, loading_servers, has_directory, show_empty};
        if (server_directory == rendered_server_directory_) return;
    }

    Layout layout(*this, surface);
    layout.commit_on_click = vmod::supports(&api_, VMOD_CAP_MENU_EDIT_ON_CLICK)
        && (page_ == Page::lobby_settings || page_ == Page::lobby_code_entry);
    const auto translator = this->translator();
    const auto tr = [&](std::string_view text) { return room_caption(translator, text); };
    const auto server_caption = [&] {
        auto caption = std::string(visible_name(server.name.empty() ? server.node : server.name, 42));
        caption += " · ";
        caption += server.ping_ms ? std::to_string(*server.ping_ms) + " " + std::string(tr("ms"))
                                 : std::string(tr("Ping unavailable"));
        caption += " · ";
        caption += server.connected_players ? std::to_string(*server.connected_players) + "/" + std::to_string(server.capacity)
                                             + " " + std::string(tr("players"))
                                            : std::string(tr("Player count unavailable"));
        return caption;
    };
    layout.title = caption(translator, multiplayer_title);
    const auto page_rows = [&](std::size_t size, float x, float y, const auto& draw_row, std::size_t rows = page_size) {
        last_page_ = size ? (size - 1) / rows : 0;
        page_index_ = std::min(page_index_, last_page_);
        const auto start = page_index_ * rows;
        for (std::size_t i = 0; i < rows && start + i < size; ++i) {
            draw_row(start + i, static_cast<float>(i));
        }
        if (last_page_) {
            const auto gap = layout.page_gap();
            layout.button(previous, tr("Previous"), x - gap, y, gap * 1.8f, page_index_ > 0, 42);
            layout.button(next, tr("Next"), x + gap, y, gap * 1.8f, page_index_ < last_page_, 42);
        }
    };
    switch (page_) {
    case Page::offline:
        layout.title = tr("Multiplayer");
        layout.button(discord_login, tr("Sign in with Discord"), .5f, .5f, layout.width_fraction(440),
                      true, 90, VMOD_MENU_ART_ACTION, 0);
        if (discord_artwork_)
            layout.art(.5f - layout.width_fraction(147), .5f, layout.width_fraction(44), 33, discord_artwork_);
        layout.label(tr("Sign in with Discord"), .5f + layout.width_fraction(discord_artwork_ ? 34.f : 0.f),
                     .5f, layout.width_fraction(280), 29);
        layout.footer(close_page, tr("Return to game"), true);
        break;
    case Page::servers: {
        layout.title = tr("Online servers");
        if (!show_status) {
            std::string heading(tr("Servers"));
            if (server_directory->loading) heading += "…";
            layout.list_header(heading);
        }
        layout.actions_header(tr("Actions"));
        const bool has_directory = server_directory->has_directory;
        const auto row_count = has_directory ? online_nodes_.size() : 0;
        if (server_directory->show_empty)
            layout.label(tr("No compatible servers are available."), .34f, .49f, .54f, 30);
        const auto start = page_index_ * directory_rows;
        for (std::size_t index = start; index < row_count && index < start + directory_rows; ++index) {
            const auto& node = online_nodes_[index];
            const auto title = selection(selected_node_ == index, visible_name(node.value("name", std::string{}), 32));
            auto detail = std::to_string(node.value("players", 0)) + "/" + std::to_string(node.value("capacity", 0))
                + " " + std::string(tr("players")) + " \u00b7 ";
            if (const auto ping = number(node.value("ping_ms", Json{})))
                detail += std::to_string(static_cast<unsigned>(*ping)) + " " + std::string(tr("ms"));
            else detail += tr("Ping unavailable");
            const auto region = node.value("region", std::string{});
            if (!region.empty() && region != "loopback") detail += " \u00b7 " + std::string(visible_name(region, 12));
            const auto mode = node.value("mode", std::string{});
            if (!mode.empty() && mode != "mixed") detail += " \u00b7 " + std::string(tr(mode));
            layout.list_row({pick_node, node.value("id", std::string{})}, title, detail,
                static_cast<float>(index - start), available_online_node(node), selected_node_ == index);
        }
        if (last_page_) layout.list_pager(tr("Previous"), tr("Next"), page_index_ > 0, page_index_ < last_page_);
        const bool can_request_server = has_directory || !loading_servers;
        layout.side_action(refresh_online, tr("Refresh"), 0, can_request_server);
        layout.side_action(automatic_online, tr("Automatic"), 1, can_request_server);
        layout.footer(cancel_online, tr("Back"), true);
        const bool can_connect = selected_node_ && *selected_node_ < row_count && available_online_node(online_nodes_[*selected_node_]);
        layout.footer({select_online, row_count ? selected_online_node() : std::string{}}, tr("Connect"), false, can_connect);
        break;
    }
    case Page::joining:
        if (signing_in_) {
            layout.title = tr("Sign in with Discord");
            layout.label(tr("Complete sign-in in your browser"), .5f, .52f, .88f, 28);
        } else layout.label(tr("Please wait…"), .5f, .52f, .88f, 30);
        layout.footer(close_page, tr("Return to game"), true);
        layout.footer(online_session_ ? cancel_online : leave, tr("Cancel"), false);
        break;
    case Page::lobby: {
        const auto observed = mode_descriptor(mode_from_name(room_mode_).value_or(Mode::free_roam))->caption;
        const auto mode = !room_mode_.empty() ? tr(observed) : tr(online_session_ ? "Online room" : "Free roam");
        const auto width = layout.width_fraction(720);
        const auto left = .5f - width / 2;
        const auto heading = server.node.empty() ? std::string(tr("Game mode")) + ": " + std::string(mode) : server_caption();
        layout.label(heading, .5f, .322f, width, 28, VMOD_MENU_ALIGN_LEFT, 0xb5deefff);
        if (server.node.empty()) {
            layout.label(std::string(tr("Players")) + ": " + std::to_string(roster.size()) + "/8",
                         left + width / 2, .368f, width, 28, VMOD_MENU_ALIGN_LEFT);
        }
        last_page_ = roster.empty() ? 0 : (roster.size() - 1) / page_size;
        page_index_ = std::min(page_index_, last_page_);
        const auto start = page_index_ * page_size;
        for (size_t i = start; i < roster.size() && i < start + page_size; ++i) {
            const auto row = room_player(roster[i], i == 0, translator);
            const auto y = .415f + layout.height_fraction(59 * static_cast<float>(i - start));
            layout.player(row.name, std::string(tr("Now")) + ": " + row.status, i == 0, y, player_artwork_, tr("You"));
        }
        if (last_page_) {
            layout.button(previous, tr("Previous"), .35f, .725f, .20f, page_index_ > 0, 34);
            layout.label(std::to_string(page_index_ + 1) + " / " + std::to_string(last_page_ + 1), .5f, .725f, .08f, 22);
            layout.button(next, tr("Next"), .65f, .725f, .20f, page_index_ < last_page_, 34);
        }
        if (!show_status) layout.label(tr("Return to the game and choose a level with PLAY"), .5f, .777f, .86f, 27);
        layout.button(open_player_lobbies, tr("Lobbies"), .5f, .90f, .25f, true, 44);
        layout.footer(close_page, tr("Return to game"), true);
        layout.button(open_appearance, opacity_title(), .50f, .836f, .25f, true, 40);
        layout.footer(leave, tr("Disconnect"), false);
#ifndef NDEBUG
        layout.button(network_debug, caption(translator, network_debug_action), .85f, .813f, .21f, true, 38);
#endif
        break;
    }
    case Page::appearance: {
        layout.title = opacity_title();
        const auto caption = [&](std::size_t index) { return tr(multiplayer::name(player_opacity_settings[index].mode)); };
        constexpr float row = .365f;
        layout.button(toggle_opacity_modes, caption(opacity_mode_), .412f, row, .31f, true,
                      layout.height_units(.072f), VMOD_MENU_ART_DROPDOWN, 0);
        layout.label(caption(opacity_mode_), .390f, row, .245f, 30);
        layout.art(.535f, row, layout.width_fraction(22), 20.5f,
                   opacity_modes_open_ ? VMOD_MENU_ART_DROPDOWN_UP : VMOD_MENU_ART_DROPDOWN_DOWN);
        layout.edit(edit_opacity, std::to_string(player_opacity_.percentages[opacity_mode_]), .636f, row, .115f,
                    layout.height_units(.072f), 30);
        layout.label("%", .719f, row, .04f, 28);
        if (opacity_modes_open_) {
            for (uint32_t index = 0; index < player_opacity_settings.size(); ++index) {
                const auto artwork = index + 1 == player_opacity_settings.size()
                    ? VMOD_MENU_ART_DROPDOWN_END : VMOD_MENU_ART_DROPDOWN_ROW;
                layout.button({pick_opacity_mode, index}, caption(index), .412f, .431f + .061f * static_cast<float>(index),
                              .31f, true, layout.height_units(.061f), artwork, 26);
            }
        }
        const auto checkbox_row = opacity_modes_open_ ? .735f : .485f;
        layout.button(toggle_nearby_opacity, player_opacity_.fade_nearby ? "X" : "", .281f, checkbox_row, .048f, true,
                      layout.height_units(.065f), VMOD_MENU_ART_ACTION, 27);
        layout.label(tr("Fade nearby players"), .510f, checkbox_row, .385f, 28, VMOD_MENU_ALIGN_LEFT);
        if (player_opacity_.fade_nearby) {
            const auto exclude_row = checkbox_row + .08f;
            layout.button(toggle_exclude_pursuers, player_opacity_.exclude_pursuers ? "X" : "", .281f, exclude_row,
                          .048f, true, layout.height_units(.065f), VMOD_MENU_ART_ACTION, 27);
            layout.label(tr("Exclude hunters and infected"), .56f, exclude_row, .485f, 28, VMOD_MENU_ALIGN_LEFT);
        }
        if (!opacity_modes_open_ && opacity_notice_ != OpacityNotice::none) {
            const auto notice = opacity_notice_ == OpacityNotice::invalid_percent
                ? tr("Enter a whole number from 20 to 100.") : tr("Could not save player opacity settings.");
            layout.label(notice, .50f, .68f, .80f, 24);
        }
        layout.footer(back_from_appearance, tr("Back"), true);
        layout.button(default_opacity, tr("Defaults"), .50f, .90f, .23f, player_opacity_ != PlayerOpacity{}, 46);
        break;
    }
    case Page::post_match: {
        if (!recent_results_view_)
            recent_results_view_.emplace(recent_results_ ? describe_match_results(*recent_results_, translator) : MatchResults{});
        const auto& results = *recent_results_view_;
        layout.title = tr(results.series ? "Series complete" : "Match complete");
        if (!results.outcome.empty()) layout.label(results.outcome, .5f, .322f, .82f, 32);
        if (results.players.empty()) layout.label(tr("Results unavailable"), .5f, .53f, .82f, 30);
        else {
            const auto mode = recent_results_->mode;
            const auto show_failures = results.series && (mode == Mode::team || mode == Mode::versus);
            const auto hunter_series = results.series && mode == Mode::hunter;
            const auto draw_row = [&](float y, const MatchResultRow* player) {
                constexpr auto header_color = 0xb5deefff;
                const auto color = player ? 0xffffffff : header_color;
                const auto font = player ? 24.f : 22.f;
                const auto number_cell = [&](std::string_view header, unsigned value, float x, float width) {
                    layout.label(player ? std::to_string(value) : tr(header), x, y, width, font, 0, color);
                };
                const auto local_player = player && player->player == std::to_string(local_player_);
                layout.label(player ? player->nickname : tr("Player"), .155f, y, .22f, font, VMOD_MENU_ALIGN_LEFT,
                    local_player ? 0xffe589ff : color);
                if (show_failures) number_cell(mode == Mode::versus ? "Deaths" : "Round losses", player ? player->failures : 0, .325f, .118f);
                if (results.series && !hunter_series)
                    number_cell("Finished maps", player ? player->passed : 0, show_failures ? .449f : .383f, .128f);
                if (!results.series) {
                    number_cell("Stages", player ? player->passed : 0, .317f, .092f);
                    layout.label(player ? player->elapsed : tr("Time"), .421f, y, .112f,
                        font, 0, color);
                }
                number_cell("Points", player ? player->points : 0, hunter_series ? .46f : .552f, .074f);
                layout.label(player ? player->status : tr("Result"), .675f, y, .16f,
                    player ? 22.f : font, VMOD_MENU_ALIGN_LEFT, color);
                if (mode == Mode::versus) {
                    layout.label(player ? player->elapsed : tr("Time"), .865f, y, .204f, font, 0, color);
                    if (player && !player->comment.empty())
                        layout.label(player->comment, .865f, y + .031f, .204f, 18, 0, header_color);
                } else if (!player || !player->comment.empty())
                    layout.label(player ? player->comment : tr("Comment"), .865f, y, .204f,
                        font, VMOD_MENU_ALIGN_LEFT, header_color);
            };
            draw_row(.39f, nullptr);
            page_rows(results.players.size(), .5f, .78f, [&](std::size_t index, float row) {
                draw_row(.46f + row * .08f, &results.players[index]);
            });
        }
        layout.footer(post_match_roam, tr("Leave match"), true, !post_match_pending_);
        layout.footer(post_match_play, tr("Play again"), false, !post_match_pending_);
        break;
    }
    case Page::player_lobbies: {
        layout.title = tr("Player lobbies");
        if (!show_status) layout.list_header(tr("Public lobbies"));
        layout.actions_header(tr("Actions"));
        if (player_lobbies_.empty() && !show_status) layout.label(tr("No public lobbies are available."), .34f, .49f, .54f, 30);
        last_page_ = player_lobbies_.empty() ? 0 : (player_lobbies_.size() - 1) / directory_rows;
        page_index_ = std::min(page_index_, last_page_);
        const auto start = page_index_ * directory_rows;
        for (std::size_t index = start; index < player_lobbies_.size() && index < start + directory_rows; ++index) {
            const auto& lobby = player_lobbies_[index];
            const auto title = std::string(visible_name(lobby.value("name", std::string{}), 24));
            auto detail = std::string(tr(lobby.value("mode", std::string{}))) + " \u00b7 "
                + std::to_string(lobby.value("players", 0u)) + "/" + std::to_string(lobby.value("capacity", 0u))
                + " \u00b7 " + std::string(tr(lobby.value("playing", false) ? "Playing" : "Waiting"));
            if (lobby.value("route", "") != route_id(Route::single) || lobby.value("level", "") != levels()[0]
                || lobby.value("capacity", 0u) != max_players) detail += " \u00b7 " + std::string(tr("Custom rules"));
            layout.list_row({pick_lobby, lobby_identity(lobby)}, title, detail, static_cast<float>(index - start));
        }
        if (last_page_ || directory_pages_ > 1) layout.list_pager(tr("Previous"), tr("Next"),
            page_index_ > 0 || directory_page_ > 0, page_index_ < last_page_ || directory_page_ + 1 < directory_pages_);
        layout.side_action(lobby_refresh, tr("Refresh"), 0);
        layout.side_action(lobby_enter_code, tr("Join by code"), 1);
        layout.footer(lobby_back, tr("Back"), true);
        if (session_connected_) layout.footer(player_lobby_.is_object() ? lobby_view : lobby_create,
            tr(player_lobby_.is_object() ? "My lobby" : "Create lobby"), false);
        break;
    }
    case Page::player_lobby: {
        layout.title = player_lobby_.value("name", std::string{});
        const auto playing = player_lobby_.value("playing", false);
        const auto& members = player_lobby_.at("members");
        const bool owner = player_lobby_.value("owner", 0u) == local_player_;
        unsigned ready_players = 0;
        bool local_ready = false;
        for (const auto& member : members) {
            const bool ready = member.value("ready", false);
            ready_players += ready;
            if (member.value("player", 0u) == local_player_) local_ready = ready;
        }
        const auto description = std::string(tr(player_lobby_.value("mode", std::string{}))) + " · "
            + std::string(tr(playing ? "Playing" : "Waiting")) + " · "
            + std::string(tr(player_lobby_.value("invite_only", false) ? "Invite only" : "Public"))
            + " \u00b7 " + (lobby_mode_descriptor(player_lobby_).mode == Mode::hunter
                ? std::string(tr("One hunt each"))
                : duration_caption(translator, player_lobby_.value("duration_seconds", default_lobby_duration)));
        const auto width = .56f;
        if (!show_status) layout.label(description, .34f, .322f, width, 28, VMOD_MENU_ALIGN_LEFT, 0xb5deefff);
        layout.actions_header(tr("Actions"));
        layout.label(std::string(tr("Players")) + ": " + std::to_string(members.size()) + "/"
            + std::to_string(player_lobby_.value("capacity", 8u)), .34f, .368f, width, 28, VMOD_MENU_ALIGN_LEFT);
        last_page_ = members.empty() ? 0 : (members.size() - 1) / page_size;
        page_index_ = std::min(page_index_, last_page_);
        const auto start = page_index_ * page_size;
        for (size_t index = start; index < members.size() && index < start + page_size; ++index) {
            const auto& member = members[index];
            const auto id = member.value("player", 0u);
            auto member_status = std::string(tr(playing ? "Playing" : member.value("ready", false) ? "Ready" : "Not ready"));
            if (id == player_lobby_.value("owner", 0u)) member_status = std::string(tr("Owner")) + " \u00b7 " + member_status;
            const auto name = std::string(visible_name(member.value("nickname", std::string{}), 24));
            layout.player(name, member_status, id == local_player_, .415f + layout.height_fraction(59 * static_cast<float>(index - start)),
                player_artwork_, tr("You"), .34f);
        }
        if (last_page_) layout.list_pager(tr("Previous"), tr("Next"), page_index_ > 0, page_index_ < last_page_);
        if (!playing) layout.main_button(lobby_ready, tr(local_ready ? "Not ready" : "Ready"), .90f);
        unsigned action_row = 0;
        if (owner && !playing) {
            layout.side_action(lobby_edit, tr("Lobby settings"), action_row++);
            const auto minimum = lobby_mode_descriptor(player_lobby_).minimum_players;
            layout.footer(lobby_start, tr("Start"), false, ready_players >= minimum);
        }
        const bool has_code = owner && player_lobby_.contains("invite_code");
        if (has_code) layout.side_action(lobby_show_code, tr("Lobby code"), action_row++);
        layout.side_action(close_page, tr("Return to game"), action_row);
        layout.footer(lobby_leave, tr(owner ? "Close lobby" : "Leave lobby"), true, !owner || !playing);
        break;
    }
    case Page::lobby_settings: {
        layout.title = tr(editing_lobby_ ? "Lobby settings" : "Create lobby");
        const auto valid_name = nickname(lobby_draft_.value("name", "")).has_value();
        if (!show_status) layout.label(tr(valid_name ? "Lobby name" : "Lobby name: 1 to 24 characters"),
            .5f, .315f, .86f, 26, VMOD_MENU_ALIGN_LEFT, 0xb5deefff);
        layout.edit(lobby_name, lobby_draft_.value("name", ""), .5f, .37f, .86f, layout.height_units(.075f), 36);
        layout.setting(lobby_mode, tr("Game mode"), tr(lobby_draft_.value("mode", "")), .285f, .49f, server_capacity_ >= 2);
        const auto route = std::ranges::find(route_ids, lobby_draft_.value("route", ""));
        const auto index = route == route_ids.end() ? 0u : static_cast<unsigned>(route - route_ids.begin());
        layout.setting(lobby_route, tr("Route"), caption(translator, route_captions[index]), .285f, .61f,
            !lobby_mode_descriptor(lobby_draft_).single_map);
        const auto level = level_index(lobby_draft_.value("level", ""));
        layout.setting(lobby_levels, tr("Start level"), std::string(tr("Level")) + " " + (level ? level_label(*level) : "—"), .285f, .73f);
        layout.setting(lobby_capacity, tr("Players"), std::string(tr("Capacity")) + " "
            + std::to_string(lobby_draft_.value("capacity", 0u)), .715f, .49f);
        layout.setting(lobby_privacy, tr("Access"), tr(lobby_draft_.value("invite_only", false) ? "Invite only" : "Public"), .715f, .61f);
        const bool rotation = lobby_mode_descriptor(lobby_draft_).mode == Mode::hunter;
        layout.setting(lobby_duration, tr("Match duration"), rotation ? std::string(tr("One hunt each"))
            : duration_caption(translator, lobby_draft_.value("duration_seconds", default_lobby_duration)), .715f, .73f, !rotation);
        layout.footer(lobby_back, tr("Back"), true);
        layout.footer(lobby_apply, tr(editing_lobby_ ? "Save" : "Create lobby"), false,
                      !lobby_feedback_.waiting_for_membership && valid_name,
                      !lobby_feedback_.waiting_for_membership);
        break;
    }
    case Page::lobby_level:
        layout.title = tr("Choose start level");
        {
        std::vector<size_t> allowed;
        for (size_t index = 0; index < level_count; ++index) if (debug_map_allowed(index)) allowed.push_back(index);
        page_rows(allowed.size(), .5f, .76f, [&](std::size_t row_index, float row) {
            const auto index = allowed[row_index];
            layout.button({pick_level, index}, level_label(index), .5f, row_position(.36f, .08f, row), .62f);
        });
        }
        layout.footer(lobby_back, tr("Back"), true);
        break;
    case Page::lobby_join: {
        layout.title = selected_lobby_.value("name", "");
        const auto node = selected_lobby_.value("node", "");
        const auto server_name = selected_lobby_.value("server", "");
        const bool switch_server = session_connected_ && !node.empty() && node != connected_node_;
        if (!server_name.empty()) {
            const auto text = switch_server ? "Switch to server" : "Server";
            layout.label(std::string(tr(text)) + " · " + server_name, .5f, .425f, .88f, 26);
        }
        const auto level = level_index(selected_lobby_.value("level", ""));
        if (level) layout.label(std::string(tr("Level")) + " " + level_label(*level), .5f, .525f, .85f, 24);
        if (selected_lobby_.value("playing", false)) layout.label(tr("Join for the next match"), .5f, .625f, .85f, 24);
        layout.footer(lobby_back, tr("Back"), true);
        layout.footer(lobby_join, tr(switch_server ? "Switch and join" : "Join lobby"), false,
                      has_lobby_space(selected_lobby_) && !lobby_feedback_.waiting_for_membership);
        break;
    }
    case Page::lobby_code_entry:
        layout.title = tr("Join by code");
        layout.label(tr("Lobby code"), .5f, .35f, .86f, 32, 0, 0xb5deefff);
        layout.edit(lobby_edit_code, lobby_code_input_, .5f, .50f, .80f, layout.height_units(.16f), 112);
        layout.button(lobby_paste_code, tr("Paste code"), .5f, .70f, .30f, true,
            layout.height_units(.11f), VMOD_MENU_ART_MAIN_ACTION, 32);
        layout.footer(lobby_back, tr("Back"), true);
        layout.footer(lobby_use_code, tr("Join lobby"), false,
                      !lobby_feedback_.waiting_for_membership && normalize_lobby_code(lobby_code_input_).has_value(),
                      !lobby_feedback_.waiting_for_membership);
        break;
    case Page::lobby_code_owner: {
        layout.title = tr("Lobby code");
        auto code = player_lobby_.value("invite_code", std::string{});
        if (code.size() == 8) code.insert(4, "-");
        layout.label(code, .5f, .47f, .88f, 112);
        layout.button(lobby_rotate_code, tr("New code"), .5f, .68f, .30f, true,
            layout.height_units(.11f), VMOD_MENU_ART_MAIN_ACTION, 32);
        layout.footer(lobby_back, tr("Back"), true);
        layout.footer(lobby_copy_code, tr("Copy code"), false, !code.empty());
        break;
    }
    case Page::multiplayer:
        layout.main_background = true;
        layout.main_button(entry_find, tr("Find a match"), .40f);
        layout.main_button(entry_free_roam, tr("Free roam"), .515f);
        layout.main_button(entry_lobbies, tr("Lobbies"), .63f);
        layout.main_button(entry_servers, tr("Pick a server"), .745f);
        if (!show_status && !server.node.empty()) layout.label(server_caption(), .5f, .842f, .72f, 24);
        layout.footer(close_page, tr("Return to game"), true);
        if (in_room) layout.footer(leave, tr("Sign out"), false);
        break;
    case Page::queue_modes: {
        layout.title = tr("Find a match");
        layout.label(tr(queue_available_ ? "Players waiting" : "Queue counts unavailable"), .5f, .322f, .80f, 24);
        const auto waiting = queue_reply_.is_object() ? queue_reply_.value("waiting", Json{}) : Json{};
        static const auto queue_modes = [] {
            std::vector<ModeDescriptor> modes;
            std::ranges::copy_if(mode_descriptors, std::back_inserter(modes),
                [](const auto& mode) { return mode.supports_queue(); });
            std::ranges::sort(modes, {}, &ModeDescriptor::queue_order);
            return modes;
        }();
        const auto available = [&](const ModeDescriptor& mode) { return client_supports_mode(mode, infection_available_); };
        const auto available_count = std::ranges::count_if(queue_modes, available);
        const auto spacing = .75f / static_cast<float>(std::max(std::ptrdiff_t{1}, available_count));
        float x = .125f + spacing / 2;
        for (const auto& mode : queue_modes) {
            if (!available(mode)) continue;
            const auto count = waiting.is_object() ? integer(waiting.value(mode.wire_name, Json{}), 128) : std::nullopt;
            const auto detail = count && queue_available_ ? std::to_string(*count) : "\u2014";
            const auto enabled = session_connected_ && queue_available_ && !queue_pending_;
            layout.mode_card({pick_queue_mode, static_cast<std::uint32_t>(mode.mode)}, tr(mode.caption),
                x, mode_artwork(mode), spacing, enabled, false, detail);
            x += spacing;
        }
        if (queue_pending_ && !show_status) layout.label(waiting_caption(tr("Joining the queue...")), .5f, .80f, .84f, 22);
        layout.footer(queue_back, tr("Back"), true);
        break;
    }
    case Page::queue_wait: {
        const auto state = queue_reply_.is_object() ? queue_reply_.value("state", "") : "";
        const auto mode = queue_reply_.is_object() ? queue_reply_.value("mode", Json{}) : Json{};
        layout.title = tr(state == "searching" ? "Finding a match" : "Match ready");
        if (state == "searching") {
            const auto selected_mode = mode.is_string() ? mode_from_name(mode.get_ref<const std::string&>()) : std::nullopt;
            const auto artwork = mode_artwork(*mode_descriptor(selected_mode.value_or(Mode::free_roam)));
            layout.art(.29f, .55f, layout.width_fraction(300), 300, artwork);
            if (mode.is_string()) layout.label(tr(mode.get_ref<const std::string&>()), .69f, .39f, .38f, 52, VMOD_MENU_ALIGN_LEFT);
            const auto elapsed = static_cast<unsigned>(std::max(0., now - queue_started_at_.value_or(now)));
            const auto duration = std::to_string(elapsed / 60) + ":" + (elapsed % 60 < 10 ? "0" : "") + std::to_string(elapsed % 60);
            layout.label(tr("Search time"), .69f, .47f, .38f, 28, VMOD_MENU_ALIGN_LEFT, 0xb5deefff);
            layout.label(duration, .69f, .535f, .38f, 72, VMOD_MENU_ALIGN_LEFT);
            const auto waiting = queue_reply_.value("waiting", Json{});
            const auto selected = queue_available_ && waiting.is_object() && mode.is_string()
                ? integer(waiting.value(mode.get_ref<const std::string&>(), Json{}), 128) : std::nullopt;
            layout.label(tr(selected ? "Players waiting" : "Queue counts unavailable"), .69f, .61f, .38f, 28, VMOD_MENU_ALIGN_LEFT, 0xb5deefff);
            layout.art(.5f + layout.width_fraction(64), .695f, layout.width_fraction(128), 128, VMOD_MENU_ART_PLAYERS);
            layout.label(selected ? std::to_string(*selected) : "\u2014", .735f, .695f, .30f, 72, VMOD_MENU_ALIGN_LEFT);
        } else {
            if (mode.is_string()) layout.label(tr(mode.get_ref<const std::string&>()), .5f, .42f, .8f, 32);
            layout.label(waiting_caption(tr("Connecting to the match...")), .5f, .55f, .84f, 26);
        }
        layout.footer(close_page, tr("Return to game"), true);
        if (state == "searching") layout.footer(queue_cancel, tr("Cancel search"), false, !queue_pending_);
        break;
    }
    case Page::queue_offer: {
        const auto offer = queue_reply_.value("offer", Json{});
        const bool accepted = queue_reply_.value("accepted", false);
        const bool live = session_connected_ && queue_available_ && offer_seconds_left_ > 0;
        layout.title = tr("Match found");
        if (offer.is_object()) {
            const auto detail = std::string(tr(offer.value("mode", ""))) + " · " + std::to_string(offer.value("players", 0u))
                + " " + std::string(tr("players"));
            layout.label(detail, .5f, .405f, .86f, 28);
            layout.label(offer.value("server", ""), .5f, .505f, .86f, 26);
            if (offer_seconds_left_ > 0) {
                layout.label(std::to_string(static_cast<unsigned>(std::ceil(offer_seconds_left_))) + " " + std::string(tr("seconds")),
                             .5f, .605f, .84f, 25);
            } else layout.label(tr("Offer expired"), .5f, .605f, .84f, 25);
        }
        if (accepted) layout.label(tr("Waiting for the other players"), .5f, .690f, .84f, 22);
        layout.footer(queue_decline, tr("Decline"), true, !queue_pending_);
        layout.footer(queue_accept, tr("Accept"), false, live && !accepted && !queue_pending_);
        break;
    }
    case Page::closed: return;
    }

    if (show_status && page_ == Page::lobby_settings) {
        layout.label(waiting_caption(caption(translator, notice_text(status))), .5f, .315f, .86f, 24, VMOD_MENU_ALIGN_LEFT, 0xffb1a8ff);
    } else if (show_status && (page_ == Page::servers || page_ == Page::player_lobbies || page_ == Page::player_lobby)) {
        layout.label(waiting_caption(caption(translator, notice_text(status))), .34f, page_ == Page::player_lobby ? .322f : .33f,
            .56f, 26, VMOD_MENU_ALIGN_LEFT, 0xffb1a8ff);
    } else if (show_status && page_ != Page::appearance) {
        layout.label(waiting_caption(caption(translator, notice_text(status))), .5f, page_ == Page::multiplayer ? .846f
                     : page_ == Page::queue_wait ? .78f
                     : page_ == Page::queue_modes ? .80f
                     : page_ == Page::lobby_level || page_ == Page::post_match || page_ == Page::offline ? .823f
                     : page_ == Page::lobby || lobby_page ? .777f : .755f,
                     .88f, page_ == Page::lobby ? 27.f : 22.f);
    }
    const auto page = layout.page(selected, this, static_cast<std::uint32_t>(page_));
    if (!api_.show_styled_menu_page || api_.show_styled_menu_page(api_.context, &page) != VMOD_OK) {
        navigate(Page::closed);
        throw std::runtime_error("Could not open the multiplayer menu.");
    }
    rendered_actions_ = layout.take_actions();
    rendered_server_directory_ = server_directory;
}

}