// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../../src/gameplay/boat.hpp"
#include "../../src/gameplay/mount.hpp"
#include "../support/check.hpp"
#include "memory_fs.hpp"
#include <circuit/protocol/components.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/entity/identity.hpp>
#include <circuit/gameplay/entity_clock.hpp>
#include <circuit/storage/world_directory.hpp>
#include <algorithm>

namespace {
using namespace circuit::gameplay;
using namespace circuit::contracts;
using circuit::test::require;
namespace storage = circuit::storage;
namespace wire = circuit::protocol;
namespace nbt = wire::nbt;
using namespace storage::detail;
constexpr auto ow = DimensionId::overworld;
constexpr ChunkKey home{ow, {-1, 0}};
constexpr circuit::entity::Uuid ns{14, 55};

ComponentPatch text(int protocol) {
    const auto& codec = *wire::ComponentCodec::for_protocol(protocol);
    require(codec.type_id("custom_name") == AnimalName::custom_name, "same name field in both item schemas");
    auto node = nbt::Tag::compound();
    auto children = nbt::Tag::list(nbt::TagType::compound);
    auto detail = nbt::Tag::compound();
    detail.set("italic", nbt::Tag::boolean(false));
    detail.set("text", nbt::Tag::string(" 牛"));
    children.push(std::move(detail));
    node.set("bold", nbt::Tag::boolean(true));
    node.set("color", nbt::Tag::string("aqua"));
    node.set("extra", std::move(children));
    node.set("text", nbt::Tag::string("Frost"));
    wire::Writer w;
    nbt::write_network(w, node);
    auto bytes = w.take();
    const auto saved = codec.to_save(AnimalName::custom_name, bytes, {}).value();
    require(saved.type() == (protocol == 769 ? nbt::TagType::string : nbt::TagType::compound) &&
            codec.from_save(AnimalName::custom_name, saved, {}) == bytes, "styled JSON or native text round trip");
    return ComponentPatch::make(protocol, {{AnimalName::custom_name, std::move(bytes)}}, {}, {});
}

storage::Checkpoint snapshot(const char* game, EntityKind kind) {
    storage::Checkpoint c{game, std::string(portal_rules), 41, {}, {}};
    c.state.entity_namespace = ns;
    c.state.time = 39;
    c.state.next_entity_id = 2;
    auto& level = c.state.level(ow);
    level.chunks.push_back({home.pos, 1, ChunkLevel::unloaded, 34, 34});
    auto& e = level.entities.emplace_back(kind);
    e.assign_spawn_id({1});
    e.uuid = {8, 1};
    e.position = {-.25, 64, .5};
    e.last_tick = 34;
    e.seeded = true;
    if (kind == EntityKind::endermite) {
        e.endermite().lifetime = 2376;
    } else {
        e.animal().no_gravity = e.animal().timers.no_ai = true;
        if (kind == EntityKind::chicken) e.animal().timers.egg_lay_time = 6173;
        AnimalTraits profile;
        profile.left_handed = true;
        require(e.set_animal_traits(profile), "a valid marker 119 record");
    }
    return c;
}

CIRCUIT_TEST("animal names with marker 120 preserve formatted text, marker 119 and the exact previous record") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const int protocol = std::string_view(game) == "java-1.21.4" ? 769 : 772;
        const auto name = text(protocol);
        for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::pig, EntityKind::chicken, EntityKind::endermite}) {
            auto c = snapshot(game, kind);
            auto& level = c.state.level(ow);
            auto& actor = level.entities.front();
            const auto plain = storage::encode_checkpoint(c);
            const auto old = encode_column(level, 55);
            require(!saving_format(c).value().animal_names && (kind == EntityKind::endermite ||
                    (plain.at(11) == std::byte{119} && old.at(11) == std::byte{119})), "previous format retained");
            require(actor.set_animal_name({}, true) && storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,
                    "visibility alone round trips");
            require(actor.set_animal_name(name, true, true), "text and persistence can coexist with traits");
            const auto full = storage::encode_checkpoint(c);
            const auto col = encode_column(level, 55);
            require(full.at(11) == std::byte{120} && col.at(11) == std::byte{120} &&
                    storage::decode_checkpoint(full) == c && decode_column(col, home, 55) == level, "both readers agree");
            circuit::test::MemoryFilesystem fs;
            const storage::Path path{"/animal-names"};
            storage::WorldDirectory(fs, path, game, c.rules_id, ns).checkpoint_columns(c).value();
            auto disk = fs.crashed();
            const auto recovered = storage::WorldDirectory(disk, path, game, c.rules_id, ns).recover().value().value();
            require(recovered.notes.empty() && recovered.checkpoint == c, "fresh cold directory retains the display");
            const auto body = wire::Writer{}.varint(protocol).prefixed_bytes(name.added().front().value).take();
            const auto at = std::ranges::search(col, body);
            require(!at.empty() && at.begin() != col.begin() && at.begin()[-1] == std::byte{7}, "compact name flags");
            const auto offset = static_cast<std::size_t>(at.begin() - col.begin());
            for (unsigned flags : {4, 6, 8, 15, 255}) {
                auto broken = col;
                broken[offset - 1] = static_cast<std::byte>(flags);
                require(!decode_column(broken, home, 55), "refuse invalid flag combinations");
            }
            auto invalid = col;
            invalid[offset] = std::byte{0};
            require(!decode_column(invalid, home, 55), "refuse an unknown name protocol");
            auto truncated = col;
            truncated.resize(offset + body.size() - 1);
            require(!decode_column(truncated, home, 55), "refuse incomplete text");
            require(actor.set_animal_name(text(protocol == 769 ? 772 : 769), false) && !saving_format(c),
                    "a valid component from the wrong release cannot be attached");
            require(actor.set_animal_name({}, false) && storage::encode_checkpoint(c) == plain &&
                    encode_column(level, 55) == old, "exact earlier bytes after removing a display");
        }
    }
}

CIRCUIT_TEST("endermite traits keep the display and native persistence independent") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(game, EntityKind::endermite);
        auto& level = c.state.level(ow);
        auto& e = level.entities.front();
        const auto name = text(std::string_view(game) == "java-1.21.4" ? 769 : 772);
        require(e.set_animal_name(name, true, true), "the tag needs no livestock record");
        const auto older = storage::encode_checkpoint(c);
        require(older.at(11) == std::byte{120} && storage::decode_checkpoint(older) == c,
                "a tag alone retains the older layout");
        require(e.set_endermite_traits({.persistent = true}) && !e.animal_traits().present(),
                "native persistence does not add livestock fields");
        const auto combined = storage::encode_checkpoint(c);
        require(combined.at(11) == std::byte{121} && combined.at(15) == std::byte{120} &&
                combined.at(19) == std::byte{107} && storage::decode_checkpoint(combined) == c &&
                decode_column(encode_column(level, 55), home, 55) == level, "both persistence sources survive");
        require(e.set_animal_name({}, false) && e.endermite().traits.persistent &&
                storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "clearing a label keeps the native flag");
        require(e.set_animal_name(name, true, true) && e.set_endermite_traits({}) &&
                storage::encode_checkpoint(c) == older, "clearing the native flag restores the exact tagged bytes");
    }
}

CIRCUIT_TEST("creature air uses one sparse marker for a mixed column and preserves the signed tracking range") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(game, EntityKind::endermite);
        auto& level = c.state.level(ow);
        auto& e = level.entities.front();
        e.endermite().traits.no_gravity = true;
        const auto old = storage::encode_checkpoint(c);
        const auto prior = saving_format(c).value();
        const auto former = encode_column(level, 55);
        require(prior.wire() == 121 && !prior.creature_air, "a full meter needs no extension");
        for (auto value : {INT32_MIN, -32769, -32768, -20, -19, 0, 299, 301, 32767, INT32_MAX}) {
            e.air = value;
            const auto bytes = storage::encode_checkpoint(c);
            const auto column = encode_column(level, 55);
            const auto recovered = storage::decode_checkpoint(bytes);
            require(bytes.at(11) == std::byte{122} && column.at(11) == std::byte{122} &&
                    bytes.at(15) == std::byte{121} && column.size() == former.size() + 8 &&
                    recovered == c && storage::encode_checkpoint(*recovered) == bytes &&
                    decode_column(column, home, 55) == level, "no short narrowing in a native world");
        }
        bool refused{};
        try { (void)encode_header(c, prior); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "the previous layout cannot carry air");
        e.air = -32769;
        const auto raw = encode_column(level, 55);
        const auto pattern = wire::Writer{}.u8(2).i32(-32769).string("ticks").take();
        const auto field = std::ranges::search(raw, pattern);
        require(!field.empty(), "the signed field follows the last active trait");
        const auto start = field.begin() - raw.begin() + 1;
        auto altered = raw;
        const auto ordinary = wire::Writer{}.i32(300).take();
        std::ranges::copy(ordinary, altered.begin() + start);
        require(!decode_column(altered, home, 55), "all-default air makes the marker spurious");
        altered = raw;
        altered.erase(altered.begin() + start, altered.begin() + start + 4);
        require(!decode_column(altered, home, 55), "missing tracked value");
        altered = raw;
        altered.erase(altered.begin() + 8, altered.begin() + 12);
        require(!decode_column(altered, home, 55), "an older reader cannot absorb the air bytes");
        e.air = damage::max_air;
        require(storage::encode_checkpoint(c) == old && encode_column(level, 55) == former,
                "restoring full air restores the precise prior bytes");

        auto cow = snapshot(game, EntityKind::cow).state.overworld().entities.front();
        cow.id = {2};
        cow.uuid = {8, 2};
        c.state.next_entity_id = 3;
        level.entities.push_back(cow);
        const auto mixed = encode_column(level, 55);
        level.entities.back().air = -19;
        const auto active = encode_column(level, 55);
        require(active.size() == mixed.size() + 12 && decode_column(active, home, 55) == level,
                "each creature contributes one int, including the other species at full air");
        circuit::test::MemoryFilesystem fs;
        const storage::Path root{"/mixed-air"};
        storage::WorldDirectory(fs, root, game, c.rules_id, ns).checkpoint_columns(c).value();
        auto disk = fs.crashed();
        const auto restored = storage::WorldDirectory(disk, root, game, c.rules_id, ns).recover().value().value();
        require(restored.notes.empty() && restored.checkpoint == c, "cold recovery keeps the two clocks separate");
        auto isolated = snapshot(game, EntityKind::cow);
        auto& body = isolated.state.level(ow).entities.front();
        require(body.set_animal_traits({}), "remove the independent livestock extension");
        isolated.rules_id = player_rules;
        const auto legacy = saving_format(isolated);
        require(legacy && legacy->base == 55 && !legacy->creature_air &&
                storage::decode_checkpoint(storage::encode_checkpoint(isolated)) == isolated,
                "a plain cow still round-trips under the older rules");
        body.air = 1;
        require(!saving_format(isolated), "older rules cannot admit the air extension");
        refused = false;
        try { (void)storage::encode_checkpoint(isolated); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "the shared base must not upgrade a v14 world");
        isolated.rules_id = portal_rules;
        require(saving_format(isolated).value().creature_air && storage::decode_checkpoint(
                    storage::encode_checkpoint(isolated)) == isolated, "the identical actor is valid under v15");
    }
}

CIRCUIT_TEST("creature air and frost use separate markers alongside timed fluid jobs in cold columns") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(game, EntityKind::endermite);
        auto& level = c.state.level(ow);
        auto& e = level.entities.front();
        e.endermite().traits.no_gravity = true;
        e.air = -19;
        level.ticks.push_back({TickList::fluid, {{-1, 0, 0}, BlockType::water, 54, -1, 0, fluid_ticks::water}});
        level.next_suborder = 1;
        const auto original = storage::encode_checkpoint(c);
        const auto prior = saving_format(c).value();
        const auto previous = encode_column(level, 55);
        require(prior.wire() == 123 && prior.creature_air && !prior.creature_frost,
                "thawed bodies leave the fluid and air markers alone");
        for (auto value : {INT32_MIN, -32769, -20, -1, 1, 139, 140, 141, 32768, INT32_MAX}) {
            e.frozen_ticks = value;
            const auto bytes = storage::encode_checkpoint(c);
            const auto column = encode_column(level, 55);
            auto detached = level;
            detached.next_suborder = 0;
            const auto restored = storage::decode_checkpoint(bytes);
            require(bytes.at(11) == std::byte{124} && column.at(11) == std::byte{124} &&
                    bytes.at(15) == std::byte{123} && column.at(19) == std::byte{122} &&
                    column.size() == previous.size() + 8 && restored == c &&
                    storage::encode_checkpoint(*restored) == bytes && decode_column(column, home, 55) == detached,
                    "one signed count follows air, independent of scheduled targets");
        }
        bool refused{};
        try { (void)encode_header(c, prior); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "a prior header cannot cover a nonzero count");
        e.frozen_ticks = -32769;
        const auto raw = encode_column(level, 55);
        const auto pattern = wire::Writer{}.i32(-19).i32(-32769).string("ticks").take();
        const auto field = std::ranges::search(raw, pattern);
        require(!field.empty(), "independent adjacent signed values");
        const auto start = field.begin() - raw.begin() + 4;
        auto altered = raw;
        std::fill_n(altered.begin() + start, 4, std::byte{0});
        require(!decode_column(altered, home, 55), "an all-zero extension is spurious");
        altered = raw;
        altered.erase(altered.begin() + start, altered.begin() + start + 4);
        require(!decode_column(altered, home, 55), "reject missing count");
        altered = raw;
        altered.erase(altered.begin() + 8, altered.begin() + 12);
        require(!decode_column(altered, home, 55), "reject a missing marker");
        altered = raw;
        std::swap(altered.at(11), altered.at(15));
        require(!decode_column(altered, home, 55), "reject a reordered marker chain");
        e.frozen_ticks = 0;
        require(storage::encode_checkpoint(c) == original && encode_column(level, 55) == previous,
                "thawing restores the earlier bytes");

        auto cow = snapshot(game, EntityKind::cow).state.overworld().entities.front();
        cow.id = {2};
        cow.uuid = {8, 2};
        c.state.next_entity_id = 3;
        level.entities.push_back(cow);
        const auto mixed = encode_column(level, 55);
        level.entities.back().frozen_ticks = 138;
        require(encode_column(level, 55).size() == mixed.size() + 12, "both bodies carry a count");
        circuit::test::MemoryFilesystem fs;
        const storage::Path root{"/mixed-frost"};
        storage::WorldDirectory(fs, root, game, c.rules_id, ns).checkpoint_columns(c).value();
        auto disk = fs.crashed();
        const auto recovered = storage::WorldDirectory(disk, root, game, c.rules_id, ns).recover().value().value();
        require(recovered.notes.empty() && recovered.checkpoint == c, "separate clocks survive cold recovery");
        auto isolated = snapshot(game, EntityKind::cow);
        auto& body = isolated.state.level(ow).entities.front();
        require(body.set_animal_traits({}), "plain cow before applying frost");
        body.frozen_ticks = 1;
        isolated.rules_id = player_rules;
        require(!saving_format(isolated), "v14 excludes frozen animals even on base 55");
        isolated.rules_id = portal_rules;
        const auto selected = saving_format(isolated).value();
        require(selected.creature_frost && !selected.creature_air && !selected.fluid_targets &&
                storage::decode_checkpoint(storage::encode_checkpoint(isolated)) == isolated,
                "frost does not require concurrent water or air");
    }
}

