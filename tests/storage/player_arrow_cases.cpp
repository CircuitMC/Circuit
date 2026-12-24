// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/storage/world_directory.hpp>
#include <limits>
#include <set>
#include <stdexcept>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
namespace protocol = circuit::protocol;
using namespace storage::detail;
using storage::Checkpoint;
constexpr auto ow = DimensionId::overworld;
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
constexpr ChunkKey left{ow, {}}, right{ow, {1, 0}};
const PlayerArrow shot{{0x1122334455667788ULL, 0x99aabbccddeeff00ULL}, true, true, 7, -0.0F, -90.F, true, 5, 2};

Checkpoint arrows(const char* release) {
    Checkpoint c{release, std::string(portal_rules), 7, {}, {}};
    c.state.entity_namespace = circuit::entity::Uuid{82, 71};
    c.state.next_entity_id = 1;
    auto& level = c.state.level(ow);
    for (auto pos : {left.pos, right.pos}) level.chunks.push_back({pos, 1, ChunkLevel::unloaded, 34, 34});
    for (double x : {0.25, 2.5, 16.25}) {
        auto& arrow = level.entities.emplace_back(EntityKind::arrow);
        arrow.id = {c.state.next_entity_id++};
        arrow.uuid = {31, arrow.id.value};
        arrow.position = {x, 72, 1};
        arrow.velocity = {1.25, -0.05, 0};
        arrow.arrow().fire = 4;
        arrow.seeded = true;
        arrow.own_random = 47291;
    }
    return c;
}

CIRCUIT_TEST("player arrows carry owners and orientation without changing unmarked arrows") {
    for (const auto id : releases) {
        auto c = arrows(id);
        auto& e = c.state.level(ow).entities.at(1);
        const auto old = storage::encode_checkpoint(c);
        require(old[11] == std::byte{55} && old == encode_header(c, {55}), "plain arrows use the original body");
        auto empty = saving_format(c).value();
        empty.player_arrows = true;
        require(!storage::decode_checkpoint(encode_header(c, empty)), "unnecessary player arrow marker");
        e.arrow().shot = shot;
        c.state.default_game_mode = 2;
        const auto bytes = storage::encode_checkpoint(c);
        require(bytes[11] == std::byte{90} && bytes[15] == std::byte{89} && bytes[19] == std::byte{55},
                "nested in descending order");
        auto restored = storage::decode_checkpoint(bytes).value();
        require(restored == c && storage::encode_checkpoint(restored) == bytes &&
                digest(c.state) == digest(restored.state), "owner, signed zero, enchantments and local RNG");
        c.state.default_game_mode.reset();
        bool refused{};
        try { (void)encode_header(c, {55}); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "legacy layouts cannot store a player shot");
        auto bad = storage::encode_checkpoint(c);
        const auto rules = std::ranges::search(bad, protocol::as_bytes(portal_rules));
        require(!rules.empty(), "rules id");
        rules.end()[-1] = std::byte{'4'};
        bad.resize(bad.size() - 32);
        const auto hash = storage::sha256_hex(bad);
        for (std::size_t i = 0; i < hash.size(); i += 2)
            bad.push_back(std::byte(std::stoi(hash.substr(i, 2), nullptr, 16)));
        require(!storage::decode_checkpoint(bad), "v14 cannot read marker 90");
        c.rules_id = player_rules;
        require(!saving_format(c), "v14 cannot write marker 90");
        c.rules_id = portal_rules;
        auto& profile = *e.arrow().shot;
        profile.owner = {};
        require(!saving_format(c), "missing owner");
        profile = shot;
        profile.pitch = std::numeric_limits<float>::infinity();
        require(!saving_format(c), "infinite angle");
        profile = shot;
        profile.shake = 8;
        require(!saving_format(c), "unsupported shake");
        e.arrow().shot.reset();
        require(storage::encode_checkpoint(c) == old, "last player arrow removed");
    }
}

CIRCUIT_TEST("player arrow column rejects unknown flags and damaged state next to ordinary arrows") {
    for (const auto id : releases) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.chunks.pop_back();
        level.entities.pop_back();
        const auto original = encode_column(level, 55);
        auto& arrow = level.entities.back();
        arrow.arrow().shot = shot;
        const auto bytes = encode_column(level, 55);
        require(decode_column(bytes, left, 55) == level && !decode_column(bytes, left, 54) &&
                bytes.at(11) == std::byte{90} && bytes.at(15) == std::byte{55}, "mixed column");
        const auto end = std::ranges::search(bytes, protocol::as_bytes("ticks"));
        require(!end.empty() && end.begin() - bytes.begin() > 29, "end of entities");
        const auto start = static_cast<std::size_t>(end.begin() - bytes.begin()) - 29;
        require(bytes[start] == std::byte{15} && bytes[start + 17] == std::byte{7} &&
                bytes[start + 26] == std::byte{5} && bytes[start + 27] == std::byte{2}, "shot field offsets");
        for (const auto flag : {0, 2, 16, 17, 255}) {
            auto changed = bytes;
            changed.at(start) = std::byte(flag);
            require(!decode_column(changed, left, 55), "unknown or missing shot flags");
        }
        for (int field = 0; field < 4; ++field) {
            auto changed = bytes;
            if (!field) std::fill_n(changed.begin() + start + 1, 16, std::byte{});
            else if (field == 1) changed[start + 17] = std::byte{8};
            else changed[start + (field == 2 ? 18 : 22)] = std::byte{0x7f};
            require(!decode_column(changed, left, 55), "bad owner, shake or angle");
        }
        auto hidden = bytes;
        hidden.erase(hidden.begin() + 8, hidden.begin() + 12);
        require(!decode_column(hidden, left, 55), "hidden extension");
        arrow.arrow().shot.reset();
        require(encode_column(level, 55) == original, "no changes to unmarked peers");
    }
}

CIRCUIT_TEST("player arrows survive cold generation reuse and fail on a stale owning column") {
    for (const auto id : releases) {
        auto c = arrows(id);
        auto& e = c.state.level(ow).entities.at(1);
        const Path root = "/player-arrows";
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        const std::set<ChunkKey> none, touched{left};
        const auto stage = [&](const ColumnIndex& old, const std::set<ChunkKey>* dirty) {
            return stage_columns(fs, root, 1, c, old, dirty, damaged).value();
        };
        const auto check = [&](const storage::detail::Generation& g, bool stale = false) {
            ColumnIndex index;
            bool unsupported{};
            const auto back = load_columns(fs, root, 1, g.bytes, 55, index, unsupported, damaged);
            if (stale) require(!back && unsupported && back.error().contains("player arrow marker"), "stale ownership");
            else require(back && !unsupported && *back == c && index == g.columns, "all arrows restored");
        };
        const auto plain = stage({}, nullptr);
        check(plain);
        e.arrow().shot = shot;
        e.velocity = {};
        e.arrow().in_ground = true;
        e.arrow().life = 3;
        check(stage(plain.columns, &none), true);
        const auto marked = stage(plain.columns, &touched);
        check(marked);
        check(stage(marked.columns, &none));
        e.arrow().shot->projectile = {items::spectral_arrow, 1};
        check(stage(marked.columns, &none), true);
        const auto special = stage(marked.columns, &touched);
        check(special);
        check(stage(special.columns, &none));
        require(special.columns.at(left) != marked.columns.at(left) && special.columns.at(right) == marked.columns.at(right),
                "only the ammunition column changed");
        e.arrow().shot->projectile = {};
        check(stage(special.columns, &none), true);
        check(stage(special.columns, &touched));
        require(marked.columns.at(left) != plain.columns.at(left) && marked.columns.at(right) == plain.columns.at(right),
                "unaffected column reused");
        e.arrow().shot.reset();
        check(stage(marked.columns, &none), true);
        check(stage(marked.columns, &touched));
    }
}

