// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/gameplay/monster_habitat.hpp"
#include "../../src/gameplay/monster_spawn.hpp"
#include "../../src/gameplay/village_range.hpp"
#include "../../src/gameplay/regional_difficulty.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "rule_stub.hpp"
#include <array>
#include <limits>

namespace {
using namespace circuit::test;
using namespace circuit::gameplay::spawning;
constexpr auto zombie = EntityKind::zombie, drowned = EntityKind::drowned;

CIRCUIT_TEST("husk regional difficulty uses raw daytime, moon and the occupied column") {
    using circuit::gameplay::detail::regional_difficulty;
    constexpr std::int64_t full = 64 * 24000;
    constexpr std::int64_t dark = 68 * 24000;
    require(regional_difficulty(0, full, 3600000) == 0.f &&
            regional_difficulty(1, 72000, 0) == .75f &&
            regional_difficulty(2, 72000, 0) == 1.5f &&
            regional_difficulty(3, 72000, 0) == 2.25f, "freshly visited columns");
    require(regional_difficulty(1, full, INT64_MAX) == 1.5f &&
            regional_difficulty(2, full, 3600000) == 4.f &&
            regional_difficulty(3, full, 3600000) == 6.75f &&
            regional_difficulty(3, dark, 3600000) == 6.f, "age and brightness saturate independently");
}

CIRCUIT_TEST("monster spawning retains the full biome table and tests depth relative to the generator") {
    const auto verify = [](std::string_view name, int total, int dry, int wet) {
        const auto area = monsters(name);
        int land{}, water{}, creepers{}, spiders{}, witches{}, infected{};
        for (int i = 0; i < area.total; ++i) {
            land += area.draw(i) == zombie;
            water += area.draw(i) == drowned;
            creepers += area.draw(i) == EntityKind::creeper;
            spiders += area.draw(i) == EntityKind::spider;
            witches += area.draw(i) == EntityKind::witch;
            infected += area.draw(i) == EntityKind::zombie_villager;
        }
        require(witches == (total ? 5 : 0) && area.permits(EntityKind::witch) == bool(total) &&
                !area.permits(EntityKind::cat), "witches occupy five entries and cats belong to a separate pool");
        require(creepers == (total ? 100 : 0) && area.permits(EntityKind::creeper) == bool(total),
                "creepers occupy a fixed share of every supported biome");
        require(spiders == (total ? 100 : 0) && area.permits(EntityKind::spider) == bool(total) &&
                !area.permits(EntityKind::cave_spider), "cave spiders do not join natural packs");
        if (total) {
            const int first = dry + wet + 100;
            require(area.draw(first - 1) == EntityKind::skeleton && area.draw(first) == EntityKind::creeper &&
                    area.draw(first + 99) == EntityKind::creeper && area.draw(first + 100) == EntityKind::spider &&
                    area.draw(first + 199) == EntityKind::spider && area.draw(first + 200) == EntityKind::slime &&
                    area.draw(first + 299) == EntityKind::slime &&
                    area.draw(first + 300 + area.husk) == EntityKind::enderman &&
                    area.draw(first + 309 + area.husk) == EntityKind::enderman &&
                    area.draw(first + 310 + area.husk) == EntityKind::witch &&
                    area.draw(first + 314 + area.husk) == EntityKind::witch &&
                    area.draw(first + 315 + area.husk) == EntityKind::zombie_villager &&
                    infected == (dry == 100 ? 25 : dry == 19 ? 1 : 5) &&
                    area.permits(EntityKind::zombie_villager) && !area.permits(EntityKind::villager),
                    "slimes follow spiders, with a desert-only group after them");
        }
        require(area.total == total && land == dry && water == wet && !area.draw(-1) && !area.draw(total),
                "neither a missing species nor an invalid index selects a supported mob");
    };
    verify("minecraft:plains", 515, 95, 0);
    verify("minecraft:desert", 515, 19, 0);
    const auto desert = monsters("minecraft:desert");
    require(!monsters("minecraft:plains").permits(EntityKind::husk) && desert.permits(EntityKind::husk) &&
            desert.draw(418) == EntityKind::slime && desert.draw(419) == EntityKind::husk &&
            desert.draw(498) == EntityKind::husk && desert.draw(499) == EntityKind::enderman, "only the vacant 80-weight desert interval");
    verify("minecraft:old_growth_pine_taiga", 540, 100, 0);
    verify("minecraft:jungle", 517, 95, 0);
    verify("minecraft:bamboo_jungle", 517, 95, 0);
    require(monsters("minecraft:swamp").draw(515) == EntityKind::slime, "extra solitary slime entry");
    verify("minecraft:mangrove_swamp", 516, 95, 0);
    verify("minecraft:river", 615, 95, 100);
    verify("minecraft:frozen_river", 516, 95, 1);
    verify("minecraft:dripstone_caves", 610, 95, 95);
    for (auto name : {"minecraft:ocean", "minecraft:deep_frozen_ocean", "minecraft:warm_ocean"})
        verify(name, 520, 95, 5);
    for (auto name : {"minecraft:deep_dark", "minecraft:the_end", "minecraft:the_void",
                      "minecraft:mushroom_fields", "minecraft:nether_wastes", "mod:river", "minecraft:fake_ocean"})
        verify(name, 0, 0, 0);
    for (auto area : {monsters("minecraft:river"), monsters("minecraft:frozen_river")})
        require(area.underwater_height(80, -63) && area.underwater_odds() == 15, "rivers have no depth gate");
    for (auto area : {monsters("minecraft:dripstone_caves"), monsters("minecraft:cold_ocean")})
        require(area.underwater_height(57, 63) && !area.underwater_height(58, 63) &&
                area.underwater_height(-21, -15) && !area.underwater_height(-20, -15) &&
                !area.underwater_height(-63, -63) && area.underwater_odds() == 40,
                "a flat sea level precludes deep water spawns");
}

CIRCUIT_TEST("slime chunks use a private seed and do not depend on the level stream") {
    // The origin with the salt as seed selects Random(0).nextInt(10).
    require(slime_chunk(987234911ULL, {0, 0}) && !slime_chunk(987234911ULL ^ 1ULL, {0, 0}),
            "the world seed controls the chunk class");
    require(slime_chunk(987234911ULL - 4987142ULL + 5947611ULL, {-1, 0}),
            "signed coordinate terms are widened individually");
}

CIRCUIT_TEST("monster spawning admits magma cubes only on dry Nether footholds") {
    struct Site final : circuit::test::rules::RuleStub {
        using RuleStub::RuleStub;
        void nether() { enter(circuit::contracts::DimensionId::the_nether); }
        void end() { enter(circuit::contracts::DimensionId::the_end); }
        BlockState floor{registry_block("magma_block")};
        std::uint8_t brightness{7};
        std::uint8_t block_light(BlockPos) override { return brightness; }
        bool roof{};
        bool wet{};
        bool edge{};
        BlockState load_block(BlockPos p) override {
            if (roof && p.y == 66) return blocks::stone();
            if (edge && p == BlockPos{5, 67, 6}) return blocks::stone();
            return p.y == 63 ? floor : wet ? registry_block("lava", {{"level", "0"}}) : blocks::air();
        }
        std::optional<Generation> chunk_generation(ChunkPos) override { return Generation{1}; }
    };
    constexpr BlockPos p{3, 64, 4};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Site site(**BundleRegistry::select_for_replay(game, portal_rules));
        require(!monster_site(site, EntityKind::magma_cube, p, {}), "no Overworld magma pack");
        site.floor = blocks::stone();
        site.brightness = 8;
        require(monster_site(site, EntityKind::pillager, p, {}), "outpost permits block light eight");
        require(patrol_site(site, p), "patrol permits level eight");
        site.brightness = 9;
        require(!patrol_site(site, p), "too bright for a patrol");
        require(!monster_site(site, EntityKind::pillager, p, {}), "torch suppresses the outpost");
        site.brightness = 7;
        site.floor = registry_block("magma_block");
        require(!monster_site(site, EntityKind::blaze, p, {}) && !monster_site(site, EntityKind::ghast, p, {}),
                "a Nether population cannot leak into the Overworld");
        site.nether();
        require(monster_site(site, EntityKind::magma_cube, p, {}) &&
                !monster_site(site, EntityKind::slime, p, {}), "fireproof footing, dimension-specific kind");
        site.brightness = 11;
        require(monster_site(site, EntityKind::blaze, p, {}) && monster_site(site, EntityKind::ghast, p, {}),
                "a magma foothold is harmless to both airborne monsters");
        site.brightness = 12;
        require(!monster_site(site, EntityKind::blaze, p, {}) && monster_site(site, EntityKind::ghast, p, {}),
                "the blaze limit does not suppress a ghast");
        site.brightness = 7;
        site.edge = true;
        require(!monster_site(site, EntityKind::ghast, p, {}) && monster_site(site, EntityKind::blaze, p, {}),
                "a single obstructed upper corner excludes the four-block body");
        site.edge = false;
        site.wet = true;
        require(!monster_site(site, EntityKind::magma_cube, p, {}), "lava is not a dry pocket");
        site.wet = false;
        site.floor = registry_block("bedrock");
        require(!monster_site(site, EntityKind::magma_cube, p, {}), "no bedrock roof spawn");
        site.floor = blocks::stone();
        require(monster_site(site, EntityKind::wither_skeleton, p, {}), "eligible Nether column at light seven");
        require(monster_site(site, EntityKind::skeleton, p, {}) &&
                !monster_site(site, EntityKind::pillager, p, {}), "the fortress can also draw an ordinary skeleton");
        site.roof = true;
        require(!monster_site(site, EntityKind::wither_skeleton, p, {}), "a two-block gap clips the taller archer");
        require(!monster_site(site, EntityKind::enderman, p, {}), "the enderman needs the third cell");
        site.roof = false;
        site.brightness = 8;
        require(!monster_site(site, EntityKind::wither_skeleton, p, {}), "Nether block light eight");
        require(!monster_site(site, EntityKind::skeleton, p, {}), "bright fortress");
        require(!monster_site(site, EntityKind::enderman, p, {}), "the Nether light check also applies to visitors");
        site.brightness = 0;
        require(monster_site(site, EntityKind::enderman, p, {}), "dry Nether ledge");
        site.end();
        require(monster_site(site, EntityKind::enderman, p, {}) && !monster_site(site, zombie, p, {}),
                "a visitor can join an installed End population");
        Entity cargo(EntityKind::enderman);
        require(counts_as_monster(cargo), "empty hands count toward the cap");
        cargo.mob().enderman.carried = blocks::stone();
        require(!counts_as_monster(cargo) && blocks_monster_spawn(cargo), "carrying protects a living body");
    }
}