CIRCUIT_TEST("creature air and contact preserve independent native state without upgrading old columns") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(game, EntityKind::endermite);
        auto& level = c.state.level(ow);
        auto& e = level.entities.front();
        e.air = -19;
        e.frozen_ticks = 137;
        const auto plain = storage::encode_checkpoint(c);
        const auto previous = encode_column(level, 55);
        const auto prior = saving_format(c).value();
        require(prior.wire() == 124 && !prior.creature_contact, "a cold body alone still uses marker 124");
        for (unsigned bits = 1; bits <= 7; ++bits) {
            e.contact = {static_cast<CreatureDrag>(bits & 3), bits >= 4};
            const auto bytes = storage::encode_checkpoint(c);
            const auto column = encode_column(level, 55);
            const auto restored = storage::decode_checkpoint(bytes);
            require(bytes.at(11) == std::byte{125} && column.at(11) == std::byte{125} &&
                    bytes.at(15) == std::byte{124} && column.at(19) == std::byte{122} &&
                    column.size() == previous.size() + 5 && restored == c &&
                    storage::encode_checkpoint(*restored) == bytes && decode_column(column, home, 55) == level,
                    "one native byte per supported body with a pending drag or speed modifier");
        }
        bool refused{};
        try { (void)encode_header(c, prior); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "a prior header cannot cover pending contact");
        const auto raw = encode_column(level, 55);
        const auto pattern = wire::Writer{}.i32(-19).i32(137).u8(7).string("ticks").take();
        const auto field = std::ranges::search(raw, pattern);
        require(!field.empty(), "adjacent signed values followed by a flag byte");
        const auto start = field.begin() - raw.begin() + 8;
        for (auto flags : {0, 8, 16, 64, 128, 255}) {
            auto altered = raw;
            altered.at(start) = static_cast<std::byte>(flags);
            require(!decode_column(altered, home, 55), "spurious or reserved contact flags");
        }
        auto altered = raw;
        altered.at(start - 4) = std::byte{255};
        require(!decode_column(altered, home, 55), "a negative count cannot carry a speed modifier");
        altered = raw;
        altered.erase(altered.begin() + start);
        require(!decode_column(altered, home, 55), "missing contact byte");
        altered = raw;
        std::swap(altered.at(11), altered.at(15));
        require(!decode_column(altered, home, 55), "reordered marker chain");
        e.contact = {};
        require(storage::encode_checkpoint(c) == plain && encode_column(level, 55) == previous,
                "restoring the empty contact reproduces the original bytes");
        e.air = damage::max_air;
        e.frozen_ticks = 0;
        e.contact.frost_modifier = true;
        require(!saving_format(c), "a thawed body cannot store a speed modifier");
        e.contact = {CreatureDrag::sweet_berry_bush, false};
        const auto selected = saving_format(c).value();
        require(selected.creature_contact && !selected.creature_air && !selected.creature_frost,
                "pending drag is independent of both clocks");
        auto cow = snapshot(game, EntityKind::cow).state.overworld().entities.front();
        cow.id = {2};
        cow.uuid = {8, 2};
        c.state.next_entity_id = 3;
        level.entities.push_back(cow);
        circuit::test::MemoryFilesystem fs;
        const storage::Path root{"/mixed-contact"};
        storage::WorldDirectory(fs, root, game, c.rules_id, ns).checkpoint_columns(c).value();
        auto disk = fs.crashed();
        const auto recovered = storage::WorldDirectory(disk, root, game, c.rules_id, ns).recover().value().value();
        require(recovered.notes.empty() && recovered.checkpoint == c, "cold recovery preserves both contact bytes");
        auto isolated = snapshot(game, EntityKind::cow);
        auto& body = isolated.state.level(ow).entities.front();
        require(body.set_animal_traits({}), "plain cow");
        body.contact.drag = CreatureDrag::cobweb;
        isolated.rules_id = player_rules;
        require(!saving_format(isolated), "v14 rejects contact on the same base 55");
    }
}
CIRCUIT_TEST("zombie marker 126 isolates six pieces of equipment and all timers in cold columns") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const int protocol = std::string_view(game) == "java-1.21.4" ? 769 : 772;
        for (const auto dimension : level_order) {
            auto c = snapshot(game, EntityKind::endermite);
            auto& level = c.state.level(ow);
            level.dimension = dimension;
            const ChunkKey key{dimension, home.pos};
            auto& e = level.entities.front();
            e.set_kind(EntityKind::zombie);
            e.own_random = 0xffffffffffffULL;
            e.air = -12;
            e.frozen_ticks = 138;
            e.contact = {CreatureDrag::cobweb, true};
            e.on_ground = true;
            auto& z = e.zombie();
            z.health = 13.25f;
            z.yaw = -0.f;
            z.pitch = 30.f;
            z.head_yaw = -127.f;
            z.hurt_time = 9;
            z.player_credit = 99;
            z.in_water_time = 600;
            z.conversion_time = 260;
            z.baby = z.no_ai = z.no_gravity = z.left_handed = z.persistent = true;
            z.can_pick_up_loot = z.can_break_doors = z.aggressive = true;
            z.activity = {{41, 15}, 10.25f, 601, 20, 60, 10, 9, 32767};
            ZombieProfile p;
            p.equipment.fill({1, 1});
            p.equipment[5].components = text(protocol);
            p.drop_chances = {0, .085f, 1, .5f, 2, .25f};
            p.follow_bonus = -0.;
            p.knockback_bonus = .035;
            p.reinforcements = .005;
            require(z.loadout.set(p), "complete gear");
            const auto fmt = saving_format(c).value();
            const auto full = storage::encode_checkpoint(c);
            const auto column = encode_column(level, 55);
            const auto restored = storage::decode_checkpoint(full);
            require(fmt.wire() == 126 && fmt.zombies && !fmt.creature_air && !fmt.creature_frost &&
                    !fmt.creature_contact && !fmt.endermites && !fmt.animals && !fmt.creature_fire &&
                    !fmt.player_credit && full.at(11) == std::byte{126} && column.at(11) == std::byte{126} &&
                    column.at(15) == std::byte{55}, "the zombie has no implicit earlier creature marker");
            require(restored == c && storage::encode_checkpoint(*restored) == full &&
                    decode_column(column, key, 55) == level, "both readers preserve all fields");
            circuit::test::MemoryFilesystem fs;
            const storage::Path root{"/zombie-world"};
            storage::WorldDirectory(fs, root, game, c.rules_id, ns).checkpoint_columns(c).value();
            auto disk = fs.crashed();
            const auto recovered = storage::WorldDirectory(disk, root, game, c.rules_id, ns).recover().value().value();
            require(recovered.notes.empty() && recovered.checkpoint == c, "a cold directory retains its target and stream");
            p.equipment[5].components = text(protocol == 769 ? 772 : 769);
            require(z.loadout.set(p) && !saving_format(c), "an older release cannot silently reinterpret components");
            require(z.loadout.set({}), "unarmed");
            c.rules_id = player_rules;
            require(!saving_format(c), "old v14 on the same base still rejects marker 126");
            c.rules_id = portal_rules;
            e.seeded = false;
            e.own_random = 0;
            require(!saving_format(c), "a missing random seed loses the next decision");
            e.seeded = true;
            e.last_tick = c.state.time + 1;
            require(!saving_format(c), "future turn");
            e.last_tick = c.state.time;
            level.chunks.clear();
            require(!saving_format(c), "invalid host");
        }
    }
}

CIRCUIT_TEST("zombie records reject omitted markers, extra profile bits and noncanonical slots") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(game, EntityKind::endermite);
        auto& level = c.state.level(ow);
        level.entities.front().air = -1;
        level.entities.front().frozen_ticks = 2;
        level.entities.front().contact = {CreatureDrag::none, true};
        const auto old = storage::encode_checkpoint(c);
        const auto prior = saving_format(c).value();
        const auto original = encode_column(level, 55);
        auto& z = level.entities.emplace_back(EntityKind::zombie);
        z.id = {2};
        z.uuid = {8, 2};
        z.position = {-.5, 64., .5};
        z.seeded = true;
        z.own_random = 1234;
        z.air = 301;
        z.frozen_ticks = 123456;
        z.contact = {CreatureDrag::powder_snow, true};
        c.state.next_entity_id = 3;
        const auto mixed = encode_column(level, 55);
        require(mixed.at(11) == std::byte{126} && mixed.at(15) == std::byte{125} &&
                decode_column(mixed, home, 55) == level && storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,
                "the old record and the new body each have exactly one set of clocks");
        bool refused{};
        try { (void)encode_header(c, prior); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "a caller passing yesterday's layout cannot save a zombie");
        const auto needle = wire::Writer{}.i32(301).i32(123456).u8(6).u8(0).string("ticks").take();
        const auto at = std::ranges::search(mixed, needle);
        require(!at.empty(), "a default profile ends with a zero mask");
        const auto index = at.begin() - mixed.begin() + 9;
        for (unsigned flags : {1, 2, 4, 32, 128, 255}) {
            auto wrong = mixed;
            wrong[index] = static_cast<std::byte>(flags);
            require(!decode_column(wrong, home, 55), "a present profile needs every indicated field");
        }
        auto wrong = mixed;
        wrong[index - 1] = std::byte{8};
        require(!decode_column(wrong, home, 55), "contact bit outside the supported range");
        wrong = mixed;
        wrong.erase(wrong.begin() + 8, wrong.begin() + 12);
        require(!decode_column(wrong, home, 55), "missing 126");
        wrong = original;
        const auto marker = wire::Writer{}.i32(126).take();
        wrong.insert(wrong.begin() + 8, marker.begin(), marker.end());
        require(!decode_column(wrong, home, 55), "a 126 marker requires a zombie");
        for (int part : {1, 2}) {
            for (int mask : {0, 64, 255}) {
                wrong = mixed;
                wrong[index] = static_cast<std::byte>(part);
                wrong.insert(wrong.begin() + index + 1, static_cast<std::byte>(mask));
                require(!decode_column(wrong, home, 55), "slot mask must be a nonempty subset of six");
            }
        }
        wrong = mixed;
        wrong[index] = std::byte{2};
        const auto zero = wire::Writer{}.u8(16).f32(0.f).take();
        wrong.insert(wrong.begin() + index + 1, zero.begin(), zero.end());
        require(!decode_column(wrong, home, 55), "a zero drop chance must not be stored");
        level.entities.pop_back();
        c.state.next_entity_id = 2;
        require(storage::encode_checkpoint(c) == old && encode_column(level, 55) == original,
                "removing the last zombie restores the exact old bytes");
    }
}

CIRCUIT_TEST("drowned marker 129 keeps a separate cold body and the complete release-specific loadout") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        const int protocol = std::string_view(game) == "java-1.21.4" ? 769 : 772;
        for (const auto dimension : level_order) {
            auto c = snapshot(game, EntityKind::endermite);
            auto& level = c.state.level(ow);
            level.dimension = dimension;
            const ChunkKey key{dimension, home.pos};
            auto& e = level.entities.front();
            e.set_kind(EntityKind::drowned);
            e.air = 301;
            e.frozen_ticks = 57;
            e.contact = {CreatureDrag::powder_snow, true};
            e.own_random = 0x876543211234ULL;
            e.velocity = {.1, -.005, -.01};
            auto& z = e.drowned();
            z.health = 6.125f;
            z.hurt_time = 3;
            z.player_credit = 97;
            z.baby = z.persistent = z.left_handed = true;
            z.activity = {{22, 33}, 13.75f, 9, 16, 2, 7, 8, 258};
            ZombieProfile p;
            p.equipment[1] = {1, 1};
            p.equipment[1].components = text(protocol);
            p.drop_chances[1] = 2.f;
            p.knockback_bonus = .0325;
            p.reinforcements = .043;
            require(z.loadout.set(p), "one exact stack and two modifiers");
            const auto format = saving_format(c).value();
            const auto image = storage::encode_checkpoint(c);
            const auto row = encode_column(level, 55);
            require(format.wire() == 129 && format.drowned && !format.zombies &&
                    !format.creature_air && !format.creature_frost && !format.creature_contact &&
                    image.at(11) == std::byte{129} && image.at(15) == std::byte{55} &&
                    row.at(11) == std::byte{129} && row.at(15) == std::byte{55}, "independent layout");
            const auto loaded = storage::decode_checkpoint(image);
            require(loaded == c && storage::encode_checkpoint(*loaded) == image &&
                    decode_column(row, key, 55) == level, "both forms retain every field");
            auto disguised = row;
            disguised[11] = std::byte{126};
            require(!decode_column(disguised, key, 55), "an ordinary zombie marker cannot replace 129");
            auto missing = image;
            missing.erase(missing.begin() + 8, missing.begin() + 12);
            require(!storage::decode_checkpoint(missing), "no dormant kind without the marker");
            circuit::test::MemoryFilesystem fs;
            const storage::Path root{"/drowned-world"};
            storage::WorldDirectory(fs, root, game, c.rules_id, ns).checkpoint_columns(c).value();
            auto disk = fs.crashed();
            const auto result = storage::WorldDirectory(disk, root, game, c.rules_id, ns).recover().value().value();
            require(result.notes.empty() && result.checkpoint == c, "cold recovery includes the local stream");
            z.conversion_time = 0;
            require(!saving_format(c), "a drowned cannot transform twice");
            z.conversion_time = -1;
            p.equipment[1].components = text(protocol == 769 ? 772 : 769);
            require(z.loadout.set(p) && !saving_format(c), "mismatched component schema");
            require(z.loadout.set({}), "remove gear");
            c.rules_id = player_rules;
            require(!saving_format(c), "an older rule set sharing base 55 cannot save drowned");
            c.rules_id = portal_rules;
            level.chunks.clear();
            require(!saving_format(c), "a cold creature always needs an owner column");
        }
    }
}

CIRCUIT_TEST("drowned marker 129 preserves a ranged attack without allocating clock bytes to other bodies") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(game, EntityKind::endermite);
        auto& level = c.state.level(ow);
        auto& body = level.entities.front();
        body.set_kind(EntityKind::drowned);
        auto& z = body.drowned();
        ZombieProfile kit;
        kit.equipment[0] = {items::trident, 1, 41};
        require(z.loadout.set(kit), "armed");
        z.activity.target = {19, 53};
        const auto idle = encode_column(level, 55);
        z.throw_delay = 40;
        z.sight_ticks = 5;
        const auto image = storage::encode_checkpoint(c);
        const auto row = encode_column(level, 55);
        require(storage::decode_checkpoint(image) == c && decode_column(row, home, 55) == level,
                "both column and full world preserve the two counters");
        const auto profile = [&](std::uint8_t flags) {
            return wire::Writer{}.i32(body.air).i32(body.frozen_ticks).u8(0).u8(flags).u8(1).take();
        };
        require(!std::ranges::search(row, profile(33)).empty() && !std::ranges::search(idle, profile(1)).empty(),
                "only the active shooter has profile bit five");
        const auto suffix = std::mismatch(row.rbegin(), row.rend(), idle.rbegin(), idle.rend()).first;
        const auto pos = static_cast<std::size_t>(suffix.base() - row.begin()) - 2;
        require(row.at(pos) == std::byte{40} && row.at(pos + 1) == std::byte{5}, "delay before sight");
        for (const auto& [wait, sight] : {std::pair{41, 5}, {40, 6}, {0, 0}}) {
            auto invalid = row;
            invalid.at(pos) = static_cast<std::byte>(wait);
            invalid.at(pos + 1) = static_cast<std::byte>(sight);
            require(!decode_column(invalid, home, 55), "invalid or redundant clocks");
        }
        z.activity.unseen = 1;
        require(!saving_format(c), "cannot see and lose sight at once");
        z.sight_ticks = 0;
        require(saving_format(c).has_value(), "countdown survives a lost sight line");
        z.no_ai = true;
        require(!saving_format(c), "no idle attack goal");
        z.no_ai = false;
        z.activity.target = {};
        require(!saving_format(c), "target required");
        z.activity.target = {19, 53};
        std::swap(kit.equipment[0], kit.equipment[1]);
        require(z.loadout.set(kit) && !saving_format(c), "an offhand spear cannot start the countdown");
        std::swap(kit.equipment[0], kit.equipment[1]);
        require(z.loadout.set(kit), "rearm");
        z.throw_delay = 0;
        z.activity.unseen = 0;
        require(encode_column(level, 55) == idle, "an ended goal removes both bytes");
        auto ordinary = body.zombie();
        ordinary.throw_delay = 1;
        body.set_kind(EntityKind::zombie);
        body.zombie() = ordinary;
        require(!saving_format(c), "marker 126 cannot carry the two counters");
    }
}

CIRCUIT_TEST("drowned marker 129 coexists with 126 without changing any unconverted zombie bytes") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(game, EntityKind::endermite);
        auto& level = c.state.level(ow);
        level.entities.front().set_kind(EntityKind::zombie);
        level.entities.front().zombie().in_water_time = 600;
        level.entities.front().zombie().conversion_time = 14;
        const auto old = storage::encode_checkpoint(c);
        const auto row = encode_column(level, 55);
        const auto previous = saving_format(c).value();
        require(previous.zombies && !previous.drowned && previous.wire() == 126, "ordinary layout");
        auto& body = level.entities.emplace_back(EntityKind::drowned);
        body.uuid = {8, 2};
        body.assign_spawn_id({2});
        body.position = {-.75, 64, .5};
        c.state.next_entity_id = 3;
        const auto mixed = encode_column(level, 55);
        require(mixed.at(11) == std::byte{129} && mixed.at(15) == std::byte{126} &&
                mixed.at(19) == std::byte{55} && decode_column(mixed, home, 55) == level &&
                storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "independent hostile records");
        bool refused = false;
        try { (void)encode_header(c, previous); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "stale generation layout");
        for (const auto word : {8, 12}) {
            auto broken = mixed;
            broken.erase(broken.begin() + word, broken.begin() + word + 4);
            require(!decode_column(broken, home, 55), "neither marker substitutes for its sibling");
        }
        auto redundant = row;
        const auto marker = wire::Writer{}.i32(129).take();
        redundant.insert(redundant.begin() + 8, marker.begin(), marker.end());
        require(!decode_column(redundant, home, 55), "redundant marker");
        level.entities.pop_back();
        c.state.next_entity_id = 2;
        require(encode_column(level, 55) == row && storage::encode_checkpoint(c) == old,
                "the last drowned leaves no format change");
    }
}


