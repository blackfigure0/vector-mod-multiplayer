#pragma once

#include "hud_layout.hpp"

namespace multiplayer {

enum class HudNotificationPriority { normal, important };
enum class HudNotificationSeverity { information, warning, critical };

struct HudNotification {
    std::string text;
    HudNotificationSeverity severity = HudNotificationSeverity::information;
    HudNotificationPriority priority = HudNotificationPriority::normal;
};

class HudNotificationFeed {
public:
    void clear() noexcept;
    void push(HudNotification notification, double now);
    const HudLayout& compose(double now, float width, float height);

private:
    struct Entry {
        HudNotification notification;
        double expires_at;
    };

    void discard_expired(double now) noexcept;
    void rebuild_layout(float scale, float height);

    std::vector<Entry> entries_;
    HudLayout layout_;
    float layout_width_{}, layout_height_{};
    bool layout_dirty_{};
};

}