CIRCUIT_TEST("monster spawning rejects lit feet, airless sites, cold columns and single layer water") {
    struct Site final : circuit::test::rules::RuleStub {
        using RuleStub::RuleStub;
        BlockState below = blocks::stone(), feet = blocks::air(), head = blocks::air();
        int reads{};
        std::uint8_t sky{15};
        std::uint8_t sky_light(BlockPos) override { return sky; }
        BlockState load_block(BlockPos p) override {
            ++reads;
            require(p.x == 2 && p.z == 4 && p.y >= -61 && p.y <= -59, "no adjacent blocks are needed");
            return p.y == -61 ? below : p.y == -60 ? feet : head;
        }
        std::optional<Generation> chunk_generation(ChunkPos c) override {
            if (c != ChunkPos{}) return {};
            return Generation{2};
        }
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Site view(**BundleRegistry::select_for_replay(game, portal_rules));
        constexpr BlockPos p{2, -60, 4};
        require(!monster_site(view, zombie, {-1, -60, 4}, {}) && !monster_site(view, zombie, {2, -64, 4}, {}) &&
                !monster_site(view, drowned, {2, 319, 4}, {}) && !view.reads, "cannot borrow another column or layer");
        require(monster_site(view, zombie, p, {}) && !monster_site(view, drowned, p, {}), "a dry solid floor");
        require(monster_site(view, EntityKind::stray, p, {}) && monster_site(view, EntityKind::husk, p, {}) &&
                !monster_site(view, EntityKind::wither_skeleton, p, {}), "sky exposure and dimension");
        view.sky = 14;
        require(!monster_site(view, EntityKind::stray, p, {}) && monster_site(view, EntityKind::bogged, p, {}) &&
                monster_site(view, EntityKind::skeleton, p, {}) && !monster_site(view, EntityKind::husk, p, {}),
                "covered columns exclude strays and husks");
        const std::array low{physics::box_at({2.5, -58.03, 4.5}, .4, .3)};
        require(monster_site(view, zombie, p, low) && !monster_site(view, EntityKind::skeleton, p, low),
                "a 1.97 opening admits a zombie but clips an archer");
        const std::array lip{physics::box_at({2.5, -58.25, 4.5}, .3, .2)};
        require(monster_site(view, EntityKind::creeper, p, lip) && !monster_site(view, zombie, p, lip),
                "the shorter body can stand under an elevated actor");
        const std::array overlap{physics::box_at({2.5, -58.31, 4.5}, .3, .2)};
        require(!monster_site(view, EntityKind::creeper, p, overlap), "the occupied gap ends below a creeper's crown");
        view.head = blocks::stone();
        require(!monster_site(view, zombie, p, {}), "adult clearance before age");
        view.head = blocks::air();
        for (auto name : {"rail", "powered_rail", "white_carpet", "redstone_wire",
                          "heavy_weighted_pressure_plate", "scaffolding", "powder_snow"}) {
            view.feet = registry_block(name);
            require(!monster_site(view, zombie, p, {}), name);
        }
        for (auto name : {"cobweb", "tripwire", "oak_sign", "structure_void"}) {
            view.feet = registry_block(name);
            require(monster_site(view, zombie, p, {}), name);
        }
        view.feet = registry_block("snow", {{"layers", "1"}});
        require(monster_site(view, zombie, p, {}), "one snow layer");
        view.feet = registry_block("snow", {{"layers", "2"}});
        require(!monster_site(view, zombie, p, {}), "two snow layers");
        for (auto side : {"north", "south", "east", "west"}) {
            const auto open = registry_block("oak_trapdoor", {{"open", "true"}, {"half", "top"}, {"facing", side}});
            const auto closed = registry_block("oak_trapdoor", {{"half", "top"}, {"facing", side}});
            view.feet = open;
            require(monster_site(view, zombie, p, {}), "room at the center of an open cover");
            view.feet = closed;
            require(!monster_site(view, zombie, p, {}), "closed cover clips the legs");
            view.feet = blocks::air();
            view.head = open;
            require(monster_site(view, zombie, p, {}), "head room inside an open cover");
            view.head = closed;
            require(!monster_site(view, zombie, p, {}), "closed cover clips the head");
            require(monster_site(view, EntityKind::creeper, p, {}) &&
                    !monster_site(view, EntityKind::skeleton, p, {}), "only the shorter body fits under the top cover");
            view.head = registry_block("oak_trapdoor", {{"half", "bottom"}, {"facing", side}});
            require(!monster_site(view, EntityKind::creeper, p, {}), "a low cover clips all three bodies");
            view.head = blocks::air();
        }
        for (auto ground : {blocks::glass(), registry_block("bedrock"), registry_block("magma_block"),
                            registry_block("oak_leaves"), registry_block("stone_slab")}) {
            view.below = ground;
            require(!monster_site(view, zombie, p, {}), "invalid surface");
        }
        view.below = blocks::stone();
        view.feet = blocks::water_source();
        require(!monster_site(view, zombie, p, {}) && !monster_site(view, drowned, p, {}), "one wet layer");
        view.below = blocks::water_flowing(1);
        require(monster_site(view, drowned, p, {}), "flowing water below the feet");
        view.head = blocks::water_source();
        view.feet = registry_block("seagrass");
        require(monster_site(view, drowned, p, {}), "aquatic plant under water");
        const std::array occupied{circuit::gameplay::physics::box_at({2.5, -60., 4.5}, .4f, .3f)};
        require(!monster_site(view, drowned, p, occupied), "another creature overlaps the candidate");
    }
    require(dark_enough(0, 0, 0, 0, 0) && !dark_enough(1, 0, 0, 31, 7), "any block light excludes a spawn");
    require(!dark_enough(0, 15, 7, 31, 7) && dark_enough(0, 15, 8, 15, 7) &&
            !dark_enough(0, 15, 8, 14, 7) && !dark_enough(0, 15, 8, 15, 6), "two independent sky checks");
}