CIRCUIT_TEST("skeleton marker 136 isolates three species and preserves cold gear and sight") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        const int protocol = std::string_view(game) == "java-1.21.4" ? 769 : 772;
        for (const auto dimension : level_order) for (auto kind : {EntityKind::skeleton, EntityKind::stray, EntityKind::bogged}) {
            auto c = snapshot(game, EntityKind::endermite);
            auto& level = c.state.level(ow);
            level.dimension = dimension;
            const ChunkKey key{dimension, home.pos};
            auto& e = level.entities.front();
            e.set_kind(kind);
            e.air = 301;
            e.frozen_ticks = 52;
            e.contact = {CreatureDrag::powder_snow, true};
            e.own_random = 0x876543211234ULL;
            e.velocity = {.1, -.005, -.01};
            auto& s = e.skeleton();
            s.health = 13.125f;
            s.hurt_time = 9;
            s.player_credit = 95;
            s.yaw = -90.f;
            s.pitch = -17.f;
            s.head_yaw = 32.25f;
            s.no_gravity = s.persistent = s.left_handed = s.can_pick_up_loot = s.aggressive = true;
            s.activity = {{22, 33}, 2.75f, 601, 0, 0, 7, 8, 258};
            if (kind == EntityKind::skeleton) {
                s.in_snow_time = 140;
                s.conversion_time = 22;
            }
            s.sheared = kind == EntityKind::bogged;
            s.sight_ticks = 15;
            s.draw = 12;
            UndeadProfile p;
            p.equipment.fill({1, 1});
            p.equipment[0] = {items::bow, 1};
            p.equipment[0].components = text(protocol);
            p.drop_chances = {0, .085f, .5f, 1, 2, .25f};
            p.follow_bonus = -0.;
            p.knockback_bonus = .03125;
            require(s.loadout.set(p), "all six slots and signed zero");
            const auto format = saving_format(c).value();
            const auto image = storage::encode_checkpoint(c);
            const auto row = encode_column(level, 55);
            require(format.wire() == 136 && format.skeletons && !format.zombies && !format.drowned &&
                    !format.creature_air && !format.creature_frost && !format.creature_contact &&
                    image.at(11) == std::byte{136} && image.at(15) == std::byte{55} &&
                    row.at(11) == std::byte{136} && row.at(15) == std::byte{55}, "independent marker");
            const auto loaded = storage::decode_checkpoint(image);
            require(loaded == c && storage::encode_checkpoint(*loaded) == image &&
                    decode_column(row, key, 55) == level, "lossless snapshot and column");
            auto masquerade = row;
            masquerade[11] = std::byte{126};
            require(!decode_column(masquerade, key, 55), "marker 126 is not a skeleton");
            const auto needle = wire::Writer{}.u8(12).u8(0).u8(15).string("ticks").take();
            const auto match = std::ranges::search(row, needle);
            require(!match.empty(), "three bow counters close the armed record");
            const auto i = match.begin() - row.begin();
            for (auto value : {1, 21, 255}) {
                auto bad = row;
                bad[i + (value == 1)] = static_cast<std::byte>(value);
                require(!decode_column(bad, key, 55), "an impossible draw must not load");
            }
            auto empty = row;
            empty[i] = empty[i + 2] = std::byte{};
            require(!decode_column(empty, key, 55), "reject an empty ranged marker");
            circuit::test::MemoryFilesystem fs;
            const storage::Path root{"/skeleton-world"};
            storage::WorldDirectory(fs, root, game, c.rules_id, ns).checkpoint_columns(c).value();
            auto disk = fs.crashed();
            const auto recovered = storage::WorldDirectory(disk, root, game, c.rules_id, ns).recover().value().value();
            require(recovered.notes.empty() && recovered.checkpoint == c, "durable cold actor");
            auto other = c;
            other.bundle_id = protocol == 769 ? "java-1.21.8" : "java-1.21.4";
            require(!saving_format(other), "preserve release-specific equipment");
            c.rules_id = player_rules;
            require(!saving_format(c), "v15 is required");
        }
    }
}

CIRCUIT_TEST("skeleton marker 136 leaves cold zombies, drowned and endermites unchanged after removal") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(game, EntityKind::endermite);
        auto& level = c.state.level(ow);
        const auto append = [&](EntityKind kind) -> Entity& {
            auto& e = level.entities.emplace_back(kind);
            e.assign_spawn_id({c.state.next_entity_id++});
            e.uuid = {8, e.id.value};
            e.position = {-.5, 64., .5};
            return e;
        };
        append(EntityKind::zombie).zombie().baby = true;
        append(EntityKind::drowned).drowned().activity.idle_ticks = 599;
        const auto prior = saving_format(c).value();
        const auto snapshot_bytes = storage::encode_checkpoint(c);
        const auto column = encode_column(level, 55);
        append(EntityKind::stray);
        const auto mixed = encode_column(level, 55);
        require(mixed.at(11) == std::byte{136} && mixed.at(15) == std::byte{129} &&
                mixed.at(19) == std::byte{126} && decode_column(mixed, home, 55) == level &&
                storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,
                "independent old and new records");
        bool refused{};
        try { (void)encode_header(c, prior); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "refuse to lose the newly introduced body");
        level.entities.pop_back();
        --c.state.next_entity_id;
        require(storage::encode_checkpoint(c) == snapshot_bytes && encode_column(level, 55) == column,
                "the final removal restores the original bytes");
    }
}

CIRCUIT_TEST("zombified piglin marker 141 preserves anger, delayed sound and converted effects") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        const int protocol = std::string_view(game) == "java-1.21.4" ? 769 : 772;
        for (const auto dimension : level_order) {
            auto c = snapshot(game, EntityKind::endermite);
            auto& level = c.state.level(ow);
            level.dimension = dimension;
            const ChunkKey key{dimension, home.pos};
            auto& e = level.entities.front();
            const auto old = e;
            const auto baseline = encode_column(level, 55);
            e.set_kind(EntityKind::zombified_piglin);
            e.own_random = 0x876543211234ULL;
            e.zombie().persistent = true;
            e.zombie().health = 15.08f;
            UndeadProfile gear;
            gear.equipment[0] = {items::golden_sword, 1};
            gear.drop_chances[0] = .085f;
            require(e.zombie().loadout.set(gear), "golden sword equipped");
            const auto calm = encode_column(level, 55);
            require(calm.at(11) == std::byte{141} && calm.at(15) == std::byte{55} &&
                    decode_column(calm, key, 55) == level, "independent cold marker");
            e.piglin() = {{22, 33}, 0, 0, 0, true, false};
            require(decode_column(encode_column(level, 55), key, 55) == level, "provoked before the next AI turn");
            e.piglin() = {{22, 33}, 605, 7, 90, false, true};
            require(e.set_animal_name(text(protocol), true) && e.set_splash_effects({{0, {{1, 58}}}}),
                    "name and potion survive together");
            const auto format = saving_format(c).value();
            const auto image = storage::encode_checkpoint(c);
            const auto row = encode_column(level, 55);
            require(format.piglins && !format.zombies && !format.endermites && !format.animals &&
                    row.at(11) == std::byte{141} && row.at(15) == std::byte{120} &&
                    row.at(19) == std::byte{112} && row.at(23) == std::byte{55}, "only relevant extensions");
            const auto loaded = storage::decode_checkpoint(image);
            require(loaded == c && storage::encode_checkpoint(*loaded) == image &&
                    decode_column(row, key, 55) == level, "lossless snapshot and column");
            const auto needle = wire::Writer{}.u8(5).uuid({22, 33}).i32(605).u8(7).u8(90).take();
            const auto match = std::ranges::search(row, needle);
            require(!match.empty(), "anger bit and speed bit precede the player's key and three clocks");
            const auto i = match.begin() - row.begin();
            for (auto value : {2, 4, 8, 255}) {
                auto bad = row;
                bad[i] = static_cast<std::byte>(value);
                require(!decode_column(bad, key, 55), "reserved or orphaned anger bits");
            }
            for (auto offset : {17, 21, 22}) {
                auto bad = row;
                bad[i + offset] = std::byte{255};
                require(!decode_column(bad, key, 55), "malformed anger clock");
            }
            auto mask = row;
            mask[11] = std::byte{126};
            require(!decode_column(mask, key, 55), "the zombie tag cannot carry a piglin");
            circuit::test::MemoryFilesystem fs;
            const storage::Path root{"/piglin-world"};
            storage::WorldDirectory(fs, root, game, c.rules_id, ns).checkpoint_columns(c).value();
            auto disk = fs.crashed();
            const auto recovered = storage::WorldDirectory(disk, root, game, c.rules_id, ns).recover().value().value();
            require(recovered.notes.empty() && recovered.checkpoint == c, "durable cold actor");
            auto incompatible = c;
            incompatible.rules_id = player_rules;
            require(!saving_format(incompatible), "v15 is required");
            e = old;
            require(encode_column(level, 55) == baseline, "old records retain their bytes");
        }
    }
}

CIRCUIT_TEST("fish activity marker 144 preserves a path and rejects empty or inconsistent extensions") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto c = snapshot(game, EntityKind::endermite);
        auto& level = c.state.level(ow);
        auto& e = level.entities.front();
        e.set_kind(EntityKind::cod);
        const auto idle = encode_column(level, 55);
        const auto plain = storage::encode_checkpoint(c);
        auto& m = e.fish().activity;
        m.goal = FishGoal::wander;
        m.speed = .12890625f;
        m.path_ticks = 71;
        m.repath_ticks = 6;
        m.school_delay = 130;
        m.target = {3, 65, -7};
        m.waypoint = {4, 64, -6};
        const auto active = encode_column(level, 55);
        const auto written = storage::encode_checkpoint(c);
        require(active.at(11) == std::byte{144} && active.at(15) == std::byte{142} &&
                decode_column(active, home, 55) == level && storage::decode_checkpoint(written) == c,
                "navigation survives both checkpoint encodings");
        const auto last = wire::Writer{}.f32(m.speed).u8(1).u8(71).u8(6).u8(130).take();
        const auto at = std::ranges::search(active, last);
        require(!at.empty(), "steering clocks in the activity record");
        const auto start = at.begin() - active.begin();
        for (const auto& [index, value] : {std::pair{4, 0}, {4, 99}, {5, 0}, {5, 121}, {6, 11}, {7, 241}}) {
            auto bad = active;
            bad.at(start + index) = static_cast<std::byte>(value);
            require(!decode_column(bad, home, 55), "invalid navigation field");
        }
        auto empty = active;
        std::fill_n(empty.begin() + start - 25, 33, std::byte{});
        require(!decode_column(empty, home, 55), "an explicit empty record has no canonical bytes");
        auto absent = active;
        absent.erase(absent.begin() + 12, absent.begin() + 16);
        require(!decode_column(absent, home, 55), "144 requires the species marker");
        auto unmarked = active;
        unmarked.erase(unmarked.begin() + 8, unmarked.begin() + 12);
        require(!decode_column(unmarked, home, 55), "142 alone cannot hold an active path");
        circuit::test::MemoryFilesystem fs;
        const storage::Path root{"/active-fish"};
        storage::WorldDirectory(fs, root, game, c.rules_id, ns).checkpoint_columns(c).value();
        auto disk = fs.crashed();
        auto restored = storage::WorldDirectory(disk, root, game, c.rules_id, ns).recover().value().value();
        require(restored.checkpoint == c, "durable navigation");
        m = {};
        require(encode_column(level, 55) == idle && storage::encode_checkpoint(c) == plain,
                "idle records keep the earlier bytes");
    }
}

CIRCUIT_TEST("hostile spawn eggs marker 151 preserves names and independent flags on every undead kind") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        const int protocol = std::string_view(game) == "java-1.21.4" ? 769 : 772;
        const auto name = text(protocol);
        const auto raw = wire::Writer{}.varint(protocol).prefixed_bytes(name.added().front().value).take();
        for (auto kind : {EntityKind::zombie, EntityKind::drowned, EntityKind::skeleton, EntityKind::stray,
                          EntityKind::bogged, EntityKind::zombified_piglin}) {
            const bool piglin = kind == EntityKind::zombified_piglin;
            auto c = snapshot(game, EntityKind::endermite);
            auto& level = c.state.level(ow);
            auto& body = level.entities.front();
            body.set_kind(kind);
            const auto original = encode_column(level, 55);
            const auto baseline = digest(c.state);
            const auto previous = saving_format(c).value();
            require(!previous.undead_traits && !previous.animal_names, "no marker for plain bodies");
            require(!body.set_animal_name(name, true, true) && body.set_animal_name({}, true),
                    "name visibility is independent of persistence");
            require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "unnamed visible body");
            require(body.set_animal_name(name, true), "the current protocol accepts this styled name");
            const auto named = saving_format(c).value();
            require(named.undead_traits == !piglin && named.animal_names == piglin,
                    "piglin names retain their older encoding");
            const auto labeled = digest(c.state);
            auto& mob = body.undead();
            mob.silent = true;
            mob.glowing = true;
            mob.invulnerable = true;
            require(labeled != baseline && digest(c.state) != labeled, "name and flags both affect world identity");
            const auto row = encode_column(level, 55);
            require(row.at(11) == std::byte{151} && decode_column(row, home, 55) == level &&
                    storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "both readers preserve every bit");
            const auto at = std::ranges::search(row, raw);
            require(!at.empty() && at.begin() - row.begin() >= 2, "name bytes retained without conversion");
            const auto offset = static_cast<std::size_t>(at.begin() - row.begin()) - (piglin ? 2 : 1);
            require(row[offset] == (piglin ? std::byte{7} : std::byte{31}), "flags precede the name or marker 120 data");
            auto invalid = row;
            invalid[offset] |= piglin ? std::byte{8} : std::byte{32};
            require(!decode_column(invalid, home, 55), "reject reserved bits and duplicated piglin names");
            invalid = row;
            invalid[11] = std::byte{150};
            require(!decode_column(invalid, home, 55), "a different extension cannot admit these bytes");
            bool rejected{};
            try { (void)encode_header(c, previous); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "the old header cannot silently discard actor state");
            circuit::test::MemoryFilesystem fs;
            const storage::Path path{"/undead-traits"};
            storage::WorldDirectory(fs, path, game, c.rules_id, ns).checkpoint_columns(c).value();
            auto disk = fs.crashed();
            const auto recovered = storage::WorldDirectory(disk, path, game, c.rules_id, ns).recover().value().value();
            require(recovered.notes.empty() && recovered.checkpoint == c, "crash recovery keeps the full actor record");
            auto old = c;
            old.rules_id = player_rules;
            require(!saving_format(old), "v15 required");
            require(body.set_animal_name(text(protocol == 769 ? 772 : 769), false) && !saving_format(c),
                    "cross-release names cannot enter a checkpoint");
            body.undead().silent = body.undead().glowing = body.undead().invulnerable = false;
            require(body.set_animal_name({}, false) && encode_column(level, 55) == original &&
                    digest(c.state) == baseline, "removing all optional fields restores exact previous bytes");
        }
    }
}

CIRCUIT_TEST("creeper cloud marker 150 keeps undead effects after the cloud is gone") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto kind : {EntityKind::zombie, EntityKind::drowned, EntityKind::skeleton, EntityKind::stray,
                          EntityKind::bogged, EntityKind::zombified_piglin}) {
            auto c = snapshot(game, EntityKind::endermite);
            auto& level = c.state.level(ow);
            auto& body = level.entities.front();
            body.set_kind(kind);
            const auto original = encode_column(level, 55);
            const auto original_format = saving_format(c).value();
            const auto baseline = digest(c.state);
            require(body.set_splash_effects({{0, {{2, 40}, {1, 100}}}, {10, {{0, 300, true, false, false}}}}),
                    "an effective level, a hidden fallback and a separate invisible effect");
            const bool piglin = kind == EntityKind::zombified_piglin;
            const auto format = saving_format(c);
            require(format && format->undead_effects == !piglin && format->splash_effects == piglin &&
                    !format->clouds && !format->creepers && digest(c.state) != baseline,
                    "the previous piglin profile remains separate from the new extension");
            const auto full = storage::encode_checkpoint(c);
            const auto row = encode_column(level, 55);
            require(decode_column(row, home, 55) == level && storage::decode_checkpoint(full) == c,
                    "cold columns and the monolithic checkpoint retain every layer");
            if (!piglin) {
                require(row.at(11) == std::byte{150}, "versioned presence bit precedes the older body family");
                auto wrong = row;
                wrong[11] = std::byte{112};
                require(!decode_column(wrong, home, 55), "marker 112 cannot admit effects on these species");
                bool rejected{};
                try { (void)encode_header(c, original_format); }
                catch (const std::invalid_argument&) { rejected = true; }
                require(rejected, "an old schema cannot drop an attached effect silently");
            }
            require(body.set_splash_effects({}) && encode_column(level, 55) == original && digest(c.state) == baseline,
                    "expiry restores the original bytes and hash");
        }
    }
}

