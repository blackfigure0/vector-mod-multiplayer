#pragma once

#include "animation_clip.hpp"
#include "skeleton.hpp"

namespace multiplayer::simulation {

class PresentationRig {
public:
    PresentationRig(const SkeletonDefinition& body, SkeletonDefinition render, const SkeletonState& state);
    void reset(const SkeletonState& body);
    void advance(const SkeletonState& body);
    void correct(const SkeletonState& body);
    AnimationFrame sample(float fraction) const;
    const SkeletonDefinition& definition() const { return definition_; }
    const AnimationFrame& current() const { return current_; }
    const AnimationFrame& previous() const { return previous_; }

private:
    const SkeletonDefinition& body_;
    SkeletonDefinition definition_;
    SkeletonState state_;
    std::vector<std::pair<NodeId, NodeId>> binding_;
    AnimationFrame previous_, current_;
    void replace_body(const SkeletonState& body);
    void capture();
};

}