// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"

namespace circuit::test::avatar {
namespace {
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};
constexpr BlockPos cell{0, 0, 2};

struct Access : Host {
    net::ConnId observer{};
    std::size_t cursor{};
    const std::vector<int> changes{packet("block_update"), packet("block_changed_ack"),
                                   packet("container_set_slot"), packet("container_set_content")};
    const bool newer = bundle.protocol == 772;
    int sequence{};

    explicit Access(const char* version, std::string_view rules = portal_rules,
                    std::shared_ptr<const server::ServerData> data = {})
        : Host(version, rules, nullptr, rules == portal_rules ? 2 : 0, false, std::move(data), false, 2, false,
               engine_under_test()) {
        join();
        tick({SetGameRule{"randomTickSpeed", 0}});
        const auto peer = network.connect(bundle.protocol);
        observer = peer->id();
        network.admit({peer, {protocol::Uuid{2, 9}.text(), "Other", false, {}}, "en_us", 2, 127, 1});
        network.receive(observer, play("accept_teleportation").varint(1).take());
        tick();
    }

    BlockState state(std::string_view name, std::vector<registry::Property> values = {}) const {
        const auto index = registry::find_block(bundle.schema.content_release, name).value();
        return BlockState::registered(values.empty() ? registry::block(index).default_state :
                                      registry::state_of(index, values).value());
    }

    ItemStack permission(ItemStack stack, int block) const {
        // Direct CanPlaceOn sets include a tooltip flag on 769, and
        // empty exact and partial component matcher lists on 772.
        protocol::Writer w;
        w.varint(1).boolean(true).varint(2).varint(block).boolean(false).boolean(false);
        if (newer) w.varint(0).varint(0);
        else w.boolean(true);
        stack.components = ComponentPatch::make(bundle.protocol, {{11, w.take()}}, {}, {});
        return stack;
    }

    void hold(ItemStack item, BlockState target, bool other = false) {
        tick({place(cell, target), SetPlayerSlot{player, 36, other ? ItemStack{} : item},
              SetPlayerSlot{player, 45, other ? item : ItemStack{}}});
        require(engine->player(player)->slots[other ? 45 : 36] == item && engine->block(level, cell) == target, "setup");
        selected({});
        selected(observer, cursor, {});
    }

    void click(bool other = false) {
        input(play("use_item_on").varint(other ? 1 : 0).position({cell.x, cell.y, cell.z}).varint(1)
                  .f32(.5f).f32(1).f32(.5f).boolean(false).boolean(false).varint(++sequence).take());
        tick();
    }

