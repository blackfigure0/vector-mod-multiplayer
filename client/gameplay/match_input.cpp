#include "match_input.hpp"

#include <algorithm>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <vmod/binding_label.hpp>

namespace multiplayer {
namespace {

constexpr vmod_input_binding key(uint32_t code) noexcept { return {VMOD_BINDING_KEYBOARD, code}; }
constexpr std::array<vmod_action_binding, static_cast<size_t>(MatchAction::count)> defaults{{
    {key(VK_TAB), {}}, {key(VK_LSHIFT), {}}, {key('V'), {}}, {key(VK_LEFT), key('A')},
    {key(VK_RIGHT), key('D')}, {key(VK_UP), key('W')}, {key(VK_DOWN), key('S')}
}};

bool same_binding(vmod_input_binding first, vmod_input_binding second) noexcept {
    return first.device == second.device && first.code == second.code;
}

void request_binding(vmod_input_request& request, vmod_input_binding binding) noexcept {
    if (!binding.code) return;
    if (binding.device == VMOD_BINDING_KEYBOARD) request.keyboard[binding.code / 32] |= 1u << (binding.code % 32);
    else request.controllers |= 1u << (binding.device - 1);
}

bool is_down(const vmod_input_sample& input, vmod_input_binding binding) noexcept {
    if (!binding.code) return false;
    if (binding.device == VMOD_BINDING_KEYBOARD) {
        return input.keyboard[binding.code / 32] & (1u << (binding.code % 32));
    }
    return input.controllers[binding.device - 1] & binding.code;
}

}

MatchButtons MatchInput::sample(const vmod_api& api, uint64_t generation, bool in_game) noexcept {
    if (!in_game || !vmod::supports(&api, VMOD_CAP_INPUT) || !api.sample_input) {
        reset();
        return {};
    }
    auto bindings = defaults;
    if (vmod::supports(&api, VMOD_CAP_INPUT_BINDINGS) && api.read_input_bindings) {
        if (api.read_input_bindings(api.context, vmod::view("vector.controls"), bindings.data(),
                                    static_cast<uint32_t>(bindings.size())) != VMOD_OK
            || !std::ranges::all_of(bindings, [](const auto& binding) {
                return vmod::valid_binding(binding.primary) && vmod::valid_binding(binding.alternate);
            })) bindings = defaults;
    }
    const bool changed = !std::ranges::equal(bindings_, bindings, [](const auto& first, const auto& second) {
        return same_binding(first.primary, second.primary) && same_binding(first.alternate, second.alternate);
    });
    if (changed) {
        bindings_ = bindings;
        ++binding_revision_;
    }
    vmod_input_request request{};
    request_binding(request, key(VK_F9));
    for (const auto& binding : bindings_) {
        request_binding(request, binding.primary);
        request_binding(request, binding.alternate);
    }
    vmod_input_sample input{};
    if (api.sample_input(api.context, &request, &input) != VMOD_OK || !input.focused) {
        usable_ = false;
        return {};
    }
    const bool toggle = is_down(input, key(VK_F9));
    if (generation_ != generation) hidden_ = false;
    if (usable_ && generation_ == generation && focus_generation_ == input.focus_generation && toggle && !toggle_held_)
        hidden_ = !hidden_;
    toggle_held_ = toggle;
    uint32_t held = 0;
    for (size_t index = 0; index < bindings_.size(); ++index) {
        if (is_down(input, bindings_[index].primary) || is_down(input, bindings_[index].alternate)) held |= 1u << index;
    }
    if (!usable_ || changed || generation_ != generation || focus_generation_ != input.focus_generation) blocked_ = held;
    blocked_ &= held;
    generation_ = generation;
    focus_generation_ = input.focus_generation;
    usable_ = true;
    return {held & ~blocked_, true};
}

MatchInput::CaptionContext MatchInput::caption_context() const noexcept {
    return {binding_revision_, reinterpret_cast<std::uintptr_t>(GetKeyboardLayout(0))};
}

std::string MatchInput::caption(MatchAction action, const vmod::Translator& translator) const {
    const auto index = static_cast<size_t>(action);
    const auto [primary, alternate] = bindings_[index];
    if (!primary.code && !alternate.code) return translator.text("Unassigned");
    auto name = vmod::binding_label(primary.code ? primary : alternate, translator);
    if (primary.code && alternate.code) name += " / " + vmod::binding_label(alternate, translator);
    return name;
}

}