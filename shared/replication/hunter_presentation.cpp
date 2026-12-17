#include "hunter_presentation.hpp"

#include <algorithm>
#include <cmath>

namespace multiplayer {
bool HunterPresentation::available(const RoundSnapshot& mode) noexcept {
    return mode.hunter && mode.hunter->hand_charge.has_value();
}

void HunterPresentation::reset() noexcept {
    session_.clear();
    round_ = 0;
    revision_ = 0;
    active_count_ = 0;
    observed_ = {};
    next_observed_ = 0;
    baseline_ = false;
}

std::span<const HunterVisualEvent> HunterPresentation::frame(const RoundSnapshot& mode, double now) {
    if (!available(mode) || !std::isfinite(now) || !mode.round || !mode.session) return {};
    const auto& session_name = *mode.session;
    const auto round = mode.round;
    const auto revision = mode.revision;
    const bool new_scope = session_name != session_ || round_ != round;
    if (!new_scope && revision <= revision_ && baseline_) {
        std::size_t count = 0;
        for (const auto& event : std::span(active_).first(active_count_)) {
            const auto age = std::max(0., now - event.age);
            if (age <= 86400 && (event.charge || age < .96)) {
                events_[count] = event;
                events_[count].age = age;
                events_[count++].sound = false;
            }
        }
        return std::span(events_).first(count);
    }
    if (new_scope) {
        reset();
        if (scope_ == UINT64_MAX) return {};
        ++scope_;
        session_ = session_name;
        round_ = round;
    }
    revision_ = revision;
    active_count_ = 0;
    if (!active(mode.phase)) {
        baseline_ = true;
        return {};
    }
    std::size_t count = 0;
    const auto append = [&](PlayerId actor, std::uint32_t serial, bool charge, double stamp, bool impact = false) {
        if (!actor || !serial || !std::isfinite(stamp) || stamp < 0 || stamp > now + .025 || count == events_.size()) return;
        const auto age = std::max(0., now - stamp);
        if (age > 86400 || (!charge && age >= .96)) return;
        auto observed = std::ranges::find_if(observed_, [&](const auto& event) {
            return event.actor == actor && event.charge == charge;
        });
        const auto known = observed != observed_.end() && observed->impact == impact && observed->serial >= serial;
        if (!known) {
            if (observed == observed_.end()) {
                observed = observed_.begin() + next_observed_++ % observed_.size();
                *observed = {};
            }
            if (observed->presentation_serial == UINT32_MAX) return;
            *observed = {actor, serial, charge, impact, observed->presentation_serial + 1};
        }
        const auto presentation_serial = charge ? serial : observed->presentation_serial;
        events_[count] = {actor, presentation_serial, charge, baseline_ && !known && age <= .25, age};
        active_[count] = {actor, presentation_serial, charge, false, stamp};
        ++count;
    };
    const auto hunter = mode.hunter->hunter;
    const auto& hand = *mode.hunter->hand_charge;
    if (mode.phase == Phase::running && hunter) {
        const auto* source = mode.participant(hunter);
        const auto* recipient = mode.participant(hand.target);
        const bool proximity = hand.target && hand.target != hunter && recipient && recipient->life == Life::running;
        if ((hand.shooting || proximity) && source && source->life == Life::running)
            append(hunter, hand.serial, true, hand.started_at);
    }
    for (const auto& [actor, member] : mode.players) {
        if (actor == hunter) continue;
        if (member.life == Life::caught) {
            if (member.caught_at) append(actor, round_, false, *member.caught_at);
        } else if (mode.hunter->abilities && (member.life == Life::running || member.life == Life::dead
            || member.life == Life::finished || member.life == Life::survived)) {
            const auto* hit = mode.hunter->abilities->hit(actor);
            if (hit && hit->stamp) append(actor, hit->serial, false, *hit->stamp, true);
        }
    }
    baseline_ = true;
    active_count_ = count;
    return std::span(events_).first(count);
}

}