CIRCUIT_TEST("carried arrow ammunition uses marker 93 and never downgrades in a legacy record") {
    for (const auto id : releases) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.chunks.pop_back();
        level.entities.pop_back();
        auto& tip = level.entities.back().arrow().shot.emplace(shot);
        const auto bytes = storage::encode_checkpoint(c);
        const auto prev = saving_format(c).value();
        const auto ordinary = encode_column(level, 55);
        const auto ticks = std::ranges::search(ordinary, protocol::as_bytes("ticks"));
        require(!ticks.empty() && ticks.begin() - ordinary.begin() > 29, "end of shot and following field");
        // Marker 93 adds a word before marker 90. No preceding entity
        // in this column has a payload, so the rest of the prefix is unchanged.
        const auto offset = static_cast<std::size_t>(ticks.begin() - ordinary.begin()) - 29 + 4;
        const auto version = BundleRegistry::select_for_replay(id, portal_rules).value()->protocol;
        const auto patch = [](std::int32_t protocol) {
            return ComponentPatch::make(protocol, {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
        };
        for (auto item : {items::spectral_arrow, items::tipped_arrow, items::arrow}) {
            tip.projectile = {item, 1, 0, patch(version)};
            const auto encoded = storage::encode_checkpoint(c);
            require(encoded.at(11) == std::byte{93} && encoded.at(15) == std::byte{90} && encoded.at(19) == std::byte{55} &&
                    storage::decode_checkpoint(encoded).value() == c, "stack and components round-trip");
            const auto column = encode_column(level, 55);
            require(decode_column(column, left, 55) == level && column.at(11) == std::byte{93}, "column marker");
            auto damaged = column;
            damaged[15] = std::byte{89};
            require(!decode_column(damaged, left, 55), "ammunition requires the shooter layout");
            require(column.at(offset) == std::byte{31} && column.at(offset + 30) == std::byte{1}, "flags and count");
            for (int value : {0, 2, 64}) {
                damaged = column;
                damaged.at(offset + 30) = std::byte(value);
                require(!decode_column(damaged, left, 55), "bad projectile count");
            }
            for (int value : {15, 16, 32, 63}) {
                damaged = column;
                damaged.at(offset) = std::byte(value);
                require(!decode_column(damaged, left, 55), "missing or reserved projectile flags");
            }
            bool rejected{};
            try { (void)encode_header(c, prev); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "a marker 90 writer cannot silently reduce a projectile to a normal arrow");
            tip.projectile.components = patch(version == 769 ? 772 : 769);
            require(!saving_format(c), "components belong to this release");
            tip.projectile = {item, 2};
            require(!saving_format(c), "no multi-item projectile");
        }
        tip.projectile = {};
        require(storage::encode_checkpoint(c) == bytes, "marker removed with the last special arrow");
        auto redundant = prev;
        redundant.arrow_ammo = true;
        require(!storage::decode_checkpoint(encode_header(c, redundant)), "redundant marker rejected");
    }
}
CIRCUIT_TEST("crossbow marker 127 preserves the weapon, projectile and both classes of pierced targets") {
    for (const auto id : releases) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.chunks.pop_back();
        level.entities.pop_back();
        auto& arrow = level.entities.back().arrow();
        auto& tip = arrow.shot.emplace(shot);
        const auto old = storage::encode_checkpoint(c);
        const auto legacy = saving_format(c).value();
        const auto protocol = BundleRegistry::select_for_replay(id, portal_rules).value()->protocol;
        const auto patch = [](int release) {
            return ComponentPatch::make(release, {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
        };
        tip.weapon = {items::crossbow, 1, 127, patch(protocol)};
        tip.pierce = 3;
        tip.pierced = {{1}};
        tip.pierced_players = {{18, 19}, {26, 27}};
        const auto plain = storage::encode_checkpoint(c);
        require(plain.at(11) == std::byte{127} && plain.at(15) == std::byte{90} &&
                storage::decode_checkpoint(plain).value() == c, "default ammo has no separate ammunition marker");
        tip.projectile = {items::stone, 1, 0, patch(protocol)};
        const auto encoded = storage::encode_checkpoint(c);
        require(encoded.at(11) == std::byte{127} && encoded.at(15) == std::byte{93} &&
                storage::decode_checkpoint(encoded).value() == c, "preloaded non-arrow keeps its item and components");
        const auto column = encode_column(level, 55);
        require(decode_column(column, left, 55) == level, "mixed projectiles in a cold column");
        bool rejected{};
        try { (void)encode_header(c, legacy); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "old header cannot silently discard the weapon");
        // An earlier victim can already have been removed from this column.
        tip.pierced = {{3}};
        require(storage::decode_checkpoint(storage::encode_checkpoint(c)).value() == c, "past target need not be present");
        tip.pierced = {{1}};
        const auto valid = tip;
        const auto sum = digest(c.state);
        for (int trial = 0; trial < 9; ++trial) {
            tip = valid;
            switch (trial) {
            case 0: tip.weapon.item = items::bow; break;
            case 1: tip.weapon.components = patch(protocol == 769 ? 772 : 769); break;
            case 2: tip.pierce = 2; break;
            case 3: tip.pierced = {{2}}; break;
            case 4: tip.pierced = {{c.state.next_entity_id}}; break;
            case 5: tip.pierced_players.back() = tip.pierced_players.front(); break;
            case 6: tip.pierced_players.front() = {}; break;
            case 7: tip.weapon = {}; break;
            case 8: tip.projectile.count = 2; break;
            }
            require(!saving_format(c), "invalid crossbow history rejected before writing");
            require(digest(c.state) != sum, "the changed field participates in the digest");
        }
        tip = valid;
        arrow.in_ground = true;
        require(!saving_format(c), "embedded arrows retain no piercing state");
        arrow.in_ground = false;
        tip = shot;
        require(storage::encode_checkpoint(c) == old, "old arrow bytes unchanged");
        auto redundant = legacy;
        redundant.crossbows = true;
        require(!storage::decode_checkpoint(encode_header(c, redundant)), "redundant marker rejected");
    }
}
CIRCUIT_TEST("arrow marker 130 preserves bow stacks and detached impacts without changing earlier shot records") {
    for (const auto id : releases) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.chunks.pop_back();
        level.entities.pop_back();
        auto& a = level.entities.back().arrow();
        auto& tip = a.shot.emplace(shot);
        const auto old = storage::encode_checkpoint(c);
        const auto old_sum = digest(c.state);
        const auto previous = saving_format(c).value();
        auto redundant = previous;
        redundant.arrow_origins = true;
        require(!storage::decode_checkpoint(encode_header(c, redundant)), "unused marker 130");
        tip.weapon = {items::bow, 1, 383};
        tip.has_origin = true;
        tip.launched = true;
        tip.critical = false;
        tip.last_impact = blocks::stone();
        const auto bytes = storage::encode_checkpoint(c);
        const auto sum = digest(c.state);
        const auto read = storage::decode_checkpoint(bytes).value();
        require(bytes.at(11) == std::byte{130} && bytes.at(15) == std::byte{90} &&
                read == c && storage::encode_checkpoint(read) == bytes && digest(read.state) == sum &&
                sum != old_sum, "pre-break bow and previous impact, no crossbow marker");
        bool rejected{};
        try { (void)encode_header(c, previous); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "unmarked writes must not drop bow history");
        const auto valid = tip;
        tip.weapon.damage = 382;
        require(digest(c.state) != sum, "bow wear participates in the digest");
        tip = valid;
        tip.extinguished = true;
        require(!saving_format(c), "a burning arrow cannot be extinguished at the same time");
        a.fire = 0;
        if (BundleRegistry::select_for_replay(id, portal_rules).value()->protocol == 769) {
            const auto quenched = storage::encode_checkpoint(c);
            require(storage::decode_checkpoint(quenched) == c, "1.21.4 distinguishes extinguished from unlit");
        } else {
            require(!saving_format(c), "1.21.8 has one unlit state");
        }
        a.fire = 4;
        tip = valid;
        tip.last_impact = {};
        require(digest(c.state) != sum, "a detached arrow remembers what it hit");
        for (const auto block : {blocks::void_air(), blocks::cave_air(), BlockState::unloaded_sentinel()}) {
            tip.last_impact = block;
            require(!saving_format(c), "only the absent field can represent no impact");
        }
        tip = valid;
        tip.has_origin = false;
        require(!saving_format(c), "legacy shots carry no bow or impact");
        tip = valid;
        tip.launched = false;
        require(!saving_format(c), "an arrow cannot hit a wall before firing");
        tip = valid;
        tip.weapon.count = 2;
        require(!saving_format(c), "unmodified bows cannot stack");
        tip = valid;
        c.rules_id = player_rules;
        require(!saving_format(c), "v14 cannot write bow history");
        c.rules_id = portal_rules;
        tip = shot;
        require(storage::encode_checkpoint(c) == old && digest(c.state) == old_sum, "legacy shot restored byte for byte");
    }
}

CIRCUIT_TEST("arrow columns reject mixed weapon flags, extra history bits and encoded air impacts") {
    for (const auto id : releases) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.chunks.pop_back();
        level.entities.pop_back();
        auto& a = level.entities.back().arrow();
        auto& tip = a.shot.emplace(shot);
        tip.has_origin = tip.launched = true;
        tip.critical = false;
        tip.last_impact = blocks::stone();
        for (const bool crossbow : {false, true}) {
            const auto item = crossbow ? items::crossbow : items::bow;
            tip.weapon = {item, 1, 27};
            const auto column = encode_column(level, 55);
            require(column.at(11) == std::byte{130} && column.at(15) == std::byte(crossbow ? 127 : 90) &&
                    decode_column(column, left, 55) == level, "marker 127 is specific to crossbows");
            const auto end = std::ranges::search(column, protocol::as_bytes("ticks"));
            require(!end.empty() && end.begin() - column.begin() > 42, "shot before ticks");
            const auto impact = static_cast<std::size_t>(end.begin() - column.begin()) - 5;
            const auto stack_size = 5 + [] {
                std::vector<std::byte> scratch;
                circuit::contracts::write_patch(scratch, {});
                return scratch.size();
            }();
            const auto weapon = impact - stack_size - (crossbow ? 4 : 0);
            const auto history = crossbow ? impact - 1 : weapon - 1;
            const auto start = weapon - (crossbow ? 28 : 29);
            require(column.at(start) == std::byte(crossbow ? 107 : 75) &&
                    column.at(history) == std::byte{3} && column.at(weapon) == std::byte(item >> 8) &&
                    column.at(weapon + 1) == std::byte(item & 255), "shot flags, history and weapon offset");
            for (int trial = 0; trial < 7; ++trial) {
                auto damaged = column;
                const auto other = crossbow ? items::bow : items::crossbow;
                switch (trial) {
                case 0: damaged.at(start) ^= std::byte{32}; break;
                case 1: damaged.at(start) ^= std::byte{64}; break;
                case 2: damaged.at(history) |= std::byte{8}; break;
                case 3: std::fill_n(damaged.begin() + impact, 4, std::byte{}); break;
                case 4: std::fill_n(damaged.begin() + impact, 4, std::byte{255}); break;
                case 5:
                    damaged.at(weapon) = std::byte(other >> 8);
                    damaged.at(weapon + 1) = std::byte(other & 255);
                    break;
                case 6: damaged.at(11) = std::byte{127}; break;
                }
                require(!decode_column(damaged, left, 55), "invalid 127/130 combination or state");
            }
        }
        tip = shot;
        tip.weapon = {items::crossbow, 1, 27};
        const auto legacy = storage::encode_checkpoint(c);
        const auto legacy_sum = digest(c.state);
        tip.has_origin = tip.launched = true;
        a.in_ground = true;
        a.life = 1;
        tip.pierce = 2;
        require(decode_column(encode_column(level, 55), left, 55) == level, "a block covering an arrow does not consume piercing");
        tip.last_impact = blocks::stone();
        require(!saving_format(c), "a direct impact consumes piercing");
        tip.last_impact = {};
        tip.has_origin = tip.launched = false;
        tip.pierce = 0;
        a.in_ground = false;
        a.life = 0;
        require(storage::encode_checkpoint(c) == legacy && digest(c.state) == legacy_sum, "unmarked 127 record stays intact");
    }
}

