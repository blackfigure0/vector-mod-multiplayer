#pragma once

#include "simulation/simulation_content.hpp"
#include "animation/presentation_rig.hpp"
#include "ui/hud/hud_layout.hpp"

#include <vmod/sdk.hpp>
#include <set>
#include <tuple>

namespace multiplayer {

vmod_simulation_actor simulation_actor_state(const SimulationContent&, const simulation::WorldState&, simulation::ActorId);

simulation::SkeletonDefinition simulation_render_skeleton(const SimulationContent&, unsigned body, unsigned layers);
simulation::SkeletonDefinition simulation_render_skeleton(const SimulationContent&, unsigned body, unsigned layers,
    unsigned appearance, std::span<const std::string> names);
std::vector<HudLabel> simulation_messages(const SimulationContent&, const simulation::WorldState&,
    float width, float height, std::string_view language);
struct SimulationElectricity {
    std::uint64_t scope{};
    std::vector<vmod_hunter_effect> effects;
};
std::vector<vmod_hunter_effect> simulation_electricity(const SimulationContent&, const simulation::WorldState& confirmed,
    const simulation::WorldState& presented, bool show_catch);

class SimulationPresentation {
public:
    SimulationPresentation(const vmod_api& api, const SimulationContent& content) : api_(api), content_(content) {}
    void bind(const vmod_scene_frame& frame, const simulation::SimulationWorld& world, unsigned body, unsigned layers,
              unsigned appearance = 0);
    void advance(const simulation::WorldState& world);
    void correct(const simulation::WorldState& world);
    void observe_cosmetics(const simulation::WorldState& world, bool own_world = true);
    vmod_status present(std::uint64_t sequence, const simulation::WorldState& world, float fraction, double seconds,
                        const simulation::WorldState* confirmed = nullptr, bool hide_actors = false);
    vmod_status reset();
    std::uint64_t generation() const { return generation_; }

private:
    struct Model {
        std::uint32_t entity{};
        std::optional<simulation::ActorId> actor;
        std::optional<std::size_t> primitive;
        std::optional<simulation::WorldPrimitive> cosmetic;
        std::set<std::string> cosmetic_moves;
        std::unique_ptr<simulation::PresentationRig> rig;
        std::vector<simulation::NodeId> points;
        std::vector<simulation::Vector3> correction;
        float depth{};
        std::unique_ptr<char[][65]> names;
        std::unique_ptr<float[][3]> current, previous;
    };
    struct Runner {
        uint32_t entity{};
        simulation::Vector3 previous, current, correction;
    };
    struct EffectPlayback {
        uint64_t sequence{}, observed_sequence{};
        double started{};
        bool pending{};
    };
    struct SoundPlayback {
        EffectPlayback playback;
        std::string file;
    };
    using SoundKey = std::tuple<std::optional<simulation::ActorId>, std::optional<simulation::EntityId>, std::string, uint64_t>;
    const vmod_api& api_;
    const SimulationContent& content_;
    const simulation::LevelAssets* level_{};
    std::vector<std::unique_ptr<Model>> models_;
    std::vector<vmod_simulation_pose> poses_;
    std::vector<Runner> runners_;
    std::vector<vmod_simulation_runner_pose> runner_poses_;
    std::vector<vmod_simulation_effect> effects_;
    std::map<simulation::EntityId, EffectPlayback> local_effects_;
    std::map<SoundKey, SoundPlayback> local_sounds_;
    std::set<std::uint32_t> shared_effect_objects_;
    uint64_t effect_sequence_{};
    double effect_time_{};
    std::uint64_t generation_{};
    simulation::ActorId controlled_{};
    float last_fraction_{1};
    simulation::Vector3 camera_previous_, camera_current_, camera_correction_;
    double previous_presentation_{};
    double cosmetic_fraction_{};
    void advance_cosmetics(double elapsed, const simulation::WorldState&);
    uint64_t next_effect_sequence();
    const simulation::SkeletonState& body(const Model&, const simulation::WorldState&) const;
    bool visible(const Model&, const simulation::WorldState&) const;
};

}