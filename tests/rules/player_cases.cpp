// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "rule_stub.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/player.hpp>
#include <cmath>
#include <limits>
#include <map>

namespace {
using namespace circuit;
using namespace circuit::gameplay;
using circuit::test::require;
using contracts::ErrorCode;

CIRCUIT_TEST("creeper explosions use the living blast registration in both releases") {
    static_assert(static_cast<unsigned>(Harm::player_explosion) == 26 &&
                  static_cast<unsigned>(Harm::explosion) == 27 && harm_count == 69);
    require(player::damage_type(Harm::explosion) == "minecraft:explosion" &&
            player::damage_type(Harm::player_explosion) == "minecraft:player_explosion" &&
            player::damage_type(Harm::bad_respawn_point) == "minecraft:bad_respawn_point" &&
            living::damage_rule(Harm::player_explosion).empty(), "distinct explosion sources");
}

static_assert(static_cast<unsigned>(Harm::trident) == 23);
CIRCUIT_TEST("warden sonic booms ignore armor and enchantment protection and keep ordinary hurt protection") {
    static_assert(static_cast<unsigned>(Harm::sonic_boom) == 28);
    require(player::damage_type(Harm::sonic_boom) == "minecraft:sonic_boom" &&
            living::damage_rule(Harm::sonic_boom).empty(), "registered sound damage");
    LivingState victim;
    living::Equipment armor{};
    armor[static_cast<std::size_t>(equipment::Slot::chest)] = {items::netherite_chestplate, 1};
    auto first = living::hurt(victim, Harm::sonic_boom, 10, armor, {.protection = 20.f});
    require(first.fresh && !first.armor_wear && victim.health == 10, "no wear and no reduction");
    require(!living::hurt(victim, Harm::sonic_boom, 10).applied, "ordinary hurt guard");
}

CIRCUIT_TEST("a helmet takes a quarter of what falls on it and wears by the whole") {
    // Eight points on both official servers: health lost, helmet and boots worn.
    struct Trial { Harm harm; bool all; double lost; int helmet, armor; };
    living::Equipment helmet{}, suit{};
    helmet[static_cast<std::size_t>(equipment::Slot::head)] = {items::iron_helmet, 1};
    suit[static_cast<std::size_t>(equipment::Slot::head)] = {items::diamond_helmet, 1};
    suit[static_cast<std::size_t>(equipment::Slot::chest)] = {items::diamond_chestplate, 1};
    suit[static_cast<std::size_t>(equipment::Slot::legs)] = {items::diamond_leggings, 1};
    suit[static_cast<std::size_t>(equipment::Slot::feet)] = {items::diamond_boots, 1};
    for (const auto& t : {Trial{Harm::falling_anvil, false, 5.904, 2, 1}, Trial{Harm::falling_block, true, 1.56, 2, 1},
                          Trial{Harm::falling_stalactite, true, 1.56, 2, 1}, Trial{Harm::cactus, false, 7.872, 0, 2},
                          Trial{Harm::cactus, true, 2.24, 0, 2}}) {
        LivingState body;
        const auto hit = living::hurt(body, t.harm, 8, t.all ? suit : helmet);
        require(std::abs(20 - body.health - t.lost) < 1e-4 && hit.helmet_wear == t.helmet && hit.armor_wear == t.armor,
                "lost " + std::to_string(20 - body.health));
    }
    LivingState bare;
    require(living::hurt(bare, Harm::falling_anvil, 8).helmet_wear == 0 && bare.health == 12, "without one");
}

CIRCUIT_TEST("wind charge damage does not depend on fire damage") {
    static_assert(static_cast<unsigned>(Harm::spit) == 33);
    require(player::damage_type(Harm::spit) == "minecraft:spit" && living::damage_rule(Harm::spit).empty(),
            "spit does not borrow the wind charge damage type");
    static_assert(static_cast<unsigned>(Harm::wind_charge) == 32 && Harm::wind_charge != Harm::arrow);
    require(player::damage_type(Harm::wind_charge) == "minecraft:wind_charge" &&
            living::damage_rule(Harm::wind_charge).empty(), "independent damage type");
    LivingState body;
    living::give(body, effects::id("fire_resistance").value(), effects::Level{0, 80});
    require(living::hurt(body, Harm::wind_charge, 1).fresh && body.health == 19, "non-burning contact");
}

CIRCUIT_TEST("directional projectiles retain their own damage keys and share the fire gate") {
    static_assert(static_cast<unsigned>(Harm::fireball) == 29 &&
                  static_cast<unsigned>(Harm::unattributed_fireball) == 30 &&
                  static_cast<unsigned>(Harm::dragon_breath) == 31);
    require(player::damage_type(Harm::fireball) == "minecraft:fireball" &&
            player::damage_type(Harm::unattributed_fireball) == "minecraft:unattributed_fireball" &&
            player::damage_type(Harm::dragon_breath) == "minecraft:indirect_magic", "direct and cloud source");
    LivingState s;
    living::give(s, effects::id("fire_resistance").value(), effects::Level{0, 80});
    for (auto h : {Harm::fireball, Harm::unattributed_fireball}) {
        require(living::damage_rule(h) == "fireDamage" && !living::hurt(s, h, 5).applied,
                "fire resistance prevents the direct hit");
    }
    require(living::damage_rule(Harm::dragon_breath).empty() &&
            living::hurt(s, Harm::dragon_breath, 6).fresh && s.health == 14, "magic bypasses fire resistance");
}

CIRCUIT_TEST("trident damage is an indirect armored hit with a dedicated damage type") {
    require(player::damage_type(Harm::trident) == "minecraft:trident" &&
            player::damage_type(Harm::fireworks) == "minecraft:fireworks" &&
            living::damage_rule(Harm::trident).empty(), "trident damage registration");
}

struct Scene final : test::rules::RuleStub {
    using RuleContext::enter;
    explicit Scene(const contracts::VersionBundle& version, const GameData* data = nullptr)
        : RuleStub(version, data) {
        p.position = {0.5, 64, 0.5};
        p.game_mode = 0;
    }
    PlayerAvatar p;
    PlayerInventory inv;
    LevelRandom random;
    std::vector<TraceKind> events;
    std::map<BlockPos, BlockState> blocks;
    std::uint8_t level{2};
    std::string_view off;

