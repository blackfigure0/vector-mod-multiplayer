#include "hud_notifications.hpp"

#include <utility>

namespace multiplayer {
namespace {

constexpr std::size_t visible_limit = 5;
constexpr double standard_seconds = 4.5;
constexpr double important_seconds = 5.5;
constexpr double fade_seconds = .75;

constexpr float margin = 24.f;
constexpr float top_margin = 28.f;
constexpr float row_width = 320.f;
constexpr float row_height = 30.f;
constexpr float row_gap = 5.f;
constexpr float accent_width = 3.f;
constexpr float padding = 12.f;
constexpr float font_size = 17.f;

constexpr HudColor accent_color(HudNotificationSeverity severity) noexcept {
    switch (severity) {
    case HudNotificationSeverity::warning: return {1.f, .86f, .22f, 1.f};
    case HudNotificationSeverity::critical: return {1.f, .20f, .20f, 1.f};
    case HudNotificationSeverity::information: break;
    }
    return {1.f, 1.f, 1.f, 1.f};
}

}

void HudNotificationFeed::clear() noexcept {
    entries_.clear();
    layout_.labels.clear();
    layout_.rectangles.clear();
    layout_dirty_ = true;
}

void HudNotificationFeed::discard_expired(double now) noexcept {
    if (std::erase_if(entries_, [now](const Entry& entry) { return entry.expires_at <= now; })) {
        layout_dirty_ = true;
    }
}

void HudNotificationFeed::push(HudNotification notification, double now) {
    if (notification.text.empty() || !std::isfinite(now)) return;
    discard_expired(now);
    const bool important = notification.priority == HudNotificationPriority::important;
    if (entries_.size() == visible_limit) {
        const auto oldest_normal = std::ranges::find_if(entries_, [](const Entry& entry) {
            return entry.notification.priority == HudNotificationPriority::normal;
        });
        if (oldest_normal == entries_.end() && !important) return;
        entries_.erase(oldest_normal == entries_.end() ? entries_.begin() : oldest_normal);
    }
    entries_.push_back({std::move(notification), now + (important ? important_seconds : standard_seconds)});
    layout_dirty_ = true;
}

const HudLayout& HudNotificationFeed::compose(double now, float width, float height) {
    static const HudLayout empty;
    if (entries_.empty() || !std::isfinite(now)) return empty;
    discard_expired(now);
    if (entries_.empty()) {
        clear();
        return empty;
    }
    if (layout_dirty_ || width != layout_width_ || height != layout_height_) {
        const auto scale = hud_scale(width, height);
        if (!scale) return empty;
        rebuild_layout(scale, height);
        layout_width_ = width;
        layout_height_ = height;
        layout_dirty_ = false;
    }
    for (std::size_t row = 0; row < entries_.size(); ++row) {
        const auto remaining = entries_[entries_.size() - 1 - row].expires_at - now;
        const auto opacity = static_cast<float>(std::min(1., remaining / fade_seconds));
        layout_.labels[row].color[3] = opacity;
        layout_.rectangles[2 * row].color[3] = .82f * opacity;
        layout_.rectangles[2 * row + 1].color[3] = opacity;
    }
    return layout_;
}

void HudNotificationFeed::rebuild_layout(float scale, float height) {
    const auto left = margin * scale;
    const auto right = left + row_width * scale;
    auto top = top_margin * scale;
    layout_.labels.clear();
    layout_.rectangles.clear();
    layout_.labels.reserve(entries_.size());
    layout_.rectangles.reserve(2 * entries_.size());
    for (auto entry = entries_.rbegin(); entry != entries_.rend(); ++entry) {
        const auto bottom = top + row_height * scale;
        layout_.rectangles.push_back({left, top, right, bottom, {.025f, .025f, .025f, .82f}});
        layout_.rectangles.push_back({left, top, left + accent_width * scale, bottom,
            accent_color(entry->notification.severity)});
        layout_.labels.push_back({entry->notification.text, left + padding * scale, height - (top + bottom) / 2,
            std::clamp(font_size * scale, 6.f, 120.f), {1.f, 1.f, 1.f, 1.f}, 0, .5f,
            (row_width - 2 * padding) * scale, std::min(scale, 16.f)});
        top = bottom + row_gap * scale;
    }
}

}