// SPDX-License-Identifier: AGPL-3.0-only
// The official advancements that ask for variants, ages, gear, victims and
// passengers, each reached and missed as both official servers did it
// (tests/fixtures/probes/progress/event_facts-*.jsonl).
#include "advancement_trial.hpp"

namespace circuit::test::avatar {
namespace {
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};

struct Play {
    Trial t;
    const Entity find(EntityKind kind) const {
        const auto state = t.h->engine->dump();
        const Entity* last{};
        for (const auto& e : state.level(level).entities) if (e.kind == kind) last = &e;
        require(last != nullptr, std::string("a standing ") + std::string(gameplay::entity_kind_name(kind)));
        return *last;
    }
    void hold(std::string_view item) { t.run("item replace entity @s weapon.mainhand with minecraft:" + std::string(item)); }
    void touch(EntityId id) {
        t.h->tick({contracts::PlayerUseAnimal{player, id, 0, true}});
        t.ticks(1);
    }
    bool won(const std::string& name, const std::string& criterion) const {
        const auto known = t.h->engine->player(player)->knowledge.data();
        const auto found = known.advancements.find("minecraft:" + name);
        return found != known.advancements.end() && found->second.contains(criterion);
    }
    void none(std::string_view kinds) { t.run("kill @e[type=" + std::string(kinds) + "]"); t.ticks(25); }
};

template <class Scene>
void each(Scene scene) {
    const Probes empty(std::map<std::string, std::pair<std::string, std::string>>{});
    for (auto version : versions) {
        auto t = Trial::open(version, empty);
        if (!t) continue;
        t->run("difficulty normal");
        t->run("gamerule doMobSpawning false");
        Play play{std::move(*t)};
        scene(play);
    }
}

CIRCUIT_TEST("taming tells the variant of a cat and of a wolf") {
    each([](Play& p) {
        const auto tame = [&](EntityKind kind, std::string_view name, std::string_view variant, std::string_view food) {
            p.t.run(std::format("summon {} 2.5 0 2.5 {{NoAI:1b,variant:\"minecraft:{}\"}}", name, variant));
            const auto id = p.find(kind).id;
            p.hold(std::string(food) + " 64");
            for (int i = 0; i < 60 && !p.won("husbandry/tame_an_animal", "tamed_animal"); ++i) p.touch(id);
            require(p.won("husbandry/tame_an_animal", "tamed_animal"), "tamed");
        };
        tame(EntityKind::cat, "cat", "siamese", "cod");
        require(p.won("husbandry/complete_catalogue", "minecraft:siamese") && !p.won("husbandry/complete_catalogue", "minecraft:red"), "a siamese cat");
        p.t.clear();
        tame(EntityKind::wolf, "wolf", "spotted", "bone");
        require(p.won("husbandry/whole_pack", "minecraft:spotted") && !p.won("husbandry/whole_pack", "minecraft:ashen"), "a spotted wolf");
    });
}

CIRCUIT_TEST("a lead tells the variant of a frog when it is tied, not when it comes off") {
    each([](Play& p) {
        for (const std::string variant : {"cold", "temperate", "warm"}) {
            p.t.clear();
            p.t.run(std::format("summon frog 2.5 0 2.5 {{NoAI:1b,variant:\"minecraft:{}\"}}", variant));
            const auto id = p.find(EntityKind::frog).id;
            p.hold("lead 2");
            p.touch(id);
            for (const std::string other : {"cold", "temperate", "warm"})
                require(p.won("husbandry/leash_all_frog_variants", "minecraft:" + other) == (other == variant),
                        "the frog's variant " + variant + ", asked for " + other + (p.find(EntityKind::frog).leash() ? ", tied" : ", not tied"));
            p.t.clear();
            p.touch(id);
            require(!p.won("husbandry/leash_all_frog_variants", "minecraft:" + variant), "untying");
            p.none("frog");
            p.t.run("kill @e[type=item]");
        }
    });
}

CIRCUIT_TEST("feeding and giving tell the young from the grown, and what the player wears") {
    each([](Play& p) {
        const auto gift = [&](EntityKind kind, std::string_view name, std::string_view data, std::string_view item) {
            p.t.clear();
            p.t.run(std::format("summon {} 2.5 0 2.5 {{NoAI:1b,{}}}", name, data));
            p.hold(item);
            p.touch(p.find(kind).id);
            p.none(name);
        };
        gift(EntityKind::sniffer, "sniffer", "Age:-24000", "torchflower_seeds 2");
        require(p.won("husbandry/feed_snifflet", "feed_snifflet"), "a young sniffer");
        gift(EntityKind::sniffer, "sniffer", "Age:0", "torchflower_seeds 2");
        require(!p.won("husbandry/feed_snifflet", "feed_snifflet"), "a grown sniffer");
        gift(EntityKind::piglin, "piglin", "IsImmuneToZombification:1b,IsBaby:1b", "gold_ingot 2");
        require(!p.won("nether/distract_piglin", "distract_piglin_directly"), "a young piglin takes no gift");
        gift(EntityKind::piglin, "piglin", "IsImmuneToZombification:1b", "gold_ingot 2");
        require(p.won("nether/distract_piglin", "distract_piglin_directly"), "a grown piglin");
        p.t.run("item replace entity @s armor.feet with minecraft:golden_boots");
        gift(EntityKind::piglin, "piglin", "IsImmuneToZombification:1b", "gold_ingot 2");
        require(!p.won("nether/distract_piglin", "distract_piglin_directly"), "a player with golden boots");
    });
}

CIRCUIT_TEST("recorded interactions with a boat match both age predicates") {
    const Probes probes({
        {"adult", {"player_interacted_with_entity", R"({"entity":[{"condition":"minecraft:entity_properties","entity":"this","predicate":{"flags":{"is_baby":false}}}]})"}},
        {"baby", {"player_interacted_with_entity", R"({"entity":[{"condition":"minecraft:entity_properties","entity":"this","predicate":{"flags":{"is_baby":true}}}]})"}},
    });
    for (auto version : versions) {
        auto t = Trial::open(version, probes);
        if (!t) continue;
        Play p{std::move(*t)};
        p.t.run("summon oak_boat 2.5 0 2.5");
        p.t.h->tick({contracts::PlayerBoat{player, p.find(EntityKind::boat).id, contracts::PlayerBoat::Action::board}});
        p.t.ticks(2);
        require(p.t.has("adult") && p.t.has("baby"), "board an empty boat");
    }
}

CIRCUIT_TEST("a boat tells of the goat that sat in it first") {
    const auto board = [](const std::string& first, bool tells) {
        each([&](Play& p) {
            p.t.run("summon oak_boat 2.5 0 2.5");
            if (!first.empty()) {
                p.t.run("summon " + first + " 2.5 0 2.5");
                p.t.run("ride @e[type=" + first + ",limit=1] mount @e[type=oak_boat,limit=1]");
            }
            p.t.h->tick({contracts::PlayerBoat{player, p.find(EntityKind::boat).id, contracts::PlayerBoat::Action::board}});
            p.t.ticks(2);
            const auto seats = p.find(EntityKind::boat).boat().ride.read().seats;
            require(seats[0].occupied() && seats[1].occupied() == !first.empty(), "everybody sits in the boat");
            require(p.won("husbandry/ride_a_boat_with_a_goat", "ride_a_boat_with_a_goat") == tells, "with " + first);
        });
    };
    board("", false);
    board("wolf", false);
    board("goat", true);
}

CIRCUIT_TEST("honey is safe above the smoke of a fire up to five blocks below") {
    each([](Play& p) {
        const auto harvest = [&](int depth, std::string_view fire, int cover, std::string_view what) {
            p.t.clear();
            p.t.run("fill 2 0 2 2 7 2 air");
            p.t.run(std::format("setblock 2 {} 2 {}", 7 - depth, fire));
            if (cover) p.t.run(std::format("setblock 2 {} 2 {}", 7 - cover, what));
            p.t.run("setblock 2 7 2 bee_nest[honey_level=5]");
            p.t.teleport("tp @s 0.5 6 0.5");
            p.hold("glass_bottle 2");
            p.t.use(2, 7, 2, 4, .5f);
            p.t.ticks(2);
            return p.won("husbandry/safely_harvest_honey", "safely_harvest_honey");
        };
        p.t.run("setblock 0 5 0 stone");
        require(harvest(1, "campfire", 0, ""), "right above");
        require(harvest(5, "soul_campfire", 0, ""), "five above");
        require(!harvest(6, "campfire", 0, ""), "six above");
        require(!harvest(1, "campfire[lit=false]", 0, ""), "an unlit fire");
        require(!harvest(1, "fire", 0, ""), "a fire of its own");
        require(harvest(3, "campfire", 2, "stone"), "a block right on the fire");
        require(!harvest(3, "campfire", 1, "stone"), "a block right below the nest");
        require(harvest(3, "campfire", 1, "red_carpet"), "a carpet");
        require(harvest(3, "campfire", 1, "water"), "water");
    });
}

CIRCUIT_TEST("a captain is told by the exact banner on its head") {
    each([](Play& p) {
        const std::string name = p.t.h->bundle.protocol == 772 ? "{translate:\"block.minecraft.ominous_banner\"}" :
                                                              "'{\"translate\":\"block.minecraft.ominous_banner\"}'";
        const auto banner = [&](std::string_view first, std::string_view named) {
            return std::format("white_banner[banner_patterns=[{{color:\"cyan\",pattern:\"minecraft:{}\"}},"
                "{{color:\"light_gray\",pattern:\"minecraft:stripe_bottom\"}},{{color:\"gray\",pattern:\"minecraft:stripe_center\"}},"
                "{{color:\"light_gray\",pattern:\"minecraft:border\"}},{{color:\"black\",pattern:\"minecraft:stripe_middle\"}},"
                "{{color:\"light_gray\",pattern:\"minecraft:half_horizontal\"}},{{color:\"light_gray\",pattern:\"minecraft:circle\"}},"
                "{{color:\"black\",pattern:\"minecraft:border\"}}]{}]", first, named);
        };
        const auto kill = [&](std::string_view kind, std::string_view slot, const std::string& item) {
            p.t.clear();
            p.t.run(std::format("summon {} 2.5 0 2.5 {{NoAI:1b}}", kind));
            p.t.run(std::format("item replace entity @e[type={},limit=1] {} with {}", kind, slot, item));
            p.t.run(std::format("damage @e[type={},limit=1] 100 minecraft:player_attack by @s", kind));
            p.t.ticks(2);
            require(p.won("adventure/kill_a_mob", "minecraft:" + std::string(kind)), "a kill");
            const bool found = p.won("adventure/voluntary_exile", "voluntary_exile");
            p.none(kind);
            return found;
        };
        const auto named = (p.t.h->bundle.protocol == 772 ? ",item_name=" : ",item_name=") + name;
        require(kill("pillager", "armor.head", banner("rhombus", named)), "the captain's banner");
        require(!kill("pillager", "armor.head", banner("rhombus", "")), "without its name");
        require(!kill("pillager", "armor.head", banner("cross", named)), "with another layer");
        require(!kill("pillager", "weapon.offhand", banner("rhombus", named)), "in the hand");
        require(!kill("zombie", "armor.head", banner("rhombus", named)), "on a zombie");
    });
}

CIRCUIT_TEST("recorded pots fire twice per shift-clicked result and once on the cursor") {
    each([](Play& p) {
        p.t.run("setblock 0 0 2 crafting_table");
        p.t.use(0, 0, 2);
        constexpr BlockPos table{0, 0, 2};
        constexpr std::array parts{"angler_pottery_sherd", "archer_pottery_sherd", "arms_up_pottery_sherd", "blade_pottery_sherd"};
        const auto click = [&](std::int16_t slot, std::uint8_t mode = 0) {
            p.t.h->tick({contracts::ContainerClick{player, table, slot, 0, mode, false, {}, {}}});
        };
        for (const auto sets : {1, 2, 3, 0}) {
            const auto count = static_cast<std::uint8_t>(sets ? sets : 1);
            for (std::size_t i = 0; i < parts.size(); ++i) {
                const auto item = items::by_name("minecraft:" + std::string(parts[i])).value();
                p.t.h->tick({SetPlayerSlot{player, static_cast<std::uint8_t>(hotbar_first + i), {item, count}}});
                click(static_cast<std::int16_t>(37 + i));
                click(static_cast<std::int16_t>(2 + 2 * i));
            }
            click(0, sets ? 1 : 0);
            int credits = 0;
            for (const auto& fact : p.t.h->engine->criteria()) if (fact.trigger == "minecraft:recipe_crafted") {
                require(fact.player == player && fact.id == "minecraft:decorated_pot" && fact.ingredients.size() == 4,
                        "the same player, recipe and four ingredients");
                ++credits;
            }
            require(credits == (sets ? 2 * sets : 1), std::format("craft events for {} pots", count));
        }
    });
}

CIRCUIT_TEST("a pot tells the four sherds it was made of") {
    each([](Play& p) {
        const auto make = [&](std::string_view first) {
            p.t.clear();
            p.t.run("setblock 0 0 2 crafting_table");
            p.t.use(0, 0, 2);
            constexpr BlockPos table{0, 0, 2};
            const std::array<std::string_view, 4> parts{first, "archer_pottery_sherd", "arms_up_pottery_sherd", "blade_pottery_sherd"};
            constexpr std::array<std::int16_t, 4> cells{2, 4, 6, 8};
            for (std::size_t i = 0; i < 4; ++i)
                p.t.h->tick({SetPlayerSlot{player, static_cast<std::uint8_t>(hotbar_first + i),
                                           {items::by_name("minecraft:" + std::string(parts[i])).value(), 1}}});
            const auto click = [&](std::int16_t slot) {
                p.t.h->tick({contracts::ContainerClick{player, table, slot, 0, 0, false, {}, {}}});
            };
            for (std::size_t i = 0; i < 4; ++i) {
                click(static_cast<std::int16_t>(37 + i));
                click(cells[i]);
            }
            click(0);
            p.t.ticks(2);
            const bool found = p.won("adventure/craft_decorated_pot_using_only_sherds", "pot_crafted_using_only_sherds");
            p.t.h->input(p.t.h->play("container_close").varint(1).take());
            p.t.ticks(1);
            p.t.run("clear @s");
            p.t.run("setblock 0 0 2 air");
            return found;
        };
        require(make("angler_pottery_sherd"), "four sherds");
        require(!make("brick"), "three sherds and a brick");
    });
}

CIRCUIT_TEST("the first stroke of a brush tells the table of a suspicious block") {
    each([](Play& p) {
        p.t.run("setblock 0 0 2 suspicious_sand{LootTable:\"minecraft:archaeology/desert_pyramid\",LootTableSeed:3L}");
        p.hold("brush");
        p.t.h->input(p.t.h->play("move_player_rot").f32(0).f32(31).u8(1).take());
        p.t.use(0, 0, 2, 2, .7f);
        p.t.ticks(12);
        require(p.won("adventure/salvage_sherd", "desert_pyramid"), "the table");
        require(!p.won("adventure/salvage_sherd", "desert_well"), "no other");
    });
}

CIRCUIT_TEST("whoever kills an axolotl's prey nearby gets regeneration and loses mining fatigue") {
    each([](Play& p) {
        const auto thanks = [&](double z, std::string_view before) {
            p.t.clear();
            p.t.run("effect clear @s");
            p.t.run("fill -4 0 1 4 3 9 glass");
            p.t.run("fill -3 0 2 3 2 8 water");
            p.t.run("summon tropical_fish 0.5 1 6.5 {NoAI:1b}");
            p.t.run("data merge entity @e[type=tropical_fish,limit=1] {Health:900f,attributes:[{id:\"minecraft:max_health\",base:900}]}");
            p.t.run("summon axolotl 0.5 1 4.5");
            for (int i = 0; i < 400 && p.find(EntityKind::axolotl).mob().victim == entity::Uuid{}; ++i) p.t.ticks(1);
            const auto friendly = p.find(EntityKind::axolotl);
            require(friendly.mob().victim != entity::Uuid{}, "the axolotl hunts");
            p.t.teleport(std::format("tp @s 0.5 0 {}", friendly.position.z + z));
            if (!before.empty()) p.t.run("effect give @s " + std::string(before));
            p.t.run("damage @e[type=tropical_fish,limit=1] 5000 minecraft:player_attack by @s");
            p.t.ticks(3);
            const bool found = p.won("husbandry/kill_axolotl_target", "kill_axolotl_target");
            p.none("!player");
            return found;
        };
        const auto left = [&](std::string_view effect) {
            const auto inventory = p.t.h->engine->player(player);
            require(inventory && inventory->avatar, "the helper has an avatar");
            const auto& list = inventory->avatar->living.effects;
            const auto at = std::ranges::find(list, *gameplay::effects::id(effect), &gameplay::effects::Effect::id);
            return at == list.end() ? 0 : at->levels.front().duration;
        };
        require(thanks(12, "minecraft:mining_fatigue 100 1"), "twelve blocks away");
        require(left("regeneration") > 0, "the axolotl gave the helper regeneration");
        require(!left("mining_fatigue"), "mining fatigue ends");
        require(!thanks(24, ""), "twenty-four blocks away");
        require(!left("regeneration"), "no regeneration from afar");
        require(!thanks(12, "minecraft:regeneration 100 2"), "a stronger regeneration stays");
    });
}

} // namespace
} // namespace circuit::test::avatar
