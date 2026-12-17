#pragma once

#include "presentation/simulation_presentation.hpp"
#include "simulation/simulation_replicas.hpp"
#include "match_input.hpp"
#include "replication/replication.hpp"
#include "protocol/round_snapshot.hpp"
#include "network/worker_link.hpp"
#include "client_crouch.hpp"

#include <future>
#include <deque>
#include <vmod/debug_session.hpp>

namespace multiplayer {

class SimulationClient {
public:
    SimulationClient(const vmod_api& api, WorkerLink& link, const std::filesystem::path& directory);
    void context(const RoundSnapshot& round, PlayerId player);
    bool receive(std::string_view packet);
    void prepare(const vmod_scene_frame& frame, std::uint32_t epoch, std::uint64_t requested_generation,
                 double now, std::optional<double> server_now, double rtt);
    void present(const vmod_scene_frame& frame, double now);
    void observe_free_roam(const vmod_scene_frame&, std::string_view level);
    unsigned free_roam_points(std::uint64_t generation) const {
        return generation == roam_generation_ ? roam_points_ : 0;
    }
    std::vector<simulation::Bounds> closing_panels() const;
    void actor_state(vmod_scene_actor& actor) const;
    void stamp_ability(Json& message);
    std::optional<Pose> remote_pose(PlayerId player, const PlayerState& state, double now, MotionCatalog* motion);
    std::optional<double> crouch_elapsed() const;
    std::vector<HudLabel> messages(const vmod_scene_frame&) const;
    SimulationElectricity electricity(bool show_catch) const;
    void remove(PlayerId player);
    void reset();
    std::uint64_t ready_generation() const { return ready_generation_; }
    bool result_started() const noexcept { return result_started_; }
    Json diagnostics() const;

private:
    struct Timing {
        double tick{}, previous_time{}, render_time{};
        float fraction{1};
        bool initialized{};
        unsigned appearance = UINT_MAX;
        std::unique_ptr<simulation::PresentationRig> rig;
        std::vector<simulation::Vector3> correction;
        std::unique_ptr<ClientCrouch> crouch;
        std::uint64_t crouch_started{UINT64_MAX};
        Digest mesh{};
        std::uint32_t mesh_revision{};
    };
    const vmod_api& api_;
    WorkerLink& link_;
    std::future<std::shared_ptr<const SimulationContent>> loading_;
    std::shared_ptr<const SimulationContent> content_;
    std::unique_ptr<SimulationReplicas> replicas_;
    std::unique_ptr<SimulationPresentation> presentation_;
    std::map<std::uint64_t, Timing> timing_;
    std::vector<std::string> inbox_;
    RoundSnapshot round_;
    PlayerId player_{};
    std::uint64_t requested_generation_{}, ready_generation_{}, render_sequence_{};
    std::uint32_t epoch_{}, held_actions_{};
    std::uint64_t roam_generation_{}, roam_frame_{}, roam_tick_{};
    ScoreCounts roam_collected_;
    unsigned roam_points_{};
    std::uint32_t mesh_revision_{}, body_{}, layers_{};
    bool native_paused_{};
    bool preparation_held_{};
    bool native_result_{}, result_started_{};
    std::optional<double> clock_offset_;
    std::deque<std::pair<double, double>> rtt_samples_;
    double rtt_{}, next_begin_{}, deadline_{};
    MatchInput input_;
    vmod::DebugSession debug_{"simulation"};
    double next_debug_sample_{};
    void poll_content();
    void reconcile();
    std::uint32_t input_actions(std::uint64_t generation);
};

}