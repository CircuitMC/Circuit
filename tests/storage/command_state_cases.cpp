// SPDX-License-Identifier: AGPL-3.0-only
// Checkpoint markers 294 (scheduled functions) and 295 (command tags).
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
using Schedule = circuit::gameplay::FunctionSchedule;
using circuit::gameplay::EntityTags;

storage::Checkpoint world(const char* id, std::string_view rules = portal_rules) {
    storage::Checkpoint c{id, std::string(rules), 7, {}, {}};
    c.state.entity_namespace = circuit::entity::Uuid{41, 2};
    auto& player = c.state.players.emplace_back();
    player.player = {27, 4};
    player.avatar.emplace().pitch = 16.5f;
    auto& level = c.state.level(DimensionId::overworld);
    level.chunks.push_back({{0, 0}, 1, ChunkLevel::unloaded, 34, 34});
    auto& item = level.entities.emplace_back();
    item.id = {1};
    item.uuid = {9, 1};
    item.position = {.25, 10, 1};
    item.item().stack = {items::stone, 1};
    c.state.next_entity_id = 2;
    return c;
}

int marker(const std::vector<std::byte>& bytes, std::size_t at) {
    return std::to_integer<int>(bytes.at(at + 2)) << 8 | std::to_integer<int>(bytes.at(at + 3));
}

void round_trip(const storage::Checkpoint& c) {
    const auto bytes = storage::encode_checkpoint(c);
    const auto loaded = storage::decode_checkpoint(bytes);
    require(loaded && *loaded == c && storage::encode_checkpoint(*loaded) == bytes &&
            circuit::gameplay::digest(loaded->state) == circuit::gameplay::digest(c.state), "exact state and bytes");
}

CIRCUIT_TEST("marker 294 is present exactly while functions are scheduled and keeps their firing order") {
    for (const auto* id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = world(id);
        const auto plain = storage::encode_checkpoint(c);
        const auto digest = circuit::gameplay::digest(c.state);
        require(c.state.schedule.add({500, false, "t:b"}, true) && c.state.schedule.add({20, true, "t:a"}, true) &&
                c.state.schedule.add({500, false, "t:a"}, true) && c.state.schedule.add({500, false, "t:b"}, true), "added");
        const auto& entries = c.state.schedule.entries();
        require(entries.size() == 3 && entries[0].tag && entries[1].id == "t:b" && entries[2].id == "t:a",
                "due time, then request order, one entry per id and time");
        const auto bytes = storage::encode_checkpoint(c);
        require(marker(bytes, 8) == 294 && marker(bytes, 12) == marker(plain, 8), "outermost marker");
        require(circuit::gameplay::digest(c.state) != digest, "the schedule is part of the state");
        round_trip(c);
        c.state.schedule = {};
        require(storage::encode_checkpoint(c) == plain && circuit::gameplay::digest(c.state) == digest, "unchanged without entries");
    }
}

CIRCUIT_TEST("marker 295 stores the tags of players and of kinds without their own list") {
    for (const auto* id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = world(id);
        const auto plain = storage::encode_checkpoint(c);
        const auto tags = EntityTags::make({"zeta", "keep", "alpha"}).value();
        auto& item = c.state.level(DimensionId::overworld).entities.front();
        require(!item.own_tag_slot() && item.set_tags(tags) && item.tags() == tags && item.labels == tags, "item");
        auto bytes = storage::encode_checkpoint(c);
        require(marker(bytes, 8) == 295 && marker(bytes, 12) == marker(plain, 8), "entity tags select the marker");
        round_trip(c);
        c.state.players.front().avatar->labels = tags;
        round_trip(c);
        require(c.state.schedule.add({20, false, "t:a"}, false), "scheduled");
        bytes = storage::encode_checkpoint(c);
        require(marker(bytes, 8) == 295 && marker(bytes, 12) == 294, "marker order");
        round_trip(c);
        c.state.schedule = {};
        require(item.set_tags({}), "cleared");
        require(marker(storage::encode_checkpoint(c), 8) == 295, "player tags alone select it");
        c.state.players.front().avatar->labels = {};
        require(storage::encode_checkpoint(c) == plain, "unchanged without tags");
    }
}

CIRCUIT_TEST("the largest schedule and tag list that commands accept survive a checkpoint") {
    auto c = world("java-1.21.8");
    const auto name = [](int n) {
        auto id = "t:" + std::to_string(n) + "_";
        id.resize(max_operation_name, 'a');
        return id;
    };
    for (int i = 0; i < static_cast<int>(max_scheduled_functions); ++i)
        require(c.state.schedule.add({i % 7, (i & 1) != 0, name(i)}, true), "within the limit");
    require(!c.state.schedule.add({1, false, "t:more"}, true) && !c.state.schedule.add({1, false, "t:more"}, false),
            "one more is refused");
    require(c.state.schedule.add({9, false, name(0)}, false) &&
            c.state.schedule.entries().size() == max_scheduled_functions, "replacing an entry needs no room");
    require(!c.state.schedule.add({1, false, "t:" + std::string(max_operation_name - 1, 'a')}, false), "id length");
    std::vector<std::string> names;
    for (std::size_t i = 0; i < EntityTags::max_count; ++i) names.push_back(std::to_string(i));
    c.state.level(DimensionId::overworld).entities.front().labels = EntityTags::make(names).value();
    names.push_back("more");
    require(!EntityTags::make(names), "tag count");
    c.state.players.front().avatar->labels = EntityTags::make({std::string(EntityTags::max_string, 'a')}).value();
    require(!EntityTags::make({std::string(EntityTags::max_string + 1, 'a')}), "tag length");
    round_trip(c);
}

CIRCUIT_TEST("tags never appear outside the list a kind already has, and older rules accept neither marker") {
    const auto tags = EntityTags::make({"a"}).value();
    for (int value = 0; value < 256; ++value) {
        const auto kind = static_cast<EntityKind>(value);
        std::optional<Entity> made;
        try {
            made.emplace(kind);
        } catch (const std::invalid_argument&) {
            continue;
        }
        auto& e = *made;
        require(e.set_tags(tags) && e.tags() == tags, std::format("kind {} keeps tags", value));
        require(e.labels.values().empty() == e.own_tag_slot(), std::format("kind {} uses one place", value));
    }
    Entity zombie(EntityKind::zombie);
    zombie.labels = tags;
    require(circuit::gameplay::entity_payload_fault(zombie).has_value(), "duplicate place");
    const auto refused = [](const storage::Checkpoint& c) {
        try {
            const auto bytes = storage::encode_checkpoint(c);
            return !storage::decode_checkpoint(bytes);
        } catch (const std::invalid_argument&) {
            return true;
        }
    };
    auto old = world("java-1.21.8", player_rules);
    require(!refused(old), "older rules without the state");
    old.state.players.front().avatar->labels = tags;
    require(refused(old), "tags need the current rules");
    old = world("java-1.21.8", player_rules);
    require(old.state.schedule.add({5, false, "t:a"}, false) && refused(old), "schedules need the current rules");
}
} // namespace
