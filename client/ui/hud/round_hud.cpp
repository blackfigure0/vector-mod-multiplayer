#include "round_hud.hpp"

#include "gameplay/spectator.hpp"
#include "ui/text_layout.hpp"
#include "ui/menu/panel_text.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <tuple>
#include <utility>

namespace multiplayer {
namespace {

constexpr HudColor color(uint32_t rgb) noexcept {
    return {static_cast<float>((rgb >> 16) & 255) / 255.f, static_cast<float>((rgb >> 8) & 255) / 255.f,
            static_cast<float>(rgb & 255) / 255.f, 1.f};
}

constexpr auto white = color(0xedf3fa);
constexpr auto muted = color(0xa9bed1);
constexpr auto red = color(0xff3030);
constexpr auto blue = color(0x49a9ff);
constexpr auto role_reveal_fade = .65;

void compose_spectator(HudLayout& hud, const SpectatorHudText& text,
                       float width, float height) {
    constexpr float compact_width = 408.f;
    constexpr float wide_width = 592.f;
    constexpr std::size_t compact_title_bytes = 32;
    constexpr std::size_t compact_hint_bytes = 50;
    constexpr float padding = 16.f;
    constexpr float accent_width = 3.f;
    constexpr float top_margin = 42.f;
    constexpr float panel_height = 60.f;
    constexpr float hint_spacing = 22.f;

    const auto movement_count = std::ranges::count_if(text.movement_hints, [](const auto& hint) { return !hint.empty(); });
    const bool wide_card = text.title.size() > compact_title_bytes || text.camera_hint.size() > compact_hint_bytes
        || std::ranges::any_of(text.movement_hints, [](const auto& hint) { return hint.size() > compact_hint_bytes; });
    const auto panel_width = wide_card ? wide_width : compact_width;
    const auto content_width = panel_width - 2 * padding;
    const auto left = (width - panel_width) / 2;
    const auto right = left + panel_width;
    const auto panel_top = top_margin;
    const auto panel_bottom = panel_top + panel_height + hint_spacing * static_cast<float>(movement_count);
    hud.rectangles = {{left, panel_top, right, panel_bottom, hud_palette::background},
                      {left, panel_top, left + accent_width, panel_bottom, hud_palette::primary_text}};

    hud.labels.resize(2 + static_cast<std::size_t>(movement_count));
    std::size_t label_index = 0;
    const auto write = [&](std::string_view caption, float x, float y, float size, HudColor color,
                           float anchor, float max_width) {
        auto& label = hud.labels[label_index++];
        if (label.text != caption) label.text.assign(caption);
        label.x = x;
        label.y = y;
        label.size = size;
        label.color = color;
        label.anchor_x = anchor;
        label.anchor_y = .5f;
        label.width = max_width;
        label.outline = 1.f;
        label.raster = 32;
    };
    const auto text_left = left + padding;
    const auto title_y = height - panel_top - 19.f;
    auto hint_y = title_y - 24.f;
    write(text.title, text_left, title_y, 22.f, hud_palette::primary_text, 0, content_width);
    write(text.camera_hint, text_left, hint_y, 19.f, hud_palette::secondary_text, 0, content_width);
    for (const auto& hint : text.movement_hints) {
        if (hint.empty()) continue;
        hint_y -= hint_spacing;
        write(hint, text_left, hint_y, 19.f, hud_palette::secondary_text, 0, content_width);
    }
}

double smoothstep(double amount) {
    const auto t = std::clamp(amount, 0., 1.);
    return t * t * (3 - 2 * t);
}

std::string decimal(double value, int precision) {
    std::array<char, 64> buffer{};
    const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value,
                                      std::chars_format::fixed, precision);
    return result.ec == std::errc{} ? std::string(buffer.data(), result.ptr) : std::string("—");
}

void reveal_role(HudLayout& hud, std::string_view red_name, std::string_view blue_name, bool red_selected,
                 double elapsed, float width, float height) {
    constexpr auto spin = countdown_seconds - .65;
    constexpr auto grow = .30;
    constexpr auto travel = 24.;
    constexpr auto switches = 10;
    constexpr auto base_size = 36.;
    if (elapsed >= countdown_seconds + role_reveal_fade) return;

    const auto show = [&](bool use_red, double offset, double size, double opacity) {
        if (opacity <= 0) return;
        auto tint = use_red ? red : blue;
        tint[3] = static_cast<float>(opacity);
        hud.labels.push_back({std::string(use_red ? red_name : blue_name), width / 2, height / 2 + 105 + static_cast<float>(offset),
                              static_cast<float>(size), tint, .5f, .5f, width - 64, 1, 64});
    };
    if (elapsed < spin) {
        const auto remaining = 1 - elapsed / spin;
        const auto reel = switches * (1 - remaining * remaining * remaining);
        const auto turn = static_cast<int>(reel);
        const auto fraction = reel - turn;
        const auto blend = smoothstep(fraction);
        const bool current = turn % 2 == 0 ? red_selected : !red_selected;
        show(current, travel * fraction, base_size * (1 - .06 * blend), 1 - blend);
        show(!current, -travel * (1 - fraction), base_size * (.94 + .06 * blend), blend);
        return;
    }
    const auto remaining = 1 - std::min(1., (elapsed - spin) / grow);
    const auto growth = 1 - remaining * remaining * remaining;
    show(red_selected, 0, base_size * (1 + .2 * growth),
         1 - smoothstep((elapsed - countdown_seconds) / role_reveal_fade));
}

struct ResultRow {
    PlayerId id;
    std::string_view nickname;
    std::optional<Life> life;
    bool infected;
    std::string_view result;
    unsigned passed, points, failures;
    std::optional<double> elapsed;
};

std::vector<ResultRow> rows(const MatchSnapshot& match) {
    std::vector<ResultRow> result;
    result.reserve(match.players.size());
    for (const auto& [id, player] : match.players) {
        result.push_back({id, player.nickname, player.life, player.infected, player.result, player.passed,
                          player.points, player.failures, player.elapsed});
    }
    return result;
}

std::string_view match_outcome(std::string_view result) {
    if (result == "forfeit") return "A player left the match";
    if (result == "success") return "Route completed";
    if (result == "defeat") return "Defeat";
    if (result == "hunter_win") return "Hunter won";
    if (result == "runners_win") return "Runners won";
    if (result == "infected_win") return "Infected won";
    if (result == "survivors_win") return "Survivors won";
    if (result == "time_limit") return "Time limit reached";
    if (result == "interrupted") return "Match interrupted";
    return {};
}

bool survived_infection(const ResultRow& player, const MatchSnapshot& match) {
    return !player.infected && (player.life == Life::finished || player.life == Life::survived
        || (player.life == Life::waiting && match.outcome == "survivors_win"));
}

std::string_view match_status(const ResultRow& player, const MatchSnapshot& match) {
    if (player.result == "defeat") return "Lost (left the match)";
    if (player.life == Life::left) return "Left";
    if (player.result == "winner") return "Winner";
    if (player.result == "draw") return "Tie";
    if (player.result == "victory") return "Won by forfeit";
    if (match.mode == Mode::infection) {
        if (player.infected) return "Infected";
        if (survived_infection(player, match)) return "Survived";
    }
    if (player.life == Life::dead) return "Died";
    if (player.life == Life::caught) return "Caught";
    if (player.id == match.hunter) {
        if (match.outcome == "hunter_win") return "Winner";
        if (match.outcome == "runners_win") return "Defeat";
    }
    if (player.life == Life::finished) return "Finished";
    if (player.life == Life::survived
        || (player.life == Life::waiting && (match.outcome == "success" || match.outcome == "runners_win"))) return "Survived";
    if (match.phase == MatchPhase::cancelled) return "Match interrupted";
    if (match.phase == MatchPhase::results) return "Did not finish";
    return player.id == match.hunter ? "Hunter" : "Playing";
}

auto series_order(Mode mode, const ResultRow& row) {
    auto rank = series_rank(mode, row.passed, row.failures, row.points, row.elapsed.value_or(0.));
    for (auto& field : rank) field = UINT32_MAX - field;
    return std::pair{row.result == "defeat", rank};
}

std::string_view award_label(std::optional<MatchAward> award) {
    constexpr std::array labels{"Trickster", "Cube Hunter", "Fastest", "Most Wanted",
        "True Hunter", "Crash Tester", "Close Call", "Superspreader"};
    static_assert(labels.size() == match_award_names.size());
    return award ? labels[static_cast<std::size_t>(*award)] : std::string_view{};
}

void round_title(HudLayout& hud, const RoundSnapshot& state, const RoundPlayer* member, PlayerId id,
                 double left, float width, float height, const vmod::Translator& translator, bool show_intro) {
    std::string title;
    auto size = 36.;
    const auto life = member ? std::optional(member->life) : std::nullopt;
    if (show_intro && left > 0) {
        constexpr auto beat = countdown_seconds / 3.;
        const auto digit = std::clamp(std::ceil(left / beat - 1e-9), 1., 3.);
        auto fraction = std::clamp(digit - left / beat, 0., 1.);
        title = std::to_string(static_cast<int>(digit));
        size = 80 + 40 * fraction;
    } else if (show_intro && left > -1.1) {
        title = translator.text(mode_descriptor(state.mode)->round_title);
        size = 48 + 34 * (-left / 1.1);
    } else if (life == Life::dead || life == Life::left || life == Life::caught) {
        title = translator.text(life == Life::dead ? "YOU LOST" : life == Life::left ? "YOU LEFT" : "YOU WERE CAUGHT");
        hud.labels.push_back({translator.text("Waiting for the round to end"), width / 2, height / 2 - 48, 20, muted, .5f, .5f, width - 64});
    } else if (!member) {
        const auto* old = state.match ? state.match->participant(id) : nullptr;
        const auto outcome = old ? old->life : std::nullopt;
        title = translator.text(outcome == Life::dead || outcome == Life::left || outcome == Life::caught
            ? "SPECTATING ? ELIMINATED" : "SPECTATING");
        size = 32;
    }
    if (!title.empty()) {
        hud.labels.push_back({std::move(title), width / 2, height / 2, static_cast<float>(size),
                              white, .5f, .5f, width - 56, 2, 128});
    }
}

std::vector<ResultRow> ranked_rows(const MatchSnapshot& match) {
    auto players = rows(match);
    if (match.mode == Mode::infection) {
        std::ranges::stable_sort(players, {}, [&match](const ResultRow& row) {
            const bool left = row.life == Life::left || row.result == "defeat";
            const bool survived = survived_infection(row, match);
            const auto score = survived ? UINT32_MAX - row.points : 0u;
            return std::tuple{left, !survived, score, UINT32_MAX - row.passed, row.elapsed.value_or(0), row.nickname};
        });
    } else if (match.series) {
        const auto mode = match.mode;
        std::ranges::stable_sort(players, {}, [mode](const ResultRow& row) {
            return std::pair{series_order(mode, row), row.nickname};
        });
    } else {
        std::ranges::stable_sort(players, {}, [](const ResultRow& row) {
            return std::tuple{row.result == "defeat", UINT32_MAX - row.passed, row.elapsed.value_or(0), row.nickname};
        });
    }
    return players;
}

}