    void block_result(BlockState result, bool changed, int hand = 36) {
        require(engine->block(level, cell) == result, "target state after the click");
        const auto& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
        const server::BlockPalette palette{tables, *evidence::ContentMapping::for_game_version(bundle.schema.content_release)};
        const auto update = wire.block_update({cell.x, cell.y, cell.z}, palette.wire(result));
        const auto actor = selected(changes);
        require(actor.size() == (changed ? 5 : 3) && actor[0] == update &&
                    actor[1] == wire.block_update({cell.x, cell.y + 1, cell.z}, 0) && actor.back() == wire.block_changed_ack(sequence),
                "both private block corrections precede the acknowledgement");
        if (changed) {
            auto slot = protocol::open_packet(actor[3]).value();
            require(actor[2] == update && slot.id == packet("container_set_slot") &&
                        slot.fields.varint() == 0 && slot.fields.varint().has_value() && slot.fields.i16() == hand,
                    "shared block change then the slot in the selected hand");
        }
        require(selected(observer, cursor, changes) == (changed ? std::vector<Bytes>{update} : std::vector<Bytes>{}),
                "only the actual change reaches another player");
    }
};

CIRCUIT_TEST("adventure is visible to both players on first admission without an intervening mode command") {
    for (auto version : versions) {
        Access h(version);
        const server::PlayerListEntry alice{{1, 5}, "Alice", {}, 2, true, 0, true};
        const server::PlayerListEntry other{{2, 9}, "Other", {}, 2, true, 0, true};
        const auto before = h.wire.player_info_add({}, true);
        const auto actor = h.wire.player_info_add({alice}, true);
        const auto peer = h.wire.player_info_add({other}, true);
        const auto flags = h.wire.player_abilities(0, .05f, .1f);
        const std::vector kinds{h.packet("player_info_update"), h.packet("player_abilities")};
        require(h.selected(kinds) == std::vector<Bytes>{flags, before, actor, peer}, "initial roster then the new arrival");
        require(h.selected(h.observer, h.cursor, kinds) == std::vector<Bytes>{flags, actor, peer},
                "the observer sees the existing player's adventure mode before their own entry");
    }
}

CIRCUIT_TEST("pumpkins and full beehives accept adventure shears without placement permission") {
    for (auto version : versions) {
        Access h(version);
        for (bool other : {false, true}) {
            for (bool hive : {false, true}) {
                const auto honey = [&](std::string amount) {
                    return h.state("beehive", {{"facing", "south"}, {"honey_level", std::move(amount)}});
                };
                const auto target = hive ? honey("5") : h.state("pumpkin");
                const auto result = hive ? honey("0") : h.state("carved_pumpkin", {{"facing", "north"}});
                h.hold({items::shears, 1}, target, other);
                h.click(other);
                const int hand = other ? 45 : 36;
                h.block_result(result, true, hand);
                const auto slots = h.engine->player(player)->slots;
                require(slots[hand] == ItemStack{items::shears, 1, 1} && slots[other ? 36 : 45].empty(),
                        "only the shears that performed the action wear once");
            }
        }
    }
}

CIRCUIT_TEST("adventure bone meal checks the held block predicate against the crop") {
    for (auto version : versions) {
        Access h(version);
        h.tick({place({cell.x, cell.y - 1, cell.z}, h.state("farmland", {{"moisture", "7"}}))});
        const ItemStack meal{items::bone_meal, 4};
        const auto wheat = h.newer ? 194 : 191;
        for (int permit : {0, 101, wheat}) {
            auto held = permit ? h.permission(meal, permit) : meal;
            h.hold(held, blocks::wheat());
            h.click();
            const auto after = h.engine->block(level, cell).value();
            const bool allowed = permit == wheat;
            require(after.is(BlockType::wheat) && (after.level() > 0) == allowed, "only a matching crop grows");
            h.block_result(after, allowed);
            if (allowed) --held.count;
            require(h.engine->player(player)->slots[36] == held, "one meal only for successful growth");
        }
    }
}

CIRCUIT_TEST("adventure glass bottles draw honey without a placement predicate or a dropped comb") {
    for (auto version : versions) {
        Access h(version);
        const auto full = h.state("beehive", {{"facing", "south"}, {"honey_level", "5"}});
        const auto empty = h.state("beehive", {{"facing", "south"}, {"honey_level", "0"}});
        for (int predicate : {0, 101, h.newer ? 872 : 865}) {
            const ItemStack bottle{items::glass_bottle, 1};
            h.hold(predicate ? h.permission(bottle, predicate) : bottle, full);
            h.click();
            h.block_result(empty, true);
            require(h.engine->player(player)->slots[36] == ItemStack{items::honey_bottle, 1},
                    "the single glass bottle is replaced and drops its old components");
            require(h.engine->dump().overworld().entities.empty(), "collecting honey does not shear the hive");
        }
    }
}

CIRCUIT_TEST("adventure TNT reacts to either hand and charges only the ignition item") {
    for (auto version : versions) {
        Access h(version);
        const auto explosive = h.state("tnt");
        for (bool off : {false, true}) {
            for (bool charge : {false, true}) {
                h.hold(charge ? ItemStack{items::fire_charge, 4} : ItemStack{items::flint_and_steel, 1}, explosive, off);
                h.click(off);
                h.block_result(blocks::air(), true, off ? 45 : 36);
                const auto remaining = charge ? ItemStack{items::fire_charge, 3} : ItemStack{items::flint_and_steel, 1, 1};
                const auto slots = h.engine->player(player)->slots;
                require(slots[off ? 45 : 36] == remaining && slots[off ? 36 : 45].empty(), "hand-specific cost");
                require(h.engine->dump().overworld().entities.size() == static_cast<std::size_t>(h.sequence),
                        "one primed entity per click");
            }
        }
    }
}

CIRCUIT_TEST("adventure buckets check the actual source or support while bottles keep water in place") {
    for (auto version : versions) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto air = blocks::air();
        const auto water = blocks::water_source();
        std::vector<std::byte> raw(5);
        raw.front() = std::byte{1};
        const auto type = static_cast<std::uint16_t>(bundle.protocol == 772 ? 42 : 41);
        const ItemStack potion{items::potion, 1, 0, ComponentPatch::make(bundle.protocol, {{type, std::move(raw)}}, {}, {})};
        const ItemStack bucket{items::bucket, 1};
        const ItemStack filled{items::water_bucket, 1};
        const ItemStack glass{items::glass_bottle, 1};
        const auto use = [&](const ItemStack& given, int permit, BlockState before, BlockState after, ItemStack result) {
            // Begin each ray before a prior source can spread into the scene.
            Access h(version);
            const auto contents = h.packet("container_set_content");
            h.tick({place({0, -1, 2}, blocks::stone())});
            const auto item = permit ? h.permission(given, permit) : given;
            h.hold(item, before);
            h.input(h.play("use_item").varint(0).varint(++h.sequence).f32(0).f32(45).take());
            h.tick();
            const auto actor = h.selected(h.changes);
            const auto other = h.selected(h.observer, h.cursor, h.changes);
            const auto final = result.empty() ? item : result;
            require(h.engine->block(level, cell) == after && h.engine->player(player)->slots[36] == final,
                    "the permission selects the actual world target and resulting stack");
            require(!actor.empty() && actor.back() == h.wire.block_changed_ack(h.sequence), "private use receipt last");
            if (result.empty()) {
                require(actor.size() == 1 && other.empty(), "a denial has only a receipt");
                return;
            }
            const bool change = before != after;
            require(actor.size() == (change ? 3 : 2), "one inventory and one receipt, plus the changed cell");
            auto window = protocol::open_packet(actor.front()).value();
            require(window.id == contents && window.fields.varint() == 0, "the hand replacement precedes the fluid update");
            const auto state = window.fields.varint().value();
            std::vector<server::WireStack> expected(player_slots);
            expected[36] = {h.item(result.item), result.count, result.damage, result.components};
            require(actor.front() == h.wire.container_content(0, state, expected, {}), "complete hand and potion components");
            if (change) {
                const auto packet = h.wire.block_update({cell.x, cell.y, cell.z}, after == water ? 86 : 0);
                require(actor[1] == packet && other == std::vector<Bytes>{packet}, "both clients receive the same fluid update");
            } else require(other.empty(), "a water bottle leaves the source alone");
        };
        use(filled, 0, air, air, {});
        use(filled, 101, air, air, {});
        use(filled, 1, air, water, bucket);
        use(bucket, 0, water, water, {});
        use(bucket, 1, water, water, {});
        use(bucket, 101, water, water, {});
        use(bucket, 35, water, air, filled);
        for (int permit : {0, 101, 35}) use(glass, permit, water, water, potion);
    }
}