    BlockState load_block(BlockPos pos) override {
        require(world().contains_y(pos.y) && contracts::within_border(pos), "no out-of-range read");
        const auto it = blocks.find(pos);
        return it == blocks.end() ? gameplay::blocks::air() : it->second;
    }
    std::int32_t game_rule(std::string_view name) override { return name != off; }
    std::uint8_t difficulty() override { return level; }
    // Nobody else stands here.
    std::vector<Presence> presences() override { return {}; }
    std::vector<EntityId> entities_in_cells(BlockPos, BlockPos) override { return {}; }
    std::optional<contracts::Generation> chunk_generation(ChunkPos pos) override {
        if (pos.x != 0 || pos.z != 0) return {};
        return contracts::Generation{1};
    }
    LevelRandom& level_random() override { return random; }
    std::uint32_t record(TraceKind kind, BlockPos, std::uint64_t, std::uint64_t, std::uint64_t) override {
        events.push_back(kind);
        return static_cast<std::uint32_t>(events.size());
    }
    void tick(int n = 1) {
        while (n-- > 0) player::tick(*this, inv, p, {{}, player::wears_turtle_shell(inv)});
    }
    auto move(Vec3 pos, bool grounded, bool sprint = false) { return player::move(*this, inv, p, pos, 90, 0, grounded, sprint); }
    auto hurt(Harm harm, float amount) { return player::hurt(*this, inv, p, harm, amount); }
    auto effect(std::string_view name, int amp, int duration) {
        return player::effect(*this, inv, p, effects::id(name).value(), amp, duration);
    }
    BlockState block_named(std::string_view name) const {
        const auto id = registry::find_block(bundle().schema.content_release, name).value();
        return BlockState::registered(registry::block(id).default_state);
    }
};

template<class F>
void both(F run) {
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) run(**contracts::BundleRegistry::select_for_simulation(id));
}

// The rules of new worlds, which hold what was recorded after the others froze.
template<class F>
void newest(F run) {
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) run(**contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules));
}

CIRCUIT_TEST("avatar: the tallest fitting pose respects partial ceilings and face contact") {
    const auto pose = [](double ceiling) {
        const registry::Box obstruction{0, ceiling - 1, 0, 1, 1, 1};
        return player::forced_pose({0.5, 64, 0.5}, [&](BlockPos cell) -> std::span<const registry::Box> {
            if (cell == BlockPos{0, 65, 0}) return {&obstruction, 1};
            return {};
        });
    };
    require(pose(1.8) == 0 && pose(1.5) == 5 && pose(1) == 3, "standing, crouching and crawling");
    const registry::Box solid{0, 0, 0, 1, 1, 1};
    require(player::forced_pose({0.5, 64, 0.5}, [&](BlockPos) -> std::span<const registry::Box> {
        return {&solid, 1};
    }) == 0, "fully obstructed feet cannot crawl");
}

