#pragma once

#include "ui/menu/panel.hpp"
#include "debug_play_run.hpp"
#include "gameplay/levels.hpp"
#include <vmod/debug_session.hpp>

namespace multiplayer {

class DebugCompanion final {
public:
    using Kind = panel_detail::CommandKind;

    bool enabled() const noexcept { return session_.enabled(); }
    bool due() const noexcept { return enabled() && session_.now() >= next_poll_; }

    static bool keeps_lobby_match(const Json& own, const Json& target) {
        const auto lobby = own.value("lobby", Json{});
        const auto waiting = target.value("lobby", Json{});
        if (!lobby.is_object() || !waiting.is_object() || !lobby.value("playing", false)
            || !lobby.value("id", 0u) || lobby.at("id") != waiting.value("id", Json{})) return false;
        const auto& game = own.at("game");
        const auto& goal = target.at("game");
        const auto generation = game.value("activity_generation", uint64_t{});
        return game.value("player", 0u) && goal.value("player", 0u)
            && generation && generation == game.value("match_activity_generation", uint64_t{})
            && game.value("activity", 0u) > 1 && lobby.value("activity", 0u) == game.at("activity")
            && goal.value("activity", 0u) <= 1
            && !game.value("node", "").empty() && game.at("node") == goal.value("node", Json{});
    }

    std::string invitation(bool retry = false) {
        if (!enabled() || (bootstrapped_ && !retry)) return {};
        std::ifstream input(vmod::DebugSession::environment(L"VECTOR_MULTIPLAYER_INVITATION_FILE"));
        std::string code;
        input >> code;
        if (code.size() != 64 || !std::ranges::all_of(code, [](char c) {
                return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }))
            throw std::runtime_error("Missing or invalid personal debug invitation");
        bootstrapped_ = true;
        session_.emit("online_bootstrap");
        return code;
    }

    void update(const Panel& panel, Json state, const vmod_scene_frame& scene) {
        if (!due()) return;
        next_poll_ = session_.now() + 150;
        const auto ui = session_.read("state/client-" + std::to_string(session_.slot()) + "-ui.json");
        auto own = panel.debug_state();
        own["native_selection"] = ui.value("selection", 0u);
        own["game"] = std::move(state);
        own["scene"] = scene.state;
        own["generation"] = scene.generation;
        const auto level = std::string(scene.level, strnlen(scene.level, sizeof(scene.level)));
        play_run_.observe(level, scene.generation, scene.elapsed_ticks, scene.state == VMOD_SCENE_PLAYING);
        own["level"] = level;
        own["last_played_level"] = play_run_.level();
        own["play_run"] = play_run_.id();
        own["tick"] = scene.elapsed_ticks;
        own["position"] = {scene.anchor[0], scene.anchor[1]};
        session_.publish(own);
        if (session_.now() >= next_log_) {
            next_log_ = session_.now() + 1000;
            auto report = own;
            report.erase("actions");
            session_.emit("observation", std::move(report));
        }
        if (ui.empty()) return;
        if (ui.value("focused", true)) {
            blocked_view_.clear();
            attempts_ = navigation_actions_ = 0;
            navigation_blocked_ = false;
            return;
        }
        const auto leader = session_.read("leader.json", 0).value("client", 1u);
        if (leader == session_.slot()) return;
        if (leader != follow_leader_) {
            follow_leader_ = leader;
            leader_run_id_ = own_run_id_ = 0;
        }
        auto target = session_.read("state/client-" + std::to_string(leader) + "-multiplayer.json", 2500);
        if (target.empty() || !target.value("game", Json::object()).value("player", 0u)) return;
        const auto target_ui = session_.read("state/client-" + std::to_string(leader) + "-ui.json", 2500);
        if (target_ui.empty() || target_ui.value("transitioning", true)
            || target_ui.value("generation", uint64_t{}) != target.at("generation").get<uint64_t>()) return;
        target["native_selection"] = target_ui.value("selection", 0u);
        const auto target_lobby = target.value("lobby", Json{});
        const auto target_queue = target.value("queue", Json{});
        const auto context = std::to_string(leader) + ":" + std::to_string(target.at("game").value("activity", 0u))
            + ":" + std::to_string(target_lobby.is_object() ? target_lobby.value("id", 0u) : 0u)
            + ":" + std::to_string(target_lobby.is_object() ? target_lobby.value("settings_revision", 0u) : 0u)
            + ":" + (target_queue.is_object() ? target_queue.value("state", "idle") : "idle");
        if (context != follow_context_) {
            follow_context_ = context;
            pending_text_.clear();
            blocked_view_.clear();
            last_command_.clear();
            code_entered_ = false;
            attempts_ = navigation_actions_ = 0;
            navigation_blocked_ = false;
            session_.emit("follow_context", {{"leader", leader}, {"activity", target.at("game").value("activity", 0u)}});
        }
        if (session_.now() < next_action_) return;
        follow(panel, own, target, ui);
    }

private:
    void input(const Json& ui, Json command, std::string_view reason) {
        const auto fingerprint = ui.at("view").get<std::string>() + command.dump();
        if (navigation_blocked_) return;
        if (fingerprint == last_command_) ++attempts_;
        else { last_command_ = fingerprint; attempts_ = 1; }
        if (attempts_ > 8 || ++navigation_actions_ > 60) {
            navigation_blocked_ = true;
            blocked_view_ = ui.at("view").get<std::string>();
            session_.emit("navigation_blocked", {{"reason", "unchanged_ui_after_repeated_input"}, {"view", blocked_view_}});
            return;
        }
        command["id"] = session_.now();
        command["view"] = ui.at("view");
        session_.write("input-" + std::to_string(session_.slot()) + ".json", command);
        auto evidence = command;
        if (evidence.contains("text")) evidence["text"] = "<private edit>";
        session_.emit("navigation", {{"reason", reason}, {"input", std::move(evidence)}});
        next_action_ = session_.now() + 700;
    }

