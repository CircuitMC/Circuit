// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/sessions.hpp"
#include "../../src/server/server_data.hpp"
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/net_fakes.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <algorithm>

namespace {
using namespace circuit;
using namespace circuit::test;
using Data = std::shared_ptr<server::ServerData>;
constexpr auto world = DimensionId::overworld;
constexpr BlockPos target{0, 0, 2};

BlockState pumpkin(const VersionBundle& bundle) {
    const auto type = registry::find_block(bundle.schema.content_release, "pumpkin");
    return BlockState::registered(registry::state_of(*type, {}).value());
}

Data tool_data(const VersionBundle& bundle, float chance = 1) {
    auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {}).value());
    data->registries.push_back({"minecraft:enchantment", {"minecraft:unbreaking"}});
    data->components = server::component_context(bundle, data->registries);
    auto game = std::make_shared<GameData>();
    const auto* codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
    game->enchantments_of = [codec](const ComponentPatch& patch, bool stored) {
        return codec->enchantments_of(patch, stored);
    };
    const auto id = data->components.id_of("enchantment", "minecraft:unbreaking").value();
    auto& effect = game->enchantment_effects[id].item_damage.emplace_back();
    effect.chance.a = chance;
    data->game = game;
    return data;
}

struct Tools {
    const VersionBundle& bundle;
    Data data;
    PlayerKey player;
    CommandQueue queue;
    std::unique_ptr<runtime::Engine> engine;
    view::Sessions sessions;
    server::Wire wire;
    MemoryNetwork network;
    MemoryOutbox out{network};
    net::ConnId id{};
    int seq{};

    Tools(const VersionBundle& b, Data d, std::uint8_t mode = 0, PlayerKey key = {1, 5},
          std::optional<std::uint64_t> seed = {})
        : bundle(b), data(std::move(d)), player(key),
          sessions(bundle, [&] {
              view::Sessions::Config cfg{2, 2, 1, 64, 1000, [](const auto&) { return Vec3{0.5, 0, 0.5}; }, mode};
              cfg.data = data;
              cfg.tool_seed = seed;
              cfg.allow_local_commands = true;
              return cfg;
          }(), queue), wire(bundle.protocol) {
        WorldDump state{};
        state.entity_namespace = entity::Uuid{89, 17};
        state.next_entity_id = 1;
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        if (data) options.data = data->game;
        engine = restore_engine(bundle, 7, state, options);
        sessions.restore(engine->dump());
        auto peer = network.connect(bundle.protocol);
        id = peer->id();
        network.admit({peer, {protocol::Uuid{key.hi, key.lo}.text(), "Alice", false, {}}, "en_us", 2, 127, 1});
        network.receive(id, play("accept_teleportation").varint(1).take());
        tick();
    }

    ItemStack enchanted(std::uint16_t item, int level = 3, bool stored = false) const {
        const auto* codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
        const std::vector<std::pair<std::uint32_t, int>> levels{
            {data->components.id_of("enchantment", "minecraft:unbreaking").value(), level}};
        return {item, 1, 0, codec->with_enchantments({}, stored, levels, false, 0, data->components).value()};
    }
    protocol::Writer play(std::string_view name) const {
        protocol::Writer w;
        w.varint(wire.serverbound(protocol::State::play, name));
        return w;
    }
    void use(BlockPos at = target, int hand = 0) {
        network.receive(id, play("use_item_on").varint(hand).position({at.x, at.y, at.z}).varint(1)
                            .f32(0.5f).f32(1).f32(0.5f).boolean(false).boolean(false).varint(++seq).take());
    }
    void dig(int status, BlockPos at = target) {
        network.receive(id, play("player_action").varint(status).position({at.x, at.y, at.z}).i8(1).varint(++seq).take());
    }
    void click(int slot, int button, int mode, int window = 0) {
        // Always predict an empty selected slot. Predictions do not describe the
        // authoritative source of mining speed or wear.
        network.receive(id, play("container_click").varint(window).varint(0).i16(slot).i8(button).varint(mode)
                            .varint(1).i16(36).u8(0).u8(0).take());
    }
    void close() { network.receive(id, play("container_close").varint(0).take()); }
    void take() { sessions.process(network, out, *engine); }
    void publish() {
        sessions.publish(*engine, out);
        out.flush();
    }
    std::vector<Command> tick(std::vector<CommandBody> extra = {}) {
        take();
        for (auto& body : extra) queue.admit(std::move(body)).value();
        sessions.prepare_tick(*engine);
        auto commands = queue.drain();
        engine->advance(commands);
        publish();
        return commands;
    }
    ItemStack slot(int index = 36) const { return engine->player(player).value().slots.at(index); }
};