CIRCUIT_TEST("creeper cloud marker 148 keeps the age, full strength and live reapplication timers") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (const auto dimension : level_order) {
            auto c = snapshot(game, EntityKind::endermite);
            auto& level = c.state.level(ow);
            level.dimension = dimension;
            const ChunkKey key{dimension, home.pos};
            const auto original = encode_column(level, 55);
            auto& e = level.entities.front();
            const auto original_entity = e;
            e.set_kind(EntityKind::area_effect_cloud);
            auto& cloud = e.area_cloud();
            cloud.effects = {{0, {{1, 607}}}, {18, {{0, 402}}}};
            const auto birth = encode_column(level, 55);
            require(birth.at(11) == std::byte{148} && birth.at(15) == std::byte{55} &&
                    decode_column(birth, key, 55) == level, "a cloud without its old source");
            cloud.age = 10;
            e.tick_count = 10;
            cloud.radius += AreaCloudPayload::decay;
            cloud.radius += 2 * AreaCloudPayload::on_use;
            cloud.victims = {{1, 2, 30, true}, {0, 1, 30, false}};
            const auto format = saving_format(c);
            require(format && format->clouds && !format->creepers && !format->splash_effects,
                    "the cloud does not enable a separate living effect marker");
            const auto encoded = storage::encode_checkpoint(c);
            const auto bytes = encode_column(level, 55);
            const auto loaded = storage::decode_checkpoint(encoded);
            require(loaded == c && storage::encode_checkpoint(*loaded) == encoded &&
                    decode_column(bytes, key, 55) == level, "warm timers round trip at full precision");
            auto wrong = bytes;
            wrong[11] = std::byte{147};
            require(!decode_column(wrong, key, 55), "another marker cannot admit a cloud");
            const auto signature = wire::Writer{}.u16(10).f32(cloud.radius).take();
            const auto at = std::ranges::search(bytes, signature);
            require(!at.empty(), "stored source age followed by the precomputed radius");
            for (const int offset : {0, 2, 6}) {
                auto bad = bytes;
                bad[(at.begin() - bytes.begin()) + offset] = offset == 6 ? std::byte{} : std::byte{255};
                require(!decode_column(bad, key, 55), "malformed age, radius or absent effects");
            }
            circuit::test::MemoryFilesystem fs;
            const storage::Path root{"/cloud-world"};
            storage::WorldDirectory(fs, root, game, c.rules_id, ns).checkpoint_columns(c).value();
            auto disk = fs.crashed();
            const auto restored = storage::WorldDirectory(disk, root, game, c.rules_id, ns).recover().value().value();
            require(restored.notes.empty() && restored.checkpoint == c, "crash recovery extends no deadline");
            auto incompatible = c;
            incompatible.rules_id = player_rules;
            require(!saving_format(incompatible), "an older rule set cannot recover the new body");
            const auto expected = cloud;
            for (int test = 0; test < 6; ++test) {
                cloud = expected;
                switch (test) {
                case 0: cloud.victims[1] = cloud.victims[0]; break;
                case 1: cloud.victims[1].until = 10; break;
                case 2: cloud.victims[1].until = 31; break;
                case 3: cloud.victims[1].high = 1; break;
                case 4: cloud.age = 1; break;
                case 5: cloud.effects.clear(); break;
                }
                require(!saving_format(c), "reject impossible cloud histories before writing");
            }
            e = original_entity;
            require(encode_column(level, 55) == original, "unrelated columns still use their earlier encoding");
        }
    }
}

CIRCUIT_TEST("husk and wither skeleton checkpoint marker 169 preserves clocks, gear and species") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        const int protocol = std::string_view(game) == "java-1.21.4" ? 769 : 772;
        for (const auto dimension : level_order) for (const auto kind : {EntityKind::husk, EntityKind::wither_skeleton}) {
            auto c = snapshot(game, EntityKind::endermite);
            auto& level = c.state.level(ow);
            level.dimension = dimension;
            const ChunkKey key{dimension, home.pos};
            auto& e = level.entities.front();
            const auto prior = encode_column(level, 55);
            const auto saved = e;
            e.set_kind(kind);
            const auto plain = encode_column(level, 55);
            require(plain.at(11) == std::byte{169} && plain.at(15) == std::byte{55} &&
                    decode_column(plain, key, 55) == level, "only the extended undead marker");
            for (const auto other : {std::byte{126}, std::byte{129}, std::byte{136}, std::byte{141}}) {
                auto wrong = plain;
                wrong[11] = other;
                require(!decode_column(wrong, key, 55), "legacy markers cannot read new species");
            }
            auto& m = e.undead();
            m.health = 17.25f;
            m.no_gravity = m.persistent = m.left_handed = m.can_pick_up_loot = true;
            m.activity = {{22, 33}, 2.75f, 601, 0, 0, 7, 8, 258};
            m.hurt_time = 5;
            m.player_credit = 91;
            UndeadProfile gear;
            if (kind == EntityKind::husk) {
                auto& z = e.zombie();
                z.baby = z.can_break_doors = true;
                z.in_water_time = 600;
                z.conversion_time = 253;
                gear.reinforcements = .025;
            } else {
                auto& s = e.skeleton();
                s.draw = 17;
                s.sight_ticks = 14;
                gear.equipment[0] = {items::bow, 1};
                gear.equipment[0].components = text(protocol);
            }
            require(m.loadout.set(gear) && e.set_animal_name(text(protocol), true) &&
                    e.set_splash_effects({{0, {{1, 58}}}}), "shared optional state");
            const auto format = saving_format(c).value();
            require(format.husks_and_wither_skeletons && format.undead_effects && format.undead_traits &&
                    !format.zombies && !format.drowned && !format.piglins && !format.skeletons,
                    "only active extensions");
            const auto bytes = storage::encode_checkpoint(c);
            const auto row = encode_column(level, 55);
            const auto loaded = storage::decode_checkpoint(bytes);
            require(loaded == c && storage::encode_checkpoint(*loaded) == bytes && row.at(11) == std::byte{169} &&
                    decode_column(row, key, 55) == level, "hot snapshot and cold column preserve identity and timers");
            e = saved;
            require(encode_column(level, 55) == prior, "old bytes once the new actor leaves");
        }
    }
}

CIRCUIT_TEST("slime checkpoint marker 166 retains landing memory, size and both jump clocks") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        const int protocol = std::string_view(game) == "java-1.21.4" ? 769 : 772;
        for (const auto dimension : level_order) for (const auto kind : {EntityKind::slime, EntityKind::magma_cube}) {
            auto c = snapshot(game, EntityKind::endermite);
            auto& level = c.state.level(ow);
            level.dimension = dimension;
            const ChunkKey key{dimension, home.pos};
            auto& e = level.entities.front();
            const auto prior = encode_column(level, 55);
            const auto saved = e;
            e.set_kind(kind);
            const auto plain = encode_column(level, 55);
            require(plain.at(11) == std::byte{166} && plain.at(15) == std::byte{55} &&
                    decode_column(plain, key, 55) == level, "only the size-aware actor claims a marker");
            for (const auto other : {std::byte{155}, std::byte{160}, std::byte{161}}) {
                auto wrong = plain;
                wrong[11] = other;
                require(!decode_column(wrong, key, 55), "foreign kind marker");
            }
            auto& m = e.mob();
            e.tick_count = 400;
            m.slime = {127, 29, 99, true};
            if (kind == EntityKind::magma_cube) m.slime.jump_delay = 116;
            m.no_gravity = m.silent = m.persistent = m.left_handed = m.glowing = true;
            m.follow_bonus = -.07;
            m.yaw = -15.5f;
            m.pitch = -3.25f;
            m.head_yaw = 3.5f;
            m.health = 1023.75f;
            m.hurt_time = 8;
            m.player_credit = 62;
            m.activity.last_hit = 2.25f;
            m.victim = {17, 83};
            m.tags = *EntityTags::make({"pool", "cave"});
            require(e.set_animal_name(text(protocol), true) && e.set_splash_effects({{0, {{1, 58}}}}),
                    "name and effect siblings");
            const auto layout = saving_format(c);
            require(layout && layout->slimes && !layout->iron_golems && !layout->silverfish && !layout->spiders &&
                    !layout->creepers && layout->animal_names && layout->projectile_tags && layout->splash_effects,
                    "optional markers remain separate");
            const auto image = storage::encode_checkpoint(c);
            const auto row = encode_column(level, 55);
            const auto loaded = storage::decode_checkpoint(image);
            require(loaded == c && storage::encode_checkpoint(*loaded) == image &&
                    row.at(11) == std::byte{166} && decode_column(row, key, 55) == level, "column and global clocks");
            const auto pose = wire::Writer{}.f32(-15.5f).f32(-3.25f).f32(3.5f).f32(m.health).take();
            const auto offset = std::ranges::search(row, pose);
            require(!offset.empty() && offset.begin() - row.begin() >= 3, "slime pose");
            for (int distance : {1, 2, 3}) {
                auto bad = row;
                bad[(offset.begin() - row.begin()) - distance] = distance == 3 ? std::byte{128} : std::byte{255};
                require(!decode_column(bad, key, 55), "zero multiplier and jump overflows");
            }
            auto incompatible = c;
            incompatible.rules_id = player_rules;
            require(!saving_format(incompatible), "v15 only");
            e = saved;
            require(encode_column(level, 55) == prior, "no trace of absent slime marker");
        }
    }
}

CIRCUIT_TEST("ground mob markers 160 and 161 retain anger or call timers beside earlier optional fields") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        const int protocol = std::string_view(game) == "java-1.21.4" ? 769 : 772;
        for (const auto dimension : level_order) for (const auto kind : {EntityKind::silverfish, EntityKind::iron_golem}) {
            auto c = snapshot(game, EntityKind::endermite);
            auto& level = c.state.level(ow);
            level.dimension = dimension;
            const ChunkKey key{dimension, home.pos};
            auto& e = level.entities.front();
            e.set_kind(EntityKind::spider);
            const auto old = e;
            const auto earlier = encode_column(level, 55);
            const bool iron = kind == EntityKind::iron_golem;
            const auto version = iron ? std::byte{161} : std::byte{160};
            e.set_kind(kind);
            const auto plain = encode_column(level, 55);
            require(plain.at(11) == version && plain.at(15) == std::byte{55} &&
                    decode_column(plain, key, 55) == level, "only the present species claims a marker");
            for (const auto other : {std::byte{155}, std::byte{160}, std::byte{161}}) {
                if (other == version) continue;
                auto wrong = plain;
                wrong[11] = other;
                require(!decode_column(wrong, key, 55), "foreign kind marker");
            }
            auto& m = e.mob();
            e.own_random = 0x7322f9b11137ULL;
            e.tick_count = 400;
            e.air = -19;
            e.frozen_ticks = 55;
            e.contact = {CreatureDrag::powder_snow, true};
            m.no_gravity = m.left_handed = m.persistent = m.silent = m.glowing = true;
            m.yaw = -15.5f;
            m.pitch = -3.25f;
            m.head_yaw = 3.5f;
            m.follow_bonus = -.07;
            m.health -= .25f;
            m.hurt_time = 8;
            m.player_credit = 62;
            m.activity.last_hit = 2.25f;
            m.activity.attack_delay = 19;
            m.activity.idle_ticks = 420;
            m.activity.arrow_fire = 77;
            m.tags = *EntityTags::make({"below", "iron gate"});
            if (iron) {
                m.activity.target = m.angry_at = {14, 33};
                m.anger_time = 701;
                m.activity.waypoint = 2;
            } else {
                m.wake_ticks = 19;
                m.victim = {14, 983};
            }
            if (protocol == 772)
                require(e.set_animal_attacker({{4, 8}, 362, 373, 0, true, true, false}), "attacker clocks");
            require(e.set_animal_name(text(protocol), true) && e.set_splash_effects({{0, {{1, 58}}}}),
                    "name and effect siblings");
            const auto layout = saving_format(c);
            require(layout && layout->iron_golems == iron && layout->silverfish != iron && !layout->spiders &&
                    !layout->creepers && layout->animal_attacker == (protocol == 772) &&
                    layout->animal_names && layout->projectile_tags && layout->splash_effects &&
                    !layout->creature_contact, "contact is inline and extras use their historical markers");
            const auto image = storage::encode_checkpoint(c);
            const auto row = encode_column(level, 55);
            const auto loaded = storage::decode_checkpoint(image);
            require(loaded == c && storage::encode_checkpoint(*loaded) == image &&
                    row.at(11) == version && row.at(15) == std::byte{134} &&
                    decode_column(row, key, 55) == level, "checkpoint and isolated column agree");
            const auto pose = wire::Writer{}.f32(-15.5f).f32(-3.25f).f32(3.5f).f32(m.health).take();
            const auto offset = std::ranges::search(row, pose);
            require(!offset.empty() && offset.begin() - row.begin() >= 20, "ground actor pose");
            for (int relative : {iron ? -20 : -19, iron ? -18 : -1, 12, 16}) {
                auto bad = row;
                bad[(offset.begin() - row.begin()) + relative] = std::byte{255};
                require(!decode_column(bad, key, 55), "reserved flags, overlong timer, invalid health or hurt clock");
            }
            circuit::test::MemoryFilesystem fs;
            const storage::Path root{"/ground-mobs"};
            storage::WorldDirectory(fs, root, game, c.rules_id, ns).checkpoint_columns(c).value();
            auto disk = fs.crashed();
            const auto recovered = storage::WorldDirectory(disk, root, game, c.rules_id, ns).recover().value().value();
            require(recovered.notes.empty() && recovered.checkpoint == c, "crash recovery keeps target identities");
            auto incompatible = c;
            incompatible.rules_id = player_rules;
            require(!saving_format(incompatible), "v15 only");
            if (iron) {
                m.angry_at = {};
                m.anger_time = 0;
                m.activity.target = {};
                m.activity.waypoint = 0;
                m.player_created = true;
                m.victim = {3, 5};
                require(decode_column(encode_column(level, 55), key, 55) == level, "built golem hunting a non-player");
            }
            m.wake_ticks = 21;
            require(!saving_format(c), "timer incompatible with either actor");
            e = old;
            require(encode_column(level, 55) == earlier, "an empty extension preserves the older record");
        }
    }
}

CIRCUIT_TEST("spider checkpoint marker 155 preserves climbing, targeting and cooldowns in every dimension") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        const int protocol = std::string_view(game) == "java-1.21.4" ? 769 : 772;
        for (const auto dimension : level_order) for (const auto kind : {EntityKind::spider, EntityKind::cave_spider}) {
            auto c = snapshot(game, EntityKind::endermite);
            auto& level = c.state.level(ow);
            level.dimension = dimension;
            const ChunkKey key{dimension, home.pos};
            auto& e = level.entities.front();
            e.set_kind(EntityKind::creeper);
            const auto earlier = encode_column(level, 55);
            const auto old = e;
            e.set_kind(kind);
            const auto plain = encode_column(level, 55);
            require(plain.at(11) == std::byte{155} && plain.at(15) == std::byte{55} &&
                    decode_column(plain, key, 55) == level, "no synthetic creeper or environment markers");
            auto& mob = e.spider();
            e.own_random = 0x7322f9b11137ULL;
            e.tick_count = 400;
            e.air = -19;
            e.frozen_ticks = 55;
            e.contact = {CreatureDrag::powder_snow, true};
            mob.no_gravity = mob.left_handed = mob.persistent = true;
            mob.silent = mob.glowing = mob.climbing = true;
            mob.yaw = -15.5f;
            mob.pitch = -3.25f;
            mob.head_yaw = 3.5f;
            mob.follow_bonus = -.07;
            mob.health = 9.75f;
            mob.hurt_time = 8;
            mob.player_credit = 62;
            mob.activity.target = {14, 33};
            mob.activity.last_hit = 2.25f;
            mob.activity.attack_delay = 19;
            mob.activity.idle_ticks = 420;
            mob.activity.waypoint = 2;
            mob.activity.arrow_fire = 77;
            mob.tags = *EntityTags::make({"thread", "panel 2"});
            if (protocol == 772)
                require(e.set_animal_attacker({{4, 8}, 362, 373, 0, true, true, false}), "attacker clocks");
            require(e.set_animal_name(text(protocol), true) && e.set_splash_effects({{0, {{1, 58}}}}),
                    "display and effect are independent");
            const auto layout = saving_format(c);
            require(layout && layout->spiders && !layout->creepers && !layout->endermites &&
                    layout->animal_attacker == (protocol == 772) && layout->animal_names &&
                    layout->projectile_tags && layout->splash_effects && !layout->creature_contact,
                    "sparse attachments keep their existing markers");
            const auto image = storage::encode_checkpoint(c);
            const auto row = encode_column(level, 55);
            const auto loaded = storage::decode_checkpoint(image);
            require(loaded == c && storage::encode_checkpoint(*loaded) == image &&
                    row.at(11) == std::byte{155} && row.at(15) == std::byte{134} &&
                    decode_column(row, key, 55) == level, "full snapshot and column preserve the same spider");
            const auto needle = wire::Writer{}.u16(478).f32(-15.5f).f32(-3.25f).f32(3.5f).f32(9.75f).take();
            const auto at = std::ranges::search(row, needle);
            require(!at.empty(), "pose follows the nine explicit flags");
            for (auto offset : {0, 14, 18}) {
                auto bad = row;
                bad[(at.begin() - row.begin()) + offset] = std::byte{255};
                require(!decode_column(bad, key, 55), "reserved bits, nonfinite health and excessive injury");
            }
            auto corrupt = plain;
            corrupt[11] = std::byte{147};
            require(!decode_column(corrupt, key, 55), "a creeper marker alone cannot admit a spider");
            circuit::test::MemoryFilesystem fs;
            const storage::Path root{"/spider-world"};
            storage::WorldDirectory(fs, root, game, c.rules_id, ns).checkpoint_columns(c).value();
            auto disk = fs.crashed();
            auto recovered = storage::WorldDirectory(disk, root, game, c.rules_id, ns).recover().value().value();
            require(recovered.notes.empty() && recovered.checkpoint == c, "crash recovery preserves active climbing");
            auto incompatible = c;
            incompatible.rules_id = player_rules;
            require(!saving_format(incompatible), "a marker cannot enable an older rule set");
            mob.activity.attack_delay = 21;
            require(!saving_format(c), "unrepresentable attack cooldown");
            e = old;
            require(encode_column(level, 55) == earlier, "creepers still select their original layout");
        }
    }
}

