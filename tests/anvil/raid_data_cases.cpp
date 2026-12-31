// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "saved_world.hpp"
#include "../../src/server/anvil_raids.hpp"

namespace {
using namespace circuit;
using test::require;
using protocol::nbt::Tag;

CIRCUIT_TEST("the official pre-wave raids keep their countdown and status across both saved layouts") {
    using namespace server::anvil;
    using protocol::nbt::canonical;
    for (std::string_view world : {"1.21.4", "1.21.8", "1.21.4-opened-by-1.21.8"}) {
        const bool modern = world != "1.21.4";
        const bool reopened = world == "1.21.4-opened-by-1.21.8";
        const auto root = test::saved_world::load(test::saved_world::directory(world) / "data/raids.dat");
        const auto& data = *root.find("data");
        const auto level = raid_data::read(data, modern);
        require(level && level->last_id == 2 && level->clock == (reopened ? 2208 : 2207) &&
                level->events.size() == 1, world);
        const auto& r = level->events.front();
        require(r.id == 2 && r.center == contracts::BlockPos{9, -60, 76} && r.omen == 1 && r.waves == 5 &&
                !r.started && !r.groups && r.ticks + r.cooldown == 300 &&
                r.cooldown == (reopened ? 194 : modern ? 197 : 195), "first wave pending");
        require(r.active == !reopened && r.status == (reopened ? gameplay::RaidStatus::stopped :
                                                     gameplay::RaidStatus::ongoing), "the stopped raid is still on disk");
        require(canonical(raid_data::write(*level, modern)) == canonical(data), world);
    }
}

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