CIRCUIT_TEST("avatar: a low ceiling and a held sneak key have different effects on a hot floor") {
    require(player::Pose{3, true}.id() == 3 && player::Pose{0, true}.id() == 5, "a forced crawl takes priority");
    both([](const auto& b) {
        Scene s(b);
        s.blocks[{0, 63, 0}] = s.block_named("magma_block");
        s.p.on_ground = true;
        player::tick(s, s.inv, s.p, {{3, true}});
        player::tick(s, s.inv, s.p, {{5, true}});
        require(s.p.living.health == 20, "holding sneak protects even while crawling");
        player::tick(s, s.inv, s.p, {{5, false}});
        require(s.p.living.health == 19, "a forced crouch alone does not protect");
    });
}

CIRCUIT_TEST("avatar: rain follows a due burn and falls only in exposed overworld columns") {
    both([](const auto& b) {
        Scene s(b);
        const auto wet = [&] {
            s.p.living.fire_ticks = 40;
            player::tick(s, s.inv, s.p, {}, true);
            return s.p.living.fire_ticks <= 0;
        };
        s.blocks[{1, 66, 0}] = blocks::stone();
        require(wet() && s.p.living.health == 19, "beside the eave, the due burn lands before extinguishing");
        for (const auto cover : {blocks::stone(), s.block_named("glass"), blocks::water_source(), lava_source()}) {
            s.blocks[{0, 66, 0}] = cover;
            require(!wet(), "an opaque roof, transparent collision or fluid shelters the player");
        }
        s.blocks.clear();
        s.enter(contracts::DimensionId::the_nether);
        require(!wet(), "rain does not reach the nether");
        s.enter(contracts::DimensionId::the_end);
        require(!wet(), "rain does not reach the end");
    });
}

CIRCUIT_TEST("avatar: movement rejects transit through walls and unloaded destinations without partial changes") {
    both([](const auto& b) {
        Scene s(b);
        const auto before = s.p;
        s.blocks[{1, 64, 0}] = blocks::stone();
        require(s.move({1.5, 64, 0.5}, true) == std::unexpected(ErrorCode::occupied), "new collision");
        require(s.move({2.5, 64, 0.5}, true) == std::unexpected(ErrorCode::occupied), "horizontal overshoot");
        require(s.move({0.5, 64, -0.5}, true) == std::unexpected(ErrorCode::unloaded_chunk), "unloaded");
        require(s.move({0.5, 64, 10.6}, true) == std::unexpected(ErrorCode::out_of_reach), "speed");
        require(s.move({0.5, 4097, 0.5}, true) == std::unexpected(ErrorCode::out_of_bounds), "height");
        require(!s.move({0.5, NAN, 0.5}, true) && s.p == before && s.events.empty(), "atomic failure");
        s.p.game_mode = 3;
        require(s.move({1.5, 64, 0.5}, true).has_value() && s.p.yaw == 90, "spectator");
        s.p.position.y = -4096;
        require(living::valid(s.p), "minimum height");
        s.p.position.y -= 0.01;
        require(!living::valid(s.p), "cannot restore below minimum");
    });
}

CIRCUIT_TEST("avatar: fall distance, rounding, landing step, slime and slow falling") {
    both([](const auto& b) {
        const bool old = b.protocol == 769;
        for (const double last : {0.0, 2.0}) {
            Scene s(b);
            s.p.position.y = 69.5 + last;
            require(s.move({0.5, 64 + last, 0.5}, false).has_value() && s.p.fall_distance == 5.5, "free fall");
            require(s.move({0.5, 64, 0.5}, true).has_value() && !s.p.fall_distance, "land");
            // 5.5 - 3 rounds up to 3 in 1.21.4. In 1.21.8 include the
            // final 0 or 2 blocks before rounding down, leaving 2 or 4.
            require(s.p.living.health == (old ? 17 : last == 0 ? 18 : 16), "client/falls");
        }
        Scene s(b);
        s.p.fall_distance = 9;
        s.blocks[{0, 63, 0}] = blocks::slime();
        require(s.move(s.p.position, true).has_value() && s.p.living.health == 20, "slime");
        require(s.effect("slow_falling", 0, 2).has_value(), "give");
        require(s.move({0.5, 57, 0.5}, false).has_value() && !s.p.fall_distance, "slow falling");
        s.p.on_ground = true;
        s.blocks[{1, 57, 0}] = s.block_named("oak_slab");
        require(s.move({1.5, 57.5, 0.5}, true, true).has_value() && s.p.on_ground, "step up");
    });
}