CIRCUIT_TEST("monster spawning checks all nine cells touched by a spider and respects a missing neighbor") {
    struct Edge final : circuit::test::rules::RuleStub {
        using RuleStub::RuleStub;
        BlockPos obstruction{};
        BlockState cell = blocks::stone();
        BlockState load_block(BlockPos p) override {
            if (p == obstruction) return cell;
            return p.y == -61 ? blocks::stone() : blocks::air();
        }
        std::optional<Generation> chunk_generation(ChunkPos) override { return Generation{2}; }
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Edge room(**BundleRegistry::select_for_replay(game, portal_rules));
        constexpr BlockPos p{15, -60, 15};
        constexpr auto spider = EntityKind::spider;
        require(monster_site(room, spider, p, {}) && !monster_site(room, EntityKind::cave_spider, p, {}),
                "only ordinary spiders are eligible");
        for (int x = 14; x <= 16; ++x) {
            for (int z = 14; z <= 16; ++z) {
                if (x == p.x && z == p.z) continue;
                room.obstruction = {x, p.y, z};
                for (auto state : {blocks::stone(), BlockState::unloaded_sentinel(), blocks::water_source()}) {
                    room.cell = state;
                    require(!monster_site(room, spider, p, {}) && monster_site(room, zombie, p, {}),
                            "only the wide body touches the adjacent cell");
                }
            }
        }
        room.cell = blocks::air();
        const std::array touching{physics::box_at({16.21, -60., 16.21}, .3, .2)};
        require(!monster_site(room, spider, p, touching) && monster_site(room, zombie, p, touching),
                "a living obstacle can overlap only the far corner");
    }
}

