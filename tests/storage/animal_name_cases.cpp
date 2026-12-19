// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "memory_fs.hpp"
#include <circuit/protocol/components.hpp>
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
} // namespace
