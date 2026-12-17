#include "presentation_rig.hpp"

#include <stdexcept>

namespace multiplayer::simulation {

PresentationRig::PresentationRig(const SkeletonDefinition& body, SkeletonDefinition render, const SkeletonState& state)
    : body_(body), definition_(std::move(render)) {
    definition_.validate();
    for (NodeId source = 0; source < body_.nodes.size(); ++source) binding_.emplace_back(source, definition_.require(body_.nodes[source].name));
    reset(state);
}

void PresentationRig::replace_body(const SkeletonState& body) {
    validate_skeleton(body_, body);
    for (const auto [source, target] : binding_) state_.nodes[target] = body.nodes[source];
    update_macro_nodes(definition_, state_);
}

void PresentationRig::capture() {
    current_.clear(); current_.reserve(state_.nodes.size());
    for (const auto& node : state_.nodes) current_.push_back(node.current);
}

void PresentationRig::reset(const SkeletonState& body) {
    validate_skeleton(body_, body);
    state_ = create_skeleton(definition_);
    position_skeleton(definition_, state_, body.nodes[body_.require("NPivot")].current);
    replace_body(body); capture(); previous_ = current_;
}

void PresentationRig::advance(const SkeletonState& body) {
    previous_ = current_;
    step_node_physics(definition_, state_);
    replace_body(body); capture();
}

void PresentationRig::correct(const SkeletonState& body) {
    validate_skeleton(body_, body);
    const auto displacement = body.nodes[body_.require("NPivot")].current - state_.nodes[definition_.require("NPivot")].current;
    if (length(displacement) > 40.f) {
        for (auto& node : state_.nodes) { node.current = node.current + displacement; node.previous = node.previous + displacement; }
    }
    replace_body(body); capture();
}

AnimationFrame PresentationRig::sample(float fraction) const {
    if (!std::isfinite(fraction) || fraction < 0 || fraction > 1) throw std::invalid_argument("Invalid rig presentation fraction");
    AnimationFrame output(current_.size());
    for (std::size_t node = 0; node < output.size(); ++node) output[node] = previous_[node] * (1.f - fraction) + current_[node] * fraction;
    return output;
}

}