std::vector<PlayerId> match_standings_order(const MatchSnapshot& match) {
    const auto players = ranked_rows(match);
    std::vector<PlayerId> ids;
    ids.reserve(players.size());
    for (const auto& player : players) ids.push_back(player.id);
    return ids;
}

void write_match_player_name(const MatchSnapshot& match, PlayerId id, std::string& destination) {
    const auto& nickname = match.players.at(id).nickname;
    destination.assign(nickname);
    if (std::ranges::any_of(match.players, [&](const auto& entry) {
            return entry.first != id && entry.second.nickname == nickname;
        })) {
        destination.append(" (#").append(std::to_string(id)).push_back(')');
    }
}

MatchResults describe_match_results(const MatchSnapshot& match, const vmod::Translator& translator) {
    MatchResults result{translator.text(match_outcome(match.outcome)), {}, match.series};
    const auto players = ranked_rows(match);
    std::size_t place = 1;
    for (std::size_t index = 0; index < players.size(); ++index) {
        const auto& player = players[index];
        if (match.series && index && series_order(match.mode, players[index - 1]) != series_order(match.mode, player))
            place = index + 1;
        std::string nickname;
        write_match_player_name(match, player.id, nickname);
        auto duration = std::string("\u2014");
        if (player.elapsed && (*player.elapsed > 0 || player.life == Life::dead || player.life == Life::caught))
            duration = translator.format("{time} s", {{"time", decimal(*player.elapsed, match.mode == Mode::versus ? 3 : result_time_precision)}});
        auto status = match.series && player.result == "placed"
            ? translator.format("Place {place}", {{"place", std::to_string(place)}})
            : translator.text(match_status(player, match));
        result.players.push_back({std::to_string(player.id), std::move(nickname), std::move(status),
            translator.text(award_label(match.players.at(player.id).award)), std::move(duration),
            player.passed, player.points, player.failures});
    }
    return result;
}

