#pragma once

#include "protocol/round_snapshot.hpp"

#include "replication/client_clock.hpp"
#include "gameplay/hunter.hpp"

#include <vmod/sdk.hpp>

namespace multiplayer {

class ClientHunter {
public:
    explicit ClientHunter(const vmod_api& api) : api_(api) {}
    void reset() noexcept;
    std::vector<Json> actions(const vmod_scene_frame&, const vmod_scene_actor&, const RoundSnapshot& mode, PlayerId id,
                              bool running, double now, double server);
    std::optional<std::string> sample(const vmod_scene_frame&, const vmod_scene_actor&, const Json& mesh,
                                      const RoundSnapshot& mode, std::uint32_t epoch, ServerClockOffset offset, double now,
                                      bool crouching = false, bool action_pending = false);
    void aim(Pose&, const Json& mesh, bool window, std::string_view animation, double now) const;
    vmod_status present_aim(const vmod_scene_frame&, const vmod_scene_actor&, const Json& mesh, double now) const;

private:
    void respond(std::vector<Json>&, std::string_view event, double stamp, std::uint32_t serial = 0) const;
    std::vector<Json> collect_actions(const vmod_scene_frame&, const vmod_scene_actor&, const RoundSnapshot& mode,
                                      PlayerId id, bool running, double now, double server);
    double aim_weight(bool window, std::string_view animation, double now) const noexcept;
    void local_aim(std::uint64_t generation, float weight) noexcept;
    std::uint32_t action_edges() noexcept;

    const vmod_api& api_;
    std::uint32_t round_{};
    std::uint32_t serial_{};
    std::uint32_t hit_{};
    std::uint32_t sequence_{};
    std::optional<std::uint32_t> last_contact_;
    std::uint32_t epoch_{};
    std::uint64_t sampled_frame_{};
    bool sampled_crouch_{};
    double next_sample_{};
    double granted_{};
    double lowered_{};
    bool armed_{};
    bool fire_sent_{};
    bool completed_{};
    bool local_aim_active_{};
    uint32_t keys_{};
    std::optional<std::uint32_t> fallback_focus_;
    bool fallback_needs_baseline_{};
};

}