#pragma once

#include "protocol/round_snapshot.hpp"
#include "test.hpp"

inline multiplayer::Json round_wire_fixture(multiplayer::Json value) {
    if (!value.contains("revision")) value["revision"] = 1;
    if (!value.contains("level")) value["level"] = "downtown_story_01.xml|player";
    if (!value.contains("start_at")) value["start_at"] = 10.;
    if (!value.contains("players")) value["players"] = multiplayer::Json::object();
    return value;
}

inline multiplayer::RoundSnapshot round_fixture(multiplayer::Json value) {
    const auto snapshot = multiplayer::decode_round_snapshot(round_wire_fixture(std::move(value)));
    CHECK(snapshot);
    return *snapshot;
}

inline multiplayer::MatchSnapshot match_fixture(const multiplayer::Json& value) {
    const auto snapshot = multiplayer::decode_match_snapshot(value);
    CHECK(snapshot);
    return *snapshot;
}