CIRCUIT_TEST("monster spawning counts ordinary NoAI actors and keeps persistent actors as obstacles") {
    for (auto kind : {zombie, drowned, EntityKind::endermite, EntityKind::creeper,
                      EntityKind::spider, EntityKind::cave_spider,
                      EntityKind::skeleton, EntityKind::stray, EntityKind::bogged}) {
        Entity body{kind};
        if (body.undead_family()) body.undead().no_ai = true;
        else if (body.spider_or_creeper()) body.hostile_mob().no_ai = true;
        else body.endermite().traits.no_ai = true;
        require(counts_as_monster(body) && blocks_monster_spawn(body), "NoAI still counts");
        if (body.undead_family()) body.undead().persistent = true;
        else if (body.spider_or_creeper()) body.hostile_mob().persistent = true;
        else body.endermite().traits.persistent = true;
        require(!counts_as_monster(body) && blocks_monster_spawn(body), "persistent but present");
    }
    const Entity cloud{EntityKind::area_effect_cloud};
    require(!counts_as_monster(cloud) && !blocks_monster_spawn(cloud), "the residual cloud is never a monster");
    require(!counts_as_monster(Entity{EntityKind::cow}) && blocks_monster_spawn(Entity{EntityKind::cow}) &&
            !blocks_monster_spawn(Entity{EntityKind::item}), "livestock and loose items");
}