CIRCUIT_TEST("avatar: soft blocks shorten a fall and dripstone makes it worse") {
    newest([](const auto& b) {
        const bool old = b.protocol == 769;
        // Health of a player after a fall of 11 and of 18 blocks with a last
        // move of nothing (survival/landings).
        struct Row { std::string_view block; float eleven, eighteen; };
        const Row rows[] = {{"stone", 12, 5}, {"hay_block", old ? 18.f : 19.f, 17}, {"honey_block", old ? 18.f : 19.f, 17},
                            {"red_bed", old ? 17.f : 18.f, 14}, {"white_wool", 12, 5},
                            {"slime_block", 20, 20}};
        for (const auto& row : rows) for (const bool far : {false, true}) for (const bool sneaking : {false, true}) {
            Scene s(b);
            s.blocks[{0, 63, 0}] = row.block == "slime_block" ? blocks::slime() : s.block_named(row.block);
            s.p.fall_distance = far ? 18 : 11;
            require(player::move(s, s.inv, s.p, s.p.position, 90, 0, true, false, {0, sneaking}).has_value() && !s.p.fall_distance, "land");
            require(s.p.living.health == (far ? row.eighteen : row.eleven), std::string(row.block));
        }
        // survival/soft_falls: one turn in these ends the fall.
        for (const std::string_view block : {"cobweb", "powder_snow", "ladder", "twisting_vines", "sweet_berry_bush"}) {
            Scene s(b);
            s.blocks[{0, 64, 0}] = s.block_named(block);
            s.p.position.y = 64.9;
            s.p.fall_distance = 9;
            require(s.move({.5, 64.3, .5}, false).has_value() && !s.p.fall_distance && s.p.living.health == 20, std::string(block));
        }
        Scene s(b);
        auto tip = s.block_named("pointed_dripstone");
        s.blocks[{0, 63, 0}] = tip;
        s.p.fall_distance = 2.7;
        require(s.move(s.p.position, true).has_value() && s.p.living.health == 16, "minecraft:stalagmite");
        s.p.fall_distance = 4.5;
        s.p.living = {};
        require(s.move(s.p.position, true).has_value() && s.p.living.health == (old ? 13 : 12), "a deeper fall");
    });
}

CIRCUIT_TEST("avatar: sprint, jump, food threshold and the last tick of hunger") {
    both([](const auto& b) {
        Scene s(b);
        auto& p = s.p;
        require(s.move({2.5, 64, 0.5}, true, true).has_value(), "sprint");
        require(s.move({2.5, 64.42, 0.5}, false, true).has_value(), "jump");
        require(std::abs(p.exhaustion - 0.4f) < 1e-6f, "2 m sprint plus sprint jump");
        p.exhaustion = 4;
        p.saturation = 0;
        s.tick();
        require(p.food == 20 && p.exhaustion == 4, "strict threshold");
        require(s.effect("hunger", 0, 1).has_value(), "hunger");
        s.tick();
        require(p.food == 19 && p.living.effects.empty() && std::abs(p.exhaustion - 0.005f) < 1e-6f, "effect before hunger");
        p.food = 14;
        player::consume(s, p, items::bread);
        require(p.food == 19 && p.saturation == 6, "bread");
        player::consume(s, p, items::golden_apple);
        require(p.food == 20 && p.living.absorption == 4 && p.living.effects.size() == 2, "golden apple");
        player::consume(s, p, items::milk_bucket);
        require(!p.living.absorption && p.living.effects.empty() && s.events.empty(), "milk, no draws");
        player::consume(s, p, items::rotten_flesh);
        require(s.random.draws() == 1 && s.events == std::vector{TraceKind::level_random_draw} &&
                living::amplifier(p.living, effects::id("hunger").value()) == 0, "seed 0 first float below 0.8");
    });
}

CIRCUIT_TEST("avatar: Hunger L for five seconds then Saturation I") {
    // client/effects_heal in each release. Hunger L adds 0.25 a tick.
    // Just above 20 exhaustion cumulative, the last saturation goes.
    both([](const auto& b) {
        Scene s(b);
        require(s.effect("hunger", 49, 100).has_value(), "Hunger L");
        s.tick(81);
        require(s.p.food == 20 && s.p.saturation == 0, "last saturation");
        s.tick(29);
        require(s.p.food == 19 && s.p.exhaustion == 1 && s.p.living.effects.empty(), "six deductions from 25");
        require(s.effect("saturation", 0, 1).has_value(), "Saturation I");
        s.tick(2);
        require(s.p.food == 20 && s.p.saturation == 2 && s.events.empty(), "one food and two saturation");
    });
}

