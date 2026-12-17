#pragma once

#include <vmod/localization.hpp>
#include <vmod/sdk.hpp>

#include <array>
#include <cstdint>
#include <string>

namespace multiplayer {

enum class MatchAction { hud, names, camera, left, right, up, down, count };

constexpr uint32_t mask(MatchAction action) noexcept { return 1u << static_cast<unsigned>(action); }

struct MatchButtons {
    uint32_t held{};
    bool usable{};
    bool down(MatchAction action) const noexcept { return (held & mask(action)) != 0; }
};

class MatchInput {
public:
    struct CaptionContext {
        std::uint64_t binding_revision{};
        std::uintptr_t keyboard_layout{};
        bool operator==(const CaptionContext&) const = default;
    };

    MatchButtons sample(const vmod_api&, uint64_t generation, bool in_game) noexcept;
    CaptionContext caption_context() const noexcept;
    std::string caption(MatchAction, const vmod::Translator& translator) const;
    bool hidden() const noexcept { return hidden_; }
    void reset() noexcept { usable_ = false; hidden_ = false; }

private:
    std::array<vmod_action_binding, static_cast<size_t>(MatchAction::count)> bindings_{};
    std::uint64_t binding_revision_{};
    uint64_t generation_{};
    uint32_t focus_generation_{};
    uint32_t blocked_{};
    bool usable_{}, hidden_{}, toggle_held_{};
};

}