CIRCUIT_TEST("marker 137 preserves a skeleton arrow's random damage and discriminates shared UUID storage") {
    for (auto id : releases) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.entities.pop_back();
        level.chunks.pop_back();
        auto& player = level.entities.front();
        auto& normal = player.arrow().shot.emplace(shot);
        normal.weapon = {items::bow, 1, 32};
        normal.has_origin = normal.launched = true;
        const auto original = storage::encode_checkpoint(c);
        const auto old_format = saving_format(c).value();
        require(original.at(11) == std::byte{130} && !old_format.mob_arrows && !player.set_arrow_damage(2.0),
                "ordinary arrows keep the old format");
        auto redundant = old_format;
        redundant.mob_arrows = true;
        require(!storage::decode_checkpoint(encode_header(c, redundant)), "no redundant marker");
        constexpr circuit::entity::Uuid launcher{0x90209020aa551234ULL, 0x00112233dd88abcdULL};
        auto& e = level.entities.back();
        auto& mob = e.arrow().shot.emplace();
        mob.set_mob_owner(launcher);
        mob.pickup_disabled = true;
        mob.has_origin = true;
        mob.weapon = {items::bow, 1, 91};
        require(mob.mob_owner() == launcher && mob.player_owner() == PlayerKey{} &&
                normal.mob_owner() == circuit::entity::Uuid{} && normal.player_owner() == shot.owner,
                "owner lookups never cross identity domains");
        const auto base = digest(c.state);
        constexpr double damage = 2.0627759286389193;
        require(e.arrow_damage() == 2.0 && e.set_arrow_damage(damage) && digest(c.state) != base, "rolled shot in digest");
        const auto expected = e;
        require(e.set_projectile_tags(circuit::gameplay::EntityTags::make({"a", "b"}).value()) &&
                e.arrow_damage() == damage && e.set_projectile_tags({}) && e == expected,
                "editing retained tags leaves the damage intact");
        for (auto bad : {-1.0, -0.0, 1024.125, std::numeric_limits<double>::infinity(),
                         std::numeric_limits<double>::quiet_NaN()})
            require(!e.set_arrow_damage(bad) && e == expected, "reject invalid damage atomically");
        require(e.set_arrow_damage(0.) && e.set_arrow_damage(1024.) && e.set_arrow_damage(damage), "inclusive bounds");
        const auto full = storage::encode_checkpoint(c);
        require(full.at(11) == std::byte{137} && full.at(15) == std::byte{130} &&
                full.at(19) == std::byte{90} && storage::decode_checkpoint(full) == c,
                "mixed player and mob arrows in one snapshot");
        bool unmarked{};
        try { (void)encode_header(c, old_format); }
        catch (const std::invalid_argument&) { unmarked = true; }
        require(unmarked, "the legacy writer cannot drop the shooter type");
        const auto raw = encode_column(level, 55);
        require(raw.at(11) == std::byte{137} && decode_column(raw, left, 55) == level, "one column with both kinds");
        const auto body = protocol::Writer{}.u8(16).u8(1).f64(damage).take();
        const auto match = std::ranges::search(raw, body);
        require(!match.empty(), "history, launcher and double in order");
        const auto start = static_cast<std::size_t>(match.begin() - raw.begin());
        for (auto n : {0, 2, 255}) {
            auto bad = raw;
            bad.at(start + 1) = std::byte(n);
            require(!decode_column(bad, left, 55), "bad launcher kind or missing damage");
        }
        for (auto n : {-0., -5., 1025., std::numeric_limits<double>::infinity(),
                       std::numeric_limits<double>::quiet_NaN()}) {
            auto bad = raw;
            const auto bytes = protocol::Writer{}.f64(n).take();
            std::ranges::copy(bytes, bad.begin() + static_cast<std::ptrdiff_t>(start + 2));
            require(!decode_column(bad, left, 55), "corrupt double on disk");
        }
        const auto valid = mob;
        mob.ownerless = true;
        require(!saving_format(c), "ambiguous owner");
        mob = valid;
        mob.pickup_disabled = false;
        require(!saving_format(c), "mob arrow cannot enter player inventory");
        mob = valid;
        mob.set_mob_owner(e.uuid);
        require(!saving_format(c), "no projectile can be its own shooter");
        mob = valid;
        mob.set_mob_owner({});
        require(!saving_format(c), "zero mob UUID");
        mob = valid;
        mob.weapon = {items::crossbow, 1};
        require(saving_format(c) && storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "pillagers shoot crossbows");
        mob.weapon = {items::trident, 1};
        require(!saving_format(c), "only bow or crossbow wielding mobs");
        mob = valid;
        mob.mob = false;
        mob.pickup_disabled = false;
        require(!saving_format(c), "a rolled value may not leak into a player record");
        mob = valid;
        require(e.set_arrow_damage(2.0), "reset to default");
        e.arrow().shot.reset();
        require(storage::encode_checkpoint(c) == original, "removing the mob shot restores the exact old bytes");
    }
}

CIRCUIT_TEST("a saved player snowball retains its owner and custom stack in a mixed projectile column") {
    for (const auto id : releases) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.chunks.pop_back();
        level.entities.pop_back();
        for (auto& e : level.entities) e.set_kind(EntityKind::snowball);
        auto& ball = level.entities.back();
        const auto legacy = storage::encode_checkpoint(c);
        const auto unmarked = encode_column(level, 55);
        require(legacy.at(11) == std::byte{55} && encode_header(c, {55}) == legacy, "old snowballs");
        auto redundant = saving_format(c).value();
        redundant.snowballs = true;
        require(!storage::decode_checkpoint(encode_header(c, redundant)), "unnecessary throw marker");
        ball.snowball().thrown = SnowballThrow{shot.owner, -0.0f, -90.f, true};
        const auto bytes = encode_column(level, 55);
        require(bytes.at(11) == std::byte{99} && bytes.at(15) == std::byte{55} &&
                bytes.size() == unmarked.size() + 30 && decode_column(bytes, left, 55) == level &&
                !decode_column(bytes, left, 54), "one legacy flag and one owned record");
        const auto field = std::ranges::search(bytes, protocol::as_bytes("ticks"));
        require(!field.empty() && field.begin() - bytes.begin() >= 26, "entity payload boundary");
        const auto offset = static_cast<std::size_t>(field.begin() - bytes.begin()) - 26;
        require(bytes.at(offset) == std::byte{3}, "present and separated");
        for (auto flags : {0, 2, 4, 5, 6, 7, 8, 9, 255}) {
            auto damaged = bytes;
            damaged[offset] = std::byte(flags);
            require(!decode_column(damaged, left, 55), "invalid flags or missing carried item");
        }
        for (int start : {1, 17, 21}) {
            auto damaged = bytes;
            std::fill_n(damaged.begin() + offset + start, start == 1 ? 16 : 4, start == 1 ? std::byte{} : std::byte{255});
            require(!decode_column(damaged, left, 55), "missing owner or nonfinite angle");
        }
        auto hidden = bytes;
        hidden.erase(hidden.begin() + 8, hidden.begin() + 12);
        require(!decode_column(hidden, left, 55), "stripped marker");
        bool refused{};
        try { (void)encode_header(c, {55}); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "no implicit demotion");
        auto& record = *ball.snowball().thrown;
        const auto version = BundleRegistry::select_for_replay(id, portal_rules).value()->protocol;
        const auto patch = [](int v) { return ComponentPatch::make(v, {{0, {std::byte{10}, std::byte{0}}}}, {}, {}); };
        record.projectile = {items::snowball, 1, 0, patch(version == 769 ? 772 : 769)};
        require(!saving_format(c), "wrong component protocol");
        record.projectile = {items::snowball, 1, 0, patch(version)};
        const auto special = encode_column(level, 55);
        require(special[offset] == std::byte{7} && decode_column(special, left, 55) == level, "carried patch");
        for (auto count : {0, 2, 64}) {
            auto damaged = special;
            damaged.at(offset + 27) = std::byte(count);
            require(!decode_column(damaged, left, 55), "only one thrown snowball");
        }
        const auto packed = storage::encode_checkpoint(c);
        const auto restored = storage::decode_checkpoint(packed);
        require(restored == c && storage::encode_checkpoint(*restored) == packed &&
                digest(restored->state) == digest(c.state), "angles, owner, item and stream intact");
        c.rules_id = player_rules;
        require(!saving_format(c), "no player snowballs in v14");
        c.rules_id = portal_rules;
        ball.snowball().thrown.reset();
        require(storage::encode_checkpoint(c) == legacy && encode_column(level, 55) == unmarked,
                "ownerless history stays byte-identical");
    }
}

CIRCUIT_TEST("separate player snowballs and arrows reject stale generation reuse") {
    for (const auto id : releases) {
        auto c = arrows(id);
        c.state.time = 35;
        auto& level = c.state.level(ow);
        level.entities.front().arrow().shot = shot;
        auto& ball = level.entities.back();
        ball.set_kind(EntityKind::snowball);
        const Path root = "/player-snowballs";
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        const std::set<ChunkKey> none, touched{right};
        const auto stage = [&](const ColumnIndex& previous, const std::set<ChunkKey>* changes) {
            return stage_columns(fs, root, 1, c, previous, changes, damaged).value();
        };
        const auto verify = [&](const storage::detail::Generation& saved, bool stale = false) {
            ColumnIndex index;
            bool unsupported{};
            const auto back = load_columns(fs, root, 1, saved.bytes, 55, index, unsupported, damaged);
            if (stale)
                require(!back && unsupported && back.error().contains("player snowball marker"), "no stale owner");
            else
                require(back == c && !unsupported && index == saved.columns, "complete projectile generation");
        };
        const auto first = stage({}, nullptr);
        verify(first);
        ball.snowball().thrown = SnowballThrow{shot.owner, 90, 0, false};
        const auto bytes = storage::encode_checkpoint(c);
        require(bytes[11] == std::byte{99} && bytes[15] == std::byte{90} &&
                storage::decode_checkpoint(bytes) == c, "independent nested tags");
        verify(stage(first.columns, &none), true);
        const auto second = stage(first.columns, &touched);
        verify(second);
        require(first.columns.at(left) == second.columns.at(left) && first.columns.at(right) != second.columns.at(right),
                "only the new throw's column changed");
        verify(stage(second.columns, &none));
        ball.snowball().thrown.reset();
        verify(stage(second.columns, &none), true);
        verify(stage(second.columns, &touched));
    }
}

CIRCUIT_TEST("thrown eggs require the matching version, seeded stream and complete owner fields") {
    for (const auto id : releases) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.chunks.pop_back();
        level.entities.pop_back();
        auto& ball = level.entities.back();
        const auto original = ball;
        const auto legacy = storage::encode_checkpoint(c);
        const auto unmarked = encode_column(level, 55);
        auto redundant = saving_format(c).value();
        redundant.eggs = true;
        require(!storage::decode_checkpoint(encode_header(c, redundant)), "unnecessary egg marker");
        ball.set_kind(EntityKind::egg);
        auto& record = ball.egg().thrown.emplace(SnowballThrow{shot.owner, -0.0f, -90.f, true});
        const auto bytes = encode_column(level, 55);
        require(bytes.at(11) == std::byte{101} && bytes.at(15) == std::byte{55} &&
                decode_column(bytes, left, 55) == level && !decode_column(bytes, left, 54), "egg in a cold column");
        const auto field = std::ranges::search(bytes, protocol::as_bytes("ticks"));
        require(!field.empty() && field.begin() - bytes.begin() >= 26, "entity payload boundary");
        const auto offset = static_cast<std::size_t>(field.begin() - bytes.begin()) - 26;
        require(bytes.at(offset) == std::byte{1}, "separated");
        for (auto flags : {2, 3, 4, 8, 64, 255}) {
            auto damaged = bytes;
            damaged[offset] = std::byte(flags);
            require(!decode_column(damaged, left, 55), "missing item or unknown flag");
        }
        for (int start : {1, 17, 21}) {
            auto damaged = bytes;
            std::fill_n(damaged.begin() + offset + start, start == 1 ? 16 : 4, start == 1 ? std::byte{} : std::byte{255});
            require(!decode_column(damaged, left, 55), "missing owner or nonfinite angle");
        }
        auto hidden = bytes;
        hidden.erase(hidden.begin() + 8, hidden.begin() + 12);
        require(!decode_column(hidden, left, 55), "stripped marker");
        bool refused{};
        try { (void)encode_header(c, {55}); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "no silent demotion");
        const auto version = BundleRegistry::select_for_replay(id, portal_rules).value()->protocol;
        for (const auto item : {items::blue_egg, items::brown_egg}) {
            record.projectile = {item, 1};
            require(saving_format(c).has_value() == (version == 772), "colored egg gate");
            if (version == 772) require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "colored egg");
        }
        const auto patch = [](int v) { return ComponentPatch::make(v, {{0, {std::byte{10}, std::byte{0}}}}, {}, {}); };
        record.projectile = {items::egg, 1, 0, patch(version == 769 ? 772 : 769)};
        require(!saving_format(c), "wrong component protocol");
        record.projectile = {items::egg, 1, 0, patch(version)};
        const auto special = encode_column(level, 55);
        require(special[offset] == std::byte{3} && decode_column(special, left, 55) == level, "carried patch");
        for (auto count : {0, 2, 64}) {
            auto damaged = special;
            damaged.at(offset + 27) = std::byte(count);
            require(!decode_column(damaged, left, 55), "only one thrown egg");
        }
        const auto packed = storage::encode_checkpoint(c);
        const auto restored = storage::decode_checkpoint(packed);
        require(restored == c && storage::encode_checkpoint(*restored) == packed &&
                digest(restored->state) == digest(c.state), "angles, owner, item and stream intact");
        c.rules_id = player_rules;
        require(!saving_format(c), "no thrown eggs in v14");
        c.rules_id = portal_rules;
        ball.seeded = false;
        ball.own_random = 0;
        require(!saving_format(c), "unseeded flight has no hatch stream");
        ball = original;
        require(storage::encode_checkpoint(c) == legacy && encode_column(level, 55) == unmarked,
                "old projectile records stay byte-identical");
    }
}

