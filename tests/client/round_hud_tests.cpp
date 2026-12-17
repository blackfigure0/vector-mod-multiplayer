#include "ui/hud/round_hud.hpp"
#include "ui/hud/hunter_cooldown.hpp"
#include "ui/hud/round_notifications.hpp"
#include "ui/hud/match_details_hud.hpp"
#include "ui/menu/notice.hpp"
#include "gameplay/spectator.hpp"
#include "../round_snapshot_fixture.hpp"
#include <vmod/abi/scene.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>

using namespace multiplayer;

namespace {

constexpr auto width = 1360.f;
constexpr auto height = 768.f;

vmod::Localization shipped_locales;

vmod::Translator translator(std::string_view language) {
    return vmod::Translator(shipped_locales, language);
}

const HudLabel& details_label(const HudLayout& layout, std::string_view text) {
    const auto label = std::ranges::find_if(layout.labels, [&](const auto& entry) { return entry.text == text; });
    CHECK(label != layout.labels.end());
    return *label;
}

void versus_time_breaks_ties_in_tab_and_results() {
    MatchDetailsHud details;
    RoundSnapshot round;
    round.mode = Mode::versus;
    round.phase = Phase::running;
    auto& match = round.match.emplace();
    match.mode = Mode::versus;
    match.phase = MatchPhase::playing;
    match.series = true;
    match.ends_at = 310.;
    match.players[1].nickname = "Alpha";
    match.players[2].nickname = "Beta";
    match.players[1].elapsed = 42.;
    match.players[2].elapsed = 41.8;
    for (auto& [id, player] : match.players) {
        player.passed = 2;
        player.failures = 1;
        player.points = 2100;
    }
    const auto& tab = details.compose(round, {width, height, 10., 2, 2, 0, {}}, translator("eng"));
    CHECK(details_label(tab, "Beta").y > details_label(tab, "Alpha").y);
    CHECK(details_label(tab, "5:00").y == details_label(tab, "Round 1").y);
    match.phase = MatchPhase::results;
    match.players[2].result = "winner";
    match.players[1].result = "placed";
    const auto result = describe_match_results(match, translator("eng"));
    CHECK(result.players.front().nickname == "Beta" && result.players.front().elapsed == "41.800 s");
    CHECK(result.players.back().status == "Place 2");
}

void match_details_keep_scores_on_their_rows_until_reopened() {
    MatchDetailsHud hud;
    RoundSnapshot round;
    round.mode = Mode::one_life;
    round.phase = Phase::running;
    auto& match = round.match.emplace();
    match.id = "first-series";
    match.mode = round.mode;
    match.phase = MatchPhase::playing;
    match.series = true;
    match.ends_at = 272.;
    for (PlayerId id = 1; id <= max_players; ++id) {
        match.players[id].nickname = "Local Player " + std::to_string(id);
        match.players[id].points = 19u - id;
    }
    MatchDetailsView view{width, height, 100., 2, max_players, 32, {}};
    const auto compose = [&]() -> const HudLayout& { return hud.compose(round, view, translator("eng")); };
    const auto& initial = compose();
    CHECK(initial.labels.size() == 5 + 2 * max_players);
    CHECK(details_label(initial, "Round 1").y == details_label(initial, "2:52").y);
    CHECK(details_label(initial, "Players 8").y == details_label(initial, "32 ms").y);
    std::array<float, max_players> row_positions{};
    for (PlayerId id = 1; id <= max_players; ++id) {
        const auto& nickname = details_label(initial, match.players.at(id).nickname);
        const auto& score = details_label(initial, std::to_string(19u - id));
        CHECK(nickname.y == score.y && nickname.anchor_x == 0 && score.anchor_x == 1);
        CHECK(nickname.x + nickname.width < score.x - score.width);
        CHECK(nickname.size == details_label(initial, "Local Player 1").size);
        row_positions[id - 1] = nickname.y;
    }
    const auto& marker = initial.rectangles.back();
    CHECK((marker.top + marker.bottom) / 2 == height - row_positions[1]);

    for (const auto id : {PlayerId{2}, PlayerId{1}, PlayerId{2}}) {
        match.players.at(id).points += 5;
        const auto& updated = compose();
        CHECK(details_label(updated, std::to_string(match.players.at(id).points)).y == row_positions[id - 1]);
        for (const auto& [player, state] : match.players) {
            CHECK(details_label(updated, state.nickname).y == row_positions[player - 1]);
        }
    }
    ++match.index;
    view.server_now = *match.ends_at + .01;
    const auto& expired = compose();
    CHECK(details_label(expired, "Local Player 2").y == row_positions[1]);
    CHECK(details_label(expired, "Round 2").y == details_label(expired, "0:00").y);
    hud.close();
    CHECK(details_label(compose(), "Local Player 2").y == row_positions[0]);

    match.players.erase(2);
    match.players[9].nickname = "New Player";
    match.players[9].points = 99;
    const auto& changed_members = compose();
    CHECK(details_label(changed_members, "Local Player 1").y == row_positions[0]);
    CHECK(details_label(changed_members, "New Player").y == row_positions.back());
    CHECK(changed_members.rectangles.size() == 2);
    match.id = "second-series";
    CHECK(details_label(compose(), "New Player").y == row_positions[0]);
}

void match_details_fit_viewports_and_refresh_localized_metadata() {
    MatchDetailsHud hud;
    RoundSnapshot round;
    round.mode = Mode::one_life;
    round.phase = Phase::running;
    round.start_at = 12.;
    const std::array players{MatchDetailsPlayer{1, "Local Player"}, MatchDetailsPlayer{3, "A long remote nickname"}};
    MatchDetailsView view{width, height, 72., 1, 2, 34, players};
    for (const auto& extent : {std::pair{1920.f, 1080.f}, std::pair{640.f, 480.f}, std::pair{2560.f, 1080.f},
                               std::pair{320.f, 960.f}}) {
        view.width = extent.first;
        view.height = extent.second;
        const auto& layout = hud.compose(round, view, translator("eng"));
        CHECK(details_label(layout, "Time 1:00").text == "Time 1:00");
        CHECK(details_label(layout, "Local Player").size == details_label(layout, "A long remote nickname").size);
        for (const auto& label : layout.labels) {
            CHECK(label.x - label.anchor_x * label.width >= 0);
            CHECK(label.x + (1 - label.anchor_x) * label.width <= view.width);
            CHECK(label.y >= 0 && label.y <= view.height);
        }
        for (const auto& rectangle : layout.rectangles) {
            CHECK(rectangle.left >= 0 && rectangle.right <= view.width);
            CHECK(rectangle.top >= 0 && rectangle.bottom <= view.height);
        }
    }
    const auto& russian = hud.compose(round, view, translator("rus"));
    CHECK(details_label(russian, "Игроки 2").anchor_x == 0);
    CHECK(details_label(russian, "34 мс").anchor_x == 1);
    CHECK(details_label(russian, "Время 1:00").anchor_x == 0);
    view.ping_ms = 55;
    view.server_now = std::numeric_limits<double>::quiet_NaN();
    const auto& updated = hud.compose(round, view, translator("rus"));
    CHECK(details_label(updated, "55 мс").anchor_x == 1 && updated.labels.size() == 5);
    view.width = 0;
    const auto& invalid = hud.compose(round, view, translator("rus"));
    CHECK(invalid.labels.empty() && invalid.rectangles.empty());
}

void shipped_locales_cover_every_english_text() {
    const auto* english = shipped_locales.find_language("eng");
    CHECK(english && !english->empty());
    for (const auto& [source, translation] : *english) {
        if (source.starts_with("notice.") || source.starts_with("menu.") || source.starts_with("hud.") || source.starts_with("debug.")) {
            CHECK(!translation.empty() && source != translation);
        } else {
            CHECK(source == translation);
        }
    }
    for (const auto& message : notice_texts) {
        if (!message.english.empty()) CHECK(english->at(std::string(message.key)) == message.english);
    }
    for (const auto& language : shipped_locales.language_codes()) {
        CHECK(vmod::language_coverage(shipped_locales, language).unknown.empty());
    }
    CHECK(vmod::language_coverage(shipped_locales, "rus").missing.empty());
    CHECK(caption(translator("ger"), multiplayer_title) == "Mehrspieler");
    CHECK(translator("ger").format("Reloading {seconds} s", {{"seconds", "12.5"}}).find("12.5") != std::string::npos);
    CHECK(translator("unknown").format("Reloading {seconds} s", {{"seconds", "12.5"}}) == "Reloading 12.5 s");
    vmod::Localization invalid;
    std::vector<std::string> problems;
    invalid.add_language("ger", {{"Reloading {seconds} s", "Fertig in {minutes}"}}, problems);
    CHECK(problems.size() == 1);
    CHECK(vmod::Translator(invalid, "ger").format("Reloading {seconds} s", {{"seconds", "12.5"}}) == "Reloading 12.5 s");
}

void matchmaking_notice_counts_down_from_the_server_time() {
    const auto notice = matchmaking_restriction_notice(10'300., 10'000., 42.);
    CHECK(notice.kind == Notice::matchmaking_restricted);
    CHECK(notice.seconds_left(42.) == 300);
    CHECK(notice.seconds_left(42.5) == 300);
    CHECK(notice.seconds_left(43.) == 299);
    CHECK(notice.seconds_left(341.9) == 1);
    CHECK(notice.seconds_left(342.) == 0);
    CHECK(notice.seconds_left(700.) == 0);
    CHECK(server_notice_caption(translator("eng"), notice.kind, notice.seconds_left(43.)) ==
          "You can't use matchmaking for another 4:59.");
    CHECK(server_notice_caption(translator("rus"), notice.kind, notice.seconds_left(43.)) ==
          "Вы не можете пользоваться подбором матчей ещё 4:59.");
    CHECK(server_notice_caption(translator("eng"), notice.kind, 3601) ==
          "You can't use matchmaking for another 1:00:01.");
    CHECK(server_notice_caption(translator("eng"), notice.kind, notice.seconds_left(342.)) ==
          "Your matchmaking wait has ended. Try searching again.");

    const auto permanent = matchmaking_restriction_notice({}, 10'000., 42.);
    CHECK(!permanent.seconds_left(42.));
    CHECK(server_notice_caption(translator("eng"), permanent.kind, permanent.seconds_left(42.)) ==
          notice_text(Notice::matchmaking_restricted).english);
    CHECK(!matchmaking_restriction_notice(10'300., {}, 42.).seconds_left(42.));
    CHECK(matchmaking_restriction_notice(9'999., 10'000., 42.).seconds_left(42.) == 0);
}

void match_route_uses_preset_and_context_instead_of_wire_display_text() {
    const Json wire{{"mode", "infection"}, {"phase", "results"}, {"preset", "game"}, {"label", "Локация"},
                    {"outcome", "survivors_win"}, {"players", Json::object()}, {"error", "private diagnostic"}};
    const auto match = decode_match_snapshot(wire);
    CHECK(match && match->route == Route::game);

    auto old_wire = wire;
    old_wire.erase("preset");
    CHECK(decode_match_snapshot(old_wire)->route == Route::location);
    old_wire["preset"] = "single";
    CHECK(decode_match_snapshot(old_wire)->route == Route::single);
    old_wire["preset"] = "unknown";
    CHECK(!decode_match_snapshot(old_wire));
    old_wire["preset"] = 42;
    CHECK(!decode_match_snapshot(old_wire));

    vmod::Localization catalog;
    std::vector<std::string> problems;
    catalog.add_language("ger", {{"menu.route.story", "Geschichte"}}, problems);
    CHECK(problems.empty());
    const auto german = vmod::Translator(catalog, "ger");
    CHECK(caption(german, route_captions[2]) == "Geschichte");
}

Json hunter_countdown() {
    return {{"mode", "hunter"}, {"phase", "countdown"}, {"round", 7}, {"selected_mode", "hunter"}, {"start_at", 10.},
        {"hunter", "2"}, {"players", {{"2", {{"state", "waiting"}}}, {"3", {{"state", "waiting"}}}}}};
}

const HudLabel& find(const HudLayout& layout, std::string_view text) {
    const auto label = std::ranges::find(layout.labels, text, &HudLabel::text);
    CHECK(label != layout.labels.end());
    return *label;
}

bool contains(const HudLayout& layout, std::string_view text) {
    return std::ranges::find(layout.labels, text, &HudLabel::text) != layout.labels.end();
}

void hunter_reel_scrolls_two_colored_labels_and_fades() {
    RoundHud hud;
    auto state = hunter_countdown();

    const auto spin = hud.compose(round_fixture(state), 2, 8.025, width, height, {}, translator("eng"));
    const auto& chaser = find(spin, "Chaser");
    const auto& runner = find(spin, "Runner");
    const auto russian = hud.compose(round_fixture(state), 2, 8.025, width, height, {}, translator("rus"));
    CHECK(contains(russian, "Охотник") && contains(russian, "Бегун"));
    CHECK(!contains(russian, "Chaser") && !contains(russian, "Runner"));
    CHECK(chaser.y > height / 2 + 105 && runner.y < height / 2 + 105);
    CHECK(chaser.raster == 64 && runner.raster == 64);
    CHECK(std::abs(chaser.color[3] + runner.color[3] - 1) < .0001f);
    CHECK(chaser.color[0] == 1.f && runner.color[2] == 1.f);
    CHECK(std::abs(chaser.y - runner.y - 24) < .001f);
    CHECK(find(spin, "3").size > 81.f && find(spin, "3").raster == 128);
    CHECK(!contains(spin, "Sprint: ∞   Shoot") && spin.rectangles.empty());

    const auto landed = hud.compose(round_fixture(state), 3, 9.7, width, height, {}, translator("eng"));
    CHECK(!contains(landed, "Chaser"));
    CHECK(std::abs(find(landed, "Runner").size - 43.2f) < .001f);

    state["phase"] = "running";

    const auto fading = hud.compose(round_fixture(state), 2, 10.325, width, height, {}, translator("eng"));
    CHECK(std::abs(find(fading, "Chaser").color[3] - .5f) < .0001f);
    CHECK(find(fading, "HUNTER").x == 680.f);
    CHECK(!contains(hud.compose(round_fixture(state), 2, 10.66, width, height, {}, translator("eng")), "Chaser"));
}

void terminal_results_do_not_draw_gameplay_overlays() {
    RoundHud hud;
    for (const auto mode : {"team", "one_life", "hunter"}) {
        for (const auto phase : {"results", "cancelled", "idle"}) {
            for (const auto language : {"eng", "rus"}) {
                auto state = hunter_countdown();
                state["mode"] = mode;
                state["phase"] = phase;
                state["match"] = {{"phase", "results"}, {"outcome", "success"}};
                const auto layout = hud.compose(round_fixture(state), 2, 20., width, height, {}, translator(language));
                CHECK(layout.labels.empty() && layout.rectangles.empty());
            }
        }
    }
}

void infection_reel_scrolls_and_lands_on_the_assigned_role() {
    RoundHud hud;
    Json state{{"mode", "infection"}, {"phase", "countdown"}, {"round", 1}, {"start_at", 10.},
               {"players", {{"2", {{"role", "runner"}, {"state", "waiting"}}},
                            {"3", {{"role", "infected"}, {"state", "waiting"}}}}}};
    const auto spin = hud.compose(round_fixture(state), 3, 8.025, width, height, {}, translator("eng"));
    const auto& infected = find(spin, "Infected");
    const auto& survivor = find(spin, "Survivor");
    CHECK(infected.y > height / 2 + 105 && survivor.y < height / 2 + 105);
    CHECK(infected.color[0] == 1.f && survivor.color[2] == 1.f);
    CHECK(std::abs(infected.color[3] + survivor.color[3] - 1) < .0001f);
    CHECK(!contains(spin, "INFECTED") && !contains(spin, "Runner"));

    const auto survivor_reveal = hud.compose(round_fixture(state), 2, 9.7, width, height, {}, translator("rus"));
    CHECK(std::abs(find(survivor_reveal, "Выживший").size - 43.2f) < .001f);
    CHECK(!contains(survivor_reveal, "Заражённый"));
    const auto infected_reveal = hud.compose(round_fixture(state), 3, 9.7, width, height, {}, translator("rus"));
    CHECK(std::abs(find(infected_reveal, "Заражённый").size - 43.2f) < .001f);
    CHECK(!contains(infected_reveal, "Выживший"));

    state["phase"] = "running";
    const auto fading = hud.compose(round_fixture(state), 2, 10.325, width, height, {}, translator("eng"));
    CHECK(std::abs(find(fading, "Survivor").color[3] - .5f) < .0001f);
    const auto healthy = hud.compose(round_fixture(state), 2, 10.66, width, height, {}, translator("eng"));
    CHECK(!contains(healthy, "Survivor") && !contains(healthy, "Infected"));
    const auto playing_infected = hud.compose(round_fixture(state), 3, 10.66, width, height, {}, translator("eng"));
    CHECK(!contains(playing_infected, "INFECTED") && !contains(playing_infected, "Infected"));
}

void infection_reloads_skip_the_reel_and_both_countdowns() {
    RoundHud hud;
    auto state = round_fixture({{"mode", "infection"}, {"phase", "running"}, {"round", 2},
        {"start_at", 10.}, {"expires_at", 110.},
        {"match", {{"mode", "infection"}, {"phase", "playing"}, {"index", 1}, {"total", 1}, {"remaining", 100.}}},
        {"players", {{"2", {{"role", "runner"}, {"state", "running"}}},
                     {"3", {{"role", "infected"}, {"state", "waiting"}, {"release_at", 12.}}}}}});
    for (const auto now : {9.99, 10., 10.4, 11.5}) {
        for (const auto player : {PlayerId{2}, PlayerId{3}}) {
            const auto view = hud.compose(state, player, now, width, height, {}, translator("eng"));
            CHECK(view.labels.empty() && view.rectangles.empty());
        }
    }
}

void infection_leaves_active_role_notifications_to_the_feed() {
    RoundHud hud;
    const Json state{{"mode", "infection"}, {"phase", "running"}, {"round", 1}, {"start_at", 10.},
                     {"players", {{"2", {{"role", "runner"}, {"state", "running"}}},
                                  {"3", {{"role", "infected"}, {"state", "running"},
                                          {"infected_by", "1"}, {"infectious_at", 11.75}}}}}};
    for (const auto now : {11.25, 12.}) {
        const auto healthy = hud.compose(round_fixture(state), 2, now, width, height, {}, translator("eng"));
        const auto healthy_russian = hud.compose(round_fixture(state), 2, now, width, height, {}, translator("rus"));
        CHECK(!contains(healthy, "RUNNER") && !contains(healthy, "INFECTED"));
        CHECK(!contains(healthy_russian, "БЕГУН") && !contains(healthy_russian, "ЗАРАЖЁННЫЙ"));

        const auto infected = hud.compose(round_fixture(state), 3, now, width, height, {}, translator("eng"));
        const auto infected_russian = hud.compose(round_fixture(state), 3, now, width, height, {}, translator("rus"));
        CHECK(!contains(infected, "INFECTED") && !contains(infected, "INFECTED · INCUBATING"));
        CHECK(!contains(infected_russian, "ЗАРАЖЁННЫЙ") && !contains(infected_russian, "ЗАРАЖЁННЫЙ · ИНКУБАЦИЯ"));
    }
}

void infection_results_are_not_drawn_over_the_game() {
    RoundHud hud;
    auto state = Json{{"mode", "infection"}, {"phase", "results"}, {"round", 1}, {"outcome", "survivors_win"}};
    auto layout = hud.compose(round_fixture(state), 2, 12., width, height, {}, translator("eng"));
    CHECK(layout.labels.empty() && layout.rectangles.empty());

    state["match"] = {{"phase", "results"}, {"outcome", "survivors_win"}, {"total", 1}, {"remaining", 0.}};
    layout = hud.compose(round_fixture(state), 2, 12., width, height, {"Watching: Runner", "V — free camera", {}}, translator("eng"));
    CHECK(layout.labels.empty() && layout.rectangles.empty());

    state["match"]["phase"] = "between";
    state["match"]["remaining"] = 50.;
    layout = hud.compose(round_fixture(state), 2, 12., width, height, {}, translator("eng"));
    CHECK(layout.labels.size() == 1 && contains(layout, "Next round: 2") && !contains(layout, "0:50"));
    CHECK(layout.rectangles.empty());
}

void timer_rounds_keep_the_clock_and_round_number_after_playlist_wrap() {
    RoundHud hud;
    for (const bool series : {false, true}) {
        Json state{{"mode", "one_life"}, {"phase", "results"}, {"round", 5},
            {"match", {{"mode", "one_life"}, {"phase", "between"}, {"series", series},
                       {"index", 4}, {"total", 1}, {"ends_at", 610.}}}};
        auto layout = hud.compose(round_fixture(state), 2, 10., width, height, {}, translator("eng"));
        CHECK(contains(layout, "Next round: 6") && !contains(layout, "10:00"));
        state["match"]["phase"] = "results";
        CHECK(hud.compose(round_fixture(state), 2, 610., width, height, {}, translator("eng")).labels.empty());
    }
    MatchDetailsHud details;
    RoundSnapshot round;
    round.mode = Mode::one_life;
    auto& match = round.match.emplace();
    match.mode = Mode::one_life;
    match.series = true;
    match.phase = MatchPhase::playing;
    match.index = 4;
    match.total = 1;
    match.ends_at = 610.;
    const auto& layout = details.compose(round, {width, height, 10., 2, 2, 0, {}}, translator("eng"));
    CHECK(details_label(layout, "10:00").text == "10:00");
    CHECK(details_label(layout, "Round 5").text == "Round 5");
}

void hunter_rotation_count_is_only_shown_in_details() {
    RoundHud hud;
    const Json state{{"mode", "hunter"}, {"phase", "running"}, {"round", 5}, {"start_at", 290.},
        {"match", {{"mode", "hunter"}, {"phase", "playing"}, {"series", true}, {"ends_at", 300.}}}};
    for (const bool spectating : {false, true}) {
        const auto text = spectating ? SpectatorHudText{"Watching: Runner", "V - free camera", {}} : SpectatorHudText{};
        const auto layout = hud.compose(round_fixture(state), 2, 310., width, height, text, translator("eng"));
        CHECK(!contains(layout, "0:00") && !contains(layout, "Final round"));
        MatchDetailsHud details;
        auto round = round_fixture(state);
        round.match->index = 2;
        round.match->total = 4;
        const auto& tab = details.compose(round, {width, height, 310., 2, 4, 0, {}}, translator("eng"));
        CHECK(contains(tab, "Round 3/4") && !contains(tab, "0:00"));
        round.match->total = 3;
        CHECK(contains(details.compose(round, {width, height, 310., 2, 3, 0, {}}, translator("eng")), "Round 3/3"));
    }
}

void hunter_loading_does_not_show_a_final_round_before_the_timer_starts() {
    RoundHud hud;
    MatchDetailsHud details;
    for (const bool has_zero_deadline : {false, true}) {
        Json state{{"mode", "hunter"}, {"phase", "idle"}, {"round", 0},
            {"match", {{"mode", "hunter"}, {"phase", "loading"}, {"series", true}}}};
        if (has_zero_deadline) state["match"]["ends_at"] = 0.;
        const auto round = round_fixture(state);
        const auto layout = hud.compose(round, 2, 10., width, height, {}, translator("eng"));
        CHECK(!contains(layout, "Final round") && !contains(layout, "0:00"));
        const auto& roster = details.compose(round, {width, height, 10., 2, 2, 0, {}}, translator("eng"));
        CHECK(!contains(roster, "Final round") && !contains(roster, "0:00"));
    }
}

void infection_clock_stays_at_zero_during_overtime() {
    RoundHud hud;
    const Json state{{"mode", "infection"}, {"phase", "running"}, {"round", 2},
        {"start_at", 10.}, {"expires_at", 20.}, {"exit_closed_at", 23.},
        {"match", {{"mode", "infection"}, {"phase", "playing"}, {"remaining", 10.}}}};
    for (double now : {20., 24., 30.}) {
        const auto layout = hud.compose(round_fixture(state), 2, now, width, height, {}, translator("eng"));
        CHECK(!contains(layout, "0:00"));
        MatchDetailsHud details;
        CHECK(contains(details.compose(round_fixture(state), {width, height, now, 2, 3, 0, {}}, translator("eng")), "0:00"));
        CHECK(!contains(layout, "Last map · reach the exit") && !contains(layout, "Exit closed"));
        CHECK(layout.rectangles.empty());
    }
}

void spectator_panel_keeps_the_bottom_clear() {
    RoundHud hud;
    const Json state{{"mode", "infection"}, {"phase", "running"}, {"round", 2},
        {"start_at", 10.}, {"expires_at", 150.},
        {"match", {{"mode", "infection"}, {"phase", "playing"}, {"remaining", 140.}}}};
    const auto round = round_fixture(state);
    const SpectatorHudText following{"Watching: Runner", "V — free camera", {}};
    const SpectatorHudText free_camera{"Свободная камера", "V — к игроку",
        {"← / → — движение влево и вправо", "↑ / ↓ — движение вверх и вниз"}};
    for (const auto [screen_width, screen_height] : {std::pair{640.f, 360.f}, std::pair{800.f, 600.f},
                                                     std::pair{1280.f, 720.f}, std::pair{3440.f, 1440.f}}) {
        for (const auto& text : {following, free_camera}) {
            const auto layout = hud.compose(round, 2, 12., screen_width, screen_height, text, translator("eng"));
            CHECK(layout.rectangles.size() == 2);
            CHECK(layout.labels.size() == (text.movement_hints[0].empty() ? 2u : 4u));
            const auto& panel = layout.rectangles.front();
            const auto& stripe = layout.rectangles.back();
            const auto& title = layout.labels[0];
            const auto& hint = layout.labels[1];
            CHECK(panel.left > 0 && panel.right < screen_width && panel.bottom < screen_height / 2);
            CHECK(std::abs(panel.left + panel.right - screen_width) < .01f);
            CHECK(panel.color == hud_palette::background && stripe.color == hud_palette::primary_text);
            CHECK(stripe.left == panel.left && stripe.top == panel.top && stripe.bottom == panel.bottom);
            CHECK(!contains(layout, "2:18"));
            MatchDetailsHud details;
            CHECK(contains(details.compose(round, {width, height, 12., 2, 4, 0, {}}, translator("eng")), "2:18"));
            CHECK(title.text == text.title && hint.text == text.camera_hint);
            CHECK(title.size > hint.size && title.y > hint.y);
            for (const auto& label : layout.labels) {
                CHECK(label.x > stripe.right && label.x + label.width < panel.right);
                CHECK(screen_height - label.y - label.size / 2 > panel.top);
                CHECK(screen_height - label.y + label.size / 2 < panel.bottom);
            }
            if (!text.movement_hints[0].empty()) {
                CHECK(layout.labels[2].text == text.movement_hints[0] && layout.labels[2].y < hint.y);
                CHECK(layout.labels[3].text == text.movement_hints[1] && layout.labels[3].y < layout.labels[2].y);
            }
        }
    }
}

void spectator_panel_expands_for_long_names_and_bindings_and_clears_on_exit() {
    RoundHud hud;
    RoundSnapshot round;
    round.phase = Phase::running;
    const SpectatorHudText short_name{"Watching: Runner", "V — free camera", {}};
    const auto compact = hud.compose(round, 2, 12., width, height, short_name, translator("eng"));
    const SpectatorHudText long_name{"Watching: 長長長長長長長長長長長長長長長長長長長長長長長長",
        "Xbox 1 DPadUp / Xbox 4 DPadDown — free camera",
        {"Xbox 4 DPadLeft / Xbox 3 DPadLeft / Xbox 4 DPadRight / Xbox 3 DPadRight — change player", {}}};
    const auto& wide = hud.compose(round, 2, 12., width, height, long_name, translator("eng"));
    CHECK(wide.labels.size() == 3 && wide.rectangles.size() == 2);
    CHECK(wide.labels[0].text == long_name.title && wide.labels[2].text == long_name.movement_hints[0]);
    CHECK(wide.labels[0].width > compact.labels[0].width);
    CHECK(wide.rectangles[0].left < compact.rectangles[0].left);
    CHECK(wide.rectangles[0].top == compact.rectangles[0].top && wide.rectangles[0].bottom > compact.rectangles[0].bottom);
    round.phase = Phase::stopping;
    const auto& hidden = hud.compose(round, 2, 12., width, height, long_name, translator("eng"));
    CHECK(hidden.labels.empty() && hidden.rectangles.empty());
    round.phase = Phase::running;
    const auto& restored = hud.compose(round, 2, 12., width, height, short_name, translator("eng"));
    CHECK(restored.labels.size() == 2 && restored.labels[0].text == short_name.title);
    CHECK(restored.rectangles[0].left == compact.rectangles[0].left);
}

void terminal_matches_suppress_stale_active_and_spectator_hud() {
    RoundHud hud;
    for (const auto match_phase : {"results", "cancelled", "between", "loading"}) {
        for (const auto phase : {"preparing", "countdown", "running", "results", "cancelled"}) {
            auto state = hunter_countdown();
            state["phase"] = phase;
            state["match"] = {{"phase", match_phase}};
            const auto layout = hud.compose(round_fixture(state), 2, 9., width, height,
                                            {"Watching: Runner", "V — free camera", {}}, translator("eng"));
            CHECK(layout.labels.empty() && layout.rectangles.empty());
        }
    }
}

void between_series_rounds_displays_the_next_round_without_a_panel() {
    RoundHud hud;
    auto state = hunter_countdown();
    state["phase"] = "results";
    state["match"] = {{"phase", "between"}, {"series", true}, {"index", 0}};
    const auto layout = hud.compose(round_fixture(state), 2, 20., 1152.f, 648.f, {}, translator("eng"));
    CHECK(layout.labels.size() == 1 && layout.labels.front().text == "Next round: 2");
    CHECK(layout.rectangles.empty());
}

void previous_results_do_not_reappear_during_the_next_countdown() {
    RoundHud hud;
    auto state = hunter_countdown();
    const auto expected = hud.compose(round_fixture(state), 2, 9., width, height, {}, translator("eng"));
    state["previous_results"] = {{"phase", "results"}, {"mode", "hunter"},
        {"match", {{"phase", "results"}, {"outcome", "forfeit"}}}};
    const auto actual = hud.compose(round_fixture(state), 2, 9., width, height, {}, translator("eng"));
    CHECK(!actual.labels.empty());
    CHECK(actual.labels.size() == expected.labels.size());
    CHECK(actual.rectangles.size() == expected.rectangles.size());
    for (size_t index = 0; index < actual.labels.size(); ++index)
        CHECK(actual.labels[index].text == expected.labels[index].text);
}

void hud_preserves_proportions_across_resolutions_and_aspect_ratios() {
    auto countdown = hunter_countdown();
    auto preparing = countdown;
    preparing["phase"] = "preparing";
    auto running = countdown;
    running["phase"] = "running";
    running["players"]["2"]["state"] = "running";
    auto results = countdown;
    results["phase"] = "results";
    results["players"] = Json::object();
    for (unsigned id = 1; id <= 8; ++id) {
        results["players"][std::to_string(id)] = {{"nickname", "Player " + std::to_string(id)},
            {"state", "finished"}, {"role", id == 2 ? "hunter" : "runner"}, {"elapsed", 10. + id}};
    }
    const std::array states{preparing, countdown, running, results};
    constexpr std::array resolutions{std::pair{640.f, 360.f}, std::pair{800.f, 600.f},
        std::pair{1024.f, 768.f}, std::pair{1280.f, 720.f}, std::pair{1280.f, 800.f},
        std::pair{1366.f, 768.f}, std::pair{1920.f, 1080.f}, std::pair{1920.f, 1200.f},
        std::pair{2560.f, 1440.f}, std::pair{3440.f, 1440.f}, std::pair{3840.f, 2160.f}};
    const auto close = [](float actual, float expected) { CHECK(std::abs(actual - expected) < .01f); };
    for (const auto& state : states) {
        const auto server_now = state["phase"] == "running" ? 12. : 9.;
        for (const auto& spectator : {SpectatorHudText{}, SpectatorHudText{"Watching: Player 3", "V — free camera", {}}}) {
            RoundHud hud;

            for (const auto [screen_width, screen_height] : resolutions) {
                const auto scale = std::min(screen_width / 1024.f, screen_height / 768.f);
                const auto reference = hud.compose(round_fixture(state), 2, server_now, screen_width / scale, screen_height / scale, spectator, translator("eng"));
                const auto actual = hud.compose(round_fixture(state), 2, server_now, screen_width, screen_height, spectator, translator("eng"));
                const bool no_caption = state["phase"] == "results" || (state["phase"] == "running" && spectator.title.empty());
                CHECK(reference.labels.empty() == no_caption);
                CHECK(actual.labels.size() == reference.labels.size());
                CHECK(actual.rectangles.size() == reference.rectangles.size());
                for (std::size_t index = 0; index < actual.labels.size(); ++index) {
                    const auto& a = actual.labels[index];
                    const auto& b = reference.labels[index];
                    CHECK(a.text == b.text && a.color == b.color && a.raster == b.raster);
                    close(a.x, b.x * scale);
                    close(a.y, b.y * scale);
                    close(a.size, std::clamp(b.size * scale, 6.f, 120.f));
                    CHECK(a.size >= 6 && a.size <= 120);
                    close(a.width, b.width * scale);
                    close(a.outline, b.outline * scale);
                    CHECK(a.x >= 0 && a.x <= screen_width && a.y >= 0 && a.y <= screen_height);
                }
                for (std::size_t index = 0; index < actual.rectangles.size(); ++index) {
                    const auto& a = actual.rectangles[index];
                    const auto& b = reference.rectangles[index];
                    close(a.left, b.left * scale);
                    close(a.top, b.top * scale);
                    close(a.right, b.right * scale);
                    close(a.bottom, b.bottom * scale);
                    CHECK(a.left >= 0 && a.right <= screen_width && a.top >= 0 && a.bottom <= screen_height);
                }
            }
        }
    }
}

void invalid_hud_extents_do_not_produce_draw_commands() {
    RoundHud hud;
    const auto state = hunter_countdown();
    const auto infinity = std::numeric_limits<float>::infinity();
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    for (const auto [w, h] : {std::pair{0.f, 768.f}, {1360.f, 0.f}, {-1.f, 768.f},
                             {infinity, 768.f}, {1360.f, infinity}, {nan, 768.f}, {1360.f, nan}}) {
        const auto layout = hud.compose(round_fixture(state), 2, 9., w, h, {}, translator("eng"));
        CHECK(layout.labels.empty() && layout.rectangles.empty());
    }
}

void lobby_results_preserve_all_players_order_and_times() {
    Json match{{"phase", "results"}, {"outcome", "success"}, {"players", Json::object()}};
    for (unsigned id = 1; id <= 8; ++id) {
        match["players"][std::to_string(id)] = {{"nickname", "Player"},
            {"state", "alive"}, {"passed", id}, {"elapsed", 10. + id}};
    }
    const auto results = describe_match_results(match_fixture(match), translator("eng"));
    CHECK(results.outcome == "Route completed" && results.players.size() == 8);
    for (unsigned index = 0; index < 8; ++index) {
        const auto id = 8 - index;
        const auto& player = results.players[index];
        CHECK(player.player == std::to_string(id) && player.passed == id);
        CHECK(player.nickname == "Player (#" + std::to_string(id) + ')');
        CHECK(player.status == "Survived" && player.elapsed == std::to_string(10 + id) + ".00 s");
    }
}

void lobby_results_preserve_forfeit_statuses_and_localization() {
    const Json match{{"phase", "results"}, {"outcome", "forfeit"}, {"players", {
        {"2", {{"nickname", "Hunter"}, {"state", "left"}, {"result", "defeat"}}},
        {"3", {{"nickname", "Runner"}, {"state", "alive"}, {"result", "victory"}}}}}};
    const auto english = describe_match_results(match_fixture(match), translator("eng"));
    const auto russian = describe_match_results(match_fixture(match), translator("rus"));
    CHECK(english.outcome == "A player left the match");
    CHECK(english.players.size() == 2 && russian.players.size() == 2);
    CHECK(english.players[0].player == "3" && english.players[0].status == "Won by forfeit");
    CHECK(english.players[1].player == "2" && english.players[1].status == "Lost (left the match)");
    CHECK(russian.outcome != english.outcome && !russian.outcome.empty());
    for (size_t index = 0; index < 2; ++index) {
        CHECK(russian.players[index].nickname == english.players[index].nickname);
        CHECK(russian.players[index].status != english.players[index].status);
        CHECK(!russian.players[index].status.empty());
    }
}

void a_surviving_hunter_loses_when_the_runners_win() {
    const Json match{{"mode", "hunter"}, {"phase", "results"}, {"outcome", "runners_win"}, {"hunter", "1"},
        {"players", {
            {"1", {{"nickname", "Hunter"}, {"state", "survived"}}},
            {"2", {{"nickname", "Escaped runner"}, {"state", "finished"}, {"passed", 1}}},
            {"3", {{"nickname", "Caught runner"}, {"state", "caught"}}}
        }}};
    const auto results = describe_match_results(match_fixture(match), translator("eng"));
    CHECK(results.players.size() == 3);
    CHECK(results.players[0].player == "2" && results.players[0].status == "Finished");
    CHECK(results.players[1].player == "3" && results.players[1].status == "Caught");
    CHECK(results.players[2].player == "1" && results.players[2].status == "Defeat");
}

void hunter_cooldown_dial_replaces_the_bar() {
    RoundHud hud;
    auto state = round_fixture(hunter_countdown());
    state.phase = Phase::running;
    state.players.at(2).life = Life::running;
    state.players.at(3).life = Life::running;
    auto& ability = state.hunter->abilities.emplace();
    ability.shot_ready_at = 17.;
    auto& match = state.match.emplace();
    match.mode = Mode::hunter;
    match.phase = MatchPhase::playing;
    match.ends_at = 75.;
    for (const auto id : {PlayerId{2}, PlayerId{3}}) {
        const auto& layout = hud.compose(state, id, 15.5, width, height, {}, translator("eng"));
        CHECK(layout.rectangles.empty() && !contains(layout, "1:00") && !contains(layout, "Sprint: ∞   Shoot"));
    }
    const auto sample = [&](double now) { return HunterCooldown::sample(state, now); };
    CHECK(!sample(14.) && !sample(17.5));
    const auto appearing = sample(14.12), fading = sample(17.25);
    CHECK(appearing && fading && fading->progress == 1.f);
    CHECK(std::abs(appearing->opacity - .5f) < .001f && std::abs(fading->opacity - .5f) < .001f);
    for (unsigned step = 1; step <= 12; ++step) {
        const auto dial = sample(14. + step * .25);
        CHECK(dial && std::abs(dial->progress - step / 12.f) < .001f);
    }
    ability.shot_ready_at = 20.;
    CHECK(sample(17.25) && sample(17.25)->progress < .1f);
    ability.shot_cooldown = 0.;
    CHECK(!sample(19.));
    ability.shot_cooldown = 2.;
    CHECK(sample(19.) && sample(19.)->progress == .5f);
    CHECK(!sample(std::numeric_limits<double>::quiet_NaN()));
    state.players.at(2).connected = false;
    CHECK(!sample(19.));
    state.players.at(2).connected = true;
    state.players.at(2).life = Life::dead;
    CHECK(!sample(19.));
    state.players.at(2).life = Life::running;
    state.phase = Phase::results;
    CHECK(!sample(19.));
}

void hunter_dial_fills_and_shimmers_counterclockwise() {
    const auto render = [](float progress, float wave, float scale) {
        std::vector<float> rim;
        float area = 0.f;
        unsigned caps = 0;
        HunterCooldown{progress, 1.f, wave}.draw({0, 0}, scale, [&](const auto& points, HudColor color) {
            if (points.size() == 3) {
                const auto half = HunterCooldown::stroke * scale * .5f;
                const auto& middle = points[0];
                const auto& tip = points[1];
                CHECK(std::hypot(middle.x, middle.y) > 6.f * scale);
                CHECK(std::hypot(tip.x - middle.x, tip.y - middle.y) <= half + .001f);
                if (progress == .25f && caps == HunterCooldown::cap_steps / 2 - 1)
                    CHECK(std::abs(tip.x - half) < .001f);
                if (progress == .25f && caps == HunterCooldown::cap_steps * 3 / 2)
                    CHECK(std::abs(tip.y + half) < .001f);
                if (progress > .99f && caps < HunterCooldown::cap_steps)
                    CHECK(tip.x <= (1.f - progress) * 18.f * scale);
                ++caps;
                return;
            }
            CHECK(points.size() == 4);
            if (rim.empty()) {
                CHECK(points[1].x == 0.f && points[1].y == HunterCooldown::radius * scale);
                CHECK(points[2].x < 0.f && points[2].y < points[1].y);
                CHECK(points[1].y - points[0].y == HunterCooldown::stroke * scale);
            }
            const auto inner = (HunterCooldown::radius - HunterCooldown::stroke) * scale;
            for (const auto& p : points)
                CHECK(p.x * points[0].x + p.y * points[0].y > .97f * inner * inner);
            CHECK(std::ranges::all_of(color, [&](float c) { return c == color[3]; }));
            CHECK(color[3] > 0.f && color[3] <= 1.f);
            rim.push_back(color[3]);
            if (color[3] < .5f) return;
            if (progress <= .25f) CHECK(points[1].x <= .001f && points[2].y >= -.001f);
            for (unsigned i = 0; i < points.size(); ++i) {
                const auto& a = points[i];
                const auto& b = points[(i + 1) % points.size()];
                area += (a.x * b.y - b.x * a.y) / 2.f;
            }
        });
        CHECK(caps == (progress == 1.f ? 0u : 2 * HunterCooldown::cap_steps));
        CHECK(rim.size() >= HunterCooldown::segments && rim.size() + caps <= HunterCooldown::max_polygons);
        if (progress == 1.f) {
            const auto peak = std::ranges::max_element(rim) - rim.begin();
            CHECK(std::abs(peak + .5f - wave * HunterCooldown::segments) <= .51f);
        }
        return area;
    };
    const auto full = render(1.f, .75f, 1.f);
    CHECK(full > 104.f && full < 107.f);
    CHECK(std::abs(render(1.f, .25f, 1.f) - full) < .001f);
    CHECK(std::abs(render(.25f, .25f, 1.f) - full * .25f) < .001f);
    CHECK(std::abs(render(.41f, .5f, 2.f) - full * .41f * 4.f) < .005f);
    CHECK(std::abs(render(.999f, .5f, 1.f) - full * .999f) < .001f);
}

void extreme_valid_viewports_preserve_the_sdk_style_contract() {
    RoundHud hud;
    const auto state = hunter_countdown();
    const auto layout = hud.compose(round_fixture(state), 2, 9., 16384, 16384, {}, translator("eng"));
    CHECK(!layout.labels.empty());
    for (const auto& label : layout.labels) {
        CHECK(label.size >= 6 && label.size <= 120 && label.outline >= 0 && label.outline <= 16);
    }
}

void spectator_cycles_by_current_horizontal_position() {
    vmod_api api{};
    api.set_scene_camera = [](void*, uint64_t, const double*) -> vmod_status { return VMOD_OK; };
    Spectator spectator(api);
    vmod_scene_frame frame{};
    frame.generation = 1;
    std::array targets{std::pair{PlayerId{1}, Point{300., 0.}}, std::pair{PlayerId{2}, Point{100., 50.}},
                       std::pair{PlayerId{3}, Point{200., -10.}}, std::pair{PlayerId{4}, Point{200., -80.}}};
    double now = 1.;
    const auto tick = [&](uint32_t buttons) {
        spectator.tick(frame, {}, targets, true, {buttons, true}, now);
        now += .05;
        return spectator.target();
    };
    const auto left = mask(MatchAction::left);
    const auto right = mask(MatchAction::right);
    CHECK(tick(0) == 2);
    CHECK(tick(right) == 3);
    CHECK(tick(right) == 3);
    CHECK(tick(0) == 3);
    CHECK(tick(right) == 4);
    CHECK(tick(left) == 3);
    for (auto& [id, point] : targets) if (id == 1) point[0] = 150.;
    CHECK(tick(0) == 3);
    CHECK(tick(left) == 1);
    CHECK(tick(0) == 1);
    CHECK(tick(left) == 2);
    CHECK(tick(0) == 2);
    CHECK(tick(left) == 4);
    CHECK(tick(right) == 2);
}

void spectator_labels_follow_language_and_clear_with_the_camera() {
    vmod_api api{};
    api.size = sizeof(api);
    api.abi_version = VMOD_ABI_VERSION;
    api.capabilities = VMOD_CAP_INPUT;
    api.sample_input = [](void*, const vmod_input_request*, vmod_input_sample* sample) -> vmod_status {
        *sample = {};
        sample->focused = 1;
        return VMOD_OK;
    };
    api.set_scene_camera = [](void*, uint64_t, const double*) -> vmod_status { return VMOD_OK; };
    Spectator spectator(api);
    vmod_scene_frame frame{};
    frame.generation = 1;
    const vmod_scene_actor actor{};
    std::array targets{std::pair{PlayerId{2}, Point{100., 200.}}};
    MatchInput input;
    input.sample(api, frame.generation, true);
    spectator.tick(frame, actor, targets, true, {0, true}, 1.);
    const auto following = spectator.hud_text("Runner", translator("eng"), input, false);
    CHECK(following.title == "Watching: Runner" && following.camera_hint == "V — free camera");
    CHECK(following.movement_hints[0].empty());
    spectator.tick(frame, actor, targets, true, {mask(MatchAction::hud), true}, 1.1);
    CHECK(spectator.hud_text("Runner", translator("eng"), input, true).movement_hints[0].ends_with(" — change player"));
    spectator.tick(frame, actor, targets, true, {mask(MatchAction::camera), true}, 1.2);
    const auto free_camera = spectator.hud_text("Runner", translator("eng"), input, true);
    CHECK(free_camera.title == "Free camera" && free_camera.camera_hint == "V — follow player");
    CHECK(free_camera.movement_hints[0].ends_with(" — pan left or right"));
    CHECK(free_camera.movement_hints[1].ends_with(" — pan up or down"));
    CHECK(free_camera.movement_hints[1].find(" / W") != std::string::npos);
    spectator.tick(frame, actor, targets, true, {0, true}, 1.3);
    spectator.tick(frame, actor, targets, true, {mask(MatchAction::camera), true}, 1.4);
    CHECK(spectator.hud_text("Runner", translator("rus"), input, false).title == "Наблюдение: Runner");
    spectator.tick(frame, actor, {}, true, {0, true}, 1.5);
    CHECK(spectator.target() == 0);
    const auto waiting = spectator.hud_text("", translator("eng"), input, true);
    CHECK(waiting.title == "Waiting for players" && waiting.movement_hints[0].empty());
    spectator.tick(frame, actor, targets, true, {0, true}, 1.6);
    CHECK(spectator.target() == 2);
    CHECK(spectator.hud_text("Another runner", translator("eng"), input, false).title == "Watching: Another runner");
    spectator.reset();
    CHECK(spectator.hud_text("Runner", translator("rus"), input, false).title.empty());
}

void hud_and_names_require_separate_fresh_holds() {
    vmod_input_sample pressed{};
    pressed.focused = 1;
    vmod_api api{};
    api.size = sizeof(api);
    api.abi_version = VMOD_ABI_VERSION;
    api.capabilities = VMOD_CAP_INPUT;
    api.context = &pressed;
    api.sample_input = [](void* context, const vmod_input_request* request, vmod_input_sample* output) -> vmod_status {
        *output = *static_cast<vmod_input_sample*>(context);
        for (size_t index = 0; index < std::size(output->keyboard); ++index) {
            output->keyboard[index] &= request->keyboard[index];
        }
        return VMOD_OK;
    };
    MatchInput input;
    CHECK(!input.sample(api, 1, true).held);
    constexpr unsigned toggle = 0x78;
    pressed.keyboard[toggle / 32] = 1u << (toggle % 32);
    input.sample(api, 1, true);
    CHECK(input.hidden());
    input.sample(api, 1, true);
    CHECK(input.hidden());
    pressed.keyboard[toggle / 32] = 0;
    input.sample(api, 1, true);
    pressed.keyboard[toggle / 32] = 1u << (toggle % 32);
    input.sample(api, 1, true);
    CHECK(!input.hidden());
    pressed.keyboard[0] = 1u << 9;
    CHECK(input.sample(api, 1, true).down(MatchAction::hud));
    pressed.keyboard[5] = 2;
    CHECK(!input.sample(api, 1, true).down(MatchAction::names));
    pressed.keyboard[5] = 1;
    const auto both = input.sample(api, 1, true);
    CHECK(both.down(MatchAction::hud) && both.down(MatchAction::names));
    pressed.keyboard[0] = 0;
    const auto names = input.sample(api, 1, true);
    CHECK(!names.down(MatchAction::hud) && names.down(MatchAction::names));
    ++pressed.focus_generation;
    CHECK(!input.sample(api, 1, true).held);
    pressed.keyboard[5] = 0;
    CHECK(!input.sample(api, 1, true).held);
    pressed.keyboard[5] = 1;
    CHECK(input.sample(api, 1, true).down(MatchAction::names));
    CHECK(!input.sample(api, 1, false).held);
    CHECK(!input.sample(api, 1, true).held);
    CHECK(!input.sample(api, 2, true).held);
}

void spectator_uses_published_controller_and_keyboard_bindings() {
    struct Input {
        vmod_input_sample pressed{};
        uint32_t camera_button = 0x10000;
    } host;
    host.pressed.focused = 1;
    vmod_api api{};
    api.size = sizeof(api);
    api.abi_version = VMOD_ABI_VERSION;
    api.capabilities = VMOD_CAP_INPUT | VMOD_CAP_INPUT_BINDINGS;
    api.context = &host;
    api.set_scene_camera = [](void*, uint64_t, const double*) -> vmod_status { return VMOD_OK; };
    api.read_input_bindings = [](void* context, vmod_string, vmod_action_binding* bindings, uint32_t count) -> vmod_status {
        CHECK(count == static_cast<uint32_t>(MatchAction::count));
        std::fill_n(bindings, count, vmod_action_binding{});
        bindings[static_cast<size_t>(MatchAction::camera)].primary = {2, static_cast<Input*>(context)->camera_button};
        bindings[static_cast<size_t>(MatchAction::up)].primary = {VMOD_BINDING_KEYBOARD, 'I'};
        return VMOD_OK;
    };
    api.sample_input = [](void* context, const vmod_input_request* request, vmod_input_sample* output) -> vmod_status {
        CHECK(request->controllers == (1u << 1));
        CHECK(request->keyboard['I' / 32] == (1u << ('I' % 32)));
        *output = static_cast<Input*>(context)->pressed;
        return VMOD_OK;
    };
    MatchInput input;
    CHECK(!input.sample(api, 1, true).held);
    host.pressed.controllers[1] = 0x10000;
    host.pressed.keyboard['I' / 32] = 1u << ('I' % 32);
    const auto buttons = input.sample(api, 1, true);
    CHECK(buttons.down(MatchAction::camera) && buttons.down(MatchAction::up));
    CHECK(input.caption(MatchAction::camera, translator("eng")) == "Xbox 2 LT");
    CHECK(input.caption(MatchAction::up, translator("eng")) == "I");
    Spectator spectator(api);
    vmod_scene_frame frame{};
    frame.generation = 1;
    spectator.tick(frame, {}, {}, true, {0, true}, 1.);
    CHECK(spectator.hud_text("", translator("eng"), input, false).camera_hint == "Xbox 2 LT — free camera");
    host.camera_button = 0x20000;
    input.sample(api, 1, true);
    CHECK(spectator.hud_text("", translator("eng"), input, false).camera_hint == "Xbox 2 RT — free camera");
}

void invalid_published_device_falls_back_to_default_bindings() {
    vmod_api api{};
    api.size = sizeof(api);
    api.abi_version = VMOD_ABI_VERSION;
    api.capabilities = VMOD_CAP_INPUT | VMOD_CAP_INPUT_BINDINGS;
    vmod_input_binding invalid{};
    api.context = &invalid;
    api.read_input_bindings = [](void* context, vmod_string, vmod_action_binding* bindings, uint32_t) -> vmod_status {
        bindings[0].primary = *static_cast<vmod_input_binding*>(context);
        return VMOD_OK;
    };
    api.sample_input = [](void*, const vmod_input_request* request, vmod_input_sample* output) -> vmod_status {
        CHECK(request->keyboard[0] & (1u << 9));
        CHECK(request->controllers == 0);
        output->focused = 1;
        return VMOD_OK;
    };
    MatchInput input;
    for (const auto binding : {vmod_input_binding{VMOD_BINDING_CONTROLLER_COUNT + 1, 1},
                               vmod_input_binding{1, 3}, vmod_input_binding{2, 0x400},
                               vmod_input_binding{4, 0}, vmod_input_binding{0, 256}}) {
        invalid = binding;
        CHECK(input.sample(api, 1, true).usable);
    }
}

void the_last_survivor_and_the_infected_receive_different_alerts() {
    RoundSnapshot round;
    round.round = 1; round.phase = Phase::running; round.mode = Mode::infection;
    round.infection.emplace();
    constexpr PlayerId participants[]{1, 2, 3};
    for (PlayerId id : participants) {
        round.players[id].life = Life::running;
        round.players[id].role = id == 1 ? RoundRole::infected : RoundRole::runner;
    }
    round.players.at(2).nickname = "Max";
    auto next = round;
    ++next.revision;
    next.players.at(3).role = RoundRole::infected;
    for (PlayerId viewer : participants) {
        RoundNotifications feed;
        feed.observe(round, next, viewer, 2., translator("eng"));
        auto later = next;
        ++later.revision;
        feed.observe(next, later, viewer, 3., translator("eng"));
        const auto layout = feed.compose(3., width, height);
        CHECK(layout.labels.size() == 1);
        CHECK(layout.labels.front().text == (viewer == 2 ? "You are the last survivor! Escape!" : "Max is the last survivor! Catch them!"));
    }
    next.players.at(3).role = RoundRole::runner;
    next.players.at(3).life = Life::finished;
    RoundNotifications feed;
    feed.observe(round, next, 2, 4., translator("eng"));
    CHECK(!contains(feed.compose(4., width, height), "You are the last survivor! Escape!"));
}

void round_notices_announce_new_outcomes_once() {
    RoundSnapshot before;
    before.round = 1;
    before.phase = Phase::running;
    before.mode = Mode::hunter;
    for (PlayerId id = 1; id <= 4; ++id) before.players[id].life = Life::running;
    before.players[2].nickname = "Jo";
    before.players[3].nickname = "Max";
    before.players[4].nickname = "Eve";
    auto after = before;
    after.revision++;
    after.phase = Phase::results;
    after.players[1].life = Life::caught;
    after.players[2].life = Life::caught;
    after.players[3].life = Life::dead;
    after.players[4].life = Life::finished;
    RoundNotifications feed;
    feed.observe(before, after, 1, 10., translator("eng"));
    feed.observe(after, after, 1, 11., translator("eng"));
    const auto layout = feed.compose(11., width, height);
    CHECK(layout.labels.size() == 4);
    CHECK(layout.labels[0].text == "Eve escaped");
    CHECK(layout.labels[1].text == "Max died");
    CHECK(layout.labels[2].text == "Jo was caught");
    CHECK(layout.labels[3].text == "You were caught");
    CHECK(layout.rectangles.size() == 8);
    CHECK((layout.rectangles[1].color == HudColor{1.f, 1.f, 1.f, 1.f}));
    for (const auto stripe : {3, 5, 7}) {
        CHECK((layout.rectangles[stripe].color == HudColor{1.f, .20f, .20f, 1.f}));
    }
    auto next = after;
    next.round++;
    next.phase = Phase::countdown;
    feed.observe(after, next, 1, 12., translator("eng"));
    CHECK(feed.compose(12., width, height).labels.empty());

    RoundNotifications localized;
    localized.observe(before, after, 1, 10., translator("rus"));
    const auto russian = localized.compose(11., width, height);
    CHECK(russian.labels.size() == 4);
    CHECK(russian.labels[0].text == "Eve — сбежал(а)");
    CHECK(russian.labels[1].text == "Max — погиб(ла)");
    CHECK(russian.labels[2].text == "Jo — пойман(а)");
    CHECK(russian.labels[3].text == "Вас поймали");
    const auto russian_translator = translator("rus");
    CHECK(russian_translator.format("{player} finished", {{"player", "Eve"}}) == "Eve — финишировал(а)");
}

void exit_and_local_infection_survive_a_full_roster_burst() {
    const auto state = [](unsigned revision, bool exit_closed) {
        Json players = Json::object();
        for (PlayerId id = 1; id <= max_players; ++id) {
            const bool infected = exit_closed || id == max_players;
            auto& member = players[std::to_string(id)];
            member = {{"nickname", "Player " + std::to_string(id)}, {"state", "running"},
                      {"role", infected ? "infected" : "runner"}};
            if (exit_closed && id != max_players) member["infected_by"] = std::to_string(max_players);
        }
        Json wire = {{"mode", "infection"}, {"phase", "running"}, {"round", 1},
                     {"revision", revision}, {"players", std::move(players)}};
        if (exit_closed) wire["exit_closed_at"] = 20.;
        return round_fixture(std::move(wire));
    };
    const auto before = state(1, false);
    const auto after = state(2, true);
    CHECK(!before.infection->exit_closed_at && after.infection->exit_closed_at == 20.);
    CHECK(after.participant(1)->infected_by == max_players);
    RoundNotifications feed;
    feed.observe(before, after, 1, 20., translator("rus"));
    const auto layout = feed.compose(20., width, height);
    CHECK(layout.labels.size() == 5);
    CHECK(layout.labels.front().text == "Выход закрыт");
    CHECK(layout.rectangles.size() == 10);
    CHECK((layout.rectangles[1].color == HudColor{1.f, .86f, .22f, 1.f}));
    for (std::size_t stripe = 3; stripe < layout.rectangles.size(); stripe += 2) {
        CHECK((layout.rectangles[stripe].color == HudColor{1.f, .20f, .20f, 1.f}));
    }
    CHECK(details_label(layout, "Вы заражены").color[3] == 1.f);
    CHECK(details_label(layout, "Player 7 — заражён(а)").color[3] == 1.f);
    auto finished = after;
    finished.revision++;
    finished.players[max_players].life = Life::finished;
    feed.observe(after, finished, 1, 20.25, translator("rus"));
    const auto& refreshed = feed.compose(20.25, width, height);
    CHECK(refreshed.labels.size() == 5);
    CHECK(refreshed.labels.front().text == "Player 8 — финишировал(а)");
    CHECK(details_label(refreshed, "Выход закрыт").color[3] == 1.f);
    RoundNotifications reconnect;
    reconnect.observe(after, after, 1, 20., translator("rus"));
    CHECK(reconnect.compose(20., width, height).labels.empty());
}

void last_map_notice_fires_once_at_the_server_deadline() {
    const auto state = round_fixture({{"mode", "infection"}, {"phase", "running"}, {"round", 2},
        {"expires_at", 20.}, {"players", {{"1", {{"role", "runner"}, {"state", "running"}}}}},
        {"match", {{"mode", "infection"}, {"phase", "playing"}}}});
    CHECK(state.infection->expires_at == 20.);

    RoundNotifications notifications;
    const auto english = translator("eng");
    auto no_deadline = state;
    no_deadline.infection->expires_at.reset();
    notifications.announce_last_map(no_deadline, 1, 21., 101., english);
    auto loading = state;
    loading.match->phase = MatchPhase::loading;
    notifications.announce_last_map(loading, 1, 21., 101., english);
    notifications.announce_last_map(state, 2, 21., 101., english);
    notifications.announce_last_map(state, 1, 19.99, 101., english);
    CHECK(notifications.compose(101., width, height).labels.empty());

    notifications.announce_last_map(state, 1, 20., 102., english);
    notifications.announce_last_map(state, 1, 20.1, 102.1, english);
    const auto& visible = notifications.compose(102.1, width, height);
    CHECK(visible.labels.size() == 1 && visible.labels.front().text == "Last map · reach the exit");
    CHECK(visible.labels.front().color[3] == 1.f);
    CHECK((visible.rectangles[1].color == HudColor{1.f, .86f, .22f, 1.f}));
    CHECK(notifications.compose(107., width, height).labels.front().color[3] < 1.f);
    notifications.announce_last_map(state, 1, 27., 109., english);
    CHECK(notifications.compose(109., width, height).labels.empty());

    auto next = state;
    next.round++;
    next.infection->expires_at = 40.;
    notifications.observe(state, next, 1, 110., english);
    notifications.announce_last_map(next, 1, 40., 110., translator("rus"));
    const auto& russian = notifications.compose(110., width, height);
    CHECK(russian.labels.size() == 1 && russian.labels.front().text == "Последняя карта · достигните выхода");
    auto cancelled = next;
    cancelled.phase = Phase::cancelled;
    notifications.observe(next, cancelled, 1, 111., english);
    CHECK(notifications.compose(111., width, height).labels.empty());
}

void hunter_last_map_notice_uses_the_match_deadline_once_per_map() {
    auto state = round_fixture({{"mode", "hunter"}, {"phase", "running"}, {"round", 2},
        {"players", {{"1", {{"role", "runner"}, {"state", "finished"}}}}},
        {"match", {{"mode", "hunter"}, {"phase", "playing"}, {"ends_at", 20.}}}});
    RoundNotifications notifications;
    const auto english = translator("eng");
    notifications.announce_last_map(state, 1, 19.99, 100., english);
    CHECK(notifications.compose(100., width, height).labels.empty());
    notifications.announce_last_map(state, 1, 20., 101., english);
    notifications.announce_last_map(state, 1, 21., 102., english);
    const auto& visible = notifications.compose(102., width, height);
    CHECK(visible.labels.size() == 1 && visible.labels.front().text == "Last map · reach the exit");
    notifications.announce_last_map(state, 1, 30., 111., english);
    CHECK(notifications.compose(111., width, height).labels.empty());
    auto next = state;
    ++next.round;
    next.phase = Phase::countdown;
    notifications.observe(state, next, 1, 112., english);
    notifications.announce_last_map(next, 1, 31., 112., english);
    CHECK(notifications.compose(112., width, height).labels.empty());
    next.phase = Phase::running;
    notifications.announce_last_map(next, 1, 32., 113., english);
    CHECK(notifications.compose(113., width, height).labels.size() == 1);
    for (const auto mode : {Mode::one_life, Mode::team, Mode::free_roam}) {
        notifications.clear();
        next.mode = mode;
        notifications.announce_last_map(next, 1, 40., 114., english);
        CHECK(notifications.compose(114., width, height).labels.size() == (mode == Mode::free_roam ? 0u : 1u));
    }
    next.mode = Mode::hunter;
    for (const auto deadline : {std::optional<double>{}, std::optional<double>{0.}}) {
        next.match->ends_at = deadline;
        notifications.announce_last_map(next, 1, 40., 114., english);
        CHECK(notifications.compose(114., width, height).labels.empty());
    }
}

void notification_rows_scale_from_the_top_left_and_fade_together() {
    HudNotificationFeed feed;
    feed.push({"Important", HudNotificationSeverity::warning, HudNotificationPriority::important}, 10.);
    feed.push({"Ordinary"}, 10.);
    for (const auto& extent : {std::pair{640.f, 360.f}, {800.f, 600.f}, {1360.f, 768.f}, {3440.f, 1440.f}}) {
        const auto [w, h] = extent;
        const auto scale = hud_scale(w, h);
        const auto layout = feed.compose(11., w, h);
        CHECK(layout.labels.size() == 2 && layout.rectangles.size() == 4);
        CHECK(layout.labels.front().text == "Ordinary");
        CHECK(std::abs(layout.rectangles.front().left / scale - 24.f) < .001f);
        CHECK(std::abs(layout.rectangles.front().top / scale - 28.f) < .001f);
        CHECK(std::abs(layout.labels.front().size / scale - 17.f) < .001f);
        CHECK(layout.labels.front().x + layout.labels.front().width <= layout.rectangles.front().right);
        CHECK(layout.rectangles.back().bottom < h / 2);
    }
    const auto fading = feed.compose(14.125, width, height);
    CHECK(fading.labels.front().color[3] == .5f);
    CHECK(fading.rectangles.front().color[3] == .41f);
    CHECK((fading.rectangles[1].color == HudColor{1.f, 1.f, 1.f, .5f}));
    CHECK(feed.compose(14.5, width, height).labels.size() == 1);
    CHECK(feed.compose(14.5, width, height).labels.front().text == "Important");
    CHECK(feed.compose(14.5, std::numeric_limits<float>::infinity(), height).rectangles.empty());
    CHECK(feed.compose(14.5, width, height).labels.front().text == "Important");
    CHECK(feed.compose(15.5, width, height).labels.empty());
    feed.push({"New round notice"}, 16.);
    CHECK(feed.compose(16., width, height).labels.front().text == "New round notice");
    feed.clear();
    CHECK(feed.compose(16., width, height).labels.empty());
}

}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    std::vector<std::string> problems;
    shipped_locales = vmod::Localization::load_directory(std::filesystem::path(argv[1]) / "locales", problems);
    for (const auto& problem : problems) std::cerr << problem << '\n';
    if (!problems.empty()) return 1;
    return run_tests({shipped_locales_cover_every_english_text, versus_time_breaks_ties_in_tab_and_results, matchmaking_notice_counts_down_from_the_server_time,
                      match_details_keep_scores_on_their_rows_until_reopened,
                      match_details_fit_viewports_and_refresh_localized_metadata,
                      match_route_uses_preset_and_context_instead_of_wire_display_text,
                      hunter_reel_scrolls_two_colored_labels_and_fades, terminal_results_do_not_draw_gameplay_overlays,
                      terminal_matches_suppress_stale_active_and_spectator_hud,
                      between_series_rounds_displays_the_next_round_without_a_panel,
                      previous_results_do_not_reappear_during_the_next_countdown,
                      infection_reel_scrolls_and_lands_on_the_assigned_role, infection_reloads_skip_the_reel_and_both_countdowns,
                      infection_leaves_active_role_notifications_to_the_feed,
                      infection_results_are_not_drawn_over_the_game,
                      timer_rounds_keep_the_clock_and_round_number_after_playlist_wrap,
                      infection_clock_stays_at_zero_during_overtime, hunter_rotation_count_is_only_shown_in_details,
                      hunter_loading_does_not_show_a_final_round_before_the_timer_starts,
                      spectator_panel_keeps_the_bottom_clear,
                      spectator_panel_expands_for_long_names_and_bindings_and_clears_on_exit,
                      hud_preserves_proportions_across_resolutions_and_aspect_ratios,
                      invalid_hud_extents_do_not_produce_draw_commands, lobby_results_preserve_all_players_order_and_times,
                      lobby_results_preserve_forfeit_statuses_and_localization,
                      a_surviving_hunter_loses_when_the_runners_win,
                      hunter_cooldown_dial_replaces_the_bar, hunter_dial_fills_and_shimmers_counterclockwise,
                      extreme_valid_viewports_preserve_the_sdk_style_contract,
                      spectator_cycles_by_current_horizontal_position,
                      spectator_labels_follow_language_and_clear_with_the_camera,
                      hud_and_names_require_separate_fresh_holds,
                      spectator_uses_published_controller_and_keyboard_bindings,
                      invalid_published_device_falls_back_to_default_bindings,
                      the_last_survivor_and_the_infected_receive_different_alerts, round_notices_announce_new_outcomes_once,
                      exit_and_local_infection_survive_a_full_roster_burst,
                      last_map_notice_fires_once_at_the_server_deadline,
                      hunter_last_map_notice_uses_the_match_deadline_once_per_map,
                      notification_rows_scale_from_the_top_left_and_fade_together});
}