CIRCUIT_TEST("avatar: regeneration and starvation thresholds depend on food, rules and difficulty") {
    const auto run = [](const auto& b) {
        Scene s(b);
        auto& p = s.p;
        p.living.health = 15;
        p.saturation = 3;
        s.tick(9);
        require(p.living.health == 15 && p.food_timer == 9, "not yet");
        s.tick();
        require(p.living.health == 15.5 && p.exhaustion == 3 && !p.food_timer, "cost 3 heals half a point");
        p.saturation = 0;
        p.food = 18;
        s.tick(80);
        require(p.living.health == 16.5 && p.exhaustion == 9, "ordinary regeneration");
        p.food = 0;
        p.exhaustion = 0;
        p.living.health = 1;
        s.tick(80);
        require(p.living.health == 1, "normal does not starve to death");
        s.level = 3;
        s.tick(80);
        require(p.living.dead && living::valid(p), "hard starves to death");
        const auto dead = p;
        s.tick();
        require(p == dead && !s.hurt(Harm::magic, 1), "no second death");
        if (b.rules->id != contracts::portal_rules) {
            Scene peaceful(b);
            peaceful.level = 0;
            peaceful.p.food = 12;
            peaceful.p.living.health = 10;
            peaceful.tick(20);
            require(peaceful.p.food == 14 && peaceful.p.living.health == 11, "peaceful");
            peaceful.off = "naturalRegeneration";
            peaceful.tick(20);
            require(peaceful.p.food == 16 && peaceful.p.living.health == 11, "food still returns");
            return;
        }
        Scene peaceful(b);
        peaceful.level = 0;
        peaceful.p.food = 12;
        peaceful.p.living.health = 10;
        peaceful.p.saturation = 0;
        peaceful.tick(20);
        require(peaceful.p.food == 14 && peaceful.p.living.health == 11 && peaceful.p.saturation == 1, "peaceful feeds");
        // survival/recovery: the rule holds back all three.
        peaceful.off = "naturalRegeneration";
        peaceful.tick(20);
        require(peaceful.p.food == 14 && peaceful.p.living.health == 11 && peaceful.p.saturation == 1, "without the rule");
        Scene hungry(b);
        hungry.level = 0;
        hungry.p.food = 0;
        hungry.p.saturation = 0;
        hungry.p.living.health = 10;
        hungry.tick(10);
        require(hungry.p.food == 1 && !hungry.p.food_timer, "feeding comes before the starvation clock");
    };
    both(run);
    newest(run);
}

// Each stick carries one modifier of the recorded scenes. The hotbar slot
// names the entry of the table.
struct Gear {
    std::vector<std::vector<attributes::ItemModifier>> table;
    GameData data;
    Gear() {
        data.attributes_of = [this](const contracts::ComponentPatch& patch) -> std::optional<std::vector<attributes::ItemModifier>> {
            if (patch.empty()) return {};
            return table.at(static_cast<std::size_t>(patch.added().front().value.front()));
        };
    }
    contracts::ItemStack item(std::uint16_t id, std::vector<attributes::ItemModifier> mods) {
        table.push_back(std::move(mods));
        contracts::ItemStack stack{id, 1};
        stack.components = contracts::ComponentPatch::make(769, {{1, {static_cast<std::byte>(table.size() - 1)}}}, {}, {});
        return stack;
    }
    contracts::ItemStack one(attributes::Attribute attribute, double amount, std::uint8_t group = 0, std::string id = "t:one",
                             attributes::Operation operation = attributes::Operation::add_value) {
        return item(items::stick, {{attribute, group, {std::move(id), amount, operation}}});
    }
};

double worth(const Scene& s, attributes::Attribute a) {
    auto inv = s.inv;
    inv.avatar = s.p;
    return attributes::value(player::attributes(inv, s.data())[static_cast<std::size_t>(a)]);
}

CIRCUIT_TEST("item attribute modifiers work in their slot group and replace the item's own") {
    using attributes::Attribute;
    both([](const auto& b) {
        // survival/modifiers and survival/modifiers_worn. Groups by index:
        // any, mainhand, offhand, hand, feet, legs, chest, head, armor, body.
        constexpr std::uint8_t places[] = {36, 45, 8, 7, 6, 5}; // main hand, off hand, feet to head
        constexpr std::string_view works[] = {"111111", "100000", "010000", "110000", "001000", "000100", "000010", "000001", "001111", "000000"};
        for (std::uint8_t group = 0; group < std::size(works); ++group)
            for (std::size_t i = 0; i < std::size(places); ++i) {
                Gear gear;
                Scene s(b, &gear.data);
                s.inv.slots[places[i]] = gear.one(Attribute::luck, 3, group);
                s.tick();
                require(worth(s, Attribute::luck) == (works[group][i] == '1' ? 3 : 0), "slot group");
            }
        Gear gear;
        Scene s(b, &gear.data);
        s.inv.slots[36] = {items::by_name("minecraft:iron_sword").value(), 1};
        s.tick();
        require(worth(s, Attribute::attack_damage) == 6, "a plain sword");
        s.inv.slots[36] = gear.item(s.inv.slots[36].item, {});
        s.inv.slots[6] = gear.item(items::by_name("minecraft:iron_chestplate").value(), {{Attribute::luck, 0, {"t:one", 2, {}}}});
        s.tick();
        require(worth(s, Attribute::attack_damage) == 1 && worth(s, Attribute::attack_speed) == 4 &&
                worth(s, Attribute::armor) == 0 && worth(s, Attribute::luck) == 2, "a component takes the place of the defaults");
    });
}

