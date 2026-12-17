#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace multiplayer {

struct MatchPrompt {
    std::string id;
    std::string mode;
    double seconds_left{};
    bool accepted{};
    bool pending{};
};

enum class MatchAnswer { none, accept, decline };

class MatchOfferKeys {
public:
    MatchAnswer update(std::string_view offer, bool focused, bool accept, bool decline, std::uint32_t focus_generation = 0) {
        const unsigned pressed = (accept ? 1u : 0u) | (decline ? 2u : 0u);
        const auto edges = pressed & ~pressed_;
        pressed_ = pressed;
        const bool same_focused_offer = focused_ && focused && focus_generation_ == focus_generation && !offer.empty() && offer == offer_;
        focused_ = focused;
        focus_generation_ = focus_generation;
        if (offer != offer_) offer_ = offer;
        if (!same_focused_offer || pressed == 3u) return MatchAnswer::none;
        if (edges == 1u) return MatchAnswer::accept;
        if (edges == 2u) return MatchAnswer::decline;
        return MatchAnswer::none;
    }

private:
    std::string offer_;
    unsigned pressed_{};
    std::uint32_t focus_generation_{};
    bool focused_{};
};

}