template<class T>
T single(const std::vector<Command>& commands) {
    const T* result = nullptr;
    for (const auto& c : commands)
        if (const auto* value = std::get_if<T>(&c.body)) {
            require(!result, "at most one such command");
            result = value;
        }
    require(result, "one such command");
    return *result;
}
} // namespace

CIRCUIT_TEST("tool wear separates certain exemptions from plain tools and terminal durability") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        Tools t(bundle, tool_data(bundle));
        auto shears = t.enchanted(items::shears);
        shears.damage = items::info(items::shears)->max_damage - 1;
        t.tick({SetPlayerSlot{t.player, 36, shears}, place(target, pumpkin(bundle))});
        t.use();
        require(single<PlayerUse>(t.tick()).spared && t.slot() == shears &&
                t.engine->block(world, target) != pumpkin(bundle), "carving succeeds without losing the last point");
        shears.components = {};
        t.tick({SetPlayerSlot{t.player, 36, shears}, place(target, pumpkin(bundle))});
        t.use();
        require(!single<PlayerUse>(t.tick()).spared && t.slot().empty(), "plain tool breaks on its last point");
    }
}

CIRCUIT_TEST("tool wear projects a swap across a freeze without lending an exemption to the plain hand") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        Tools t(bundle, tool_data(bundle));
        const auto enchanted = t.enchanted(items::shears);
        t.tick({SetPlayerSlot{t.player, 36, enchanted}, SetPlayerSlot{t.player, 45, {items::shears, 1}},
                place(target, pumpkin(bundle))});
        t.dig(6);
        t.take();
        t.publish();
        require(t.slot() == enchanted, "swap is not committed during a freeze");
        t.use();
        require(!single<PlayerUse>(t.tick()).spared && t.slot().damage == 1 && t.slot(45) == enchanted,
                "the new main hand has a plain tool");
        t.tick({place(target, pumpkin(bundle))});
        t.dig(6);
        t.use();
        require(single<PlayerUse>(t.tick()).spared && t.slot() == enchanted && t.slot(45).damage == 1,
                "the second swap restores the enchanted tool");
        t.tick({SetPlayerSlot{t.player, 37, {items::shears, 1}}, place(target, pumpkin(bundle))});
        t.network.receive(t.id, t.play("container_click").varint(0).varint(0).i16(36).i8(1).varint(2)
                                .varint(0).u8(0).take());
        t.use();
        require(!single<PlayerUse>(t.tick()).spared && t.slot().damage == 1 && t.slot(37) == enchanted,
                "never use the old slot or a prediction across an intervening menu operation");
        t.tick({place(target, pumpkin(bundle))});
        t.network.receive(t.id, t.play("set_carried_item").i16(1).take());
        t.use();
        const auto applied = single<PlayerUse>(t.tick());
        require(applied.slot == 37 && applied.spared && t.slot(37) == enchanted, "newly committed tool on slot change");
    }
}

CIRCUIT_TEST("own inventory swaps project the admitted tool in both directions before publication") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        Tools t(bundle, tool_data(bundle));
        const auto protected_tool = t.enchanted(items::shears);
        const ItemStack plain{items::shears, 1};
        const ItemStack used{items::shears, 1, 1};
        for (const auto source : {37, 45, 9}) {
            const int slot = source == 9 ? 9 : 36;
            const int key = source == 45 ? 40 : source == 9 ? 0 : 1;
            t.tick({SetPlayerSlot{t.player, 36, plain}, SetPlayerSlot{t.player, static_cast<std::uint8_t>(source), protected_tool},
                    place(target, pumpkin(bundle))});
            t.click(slot, key, 2);
            t.take();
            t.publish();
            require(t.slot() == plain && t.slot(source) == protected_tool, "a frozen prefix does not change the world");
            t.use();
            const auto first = t.tick();
            require(single<ContainerClick>(first).slot == slot && single<PlayerUse>(first).spared &&
                    t.slot() == protected_tool && t.slot(source) == plain, "the new tool carries its exemption");
            t.tick({place(target, pumpkin(bundle))});
            t.click(slot, key, 2);
            t.use();
            require(!single<PlayerUse>(t.tick()).spared && t.slot() == used && t.slot(source) == protected_tool,
                    "the reverse swap cannot lend an exemption to the plain tool");
        }
    }
}

