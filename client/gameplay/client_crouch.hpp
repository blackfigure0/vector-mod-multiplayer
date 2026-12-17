#pragma once

#include "protocol/round_snapshot.hpp"

#include "presentation/motion.hpp"
#include "replication/runner_crouch.hpp"
#include <vmod/sdk.hpp>
#include <vmod/debug_session.hpp>

#include <bitset>

namespace multiplayer {

class ClientCrouch {
public:
    explicit ClientCrouch(const vmod_api& api) : api_(api) {}
    void update(const vmod_scene_frame&, const vmod_scene_actor&, const Json& mesh, MotionCatalog&,
                const RoundSnapshot& mode, PlayerId player, bool running, double now);
    void reset() noexcept;
    bool shape(const vmod_scene_frame&, const vmod_scene_actor&, const Json& mesh, MotionCatalog&,
               double elapsed, float weight, bool restart);
    vmod_status present_authoritative(const vmod_scene_frame&, const vmod_scene_actor&, const Json& mesh,
                                      MotionCatalog&, std::optional<double> elapsed);
    bool protected_pose() const noexcept { return visible_ && (full_protection_ || timing_.low_pose()); }
    bool low_pose() const noexcept { return visible_ && timing_.low_pose(); }
    bool rising() const noexcept { return visible_ && timing_.rising(); }
    bool visible() const noexcept { return visible_; }
    const float* point(uint32_t index) const noexcept { return points_[index]; }

private:
    void clear_pose() noexcept;
    bool blend_pose(const vmod_scene_frame&, const Json& names, const MotionCatalog::CrouchShape&,
                    std::optional<double> support_height, bool matched_stride, float weight);
    void map_unanimated_nodes(const vmod_scene_frame&, const Json& names, const std::bitset<VMOD_SCENE_POINTS>&);
    void trace(const vmod_scene_frame&, const vmod_scene_actor&, const RoundSnapshot&, PlayerId, bool running,
               bool sampled, const vmod_input_sample&, uint32_t routing, uint32_t routed_actions, uint32_t actions,
               std::string_view reason, vmod_status pose_status = VMOD_OK);
    const vmod_api& api_;
    vmod::DebugSession debug_{"crouch"};
    vmod::DebugSession::Json last_trace_;
    uint64_t next_trace_{};
    vmod_status last_pose_status_{VMOD_NOT_FOUND};
    uint64_t last_pose_attempt_{};
    std::string last_block_reason_;
    RunnerCrouchTiming timing_;
    uint64_t generation_{};
    uint32_t round_{}, focus_generation_{};
    uint32_t mapped_mesh_{};
    uint32_t previous_actions_{};
    std::string start_animation_;
    int start_direction_{};
    double phase_offset_{};
    bool full_protection_{};
    bool visible_{};
    std::array<uint32_t, VMOD_SCENE_POINTS> nearest_joint_{};
    float points_[VMOD_SCENE_POINTS][3]{};
};

}