CIRCUIT_TEST("adventure bucket publication belongs to the acting hand and the final writer only") {
    for (auto version : versions) {
        const auto air = blocks::air();
        const auto water = blocks::water_source();
        const ItemStack full{items::water_bucket, 1};
        const ItemStack empty{items::bucket, 1};
        for (bool legacy : {false, true}) {
            for (bool rewritten : {false, true}) {
                Access h(version, legacy ? player_rules : portal_rules);
                h.tick({place({0, -1, 2}, blocks::stone())});
                h.hold(legacy ? full : h.permission(full, 1), air, true);
                h.input(h.play("use_item").varint(1).varint(++h.sequence).f32(0).f32(45).take());
                if (rewritten) h.tick({place(cell, blocks::stone()), place(cell, water)});
                else h.tick();
                const auto slots = h.engine->player(player)->slots;
                require(h.engine->block(level, cell) == water && slots[36].empty() && slots[45] == empty,
                        "offhand alone supplies the water");
                const auto actor = h.selected(h.changes);
                const auto peer = h.selected(h.observer, h.cursor, h.changes);
                const auto update = h.wire.block_update({cell.x, cell.y, cell.z}, 86);
                const int index = legacy || rewritten ? 0 : 1;
                require(actor.size() == 3 && actor[index] == update &&
                            protocol::open_packet(actor[1 - index])->id == h.packet("container_set_content") &&
                            actor.back() == h.wire.block_changed_ack(h.sequence),
                        "legacy order and a later writer both override the actor's inventory-first order");
                require(peer == std::vector<Bytes>{update}, "the witness sees the final world once");
                h.tick();
                require(h.selected(h.changes).empty() && h.selected(h.observer, h.cursor, h.changes).empty(),
                        "no receipt or change escapes to the next tick");
            }
        }
    }
}