CIRCUIT_TEST("lingering projectile markers retain ownership without widening older splash records") {
    for (const auto id : releases) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.chunks.pop_back();
        level.entities.pop_back();
        auto& body = level.entities.back();
        body.set_kind(EntityKind::splash);
        auto& flight = body.splash().thrown.emplace(SnowballThrow{shot.owner, 0.f, 85.f, false, {items::splash_potion, 1}});
        const auto old = encode_column(level, 55);
        require(old.at(11) == std::byte{111}, "plain splash marker");
        flight.projectile.item = items::lingering_potion;
        body.splash().lingering = true;
        flight.launched = true;
        const auto launched = encode_column(level, 55);
        require(launched.at(11) == std::byte{204} && launched.at(15) == std::byte{111} &&
                decode_column(launched, left, 55) == level &&
                storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "new launch and marker");
        flight.launched = false;
        const auto pending = encode_column(level, 55);
        const auto different = std::ranges::mismatch(pending, launched);
        require(different.in1 != pending.end() && *different.in1 == std::byte{66} &&
                *different.in2 == std::byte{74}, "explicit launch bit");
        const auto at = static_cast<std::size_t>(different.in1 - pending.begin());
        for (unsigned flags : {2U, 10U, 70U, 82U, 98U, 194U}) {
            auto bad = pending;
            bad.at(at) = std::byte(flags);
            require(!decode_column(bad, left, 55), "conflicting source, marker or item");
        }
        body.splash().lingering = false;
        flight.projectile.item = items::splash_potion;
        require(encode_column(level, 55) == old, "removing the dose restores the old stream exactly");
    }
}

CIRCUIT_TEST("a saved splash potion retains the complete carried stack and ownership in each level") {
    for (const auto id : releases) for (auto host : {ow, DimensionId::the_nether, DimensionId::the_end}) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.dimension = host;
        level.chunks.pop_back();
        level.entities.pop_back();
        const ChunkKey home{host, left.pos};
        const auto original = storage::encode_checkpoint(c);
        const auto baseline = encode_column(level, 55);
        auto extra = saving_format(c).value();
        extra.splashes = true;
        require(!storage::decode_checkpoint(encode_header(c, extra)), "a marker needs a potion");
        auto& body = level.entities.back();
        const auto prior = body;
        body.set_kind(EntityKind::splash);
        body.splash().in_water = true;
        auto& flight = body.splash().thrown.emplace(SnowballThrow{shot.owner, -0.f, 85.f, true, {items::splash_potion, 1}});
        const auto plain = encode_column(level, 55);
        require(plain.at(11) == std::byte{111} && plain.at(15) == std::byte{55} &&
                decode_column(plain, home, 55) == level && !decode_column(plain, home, 54),
                "independent marker without a custom component");
        flight.left_owner = false;
        const auto close = encode_column(level, 55);
        flight.left_owner = true;
        const auto difference = std::ranges::mismatch(plain, close);
        require(difference.in1 != plain.end() && difference.in2 != close.end() && *difference.in1 == std::byte{3} &&
                *difference.in2 == std::byte{2}, "one complete stack before and after separation");
        const auto at = static_cast<std::size_t>(difference.in1 - plain.begin());
        const auto malformed = [&](auto edit) {
            auto raw = plain;
            edit(raw);
            require(!decode_column(raw, home, 55), "invalid splash potion column");
        };
        for (const auto flags : {0, 1, 4, 8, 128, 255})
            malformed([&](auto& b) { b.at(at) = std::byte(flags); });
        malformed([&](auto& b) { std::fill_n(b.begin() + at - 9, 9, std::byte{}); });
        malformed([&](auto& b) { std::fill_n(b.begin() + at + 1, 16, std::byte{}); });
        for (auto offset : {17, 21})
            malformed([&](auto& b) { std::fill_n(b.begin() + at + offset, 4, std::byte{255}); });
        malformed([](auto& b) { b.erase(b.begin() + 8, b.begin() + 12); });
        malformed([](auto& b) { b.at(11) = std::byte{104}; });
        malformed([&](auto& b) { b.insert(b.begin() + 8, plain.begin() + 8, plain.begin() + 12); });
        const auto version = BundleRegistry::select_for_replay(id, portal_rules).value()->protocol;
        const auto patch = [](int v) { return ComponentPatch::make(v, {{0, {std::byte{10}, std::byte{0}}}}, {}, {}); };
        flight.projectile.components = patch(version == 769 ? 772 : 769);
        require(!saving_format(c), "no cross-version component data");
        flight.projectile.components = patch(version);
        const auto carried = encode_column(level, 55);
        require(carried != plain && decode_column(carried, home, 55) == level, "the original components survive");
        const auto packed = storage::encode_checkpoint(c);
        const auto restored = storage::decode_checkpoint(packed);
        require(restored == c && storage::encode_checkpoint(*restored) == packed, "canonical world image");
        bool refused{};
        try { (void)encode_header(c, {55}); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "cannot drop an in-flight splash potion");
        c.rules_id = player_rules;
        require(!saving_format(c), "no older rules");
        c.rules_id = portal_rules;
        body.last_tick = c.state.time + 1;
        require(!saving_format(c), "no future potion turn");
        body.last_tick = 0;
        body.seeded = false;
        body.own_random = 0;
        require(!saving_format(c), "the original flight stream is required");
        body = prior;
        require(storage::encode_checkpoint(c) == original && encode_column(level, 55) == baseline,
                "old projectile records stay byte-identical");
    }
}

CIRCUIT_TEST("a bottle round trip preserves an independent stream and one custom item in every level") {
    for (const auto id : releases) for (auto host : {ow, DimensionId::the_nether, DimensionId::the_end}) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.dimension = host;
        level.chunks.pop_back();
        level.entities.pop_back();
        const ChunkKey home{host, left.pos};
        const auto original = storage::encode_checkpoint(c);
        const auto baseline = encode_column(level, 55);
        auto extra = saving_format(c).value();
        extra.bottles = true;
        require(!storage::decode_checkpoint(encode_header(c, extra)), "a marker needs a bottle");

        auto& bottle = level.entities.back();
        const auto previous = bottle;
        bottle.set_kind(EntityKind::experience_bottle);
        bottle.experience_bottle().in_water = true;
        auto& shot_data = bottle.experience_bottle().thrown.emplace(SnowballThrow{shot.owner, -0.f, 85.f, true});
        const auto plain = encode_column(level, 55);
        require(plain.at(11) == std::byte{104} && plain.at(15) == std::byte{55} &&
                decode_column(plain, home, 55) == level && !decode_column(plain, home, 54), "independent of egg markers");
        const auto field = std::ranges::search(plain, protocol::as_bytes("ticks"));
        require(!field.empty() && field.begin() - plain.begin() >= 35, "complete random state, flags and owner");
        const auto off = static_cast<std::size_t>(field.begin() - plain.begin()) - 26;
        require(plain.at(off) == std::byte{1}, "left the thrower");
        auto malformed = [&](auto edit) {
            auto raw = plain;
            edit(raw);
            require(!decode_column(raw, home, 55), "invalid bottle column");
        };
        for (const auto flags : {2, 3, 4, 8, 128, 255})
            malformed([&](auto& b) { b.at(off) = std::byte(flags); });
        malformed([&](auto& b) { std::fill_n(b.begin() + off - 9, 9, std::byte{}); });
        malformed([&](auto& b) { b.at(off - 8) = std::byte{1}; });
        malformed([&](auto& b) { std::fill_n(b.begin() + off + 1, 16, std::byte{}); });
        for (auto field_at : {17, 21})
            malformed([&](auto& b) { std::fill_n(b.begin() + off + field_at, 4, std::byte{255}); });
        malformed([](auto& b) { b.erase(b.begin() + 8, b.begin() + 12); });
        malformed([](auto& b) { b.at(11) = std::byte{101}; });
        malformed([&](auto& b) { b.insert(b.begin() + 8, plain.begin() + 8, plain.begin() + 12); });

        const auto version = BundleRegistry::select_for_replay(id, portal_rules).value()->protocol;
        const auto patch = [](int v) { return ComponentPatch::make(v, {{0, {std::byte{10}, std::byte{0}}}}, {}, {}); };
        shot_data.projectile = {items::experience_bottle, 1, 0, patch(version == 769 ? 772 : 769)};
        require(!saving_format(c), "no cross-version component data");
        shot_data.projectile = {items::experience_bottle, 1, 0, patch(version)};
        const auto carried = encode_column(level, 55);
        require(carried.at(off) == std::byte{3} && decode_column(carried, home, 55) == level, "one item appearance");
        for (auto count : {0, 2, 64}) {
            auto bad = carried;
            bad.at(off + 27) = std::byte(count);
            require(!decode_column(bad, home, 55), "the carried bottle cannot become a stack");
        }
        const auto packed = storage::encode_checkpoint(c);
        const auto restored = storage::decode_checkpoint(packed);
        require(restored == c && digest(restored->state) == digest(c.state) &&
                storage::encode_checkpoint(*restored) == packed, "owner, appearance, signed angle and RNG preserved");
        bool refused{};
        try { (void)encode_header(c, {55}); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "cannot demote an in-flight bottle");
        auto& other = level.entities.front();
        const auto was = other;
        other.set_kind(EntityKind::egg);
        other.egg().thrown = SnowballThrow{shot.owner};
        const auto pair = storage::encode_checkpoint(c);
        require(pair.at(11) == std::byte{104} && pair.at(15) == std::byte(host == ow ? 101 : 103) &&
                storage::decode_checkpoint(pair) == c, "the two payloads share neither tag nor flag");
        other = was;
        c.rules_id = player_rules;
        require(!saving_format(c), "requires v15");
        c.rules_id = portal_rules;
        bottle.last_tick = c.state.time + 1;
        require(!saving_format(c), "no future bottle turn");
        bottle.last_tick = 0;
        bottle.seeded = false;
        bottle.own_random = 0;
        require(!saving_format(c), "the yield stream must be present");
        bottle = previous;
        require(storage::encode_checkpoint(c) == original && encode_column(level, 55) == baseline,
                "unmarked saves remain byte-identical");
    }
}
CIRCUIT_TEST("endermite pursuit and the protected hit travel with the occupied column") {
    for (const auto id : releases) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.chunks.pop_back();
        level.entities.pop_back();
        const ChunkKey home{ow, left.pos};
        auto& e = level.entities.back();
        e.set_kind(EntityKind::endermite);
        auto& m = e.endermite();
        m.hurt_time = 8;
        m.health = 5.5f;
        const auto idle = storage::encode_checkpoint(c);
        const auto old = saving_format(c).value();
        const auto idle_digest = digest(c.state);
        require(old.endermites && !old.endermite_activity && old.wire() == 107, "before activity");
        m.activity = {{UINT64_MAX, UINT64_C(4294967309)}, 2.5f, 599, 19, 6, 4, 8, 100};
        const auto bytes = storage::encode_checkpoint(c);
        const auto recovered = storage::decode_checkpoint(bytes);
        require(recovered == c && bytes.at(11) == std::byte{109} && bytes.at(15) == std::byte{107} &&
                digest(recovered->state) != idle_digest && storage::encode_checkpoint(*recovered) == bytes,
                "complete identity and independent clocks");
        bool refused{};
        try { (void)encode_header(c, old); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "a 107 header cannot represent pursuit");
        const auto raw = encode_column(level, 55);
        require(decode_column(raw, home, 55) == level && raw.at(11) == std::byte{109} &&
                raw.at(15) == std::byte{107}, "column round trip");
        const auto field = std::ranges::search(raw, protocol::as_bytes("ticks"));
        require(!field.empty() && field.begin() - raw.begin() > 46, "activity fields are present");
        const auto start = field.begin() - raw.begin() - 28;
        const auto invalid = [&](auto edit) {
            auto altered = raw;
            edit(altered);
            require(!decode_column(altered, home, 55), "reject invalid activity");
        };
        invalid([&](auto& b) { std::fill_n(b.begin() + start, 16, std::byte{}); });
        invalid([&](auto& b) { std::fill_n(b.begin() + start, 27, std::byte{}); });
        invalid([&](auto& b) { std::fill_n(b.begin() + start + 16, 4, std::byte{255}); });
        invalid([&](auto& b) { b.at(start + 20) = std::byte{3}; });
        invalid([&](auto& b) { b.at(start + 22) = std::byte{21}; });
        invalid([&](auto& b) { b.at(start + 23) = std::byte{61}; });
        invalid([&](auto& b) { b.at(start + 24) = std::byte{11}; });
        invalid([&](auto& b) { b.at(start + 25) = std::byte{10}; });
        invalid([&](auto& b) { b.at(start + 26) = std::byte{101}; });
        invalid([](auto& b) { b.erase(b.begin() + 12, b.begin() + 16); });
        invalid([](auto& b) { b.erase(b.begin() + 8, b.begin() + 12); });
        const Path root = "/pursuit";
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        ColumnIndex found;
        bool unsupported{};
        const auto all = stage_columns(fs, root, 1, c, {}, nullptr, damaged).value();
        require(load_columns(fs, root, 1, all.bytes, 55, found, unsupported, damaged) == c && !unsupported,
                "world header and occupied column");
        m.activity = {};
        m.activity.arrow_fire = 79;
        const auto fire = storage::encode_checkpoint(c);
        require(fire.at(11) == std::byte{109} && storage::decode_checkpoint(fire) == c &&
                decode_column(encode_column(level, 55), home, 55) == level && digest(c.state) != idle_digest,
                "an arrow fire clock alone survives world and column saves");
        m.activity = {};
        require(storage::encode_checkpoint(c) == idle && storage::decode_checkpoint(idle) == c &&
                digest(c.state) == idle_digest, "clearing activity restores 107 bytes and digest");
    }
}