CIRCUIT_TEST("creeper marker 147 preserves charged progress and independently attached metadata") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        const int protocol = std::string_view(game) == "java-1.21.4" ? 769 : 772;
        for (const auto dimension : level_order) {
            auto c = snapshot(game, EntityKind::endermite);
            auto& level = c.state.level(ow);
            level.dimension = dimension;
            const ChunkKey key{dimension, home.pos};
            const auto earlier = encode_column(level, 55);
            auto& e = level.entities.front();
            const auto old = e;
            e.set_kind(EntityKind::creeper);
            const auto plain = encode_column(level, 55);
            require(plain.at(11) == std::byte{147} && plain.at(15) == std::byte{55} &&
                    decode_column(plain, key, 55) == level, "only a creeper body");
            auto& mob = e.creeper();
            mob.fuse = -1;
            require(decode_column(encode_column(level, 55), key, 55) == level,
                    "the signed fuse remains distinct from 65535");
            e.own_random = 0x7322f9b11137ULL;
            e.tick_count = 400;
            e.air = -19;
            e.frozen_ticks = 55;
            e.contact = {CreatureDrag::powder_snow, true};
            mob.no_gravity = mob.left_handed = mob.persistent = true;
            mob.silent = mob.glowing = mob.powered = mob.ignited = true;
            mob.fuse = 71;
            mob.swell = 51;
            mob.swell_dir = 1;
            mob.explosion_radius = 6;
            mob.yaw = -15.5f;
            mob.pitch = -3.25f;
            mob.head_yaw = 3.5f;
            mob.follow_bonus = -.07;
            mob.health = 17.75f;
            mob.hurt_time = 8;
            mob.player_credit = 62;
            mob.activity.target = {14, 33};
            mob.activity.last_hit = 2.25f;
            mob.activity.idle_ticks = 420;
            mob.activity.waypoint = 2;
            mob.activity.arrow_fire = 77;
            mob.tags = *EntityTags::make({"charged", "panel 2"});
            if (protocol == 772)
                require(e.set_animal_attacker({{4, 8}, 362, 373, 0, true, true, false}), "attacker clocks");
            require(e.set_animal_name(text(protocol), true) && e.set_splash_effects({{0, {{1, 58}}}}),
                    "display and effect are independent");
            const auto layout = saving_format(c);
            require(layout && layout->creepers && !layout->fish && !layout->endermites &&
                    layout->animal_attacker == (protocol == 772) && layout->animal_names &&
                    layout->projectile_tags && layout->splash_effects && !layout->creature_contact,
                    "no redundant extensions");
            const auto image = storage::encode_checkpoint(c);
            const auto row = encode_column(level, 55);
            const auto loaded = storage::decode_checkpoint(image);
            require(loaded == c && storage::encode_checkpoint(*loaded) == image &&
                    row.at(11) == std::byte{147} && row.at(15) == std::byte{134} &&
                    decode_column(row, key, 55) == level, "column and full snapshot use the same payload");
            const auto needle = wire::Writer{}.u16(71).u16(51).u8(6).f32(-15.5f).f32(-3.25f).take();
            const auto at = std::ranges::search(row, needle);
            require(!at.empty(), "progress and radius precede the pose");
            for (const auto offset : {-2, 2, 4}) {
                auto bad = row;
                bad[(at.begin() - row.begin()) + offset] = std::byte{255};
                require(!decode_column(bad, key, 55), "reserved bits, impossible progress or excessive radius");
            }
            auto corrupt = plain;
            corrupt[11] = std::byte{142};
            require(!decode_column(corrupt, key, 55), "a fish marker cannot admit the new body");
            circuit::test::MemoryFilesystem fs;
            const storage::Path root{"/creeper-world"};
            storage::WorldDirectory(fs, root, game, c.rules_id, ns).checkpoint_columns(c).value();
            auto disk = fs.crashed();
            auto recovered = storage::WorldDirectory(disk, root, game, c.rules_id, ns).recover().value().value();
            require(recovered.notes.empty() && recovered.checkpoint == c, "crash recovery preserves the live fuse");
            auto incompatible = c;
            incompatible.rules_id = player_rules;
            require(!saving_format(incompatible), "a marker cannot enable an old rule set");
            mob.swell = mob.fuse;
            require(!saving_format(c), "finished explosions cannot survive in a checkpoint");
            e = old;
            require(encode_column(level, 55) == earlier, "the prior body still has its original bytes");
        }
    }
}

CIRCUIT_TEST("fish marker 142 retains all species in snapshots, columns and crash recovery") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        const int protocol = std::string_view(game) == "java-1.21.4" ? 769 : 772;
        for (const auto dimension : level_order) for (const auto kind : {
                EntityKind::cod, EntityKind::salmon, EntityKind::tropical_fish, EntityKind::pufferfish}) {
            auto c = snapshot(game, EntityKind::endermite);
            auto& level = c.state.level(ow);
            level.dimension = dimension;
            const ChunkKey key{dimension, home.pos};
            auto& e = level.entities.front();
            const auto old = e;
            const auto baseline = encode_column(level, 55);
            e.set_kind(kind);
            e.own_random = 0x879860544832ULL;
            e.fish().fire = -1;
            if (protocol == 769) {
                require(decode_column(encode_column(level, 55), key, 55) == level &&
                        storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "negative fire survives in 769");
            } else {
                require(!saving_format(c), "772 cannot store the 769 fire reset");
            }
            e.fish().fire = 0;
            const auto plain = encode_column(level, 55);
            require(plain.at(11) == std::byte{142} && plain.at(15) == std::byte{55} &&
                    decode_column(plain, key, 55) == level, "species marker alone");
            auto& f = e.fish();
            f.from_bucket = f.no_gravity = f.left_handed = f.glowing = true;
            f.no_ai = kind != EntityKind::pufferfish;
            f.silent = f.persistent = f.invulnerable = true;
            f.yaw = 34.625f;
            f.pitch = -12.25f;
            f.head_yaw = 121.25f;
            f.health = 1.75f;
            f.last_hit = 1.25f;
            f.fire = 290;
            f.idle_ticks = 421;
            f.player_credit = 60;
            f.hurt_time = 9;
            f.follow_bonus = -.0132654;
            if (kind == EntityKind::salmon) f.variant = 2;
            if (kind == EntityKind::tropical_fish) f.variant = protocol == 769 ? -1 : 0x0f0f0501;
            if (kind == EntityKind::pufferfish) {
                f.puff = 2;
                f.deflate_ticks = 23;
            }
            e.air = -19;
            e.frozen_ticks = 7;
            e.contact = {CreatureDrag::powder_snow, true};
            require(e.set_animal_name(text(protocol), true) && e.set_splash_effects({{0, {{1, 58}}}}),
                    "independent display and effect");
            const auto layout = saving_format(c);
            require(layout && layout->fish && layout->animal_names && layout->splash_effects &&
                    !layout->endermites && !layout->animals && !layout->player_credit &&
                    !layout->creature_air && !layout->creature_contact && !layout->creature_frost,
                    "fish own their injury and environment fields");
            const auto image = storage::encode_checkpoint(c);
            const auto row = encode_column(level, 55);
            require(row.at(11) == std::byte{142} && row.at(15) == std::byte{120} &&
                    row.at(19) == std::byte{112} && row.at(23) == std::byte{55}, "only relevant extensions");
            const auto loaded = storage::decode_checkpoint(image);
            require(loaded == c && storage::encode_checkpoint(*loaded) == image &&
                    decode_column(row, key, 55) == level, "lossless snapshot and column");
            const auto needle = wire::Writer{}.f32(1.75f).f32(1.25f).u16(290).u16(421)
                .u8(9).u8(0).u8(60).u8(0).i32(-19).i32(7).u8(6).take();
            const auto at = std::ranges::search(row, needle);
            require(!at.empty(), "fixed clocks precede the species fields");
            const auto start = at.begin() - row.begin();
            for (auto offset : {12, 13, 14, 15, 24}) {
                auto bad = row;
                bad[start + offset] = std::byte{255};
                require(!decode_column(bad, key, 55), "invalid injury or environment field");
            }
            if (kind == EntityKind::pufferfish || kind == EntityKind::salmon) {
                auto bad = row;
                bad[start + 25] = std::byte{255};
                require(!decode_column(bad, key, 55), "bad inflation stage or salmon size");
            }
            auto mask = row;
            mask[11] = std::byte{141};
            require(!decode_column(mask, key, 55), "an earlier creature marker cannot enable fish");
            circuit::test::MemoryFilesystem fs;
            const storage::Path root{"/fish-world"};
            storage::WorldDirectory(fs, root, game, c.rules_id, ns).checkpoint_columns(c).value();
            auto disk = fs.crashed();
            auto restored = storage::WorldDirectory(disk, root, game, c.rules_id, ns).recover().value().value();
            require(restored.notes.empty() && restored.checkpoint == c, "durable cold fish");
            f.speed_attribute = true;
            f.zero_chances = protocol == 769;
            f.tags = EntityTags::make({"shoal", "fish 7"}).value();
            const auto tagged = encode_column(level, 55);
            require(tagged.at(11) == std::byte{142} && tagged.at(15) == std::byte{134} &&
                    decode_column(tagged, key, 55) == level && storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,
                    "native tags coexist with the release-specific profile and name");
            if (protocol == 772) {
                f.zero_chances = true;
                require(!saving_format(c), "legacy empty equipment chances require 769");
                f.zero_chances = false;
            }
            auto incompatible = c;
            incompatible.rules_id = player_rules;
            require(!saving_format(incompatible), "v15 is required");
            if (protocol == 772 && kind == EntityKind::tropical_fish) {
                e.fish().variant = -1;
                require(!saving_format(c), "no old raw pattern in a 772 world");
            }
            e = old;
            require(encode_column(level, 55) == baseline, "old records retain their bytes");
        }
    }
}

CIRCUIT_TEST("fish attacker records retain the player and mob clocks when credit expires or the fish dies") {
    auto c = snapshot("java-1.21.8", EntityKind::endermite);
    auto& level = c.state.level(ow);
    auto& e = level.entities.front();
    e.set_kind(EntityKind::cod);
    e.tick_count = 400;
    auto& fish = e.fish();
    fish.health = 1.f;
    fish.player_credit = 62;
    const auto bare = e;
    const AnimalAttacker memory{{4, 8}, 362, 373, 0, true, true, false};
    require(e.set_animal_attacker(memory) && e != bare, "owner counts in equality");
    const auto previous = e;
    auto invalid = memory;
    ++invalid.player_stamp;
    require(!e.set_animal_attacker(invalid) && e == previous, "the player stamp must agree with credit");
    require(e.set_animal_name(text(772), true) && e != previous, "display counts in equality");
    const auto named = e;
    require(e.set_splash_effects({{0, {{0, 35}}}}) && e != named, "effect layers count in equality");
    auto loaded = storage::decode_checkpoint(storage::encode_checkpoint(c));
    require(loaded && *loaded == c && loaded->state.level(ow).entities.front().animal_attacker() == memory,
            "both clocks on a wounded fish");
    fish.health = 0;
    fish.player_credit = 0;
    fish.death_time = 5;
    const auto row = encode_column(level, 55);
    require(row.at(11) == std::byte{142} && row.at(15) == std::byte{120} && row.at(19) == std::byte{117} &&
            decode_column(row, home, 55) == level, "a dead fish keeps the identity without renewed experience");
    require(e.set_animal_name({}, false) && e.set_splash_effects({}), "clear unrelated sparse state");
    c.bundle_id = "java-1.21.4";
    require(!saving_format(c), "769 has no persistent player reference");
    c.bundle_id = "java-1.21.8";
    e.tick_count = 0;
    const AnimalAttacker incoming{{4, 8}, 0, -3, 645, true, true, true};
    require(e.set_animal_attacker(incoming) && storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,
            "the previous clock survives untouched imports");
}


CIRCUIT_TEST("marker 117 separates a live 769 attacker from native 772 references and imported timestamps") {
    const auto& older = **BundleRegistry::select_for_replay("java-1.21.4", portal_rules);
    const auto& newer = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    auto make = [&](bool legacy) {
        auto c = snapshot(legacy ? "java-1.21.4" : "java-1.21.8", EntityKind::endermite);
        auto& e = c.state.level(ow).entities.front();
        e.tick_count = 400;
        e.endermite().player_credit = 62;
        const AnimalAttacker record{{4, 8}, 362, 362, 0, true, true, false, legacy};
        require(e.set_animal_attacker(record), "a joint live reference");
        const auto& match = legacy ? older : newer;
        const auto& other = legacy ? newer : older;
        require(e.supports_animal_attacker(match) && !e.supports_animal_attacker(other),
                "a marked player reference belongs to exactly one protocol");
        require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "native recovery preserves both clocks");
        circuit::test::MemoryFilesystem fs;
        const storage::Path path{"/source"};
        storage::WorldDirectory(fs, path, c.bundle_id, c.rules_id, ns).checkpoint_columns(c).value();
        auto disk = fs.crashed();
        const auto recovered = storage::WorldDirectory(disk, path, c.bundle_id, c.rules_id, ns).recover().value().value();
        require(recovered.notes.empty() && recovered.checkpoint == c, "the split checkpoint keeps the active source");
        auto wrong = c;
        wrong.bundle_id = legacy ? "java-1.21.8" : "java-1.21.4";
        require(!saving_format(wrong), "no implicit source upgrade or downgrade");
        auto resumed = e;
        restart_entity_clock(resumed, match);
        const auto live = resumed.animal_attacker();
        if (legacy) {
            require(!resumed.endermite().player_credit && live == AnimalAttacker{.mob_stamp = 362},
                    "a real 769 reload keeps only HurtByTimestamp");
        } else {
            require(resumed.endermite().player_credit == 62 && live.owner == record.owner &&
                    live.remaining(0) == 62 && live.elapsed(0) == -38, "both 772 references survive the reload");
        }
        return c;
    };
    const auto active = make(true);
    const auto ordinary = make(false);
    require(digest(active.state) != digest(ordinary.state), "the two active reference types have distinct digests");
    const auto& level = active.state.level(ow);
    const auto column = encode_column(level, 55);
    require(decode_column(column, home, 55) == level, "column round trip");
    const auto payload = wire::Writer{}.u8(27).uuid({4, 8}).i32(362).i32(362).take();
    const auto found = std::ranges::search(column, payload);
    require(!found.empty(), "bit four accompanies both UUID and clocks");
    const auto offset = found.begin() - column.begin();
    auto old = column;
    old[offset] = std::byte{11};
    require(old == encode_column(ordinary.state.level(ow), 55), "the ordinary 772 layout keeps all original bytes");
    for (auto flags : {16, 17, 18, 19, 23, 24, 25, 26, 31, 32, 59}) {
        auto bad = column;
        bad[offset] = static_cast<std::byte>(flags);
        require(!decode_column(bad, home, 55), "a live flag requires a pair of clocks with no load or reserved bits");
    }
    auto no_id = column;
    std::fill_n(no_id.begin() + offset + 1, 16, std::byte{});
    require(!decode_column(no_id, home, 55), "the live owner cannot be the zero UUID");
    auto skew = column;
    skew[offset + 24] ^= std::byte{1};
    require(!decode_column(skew, home, 55), "a live 769 memory cannot describe two attack times");
    auto bad = level.entities.front();
    auto loaded = bad.animal_attacker();
    loaded.loading = true;
    require(!bad.set_animal_attacker(loaded) && bad == level.entities.front(), "reject invalid provenance atomically");
}