CIRCUIT_TEST("one modifier id in two slots counts once and ends with either item") {
    using attributes::Attribute;
    both([](const auto& b) {
        for (const auto& [first, second] : {std::pair{5, 8}, {8, 5}, {36, 45}, {45, 36}, {36, 6}})
            for (const bool first_off : {true, false}) {
                Gear gear;
                Scene s(b, &gear.data);
                s.inv.slots[first] = gear.one(Attribute::luck, 3);
                s.tick();
                require(worth(s, Attribute::luck) == 3, "first");
                s.inv.slots[second] = gear.one(Attribute::luck, 5);
                s.tick(2);
                require(worth(s, Attribute::luck) == 5, "the later one counts");
                s.inv.slots[first_off ? first : second] = {};
                s.tick(2);
                require(worth(s, Attribute::luck) == 0, "either end ends it");
            }
        Gear gear;
        Scene s(b, &gear.data);
        s.inv.slots[5] = gear.one(Attribute::luck, 3);
        s.inv.slots[8] = gear.one(Attribute::luck, 5);
        s.tick();
        require(worth(s, Attribute::luck) == 3, "the head comes last in one turn");
    });
}

CIRCUIT_TEST("item modifiers change health, falls and burning as recorded") {
    using attributes::Attribute;
    newest([](const auto& b) {
        Gear gear;
        Scene s(b, &gear.data);
        s.off = "naturalRegeneration";
        s.inv.slots[45] = gear.one(Attribute::max_health, 10);
        s.tick();
        require(s.p.living.health == 20, "a higher limit does not heal");
        living::heal(s.p.living, 100);
        require(s.p.living.health == 30 && living::valid(s.p), "healed to the new limit");
        s.inv.slots[45] = {};
        s.tick();
        require(s.p.living.health == 20, "cut with the item");
        s.inv.slots[45] = gear.one(Attribute::max_health, -15.5);
        s.tick();
        require(s.p.living.health == 4.5f, "a lower limit cuts at once");

        const bool later = b.protocol >= 772;
        struct Fall { double blocks, multiplier; float early, late; };
        for (const auto& f : {Fall{4, -.5, 19, 20}, {4, 1, 18, 18}, {5, -.5, 19, 19}, {5, 1, 17, 16}, {9, .25, 12, 13}, {9, -1, 20, 20},
                              {12, -.5, 15, 16}, {12, 1, 2, 2}}) {
            Scene t(b, &gear.data);
            t.inv.slots[45] = gear.one(Attribute::fall_damage_multiplier, f.multiplier);
            t.tick();
            // The scene takes steps of 0.9 blocks. It falls to the recorded
            // height, because the sum of the steps is rounded up in 1.21.4.
            const double floor = -60, top = floor + f.blocks;
            t.p.position.y = top;
            for (double y = top; y > floor;) {
                y = std::max(floor, y - .9);
                require(t.move({.5, y, .5}, y == floor).has_value(), "step");
            }
            require(t.p.living.health == (later ? f.late : f.early), "fall of " + std::to_string(f.blocks) + " by " +
                    std::to_string(f.multiplier) + " left " + std::to_string(t.p.living.health));
        }
    });
}