CIRCUIT_TEST("endermite columns keep the lifetime and head angles across partial checkpoints") {
    for (const auto id : releases) for (const auto host : {ow, DimensionId::the_nether, DimensionId::the_end}) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.dimension = host;
        level.chunks.pop_back();
        level.entities.pop_back();
        const ChunkKey home{host, left.pos};
        const auto plain = storage::encode_checkpoint(c);
        const auto original = level.entities.back();
        auto extra = saving_format(c).value();
        extra.endermites = true;
        require(!storage::decode_checkpoint(encode_header(c, extra)), "spurious endermite marker");
        auto& e = level.entities.back();
        e.set_kind(EntityKind::endermite);
        auto& m = e.endermite();
        m.yaw = -127.f;
        m.pitch = 29.f;
        m.head_yaw = -0.f;
        m.health = 6.5f;
        m.hurt_time = 8;
        m.lifetime = 2399;
        const auto bytes = storage::encode_checkpoint(c);
        const auto restored = storage::decode_checkpoint(bytes);
        require(bytes.at(11) == std::byte{107} && bytes.at(15) == std::byte{55} &&
                restored == c && storage::encode_checkpoint(*restored) == bytes &&
                digest(restored->state) == digest(c.state), "independent lifetime, signed zero and stream");
        const auto raw = encode_column(level, 55);
        require(raw.at(11) == std::byte{107} && raw.at(15) == std::byte{55} &&
                decode_column(raw, home, 55) == level && !decode_column(raw, home, 54), "one owning column");
        const auto field = std::ranges::search(raw, protocol::as_bytes("ticks"));
        require(!field.empty() && field.begin() - raw.begin() >= 30, "complete endermite extension");
        const auto offset = static_cast<std::size_t>(field.begin() - raw.begin()) - 21;
        require(raw.at(offset) == std::byte{9} && raw.at(offset + 1) == std::byte{95} &&
                raw.at(offset + 18) == std::byte{8} && raw.at(offset + 19) == std::byte{0}, "stored lifetime and damage");
        const auto malformed = [&](auto change) {
            auto altered = raw;
            change(altered);
            require(!decode_column(altered, home, 55), "invalid endermite column");
        };
        malformed([&](auto& b) { b.at(offset + 1) = std::byte{96}; });
        malformed([&](auto& b) { b.at(offset + 18) = std::byte{11}; });
        malformed([&](auto& b) { b.at(offset + 19) = std::byte{1}; });
        malformed([&](auto& b) { std::fill_n(b.begin() + offset - 9, 9, std::byte{}); });
        for (const auto field : {2, 6, 10, 14})
            malformed([&](auto& b) { std::fill_n(b.begin() + offset + field, 4, std::byte{255}); });
        malformed([](auto& b) { b.erase(b.begin() + 8, b.begin() + 12); });
        malformed([](auto& b) { b.at(11) = std::byte{105}; });
        malformed([&](auto& b) { b.insert(b.begin() + 8, raw.begin() + 8, raw.begin() + 12); });
        const Path root = "/endermites";
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        const std::set<ChunkKey> none;
        const auto all = stage_columns(fs, root, 1, c, {}, nullptr, damaged).value();
        const auto next = stage_columns(fs, root, 1, c, all.columns, &none, damaged).value();
        bool unsupported{};
        ColumnIndex found;
        require(next.columns == all.columns && load_columns(fs, root, 1, next.bytes, 55, found, unsupported, damaged) == c &&
                !unsupported && found == all.columns, "cold column reused");
        bool refused{};
        try { (void)encode_header(c, {55}); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "cannot hide an endermite");
        c.rules_id = player_rules;
        require(!saving_format(c), "requires v15");
        c.rules_id = portal_rules;
        e.last_tick = 1;
        require(!saving_format(c), "future turn");
        e.last_tick = 0;
        e.position.x = 16;
        require(!saving_format(c), "missing host");
        e.position.x = 2;
        e.seeded = false;
        e.own_random = 0;
        require(!saving_format(c), "requires a random stream");
        e = original;
        require(storage::encode_checkpoint(c) == plain, "legacy world stays byte-identical");
    }
}