CIRCUIT_TEST("tool projection composes numbered keys, offhand swaps, selection and unrelated clicks") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        Tools t(bundle, tool_data(bundle));
        const auto tool = t.enchanted(items::shears);
        const ItemStack plain{items::shears, 1};
        t.tick({SetPlayerSlot{t.player, 36, plain}, SetPlayerSlot{t.player, 37, tool},
                SetPlayerSlot{t.player, 9, {items::oak_log, 1}}, place(target, pumpkin(bundle))});
        t.click(36, 1, 2);
        t.take();
        t.publish();
        t.dig(6);
        t.click(37, 40, 2);
        t.network.receive(t.id, t.play("set_carried_item").i16(1).take());
        t.click(37, 0, 2, 1);
        t.click(37, 9, 2);
        t.click(9, 0, 0);
        t.close();
        t.use();
        const auto commands = t.tick();
        const auto action = single<PlayerUse>(commands);
        require(std::ranges::count_if(commands, [](const auto& c) { return std::holds_alternative<ContainerClick>(c.body); }) == 4 &&
                action.slot == 37 && action.spared && t.slot(37) == tool && t.slot(45) == plain &&
                t.engine->player(t.player)->cursor.empty(), "projections compose without accepting a stale window");
    }
}

CIRCUIT_TEST("an active drag consumes exactly one numbered key before another tool action") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        Tools t(bundle, tool_data(bundle));
        const auto tool = t.enchanted(items::shears);
        const ItemStack plain{items::shears, 1};
        for (bool committed : {false, true}) {
            for (bool twice : {false, true}) {
                t.tick({SetPlayerSlot{t.player, 36, tool}, SetPlayerSlot{t.player, 37, plain},
                        SetPlayerSlot{t.player, 9, {items::oak_log, 1}}, place(target, pumpkin(bundle))});
                t.click(9, 0, 0);
                t.click(-999, 0, 5);
                if (committed) {
                    t.tick();
                    require(t.engine->player(t.player)->drag_stage == 1, "the inventory is dragging");
                } else {
                    t.take();
                    t.publish();
                }
                t.click(36, 1, 2);
                if (twice) t.click(36, 1, 2);
                t.use();
                require(single<PlayerUse>(t.tick()).spared == !twice &&
                        t.engine->player(t.player)->drag_stage == 0, "first key cancels the drag, second swaps");
                require(twice ? t.slot().damage == 1 && t.slot(37) == tool : t.slot() == tool && t.slot(37) == plain,
                        "only the equipped tool takes wear");
                t.close();
                t.tick();
            }
        }
    }
}

CIRCUIT_TEST("an unresolved replacement does not inherit protection and publication restores certainty") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        Tools t(bundle, tool_data(bundle));
        const auto tool = t.enchanted(items::shears);
        t.tick({SetPlayerSlot{t.player, 36, tool}, SetPlayerSlot{t.player, 9, {items::shears, 1}},
                place(target, pumpkin(bundle))});
        t.click(36, 0, 1);
        t.click(9, 0, 2);
        t.use();
        require(!single<PlayerUse>(t.tick()).spared && t.slot() == ItemStack{items::shears, 1, 1},
                "a quick move and replacement cannot apply the old exemption");
        t.tick({SetPlayerSlot{t.player, 36, tool}, place(target, pumpkin(bundle))});
        t.use();
        require(single<PlayerUse>(t.tick()).spared && t.slot() == tool, "the new authoritative snapshot is usable");
    }
}

