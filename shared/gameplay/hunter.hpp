#pragma once

#include "protocol/protocol.hpp"

#include <deque>
#include <map>

namespace multiplayer {

struct CatchRules {
    double distance = 250.;
    double time = static_cast<double>(.35f);
    double height_factor = 2.;
    unsigned frames() const noexcept { return static_cast<unsigned>(time * 60.); }
};

struct ContactFrame {
    std::uint32_t tick{};
    double stamp{};
    Point position{};
    std::uint8_t flags = 128;
};

struct ContactTiming {
    double eligible_after{};
    double minimum_duration{};
    double completed_after{};
    double rear_distance{};
};

struct CombatFrame {
    std::string animation;
    bool run_window{};
    int direction{};
    Point origin{};
    std::array<double, 4> bounds{};
    std::optional<Point> aim_origin;
    Point foot{};
    bool crouching{};
    bool authoritative_crouch{};
};

struct HunterSample {
    std::string session;
    std::uint32_t round{};
    std::uint32_t epoch{};
    ContactFrame pose;
    std::optional<CombatFrame> combat;
    std::optional<CatchRules> rules;
    std::vector<ContactFrame> contacts;
};

struct HunterImpact {
    PlayerId player{};
    std::uint32_t serial{};
    double stamp{};
};

std::optional<HunterSample> read_hunter_sample(std::string_view bytes);
std::optional<std::string> encode_hunter_sample(const HunterSample& sample, std::size_t max_bytes = 4096);
bool hunter_can_shoot(std::string_view animation, bool run_window) noexcept;
bool valid_combat_geometry(const CombatFrame&) noexcept;
bool valid_rules(const CatchRules&) noexcept;

class ContactTracker {
public:
    bool add(PlayerId, std::uint32_t epoch, const ContactFrame&, double now);
    void forget(PlayerId);
    bool caught(PlayerId hunter, PlayerId runner, const CatchRules&, ContactTiming = {});
    std::optional<double> horizontal_position(PlayerId, double now) const noexcept;
    double horizontal_gap(PlayerId, PlayerId, double now) const noexcept;
    void reset_progress() { progress_.clear(); }
    bool in_catch_range(PlayerId hunter, PlayerId runner, const CatchRules&, double now) const noexcept;

private:
    void clear_progress(PlayerId);
    struct Track {
        std::uint32_t epoch{};
        std::deque<ContactFrame> frames;
    };
    struct Progress {
        std::optional<std::uint32_t> cursor;
        std::optional<unsigned> remaining;
        double stamp{};
        double started_at{};
    };
    std::map<PlayerId, Track> tracks_;
    std::map<std::pair<PlayerId, PlayerId>, Progress> progress_;
};

class Hunt {
public:
    void reset();
    void forget_contact(PlayerId player) { contacts_.forget(player); }
    bool receive(Round&, PlayerId, std::uint32_t epoch, std::string_view session,
                 const HunterSample&, double now);
    bool action(const RoundState&, PlayerId, const Json& message, double now);
    void tick(Round&, double now, bool authoritative = false);
    Json snapshot() const;
    bool take_update() noexcept { return std::exchange(updated_, false); }
    void set_geometry(Json walls, Json immunity);
    std::vector<HunterImpact> take_impacts() { return std::exchange(impacts_, {}); }

private:
    struct Sample {
        ContactFrame frame;
        CombatFrame combat;
        double protected_until{};
    };
    struct History {
        std::uint32_t epoch{};
        std::deque<Sample> data;
        double crouch_until{}, crouch_ready{};
        bool crouch_held{};
    };
    struct Projectile {
        std::uint32_t id{};
        double stamp{};
        Point origin{};
        int direction{};
        double end{};
        double cursor{};
        bool hit{};
    };
    struct Hit {
        std::uint32_t shot{};
        double stamp{};
    };
    using Box = std::array<double, 4>;
    struct Wall {
        Box bounds;
        std::vector<Point> vertices;
    };

    bool fire(std::string_view level, const std::deque<Sample>&, double stamp, double now);
    void trace_projectiles(const RoundState& state, double now);
    void update_charge(const RoundState&, double now);
    void advance_ability(const RoundState&, double now);

    CatchRules rules_;
    ContactTracker contacts_;
    std::map<PlayerId, History> combat_;
    std::map<PlayerId, Hit> hits_;
    std::vector<HunterImpact> impacts_;
    std::vector<Projectile> projectiles_;
    std::map<std::string, std::vector<Wall>, std::less<>> geometry_;
    std::vector<std::string> immunity_;
    std::string_view ability_;
    std::uint32_t serial_{};
    double granted_at_{};
    double cooldown_{};
    bool fired_{};
    bool updated_{};
    PlayerId charge_target_{};
    std::uint32_t charge_serial_{};
    double charge_started_{};
    bool charge_shooting_{};
};

}