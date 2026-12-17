#include "gameplay/hunter.hpp"
#include "../test.hpp"

#include <cmath>
#include <fstream>

using namespace multiplayer;

namespace {

constexpr std::string_view level = "downtown_story_02.xml|player";
Json ramp_geometry;

struct ShotResult {
    double stop{};
    Json hits;
};

ShotResult shoot(const Json& geometry, Point origin, Point target, int direction = 1, double step = .025) {
    Round round;
    const std::array players{Member{2, "Hunter", std::string(level), true, true},
                             Member{3, "Runner", std::string(level), true, true}};
    CHECK(round.start(Mode::hunter, std::string(level), players, 0, 2));
    constexpr std::array participants{PlayerId{2}, PlayerId{3}};
    for (const auto player : participants) CHECK(round.event(player, 1, Event::prepared, 1.));
    round.tick(2.);
    for (const auto player : participants) CHECK(round.event(player, 1, Event::released, 3.5));
    Hunt hunt;
    hunt.set_geometry(geometry, Json::array());
    const auto sample = [&](PlayerId player, Point position, double stamp) {
        HunterSample data;
        data.session = "test";
        data.round = data.epoch = 1;
        data.pose = {static_cast<std::uint32_t>(stamp * 10000), stamp, position, 1};
        data.combat = CombatFrame{"RunForward", true, direction, position,
            {position[0] - 20., position[1] - 70., position[0] + 20., position[1] + 70.}, position};
        CHECK(hunt.receive(round, player, 1, "test", data, stamp));
    };
    sample(2, origin, 3.6);
    CHECK(hunt.action(round.state(), 2, {{"kind", "shoot"}, {"occurred_at", 3.6}}, 3.6));
    sample(2, origin, 4.1);
    sample(3, target, 4.1);
    CHECK(hunt.action(round.state(), 2,
        {{"kind", "shot_fire"}, {"occurred_at", 4.1}, {"elapsed", 1}}, 4.1));
    const double stop = hunt.snapshot()["abilities"]["shots"][0]["end"];
    for (unsigned index = 1; index <= static_cast<unsigned>(1.4 / step); ++index) {
        const auto now = 4.1 + step * index;
        sample(2, origin, now);
        sample(3, target, now);
        hunt.tick(round, now);
    }
    return {stop, hunt.snapshot()["abilities"]["hits"]};
}

void triangular_roofs_block_shots_in_both_directions() {
    CHECK(ramp_geometry.at(level).size() == 5);
    auto rectangles_only = ramp_geometry;
    std::erase_if(rectangles_only[std::string(level)].get_ref<Json::array_t&>(),
        [](const Json& shape) { return shape.is_object(); });
    CHECK(shoot(rectangles_only, {0., -200.}, {2400., -200.}).hits.at("3") == 1);
    for (const auto step : {.025, .1}) {
        const auto forward = shoot(ramp_geometry, {0., -200.}, {2400., -200.}, 1, step);
        const auto expected_x = 710. - 16. * std::sqrt(5.);
        CHECK(std::abs(forward.stop - (4.1 + expected_x / 1800.)) < 1e-10);
        CHECK(forward.hits.empty());
        const auto backward = shoot(ramp_geometry, {2400., -200.}, {0., -200.}, -1, step);
        const auto expected_reverse_x = 1850. + 16. * std::sqrt(5.);
        CHECK(std::abs(backward.stop - (4.1 + (2400. - expected_reverse_x) / 1800.)) < 1e-10);
        CHECK(backward.hits.empty());
        const auto second = shoot(ramp_geometry, {2250., -200.}, {4600., -200.}, 1, step);
        CHECK(std::abs(second.stop - (4.1 + (2930. - 16. * std::sqrt(5.) - 2250.) / 1800.)) < 1e-10);
        CHECK(second.hits.empty());
    }
}

void open_air_and_empty_slope_corners_allow_normal_hits() {
    for (const auto [origin, target] : {
            std::pair{Point{0., -530.}, Point{1200., -530.}},
            std::pair{Point{240., -400.}, Point{360., -400.}},
            std::pair{Point{0., -200.}, Point{500., -200.}}}) {
        const auto result = shoot(ramp_geometry, origin, target);
        CHECK(result.hits.at("3") == 1);
    }
}

void roof_apex_grazing_and_muzzle_inside_stop_at_the_authoritative_boundary() {
    const auto tangent = shoot(ramp_geometry, {0., -501.}, {2000., -501.});
    CHECK(tangent.hits.empty());
    CHECK(std::abs(tangent.stop - (4.1 + 1280. / 1800.)) < 1e-9);
    const auto clear = shoot(ramp_geometry, {0., -501.01}, {2000., -501.01});
    CHECK(clear.hits.at("3") == 1);
    const auto inside = shoot(ramp_geometry, {1200., -200.}, {2400., -200.});
    CHECK(inside.stop == 4.1 && inside.hits.empty());
}

void thin_walls_cannot_be_tunneled_and_legacy_rectangles_remain_supported() {
    const Json rectangle{{std::string(level), Json::array({Json::array({90., -50., 91., 50.})})}};
    const auto old_shape = shoot(rectangle, {0., 0.}, {180., 0.}, 1, .1);
    CHECK(old_shape.hits.empty());
    CHECK(std::abs(old_shape.stop - (4.1 + 74. / 1800.)) < 1e-10);
    const Json polygon{{std::string(level), Json::array({
        {{"vertices", {{90., -50.}, {91., -50.}, {91., 50.}, {90., 50.}}}}})}};
    const auto new_shape = shoot(polygon, {0., 0.}, {180., 0.}, 1, .1);
    CHECK(new_shape.hits.empty() && new_shape.stop == old_shape.stop);
    const auto missing = shoot(Json::object(), {0., 0.}, {180., 0.});
    CHECK(missing.stop == 4.1 && missing.hits.empty());
}

void malformed_polygon_resources_are_rejected() {
    Hunt hunt;
    hunt.set_geometry(ramp_geometry, Json::array());
    for (const auto& vertices : {
            Json{{0., 0.}, {1., 0.}},
            Json{{0., 0.}, {0., 1.}, {1., 1.}, {1., 0.}},
            Json{{0., 0.}, {1., 0.}, {1., 0.}, {0., 1.}},
            Json{{0., 0.}, {2., 0.}, {1., .5}, {2., 2.}, {0., 2.}},
            Json{{0., 0.}, {1e8, 0.}, {0., 1.}},
            Json{{0., 0.}, {1., "bad"}, {0., 1.}}}) {
        bool rejected = false;
        try {
            hunt.set_geometry({{std::string(level), Json::array({{{"vertices", vertices}}})}}, Json::array());
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        CHECK(rejected);
    }
}

}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    std::ifstream input(argv[1]);
    if (!input || !(input >> ramp_geometry)) return 2;
    return run_tests({triangular_roofs_block_shots_in_both_directions,
        open_air_and_empty_slope_corners_allow_normal_hits,
        roof_apex_grazing_and_muzzle_inside_stop_at_the_authoritative_boundary,
        thin_walls_cannot_be_tunneled_and_legacy_rectangles_remain_supported,
        malformed_polygon_resources_are_rejected});
}