CIRCUIT_TEST("monster spawning separates floor support from the surface rules in both releases") {
    for (auto release : {"1.21.4", "1.21.8"}) {
        for (auto name : {"stone", "packed_ice", "blue_ice", "snow_block", "soul_sand", "tnt", "slime_block"})
            require(monster_floor(registry_block(name), release), name);
        for (auto name : {"bedrock", "barrier", "glass", "red_stained_glass", "tinted_glass", "ice",
                          "dirt_path", "magma_block", "copper_grate", "honey_block", "chest"})
            require(!monster_floor(registry_block(name), release), name);
        const auto top = registry_block("stone_slab", {{"type", "top"}});
        const auto bottom = registry_block("stone_slab", {{"type", "bottom"}});
        const auto stairs = registry_block("stone_stairs", {{"half", "top"}});
        const auto hatch = registry_block("oak_trapdoor", {{"half", "top"}});
        const auto leaves = registry_block("oak_leaves", {{"persistent", "true"}});
        require(monster_floor(top, release) && monster_floor(stairs, release), "inverted solid surfaces");
        require(!monster_floor(bottom, release) && !monster_floor(hatch, release) && !monster_floor(leaves, release),
                "lower steps, cover and foliage");
    }
}

CIRCUIT_TEST("monster spawning handles weathered grates, wooden covers and recessed floors") {
    for (auto release : {"1.21.4", "1.21.8"}) {
        for (auto name : {"copper_block", "cut_copper", "waxed_oxidized_copper", "copper_bulb",
                          "mangrove_roots", "muddy_mangrove_roots", "mud", "soul_soil", "shulker_box",
                          "crafting_table", "observer", "redstone_block", "piston", "deepslate"})
            require(monster_floor(registry_block(name), release), name);
        for (auto name : {"exposed_copper_grate", "weathered_copper_grate", "oxidized_copper_grate",
                          "waxed_copper_grate", "waxed_exposed_copper_grate", "waxed_weathered_copper_grate",
                          "waxed_oxidized_copper_grate", "farmland", "scaffolding", "powder_snow"})
            require(!monster_floor(registry_block(name), release), name);
        for (auto name : {"iron_trapdoor", "cherry_trapdoor", "copper_trapdoor", "waxed_oxidized_copper_trapdoor"})
            require(!monster_floor(registry_block(name, {{"half", "top"}}), release), name);
        require(monster_floor(registry_block("stone_slab", {{"type", "double"}}), release) &&
                monster_floor(registry_block("oak_slab", {{"type", "top"}}), release), "raised solid supports");
    }
}
CIRCUIT_TEST("monster passes in other dimensions leave the overworld siege clock alone") {
    using circuit::gameplay::SiegeState;
    struct Room final : circuit::test::rules::RuleStub {
        using RuleStub::RuleStub;
        using RuleStub::enter;
        std::vector<Presence> presences() override { return {}; }
        std::int32_t game_rule(std::string_view key) override { return key == "doMobSpawning"; }
        std::uint8_t difficulty() override { return 2; }
        Sky sky() override { return {18000, 11}; }
        Tick now() const override { return 42; }
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Room room(**BundleRegistry::select_for_replay(game, portal_rules));
        SiegeState siege{{32, 64, 0}, 19, 2, SiegeState::Stage::begun};
        const auto pass = [&](DimensionId level) {
            room.enter(level);
            spawn_monsters(room, {0, 64, 0}, 63, {}, {{0, 0}}, 123, nullptr, nullptr, &siege);
        };
        pass(DimensionId::overworld);
        require(siege.delay == 1, "one tick closer to the next zombie");
        const auto saved = siege;
        pass(DimensionId::the_nether);
        pass(DimensionId::the_end);
        require(siege == saved, "still one tick left in the overworld");
    }
}

