#pragma once

#include "hud_notifications.hpp"
#include "protocol/round_snapshot.hpp"

#include <vmod/localization.hpp>

namespace multiplayer {

class RoundNotifications {
public:
    void clear() noexcept;
    void observe(const RoundSnapshot& previous, const RoundSnapshot& current, PlayerId local_player,
                 double now, const vmod::Translator& translator);
    void announce_last_map(const RoundSnapshot& current, PlayerId local_player, double server_now,
                           double now, const vmod::Translator& translator);
    const HudLayout& compose(double now, float width, float height) {
        return feed_.compose(now, width, height);
    }

private:
    HudNotificationFeed feed_;
    bool last_map_announced_{};
    bool last_survivor_announced_{};
};

}