CIRCUIT_TEST("ground roaming marker 158 survives warm recovery and clears on actual unload") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        for (auto kind : {EntityKind::endermite, EntityKind::zombie, EntityKind::drowned,
                          EntityKind::zombified_piglin, EntityKind::skeleton, EntityKind::stray,
                          EntityKind::bogged, EntityKind::creeper, EntityKind::spider, EntityKind::cave_spider}) {
            auto c = snapshot(game, EntityKind::endermite);
            auto& level = c.state.level(ow);
            auto& e = level.entities.front();
            e.set_kind(kind);
            e.tick_count = 10;
            const auto bare = storage::encode_checkpoint(c);
            const auto old = encode_column(level, 55);
            const auto hash = digest(c.state);
            const GroundRoam trip{{-8, 67, 2}, 0xfffffff8u, 3};
            require(e.set_ground_roam(trip) && digest(c.state) != hash && saving_format(c)->ground_roams,
                    "unsigned elapsed age survives wrap");
            const auto image = storage::encode_checkpoint(c);
            const auto row = encode_column(level, 55);
            const auto loaded = storage::decode_checkpoint(image);
            require(row.at(11) == std::byte{158} && decode_column(row, home, 55) == level &&
                    loaded == c && storage::encode_checkpoint(*loaded) == image, "active goals are exact");
            const auto needle = wire::Writer{}.boolean(true).i32(-8).i32(67).i32(2).i32(-8).u8(3).take();
            const auto at = std::ranges::search(row, needle);
            require(!at.empty(), "explicit presence, goal, start, heading");
            for (const int offset : {0, 5, 13, 17}) {
                auto bad = row;
                bad[(at.begin() - row.begin()) + offset] = offset != 17 ? std::byte{55} :
                    kind == EntityKind::zombie ? std::byte{17} : std::byte{5}; // five beats at a door
                require(!decode_column(bad, home, 55), "invalid presence, height, age or step");
            }
            if (kind == EntityKind::spider) {
                circuit::test::MemoryFilesystem fs;
                const storage::Path root{"/ground-roam"};
                storage::WorldDirectory(fs, root, game, c.rules_id, ns).checkpoint_columns(c).value();
                auto disk = fs.crashed();
                auto restored = storage::WorldDirectory(disk, root, game, c.rules_id, ns).recover().value().value();
                require(restored.checkpoint == c && restored.notes.empty(), "crash recovery keeps the active trip");
            }
            auto cold = e;
            restart_entity_clock(cold, bundle);
            require(!cold.ground_roam() && cold.tick_count == 0 && e.ground_roam() == trip,
                    "true unload cancels only the unloaded actor's trip");
            auto incompatible = c;
            incompatible.rules_id = player_rules;
            require(!saving_format(incompatible), "the marker cannot enable an earlier rule set");
            auto bad = trip;
            bad.started = e.tick_count - GroundRoam::limit - 1u;
            require(!e.set_ground_roam(bad) && e.ground_roam() == trip, "expired update is transactional");
            require(e.set_ground_roam({}) && encode_column(level, 55) == old &&
                    storage::encode_checkpoint(c) == bare && digest(c.state) == hash, "idle actors keep old bytes");
        }
    }
    Entity cod{EntityKind::cod};
    require(!cod.set_ground_roam(GroundRoam{}), "fish do not accept a land route");
}


CIRCUIT_TEST("marker 328 keeps the doors that a creature means to close until its column is unloaded") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        for (auto kind : {EntityKind::villager, EntityKind::piglin, EntityKind::piglin_brute, EntityKind::vindicator}) {
            auto c = snapshot(game, EntityKind::endermite);
            auto& level = c.state.level(ow);
            auto& e = level.entities.front();
            e.set_kind(kind);
            e.tick_count = 10;
            const auto bare = storage::encode_checkpoint(c);
            const auto old = encode_column(level, 55);
            const auto hash = digest(c.state);
            auto& mind = kind == EntityKind::villager ? e.edit_resident().doors : e.mob().edit_equipped().doors;
            mind = {.ahead = BlockPos{-8, 67, 2}, .wait = 20, .doors = {BlockPos{-9, 67, 2}, BlockPos{-8, 67, 2}}};
            require(digest(c.state) != hash && saving_format(c)->open_doors, "doors in mind count");
            const auto image = storage::encode_checkpoint(c);
            const auto row = encode_column(level, 55);
            const auto loaded = storage::decode_checkpoint(image);
            require(row.at(10) == std::byte{1} && row.at(11) == std::byte{72} && decode_column(row, home, 55) == level &&
                    loaded == c && storage::encode_checkpoint(*loaded) == image, "they are exact");
            const auto needle = wire::Writer{}.u8(3).u8(20).i32(-8).i32(67).i32(2).i32(-9).i32(67).i32(2).i32(-8).i32(67).i32(2).take();
            const auto at = std::ranges::search(row, needle);
            require(!at.empty(), "the number of doors, the turns, the cell ahead and the doors");
            const auto changed = [&](std::size_t offset, int value) {
                auto bad = row;
                bad[(at.begin() - row.begin()) + offset] = static_cast<std::byte>(value);
                return decode_column(bad, home, 55).has_value();
            };
            require(!changed(0, 4) && !changed(1, 0) && !changed(1, 21), "a third door, no turns or too many");
            require(!changed(2, 127) && !changed(6, 127) && !changed(14, 127) && !changed(18, 127), "a cell outside of the world");
            require(!changed(17, 248), "the same door twice");
            auto cold = e;
            restart_entity_clock(cold, bundle);
            require((kind == EntityKind::villager ? cold.resident().doors : cold.mob().equipped().doors).empty(), "an unload forgets them");
            auto incompatible = c;
            incompatible.rules_id = player_rules;
            require(!saving_format(incompatible), "the marker cannot enable an earlier rule set");
            mind = {};
            require(encode_column(level, 55) == old && storage::encode_checkpoint(c) == bare && digest(c.state) == hash,
                    "without doors the bytes stay as they were");
        }
    }
}

CIRCUIT_TEST("enderman marker 173 isolates pending gaze from carried block and cold clocks") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dim : level_order) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        auto c = snapshot(game, EntityKind::endermite);
        auto& level = c.state.level(ow);
        level.dimension = dim;
        auto& e = level.entities.front();
        e.set_kind(EntityKind::enderman);
        auto& m = e.mob();
        m.yaw = -11.f;
        m.pitch = -12.f;
        m.head_yaw = 13.f;
        m.enderman.carried = blocks::stone();
        m.enderman.stared = true;
        m.enderman.gaze_ticks = 4;
        m.activity.target = {81, 82};
        m.hurt_time = 7;
        m.activity.last_hit = 1.f;
        const auto row = encode_column(level, 55);
        const ChunkKey key{dim, home.pos};
        require(row.at(11) == std::byte{173} && decode_column(row, key, 55) == level, "warm record");
        const auto pose = wire::Writer{}.f32(-11.f).f32(-12.f).f32(13.f).f32(m.health).take();
        const auto offset = std::ranges::search(row, pose);
        require(!offset.empty() && offset.begin() != row.begin(), "pose follows the enderman state");
        for (auto bits : {4, 44, 64, 128, 255}) {
            auto broken = row;
            broken[(offset.begin() - row.begin()) - 1] = static_cast<std::byte>(bits);
            require(!decode_column(broken, key, 55), "mixed, overlong or reserved visible wound");
        }
        restart_entity_clock(e, bundle);
        require(m.enderman.carried == blocks::stone() && !m.enderman.stared && !m.enderman.gaze_ticks &&
                !m.hurt_time && !m.activity.last_hit && m.enderman.restored_hurt == 7,
                "a true unload retains cargo and visible hurt but clears targeting and protection");
        require(decode_column(encode_column(level, 55), key, 55) == level, "cold record");
    }
}


CIRCUIT_TEST("warden marker 176 separates cold emergence from a hot charge and preserves each suspect") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dim : level_order) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        auto c = snapshot(game, EntityKind::endermite);
        auto& level = c.state.level(ow);
        level.dimension = dim;
        auto& e = level.entities.front();
        e.set_kind(EntityKind::warden);
        auto& state = e.mob().warden.edit();
        state.dig_cooldown = 812;
        state.sniff_cooldown = 124;
        state.projectile_cooldown = 99;
        state.vibration_cooldown = 38;
        state.sonic_cooldown = 40;
        state.touch_cooldown = 20;
        state.suspects = {{{4, 7}, 1}, {{5, 1}, 150}};
        state.pending = vibration::Pending{{vibration::Event::step, {-1.75, 64., 3.5}, {9, 10}}, 4.25f, 21, 0};
        state.visible_anger = 126;
        state.disturbance = {-7, 64, 3};
        state.disturbance_ticks = 33;
        state.action = WardenAction::sonic;
        state.action_ticks = 26;
        const ChunkKey key{dim, home.pos};
        const auto row = encode_column(level, 55);
        require(row.at(11) == std::byte{176} && decode_column(row, key, 55) == level, "hot charge");
        auto broken = row;
        broken.at(11) = std::byte{175};
        require(!decode_column(broken, key, 55), "shriekers cannot stand in for living listeners");
        const auto saved = state;
        restart_entity_clock(e, bundle);
        require(state.suspects == saved.suspects && state.pending == saved.pending &&
                state.action == WardenAction::idle && !state.visible_anger &&
                !state.disturbance_ticks && state.touch_cooldown == 20, "cold hearing survives without attack");
        state.action = WardenAction::emerge;
        state.action_ticks = 77;
        restart_entity_clock(e, bundle);
        require(state.action == WardenAction::emerge && state.action_ticks == 77 &&
                decode_column(encode_column(level, 55), key, 55) == level, "emergence survives a real unload");
    }
}

CIRCUIT_TEST("markers 199 and 200 distinguish a live breeze from both kinds of wind charge") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dim : level_order) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        auto cp = snapshot(game, EntityKind::endermite);
        auto& level = cp.state.level(ow);
        level.dimension = dim;
        auto& e = level.entities.front();
        const ChunkKey key{dim, home.pos};
        e.set_kind(EntityKind::breeze);
        e.mob().follow_bonus = .03;
        e.mob().hurt_time = 7;
        e.mob().activity.last_hit = 2.5f;
        auto& state = e.mob().edit_breeze();
        state.cooled = bundle.protocol == 769;
        state.speed_attribute = state.reversed_attributes = true;
        state.sliding = 15;
        state.shoot_cooldown = 1;
        auto row = encode_column(level, 55);
        require(row.at(11) == std::byte{199} && decode_column(row, key, 55) == level, "keep active slide");
        row.at(11) = std::byte{200};
        require(!decode_column(row, key, 55), "wrong charge marker for a living body");
        restart_entity_clock(e, bundle);
        require(!state.sliding && state.shoot_cooldown == 1 && state.restored_hurt == 7 &&
                !e.mob().hurt_time && !e.mob().activity.last_hit, "reset only the local controller and damage guard");
        state.shoot_cooldown = 0;
        state.inhaling = 11;
        state.landing = BlockPos{-10, 14, -123};
        restart_entity_clock(e, bundle);
        require(state.inhaling == 11 && state.landing == BlockPos{-10, 14, -123} &&
                decode_column(encode_column(level, 55), key, 55) == level, "keep the destination until the next jump");
        for (auto kind : {EntityKind::wind_charge, EntityKind::breeze_wind_charge, EntityKind::llama_spit,
                          EntityKind::wither_skull, EntityKind::shulker_bullet}) {
            e.set_kind(kind);
            e.velocity = {0., .005, -1.5};
            auto& f = e.fireball();
            f.owner = {71, 123};
            f.launched = f.left_owner = true;
            f.fire = bundle.protocol == 769 ? -1 : 0;
            f.acceleration = kind == EntityKind::breeze_wind_charge ? .125 : 0.;
            if (kind == EntityKind::wither_skull) f.power = 1;
            if (kind == EntityKind::shulker_bullet) f.guidance.edit() = {{831, 33}, {-.5, 0, 1.}, 12, 4};
            row = encode_column(level, 55);
            const auto marker = kind == EntityKind::wither_skull || kind == EntityKind::shulker_bullet ? std::byte{255} :
                                kind == EntityKind::llama_spit ? std::byte{233} : std::byte{200};
            require(row.at(11) == marker && decode_column(row, key, 55) == level,
                    "wind identity and acceleration");
            row.at(11) = std::byte{183};
            require(!decode_column(row, key, 55), "a wind charge cannot use a fireball marker");
        }
    }
}

CIRCUIT_TEST("markers 193 and 194 retain a hot drink, chase and courtship independently of cold residency") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dim : level_order)
    for (const auto kind : {EntityKind::witch, EntityKind::cat}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        auto cp = snapshot(game, EntityKind::endermite);
        auto& level = cp.state.level(ow);
        level.dimension = dim;
        auto& e = level.entities.front();
        e.set_kind(kind);
        auto& m = e.mob();
        m.hurt_time = 5;
        m.activity.last_hit = 2.75f;
        m.health = 7.25f;
        const bool witch = kind == EntityKind::witch;
        if (witch) {
            auto& w = m.edit_witch();
            w.can_join_raid = true;
            w.drink = WitchDrink::healing;
            w.remaining = 20;
            w.next_throw = 59;
            w.speed_attribute = true;
            w.cooled = bundle.protocol == 769;
        } else {
            auto& c = m.edit_cat();
            c.profile.owner = PlayerKey{12, 19};
            c.profile.love_cause = PlayerKey{29, 33};
            c.profile.variant = CatVariant::calico;
            c.profile.collar = 8;
            c.profile.in_love = 580;
            c.mate = {76, 200};
            c.courtship = 19;
            c.cooled = bundle.protocol == 769;
        }
        const ChunkKey key{dim, home.pos};
        auto row = encode_column(level, 55);
        require(row.at(11) == (witch ? std::byte{193} : std::byte{194}) &&
                decode_column(row, key, 55) == level, "resume the current action");
        row.at(11) = witch ? std::byte{194} : std::byte{193};
        require(!decode_column(row, key, 55), "reject the other resident layout");
        restart_entity_clock(e, bundle);
        require(!m.hurt_time && !m.activity.last_hit && m.health == 7.25f, "clear damage protection");
        if (witch) {
            const auto& w = m.witch();
            require(w.can_join_raid && w.remaining == 20 && w.drinking() && !w.next_throw && w.restored_hurt == 5,
                    "keep the potion, abandon the target");
        } else {
            const auto& c = m.cat();
            require(!c.courtship && c.mate == circuit::entity::Uuid{} && c.restored_hurt == 5 &&
                    c.profile.owner == PlayerKey{12, 19} && c.profile.in_love == 580 &&
                    c.profile.love_cause == PlayerKey{29, 33}, "the owner and love cause outlive the mate path");
        }
        require(decode_column(encode_column(level, 55), key, 55) == level, "reloaded resident");
        if (witch) m.edit_witch().cooled = true;
        else m.edit_cat().cooled = true;
        require(e.supports_hut_resident(bundle) == (bundle.protocol == 769), "only legacy fire has a negative tick");
    }
}

CIRCUIT_TEST("marker 195 stores a witch potion owner without rewriting existing player throws") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto cp = snapshot(game, EntityKind::endermite);
        auto& level = cp.state.level(ow);
        auto& e = level.entities.front();
        e.set_kind(EntityKind::splash);
        e.splash().thrown = SnowballThrow{{17, 23}, 0, 0, false, {items::splash_potion, 1}};
        const auto original = encode_column(level, 55);
        auto& shot = *e.splash().thrown;
        shot.owner = {};
        shot.launched = true;
        e.splash().set_mob_owner({9, 13});
        auto row = encode_column(level, 55);
        require(row.at(11) == std::byte{195} && decode_column(row, home, 55) == level,
                "a single bottle survives without a co-resident caster");
        row.erase(row.begin() + 8, row.begin() + 12);
        require(!decode_column(row, home, 55), "cannot smuggle the owner into the original layout");
        shot.ownerless = true;
        require(entity_payload_fault(e).has_value(), "no mixed empty and creature ownership");
        e.splash().set_mob_owner({});
        shot.ownerless = shot.launched = false;
        shot.owner = {17, 23};
        require(encode_column(level, 55) == original, "the optional extension clears completely");
    }
}

