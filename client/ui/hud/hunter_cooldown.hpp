#pragma once

#include "hud_layout.hpp"
#include "protocol/round_snapshot.hpp"
#include <vmod/abi/scene.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <optional>

namespace multiplayer {

struct HunterCooldown {
    static constexpr unsigned segments = 32;
    static constexpr float radius = 8.f;
    static constexpr float stroke = 2.5f;
    static constexpr unsigned cap_steps = 8;
    static constexpr unsigned max_polygons = segments + 1 + 2 * cap_steps;
    static constexpr unsigned max_vertices = 4 * (segments + 1) + 6 * cap_steps;

    float progress;
    float opacity;
    float wave;

    static std::optional<HunterCooldown> sample(const RoundSnapshot& state, double now) noexcept {
        if (!state.hunter || !state.hunter->abilities || state.phase != Phase::running
            || !state.shows_gameplay_hud() || !state.start_at) return {};
        const auto* hunter = state.participant(state.hunter->hunter);
        if (!hunter || !hunter->connected || hunter->life != Life::running) return {};
        const auto& ability = *state.hunter->abilities;
        const auto duration = ability.shot_cooldown;
        const auto left = ability.shot_ready_at - now;
        const auto elapsed = duration - left;
        constexpr double fade_in = .24, fade_out = .5, period = .9;
        if (ability.shot_ready_at <= 0. || duration <= 0. || !std::isfinite(elapsed)
            || elapsed <= 0. || left <= -fade_out) return {};
        const auto alpha = smooth(elapsed / std::min(fade_in, duration)) * smooth(1. + left / fade_out);
        return HunterCooldown{static_cast<float>(std::min(elapsed / duration, 1.)), alpha,
                              static_cast<float>(std::fmod(elapsed, period) / period)};
    }

    void draw(vmod_draw_point center, float scale, auto&& emit) const {
        const auto point = [&](vmod_draw_point unit, float distance) {
            return vmod_draw_point{center.x + unit.x * distance * scale, center.y + unit.y * distance * scale};
        };
        const auto& circle = unit_circle();
        const auto filled = progress * segments;
        HudColor start_color{}, end_color{};
        vmod_draw_point end = circle.front();
        auto outer = point(circle.front(), radius);
        auto inner = point(circle.front(), radius - stroke);
        for (unsigned i = 0; i < segments; ++i) {
            const auto next_outer = point(circle[i + 1], radius);
            const auto next_inner = point(circle[i + 1], radius - stroke);
            const auto distance = std::abs(wave - (i + .5f) / segments);
            const auto light = smooth(1.f - 2.f * std::min(distance, 1.f - distance));
            const auto bright = opacity * (.50f + .50f * light);
            const auto dim = opacity * (.12f + .10f * light);
            const HudColor full{bright, bright, bright, bright};
            const HudColor track{dim, dim, dim, dim};
            if (i == 0) start_color = full;
            const auto fraction = filled - i;
            if (fraction > 0.f && fraction <= 1.f) {
                end_color = full;
                end = circle[i + 1];
            }
            if (fraction > 0.f && fraction < 1.f) {
                end = {std::lerp(circle[i].x, circle[i + 1].x, fraction),
                       std::lerp(circle[i].y, circle[i + 1].y, fraction)};
                const auto edge_outer = point(end, radius);
                const auto edge_inner = point(end, radius - stroke);
                emit(std::array{inner, outer, edge_outer, edge_inner}, full);
                emit(std::array{edge_inner, edge_outer, next_outer, next_inner}, track);
            } else {
                emit(std::array{inner, outer, next_outer, next_inner}, fraction >= 1.f ? full : track);
            }
            outer = next_outer;
            inner = next_inner;
        }
        if (progress <= 0.f || progress >= 1.f) return;
        const auto half_gap = (1.f - progress) * std::numbers::pi_v<float> * (radius - stroke);
        const auto depth = std::min(stroke * .5f, half_gap) * scale;
        const auto cap = [&](vmod_draw_point radial, float side, HudColor color) {
            const auto middle = point(radial, radius - stroke * .5f);
            auto previous = point(radial, radius);
            for (unsigned i = 1; i <= cap_steps; ++i) {
                const auto unit = circle[i * segments / (2 * cap_steps)];
                auto next = point(radial, radius - stroke * .5f * (1.f - unit.y));
                next.x += side * radial.y * unit.x * depth;
                next.y -= side * radial.x * unit.x * depth;
                if (side > 0.f) emit(std::array{middle, previous, next}, color);
                else emit(std::array{middle, next, previous}, color);
                previous = next;
            }
        };
        cap(circle.front(), -1.f, start_color);
        cap(end, 1.f, end_color);
    }

private:
    static float smooth(double amount) noexcept {
        const auto t = std::clamp(amount, 0., 1.);
        return static_cast<float>(t * t * (3. - 2. * t));
    }

    static const std::array<vmod_draw_point, segments + 1>& unit_circle() {
        static const auto circle = [] {
            std::array<vmod_draw_point, segments + 1> points{};
            for (unsigned i = 0; i < segments; ++i) {
                const auto angle = 2. * std::numbers::pi * i / segments;
                points[i] = {static_cast<float>(-std::sin(angle)), static_cast<float>(std::cos(angle))};
            }
            points.back() = points.front();
            return points;
        }();
        return circle;
    }
};

}