CIRCUIT_TEST("a player pearl keeps its flight level and renewal deadline independently of a bottle") {
    for (const auto id : releases) for (const auto host : {ow, DimensionId::the_nether, DimensionId::the_end}) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.dimension = host;
        level.chunks.pop_back();
        level.entities.pop_back();
        const ChunkKey home{host, left.pos};
        const auto original = storage::encode_checkpoint(c);
        const auto baseline = encode_column(level, 55);
        auto extra = saving_format(c).value();
        extra.pearls = true;
        require(!storage::decode_checkpoint(encode_header(c, extra)), "a marker needs a pearl");

        auto& pearl = level.entities.back();
        const auto previous = pearl;
        pearl.set_kind(EntityKind::ender_pearl);
        pearl.ender_pearl().in_water = true;
        pearl.ender_pearl().ticket_delay = 39;
        auto& data = pearl.ender_pearl().thrown.emplace(SnowballThrow{shot.owner, -0.f, 85.f, true});
        const auto plain = encode_column(level, 55);
        require(plain.at(11) == std::byte{105} && plain.at(15) == std::byte{55} &&
                decode_column(plain, home, 55) == level && !decode_column(plain, home, 54), "pearl marker alone");

        const auto field = std::ranges::search(plain, protocol::as_bytes("ticks"));
        require(!field.empty() && field.begin() - plain.begin() >= 36, "complete projectile state");
        const auto off = static_cast<std::size_t>(field.begin() - plain.begin()) - 27;
        require(plain.at(off) == std::byte{1} && plain.at(off + 25) == std::byte{39},
                "left the thrower with 39 turns to renewal");
        auto malformed = [&](auto edit) {
            auto raw = plain;
            edit(raw);
            require(!decode_column(raw, home, 55), "invalid pearl column");
        };
        // A column entered in this turn is renewed after forty turns (recorded, pearlA).
        malformed([&](auto& b) { b.at(off + 25) = std::byte{41}; });
        malformed([&](auto& b) { b.at(off) = std::byte{4}; });
        malformed([&](auto& b) { std::fill_n(b.begin() + off - 9, 9, std::byte{}); });
        malformed([&](auto& b) { std::fill_n(b.begin() + off + 1, 16, std::byte{}); });
        malformed([&](auto& b) { std::fill_n(b.begin() + off + 17, 4, std::byte{255}); });
        malformed([](auto& b) { b.erase(b.begin() + 8, b.begin() + 12); });
        malformed([](auto& b) { b.at(11) = std::byte{104}; });
        malformed([&](auto& b) { b.insert(b.begin() + 8, plain.begin() + 8, plain.begin() + 12); });

        const auto version = BundleRegistry::select_for_replay(id, portal_rules).value()->protocol;
        data.projectile = named(items::ender_pearl, 1, "mine", 0, version == 769 ? 772 : 769);
        require(!saving_format(c), "a foreign item patch is invalid");
        data.projectile = named(items::ender_pearl, 1, "mine", 0, version);
        const auto carried = encode_column(level, 55);
        require(carried.at(off) == std::byte{3} && decode_column(carried, home, 55) == level, "one item appearance");
        auto bad = carried;
        bad.at(off + 27) = std::byte{2};
        require(!decode_column(bad, home, 55), "the carried pearl cannot become a stack");
        const auto packed = storage::encode_checkpoint(c);
        const auto restored = storage::decode_checkpoint(packed);
        require(restored == c && digest(restored->state) == digest(c.state) &&
                storage::encode_checkpoint(*restored) == packed, "owner, item, water and reservation clock preserved");
        bool refused{};
        try { (void)encode_header(c, {55}); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "cannot demote a live pearl");
        auto& other = level.entities.front();
        const auto was = other;
        other.set_kind(EntityKind::experience_bottle);
        other.experience_bottle().thrown = SnowballThrow{shot.owner};
        const auto pair = storage::encode_checkpoint(c);
        require(pair.at(11) == std::byte{105} && pair.at(15) == std::byte{104} &&
                storage::decode_checkpoint(pair) == c, "distinct tags and custom items");
        other = was;
        c.rules_id = player_rules;
        require(!saving_format(c), "requires v15");
        c.rules_id = portal_rules;
        pearl.last_tick = c.state.time + 1;
        require(!saving_format(c), "no future turn");
        pearl.last_tick = 0;
        pearl.seeded = false;
        pearl.own_random = 0;
        require(!saving_format(c), "the throw stream must be present");
        pearl = previous;
        require(storage::encode_checkpoint(c) == original && encode_column(level, 55) == baseline,
                "unmarked saves remain byte-identical");
    }
}
CIRCUIT_TEST("offline pearls stay in the player header across untouched column generations") {
    for (const auto id : releases) {
        auto c = arrows(id);
        const auto protocol = BundleRegistry::select_for_replay(id, portal_rules).value()->protocol;
        auto& owner = c.state.players.emplace_back();
        owner.player = shot.owner;
        owner.avatar.emplace();
        const auto baseline = storage::encode_checkpoint(c);
        const Path root = "/offline-pearls";
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        const std::set<ChunkKey> none;
        const auto plain = stage_columns(fs, root, 1, c, {}, nullptr, damaged).value();
        auto& first = owner.pearls.emplace_back();
        first.uuid = {61, 1};
        first.dimension = DimensionId::the_nether;
        first.position = {-125.25, 74.5, 275.125};
        first.velocity = {-1.125, .75, .125};
        first.yaw = -0.f;
        first.pitch = 13.5f;
        first.left_owner = true;
        first.own_random = (1ULL << 48) - 1;
        first.projectile = named(items::ender_pearl, 1, "mine", 0, protocol);
        auto& second = owner.pearls.emplace_back();
        second.dimension = DimensionId::the_end;
        second.uuid = {61, 2};
        second.position = {1.5, 70, 2};
        const auto bytes = storage::encode_checkpoint(c);
        require(bytes.at(11) == std::byte{106} && bytes.at(15) == std::byte{55}, "no live marker on suspended players");
        const auto back = storage::decode_checkpoint(bytes);
        require(back == c && storage::encode_checkpoint(*back) == bytes && digest(back->state) == digest(c.state),
                "flight order, host, motion, item and UUID survive without their columns");
        const auto staged = stage_columns(fs, root, 1, c, plain.columns, &none, damaged).value();
        bool unsupported{};
        ColumnIndex found;
        require(staged.columns == plain.columns && staged.bytes != plain.bytes &&
                load_columns(fs, root, 1, staged.bytes, 55, found, unsupported, damaged) == c &&
                found == plain.columns && !unsupported, "header-only saves retain pristine columns");
        auto& level = c.state.level(ow);
        auto column = level;
        column.chunks.pop_back();
        column.entities.pop_back();
        auto raw = encode_column(column, 55);
        raw.insert(raw.begin() + 8, bytes.begin() + 8, bytes.begin() + 12);
        require(!decode_column(raw, left, 55), "columns never own offline pearls");
        bool refused{};
        try { (void)encode_header(c, {55}); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "cannot demote a player header");
        // Identity conflicts are caught before the encoder can emit a body.
        const auto uuid = second.uuid;
        for (const auto bad : {owner.pearls.front().uuid, level.entities.front().uuid,
                               circuit::entity::Uuid{owner.player.hi, owner.player.lo}, circuit::entity::Uuid{}}) {
            second.uuid = bad;
            require(!saving_format(c), "invalid or occupied UUID rejected before staging");
            bool blocked{};
            try { (void)encode_header(c, saving_format(*back).value()); }
            catch (const std::invalid_argument&) { blocked = true; }
            require(blocked, "an explicit marker cannot bypass identity checks");
        }
        second.uuid = uuid;
        const auto snapshot = second;
        const auto check_bad = [&](auto fault) {
            fault(second);
            require(!saving_format(c), "invalid player pearl rejected");
            require(!storage::decode_checkpoint(encode_header(c, saving_format(*back).value())), "invalid player pearl rejected on read");
            second = snapshot;
        };
        check_bad([](auto& p) { p.dimension = static_cast<DimensionId>(10); });
        check_bad([](auto& p) { p.position.x = std::numeric_limits<double>::quiet_NaN(); });
        check_bad([](auto& p) { p.position.y = 1e7; });
        check_bad([](auto& p) { p.velocity.z = std::numeric_limits<double>::infinity(); });
        check_bad([](auto& p) { p.own_random = 1ULL << 48; });
        check_bad([](auto& p) { p.pitch = std::numeric_limits<float>::quiet_NaN(); });
        check_bad([](auto& p) { p.projectile = {items::ender_pearl, 2}; });
        check_bad([&](auto& p) { p.projectile = named(items::ender_pearl, 1, "bad", 0, protocol == 769 ? 772 : 769); });
        level.presences.push_back({shot.owner, {}});
        require(!saving_format(c), "an offline player's pearls cannot accompany a presence");
        level.presences.clear();
        const auto old = level.entities.front();
        auto& flight = level.entities.front();
        flight.set_kind(EntityKind::ender_pearl);
        flight.ender_pearl().thrown = SnowballThrow{shot.owner};
        require(!saving_format(c), "same owner already has a live pearl");
        flight.ender_pearl().thrown->owner = {6, 7};
        const auto mixed = storage::encode_checkpoint(c);
        require(mixed.at(11) == std::byte{106} && mixed.at(15) == std::byte{105} &&
                mixed.at(19) == std::byte{55} && storage::decode_checkpoint(mixed) == c, "independent owners");
        flight = old;
        c.rules_id = player_rules;
        require(!saving_format(c), "requires v15");
        c.rules_id = portal_rules;
        owner.avatar.reset();
        require(!saving_format(c), "suspended pearls require an avatar");
        owner.avatar.emplace();
        owner.pearls.clear();
        require(storage::encode_checkpoint(c) == baseline, "unmarked players remain byte-identical");
    }
}

CIRCUIT_TEST("endermite traits round-trip in an occupied column with names and signed lifetime") {
    for (const auto id : releases) for (const auto host : {ow, DimensionId::the_nether, DimensionId::the_end}) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.dimension = host;
        level.chunks.pop_back();
        level.entities.pop_back();
        const ChunkKey home{host, left.pos};
        auto& e = level.entities.back();
        e.set_kind(EntityKind::endermite);
        const auto idle = storage::encode_checkpoint(c);
        require(idle.at(11) == std::byte{107}, "the original idle layout");
        require(e.set_animal_name({}, true), "visible without a name");
        e.endermite().activity.arrow_fire = 119;
        const auto prior = saving_format(c).value();
        const auto old = storage::encode_checkpoint(c);
        const auto old_column = encode_column(level, 55);
        require(prior.wire() == 120 && !prior.endermite_traits, "a display alone needs no new flags");
        require(e.set_endermite_traits({true, true, true, true, 8, -2, -0.}), "full set including signed zero");
        const auto bytes = storage::encode_checkpoint(c);
        const auto row = encode_column(level, 55);
        const auto restored = storage::decode_checkpoint(bytes);
        require(bytes.at(11) == std::byte{121} && bytes.at(15) == std::byte{120} && restored == c &&
                storage::encode_checkpoint(*restored) == bytes && digest(restored->state) == digest(c.state) &&
                row.size() == old_column.size() + 18 && decode_column(row, home, 55) == level,
                "all fields survive alongside the fire and display");
        bool refused{};
        try { (void)encode_header(c, prior); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "an older header cannot conceal the traits");
        const auto pattern = protocol::Writer().u8(127).f64(-0.).u8(8).i32(-2).take();
        const auto field = std::ranges::search(row, pattern);
        require(!field.empty(), "canonical order and signed bits");
        const auto at = field.begin() - row.begin();
        const auto reject = [&](auto damage) {
            auto bad = row;
            damage(bad);
            require(!decode_column(bad, home, 55), "a corrupt trait record cannot enter a cold column");
        };
        reject([&](auto& b) { b.at(at) = std::byte{255}; });
        reject([&](auto& b) { b.at(at) = std::byte{111}; });
        reject([&](auto& b) { std::fill_n(b.begin() + at + 1, 8, std::byte{255}); });
        reject([&](auto& b) { b.at(at + 9) = std::byte{0}; });
        reject([&](auto& b) { b.at(at + 9) = std::byte{11}; });
        reject([&](auto& b) { std::fill_n(b.begin() + at + 10, 4, std::byte{}); });
        reject([&](auto& b) { b.erase(b.begin() + at + 13); });
        reject([&](auto& b) { b.erase(b.begin() + 8, b.begin() + 12); });
        reject([&](auto& b) { b.insert(b.begin() + 8, row.begin() + 8, row.begin() + 12); });
        const Path root = "/mite-traits";
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        ColumnIndex found;
        bool unsupported{};
        const auto all = stage_columns(fs, root, 1, c, {}, nullptr, damaged).value();
        const std::set<ChunkKey> none;
        const auto next = stage_columns(fs, root, 1, c, all.columns, &none, damaged).value();
        require(next.columns == all.columns && load_columns(fs, root, 1, next.bytes, 55, found, unsupported, damaged) == c &&
                !unsupported && found == all.columns, "reuse the original cold column");
        for (const auto age : {INT32_MIN, -1, 0, 2399, 2400, INT32_MAX}) {
            e.endermite().set_lifetime(age);
            require(e.endermite().saved_lifetime() == age && storage::decode_checkpoint(storage::encode_checkpoint(c)) == c &&
                    decode_column(encode_column(level, 55), home, 55) == level, "signed lifetime boundary");
        }
        require(e.set_endermite_traits({}) && storage::encode_checkpoint(c) == old &&
                encode_column(level, 55) == old_column, "restore the exact previous bytes");
        e.endermite().activity = {};
        require(e.set_animal_name({}, false) && storage::encode_checkpoint(c) == idle, "restore marker 107");
    }
}