CIRCUIT_TEST("markers 184 and 185 preserve a hot volley or course without persisting unloaded goals") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dim : level_order)
    for (auto kind : {EntityKind::blaze, EntityKind::ghast}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        auto c = snapshot(game, EntityKind::endermite);
        auto& level = c.state.level(ow);
        level.dimension = dim;
        auto& e = level.entities.front();
        e.set_kind(kind);
        auto& a = e.mob().edit_airborne();
        const bool ghast = kind == EntityKind::ghast;
        e.mob().hurt_time = 7;
        e.mob().activity.last_hit = 1.75f;
        a.speed_attribute = true;
        a.cooled = bundle.protocol == 769;
        if (ghast) {
            a.power = 4;
            a.charge = -40;
            a.destination = Vec3{.125, 63.875, -4.25};
            a.move_delay = 6;
        } else {
            a.volley = 2;
            a.next_shot = 5;
            a.height_delay = 40;
            a.height_offset = -.125f;
        }
        const ChunkKey key{dim, home.pos};
        auto row = encode_column(level, 55);
        require(row.at(11) == (ghast ? std::byte{185} : std::byte{184}) &&
                decode_column(row, key, 55) == level, "resume in mid-flight");
        row.at(11) = ghast ? std::byte{184} : std::byte{185};
        require(!decode_column(row, key, 55), "the two clocks cannot be interchanged");
        restart_entity_clock(e, bundle);
        const auto& restored = e.mob().airborne();
        require(!restored.volley && !restored.next_shot && !restored.height_delay && !restored.height_offset &&
                !restored.destination && !restored.charge && !restored.move_delay && restored.power == (ghast ? 4 : 0) &&
                restored.restored_hurt == 7 && !e.mob().hurt_time && !e.mob().activity.last_hit &&
                restored.speed_attribute && restored.cooled == (bundle.protocol == 769),
                "discard the aerial goal and protection but keep visible hurt, speed, fire and power");
        require(decode_column(encode_column(level, 55), key, 55) == level, "cold flight record");
        auto wrong = e;
        wrong.mob().edit_airborne().cooled = true;
        require(wrong.supports_fire_mob(bundle) == (bundle.protocol == 769), "legacy cooldown only");
        wrong.mob().edit_airborne().restored_hurt = 11;
        require(!wrong.mob().valid(kind), "reject overlong display timer");
        wrong = e;
        wrong.mob().hurt_time = 6;
        wrong.mob().activity.last_hit = 1.f;
        require(!wrong.mob().valid(kind), "damage protection and a restored display timer are exclusive");
    }
}

CIRCUIT_TEST("marker 183 separates hot directional flight from actual column unload") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dim : level_order) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        auto c = snapshot(game, EntityKind::endermite);
        auto& level = c.state.level(ow);
        level.dimension = dim;
        auto& e = level.entities.front();
        const ChunkKey key{dim, home.pos};
        for (auto kind : {EntityKind::small_fireball, EntityKind::fireball, EntityKind::dragon_fireball}) {
            e.set_kind(kind);
            e.tick_count = 2;
            e.velocity = {0., 0., .3460000018179416};
            auto& f = e.fireball();
            f.owner = {7, 14};
            f.launched = f.left_owner = f.in_water = true;
            f.fire = kind == EntityKind::dragon_fireball ? 0 : 20;
            require(e.set_projectile_tags(EntityTags::make({"probe", "cold"}).value()), "flight tags");
            const auto encoded = encode_column(level, 55);
            require(encoded.at(11) == std::byte{183} && decode_column(encoded, key, 55) == level, "hot launch fields");
            auto broken = encoded;
            broken.at(11) = std::byte{180};
            require(!decode_column(broken, key, 55), "directional marker missing");
            auto after = f;
            after.in_water = false;
            restart_entity_clock(e, bundle);
            require(e.tick_count == 0 && e.fireball() == after && e.velocity.z == .3460000018179416 &&
                    (e.velocity.z + f.acceleration) * .95f == .4236999964103102,
                    "first turn after reactivation has no previous water drag");
        }
        e.set_kind(EntityKind::area_effect_cloud);
        e.velocity = {};
        auto& cloud = e.area_cloud();
        cloud.dragon_mode = DragonCloud::impact;
        cloud.age = 25;
        cloud.radius = 3.04f;
        cloud.victims = {{7, 14, 45, true}};
        const auto row = encode_column(level, 55);
        require(row.at(11) == std::byte{183} && decode_column(row, key, 55) == level, "hot reapplication clock");
        restart_entity_clock(e, bundle);
        require(cloud.age == 25 && cloud.radius == 3.04f && cloud.victims.empty(), "cold cloud");
    }
}

CIRCUIT_TEST("native pig recovery validates the sole rider and the boost countdown") {
    namespace riding = circuit::gameplay::detail::mounts;
    namespace boats = circuit::gameplay::detail::boats;
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto cp = snapshot(game, EntityKind::pig);
        auto& level = cp.state.level(ow);
        auto& e = level.entities.front();
        auto& gear = e.animal().pig.edit();
        gear.saddle = {items::saddle, 1};
        gear.drop = std::string_view(game) == "java-1.21.8" ? 2.f : 0.f;
        gear.boost = 575;
        gear.remaining = 39;
        gear.rider = {7, 8};
        auto& owner = cp.state.players.emplace_back();
        owner.player = gear.rider;
        auto& avatar = owner.avatar.emplace();
        avatar.vehicle = e.id;
        avatar.position = riding::seat(e);
        avatar.game_mode = 0;
        level.presences.push_back({owner.player, avatar.position});
        require(boats::valid_links(cp.state) && saving_format(cp).value().pig_rides &&
                storage::decode_checkpoint(storage::encode_checkpoint(cp)) == cp, "live ride and partial boost");
        gear.remaining = 576;
        require(!saving_format(cp), "only the recorded boost can be spent");
        gear.remaining = 0;
        gear.saddle = {};
        require(!saving_format(cp), "missing saddle under driver");
        gear.saddle = {items::saddle, 1};
        level.presences.clear();
        require(!boats::valid_links(cp.state), "an offline rider belongs in a private attachment");
    }
}

CIRCUIT_TEST("native leashes retain both anchor alternatives and unresolved time without changing old records") {
    for (const auto name : {"java-1.21.4", "java-1.21.8"}) {
        auto cp = snapshot(name, EntityKind::cow);
        auto& body = cp.state.level(ow).entities.front();
        const auto plain = storage::encode_checkpoint(cp);
        const auto before = cp;
        Leash pending{.holder = {5, 17}, .missing = 99};
        if (std::string_view(name) == "java-1.21.8") pending.home = BlockPos{-6, 62, 2};
        require(body.set_leash(pending) && body.animal_traits().left_handed, "existing optional animal fields");
        const auto encoded = storage::encode_checkpoint(cp);
        require(encoded != plain && storage::decode_checkpoint(encoded) == cp, "unresolved owner");
        auto traits = body.animal_traits();
        traits.left_handed = false;
        require(body.set_animal_traits(traits) && body.leash() && *body.leash() == pending, "drop last trait");
        traits.left_handed = true;
        require(body.set_animal_traits(traits) && storage::encode_checkpoint(cp) == encoded, "restore trait");
        require(body.set_leash(Leash{.fence = BlockPos{-4, 64, 3}, .fence_age = 100}), "anchor in the same column");
        const auto fence = storage::encode_checkpoint(cp);
        require(fence != encoded && storage::decode_checkpoint(fence) == cp, "fence age without a knot entity");
        require(!body.set_leash(Leash{.holder = {1, 5}, .missing = 101}) &&
                !body.set_leash(Leash{.holder = body.uuid}) && storage::encode_checkpoint(cp) == fence,
                "invalid assignments cannot damage a live link");
        require(body.set_leash({}) && cp == before && storage::encode_checkpoint(cp) == plain,
                "clearing the final leash restores the exact older bytes");
    }
}

CIRCUIT_TEST("snowball owners retain their kind through storage and reject mixed ownership") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto cp = snapshot(version, EntityKind::endermite);
        auto& level = cp.state.level(ow);
        auto& e = level.entities.front();
        e.set_kind(EntityKind::snowball);
        auto& ball = e.snowball();
        auto& flight = ball.thrown.emplace();
        flight.launched = flight.left_owner = true;
        ball.caster = {19, 3};
        auto buf = encode_column(level, 55);
        const auto header = storage::encode_checkpoint(cp);
        require(buf.at(11) == std::byte{0} && buf.at(10) == std::byte{1} && decode_column(buf, home, 55) == level &&
                storage::decode_checkpoint(header) == cp, "marker 256 retains creature ownership");
        buf.at(10) = std::byte{0};
        require(!decode_column(buf, home, 55), "caster requires its marker");
        const auto initial = digest(cp.state);
        ++ball.caster.low;
        require(initial != digest(cp.state), "mob identity participates in the digest");
        flight.owner = {19, 4};
        require(entity_payload_fault(e).has_value(), "not simultaneously a player and a golem");
        ball.thrown.reset();
        require(entity_payload_fault(e).has_value(), "no caster without a flight record");
    }
}

CIRCUIT_TEST("private birds keep their side, held identity and release clock outside the column") {
    for (auto version : {"java-1.21.4","java-1.21.8"}) {
        auto cp = snapshot(version, EntityKind::endermite);
        auto& level = cp.state.level(ow);
        auto& inv = cp.state.players.emplace_back();
        inv.player = {33,34};
        inv.avatar.emplace().position = {-.25,64,.5};
        auto& bird = inv.shoulders.emplace_back(EntityKind::parrot);
        bird.assign_spawn_id({1});
        bird.uuid = {39,41};
        bird.position = inv.avatar->position;
        auto& pet = wildlife::as<wildlife::Parrot>(bird.mob().edit_equipped().profile);
        pet.owner = inv.player;
        pet.variant = 3;
        inv.shoulder_mask = 2;
        inv.shoulder_delay = 12;
        const auto stamp = digest(cp.state);
        const auto raw = storage::encode_checkpoint(cp);
        require(!inv.on_shoulder(false) && inv.on_shoulder(true) == &bird &&
                storage::decode_checkpoint(raw) == cp && saving_format(cp).value().shoulder_birds,
                "right shoulder without a left occupant");
        inv.shoulder_release = true;
        require(stamp != digest(cp.state), "pending dismount is durable");
        inv.shoulder_mask = 3;
        require(!saving_format(cp), "a single bird cannot occupy both shoulders");
        inv.shoulder_mask = 1;
        bird.uuid = level.entities.front().uuid;
        require(!circuit::entity::restore_occupied_uuids(cp.state), "a shoulder UUID cannot also be active");
    }
}

CIRCUIT_TEST("wild actors retain species-specific state in the checkpoint, column and digest") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (unsigned i = 0; i < 21; ++i) {
        auto cp = snapshot(version, EntityKind::endermite);
        auto& level = cp.state.level(ow);
        auto& body = level.entities.front();
        auto kind = static_cast<EntityKind>(std::to_underlying(EntityKind::bat) + i);
        body.set_kind(kind);
        auto& p = body.mob().edit_equipped().profile;
        p.attributes = {GearAttribute::speed};
        const auto initial = digest(cp.state);
        if (kind == EntityKind::bat) wildlife::as<wildlife::Bat>(p).hanging = true;
        else if (kind == EntityKind::wandering_trader)
            wildlife::as<wildlife::WanderingTrader>(p).despawn = 131;
        else p.age = kind == EntityKind::tadpole ? 500 : -700;
        if (kind == EntityKind::wolf) {
            auto& canine = wildlife::as<wildlife::Wolf>(p);
            canine.owner = {17, 59};
            canine.collar = 3;
            canine.tamed_health = true;
            if (std::string_view(version) == "java-1.21.8") canine.voice = 6;
            p.attributes.push_back(GearAttribute::health);
        }
        if (kind == EntityKind::bee) {
            auto& bug = wildlife::as<wildlife::Bee>(p);
            bug.has_hive = true;
            bug.hive = {-82, 90, 16};
            bug.crops = 4;
        }
        if (kind == EntityKind::frog) {
            auto& frog = wildlife::as<wildlife::Frog>(p);
            p.age = 3000;
            frog.pregnant = frog.in_water = true;
            frog.jump_delay = 62;
        }
        if (kind == EntityKind::turtle) {
            auto& turtle = wildlife::as<wildlife::Turtle>(p);
            p.age = 150;
            turtle.egg = true;
            turtle.digging = 101;
            turtle.home = {45, 67, 15};
        }
        if (kind == EntityKind::fox) {
            auto& interaction = body.mob().edit_equipped();
            interaction.profile.age = 0;
            interaction.profile.love = 455;
            interaction.courtship = 43;
            interaction.mate = {637};
        }
        require(initial != digest(cp.state), "wild traits and clocks participate in the digest");
        const auto row = encode_column(level, 55);
        const auto full = storage::encode_checkpoint(cp);
        require(row.at(11) == static_cast<std::byte>(2 + i) && row.at(10) == std::byte{1} &&
                full.at(11) == row.at(11) && full.at(10) == row.at(10) &&
                decode_column(row, home, 55) == level && storage::decode_checkpoint(full) == cp,
                "both bytes of the extended marker and species state");
    }
}

CIRCUIT_TEST("aim records distinguish heads, players, animated shell height and guardian clocks") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto kind : {EntityKind::wither, EntityKind::snow_golem, EntityKind::shulker,
                          EntityKind::guardian, EntityKind::elder_guardian, EntityKind::phantom}) {
            auto cp = snapshot(version, EntityKind::endermite);
            auto& level = cp.state.level(ow);
            auto& e = level.entities.front();
            e.set_kind(kind);
            auto& gear = e.mob().edit_equipped();
            auto& aim = gear.aim.edit();
            aim.target[0] = {{51, 89}, kind != EntityKind::snow_golem};
            aim.delay[0] = 19;
            if (kind == EntityKind::wither) {
                aim.target[1] = {{51, 89}, false};
                aim.delay[1] = 56;
                aim.idle[1] = 9;
                aim.break_delay = 17;
            }
            if (kind == EntityKind::shulker) {
                gear.profile.attributes = {GearAttribute::armor, GearAttribute::speed};
                std::get<ShulkerData>(gear.profile.data) = {5, 0, 3, true};
                aim.opening = .4f;
            }
            if (kind == EntityKind::elder_guardian && std::string_view(version) == "java-1.21.8")
                std::get<ElderHome>(gear.profile.data) = {BlockPos{4, 90, -7}, 9};
            if (kind == EntityKind::phantom) {
                aim.orbit = 136.f;
                aim.radius = 5.f;
                aim.height = -2.f;
                aim.swooping = true;
            }
            const auto hash = digest(cp.state);
            auto row = encode_column(level, 55);
            const auto full = storage::encode_checkpoint(cp);
            const auto expected = static_cast<std::byte>(249 + std::to_underlying(kind) - std::to_underlying(EntityKind::wither));
            require(row.at(11) == expected && full.at(11) == expected && decode_column(row, home, 55) == level &&
                    storage::decode_checkpoint(full) == cp, "flight state survives hot and cold paths");
            row.at(11) = std::byte{244};
            require(!decode_column(row, home, 55), "an older marker cannot introduce a flight record");
            ++aim.delay[0];
            require(hash != digest(cp.state), "clocks affect the world fingerprint");
            aim.opening = 1.05f;
            require(entity_payload_fault(e).has_value(), "invalid shell extent rejected");
        }
    }
}

CIRCUIT_TEST("native raiders retain combat clocks separately from imported raid membership") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        for (auto kind : {EntityKind::pillager, EntityKind::vindicator, EntityKind::evoker,
                          EntityKind::ravager, EntityKind::vex, EntityKind::illusioner}) {
            auto cp = snapshot(version, EntityKind::endermite);
            auto& level = cp.state.level(ow);
            auto& e = level.entities.front();
            e.set_kind(kind);
            auto& a = e.mob().edit_equipped();
            const auto before = digest(cp.state);
            if (kind == EntityKind::vex) {
                auto& v = std::get<VexData>(a.profile.data);
                v.owner = {1, 2};
                v.bound = {-13, 89, 17};
                v.life = 712;
                a.charging = true;
            } else {
                auto& r = std::get<RaiderData>(a.profile.data);
                r.patrol = {-17, 65, 400};
                r.leader = r.patrolling = r.can_join = true;
                r.wave = 4;
                r.raid = 51;
                if (kind == EntityKind::pillager) {
                    a.charging = true;
                    a.charge = 17;
                    a.sight = 5;
                    a.profile.gear[0] = {items::crossbow, 1};
                }
                if (kind == EntityKind::vindicator) r.johnny = true;
                if (kind == EntityKind::ravager) r.stun = 22;
                if (kind == EntityKind::evoker || kind == EntityKind::illusioner) {
                    r.spell = 26;
                    a.warmup = 5;
                    a.casting = kind == EntityKind::evoker ? 2 : 4;
                    a.conjure = 155;
                }
            }
            const auto profile = a.profile;
            auto column = encode_column(level, 55);
            const auto full = storage::encode_checkpoint(cp);
            const auto marker = static_cast<std::byte>(239 + std::to_underlying(kind) - std::to_underlying(EntityKind::pillager));
            require(before != digest(cp.state) && column.at(11) == marker && full.at(11) == marker &&
                    decode_column(column, home, 55) == level && storage::decode_checkpoint(full) == cp,
                    "complete raider body");
            column.at(11) = std::byte{236};
            require(!decode_column(column, home, 55), "a mount marker cannot authorize an illager");
            if (kind == EntityKind::evoker) {
                a.casting = 3;
                require(entity_payload_fault(e).has_value(), "a pending color change needs a sheep");
                a.wool_target = {17, 4};
                const auto selected = digest(cp.state);
                require(storage::decode_checkpoint(storage::encode_checkpoint(cp)) == cp &&
                        decode_column(encode_column(level, 55), home, 55) == level, "hold the selected sheep across restart");
                ++a.wool_target.lo;
                require(digest(cp.state) != selected, "target changes are observable");
            }
            restart_entity_clock(e, bundle);
            require(a.wool_target == PlayerKey{} && a.profile == profile && !a.charge && !a.charging && !a.casting && !a.warmup && !a.conjure &&
                    !a.sight, "restart keeps the durable clocks");
        }
    }
}