CIRCUIT_TEST("avatar: armor wear, cooldown, immunity, game rule and invalid commands") {
    both([](const auto& b) {
        Scene s(b);
        s.inv.slots[5] = {items::iron_helmet, 1};
        s.inv.slots[6] = {items::diamond_chestplate, 1};
        const auto before = s.p;
        s.off = "fireDamage";
        require(s.hurt(Harm::in_fire, 1).has_value() && s.events.empty() && s.p == before, "disabled");
        require(!s.hurt(Harm::magic, std::numeric_limits<float>::infinity()) &&
                !s.hurt(Harm::mob_attack, 2) &&
                !s.hurt(Harm::trident, 8) &&
                !s.hurt(static_cast<Harm>(harm_count), 1) && !s.effect("speed", 256, 1) &&
                !s.effect("speed", 0, -2) && s.p == before, "invalid inputs");
        s.off = {};
        require(s.hurt(Harm::in_fire, 1).has_value(), "fire");
        require(s.inv.slots[5].damage == 1 && s.inv.slots[6].damage == 1 &&
                s.events == std::vector(2, TraceKind::player_slot_changed), "slot deltas");
        require(s.p.living.health == 20 - 0.616f && s.p.exhaustion == 0.1f, "10 armor and 2 toughness");
        require(s.hurt(Harm::in_fire, 1).has_value() && s.events.size() == 2, "cooldown");
        require(s.effect("fire_resistance", 0, -1).has_value() && s.hurt(Harm::lava, 4).has_value() &&
                s.events.size() == 2, "fire immunity");
        require(s.effect("fire_resistance", 0, 0).has_value() && s.hurt(Harm::lava, 4).has_value() &&
                s.events.size() == 4 && s.p.living.last_hurt == 4, "effect cleared");
    });
}

CIRCUIT_TEST("avatar: item resistance spares armor by damage type before the wear random draw") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        GameData data;
        data.item_resists = [](const contracts::ItemStack& item, std::string_view type) {
            return (item.item == items::iron_chestplate && type == "minecraft:lava") ||
                   (item.item == items::leather_boots && type == "minecraft:cactus");
        };
        const auto& version = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        for (auto harm : {Harm::lava, Harm::cactus}) {
            Scene s(version, &data);
            s.inv.slots[5] = {items::iron_helmet, 1};
            s.inv.slots[6] = {items::iron_chestplate, 1};
            s.inv.slots[7] = {items::iron_leggings, 1};
            s.inv.slots[8] = {items::iron_boots, 1};
            require(s.hurt(harm, 12).has_value() && s.p.living.health == 12.32f, "resistant piece still supplies armor");
            require(s.inv.slots[5].damage == 3 && s.inv.slots[6].damage == (harm == Harm::lava ? 0 : 3) &&
                    s.inv.slots[7].damage == 3 && s.inv.slots[8].damage == 3, "only the matching piece is spared");
        }
        data.enchantments_of = [](const auto&, bool) { return std::vector<std::pair<std::uint32_t, int>>{{7, 1}}; };
        auto& e = data.enchantment_effects[7];
        e.slots = enchantments::slot_bit(equipment::Slot::feet);
        e.item_damage.emplace_back().chance.a = 1;
        for (auto rules : {contracts::player_rules, contracts::portal_rules}) {
            Scene s(**contracts::BundleRegistry::select_for_replay(id, rules), &data);
            s.inv.slots[8] = {items::leather_boots, 1};
            require(s.hurt(Harm::cactus, 1).has_value() && !s.inv.slots[8].damage &&
                    s.random.draws() == (rules == contracts::portal_rules ? 0u : 1u),
                    "only old replays take the guaranteed unbreaking roll");
        }
    }
}

CIRCUIT_TEST("avatar: enchantment protection, damage immunity and spared wear are equipment dependent") {
    both([](const auto& b) {
        GameData data;
        data.enchantments_of = [](const auto&, bool) { return std::vector<std::pair<std::uint32_t, int>>{{7, 1}}; };
        auto& e = data.enchantment_effects[7];
        e.slots = enchantments::slot_bit(equipment::Slot::feet);
        e.protection.emplace_back().operation.value.a = 4;
        e.item_damage.emplace_back().chance.a = 1;
        Scene s(b, &data);
        s.inv.slots[8] = {items::leather_boots, 1};
        require(s.hurt(Harm::magic, 6).has_value() && s.p.living.health == 20 - 6 * 0.84f, "four protection");
        s.tick(10);
        require(s.hurt(Harm::cactus, 1).has_value() && !s.inv.slots[8].damage && s.random.draws() == 1, "spared");
        const auto before = s.p;
        e.immunity.emplace_back();
        require(s.hurt(Harm::hot_floor, 2).has_value() && s.p == before && s.random.draws() == 1, "no wear while immune");
    });
}