CIRCUIT_TEST("cursor swaps and unrelated quick moves retain only the active tool") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        Tools t(bundle, tool_data(bundle));
        const auto tool = t.enchanted(items::shears);
        const ItemStack plain{items::shears, 1};
        t.tick({SetPlayerSlot{t.player, 36, plain}, SetPlayerSlot{t.player, 9, tool},
                SetPlayerSlot{t.player, 10, {items::oak_log, 1}}, place(target, pumpkin(bundle))});
        t.click(9, 0, 0);
        t.click(36, 0, 0);
        t.click(9, 0, 0);
        t.click(10, 0, 1);
        t.use();
        require(single<PlayerUse>(t.tick()).spared && t.slot() == tool && t.slot(9) == plain &&
                t.slot(10).empty() && t.slot(37).item == items::oak_log,
                "a quick move into a free slot preserves the tool in the occupied one");
        t.tick({place(target, pumpkin(bundle))});
        t.click(9, 0, 0);
        t.click(36, 1, 0);
        t.click(9, 0, 0);
        t.use();
        require(!single<PlayerUse>(t.tick()).spared && t.slot().damage == 1 && t.slot(9) == tool,
                "swapping back with the cursor cannot transfer protection");
    }
}

CIRCUIT_TEST("a returned plain tool cannot inherit an exhausted tool's exemption") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        constexpr BlockPos second{1, 0, 2};
        for (const int remaining : {1, 2}) {
            // This seed charges the first carving. The second would be
            // protected if the enchanted tool survived the first.
            Tools t(bundle, tool_data(bundle, 0.5f), 0, {1, 5}, 2);
            auto tool = t.enchanted(items::shears);
            tool.damage = items::info(tool.item)->max_damage - remaining;
            t.tick({SetPlayerSlot{t.player, 36, tool}, SetPlayerSlot{t.player, 9, {items::shears, 1}},
                    place(target, pumpkin(bundle)), place(second, pumpkin(bundle))});
            t.click(9, 0, 0);
            t.use();
            t.close();
            t.use(second);
            const auto commands = t.tick();
            std::vector<bool> spared;
            for (const auto& c : commands)
                if (const auto* use = std::get_if<PlayerUse>(&c.body)) spared.push_back(use->spared);
            require(spared == std::vector<bool>{false, remaining == 2}, "resolve against the surviving tool");
            ++tool.damage;
            require(t.slot() == (remaining == 1 ? ItemStack{items::shears, 1, 1} : tool),
                    "only a surviving enchanted tool can protect the second carving");
        }
    }
}

CIRCUIT_TEST("a harmless use at the last durability point leaves the next exemption available") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        constexpr BlockPos stone{1, 0, 2};
        Tools t(bundle, tool_data(bundle, 0.5f), 0, {1, 5}, 0);
        auto tool = t.enchanted(items::shears);
        tool.damage = items::info(tool.item)->max_damage - 1;
        t.tick({SetPlayerSlot{t.player, 36, tool}, place(target, pumpkin(bundle)), place(stone, blocks::stone())});
        t.use(stone);
        t.use();
        std::vector<bool> spared;
        for (const auto& c : t.tick())
            if (const auto* use = std::get_if<PlayerUse>(&c.body)) spared.push_back(use->spared);
        require(spared == std::vector<bool>{false, true} && t.slot() == tool &&
                t.engine->block(world, target) != pumpkin(bundle), "stone did not consume the shears before carving");
    }
}

