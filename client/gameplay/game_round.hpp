#pragma once

#include "protocol/round_snapshot.hpp"

#include <vmod/sdk.hpp>

namespace multiplayer {

class GameRound {
public:
    explicit GameRound(const vmod_api& api) : api_(api),
        apply_indicator_visibility_(vmod::supports(&api, VMOD_CAP_HUNTER_INDICATOR)
            ? api.set_hunter_indicator_hidden : nullptr) {}
    void reset() noexcept;
    bool set_trick_access(bool enabled) noexcept;
    void release_match_presentation() noexcept;
    void load(const Json& request, double now);
    void tick(const vmod_scene_frame&, std::string_view level, const RoundSnapshot& round, PlayerId player,
              double local_now, std::optional<double> server_now);
    std::vector<Json> take_events() { return std::exchange(events_, {}); }
    bool restarting() const noexcept { return restart_ != 0 && !prepared_; }
    bool tutorial_policy_ready() const noexcept { return tutorial_policy_ready_; }
    bool running() const noexcept { return released_ && !reported_; }
    bool scene_held() const noexcept { return (control_flags_ & VMOD_SCENE_HOLD) != 0; }
    bool spectating(double now) const noexcept { return reported_ && !failed_ && now >= present_at_; }
    void external_simulation(bool required, uint64_t ready_generation) noexcept {
        external_required_ = required; external_ready_generation_ = ready_generation;
    }
    uint64_t external_requested_generation() const noexcept { return external_requested_generation_; }

private:
    struct Load {
        std::uint32_t sequence{};
        std::string level;
        double deadline{};
        vmod_token token{};
    };

    void tick_load(const vmod_scene_frame&, std::string_view level, double now);
    void report_load(std::string_view error);
    void tick_round(const vmod_scene_frame&, const RoundPlayer&, double local_now, double server_now);
    void present_catch(const vmod_scene_frame&, std::string_view level, const RoundSnapshot&, PlayerId, double now);
    void tick_presentation(const vmod_scene_frame&, const RoundSnapshot&, double local_now);
    bool tick_match_results(const vmod_scene_frame&, const RoundSnapshot&, PlayerId player, double local_now);
    void event(std::string_view kind, std::optional<double> elapsed = {}, std::optional<double> stamp = {});
    void fail();
    bool control(const vmod_scene_frame&, uint32_t flags) noexcept;
    void update_infection_speed(const vmod_scene_frame&, float bonus);
    void clear_infection_speed() noexcept;

    bool suppress_tutorials(bool enabled) noexcept;
    void set_hunter_indicator_hidden(bool hidden) noexcept;

    const vmod_api& api_;
    const decltype(vmod_api::set_hunter_indicator_hidden) apply_indicator_visibility_;
    std::vector<Json> events_;
    std::optional<Load> loading_;
    std::uint32_t load_sequence_{};
    std::uint32_t round_{};
    vmod_token restart_{};
    double present_at_{};
    double next_release_report_at_{};
    std::uint64_t prepared_generation_{};
    std::uint64_t external_ready_generation_{}, external_requested_generation_{};
    bool external_required_{};
    std::optional<double> catch_retry_until_;
    bool catch_presentation_failed_{};
    std::optional<double> return_to_menu_at_;
    vmod_token return_to_menu_{};
    bool return_failed_{};
    bool returned_to_menu_{};
    bool hunter_{};
    bool infection_{};
    bool hunter_role_{};
    std::uint64_t infected_outfit_generation_{};
    std::uint32_t speed_transition_tick_{};
    float speed_from_ = 1.f;
    float speed_target_ = 1.f;
    float speed_applied_ = 1.f;
    std::uint32_t control_flags_{};
    bool tutorials_suppressed_{};
    bool tricks_available_{};
    bool trick_release_failed_{};
    bool hunter_indicator_hidden_{};
    bool hunter_indicator_request_failed_{};
    bool tutorial_policy_ready_ = true;
    bool tutorial_release_failed_{};
    bool prepared_{};
    bool released_{};
    bool reported_{};
    bool presented_{};
    bool failed_{};
};

}