CIRCUIT_TEST("patrol scheduling pauses in disabled worlds and shares the section boundary convention") {
    struct Empty final : circuit::test::rules::RuleStub {
        using RuleStub::RuleStub;
        bool enabled{};
        std::vector<Presence> presences() override { return {}; }
        std::int32_t game_rule(std::string_view key) override { return key == "doMobSpawning" || enabled; }
        std::uint8_t difficulty() override { return 2; }
        Sky sky() override { return {120001, 0}; }
        Tick now() const override { return 42; }
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Empty room(**BundleRegistry::select_for_replay(game, portal_rules));
        std::uint16_t delay{2};
        const auto pass = [&] { spawn_monsters(room, {0,64,0}, 63, {}, {{0,0}}, 123, &delay); };
        pass();
        require(delay == 2, "doPatrolSpawning off");
        room.enabled = true;
        pass();
        require(delay == 1, "one per pass");
        pass();
        require(delay >= 12000 && delay <= 13199, "next attempt in ten to eleven minutes");
    }
    using circuit::gameplay::detail::village::inside;
    require(inside({-1,-1,-1}, {-48,-48,-48}, 2) && !inside({-1,-1,-1}, {-49,-48,-48}, 2) &&
            !inside({-1,-1,-1}, {-48,32,-48}, 2), "negative and vertical section boundaries");
}