CIRCUIT_TEST("tool wear follows only admitted swaps and forgets them when a connection is replaced") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        Tools t(bundle, tool_data(bundle));
        const auto stack = t.enchanted(items::shears);
        t.tick({SetPlayerSlot{t.player, 36, stack}, SetPlayerSlot{t.player, 45, {items::shears, 1}},
                place(target, pumpkin(bundle))});
        t.dig(6);
        t.use(target, 1);
        require(single<PlayerUse>(t.tick()).spared && t.slot(45) == stack, "the first swap protects the off hand");
        t.tick({place(target, pumpkin(bundle))});
        t.dig(6);
        t.take();
        const auto old = t.id;
        t.network.leave(old);
        auto peer = t.network.connect(bundle.protocol);
        t.id = peer->id();
        require(old != t.id, "retired connection generation");
        t.network.admit({peer, {protocol::Uuid{3, 4}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        t.network.receive(t.id, t.play("accept_teleportation").varint(1).take());
        t.tick({SetPlayerSlot{{3, 4}, 36, {items::shears, 1}}});
        t.use();
        require(!single<PlayerUse>(t.tick()).spared && t.engine->player({3, 4}).value().slots[36].damage == 1,
                "a replacement does not inherit the old connection's swap");

        t.tick({SetPlayerSlot{{3, 4}, 45, stack}, place(target, pumpkin(bundle))});
        const auto first = t.queue.next_admission();
        t.queue = CommandQueue(2, first);
        t.dig(6);
        t.use();
        t.take();
        t.dig(6);
        bool full = false;
        try { t.take(); } catch (const std::overflow_error&) { full = true; }
        const auto commands = t.queue.drain();
        require(full && commands.size() == 2 && t.queue.next_admission() == first + 2, "no admission for the second swap");
        require(std::holds_alternative<SwapHands>(commands.front().body) && single<PlayerUse>(commands).spared,
                "overflow preserves the previously admitted hand and outcome");
        t.engine->advance(commands);
        require(t.engine->player({3, 4}).value().slots[36] == stack && t.engine->block(world, target) != pumpkin(bundle),
                "the retained prefix still executes");
    }
}

CIRCUIT_TEST("tool wear ignores rejected creative writes and follows accepted replacements before a mode switch") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        Tools t(bundle, tool_data(bundle), 1);
        const auto original = t.enchanted(items::shears);
        const auto id = protocol::ContentTables::for_protocol(bundle.protocol)->item_id("minecraft:shears").value();
        auto mode = [&](std::string_view text) { t.network.receive(t.id, t.play("chat_command").string(text, 32767).take()); };
        const auto set = [&](int count) {
            auto packet = t.play("set_creative_mode_slot");
            packet.i16(36).varint(count);
            if (count) packet.varint(id).varint(0).varint(0);
            t.network.receive(t.id, packet.take());
            mode("gamemode survival");
            t.use();
            const auto commands = t.tick();
            require(single<SetPlayerSlot>(commands).stack.count == count, "creative request reached the rules");
            const auto use = single<PlayerUse>(commands);
            require(use.survival, "the use follows the mode change");
            return use.spared;
        };
        t.tick({SetPlayerSlot{t.player, 36, original}, place(target, pumpkin(bundle))});
        require(set(2) && t.slot() == original, "an oversized replacement fails and leaves the previous hand");
        t.tick({place(target, pumpkin(bundle))});
        mode("gamemode creative");
        require(!set(1) && t.slot() == ItemStack{items::shears, 1, 1}, "the new plain tool pays its cost");
        t.tick({SetPlayerSlot{t.player, 36, original}, place(target, pumpkin(bundle))});
        mode("gamemode creative");
        require(!set(0) && t.slot().empty() && t.engine->block(world, target) == pumpkin(bundle),
                "clearing the hand also clears its effects");
        t.tick({SetPlayerSlot{t.player, 36, original}});
        t.dig(4);
        t.use();
        require(!single<PlayerUse>(t.tick()).spared && t.slot().empty(), "no old exemption after dropping the tool");
    }
}

CIRCUIT_TEST("tool wear recovers the committed tool after a rejected menu action") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        Tools t(bundle, tool_data(bundle));
        const auto original = t.enchanted(items::shears);
        constexpr BlockPos box{2, 0, 0};
        t.tick({SetPlayerSlot{t.player, 36, original}, place(target, pumpkin(bundle)), place(box, blocks::chest())});
        t.use(box);
        t.tick();
        // The container vanishes only for the click. The final snapshot
        // keeps the same window, so no automatic close can hide this case.
        t.queue.admit(place(box, blocks::air())).value();
        t.network.receive(t.id, t.play("container_click").varint(1).varint(0).i16(0).i8(0).varint(0)
                                .varint(0).u8(0).take());
        const auto commands = t.tick({place(box, blocks::chest())});
        const auto click = std::ranges::find_if(commands, [](const auto& c) { return std::holds_alternative<ContainerClick>(c.body); });
        require(click != commands.end() && std::ranges::any_of(t.engine->events(), [&](const auto& event) {
            return event.kind == TraceKind::command_rejected && event.a == click->admission;
        }), "no container at application");
        t.use();
        require(single<PlayerUse>(t.tick()).spared && t.slot() == original, "rejection clears the uncertain hand");
    }
}