CIRCUIT_TEST("a raider keeps the pause between its shots under marker 301, and records without it still open") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::pillager, EntityKind::illusioner}) {
        auto cp = snapshot(version, EntityKind::endermite);
        auto& level = cp.state.level(ow);
        auto& e = level.entities.front();
        e.set_kind(kind);
        auto& a = e.mob().edit_equipped();
        const auto inner = static_cast<std::byte>(239 + std::to_underlying(kind) - std::to_underlying(EntityKind::pillager));
        // Worlds saved before the marker hold no pause.
        const auto plain = storage::encode_checkpoint(cp), column = encode_column(level, 55);
        require(plain.at(10) == std::byte{0} && plain.at(11) == inner && column.at(11) == inner &&
                storage::decode_checkpoint(plain) == cp && decode_column(column, home, 55) == level, "the earlier layout");
        const auto before = digest(cp.state);
        for (const std::uint8_t pause : {1, 20, 40}) {
            a.shot_delay = pause;
            const auto full = storage::encode_checkpoint(cp);
            auto row = encode_column(level, 55);
            require(full.at(10) == std::byte{1} && full.at(11) == std::byte{45} && full.at(15) == inner &&
                    row.size() == column.size() + 5 && row.at(11) == std::byte{45},
                    "a marker and one byte");
            require(storage::decode_checkpoint(full) == cp && decode_column(row, home, 55) == level && digest(cp.state) != before,
                    "the pause outlives a restart");
            row.erase(row.begin() + 8, row.begin() + 12);
            require(!decode_column(row, home, 55), "a pause needs its marker");
        }
        auto empty = column;
        empty.insert(empty.begin() + 8, {std::byte{0}, std::byte{0}, std::byte{1}, std::byte{45}});
        require(!decode_column(empty, home, 55), "the marker needs a pause");
        cp.rules_id = player_rules;
        require(!saving_format(cp), "raiders belong to v15");
        cp.rules_id = portal_rules;
        a.shot_delay = 0;
        require(storage::encode_checkpoint(cp) == plain, "without a pause the bytes stay as they were");
    }
}

CIRCUIT_TEST("primed TNT keeps who lit it under marker 314, and records without it still open") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto cp = snapshot(version, EntityKind::endermite);
        auto& level = cp.state.level(ow);
        auto& e = level.entities.front();
        e.set_kind(EntityKind::primed_tnt);
        e.tnt().fuse = 37;
        const auto plain = storage::encode_checkpoint(cp), column = encode_column(level, 55);
        require(storage::decode_checkpoint(plain) == cp && decode_column(column, home, 55) == level, "the earlier layout");
        const auto before = digest(cp.state);
        e.tnt().lit_by = {41, 58};
        const auto full = storage::encode_checkpoint(cp);
        auto row = encode_column(level, 55);
        require(full.at(10) == std::byte{1} && full.at(11) == std::byte{58} && full.at(15) == plain.at(11) &&
                row.size() == column.size() + 20 && row.at(11) == std::byte{58}, "a marker and one UUID");
        require(storage::decode_checkpoint(full) == cp && decode_column(row, home, 55) == level && digest(cp.state) != before,
                "the name outlives a restart");
        row.erase(row.begin() + 8, row.begin() + 12);
        require(!decode_column(row, home, 55), "a name needs its marker");
        cp.rules_id = player_rules;
        require(!saving_format(cp), "the name belongs to v15");
        cp.rules_id = portal_rules;
        e.tnt().lit_by = {};
        require(storage::encode_checkpoint(cp) == plain, "without a name the bytes stay as they were");
    }
}

CIRCUIT_TEST("native happy ghasts keep four ordered seats, flight state and a release boundary") {
    namespace riding = circuit::gameplay::detail::mounts;
    namespace boats = circuit::gameplay::detail::boats;
    auto cp = snapshot("java-1.21.8", EntityKind::endermite);
    auto& level = cp.state.level(ow);
    auto& e = level.entities.front();
    e.set_kind(EntityKind::happy_ghast);
    auto& a = e.mob().edit_equipped();
    auto& h = std::get<HappyGhastData>(a.profile.data);
    h.home = {-27, 90, 22};
    h.radius = 32;
    a.profile.at(GearSlot::body) = {items::black_harness, 1};
    a.profile.drop[6] = 2.f;
    a.flight_delay = 2;
    a.flight_goal = Vec3{.5, 64., 1.5};
    const auto column = encode_column(level, 55);
    require(column.at(11) == std::byte{236} && decode_column(column, home, 55) == level,
            "flight controller and home survive a native column");
    a.flight_goal.reset();
    a.flight_delay = 0;
    for (std::size_t i = 0; i < a.riders.size(); ++i) {
        auto& p = cp.state.players.emplace_back();
        p.player = a.riders[i] = PlayerKey{9, i + 1};
        auto& avatar = p.avatar.emplace();
        avatar.vehicle = e.id;
        avatar.position = riding::seat(e);
        avatar.game_mode = 0;
        level.presences.push_back({p.player, avatar.position});
    }
    require(boats::valid_links(cp.state) && storage::decode_checkpoint(storage::encode_checkpoint(cp)) == cp,
            "the whole vehicle graph survives a checkpoint");
    const auto previous = **BundleRegistry::select_for_replay("java-1.21.4", portal_rules);
    require(!e.supports_equipped(previous), "old protocol cannot represent the mount");
    const auto last = a.riders[3];
    a.riders[3] = a.riders[0];
    require(!a.valid(GroundSpecies::happy_ghast) && !boats::valid_links(cp.state), "duplicate passenger");
    a.riders[3] = last;
    a.riders[2] = {};
    require(!a.valid(GroundSpecies::happy_ghast), "seat gap");
}

CIRCUIT_TEST("native camel recovery checks both riders against their level and seat") {
    namespace riding = circuit::gameplay::detail::mounts;
    namespace boats = circuit::gameplay::detail::boats;
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto cp = snapshot(game, EntityKind::endermite);
        auto& level = cp.state.level(ow);
        auto& e = level.entities.front();
        e.set_kind(EntityKind::camel);
        auto& gear = e.mob().edit_equipped();
        gear.dash = 36;
        gear.jump = 87;
        gear.saddled_jump = true;
        gear.profile.at(GearSlot::saddle) = {items::saddle, 1};
        gear.profile.drop[7] = std::string_view(game) == "java-1.21.4" ? 0.f : 2.f;
        gear.riders = {PlayerKey{7, 8}, PlayerKey{7, 9}};
        for (auto key : gear.riders) {
            if (key == PlayerKey{}) continue;
            auto& p = cp.state.players.emplace_back();
            p.player = key;
            auto& avatar = p.avatar.emplace();
            avatar.vehicle = e.id;
            avatar.position = riding::seat(e);
            avatar.game_mode = 0;
            level.presences.push_back({key, avatar.position});
        }
        const auto bytes = storage::encode_checkpoint(cp);
        require(boats::valid_links(cp.state) && storage::decode_checkpoint(bytes) == cp,
                "both seats and active jump survive a full snapshot");
        cp.state.players.back().avatar->position.z += .5;
        require(!boats::valid_links(cp.state), "a client attachment offset is not the authoritative position");
        cp.state.players.back().avatar->position = riding::seat(e);
        level.presences.pop_back();
        require(!boats::valid_links(cp.state), "stale rear seat requires its online rider");
    }
}

CIRCUIT_TEST("undead gear, survivor history and visual lightning survive both native readers") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto cp = snapshot(game, EntityKind::endermite);
        auto& level = cp.state.level(ow);
        auto& body = level.entities.front();
        body.set_kind(EntityKind::lightning_bolt);
        body.lightning().life = 1;
        body.lightning().flashes = 2;
        const auto prior = encode_column(level, 55);
        body.lightning().visual = true;
        auto column = encode_column(level, 55);
        require(column.at(11) == std::byte{234} && decode_column(column, home, 55) == level &&
                storage::decode_checkpoint(storage::encode_checkpoint(cp)) == cp, "harmless flash is explicit");
        body.lightning().visual = false;
        require(encode_column(level, 55) == prior, "unchanged bolt layout for ordinary lightning");
        for (auto kind : {EntityKind::skeleton, EntityKind::wither_skeleton, EntityKind::stray, EntityKind::bogged,
                          EntityKind::zombie, EntityKind::husk, EntityKind::drowned, EntityKind::zombified_piglin}) {
            body.set_kind(kind);
            auto& m = body.undead();
            m.attributes = {7, 2, 6, 1};
            if (kind == EntityKind::skeleton) {
                m.spawn_guard = 36;
                m.activity.last_hit = 2.f;
            }
            m.cooled = game == std::string_view("java-1.21.4");
            auto tags = EntityTags::make({"ambush", "archer"});
            require(tags && body.set_projectile_tags(*tags), "retain command tags");
            const auto format = saving_format(cp);
            require(format && format->undead_archive && format->projectile_tags, "explicit extended body");
            column = encode_column(level, 55);
            require(decode_column(column, home, 55) == level &&
                    storage::decode_checkpoint(storage::encode_checkpoint(cp)) == cp,
                    "keep the materialized attribute order and stored tags");
            m.attributes[3] = 7;
            require(entity_payload_fault(body).has_value(), "duplicate materialized field");
            m.attributes = {1, 0, 2};
            require(entity_payload_fault(body).has_value(), "non-contiguous materialized fields");
        }
    }
}

CIRCUIT_TEST("equipped actors carry their own marker and preserve role fields across both native readers") {
    constexpr std::array<unsigned, 15> markers{212, 213, 214, 215, 216, 217, 218, 223, 226, 227, 228, 229, 230, 231, 232};
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (unsigned i = 0; i < markers.size(); ++i) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        auto cp = snapshot(game, EntityKind::endermite);
        auto& level = cp.state.level(ow);
        auto& e = level.entities.front();
        e.set_kind(static_cast<EntityKind>(59 + i));
        auto& a = e.mob().edit_equipped();
        auto& p = a.profile;
        if (e.kind == EntityKind::horse) {
            auto& m = std::get<MountData>(p.data);
            m.maximum = 23.25;
            e.mob().health = 19.25f;
            m.speed = .28125; m.variant = 773; m.tame = true; m.owner = {9, 100};
            p.attributes = {GearAttribute::health, GearAttribute::speed, GearAttribute::jump};
            p.age = -800;
        } else if (e.kind == EntityKind::armor_stand) {
            auto& s = std::get<StandData>(p.data);
            s.pose[2] = {8.f, 9.f, -57.f};
            s.disabled = 0x80010101U;
            s.arms = s.small = true;
            a.hit_window = 4;
        } else if (e.kind == EntityKind::camel) {
            std::get<MountData>(p.data).last_pose = -450;
            a.dash = 54;
        } else if (e.kind == EntityKind::allay) {
            auto& y = std::get<AllayData>(p.data);
            y.liked_player = {0xabcd, 0x1234};
            y.note_block = VillageSite{ow, {-5, 66, 2}};
            y.duplication = 1530;
            a.music = BlockPos{1, 69, -7};
            a.dancing = true;
            a.note = vibration::Pending{{vibration::Event::note_block_play, {-4.5, 66.5, 2.5}, {11, 12}}, 5.5f, 2, 0};
            p.inventory = {{items::amethyst_shard, 4}};
        } else if (e.kind == EntityKind::piglin_brute) {
            std::get<NetherData>(p.data).home = VillageSite{DimensionId::the_nether, {-53, 24, 251}};
        } else if (e.kind == EntityKind::piglin) {
            std::get<NetherData>(p.data).overworld = 208;
            p.inventory = {{items::gold_ingot, 3}};
            a.admire = 37;
            a.hunting_delay = 50;
            e.mob().angry_at = {65, 79};
            e.mob().anger_time = 288;
            a.shot_delay = 35;
            a.repellent_ticks = 12;
            a.repellent = BlockPos{8, 65, 9};
        } else if (pack_kind(e.kind)) {
            auto& m = std::get<MountData>(p.data);
            m.tame = true;
            if (llama_kind(e.kind)) {
                m.variant = 3;
                m.strength = 3;
                a.spit_target = {77, 11};
                a.spit_delay = 15;
                p.at(GearSlot::body) = {items::red_carpet, 1};
                p.drop[6] = 2.f;
            }
            p.inventory.resize(3 * m.columns());
            p.inventory[0] = {items::wheat, 12};
            p.inventory.back() = {items::iron_helmet, 1, 37, text(bundle.protocol)};
        } else if (undead_horse(e.kind)) {
            auto& m = std::get<MountData>(p.data);
            if (e.kind == EntityKind::skeleton_horse) {
                m.trap = true;
                m.trap_age = 17324;
            } else m.tame = true;
        } else if (e.kind == EntityKind::strider) {
            a.boost = 700;
            a.remaining = 513;
            a.shivering = true;
            p.at(GearSlot::saddle) = {items::saddle, 1};
            p.drop[7] = bundle.protocol == 769 ? 0.f : 2.f;
            p.love = 150;
        } else if (e.kind == EntityKind::zoglin) {
            std::get<NetherData>(p.data).baby = true;
        } else {
            std::get<NetherData>(p.data).cannot_hunt = true;
            p.love = 500; p.love_cause = {11, 777};
        }
        e.mob().hurt_time = 5;
        e.mob().activity.last_hit = 1.f;
        const auto before = digest(cp.state);
        p.at(GearSlot::head) = {items::iron_helmet, 1, 31, text(bundle.protocol)};
        const auto state = p;
        auto column = encode_column(level, 55);
        const auto full = storage::encode_checkpoint(cp);
        const auto marker = static_cast<std::byte>(markers[i]);
        require(before != digest(cp.state) && column.at(11) == marker && full.at(11) == marker &&
                decode_column(column, home, 55) == level && storage::decode_checkpoint(full) == cp,
                "profile and component bytes survive checkpoint and column decoding");
        column.at(11) = static_cast<std::byte>(markers[(i + 1) % markers.size()]);
        require(!decode_column(column, home, 55), "a different equipped actor does not authorize this body");
        restart_entity_clock(e, bundle);
        require(!a.boost && !a.remaining && !a.shivering && !a.dash && !a.hit_window &&
                !a.spit_delay && a.spit_target == circuit::entity::Uuid{} &&
                a.restored_hurt == 5 && !e.mob().hurt_time && p == state,
                "discard local controller state and keep external data");
    }
}

CIRCUIT_TEST("a hot villager record remembers its mate and solar day until an actual return") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        auto cp = snapshot(game, EntityKind::endermite);
        auto& level = cp.state.level(ow);
        auto& actor = level.entities.front();
        actor.set_kind(EntityKind::villager);
        auto& v = actor.edit_resident();
        v.breeding = 28;
        v.last_work = 356;
        v.restock = 328;
        v.restocks = 2;
        v.inventory = {{items::carrot, 13}};
        v.profile.data.job = Profession::farmer;
        v.refusal = 35;
        actor.mob().hurt_time = 7;
        actor.mob().activity.last_hit = 2.f;
        const auto plain = encode_column(level, 55);
        require(decode_column(plain, home, 55) == level, "earlier record without session extension");
        const auto before = digest(cp.state);
        v.stock_day = 0;
        v.mate = {94};
        const auto row = encode_column(level, 55);
        require(row.size() == plain.size() + 10 && decode_column(row, home, 55) == level &&
                digest(cp.state) != before, "the day zero value is distinct from an unset day");
        restart_entity_clock(actor, bundle);
        const auto& cold = actor.resident();
        require(!cold.mate.value && !cold.breeding && !cold.stock_day && !cold.refusal && cold.restocks == 2 &&
                cold.restock == 328 && cold.last_work == 356 && cold.restored_hurt == 7 && !actor.mob().hurt_time &&
                cold.inventory.front().count == 13, "keep trading and work history but abandon active goals");
    }
}
} // namespace