CIRCUIT_TEST("firework checkpoint 128 keeps the rolled fuse and validates the star list on each boundary") {
    for (auto id : releases) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.entities.front().arrow().shot = shot;
        auto& e = level.entities.back();
        e.set_kind(EntityKind::firework_rocket);
        auto& r = e.rocket();
        const auto version = BundleRegistry::select_for_replay(id, portal_rules).value()->protocol;
        const auto payload = [](int code, bool truncated = false) {
            const auto key = *protocol::ComponentCodec::for_protocol(code)->type_id("fireworks");
            auto value = protocol::Writer{}.varint(255).varint(1).varint(4).varint(1).i32(4321)
                                            .varint(0).boolean(true).boolean(false).take();
            if (truncated) value.pop_back();
            return ComponentPatch::make(code, {{key, std::move(value)}}, {}, {});
        };
        r = {shot.owner, {items::firework_rocket, 99, 0, payload(version)}, true, true, -0.f, 90.f, 2571, 2571, 1};
        const auto packed = storage::encode_checkpoint(c);
        require(packed.at(11) == std::byte{128} && packed.at(15) == std::byte{90}, "separate markers");
        const auto restored = storage::decode_checkpoint(packed);
        require(restored == c && storage::encode_checkpoint(*restored) == packed &&
                digest(restored->state) == digest(c.state), "full entry, high flight, signed heading and original fuse");
        LevelDump column;
        column.dimension = ow;
        column.chunks.push_back(level.chunks.back());
        column.entities.push_back(e);
        auto raw = encode_column(column, 55);
        require(raw.at(11) == std::byte{128} && decode_column(raw, right, 55) == column, "independent rocket column");
        const auto prefix = protocol::Writer{}.uuid({shot.owner.hi, shot.owner.lo}).boolean(true).boolean(true)
                                    .f32(-0.f).f32(90.f).i32(2571).i32(2571).u16(1).take();
        const auto at = std::ranges::search(raw, prefix);
        require(!at.empty(), "rocket fields");
        at.end()[-1] = std::byte{0};
        require(!decode_column(raw, right, 55), "star count cannot be edited independently of the stack");
        const auto original = r;
        const auto reject = [&](auto edit) {
            edit(r);
            require(!saving_format(c), "unsafe rocket record");
            r = original;
        };
        reject([](auto& x) { ++x.life; });
        reject([](auto& x) { x.life = -1; });
        reject([](auto& x) { ++x.lifetime; });
        reject([](auto& x) { x.explosions = 0; });
        reject([](auto& x) { x.explosions = 257; });
        reject([](auto& x) { x.projectile.item = items::arrow; });
        reject([](auto& x) { x.projectile.count = 0; });
        reject([](auto& x) { x.pitch = std::numeric_limits<float>::quiet_NaN(); });
        reject([&](auto& x) { x.projectile.components = payload(version == 769 ? 772 : 769); });
        reject([&](auto& x) { x.projectile.components = payload(version, true); });
        reject([](auto& x) { x.projectile.components = {}; });
        r = {{}, {items::firework_rocket, 1}, true, true, 0, 45, 0, 26, 0};
        require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "unowned dispenser rocket");
        c.rules_id = player_rules;
        require(!saving_format(c), "fireworks require v15");
    }
}
CIRCUIT_TEST("marker 134 retains independent projectile tags alongside ownerless arrow history") {
    using circuit::gameplay::EntityTags;
    for (const auto id : releases) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        auto& e = level.entities.back();
        auto& a = e.arrow();
        auto& origin = a.shot.emplace();
        origin.has_origin = origin.ownerless = origin.pickup_disabled = true;
        origin.projectile = {items::spectral_arrow, 1};
        a.spectral_duration = -1;
        const auto original = storage::encode_checkpoint(c);
        const auto previous = digest(c.state);
        require(original.at(11) == std::byte{130}, "no labels on a weaponless spectral arrow");
        const auto labels = EntityTags::make({"xy", "zz"}).value();
        require(e.set_projectile_tags(labels) && e.projectile_tags() == labels && digest(c.state) != previous,
                "tags affect the world identity");
        const auto packed = storage::encode_checkpoint(c);
        require(packed.at(11) == std::byte{134} && packed.at(15) == std::byte{130} &&
                storage::decode_checkpoint(packed) == c, "history and tags compose with untagged arrows");
        auto duplicate = e;
        require(duplicate.set_projectile_tags(EntityTags::make({"zz", "xy"}).value()) &&
                duplicate != e && e.projectile_tags() == labels, "ordered labels remain independent on a copy");
        Entity cow(EntityKind::cow);
        require(!cow.set_projectile_tags(labels), "unrelated records cannot silently take projectile labels");
        LevelDump column;
        column.dimension = ow;
        column.chunks.push_back(level.chunks.back());
        column.entities.push_back(e);
        const auto raw = encode_column(column, 55);
        require(raw.at(11) == std::byte{134} && decode_column(raw, right, 55) == column,
                "the column can be decoded independently");
        const auto needle = protocol::Writer{}.varint(2).string("xy").string("zz").take();
        const auto at = std::ranges::search(raw, needle);
        require(!at.empty(), "two ordered tags");
        const auto pos = static_cast<std::size_t>(at.begin() - raw.begin());
        for (unsigned fault = 0; fault < 4; ++fault) {
            auto bad = raw;
            switch (fault) {
            case 0: bad.at(pos + 5) = bad.at(pos + 2); bad.at(pos + 6) = bad.at(pos + 3); break;
            case 1: bad.at(pos + 2) = std::byte{0xff}; break;
            case 2: bad.at(pos) = std::byte{}; break;
            case 3: bad.erase(bad.begin() + 8, bad.begin() + 12); break;
            }
            require(!decode_column(bad, right, 55), "duplicate, malformed, inconsistent or unmarked tags");
        }
        const auto reject = [&](auto change) {
            auto bad = c;
            change(bad.state.level(ow).entities.back().arrow());
            require(!saving_format(bad), "invalid owner, impact, duration or pickup combination");
        };
        reject([](auto& x) { x.shot->owner = shot.owner; });
        reject([](auto& x) { x.shot->creative_only = true; });
        reject([](auto& x) { x.shot->has_origin = false; });
        reject([](auto& x) { x.shot->projectile = {}; });
        reject([](auto& x) { x.spectral_duration = -2; });
        reject([](auto& x) {
            x.shot->launched = x.shot->recorded_air = true;
            x.shot->last_impact = blocks::stone();
        });
        c.rules_id = player_rules;
        require(!saving_format(c), "older rules cannot use tagged projectile histories");
        c.rules_id = portal_rules;
        require(e.set_projectile_tags({}) && storage::encode_checkpoint(c) == original && digest(c.state) == previous,
                "dropping the final label restores the previous marker and state");
        auto marked = saving_format(c).value();
        marked.projectile_tags = true;
        require(!storage::decode_checkpoint(encode_header(c, marked)), "unused label marker is noncanonical");
    }
}
CIRCUIT_TEST("marker 135 distinguishes summoned throws from a missing player and never grants a pearl ticket") {
    using circuit::gameplay::EntityTags;
    for (const auto id : releases) {
        for (auto kind : {EntityKind::snowball, EntityKind::egg, EntityKind::experience_bottle, EntityKind::ender_pearl}) {
            auto c = arrows(id);
            auto& level = c.state.level(ow);
            level.entities.pop_back();
            level.chunks.pop_back();
            auto& e = level.entities.back();
            e.set_kind(kind);
            auto& flight = (kind == EntityKind::snowball ? e.snowball().thrown :
                            kind == EntityKind::egg ? e.egg().thrown :
                            kind == EntityKind::experience_bottle ? e.experience_bottle().thrown :
                            e.ender_pearl().thrown).emplace(SnowballThrow{shot.owner, -0.f, 27.75f, false});
            const auto owned = flight;
            const auto legacy = storage::encode_checkpoint(c);
            const auto old = encode_column(level, 55);
            const auto prior = digest(c.state);
            auto redundant = saving_format(c).value();
            redundant.ownerless_throws = true;
            require(!storage::decode_checkpoint(encode_header(c, redundant)), "an owned throw does not need marker 135");
            flight.owner = {};
            require(!saving_format(c), "missing player identity");
            flight.ownerless = true;
            const auto before = digest(c.state);
            const auto fresh = storage::encode_checkpoint(c);
            require(fresh.at(11) == std::byte{135} && before != prior && storage::decode_checkpoint(fresh) == c,
                    "an explicit ownerless throw before launch");
            flight.left_owner = true;
            const auto departed = storage::encode_checkpoint(c);
            require(departed != fresh && storage::decode_checkpoint(departed) == c,
                    "the two ownerless flags are independent before the first advance");
            flight.launched = true;
            require(digest(c.state) != before, "launch state affects the digest");
            const auto raw = encode_column(level, 55);
            require(raw.at(11) == std::byte{135} && raw.size() + 12 == old.size() && decode_column(raw, left, 55) == level,
                    "the marker adds four bytes and the absent owner saves sixteen");
            const bool pearl = kind == EntityKind::ender_pearl;
            const auto flags = kind == EntityKind::snowball ? 27 : 13;
            const auto prefix = protocol::Writer{}.u8(static_cast<std::uint8_t>(flags)).f32(-0.f).f32(27.75f).take();
            const auto field = std::ranges::search(raw, prefix);
            require(!field.empty(), "throw flags immediately precede the two angles");
            const auto pos = static_cast<std::size_t>(field.begin() - raw.begin());
            const auto corrupt = [&](auto change) {
                auto copy = raw;
                change(copy);
                require(!decode_column(copy, left, 55), "inconsistent throw marker, flags or pearl renewal");
            };
            corrupt([](auto& row) { row.erase(row.begin() + 8, row.begin() + 12); });
            corrupt([&](auto& row) { row.at(pos) |= std::byte{64}; });
            if (kind != EntityKind::snowball)
                corrupt([&](auto& row) { row.at(pos) |= std::byte{32}; });
            corrupt([&](auto& row) {
                row.at(pos) &= kind == EntityKind::snowball ? std::byte{239} : std::byte{247};
                row.at(pos) |= kind == EntityKind::snowball ? std::byte{32} : std::byte{16};
            });
            if (pearl) {
                corrupt([&](auto& row) { row.at(pos + 9) = std::byte{1}; });
                e.ender_pearl().ticket_delay = 1;
                require(!saving_format(c), "an ownerless pearl cannot be a ticket source");
                e.ender_pearl().ticket_delay = 0;
            }
            require(e.set_projectile_tags(EntityTags::make({"named"}).value()), "projectile tag");
            const auto mixed = storage::encode_checkpoint(c);
            require(mixed.at(11) == std::byte{135} && mixed.at(15) == std::byte{134} &&
                    storage::decode_checkpoint(mixed) == c, "ordered tag and owner markers compose");
            require(e.set_projectile_tags({}), "remove tag");
            flight.owner = shot.owner;
            require(!saving_format(c), "an ownerless throw excludes a player key");
            flight.ownerless = false;
            require(!saving_format(c), "legacy player records have no separate launch bit");
            flight = owned;
            require(storage::encode_checkpoint(c) == legacy && encode_column(level, 55) == old && digest(c.state) == prior,
                    "unmodified player shots have their original bytes and digest");
        }
    }
}
CIRCUIT_TEST("arrow data and spectral duration use independent high bits under marker 130") {
    const auto custom = [](int protocol) {
        return ComponentPatch::make(protocol, {{0, {std::byte{10}, std::byte{1}, std::byte{}, std::byte{1},
                                                    std::byte{120}, std::byte{1}, std::byte{}}}}, {}, {});
    };
    auto c = arrows("java-1.21.8");
    auto& level = c.state.level(ow);
    level.entities.pop_back();
    level.chunks.pop_back();
    auto& e = level.entities.back();
    auto& a = e.arrow();
    auto& shot = a.shot.emplace();
    shot.has_origin = shot.ownerless = true;
    shot.projectile = {items::spectral_arrow, 1, 0, custom(772)};
    a.spectral_duration = 4427;
    const auto direct = encode_column(level, 55);
    const auto before = digest(c.state);
    shot.copies_data = true;
    const auto mirrored = encode_column(level, 55);
    require(mirrored.size() == direct.size() && digest(c.state) != before &&
            decode_column(mirrored, left, 55) == level &&
            storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "one source for the two copies");
    auto changed = std::ranges::mismatch(direct, mirrored);
    require(changed.in1 != direct.end() && *changed.in1 == std::byte{81} && *changed.in2 == std::byte{209} &&
            std::equal(changed.in1 + 1, direct.end(), changed.in2 + 1), "only the shot flags differ");
    const auto history = protocol::Writer{}.u8(168).i32(4427).take();
    require(!std::ranges::search(mirrored, history).empty(), "the independent duration bit remains present");
    auto bad = mirrored;
    bad.at(static_cast<std::size_t>(changed.in1 - direct.begin())) &= std::byte{191};
    require(!decode_column(bad, left, 55), "copied data cannot outlive its launch record");
    require(!e.set_arrow_data(custom(772)), "cannot add a second data source");
    shot.projectile.components = custom(769);
    require(!saving_format(c), "no actor copy on the earlier release");
    shot.projectile.components = {};
    require(!saving_format(c), "the copied compound must be present");
    a.spectral_duration = 200;
    shot.projectile = {};
    shot.copies_data = false;
    require(!e.set_arrow_data(custom(769)) && e.set_arrow_data(custom(772)), "only the current detached compound");
    require(e.set_projectile_tags(circuit::gameplay::EntityTags::make({"faded"}).value()), "retain tags as well");
    const auto detached = storage::encode_checkpoint(c);
    const auto column = encode_column(level, 55);
    require(storage::decode_checkpoint(detached) == c && decode_column(column, left, 55) == level &&
            e.arrow_data() == custom(772), "the original cold record needs no carried ammunition");
    const auto bytes = e.arrow_data().added().front().value;
    const auto locate = std::ranges::search(column, bytes);
    require(!locate.empty(), "one standalone compound");
    auto broken = column;
    broken.at(static_cast<std::size_t>(locate.begin() - column.begin()) + 1) = std::byte{255};
    require(!decode_column(broken, left, 55), "reject noncanonical NBT before opening the column");
    shot.projectile = {items::spectral_arrow, 1};
    require(!saving_format(c), "a detached compound cannot shadow ammunition");
}

