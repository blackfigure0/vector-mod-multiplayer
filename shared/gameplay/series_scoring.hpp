#pragma once

#include "protocol/protocol.hpp"

#include <map>
#include <memory>

namespace multiplayer {

enum class ScoreKind { cube, trick };
inline constexpr std::size_t max_score_awards = 8;
inline constexpr unsigned collectible_points = 100;

struct ScoreAward {
    ScoreKind kind;
    std::uint32_t tick;
    Point position;
    Point site;
    std::string_view item;
    std::string_view animation;
};

struct ScoreCounts {
    unsigned cubes{}, tricks{};

    unsigned points() const noexcept { return collectible_points * (cubes + tricks); }
    unsigned completion_bonus(ScoreCounts total) const noexcept {
        return (total.cubes || total.tricks) && cubes == total.cubes && tricks == total.tricks ? 1000u : 0u;
    }
};

struct ScoreTrack {
    struct Cube { double x, y, radius; };
    struct Trick {
        double x, y, width, height;
        std::string item, animations;
    };

    Point spawn;
    std::vector<Cube> cubes;
    std::vector<Trick> tricks;
};

using ScoreCatalog = std::map<std::string, ScoreTrack, std::less<>>;
std::shared_ptr<const ScoreCatalog> read_score_catalog(const Json& document);

class SeriesScoring {
public:
    void set_sites(std::shared_ptr<const ScoreCatalog> sites) {
        players_.clear();
        sites_ = std::move(sites);
    }
    void reset(std::size_t level);
    ScoreCounts totals() const;
    ScoreCounts observe(PlayerId player, double released_at, double stamp, std::uint32_t tick, Point position,
                        std::span<const ScoreAward> awards, std::string_view animation = {});

private:
    struct PendingTrick {
        std::size_t site;
        std::uint32_t tick;
    };

    struct Progress {
        double stamp{};
        std::uint32_t tick{};
        Point position{};
        std::vector<bool> cubes;
        std::vector<bool> tricks;
        std::vector<PendingTrick> pending_tricks;
    };

    std::shared_ptr<const ScoreCatalog> sites_;
    std::size_t level_{};
    std::map<PlayerId, Progress> players_;
};

}