CIRCUIT_TEST("adventure item use cannot dislodge bound armor and does not publish a rejected swap") {
    for (auto version : versions) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {}).value());
        data->registries.push_back({"minecraft:enchantment", {"minecraft:binding_curse"}});
        data->components = server::component_context(bundle, data->registries);
        const auto* codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
        auto game = std::make_shared<GameData>();
        game->enchantments_of = [codec](const ComponentPatch& patch, bool stored) {
            return codec->enchantments_of(patch, stored);
        };
        const auto binding = data->components.id_of("enchantment", "minecraft:binding_curse").value();
        game->enchantment_effects[binding].prevent_armor_change = true;
        data->game = game;
        const std::vector<std::pair<std::uint32_t, int>> levels{{binding, 1}};
        const ItemStack bound{items::iron_helmet, 1, 0,
                              codec->with_enchantments({}, false, levels, false, 0, data->components).value()};
        const ItemStack held{items::diamond_helmet, 1};
        Access h(version, portal_rules, data);
        for (bool off : {false, true}) {
            h.tick({SetPlayerSlot{player, 5, bound}});
            h.hold(held, blocks::air(), off);
            h.input(h.play("use_item").varint(off).varint(++h.sequence).f32(0).f32(45).take());
            h.tick();
            const auto slots = h.engine->player(player)->slots;
            require(slots[5] == bound && slots[off ? 45 : 36] == held &&
                        h.selected(h.changes) == std::vector<Bytes>{h.wire.block_changed_ack(h.sequence)} &&
                        h.selected(h.observer, h.cursor, h.changes).empty(),
                    "a bound piece stays on and the hand receives only its private receipt");
        }
    }
}

CIRCUIT_TEST("pre-adventure player rules do not gain the new bottle interactions") {
    for (auto version : versions) {
        Access h(version, player_rules);
        const auto hive = h.state("beehive", {{"facing", "south"}, {"honey_level", "5"}});
        const ItemStack bottle{items::glass_bottle, 1};
        h.hold(bottle, hive);
        h.click();
        require(h.engine->block(level, cell) == hive && h.engine->player(player)->slots[36] == bottle,
                "the legacy hive keeps its honey");
        h.hold(bottle, blocks::water_source());
        h.input(h.play("use_item").varint(0).varint(++h.sequence).f32(0).f32(45).take());
        h.tick();
        require(h.engine->block(level, cell) == blocks::water_source() && h.engine->player(player)->slots[36] == bottle,
                "the legacy hand keeps the glass bottle");
    }
}

} // namespace
} // namespace circuit::test::avatar