CIRCUIT_TEST("marker 135 keeps the whole unowned splash potion in the 111 layout") {
    for (const auto id : releases) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.entities.pop_back();
        level.chunks.pop_back();
        auto& e = level.entities.back();
        e.set_kind(EntityKind::splash);
        e.splash().in_water = true;
        auto& flight = e.splash().thrown.emplace(SnowballThrow{shot.owner, 12.5f, -7.25f, false,
                                                               {items::splash_potion, 1}});
        const auto old = encode_column(level, 55);
        const auto owned = digest(c.state);
        flight.owner = {};
        flight.ownerless = true;
        const auto fresh = storage::encode_checkpoint(c);
        require(fresh.at(11) == std::byte{135} && fresh.at(15) == std::byte{111} &&
                digest(c.state) != owned && storage::decode_checkpoint(fresh) == c,
                "one unowned potion can select the marker without a second throwable");
        const auto before = digest(c.state);
        flight.launched = flight.left_owner = true;
        const auto raw = encode_column(level, 55);
        require(raw.size() + 12 == old.size() && digest(c.state) != before && decode_column(raw, left, 55) == level,
                "preserve launch, separation, water drag and the mandatory stack without a UUID");
        const auto prefix = protocol::Writer{}.u8(15).f32(12.5f).f32(-7.25f).take();
        const auto hit = std::ranges::search(raw, prefix);
        require(!hit.empty(), "unowned splash flags immediately precede the angles");
        auto early = raw;
        early.at(static_cast<std::size_t>(hit.begin() - raw.begin())) = std::byte{7};
        const auto departed = decode_column(early, left, 55);
        require(departed && departed->entities.back().splash().thrown->left_owner &&
                !departed->entities.back().splash().thrown->launched, "departure before launch is explicit");
        for (const auto flags : {11, 13, 23, 47}) {
            auto copy = raw;
            copy.at(static_cast<std::size_t>(hit.begin() - raw.begin())) = std::byte(flags);
            require(!decode_column(copy, left, 55), "reject a missing launch, owner, potion or unknown flag");
        }
        auto copy = raw;
        copy.erase(copy.begin() + 8, copy.begin() + 12);
        require(!decode_column(copy, left, 55), "111 by itself does not permit an absent owner");
        flight.projectile = {};
        require(!saving_format(c), "even a plain potion needs one complete carried item");
    }
}

CIRCUIT_TEST("marker 135 records Fire zero on an already launched 769 summon until it advances") {
    for (auto kind : {EntityKind::snowball, EntityKind::egg, EntityKind::experience_bottle,
                      EntityKind::ender_pearl, EntityKind::splash}) {
        auto c = arrows("java-1.21.4");
        auto& level = c.state.level(ow);
        level.entities.pop_back();
        level.chunks.pop_back();
        auto& e = level.entities.back();
        e.set_kind(kind);
        auto& flight = (kind == EntityKind::snowball ? e.snowball().thrown :
                        kind == EntityKind::egg ? e.egg().thrown :
                        kind == EntityKind::experience_bottle ? e.experience_bottle().thrown :
                        kind == EntityKind::splash ? e.splash().thrown : e.ender_pearl().thrown).emplace();
        if (kind == EntityKind::splash) flight.projectile = {items::splash_potion, 1};
        flight.ownerless = flight.launched = flight.left_owner = true;
        const auto initial = encode_column(level, 55);
        const auto normal = digest(c.state);
        flight.extinguished = true;
        const auto special = encode_column(level, 55);
        const auto different = std::ranges::mismatch(initial, special);
        const auto mask = kind == EntityKind::snowball ? std::byte{32} : std::byte{16};
        require(initial.size() == special.size() && different.in1 != initial.end() &&
                (*different.in1 ^ *different.in2) == mask &&
                std::equal(different.in1 + 1, initial.end(), different.in2 + 1),
                "only the zero fire bit changes on the column");
        require(decode_column(special, left, 55) == level && digest(c.state) != normal &&
                storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "distinct launch state");
        c.bundle_id = "java-1.21.8";
        require(!saving_format(c), "the newer release already defaults to zero fire");
        c.bundle_id = "java-1.21.4";
        flight.launched = flight.left_owner = false;
        require(!saving_format(c), "no redundant bit before launch");
        flight.ownerless = false;
        flight.owner = shot.owner;
        require(!saving_format(c), "no new bit on a player throw");
        flight.owner = {};
        flight.ownerless = flight.launched = flight.left_owner = true;
        flight.extinguished = false;
        require(initial == encode_column(level, 55) && digest(c.state) == normal, "ordinary flight bytes are stable");
    }
}

CIRCUIT_TEST("marker 139 keeps independent rocket clocks and unowned arrow damage without changing older records") {
    for (auto id : releases) {
        auto c = arrows(id);
        auto& level = c.state.level(ow);
        level.entities.pop_back();
        level.chunks.pop_back();
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        auto& a = level.entities.front();
        auto& shot = a.arrow().shot.emplace();
        shot.has_origin = shot.ownerless = shot.left_owner = true;
        shot.pickup_disabled = true;
        auto& f = level.entities.back();
        f.set_kind(EntityKind::firework_rocket);
        auto& r = f.rocket();
        r.projectile = {items::firework_rocket, 3};
        r.life = 7;
        r.lifetime = 31;
        r.angled = true;
        const auto old = storage::encode_checkpoint(c);
        const auto layout = saving_format(c).value();
        const auto sum = digest(c.state);
        require(!layout.launch_data && old.at(11) == std::byte{130} && r.flight(bundle.protocol).launched,
                "ordinary rocket age still implies launch");
        auto extra = layout;
        extra.launch_data = true;
        require(!storage::decode_checkpoint(encode_header(c, extra)), "no marker without matching data");
        require(a.set_arrow_damage(14.125), "explicit damage");
        const auto damage_sum = digest(c.state);
        require(damage_sum != sum && saving_format(c)->launch_data, "nondefault damage alone needs the marker");
        r.set_flight(bundle.protocol, {3127, false});
        require(shot.ownerless && !shot.launched && shot.left_owner && r.launch && digest(c.state) != damage_sum,
                "both clocks are independent and in the digest");
        const auto bytes = storage::encode_checkpoint(c);
        const auto decoded = storage::decode_checkpoint(bytes);
        require(bytes.at(11) == std::byte{139} && bytes.at(15) == std::byte{130} &&
                decoded == c && storage::encode_checkpoint(*decoded) == bytes &&
                digest(decoded->state) == digest(c.state), "round-trip with the preceding arrow marker");
        const auto column = encode_column(level, 55);
        require(column.at(11) == std::byte{139} && decode_column(column, left, 55) == level &&
                !decode_column(column, left, 54), "only a v15 column");
        MemoryFilesystem fs;
        ColumnIndex found;
        std::set<std::string> damaged;
        bool unsupported{};
        const Path root = "/summon-flight";
        const auto all = stage_columns(fs, root, 1, c, {}, nullptr, damaged).value();
        require(load_columns(fs, root, 1, all.bytes, 55, found, unsupported, damaged) == c &&
                !unsupported && found == all.columns, "cold columns recover all launch fields");
        const auto damage = protocol::Writer{}.u8(1).f64(14.125).take();
        const auto clock = protocol::Writer{}.u16(items::firework_rocket).u8(3).u16(0).i32(0).u8(1).i16(3127).take();
        const auto hit = std::ranges::search(column, damage);
        const auto start = std::ranges::search(column, clock);
        require(!hit.empty() && !start.empty(), "find both extensions");
        for (auto value : {2., -0., -1., 1025., std::numeric_limits<double>::infinity(),
                           std::numeric_limits<double>::quiet_NaN()}) {
            auto invalid = column;
            const auto replacement = protocol::Writer{}.f64(value).take();
            std::ranges::copy(replacement, invalid.begin() + (hit.begin() - column.begin()) + 1);
            require(!decode_column(invalid, left, 55), "noncanonical or corrupt damage");
        }
        for (auto value : {0, 2, 4, 255}) {
            auto invalid = column;
            invalid.at(static_cast<std::size_t>(start.end() - column.begin() - 3)) = std::byte(value);
            require(!decode_column(invalid, left, 55), "conflicting launch bits");
        }
        auto bad = column;
        bad.erase(bad.begin() + 8, bad.begin() + 12);
        require(!decode_column(bad, left, 55), "missing marker");
        bad = column;
        bad.at(11) = std::byte{137};
        require(!decode_column(bad, left, 55), "mob damage cannot masquerade as command damage");
        require(a.set_arrow_damage(2.) && saving_format(c)->launch_data, "rocket alone keeps the marker");
        r.owner = {41, 2};
        require(!saving_format(c), "a player rocket cannot use a summon override");
        r.owner = {};
        r.set_flight(bundle.protocol, {-1, false});
        require(bool(saving_format(c)) == (bundle.protocol == 769), "versioned fire sentinel");
        r.life = r.lifetime = 0;
        r.set_flight(bundle.protocol, {0, false});
        require(r.launch && storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,
                "the next turn expires a zero fuse");
        r.life = 7;
        r.lifetime = 31;
        r.launch.reset();
        const auto inferred = r.flight(bundle.protocol);
        r.launch = inferred;
        require(!saving_format(c), "redundant launch state");
        r.set_flight(bundle.protocol, inferred);
        require(!r.launch && digest(c.state) == sum && storage::encode_checkpoint(c) == old,
                "discarding both exceptions restores the previous bytes");
    }
}
} // namespace