CIRCUIT_TEST("tool wear uses the selected tool for instant mining and only a completed delayed break") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        Tools t(bundle, tool_data(bundle));
        const auto shears = t.enchanted(items::shears);
        const auto pick = t.enchanted(items::iron_pickaxe);
        t.tick({SetPlayerSlot{t.player, 36, shears}, SetPlayerSlot{t.player, 44, pick}, place(target, blocks::wire())});
        t.dig(0);
        require(single<PlayerBreak>(t.tick()).spared && t.slot() == shears && t.engine->block(world, target)->is_air(),
                "instant mine grants its own exemption");
        t.tick({place(target, blocks::stone())});
        t.network.receive(t.id, t.play("set_carried_item").i16(8).take());
        t.dig(0);
        t.dig(2);
        t.dig(1);
        t.dig(0, {0, 0, 20});
        const auto no_break = [](const auto& commands) {
            return std::ranges::none_of(commands, [](const auto& c) { return std::holds_alternative<PlayerBreak>(c.body); });
        };
        require(no_break(t.tick()) && t.slot(44) == pick, "abort and out-of-reach do not mine");
        t.dig(0);
        t.dig(2);
        require(no_break(t.tick()), "an early finish waits");
        for (int i = 0; i < 200; ++i) {
            const auto commands = t.tick();
            if (no_break(commands)) continue;
            const auto done = single<PlayerBreak>(commands);
            require(done.slot == 44 && done.spared && t.slot(44) == pick, "completed with the last hotbar slot");
            break;
        }
        require(t.engine->block(world, target)->is_air() && no_break(t.tick()), "one delayed completion");
    }
}

CIRCUIT_TEST("tool wear and mining speed follow the same hand across uncommitted swaps") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        auto game = std::make_shared<GameData>(*data->game);
        const auto id = data->components.id_of("enchantment", "minecraft:unbreaking").value();
        auto& wear = game->enchantment_effects.at(id).item_damage;
        wear.clear();
        wear.emplace_back().chance.a = 1;
        data->game = game;

        Tools t(bundle, data);
        const auto dirt = registry::find_block(bundle.schema.content_release, "dirt");
        const auto state = BlockState::registered(registry::state_of(*dirt, {}).value());
        const ItemStack fast{items::iron_shovel, 1, 0,
                             game->enchanted({{"minecraft:efficiency", 5}, {"minecraft:unbreaking", 3}}).value()};
        const ItemStack plain{items::iron_shovel, 1};
        t.network.receive(t.id, t.play("move_player_pos").f64(0.5).f64(0).f64(0.5).u8(1).take());
        t.tick({SetPlayerSlot{t.player, 36, fast}, SetPlayerSlot{t.player, 45, plain}, place(target, state)});
        t.dig(6);
        t.dig(0);
        const auto slow = t.tick();
        require(std::ranges::none_of(slow, [](const auto& c) { return std::holds_alternative<PlayerBreak>(c.body); }) &&
                t.slot() == plain && t.slot(45) == fast && t.engine->block(world, target) == state,
                "the newly plain shovel cannot borrow the old efficiency");
        t.dig(1);
        t.dig(6);
        t.dig(0);
        require(single<PlayerBreak>(t.tick()).spared && t.slot() == fast && t.slot(45) == plain &&
                t.engine->block(world, target)->is_air(), "swapping back restores both instant mining and protection");

        t.tick({place(target, state)});
        t.dig(6);
        t.dig(0);
        t.dig(2);
        t.tick();
        require(t.engine->block(world, target) == state && t.slot() == plain, "early finish still waits");
        t.dig(6);
        require(single<PlayerBreak>(t.tick()).spared && t.slot() == fast && t.engine->block(world, target)->is_air(),
                "a delayed completion sees the pending swap too");

        t.tick({SetPlayerSlot{t.player, 37, plain}, place(target, state)});
        t.click(36, 1, 2);
        t.dig(0);
        const auto slow_click = t.tick();
        require(std::ranges::none_of(slow_click, [](const auto& c) { return std::holds_alternative<PlayerBreak>(c.body); }) &&
                t.slot() == plain && t.slot(37) == fast && t.engine->block(world, target) == state,
                "a numbered key cannot lend efficiency to the new plain tool");
        t.dig(1);
        t.click(36, 1, 2);
        t.dig(0);
        require(single<PlayerBreak>(t.tick()).spared && t.slot() == fast && t.slot(37) == plain &&
                t.engine->block(world, target)->is_air(), "the reverse key restores instant mining and protection");

        t.tick({SetPlayerSlot{t.player, 9, {items::oak_log, 1}}, place(target, state)});
        const auto display = static_cast<std::int32_t>(data->recipe_book->by_id.at("minecraft:oak_planks"));
        t.network.receive(t.id, t.play("place_recipe").varint(0).varint(display).boolean(false).take());
        t.click(0, 0, 0);
        t.close();
        t.dig(0);
        const auto crafted = t.tick();
        require(single<PlaceRecipe>(crafted).selected == 36 && single<PlayerBreak>(crafted).spared &&
                t.slot() == fast && t.engine->block(world, target)->is_air(),
                "recipe placement and a craft cannot replace an occupied enchanted tool");
        const auto inventory = t.engine->player(t.player).value();
        require(inventory.cursor.empty() && std::ranges::count(inventory.slots, ItemStack{items::oak_planks, 4}) == 1,
                "the craft was consumed and returned to the inventory");
    }
}