CIRCUIT_TEST("avatar: wither has its own protection tags and lethal contact still costs exhaustion") {
    both([](const auto& b) {
        GameData data;
        data.enchantments_of = [](const auto&, bool) { return std::vector<std::pair<std::uint32_t, int>>{{7, 1}}; };
        auto& e = data.enchantment_effects[7];
        e.slots = enchantments::slot_bit(equipment::Slot::head);
        enchantments::DamageRequirement immunity;
        immunity.tags.push_back({{"minecraft:wither"}, true});
        e.immunity.push_back(immunity);
        Scene s(b, &data);
        s.inv.slots[5] = {items::iron_helmet, 1};
        require(s.effect("wither", 0, 40).has_value(), "wither");
        s.tick();
        require(s.p.living.health == 20 && !s.p.living.hurt_cooldown, "immune to wither");
        require(s.effect("instant_damage", 0, 1).has_value(), "magic");
        s.tick();
        require(s.p.living.health == 14, "no magic immunity");
        s.p.living.hurt_cooldown = 0;
        s.p.living.health = 0.25f;
        require(s.hurt(Harm::cactus, 1).has_value() && s.p.living.dead && s.p.exhaustion == 0.1f, "lethal exhaustion");
    });
}

CIRCUIT_TEST("avatar: entering water, drowning, frost, fire and lava follow the observed tick order") {
    both([](const auto& b) {
        Scene s(b);
        s.blocks[{0, 64, 0}] = blocks::water_source();
        s.blocks[{0, 65, 0}] = blocks::water_source();
        auto& life = s.p.living;
        life.fire_ticks = 20;
        s.tick();
        require(life.health == (b.protocol == 769 ? 20 : 19) && life.fire_ticks == damage::not_burning &&
                life.air == 299, "client/fire");
        life.air = -19;
        life.hurt_cooldown = 0;
        const auto health = life.health;
        s.tick();
        require(!life.air && life.health == health - 2, "client/drown");
        s.blocks.clear();
        s.inv.slots[5] = {items::turtle_helmet, 1};
        s.tick();
        require(life.air == 4 && life.effects.size() == 1 && life.effects.front().levels.front().duration == 199, "shell before effects tick");
        s.blocks[{0, 64, 0}] = s.block_named("powder_snow");
        life.frozen_ticks = 139;
        life.ticks_alive = 39;
        life.hurt_cooldown = 0;
        s.tick();
        require(life.frozen_ticks == 140 && life.health == health - 3, "frozen on age 40");
        s.inv.slots[8] = {items::leather_boots, 1};
        s.tick();
        require(life.frozen_ticks == 138, "leather");
        Scene fire(b);
        fire.blocks[{0, 64, 0}] = fire.block_named("fire");
        fire.tick(20);
        require(fire.p.living.fire_ticks == 160 && fire.random.draws() == 20, "ignite");
        fire.blocks[{0, 64, 0}] = lava_source();
        fire.tick();
        require(fire.p.living.fire_ticks == 300 && living::valid(fire.p), "lava");
    });
}

CIRCUIT_TEST("avatar: falling below the world, including creative and spectator") {
    both([](const auto& b) {
        for (const int mode : {0, 1, 3}) {
            Scene s(b);
            s.p.game_mode = static_cast<std::uint8_t>(mode);
            s.p.position.y = b.world.min_y - 64;
            s.tick();
            require(s.p.living.health == 20, "void threshold is strict");
            require(s.move({0.5, s.p.position.y - 1, 0.5}, false).has_value(), "move below");
            s.tick();
            require(s.p.living.health == (mode == 3 ? 20 : 16), "void and spectator");
        }
    });
}

CIRCUIT_TEST("arrow damage is an indirect armored hit reserved for a projectile with an owner") {
    static_assert(static_cast<unsigned>(Harm::bad_respawn_point) == 18 && static_cast<unsigned>(Harm::arrow) == 19);
    static_assert(static_cast<unsigned>(TraceKind::player_arrow_source) == 49);
    require(player::damage_type(Harm::arrow) == "minecraft:arrow", "damage registry name");
    both([](const auto& b) {
        Scene s(b);
        const auto before = s.p;
        require(!s.hurt(Harm::arrow, 3) && s.events.empty() && s.p == before, "a bare hurt request has no projectile");
        const auto plain = living::hurt(s.p.living, Harm::arrow, 6);
        require(plain.applied && plain.fresh && !plain.fire && plain.armor_wear == 1 && plain.exhaustion == 0.1f &&
                s.p.living.health == 14 && !living::hurt(s.p.living, Harm::arrow, 6).applied, "ordinary shot and cooldown");
        const auto stronger = living::hurt(s.p.living, Harm::arrow, 8);
        require(stronger.applied && !stronger.fresh && s.p.living.health == 12, "stronger shot applies the excess");
        s.p = before;
        s.inv.slots[6] = {items::diamond_chestplate, 1};
        const auto protected_hit = living::hurt(s.p.living, Harm::arrow, 6, living::equipped(s.inv.slots, 0));
        require(protected_hit.applied && s.p.living.health > 14 && s.p.living.health < 20, "armor mitigates the impact");
    });
}
} // namespace
