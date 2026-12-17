#pragma once

#include "hud_layout.hpp"
#include "protocol/round_snapshot.hpp"

#include <vmod/localization.hpp>

namespace multiplayer {

struct SpectatorHudText;

struct MatchResultRow {
    std::string player, nickname, status, comment, elapsed;
    unsigned passed{};
    unsigned points{};
    unsigned failures{};
};

struct MatchResults {
    std::string outcome;
    std::vector<MatchResultRow> players;
    bool series{};
};

MatchResults describe_match_results(const MatchSnapshot& match, const vmod::Translator& translator);
std::vector<PlayerId> match_standings_order(const MatchSnapshot& match);
void write_match_player_name(const MatchSnapshot& match, PlayerId id, std::string& destination);

class RoundHud {
public:
    const HudLayout& compose(const RoundSnapshot& state, PlayerId player, double server_now,
                             float width, float height, const SpectatorHudText& spectator, const vmod::Translator& translator);

private:
    HudLayout compose_reference(const RoundSnapshot& state, PlayerId player, double server_now,
                                float width, float height, const vmod::Translator& translator);
    HudLayout layout_;
};
}