    bool click(const Json& own, const Json& ui, Kind kind, std::string_view key = {}, uint32_t lobby = 0) {
        for (const auto& action : own.at("actions")) {
            if (!action.at("enabled").get<bool>() || action.at("kind") != unsigned(kind)
                || (!key.empty() && action.value("key", std::string{}) != key) || (lobby && action.at("lobby") != lobby)) continue;
            for (const auto& control : ui.value("controls", Json::array())) {
                if (control.at("action") != action.at("id") || (control.value("flags", 0u) & VMOD_MENU_DISABLED)) continue;
                input(ui, {{"kind", "click"}, {"x", control.at("x")}, {"y", control.at("y")},
                    {"control", action.at("id")}, {"semantic", unsigned(kind)}, {"key", key}}, "visible_control");
                return true;
            }
        }
        return false;
    }

    bool back(const Json& own, const Json& ui) {
        for (const auto kind : {Kind::lobby_back, Kind::queue_back,
                               Kind::cancel_online, Kind::close_page, Kind::post_match_roam})
            if (click(own, ui, kind)) return true;
        input(ui, {{"kind", "key"}, {"key", VK_ESCAPE}}, "menu_back");
        return true;
    }

    void return_to_menu(const Json& ui) {
        if (ui.value("selection", 0u) == 6) {
            input(ui, {{"kind", "click"}, {"x", .375}, {"y", .71}}, "native_confirm_return");
        } else if (ui.value("selection", 0u) == 5) {
            input(ui, {{"kind", "click"}, {"x", .085}, {"y", .9}}, "native_return");
        } else {
            input(ui, {{"kind", "key"}, {"key", VK_ESCAPE}}, "native_pause_key");
        }
    }

