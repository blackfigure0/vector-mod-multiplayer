#include "match_details_hud.hpp"
#include "ui/text_layout.hpp"

#include <algorithm>
#include <cmath>

namespace multiplayer {
namespace {

constexpr float panel_width = 316.f;
constexpr float padding = 16.f;
constexpr float column_gap = 14.f;
constexpr float value_width = 74.f;
constexpr float content_width = panel_width - 2 * padding;
constexpr float name_width = content_width - value_width - column_gap;
constexpr float title_y = 105.f;
constexpr float metadata_y = 138.f;
constexpr float row_spacing = 27.f;
constexpr float first_player_spacing = 36.f;
constexpr float metadata_size = 19.f;
constexpr float player_size = 20.f;
constexpr auto white = hud_palette::primary_text;
constexpr auto secondary = hud_palette::secondary_text;
constexpr HudColor divider{.9f, .9f, .9f, .40f};
constexpr HudColor local_highlight{1.f, 1.f, 1.f, .18f};

std::optional<int> match_clock(const RoundSnapshot& state, double server_now) {
    const auto& match = state.match;
    if (!match || match->mode == Mode::hunter || !std::isfinite(server_now) || match->phase == MatchPhase::results
        || match->phase == MatchPhase::cancelled) return {};
    if (match->mode != Mode::infection) {
        if (!match->ends_at || *match->ends_at <= 0.) return {};
        return static_cast<int>(std::ceil(std::clamp(*match->ends_at - server_now, 0., match->mode == Mode::versus ? 300. : double(lobby_durations.back()))));
    }
    if (!match->remaining) return {};
    auto remaining = *match->remaining;
    if (state.infection && state.infection->expires_at && match->phase == MatchPhase::playing) {
        remaining = std::min(remaining, *state.infection->expires_at - server_now);
    }
    return static_cast<int>(std::ceil(std::clamp(remaining, 0., double(lobby_durations.back()))));
}

std::string clock_text(int total_seconds) {
    const auto seconds = total_seconds % 60;
    return std::to_string(total_seconds / 60) + ':' + (seconds < 10 ? "0" : "") + std::to_string(seconds);
}

}

void MatchDetailsHud::close() noexcept {
    match_id_.clear();
    player_order_.clear();
}

void MatchDetailsHud::update_order(const MatchSnapshot& match) {
    if (match_id_ != match.id) {
        player_order_.clear();
        match_id_ = match.id;
    }
    std::erase_if(player_order_, [&](PlayerId id) { return !match.players.contains(id); });
    if (match.mode == Mode::versus) {
        player_order_ = match_standings_order(match);
        return;
    }
    if (player_order_.size() == match.players.size()) return;
    for (const auto id : match_standings_order(match)) {
        if (std::ranges::find(player_order_, id) == player_order_.end()) player_order_.push_back(id);
    }
}

const HudLayout& MatchDetailsHud::compose(const RoundSnapshot& round, const MatchDetailsView& view,
                                          const vmod::Translator& translator) {
    layout_.rectangles.clear();
    const auto scale = hud_scale(view.width, view.height);
    if (!scale) {
        layout_.labels.clear();
        return layout_;
    }

    const auto panel_right = view.width - 24.f * scale;
    const auto panel_left = panel_right - panel_width * scale;
    const auto left = panel_left + padding * scale;
    const auto right = panel_right - padding * scale;
    std::size_t label_count = 0;
    const auto place_label = [&](float y, float size, HudColor color, float width, bool align_right = false) -> HudLabel& {
        const auto x = align_right ? right : left;
        const auto anchor = align_right ? 1.f : 0.f;
        if (label_count == layout_.labels.size()) layout_.labels.emplace_back();
        auto& label = layout_.labels[label_count++];
        label.x = x;
        label.y = view.height - y * scale;
        label.size = std::clamp(size * scale, 6.f, 120.f);
        label.color = color;
        label.anchor_x = anchor;
        label.anchor_y = .5f;
        label.width = bounded_text_width(width * scale, x, anchor, view.width);
        return label;
    };
    const auto write = [&](std::string_view value, float y, float size, HudColor color, float width, bool align_right = false) {
        place_label(y, size, color, width, align_right).text.assign(value);
    };
    const auto fill = [&](float start, float end, float top, float bottom, HudColor color) {
        layout_.rectangles.push_back({start, top * scale, end, bottom * scale, color});
    };

    const bool language_changed = language_ != translator.language();
    if (language_changed) {
        language_ = translator.language();
        round_number_.reset();
        clock_.reset();
    }
    const auto mode = round.selected_mode.value_or(round.mode);
    if (mode_text_.empty() || mode_ != mode || language_changed) {
        mode_text_ = translator.text(mode == Mode::free_roam ? "Free Roam" : mode_descriptor(mode)->caption);
        mode_ = mode;
    }
    write(mode_text_, title_y, 27.f, white, content_width);
    if (population_text_.empty() || population_ != view.population || language_changed) {
        population_text_ = translator.format("Players {count}", {{"count", std::to_string(view.population)}});
        population_ = view.population;
    }
    if (ping_text_.empty() || ping_ms_ != view.ping_ms || language_changed) {
        ping_text_ = translator.format("{ping} ms", {{"ping", std::to_string(view.ping_ms)}});
        ping_ms_ = view.ping_ms;
    }
    write(population_text_, metadata_y, metadata_size, secondary, name_width);
    write(ping_text_, metadata_y, metadata_size, secondary, value_width, true);

    auto y = metadata_y;
    const auto write_clock = [&](int seconds, bool elapsed) {
        const auto key = std::pair{seconds, elapsed};
        if (clock_ != key) {
            auto time = clock_text(seconds);
            clock_text_ = elapsed ? translator.format("Time {time}", {{"time", time}}) : std::move(time);
            clock_ = key;
        }
        if (elapsed) write(clock_text_, y, metadata_size, secondary, content_width);
        else write(clock_text_, y, metadata_size, white, value_width, true);
    };
    std::optional<float> divider_y, local_row_y;
    const auto begin_roster = [&] {
        divider_y = y + 17.f;
        y += first_player_spacing - row_spacing;
    };
    const auto show_roster = round.phase != Phase::results && round.phase != Phase::cancelled;
    const auto* series = round.match && (round.match->series || round.match->remaining || round.match->ends_at)
        ? &*round.match : nullptr;
    if (!series) close();
    if (show_roster && series) {
        y += row_spacing;
        const auto round_number = series->index + 1;
        const auto count = series->mode == Mode::hunter ? series->total : 0u;
        const auto key = std::pair{round_number, count};
        if (round_number_ != key) {
            auto progress = std::to_string(round_number);
            if (count) progress += "/" + std::to_string(count);
            round_text_ = translator.format("Round {round}", {{"round", progress}});
            round_number_ = key;
        }
        write(round_text_, y, metadata_size, secondary, name_width);
        if (const auto seconds = match_clock(round, view.server_now)) write_clock(*seconds, false);
        update_order(*series);
        if (!player_order_.empty()) {
            begin_roster();
            for (const auto id : player_order_) {
                y += row_spacing;
                if (id == view.local_player) local_row_y = y;
                auto& nickname = place_label(y, player_size, white, name_width).text;
                write_match_player_name(*series, id, nickname);
                write(std::to_string(series->players.at(id).points), y, player_size, white, value_width, true);
            }
        }
    } else if (show_roster && !view.roster.empty()) {
        if (round.phase == Phase::running && round.start_at && std::isfinite(view.server_now)) {
            const auto elapsed = static_cast<int>(std::clamp(view.server_now - *round.start_at, 0., 359999.));
            y += row_spacing;
            write_clock(elapsed, true);
        }
        begin_roster();
        for (const auto& player : view.roster.first(std::min<std::size_t>(view.roster.size(), max_players))) {
            y += row_spacing;
            if (player.id == view.local_player) local_row_y = y;
            write(player.nickname, y, player_size, white, content_width);
        }
    }

    fill(panel_left, panel_right, title_y - 20.f, y + 18.f, hud_palette::background);
    if (divider_y) fill(left, right, *divider_y, *divider_y + 1.f, divider);
    if (local_row_y) {
        const auto highlight_left = left - 9.f * scale;
        fill(highlight_left, right + 7.f * scale, *local_row_y - 12.f, *local_row_y + 12.f, local_highlight);
        fill(highlight_left, highlight_left + 3.f * scale, *local_row_y - 9.f, *local_row_y + 9.f, white);
    }
    layout_.labels.resize(label_count);
    return layout_;
}

}