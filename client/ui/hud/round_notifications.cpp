#include "round_notifications.hpp"

#include <algorithm>
#include <utility>

namespace multiplayer {
namespace {

std::string_view match_id(const RoundSnapshot& round) {
    return round.match ? std::string_view(round.match->id) : std::string_view{};
}

}

void RoundNotifications::clear() noexcept {
    feed_.clear();
    last_map_announced_ = false;
    last_survivor_announced_ = false;
}

void RoundNotifications::observe(const RoundSnapshot& previous, const RoundSnapshot& current,
                                 PlayerId local_player, double now, const vmod::Translator& translator) {
    if (current.round != previous.round || current.mode != previous.mode || current.level != previous.level
        || current.session != previous.session || match_id(current) != match_id(previous)
        || current.phase == Phase::idle || current.phase == Phase::cancelled
        || (current.match && current.match->phase == MatchPhase::cancelled)) {
        clear();
        return;
    }
    if (current.revision <= previous.revision || !current.participant(local_player)
        || (current.phase != Phase::running && current.phase != Phase::stopping && current.phase != Phase::results)) return;

    for (const auto& [id, player] : current.players) {
        const auto* before = previous.participant(id);
        if (!before) continue;

        const bool local = id == local_player;
        const auto priority = local ? HudNotificationPriority::important : HudNotificationPriority::normal;
        const auto announce = [&](std::string_view personal, std::string_view public_text, HudNotificationSeverity severity) {
            auto text = local ? translator.text(personal) : translator.format(public_text, {{"player", player.nickname}});
            feed_.push({std::move(text), severity, priority}, now);
        };
        if (player.infected() && !before->infected() && player.infected_by) {
            announce("You are infected", "{player} was infected", HudNotificationSeverity::critical);
        }
        if (player.life == before->life) continue;
        switch (player.life) {
        case Life::caught:
            announce("You were caught", "{player} was caught", HudNotificationSeverity::critical);
            break;
        case Life::dead:
            announce("You died", "{player} died", HudNotificationSeverity::critical);
            break;
        case Life::finished:
            if (player.infected() || player.role == RoundRole::hunter)
                announce("You finished", "{player} finished", HudNotificationSeverity::information);
            else
                announce("You escaped", "{player} escaped", HudNotificationSeverity::information);
            break;
        default:
            break;
        }
    }
    if (current.infection && current.phase == Phase::running && !last_survivor_announced_) {
        const auto healthy = [](const auto& entry) {
            const auto& player = entry.second;
            return player.connected && player.role == RoundRole::runner
                && (player.life == Life::waiting || player.life == Life::running || player.life == Life::finished);
        };
        if (std::ranges::count_if(current.players, healthy) == 1) {
            const auto& [id, survivor] = *std::ranges::find_if(current.players, healthy);
            if (survivor.life == Life::running && (id == local_player || current.participant(local_player)->infected())) {
                auto text = id == local_player ? translator.text("You are the last survivor! Escape!")
                    : translator.format("{player} is the last survivor! Catch them!", {{"player", survivor.nickname}});
                feed_.push({std::move(text), HudNotificationSeverity::warning, HudNotificationPriority::important}, now);
                last_survivor_announced_ = true;
            }
        }
    }
    const auto closed_at = current.infection ? current.infection->exit_closed_at : std::nullopt;
    if (closed_at && (!previous.infection || !previous.infection->exit_closed_at)) {
        feed_.push({translator.text("Exit closed"), HudNotificationSeverity::warning, HudNotificationPriority::important}, now);
    }
}

void RoundNotifications::announce_last_map(const RoundSnapshot& current, PlayerId local_player,
                                           double server_now, double now, const vmod::Translator& translator) {
    if (last_map_announced_ || current.phase != Phase::running || !current.match
        || current.match->phase != MatchPhase::playing || !current.participant(local_player)) return;
    const auto deadline = current.mode == Mode::infection && current.infection ? current.infection->expires_at
        : current.mode != Mode::free_roam ? current.match->ends_at : std::nullopt;
    if (!deadline || *deadline <= 0. || !(server_now >= *deadline)) return;

    feed_.push({translator.text("Last map · reach the exit"), HudNotificationSeverity::warning,
                HudNotificationPriority::important}, now);
    last_map_announced_ = true;
}

}