CIRCUIT_TEST("monster spawning checks the world cap once and tests players again at each source") {
    struct Room final : circuit::test::rules::RuleStub {
        using RuleStub::RuleStub;
        LevelRandom random{32};
        std::vector<Entity> bodies;
        std::vector<Presence> players{{{1, 1}, {8., -63, 8.}}, {{2, 2}, {136., -63, 8.}}};
        std::vector<Presence> presences() override { return players; }
        std::string_view biome_at(BlockPos) const override { return "minecraft:plains"; }
        std::int32_t game_rule(std::string_view key) override { return key == "doMobSpawning"; }
        std::uint8_t difficulty() override { return 2; }
        Sky sky() override { return {18000, 11}; }
        std::uint8_t sky_light(BlockPos) override { return 0; }
        std::uint8_t block_light(BlockPos) override { return 0; }
        std::optional<Generation> chunk_generation(ChunkPos) override { return Generation{1}; }
        std::optional<std::int32_t> column_top(std::int32_t, std::int32_t) override { return -64; }
        Tick now() const override { return 1; }
        LevelRandom& level_random() override { return random; }
        BlockState load_block(BlockPos p) override { return p.y == -64 ? blocks::stone() : blocks::air(); }
        std::uint32_t record(TraceKind, BlockPos, std::uint64_t, std::uint64_t, std::uint64_t) override { return 0; }
        bool can_spawn_linked(unsigned) const override { return true; }
        std::vector<EntityId> entities_in_cells(BlockPos, BlockPos) override {
            std::vector<EntityId> ids;
            for (const auto& e : bodies) ids.push_back(e.id);
            return ids;
        }
        EntityId spawn_entity(const Entity& body) override {
            auto& added = bodies.emplace_back(body);
            added.assign_spawn_id({bodies.size()});
            return added.id;
        }
        const Entity* peek_entity(EntityId id) override { return &bodies.at(id.value - 1); }
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Room room(**BundleRegistry::select_for_replay(game, portal_rules));
        std::vector<ChunkPos> field;
        for (int z = -5; z <= 5; ++z) for (int x = 3; x <= 13; ++x) field.push_back({x, z});
        const auto pass = [&] { spawn_monsters(room, {8, -64, 8}, 63, {}, field); };
        Entity held{zombie};
        held.position = {.5, -63, 8.5};
        held.zombie().no_ai = true;
        for (int i = 0; i < 101; ++i) room.spawn_entity(held);
        // Two overlapping squares have capacity 102. Only the first
        // player counts the 101 bodies in the chunk centered at (8,8).
        room.players[1].position.x = 135.999999;
        pass();
        require(room.bodies.size() == 101 && !room.random.draws(), "the second player is locally full");
        room.players[1].position.x = 136.;
        pass();
        require(room.bodies.size() > 105 && room.bodies.size() <= 174, "several packs fit in one admitted pass");
        const auto before = room.random.state();
        pass();
        require(room.random.state() == before, "a full world rejects the next pass before any rolls");
    }
}

CIRCUIT_TEST("monster spawning partitions skeleton weights without enlarging a biome table") {
    const auto check = [](std::string_view name, int ordinary, int stray, int bogged) {
        const auto table = monsters(name);
        int normal{}, cold{}, wet{};
        for (int i = 0; i < table.total; ++i) {
            const auto which = table.draw(i);
            if (!which) continue;
            require(table.permits(*which), "the chosen creature can continue its pack");
            normal += *which == EntityKind::skeleton;
            cold += *which == EntityKind::stray;
            wet += *which == EntityKind::bogged;
        }
        require(normal == ordinary && cold == stray && wet == bogged &&
                table.permits(EntityKind::skeleton) == bool(ordinary) &&
                table.permits(EntityKind::stray) == bool(stray) && table.permits(EntityKind::bogged) == bool(bogged),
                "spawn weights and pack admission");
    };
    for (const auto biome : {"minecraft:plains", "minecraft:frozen_ocean", "minecraft:frozen_river",
                             "minecraft:desert", "minecraft:dripstone_caves", "minecraft:snowy_taiga"})
        check(biome, 100, 0, 0);
    for (const auto biome : {"minecraft:snowy_plains", "minecraft:ice_spikes"}) check(biome, 20, 80, 0);
    for (const auto biome : {"minecraft:swamp", "minecraft:mangrove_swamp"}) check(biome, 70, 0, 30);
    check("minecraft:deep_dark", 0, 0, 0);
}

} // namespace
