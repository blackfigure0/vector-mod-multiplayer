#include "spectator.hpp"

#include <algorithm>
#include <cmath>

namespace multiplayer {
namespace {

constexpr auto camera = mask(MatchAction::camera);
constexpr auto left = mask(MatchAction::left);
constexpr auto right = mask(MatchAction::right);
constexpr auto up = mask(MatchAction::up);
constexpr auto down = mask(MatchAction::down);

}

void Spectator::reset() noexcept {
    if (active_) api_.set_scene_camera(api_.context, 0, nullptr);
    active_ = free_ = focused_ = false;
    blocked_ = keys_ = target_ = 0;
    last_time_ = 0.;
}

void Spectator::tick(const vmod_scene_frame& frame, const vmod_scene_actor& actor,
                     std::span<std::pair<PlayerId, Point>> players, bool eligible, MatchButtons buttons, double now) {
    if (!eligible) {
        reset();
        return;
    }
    const auto pressed = buttons.held & (camera | left | right | up | down);
    if (!buttons.usable || !focused_) blocked_ |= pressed;
    blocked_ &= pressed;
    focused_ = buttons.usable;
    const auto usable = buttons.usable ? pressed & ~blocked_ : 0u;
    const auto edges = usable & ~std::exchange(keys_, usable);
    if (edges & camera) {
        free_ = !free_;
        blocked_ |= pressed;
    }
    const auto dt = active_ ? std::clamp(now - last_time_, 0., .1) : 0.;
    last_time_ = now;
    if (!active_) std::ranges::copy(actor.camera, position_.begin());
    if (free_) {
        const double dx = static_cast<int>((usable & right) != 0) - static_cast<int>((usable & left) != 0);
        const double dy = static_cast<int>((usable & down) != 0) - static_cast<int>((usable & up) != 0);
        const auto length = std::hypot(dx, dy);
        if (length && !(edges & camera)) {
            position_[0] += dx / length * 1000. * dt;
            position_[1] += dy / length * 1000. * dt;
        }
    } else if (!players.empty()) {
        std::ranges::sort(players, {}, [](const auto& player) {
            return std::pair{player.second[0], player.first};
        });
        auto selected = std::ranges::find_if(players, [this](const auto& player) { return player.first == target_; });
        if (selected == players.end()) selected = players.begin();
        else if (edges & right) {
            if (++selected == players.end()) selected = players.begin();
        } else if (edges & left) {
            if (selected == players.begin()) selected = players.end();
            --selected;
        }
        target_ = selected->first;
        const auto amount = dt != 0 ? 1. - std::exp(-dt / .1) : 1.;
        for (unsigned axis = 0; axis < 2; ++axis) {
            position_[axis] = std::lerp(position_[axis], selected->second[axis], amount);
        }
    } else {
        target_ = 0;
    }
    const auto status = api_.set_scene_camera(api_.context, frame.generation, position_.data());
    if (status == VMOD_OK) active_ = true;
    else reset();
}

const SpectatorHudText& Spectator::hud_text(std::string_view nickname, const vmod::Translator& translator,
                                           const MatchInput& input, bool details) {
    static const SpectatorHudText hidden;
    if (!active_) return hidden;
    if (free_) nickname = {};
    details = details && (free_ || !nickname.empty());
    const auto bindings = input.caption_context();
    if (!hud_.text.title.empty() && hud_.nickname == nickname && hud_.language == translator.language()
        && hud_.free_camera == free_ && hud_.details == details && hud_.bindings == bindings) {
        return hud_.text;
    }

    SpectatorHudText text;
    text.title = free_ ? translator.text("Free camera")
        : nickname.empty() ? translator.text("Waiting for players")
        : translator.format("Watching: {player}", {{"player", nickname}});
    const auto camera_keys = input.caption(MatchAction::camera, translator);
    text.camera_hint = translator.format(free_ ? "{keys} — follow player" : "{keys} — free camera", {{"keys", camera_keys}});
    if (details) {
        const auto horizontal = input.caption(MatchAction::left, translator) + " / " + input.caption(MatchAction::right, translator);
        text.movement_hints[0] = translator.format(free_ ? "{keys} — pan left or right" : "{keys} — change player",
                                                   {{"keys", horizontal}});
        if (free_) {
            const auto vertical = input.caption(MatchAction::up, translator) + " / " + input.caption(MatchAction::down, translator);
            text.movement_hints[1] = translator.format("{keys} — pan up or down", {{"keys", vertical}});
        }
    }
    hud_ = {std::move(text), std::string(nickname), translator.language(), bindings, free_, details};
    return hud_.text;
}

}