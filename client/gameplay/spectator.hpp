#pragma once

#include "protocol/protocol.hpp"
#include "match_input.hpp"

#include <vmod/localization.hpp>

namespace multiplayer {

struct SpectatorHudText {
    std::string title;
    std::string camera_hint;
    std::array<std::string, 2> movement_hints{};
};

class Spectator {
public:
    explicit Spectator(const vmod_api& api) : api_(api) {}
    void tick(const vmod_scene_frame&, const vmod_scene_actor&, std::span<std::pair<PlayerId, Point>>,
              bool eligible, MatchButtons buttons, double now);
    void reset() noexcept;
    const SpectatorHudText& hud_text(std::string_view nickname, const vmod::Translator&, const MatchInput&, bool details);
    PlayerId target() const noexcept { return target_; }
    bool active() const noexcept { return active_; }
    Json debug_state() const {
        return {{"active", active_}, {"free_camera", free_}, {"target", target_}, {"position", position_}};
    }

private:
    struct HudCache {
        SpectatorHudText text;
        std::string nickname;
        std::string language;
        MatchInput::CaptionContext bindings;
        bool free_camera{};
        bool details{};
    };

    const vmod_api& api_;
    std::array<double, 3> position_{};
    PlayerId target_{};
    double last_time_{};
    uint32_t keys_{}, blocked_{};
    bool active_{}, free_{}, focused_{};
    HudCache hud_;
};

}