const HudLayout& RoundHud::compose(const RoundSnapshot& state, PlayerId player, double server_now,
                                  float width, float height, const SpectatorHudText& spectator, const vmod::Translator& translator) {
    const auto scale = hud_scale(width, height);
    if (!scale) {
        layout_.labels.clear();
        layout_.rectangles.clear();
        return layout_;
    }
    if (!spectator.title.empty() && state.shows_gameplay_hud()) {
        compose_spectator(layout_, spectator, width / scale, height / scale);
    } else {
        layout_ = compose_reference(state, player, server_now, width / scale, height / scale, translator);
    }
    for (auto& label : layout_.labels) {
        label.x *= scale;
        label.y *= scale;
        label.size = std::clamp(label.size * scale, 6.f, 120.f);
        label.width = bounded_text_width(label.width * scale, label.x, label.anchor_x, width);
        label.outline = std::clamp(label.outline * scale, 0.f, 16.f);
    }
    for (auto& rectangle : layout_.rectangles) {
        rectangle.left *= scale;
        rectangle.top *= scale;
        rectangle.right *= scale;
        rectangle.bottom *= scale;
    }
    return layout_;
}

HudLayout RoundHud::compose_reference(const RoundSnapshot& state, PlayerId player, double server_now,
                                     float width, float height, const vmod::Translator& translator) {
    HudLayout hud;
    const auto& match = state.match;
    const auto phase = state.phase;
    const auto match_phase = match ? std::optional(match->phase) : std::nullopt;
    if (match && (match->series || match->ends_at || match->mode == Mode::infection) && match_phase == MatchPhase::between) {
        const auto title = translator.format("Next round: {round}", {{"round", std::to_string(match->index + 2)}});
        hud.labels.push_back({title, width / 2, height / 2, 24, white, .5f, .5f, 280});
    }
    if (match_phase == MatchPhase::between || match_phase == MatchPhase::loading) return hud;
    if (!state.shows_gameplay_hud()) return hud;
    if (phase == Phase::preparing) {
        hud.labels.push_back({waiting_caption(translator.text("Preparing players...")), width / 2, height / 2, 18, white, .5f, .5f, width - 64});
        return hud;
    }
    if (!state.start_at) return hud;
    const auto* member = state.participant(player);
    const bool continuing_infection = state.infection && match && match->index > 0;
    const auto reveal_elapsed = std::max(0., server_now - *state.start_at + countdown_seconds);
    if (state.hunter && member) {
        const bool chaser = state.hunter->hunter == player;
        if (member->life != Life::left) {
            reveal_role(hud, translator.text("Chaser"), translator.text("Runner"),
                        chaser, reveal_elapsed, width, height);
        }
    }
    if (state.infection && !continuing_infection && member && member->life != Life::left) {
        const bool infected = member->infected();
        if ((infected || member->role == RoundRole::runner) && reveal_elapsed < countdown_seconds + role_reveal_fade) {
            reveal_role(hud, translator.text("Infected"), translator.text("Survivor"),
                        infected, reveal_elapsed, width, height);
        }
        if (member->life == Life::waiting && member->release_at
            && server_now >= *state.start_at && server_now < *member->release_at) {
            const auto release = translator.format("{seconds} s",
                {{"seconds", decimal(*member->release_at - server_now, 1)}});
            hud.labels.push_back({release, width / 2, height / 2 - 80, 25, white, .5f, .5f, 180});
        }
    }
    round_title(hud, state, member, player, *state.start_at - server_now, width, height, translator, !continuing_infection);
    return hud;
}

}