    void follow(const Panel& panel, const Json& own, const Json& target, const Json& ui) {
        if (ui.value("transitioning", false)) return;
        const auto page = own.value("page", "closed");
        const auto scene = own.value("scene", 0u);
        const auto& game = own.at("game");
        const auto& goal = target.at("game");
        const auto target_lobby = target.value("lobby", Json{});
        const auto lobby = own.value("lobby", Json{});
        const auto target_queue = target.value("queue", Json{});
        const auto queue = own.value("queue", Json{});
        const auto queue_state = queue.is_object() ? queue.value("state", "idle") : "idle";
        const auto target_queue_state = target_queue.is_object() ? target_queue.value("state", "idle") : "idle";
        const auto selected_mode = target_queue.is_object() ? target_queue.value("mode", Json{}) : Json{};
        const auto target_mode = selected_mode.is_string() ? selected_mode.get<std::string>() : std::string{};
        const auto own_lobby = lobby.is_object() ? lobby.value("id", 0u) : 0u;
        const auto desired_lobby = target_lobby.is_object() ? target_lobby.value("id", 0u) : 0u;
        const bool lobby_context_ready = own_lobby == desired_lobby;
        if (ui.value("editing", false) && !pending_text_.empty()) {
            input(ui, {{"kind", "text"}, {"text", pending_text_}}, "complete_visible_edit");
            pending_text_.clear();
            return;
        }
        if (!game.value("player", 0u)) return;
        const bool same_activity = game.value("activity", 0u) == goal.value("activity", 0u)
            && game.value("node", "") == goal.value("node", "") && game.value("activity", 0u) != 0;
        const bool queue_control_needed = queue_state == "offer"
            || (queue_state == "searching" && target_queue_state == "idle" && goal.value("activity", 0u) <= 1)
            || (queue_state == "idle" && (target_queue_state == "searching" || target_queue_state == "offer"));
        const bool continue_roam = goal.value("activity", 0u) == 1 && target.value("scene", 0u) != VMOD_SCENE_MENU
            && !target.value("level", "").empty() && lobby_context_ready && !queue_control_needed;
        const bool same_native_level = scene == VMOD_SCENE_PLAYING && target.value("scene", 0u) == VMOD_SCENE_PLAYING
            && !own.value("level", "").empty() && own.value("level", "") == target.value("level", "");
        if (same_native_level && !queue_control_needed
            && (!game.value("activity", 0u) || !goal.value("activity", 0u))) return;
        if (target.value("scene", 0u) == VMOD_SCENE_LOADING) return;
        const bool leader_at_result = target.value("native_selection", 0u) == 4 && lobby_context_ready
            && !queue_control_needed;
        if (scene == VMOD_SCENE_PLAYING && game.value("activity", 0u) == 1
            && (own.value("level", "") == target.value("level", "")
                || (leader_at_result && own.value("level", "") == target.value("last_played_level", "")))
            && own.at("play_run") != own_run_id_) {
            own_run_id_ = own.at("play_run").get<uint64_t>();
            leader_run_id_ = target.at("play_run").get<uint64_t>();
        }
        const bool same_gameplay = game.value("activity", 0u) > 1 || target.value("scene", 0u) != VMOD_SCENE_MENU;
        if (leader_at_result && scene == VMOD_SCENE_PLAYING && game.value("activity", 0u) == 1
            && own.value("level", "") == target.value("last_played_level", "")) {
            if (!leader_run_id_) {
                leader_run_id_ = target.at("play_run").get<uint64_t>();
                own_run_id_ = own.at("play_run").get<uint64_t>();
            }
            return;
        }
        if ((scene == VMOD_SCENE_DEAD || scene == VMOD_SCENE_FINISHED) && ui.value("selection", 0u) == 0
            && game.value("activity", 0u) == 1 && lobby_context_ready && !queue_control_needed
            && ((goal.value("activity", 0u) == 1 && own.value("level", "") == target.value("level", ""))
                || (leader_at_result && own.value("level", "") == target.value("last_played_level", "")))) return;
        if ((same_activity || keeps_lobby_match(own, target)) && same_gameplay
            && (game.value("activity", 0u) > 1 || (lobby_context_ready && scene == VMOD_SCENE_PLAYING
                && (target.value("level", "").empty() || own.value("level", "") == target.value("level", ""))))
            && !queue_control_needed) {
            if (ui.value("selection", 0u) == 6)
                input(ui, {{"kind", "click"}, {"x", .625}, {"y", .71}}, "native_cancel_return");
            else if (ui.value("selection", 0u) == 5)
                input(ui, {{"kind", "click"}, {"x", .915}, {"y", .9}}, "native_resume");
            return;
        }
        if ((scene == VMOD_SCENE_PLAYING || scene == VMOD_SCENE_PAUSED || scene == VMOD_SCENE_DEAD || scene == VMOD_SCENE_FINISHED)
            && page == "closed" && ui.value("selection", 0u) != 4) {
            if (queue_state == "offer") input(ui, {{"kind", "key"}, {"key", VK_F6}}, "match_offer_key");
            else return_to_menu(ui);
            return;
        }
        if (page == "closed") {
            const auto stage = ui.value("selection", 0u);
            if (stage == 7) {
                if (continue_roam) input(ui, {{"kind", "click"}, {"x", .37}, {"y", .5}}, "native_classic_mode");
                else input(ui, {{"kind", "click"}, {"x", .085}, {"y", .9}}, "native_mode_selection_back");
                return;
            }
            if (stage == 4 && leader_at_result && !leader_run_id_) {
                leader_run_id_ = target.at("play_run").get<uint64_t>();
                own_run_id_ = own.at("play_run").get<uint64_t>();
                return;
            }
            if (stage == 4 && leader_at_result && target.at("play_run") == leader_run_id_) return;
            if (stage == 4 && (continue_roam || leader_at_result)) {
                const auto run = target.at("play_run").get<uint64_t>();
                if (!leader_run_id_) input(ui, {{"kind", "click"}, {"x", .1125}, {"y", .9}}, "native_result_back");
                else if ((target.value("scene", 0u) == VMOD_SCENE_PLAYING || leader_at_result) && run != leader_run_id_) {
                    input(ui, {{"kind", "click"}, {"x", .627}, {"y", .9}}, "native_result_restart");
                }
                return;
            }
            if (stage && !continue_roam) {
                input(ui, {{"kind", "click"}, {"x", stage >= 3 ? .1125 : .085}, {"y", .9}}, "native_selection_back");
                return;
            }
            if (!stage && continue_roam) {
                input(ui, {{"kind", "click"}, {"x", .5}, {"y", .365}}, "native_play_free_roam");
                return;
            }
            for (const auto& control : ui.value("controls", Json::array())) {
                if (control.value("text", "") == panel.title()) {
                    input(ui, {{"kind", "click"}, {"x", control.at("x")}, {"y", control.at("y")}}, "open_multiplayer");
                    return;
                }
            }
            if (goal.value("activity", 0u) == 1 && !target.value("level", "").empty()) {
                if (stage == 3) {
                    input(ui, {{"kind", "click"}, {"x", .915}, {"y", .9}}, "native_trick_requirements_play");
                    return;
                }
                auto desired = target.value("level", "");
                if (desired.ends_with(".xml")) desired.resize(desired.size() - 4);
                if (stage == 1) {
                    const auto separator = desired.find('_');
                    if (separator == desired.npos) return;
                    desired.resize(separator);
                }
                if (stage == 2) for (const auto& card : ui.value("selection_cards", Json::array())) {
                    if (!card.value("selected", false)) continue;
                    const auto selected = card.value("key", "");
                    const bool bonus = desired.find("_BONUS_") != desired.npos;
                    if (level_index(selected) && bonus != (selected.find("_BONUS_") != selected.npos)) {
                        input(ui, {{"kind", "click"}, {"x", bonus ? .31 : .14}, {"y", .1}}, "native_selector_track_kind");
                        return;
                    }
                }
                for (const auto& card : ui.value("selection_cards", Json::array())) {
                    if (card.value("key", "") != desired) continue;
                    if (card.value("selected", false))
                        input(ui, {{"kind", "click"}, {"x", .915}, {"y", .9}, {"key", desired}}, "native_selected_continue");
                    else input(ui, {{"kind", "key"}, {"key", card.at("x") > .5 ? VK_RIGHT : VK_LEFT}}, "native_selector_navigation");
                    return;
                }
                const auto target_index = level_index(stage == 1 ? desired + "_STORY_01" : desired);
                for (const auto& card : ui.value("selection_cards", Json::array())) {
                    if (!card.value("selected", false)) continue;
                    const auto selected = card.value("key", "");
                    const auto current_index = level_index(stage == 1 ? selected + "_STORY_01" : selected);
                    if (target_index && current_index && *target_index != *current_index)
                        input(ui, {{"kind", "key"}, {"key", *target_index > *current_index ? VK_RIGHT : VK_LEFT}}, "native_offscreen_selector_navigation");
                    return;
                }
            }
            return;
        }
        if (own_lobby && own_lobby != desired_lobby) {
            if (!click(own, ui, Kind::lobby_leave)) {
                if (!click(own, ui, Kind::lobby_view)) back(own, ui);
            }
            return;
        }
        if (queue_state == "offer") {
            if (page != "queue_offer") {
                if (!click(own, ui, Kind::entry_find)) back(own, ui);
            } else if (target_queue_state == "idle" && goal.value("activity", 0u) <= 1) click(own, ui, Kind::queue_decline);
            else click(own, ui, Kind::queue_accept);
            return;
        }
        if (queue_state == "searching" && target_queue_state != "searching" && target_queue_state != "offer"
            && goal.value("activity", 0u) <= 1) {
            if (!click(own, ui, Kind::queue_cancel)) back(own, ui);
            return;
        }
        if (desired_lobby) {
            if (own_lobby == desired_lobby) {
                if (continue_roam) {
                    click(own, ui, Kind::close_page);
                } else if (page != "player_lobby") {
                    if (!click(own, ui, Kind::lobby_view) && !click(own, ui, Kind::entry_lobbies)
                        && !click(own, ui, Kind::open_player_lobbies)) back(own, ui);
                } else if (!lobby.value("playing", false)) {
                    bool ready = false;
                    for (const auto& member : lobby.value("members", Json::array()))
                        if (member.value("player", 0u) == game.value("player", 0u)) ready = member.value("ready", false);
                    if (!ready) click(own, ui, Kind::lobby_ready);
                }
                return;
            }
            if (page == "multiplayer") click(own, ui, Kind::entry_lobbies);
            else if (page == "lobby") click(own, ui, Kind::open_player_lobbies);
            else if (page == "player_lobbies") {
                if (target_lobby.value("invite_only", false)) click(own, ui, Kind::lobby_enter_code);
                else if (!click(own, ui, Kind::pick_lobby, {}, desired_lobby)) click(own, ui, Kind::lobby_refresh);
            } else if (page == "lobby_join") click(own, ui, Kind::lobby_join);
            else if (page == "lobby_code_entry") {
                if (!code_entered_ && click(own, ui, Kind::lobby_edit_code)) {
                    pending_text_ = target_lobby.value("invite_code", "");
                    code_entered_ = true;
                } else if (code_entered_) {
                    click(own, ui, Kind::lobby_use_code);
                    code_entered_ = false;
                }
            } else back(own, ui);
            return;
        }
        if ((target_queue_state == "searching" || target_queue_state == "offer") && queue_state != "searching") {
            if (page == "multiplayer") click(own, ui, Kind::entry_find);
            else if (page == "queue_modes") click(own, ui, Kind::pick_queue_mode, target_mode);
            else back(own, ui);
            return;
        }
        if (goal.value("activity", 0u) == 1 && target.value("scene", 0u) != VMOD_SCENE_MENU) {
            if (page == "queue_wait") input(ui, {{"kind", "key"}, {"key", VK_ESCAPE}}, "queue_back_preserving_search");
            else if (page == "multiplayer") click(own, ui, Kind::entry_free_roam);
            else if (!click(own, ui, Kind::close_page)) back(own, ui);
            return;
        }
        if (page != "multiplayer" && target.value("page", "") == "multiplayer") back(own, ui);
    }

    vmod::DebugSession session_{"multiplayer"};
    DebugPlayRun play_run_;
    uint64_t next_poll_{}, next_action_{}, next_log_{};
    unsigned follow_leader_{};
    uint64_t leader_run_id_{}, own_run_id_{};
    bool bootstrapped_{}, code_entered_{}, navigation_blocked_{};
    std::string pending_text_, blocked_view_, last_command_, follow_context_;
    unsigned attempts_{}, navigation_actions_{};
};

}