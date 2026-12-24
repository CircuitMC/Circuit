// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/pick.hpp"
#include <circuit/gameplay/block_registry.hpp>

// The middle mouse button as recorded on both official servers (pick).
namespace circuit::test::avatar {
namespace {
constexpr const char* versions[]{"java-1.21.4", "java-1.21.8"};
constexpr BlockPos target{1, 0, 2};

struct Picker : Host {
    explicit Picker(const char* version, std::uint8_t mode = 1, std::shared_ptr<const server::ServerData> data = {})
        : Host(version, portal_rules, nullptr, mode, true, std::move(data)) {
        join();
        tick();
        tick({place(target, blocks::stone())});
        selected({});
    }
    void pick(bool data = false, BlockPos at = target) {
        input(play("pick_item_from_block").position({at.x, at.y, at.z}).boolean(data).take());
        tick();
    }
    void put(int hotbar, ItemStack stack) { tick({SetPlayerSlot{player, static_cast<std::uint8_t>(36 + hotbar), stack}}); }
    const ItemStack& slot(int index) {
        body = engine->player(player).value();
        return body.slots.at(static_cast<std::size_t>(index));
    }
    int held() const { return engine->player(player)->avatar->held; }
    BlockState named(std::string_view name) const {
        const auto block = registry::find_block(bundle.schema.content_release, name).value();
        return BlockState::registered(registry::block(block).default_state);
    }
    PlayerInventory body{};
};

std::uint16_t item(std::string_view name) { return items::by_name("minecraft:" + std::string(name)).value(); }

CIRCUIT_TEST("creative picks a new item into the first empty hotbar slot from the held one") {
    for (auto version : versions) {
        Picker h(version);
        h.pick();
        const auto answer = h.selected({h.packet("set_held_slot"), h.packet("container_set_slot")});
        require(answer.size() == 2 && answer.front() == h.wire.set_held_slot(0), "the held slot first, then the item");
        require(h.slot(36) == ItemStack{items::stone, 1} && h.held() == 0, "in the empty held slot");
        h.put(0, {items::dirt, 1});
        h.pick();
        require(h.slot(37) == ItemStack{items::stone, 1} && h.held() == 1, "next to a held stack");
        h.pick();
        require(h.slot(38).empty() && h.held() == 1, "already in the hotbar");
        require(h.selected({h.packet("set_held_slot")}).back() == h.wire.set_held_slot(1), "answered all the same");
    }
}

CIRCUIT_TEST("a full hotbar gives up the held stack to the first free row slot") {
    for (auto version : versions) {
        Picker h(version);
        for (int i = 0; i < 9; ++i) h.put(i, {items::dirt, static_cast<std::uint8_t>(i + 1)});
        h.pick();
        require(h.held() == 0 && h.slot(36) == ItemStack{items::stone, 1} && h.slot(9) == ItemStack{items::dirt, 1},
                "the old stack moves up");
        // Every slot taken: the old stack is lost.
        std::vector<CommandBody> fill;
        for (std::uint8_t i = 9; i < 45; ++i) fill.push_back(SetPlayerSlot{player, i, {items::dirt, 64}});
        h.tick(std::move(fill));
        h.pick();
        h.slot(36);
        require(h.slot(36) == ItemStack{items::stone, 1}, "taken");
        for (int i = 9; i < 45; ++i) require(i == 36 || h.slot(i) == ItemStack{items::dirt, 64}, "nothing else moved");
    }
}

CIRCUIT_TEST("a pick finds the item in the rows and swaps it in every mode while survival makes none") {
    for (auto version : versions) {
        for (std::uint8_t mode : {std::uint8_t{0}, std::uint8_t{1}, std::uint8_t{2}}) {
            Picker h(version, mode);
            h.put(0, {items::dirt, 1});
            h.tick({SetPlayerSlot{player, 13, {items::stone, 3}}});
            h.pick();
            require(h.held() == 1 && h.slot(37) == ItemStack{items::stone, 3} && h.slot(13).empty(), "swapped into an empty slot");
        }
        Picker h(version, 0);
        h.put(3, {items::dirt, 1});
        h.selected({});
        h.pick();
        require(h.selected({h.packet("set_held_slot")}) == std::vector<Bytes>{h.wire.set_held_slot(0)} && h.slot(36).empty(),
                "survival answers with the held slot alone");
        h.tick({SetPlayerSlot{player, 45, {items::stone, 2}}});
        h.pick();
        require(h.held() == 0 && h.slot(45) == ItemStack{items::stone, 2}, "the off hand does not count");
    }
}

CIRCUIT_TEST("blocks without an item of their name give the recorded one or none") {
    struct Row { std::string_view block, item; };
    static constexpr Row rows[]{
        {"wall_torch", "torch"}, {"soul_wall_torch", "soul_torch"}, {"oak_wall_sign", "oak_sign"},
        {"tall_seagrass", "seagrass"}, {"melon_stem", "melon_seeds"}, {"attached_pumpkin_stem", "pumpkin_seeds"},
        {"cocoa", "cocoa_beans"}, {"carrots", "carrot"}, {"potatoes", "potato"}, {"beetroots", "beetroot_seeds"},
        {"torchflower_crop", "torchflower_seeds"}, {"pitcher_crop", "pitcher_pod"}, {"cave_vines", "glow_berries"},
        {"weeping_vines_plant", "weeping_vines"}, {"sweet_berry_bush", "sweet_berries"}, {"tripwire", "string"},
        {"candle_cake", "cake"}, {"lime_candle_cake", "cake"}, {"potted_azalea_bush", "azalea"}, {"potted_poppy", "poppy"},
        {"tube_coral_wall_fan", "tube_coral_fan"}, {"skeleton_wall_skull", "skeleton_skull"}, {"powder_snow", "powder_snow_bucket"},
        {"cobblestone_wall", "cobblestone_wall"}, {"crimson_stem", "crimson_stem"}, {"frosted_ice", ""}, {"end_gateway", ""},
        {"nether_portal", ""}};
    for (const auto& row : rows) {
        const auto found = items::by_name("minecraft:" + view::picked_item(row.block));
        require(row.item.empty() ? !found : found == item(row.item), row.block);
    }
    require(view::picked_item("piston_head", false) == "piston" && view::picked_item("piston_head", true) == "sticky_piston",
            "a piston head by its kind");
    for (auto version : versions) {
        Picker h(version);
        h.tick({place(target, blocks::air()), place({1, -1, 2}, h.named("farmland"))});
        h.tick({place(target, h.named("wheat"))});
        require(h.engine->block(level, target) == h.named("wheat"), "a crop on its field");
        h.pick();
        require(h.slot(36) == ItemStack{items::wheat_seeds, 1}, "seeds from the crop");
        h.selected({});
        h.tick({place(target, blocks::air())});
        h.pick();
        h.pick(false, {40, 0, 0});
        require(h.selected({h.packet("set_held_slot")}).empty(), "air and distant blocks have no answer");
    }
}

// A death in the same tick drops the inventory once, whatever the order.
CIRCUIT_TEST("a pick beside a death of the same tick neither copies nor loses a stack") {
    enum class End { fall, crystal, command };
    for (auto version : versions) for (const End end : {End::fall, End::crystal, End::command}) for (const bool first : {true, false}) {
        Picker h(version, 0);
        const auto label = std::string(end == End::fall ? "fall" : end == End::crystal ? "crystal" : "command") + (first ? " after the pick" : " before the pick");
        auto peer = h.network.connect(h.bundle.protocol);
        constexpr PlayerKey other{2, 6};
        h.network.admit({peer, {protocol::Uuid{other.hi, other.lo}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.tick({SetDifficulty{2}, SetGameRule{"doImmediateRespawn", 0}});
        h.tick();
        const auto feet = h.sessions.find(h.id)->position;
        std::vector<CommandBody> start;
        for (std::uint8_t i = 36; i < 45; ++i) start.push_back(SetPlayerSlot{player, i, {items::dirt, 5}});
        start.push_back(SetPlayerSlot{player, 9, {items::stone, 3}});
        SummonEntity gem{"minecraft:end_crystal", {feet.x + 1, feet.y, feet.z}, {}};
        gem.crystal.emplace();
        start.push_back(std::move(gem));
        h.tick(std::move(start));
        if (end == End::fall) {
            auto state = h.engine->dump();
            std::ranges::find(state.players, player, &PlayerInventory::player)->avatar->fall_distance = 100;
            runtime::EngineOptions options;
            options.overworld_floor_y = -1;
            h.engine = runtime::server_engine_factory()(h.bundle, 7, options, &state);
        }
        EntityId crystal{};
        const auto before = h.engine->dump(); // outlives the loop
        for (const auto& e : before.overworld().entities) if (e.kind == EntityKind::end_crystal) crystal = e.id;
        require(crystal.value != 0, "a crystal");
        const auto click = [&] { h.input(h.play("pick_item_from_block").position({target.x, target.y, target.z}).boolean(false).take()); };
        const auto die = [&] {
            if (end == End::fall) h.input(h.play("move_player_status_only").u8(1).take());
            else if (end == End::command) {
                // What the planner makes of "damage Alice 1000".
                StoredPlacement wound{{1, 1, 1}, {1, 1, 1}, 0, false, {}, {}};
                wound.return_only = true;
                wound.operation = WorldOperation{DamageAction{{{}, player.hi, player.lo, level}, 1000.f, "minecraft:generic"}};
                h.queue.admit(std::move(wound)).value();
            }
            else h.queue.admit(PlayerAttackAnimal{other, crystal, 30}).value();
        };
        if (first) {
            click();
            if (end != End::fall) h.sessions.process(h.network, h.out, *h.engine);
            die();
        } else {
            die();
            click();
        }
        h.tick();
        const auto state = h.engine->dump();
        const auto& body = *std::ranges::find(state.players, player, &PlayerInventory::player);
        require(body.avatar->living.dead, label + ": dead");
        int dirt = 0, stone = 0;
        const auto count = [&](const ItemStack& stack) {
            if (stack.item == items::dirt) dirt += stack.count;
            if (stack.item == items::stone) stone += stack.count;
        };
        for (const auto& stack : body.slots) count(stack);
        for (const auto& e : state.overworld().entities) if (e.kind == EntityKind::item) count(e.item().stack);
        require(dirt == 45 && stone == 3, label + ": " + std::to_string(dirt) + " dirt, " + std::to_string(stone) + " stone");
    }
}

// Not recorded on the official servers. Circuit's readable inventory stays at
// the last closed tick, so a pick would restore what was dropped since.
CIRCUIT_TEST("a pick during a freeze changes no inventory") {
    for (auto version : versions) {
        Picker h(version);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const auto next = h.queue.next_admission();
        h.input(h.play("pick_item_from_block").position({target.x, target.y, target.z}).boolean(false).take());
        h.sessions.process(h.network, h.out, *h.engine);
        require(h.queue.next_admission() == next, "nothing is queued");
        h.sessions.ticking({20, false, 0}, view::Sessions::TickNotice::none, h.out);
        h.pick();
        require(h.slot(36) == ItemStack{items::stone, 1}, "the next one works");
    }
}

CIRCUIT_TEST("a light block keeps its level on the picked item except for the usual one") {
    for (auto version : versions) {
        Picker h(version);
        const auto block = registry::find_block(h.bundle.schema.content_release, "light").value();
        const auto usual = registry::block(block);
        const auto pick_state = [&](std::uint32_t state) {
            h.tick({place(target, BlockState::registered(state)), SetPlayerSlot{player, 36, {}}});
            h.pick();
            return h.slot(36);
        };
        const auto plain = pick_state(usual.default_state);
        require(plain == ItemStack{items::light, 1}, "level 15 is the item's own");
        std::size_t marked{};
        for (std::uint32_t k = 0; k < usual.state_count; ++k) {
            const auto stack = pick_state(usual.first_state + k);
            require(stack.item == items::light, "a light");
            marked += !stack.components.empty();
        }
        require(marked == usual.state_count - usual.state_count / 16, "every other level is written");
    }
}

CIRCUIT_TEST("a pick of an entity gives its egg or its own item within the longer reach") {
    for (auto version : versions) {
        Picker h(version);
        const auto spawned = [&](CommandBody body) {
            h.selected({});
            h.tick({std::move(body)});
            h.tick();
            for (const auto& packet : h.selected({h.packet("add_entity")})) {
                protocol::Reader in(packet);
                in.varint().value();
                return in.varint().value();
            }
            return -1;
        };
        const auto pick = [&](int number) {
            h.input(h.play("pick_item_from_entity").varint(number).boolean(true).take());
            h.tick();
        };
        const auto pig = spawned(SpawnAnimal{.species = AnimalSpecies::pig, .position = {3.5, 0, .5}});
        require(pig >= 0, "a pig");
        pick(pig);
        require(h.slot(36) == ItemStack{items::pig_spawn_egg, 1}, "its egg");
        h.selected({});
        pick(h.sessions.find(h.id)->number);
        pick(12345);
        require(h.selected({h.packet("set_held_slot")}).empty(), "neither players nor unknown numbers");
    }
}
} // namespace
} // namespace circuit::test::avatar
