#pragma once

#include "round_hud.hpp"

#include <span>

namespace multiplayer {

struct MatchDetailsPlayer {
    PlayerId id;
    std::string_view nickname;
};

struct MatchDetailsView {
    float width, height;
    double server_now;
    PlayerId local_player;
    unsigned population, ping_ms;
    std::span<const MatchDetailsPlayer> roster;
};

class MatchDetailsHud {
public:
    void close() noexcept;
    const HudLayout& compose(const RoundSnapshot& round, const MatchDetailsView& view,
                             const vmod::Translator& translator);

private:
    void update_order(const MatchSnapshot& match);

    HudLayout layout_;
    std::string match_id_;
    std::vector<PlayerId> player_order_;
    std::string language_, mode_text_, population_text_, ping_text_, round_text_, clock_text_;
    Mode mode_{Mode::free_roam};
    std::optional<std::pair<unsigned, unsigned>> round_number_;
    std::optional<std::pair<int, bool>> clock_;
    unsigned population_{}, ping_ms_{};
};

}