CIRCUIT_TEST("tool wear respects hand and mode, stored enchantments, pack absence and item requirements") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        enum Variant { certain, never, no_data, excluded, second_effect, creative_mode, stored, no_decoder };
        for (auto variant : {certain, never, no_data, excluded, second_effect, creative_mode, stored, no_decoder}) {
            const auto data = tool_data(bundle, variant == never ? 0 : 1);
            if (variant == no_data) data->game.reset();
            if (variant == no_decoder) {
                auto game = std::make_shared<GameData>(*data->game);
                game->enchantments_of = {};
                data->game = game;
            }
            if (variant == excluded || variant == second_effect) {
                auto game = std::make_shared<GameData>(*data->game);
                auto& chances = game->enchantment_effects.begin()->second.item_damage;
                enchantments::ItemRequirement only_shears;
                only_shears.items = {"minecraft:shears"};
                chances.front().requirement = only_shears;
                if (variant == second_effect) chances.emplace_back().chance.a = 1;
                data->game = game;
            }
            const bool creative = variant == creative_mode;
            Tools t(bundle, data, creative);
            const auto lighter = t.enchanted(items::flint_and_steel, 1, variant == stored);
            t.tick({SetPlayerSlot{t.player, 45, lighter}});
            t.use({0, -1, 2}, 1);
            const auto use = single<PlayerUse>(t.tick());
            const bool spared = variant == certain || variant == second_effect;
            require(use.slot == 45 && use.survival != creative && use.spared == spared, "off-hand decision");
            require(t.slot(45).damage == (creative || spared ? 0 : 1) && !t.engine->block(world, target)->is_air(),
                    "exemption changes only the survival wear");
        }
    }
}

CIRCUIT_TEST("tool wear records one decision per admitted action and repeats under an explicit seed") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        const auto sequence = [&](std::uint64_t seed, int level) {
            Tools t(bundle, data, 0, {1, 5}, seed);
            t.tick({SetPlayerSlot{t.player, 36, t.enchanted(items::shears, level)}, place(target, pumpkin(bundle))});
            for (int n = 0; n < 64; ++n) t.use();
            t.take();
            const auto commands = t.queue.drain();
            require(commands.size() == 64, "all controls in one prefix");
            std::vector<bool> flags;
            for (const auto& c : commands) flags.push_back(std::get<PlayerUse>(c.body).spared);
            t.engine->advance(commands);
            t.publish();
            require(t.slot().damage == (flags.front() ? 0 : 1), "only the first of the repeated carvings can succeed");
            return flags;
        };
        const auto first = sequence(0, 1);
        require(first == sequence(0, 1) && first != sequence(1, 1), "fixed seed including zero and independent sessions");
        const auto second = sequence(0, 2), third = sequence(0, 3);
        require(first != second && second != third, "level-dependent item damage effects");
        for (std::size_t i = 0; i < first.size(); ++i)
            require((!first[i] || second[i]) && (!second[i] || third[i]), "same draw against increasing thresholds");
    }
}
