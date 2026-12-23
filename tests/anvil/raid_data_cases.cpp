// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/anvil_raids.hpp"

namespace {
using namespace circuit;
using test::require;
using protocol::nbt::Tag;

CIRCUIT_TEST("raid saved data in both Java releases separates file fields from the living participants") {
    using namespace server::anvil;
    for (auto modern : {false,true}) {
        gameplay::RaidLevel l;
        l.clock = modern ? 2368 : 2457;
        auto& r = l.events.emplace_back();
        r.id = l.last_id = 2;
        r.started = true;
        r.ticks = modern ? 1656 : 1657;
        r.total = modern ? 390.f : 414.f;
        r.groups = r.waves = 5;
        r.cooldown = 0;
        r.omen = 3;
        r.center = {4,-60,1};
        r.heroes.push_back({UINT64_MAX,UINT64_MAX-1});
        auto data = raid_data::write(l, modern);
        const auto& tag = data.find(modern ? "raids" : "Raids")->items().at(0);
        require(tag.find(modern ? "raid_omen_level" : "BadOmenLevel")->integer() == 3 &&
                tag.find(modern ? "total_health" : "TotalHealth")->real() == r.total, "wave five");
        require(modern ? tag.find("center")->array().at(1) == -60 : tag.find("CY")->integer() == -60,
                "version-specific coordinates");
        require(raid_data::read(data, modern) == l && !raid_data::read(data, !modern), "exact version and UUID");
        data.set(modern ? "next_id" : "NextAvailableID", Tag::int_(1));
        require(!raid_data::read(data, modern), "cannot resume with a backwards id counter");
        const auto empty = raid_data::write({}, modern);
        require(raid_data::read(empty, modern)->empty(), "empty dimension");
    }
}
} // namespace
