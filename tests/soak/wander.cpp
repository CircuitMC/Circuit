// SPDX-License-Identifier: AGPL-3.0-only
#include "wander.hpp"
#include <algorithm>
#include <cmath>
#include <format>

namespace circuit::test::soak {
namespace {
constexpr int ground = Rig::floor;

// Kinds that a player cannot ride, hit or feed, or that need more than a name.
bool creature_kind(std::string_view name) {
    for (std::string_view other : {"player", "item", "experience_orb", "tnt", "falling_block", "arrow", "spectral_arrow", "snowball", "egg",
             "ender_pearl", "eye_of_ender", "experience_bottle", "potion", "splash_potion", "lingering_potion", "trident", "fireball",
             "small_fireball", "dragon_fireball", "wither_skull", "wind_charge", "breeze_wind_charge", "llama_spit", "shulker_bullet",
             "firework_rocket", "fishing_bobber", "evoker_fangs", "area_effect_cloud", "lightning_bolt", "leash_knot", "marker", "interaction",
             "item_display", "block_display", "text_display", "ominous_item_spawner", "painting", "item_frame", "glow_item_frame"})
        if (name == other) return false;
    return !name.empty();
}
bool boat(std::string_view kind) { return kind.ends_with("_boat") || kind.ends_with("_raft"); }
bool cart(std::string_view kind) { return kind.ends_with("minecart"); }
bool steed(std::string_view kind) {
    return kind == "horse" || kind == "donkey" || kind == "mule" || kind == "skeleton_horse" || kind == "zombie_horse" || kind == "llama" ||
           kind == "trader_llama" || kind == "camel";
}

// What a creature eats, is bred, tamed, healed or otherwise used with.
std::vector<std::string_view> treats(std::string_view kind) {
    if (kind == "cow" || kind == "mooshroom") return {"wheat", "bucket", "bowl", "shears"};
    if (kind == "sheep") return {"wheat", "shears", "red_dye"};
    if (kind == "goat") return {"wheat", "bucket"};
    if (kind == "pig") return {"carrot", "saddle", "carrot_on_a_stick"};
    if (kind == "chicken" || kind == "parrot") return {"wheat_seeds", "cookie"};
    if (kind == "wolf") return {"bone", "beef", "wolf_armor", "shears", "armadillo_scute", "lime_dye"};
    if (kind == "cat" || kind == "ocelot") return {"cod", "salmon", "blue_dye"};
    if (kind == "horse" || kind == "donkey" || kind == "mule") return {"golden_carrot", "sugar", "saddle", "chest", "iron_horse_armor", "golden_apple"};
    if (kind == "llama" || kind == "trader_llama") return {"hay_block", "wheat", "chest", "red_carpet"};
    if (kind == "camel") return {"cactus", "saddle"};
    if (kind == "fox") return {"sweet_berries", "glow_berries"};
    if (kind == "rabbit") return {"carrot", "dandelion"};
    if (kind == "turtle") return {"seagrass"};
    if (kind == "panda") return {"bamboo", "cake"};
    if (kind == "bee") return {"dandelion", "poppy"};
    if (kind == "strider") return {"warped_fungus", "saddle", "warped_fungus_on_a_stick"};
    if (kind == "hoglin") return {"crimson_fungus"};
    if (kind == "axolotl") return {"tropical_fish_bucket", "water_bucket"};
    if (kind == "frog" || kind == "tadpole") return {"slime_ball", "water_bucket"};
    if (kind == "sniffer") return {"torchflower_seeds"};
    if (kind == "armadillo") return {"spider_eye", "brush"};
    if (kind == "allay") return {"amethyst_shard", "diamond", "stone"};
    if (kind == "villager" || kind == "wandering_trader") return {"emerald", "bread", "bell"};
    if (kind == "zombie_villager") return {"golden_apple"};
    if (kind == "piglin") return {"gold_ingot", "gold_block"};
    if (kind == "iron_golem") return {"iron_ingot"};
    if (kind == "snow_golem" || kind == "bogged") return {"shears"};
    if (kind == "creeper") return {"flint_and_steel", "fire_charge"};
    if (kind == "happy_ghast" || kind == "ghast") return {"snowball", "red_harness", "shears"};
    if (kind == "cod" || kind == "salmon" || kind == "pufferfish" || kind == "tropical_fish") return {"water_bucket"};
    if (kind == "dolphin") return {"cod"};
    if (kind == "armor_stand") return {"diamond_chestplate", "stick"};
    if (kind == "wither" || kind == "ender_dragon") return {"end_crystal", "bow"};
    return {"stick"};
}

enum Deed {
    hit, touch, treat, steer, alight, drive, leave, join, use, use_on, open_menu, click, close_menu, drop, dig, birth, travel, wound, seat, effect,
    mode, rules, build, die, sleep, walk, reopen, freeze, hand, edit, glide, shoot, fish, idle, rope, shoulder, away_and_back, quarrel, alone, deeds
};
constexpr std::array<int, deeds> base{
    14, 10, 10, 6, 5, 5, 5, 6, 8, 8, 6, 8, 2, 3, 5, 6, 6, 5, 5, 4,
    2, 3, 5, 3, 2, 8, 2, 1, 6, 4, 2, 4, 2, 4, 4, 3, 4, 5, 5};
} // namespace

Wanderer::Wanderer(std::uint64_t seed) : random_(seed * 0x9E3779B97F4A7C15u + 1) {
    old_ = seed % 2 == 0;
    script.version = old_ ? "java-1.21.4" : "java-1.21.8";
    script.seed = seed;
    script.oracle = seed % 6 < 2;
    script.every = static_cast<std::uint32_t>(any({"1", "2", "4"})[0] - '0');
    for (std::uint8_t i = 0; i < entity_kind_count; ++i) {
        auto name = std::string(entity_kind_name(static_cast<EntityKind>(i)));
        if (name.starts_with("minecraft:")) name.erase(0, 10);
        if (old_ && name == "happy_ghast") continue;
        if (creature_kind(name) && std::ranges::find(living_, name) == living_.end()) living_.push_back(std::move(name));
    }
    std::ranges::sort(living_);
    for (int n = between(1, 5); n > 0; --n) cast_.push_back(pick(living_));
    if (chance(50)) cast_.emplace_back(any({"horse", "donkey", "llama", "camel", "pig", "strider", "skeleton_horse", "oak_boat", "minecart", "parrot",
                                            "wolf", "villager", "happy_ghast"}));
    if (chance(35)) // they swim, dive and fly to where they want to be
        for (int n = between(1, 3); n > 0; --n) cast_.emplace_back(any({"turtle", "frog", "axolotl", "drowned", "bee", "dolphin", "tadpole", "cod", "parrot", "allay"}));
    if (old_) std::erase(cast_, "happy_ghast");
    if (cast_.empty()) cast_.emplace_back("horse");
    focus_ = cast_.back();
    for (const auto w : base) weights_.push_back(w * std::array{0, 1, 2, 2, 6}[draw(5)]);
    weights_[idle] = std::max(weights_[idle], 4);
    weights_[join] = std::max(weights_[join], 6);
    players_ = between(1, static_cast<int>(Rig::most_players));
    prologue();
}

void Wanderer::op(std::string command) { push(player_ + " op " + std::move(command)); }
void Wanderer::rest(int most) {
    const auto n = draw(3) ? between(0, std::min(most, 3)) : between(0, most);
    if (n) push("wait " + std::to_string(n));
}

std::string Wanderer::near_spot() { return std::format("{}.5 {} {}.5", between(3, 13), ground, between(3, 13)); }

std::string Wanderer::stack(Text id, int count) { return std::format("{{id:\"minecraft:{}\",count:{}}}", id, count); }

std::string Wanderer::item() {
    const auto dyed = any({"white", "red", "blue", "lime"});
    switch (draw(9)) {
    case 0: return std::string(any({"diamond_sword", "mace", "iron_axe", "trident", "bow", "crossbow", "shield", "stick", "diamond_pickaxe", "diamond_shovel", "diamond_hoe"}));
    case 1: return std::string(any({"lead", "saddle", "shears", "brush", "flint_and_steel", "fishing_rod", "bone_meal", "honeycomb", "glass_bottle", "spyglass", "goat_horn", "clock", "map"}));
    case 2: return std::string(any({"water_bucket", "lava_bucket", "bucket", "powder_snow_bucket", "cod_bucket", "axolotl_bucket", "tadpole_bucket", "milk_bucket"}));
    case 3: return std::string(any({"ender_pearl", "snowball", "egg", "experience_bottle", "wind_charge", "fire_charge", "ender_eye", "firework_rocket", "splash_potion[potion_contents=harming]",
                                    "splash_potion[potion_contents=healing]", "lingering_potion[potion_contents=poison]", "potion[potion_contents=invisibility]", "tipped_arrow[potion_contents=slowness]"}));
    case 4: return std::string(any({"oak_boat", "oak_chest_boat", "bamboo_raft", "minecart", "chest_minecart", "hopper_minecart", "tnt_minecart", "furnace_minecart", "armor_stand", "item_frame",
                                    "glow_item_frame", "painting", "end_crystal"}));
    case 5: return std::string(any({"apple", "golden_apple", "enchanted_golden_apple", "chorus_fruit", "bread", "suspicious_stew", "honey_bottle", "ominous_bottle", "totem_of_undying", "rotten_flesh"}));
    case 6: return std::string(any({"elytra", "diamond_helmet", "turtle_helmet", "carved_pumpkin", "netherite_boots", "leather_leggings", "player_head", "wolf_armor", "diamond_horse_armor",
                                    "diamond_chestplate[enchantments={thorns:3}]", "iron_boots[enchantments={frost_walker:2}]", "iron_boots[enchantments={soul_speed:3}]"}));
    case 7: return std::string(any({"stone", "oak_planks", "tnt", "torch", "chest", "hopper", "redstone", "lever", "rail", "red_bed", "scaffolding", "sand", "beehive", "campfire", "shulker_box", "bundle",
                                    "writable_book", "oak_sign", "candle", "decorated_pot", "carved_pumpkin", "wither_skeleton_skull", "soul_sand", "iron_block"}));
    default: {
        if (draw(2)) return std::format("{}_dye", dyed);
        const auto& kind = pick(cast_);
        const auto name = old_ ? "'\"Ann\"'" : "Ann";
        if (draw(3) == 0) return std::format("name_tag[custom_name={}]", name);
        if (boat(kind) || cart(kind) || kind == "armor_stand" || kind == "end_crystal") return kind;
        if (kind == "giant" || kind == "illusioner") return "egg";
        return kind + "_spawn_egg";
    }
    }
}

std::string Wanderer::creature(Text kind) {
    std::vector<std::string> tags;
    const auto add = [&](std::string text) { tags.push_back(std::move(text)); };
    const auto owner = std::format("Owner:[I;0,1,0,{}]", 5 + draw(static_cast<std::uint64_t>(players_)));
    std::vector<std::string> gear; // 1.21.8
    const auto wear = [&](Text slot, Text id) { gear.push_back(std::format("{}:{}", slot, stack(id))); };
    const bool vehicle = boat(kind) || cart(kind);
    if (steed(kind)) {
        if (chance(75)) add("Tame:1b");
        if (chance(30)) add(owner);
        if (chance(70)) { if (old_) add("SaddleItem:" + stack("saddle")); else wear("saddle", "saddle"); }
        if (chance(30) && kind != "horse" && kind != "camel") add("ChestedHorse:1b");
        if (kind == "horse" && chance(30)) { if (old_) add("body_armor_item:" + stack("iron_horse_armor")); else wear("body", "iron_horse_armor"); }
        if (kind == "skeleton_horse" && chance(30)) add("SkeletonTrap:1b");
        if (chance(15)) add("EatingHaystack:1b");
        if (kind.ends_with("llama")) add(std::format("Strength:{}", between(1, 5)));
    } else if (kind == "pig" || kind == "strider") {
        if (chance(80)) { if (old_) add("Saddle:1b"); else wear("saddle", "saddle"); }
    } else if (kind == "happy_ghast") {
        if (chance(80)) wear("body", "red_harness");
    } else if (kind == "wolf" || kind == "cat" || kind == "parrot") {
        if (chance(80)) add(owner);
        if (chance(30)) add("Sitting:1b");
        if (kind == "wolf" && chance(30)) add("AngerTime:300");
    } else if (kind == "slime" || kind == "magma_cube") add(std::format("Size:{}", between(0, 3)));
    else if (kind == "creeper") { if (chance(30)) add("powered:1b"); if (chance(20)) add("ignited:1b"); }
    else if (kind == "enderman" && chance(50)) add("carriedBlockState:{Name:\"minecraft:grass_block\"}");
    else if (kind == "villager" || kind == "zombie_villager") {
        if (chance(60)) add(std::format("VillagerData:{{profession:\"minecraft:{}\",level:{},type:\"minecraft:plains\"}}",
                                        any({"farmer", "librarian", "cleric", "armorer", "nitwit"}), between(1, 5)));
        if (kind == "zombie_villager" && chance(40)) add("ConversionTime:60");
    } else if (kind == "sheep" && chance(40)) add("Sheared:1b");
    else if (kind == "bee") { if (chance(50)) add("HasNectar:1b"); if (chance(30)) add("AngerTime:300"); }
    else if (kind == "tnt_minecart" && chance(30)) add("fuse:40");
    else if (kind == "command_block_minecart") add("Command:\"say hi\"");
    else if (kind == "chest_minecart" || kind == "hopper_minecart") { if (chance(50)) add("Items:[{Slot:0b,id:\"minecraft:stone\",count:5}]"); }
    else if (kind == "end_crystal" && chance(30)) add("ShowBottom:0b");
    // Summon data that is not supported refuses the whole command, so leave
    // out what these kinds do not take.
    static constexpr std::array plain{"cave_spider", "creeper", "enderman", "iron_golem", "magma_cube", "silverfish", "slime", "spider", "warden", "ender_dragon"};
    static constexpr std::array handless{"blaze", "breeze", "cat", "chicken", "cod", "cow", "endermite", "ghast", "pig", "pufferfish", "salmon", "sheep",
                                         "tropical_fish", "witch", "villager", "zombie_villager"};
    static constexpr std::array dull{"chicken", "cow", "endermite", "pig", "sheep"};
    const auto among = [&](const auto& list) { return std::ranges::find(list, kind) != list.end(); };
    const bool living = !vehicle && kind != "end_crystal";
    if (living) {
        if (chance(12)) add("Health:1f");
        if (chance(8)) add("NoAI:1b");
        if (chance(20) && kind != "ender_dragon") add(old_ ? "CustomName:'\"Bo\"'" : "CustomName:\"Bo\"");
        if (chance(30)) add("PersistenceRequired:1b");
        if (chance(12) && kind != "ender_dragon") add("Fire:100s");
    }
    if (living && !among(plain)) {
        if (chance(15) && kind != "wandering_trader") add(std::format("Age:{}", chance(70) ? -between(1, 24000) : between(1, 6000)));
        if (chance(12)) add("IsBaby:1b");
        if (!among(handless)) {
            if (chance(15)) add("CanPickUpLoot:1b");
            if (chance(15)) {
                if (old_) add("HandItems:[" + stack(any({"iron_sword", "bow", "crossbow", "trident", "totem_of_undying"})) + ",{}]");
                else wear("mainhand", any({"iron_sword", "bow", "crossbow", "trident", "totem_of_undying"}));
            }
        }
    }
    if (!cart(kind) && !among(dull)) {
        if (chance(5)) add("Invulnerable:1b");
        if (chance(5) && living) add("NoGravity:1b");
        if (chance(8) && living) add("Glowing:1b");
    }
    if (chance(12)) add("Tags:[\"a\"]");
    if (!gear.empty()) {
        std::string all = "equipment:{";
        for (const auto& g : gear) all += (all.back() == '{' ? "" : ",") + g;
        add(all + "}");
    }
    std::string out;
    for (const auto& t : tags) out += (out.empty() ? "" : ",") + t;
    return out;
}
std::string Wanderer::summon(Text kind) { return std::format("summon {} {} {{{}}}", kind, near_spot(), creature(kind)); }
void Wanderer::birth_of(Text kind) {
    op(summon(kind));
    push("wait 1"); // a second birth waits for a settled world
    if (chance(15)) op(std::format("effect give @e[type={},limit=1,sort=nearest] {} {}", kind, any({"speed", "slowness", "poison", "wither", "regeneration", "invisibility", "levitation",
                                                                              "slow_falling", "infested", "oozing", "weaving", "wind_charged", "absorption"}), between(1, 30)));
    const bool vehicle = boat(kind) || cart(kind);
    if (kind == "ender_dragon" || !chance(vehicle ? 50 : 20)) return;
    const auto rider = kind == "skeleton_horse" || kind == "spider" ? "skeleton" : kind == "ravager" ? any({"pillager", "evoker", "vindicator"}) :
                       kind == "chicken" ? "zombie" : kind == "strider" ? "zombified_piglin" :
                       chance(40) ? any({"skeleton", "zombie", "villager", "chicken", "cod", "parrot", "creeper", "cow", "wolf"}) : Text(pick(living_));
    op(summon(rider));
    push("wait 1");
    op(std::format("ride @e[type={},limit=1,sort=nearest] mount @e[type={},limit=1,sort=nearest]", rider, kind));
    push("wait 1");
}
// Beside the creature in focus: most kinds walk away or lie out of reach.
void Wanderer::step_up(const Rig& rig) {
    const auto& p = *std::ranges::find(rig.puppets(), player_, &Puppet::name);
    const auto body = rig.avatar(p);
    if (!body || body->vehicle.value || body->living.dead) return;
    for (const auto& e : rig.near(body->dimension, body->position, 40)) {
        const auto name = entity_kind_name(e.kind);
        if (focus_ != "any" && !name.ends_with(focus_)) continue;
        if (std::hypot(e.position.x - body->position.x, e.position.z - body->position.z) < 6 && std::abs(e.position.y - body->position.y) < 2.5) return;
        op(std::format("tp {} @e[type={},limit=1,sort=nearest]", player_, name));
        push("wait 2");
        return;
    }
}
// Seats the player on something. False when they sit already.
bool Wanderer::mount_up(const Rig& rig) {
    const auto& p = *std::ranges::find(rig.puppets(), player_, &Puppet::name);
    const auto body = rig.avatar(p);
    if (!body || body->vehicle.value) return false;
    if (const bool ridable = steed(focus_) || boat(focus_) || focus_ == "minecart" || focus_ == "pig" || focus_ == "strider" || focus_ == "happy_ghast"; !ridable) {
        std::vector<std::string> all;
        for (const auto& kind : cast_) if (steed(kind) || boat(kind) || kind == "minecart" || kind == "pig" || kind == "strider" || kind == "happy_ghast") all.push_back(kind);
        if (!all.empty()) focus_ = pick(all);
    }
    if (chance(35)) op(std::format("ride {} mount @e[type={},limit=1,sort=nearest]", player_, focus_));
    else {
        step_up(rig);
        op(std::format("item replace entity {} weapon.mainhand with air", player_));
        push("wait 1");
        push(std::format("{} touch {} 0 0 0", player_, focus_));
    }
    push("wait 2");
    return true;
}

std::string Wanderer::hurting_block() {
    return std::string(any({"lava_cauldron", "water_cauldron[level=3]", "powder_snow_cauldron[level=3]", "fire", "soul_fire", "campfire",
        "soul_campfire", "magma_block", "lava", "cactus", "sweet_berry_bush[age=3]", "powder_snow", "wither_rose",
        "pointed_dripstone[vertical_direction=up]", "cobweb", "water"}));
}

std::string Wanderer::device(int x, int z) {
    const int y = ground;
    const auto at = std::format("{} {} {}", x, y, z);
    const auto items = "{Items:[{Slot:0b,id:\"minecraft:arrow\",count:9},{Slot:1b,id:\"minecraft:oak_boat\",count:1},{Slot:2b,id:\"minecraft:water_bucket\",count:1}]}";
    switch (draw(30)) {
    case 0: return std::format("fill {} {} {} {} {} {} water", x, y - 1, z, x + 3, y - 1, z + 3);
    case 1: return std::format("fill {} {} {} {} {} {} lava", x, y - 1, z, x + 1, y - 1, z + 1);
    case 2: return std::format("fill {} {} {} {} {} {} nether_portal[axis=x]", x, y, z, x + 1, y + 2, z);
    case 3: return std::format("fill {} {} {} {} {} {} {}", x, y, z, x + 5, y, z, any({"rail[shape=east_west]", "powered_rail[shape=east_west,powered=true]", "activator_rail[shape=east_west,powered=true]", "detector_rail[shape=east_west]"}));
    case 4: return std::format("setblock {} end_portal", at);
    case 5: return std::format("setblock {} {}{}", at, any({"dispenser[facing=up]", "dropper[facing=east]", "dispenser[facing=west]", "crafter"}), items);
    case 6: return std::format("setblock {} hopper{}", at, items);
    case 7: return std::format("setblock {} {}{}", at, any({"chest", "trapped_chest", "barrel", "white_shulker_box", "chest[type=left]"}), items);
    case 8: return std::format("setblock {} {}", at, any({"crafting_table", "anvil", "enchanting_table", "grindstone", "loom", "stonecutter", "cartography_table", "smithing_table", "beacon", "ender_chest"}));
    case 9: return std::format("setblock {} {}{{Items:[{{Slot:0b,id:\"minecraft:beef\",count:5}},{{Slot:1b,id:\"minecraft:coal\",count:5}}]}}", at, any({"furnace", "smoker"}));
    case 10: return std::format("setblock {} {}", at, any({"redstone_block", "lever[face=floor]", "redstone_torch", "observer", "target", "stone_pressure_plate", "sculk_sensor", "daylight_detector", "note_block", "bell"}));
    case 11: return std::format("setblock {} {}", at, any({"beehive[honey_level=5]", "bee_nest", "campfire", "soul_campfire", "fire", "cactus", "sweet_berry_bush[age=3]", "powder_snow", "cobweb", "magma_block", "honey_block", "slime_block"}));
    case 12: return std::format("setblock {} {}", at, any({"red_bed[part=foot]", "respawn_anchor[charges=2]", "cake", "composter[level=7]", "lectern", "jukebox", "cauldron", "water_cauldron[level=3]", "decorated_pot", "flower_pot", "chiseled_bookshelf[facing=north]"}));
    case 13: return std::format("setblock {} spawner{{SpawnData:{{entity:{{id:\"minecraft:{}\"}}}},Delay:20}}", at, pick(living_));
    case 14: return std::format("setblock {} {}", at, any({"tnt", "sculk_shrieker[can_summon=true]", "sculk_catalyst", "creaking_heart", "conduit", "trial_spawner", "vault", "turtle_egg", "sniffer_egg", "frogspawn", "dragon_egg", "suspicious_sand"}));
    case 15: return std::format("setblock {} repeating_command_block{{auto:1b,Command:\"{}\"}}", at, any({"effect give @e speed 1", "tp @e[type=!player,limit=1] ~ ~1 ~", "damage @e[limit=1,sort=random] 1", "data merge entity @e[limit=1,sort=random,type=!player] {Fire:20s}"}));
    case 16: return std::format("fill {} {} {} {} {} {} oak_fence", x, y, z, x, y, z + 2);
    case 17: return std::format("setblock {} piston[facing=up]", at);
    case 18: return std::format("fill {} {} {} {} {} {} sticky_piston[facing=east]", x, y, z, x, y, z + 1);
    case 19: return std::format("setblock {} brewing_stand", at);
    case 20: return std::format("fill {} {} {} {} {} {} ice", x, y - 1, z, x + 4, y - 1, z + 1);
    case 21: return std::format("setblock {} oak_sign", at);
    case 22: return std::format("fill {} {} {} {} {} {} farmland[moisture=7]", x, y - 1, z, x + 2, y - 1, z + 2);
    case 23: return std::format("fill {} {} {} {} {} {} hay_block", x, y, z, x + 1, y, z);
    case 24: return std::format("fill {} {} {} {} {} {} air", x, y - 4, z, x + 1, y - 1, z + 1);
    case 25: return std::format("fill {} {} {} {} {} {} bubble_column", x, y - 1, z, x + 1, y + 2, z);
    case 26: return std::format("setblock {} {}", at, hurting_block());
    default: return std::format("setblock {} {}", at, any({"stone", "oak_door[half=lower]", "oak_trapdoor", "ladder", "scaffolding", "oak_fence_gate", "soul_sand", "obsidian", "iron_bars", "oak_stairs"}));
    }
}

void Wanderer::prologue() {
    static constexpr std::array all{"Alice", "Bob", "Cleo"};
    for (int i = 0; i < players_; ++i) push(std::string(all[static_cast<std::size_t>(i)]) + " join");
    push("wait 2");
    if (chance(60)) op("gamerule doMobSpawning false");
    if (chance(50)) op("gamerule keepInventory true");
    if (chance(25)) op("gamerule doImmediateRespawn true");
    if (chance(30)) op(std::format("time set {}", any({"midnight", "noon", "13000", "23000"})));
    if (chance(20)) op(std::format("weather {}", any({"rain", "thunder"})));
    if (chance(30)) op("gamerule randomTickSpeed 100");
    if (chance(30)) op(std::format("difficulty {}", any({"easy", "hard"})));
    if (chance(25)) { // a deep basin with a way in
        op("fill 2 -60 2 8 -56 8 glass hollow");
        op("fill 3 -59 3 7 -56 7 water");
        if (chance(60)) op("fill 9 -60 4 10 -57 5 oak_stairs[facing=west]");
        if (chance(50)) op("fill 5 -59 4 5 -58 7 stone");
    }
    if (chance(25)) { // walls with a gate and a step
        op("fill 9 -60 1 9 -60 13 oak_fence");
        op(std::format("setblock 9 -60 {} oak_fence_gate[facing=east,open=true]", between(2, 12)));
        op("fill 11 -60 1 11 -59 13 stone");
        op(std::format("fill 11 -59 {0} 11 -59 {0} air", between(2, 12)));
        if (chance(50)) op(std::format("setblock 10 -60 {} {}", between(2, 12), any({"cactus", "powder_snow", "honey_block", "lava", "white_carpet", "oak_slab"})));
    }
    for (int n = between(0, 5); n > 0; --n) {
        const int x = between(1, 13), z = between(1, 13);
        op(device(x, z));
        devices_.push_back(std::format("{} {} {}", x, ground, z));
        if (chance(50)) push("wait 1");
    }
    for (const auto& kind : cast_) for (int n = between(1, 2); n > 0; --n) birth_of(kind);
    push("wait 1");
    for (int i = 0; i < players_; ++i)
        if (chance(60)) op(std::format("item replace entity {} hotbar.0 with {}", all[static_cast<std::size_t>(i)], any({"diamond_sword", "stick", "lead", "mace", "iron_axe"})));
}

std::string Wanderer::who(const Rig& rig) {
    std::vector<std::string> online;
    for (const auto& p : rig.puppets()) if (p.online) online.push_back(p.name);
    return online.empty() ? "" : pick(online);
}

void Wanderer::refocus(const Rig& rig) {
    if (!chance(25)) return;
    const auto& p = *std::ranges::find(rig.puppets(), player_, &Puppet::name);
    const auto body = rig.avatar(p);
    if (!body) return;
    const auto all = rig.near(body->dimension, body->position, 16);
    if (all.empty()) return;
    auto name = std::string(entity_kind_name(all[draw(std::min<std::size_t>(all.size(), 12))].kind));
    if (name.starts_with("minecraft:")) name.erase(0, 10);
    if (name != "player") focus_ = std::move(name);
}

std::string Wanderer::selector() {
    if (chance(15)) return player_;
    if (chance(15)) return "@e[type=!player,limit=1,sort=random]";
    if (chance(10)) return "@e[type=!player]";
    return std::format("@e[type={},limit=1,sort=nearest]", focus_ == "any" ? "pig" : focus_);
}

void Wanderer::menu(const Rig& rig, const std::string& name) {
    const auto& p = *std::ranges::find(rig.puppets(), name, &Puppet::name);
    const int slots = p.window && p.slots ? p.slots : 46;
    const auto slot = [&] { return chance(50) ? static_cast<int>(draw(std::min<std::uint64_t>(static_cast<std::uint64_t>(slots), 12))) : static_cast<int>(draw(static_cast<std::uint64_t>(slots))); };
    switch (draw(12)) {
    case 0: case 1: case 2: push(std::format("{} click {} {} 0", name, slot(), draw(2))); break;
    case 3: case 4: push(std::format("{} click {} {} 1", name, slot(), draw(2))); break;
    case 5: push(std::format("{} click {} {} 2", name, slot(), chance(15) ? 40 : between(0, 8))); break;
    case 6: push(std::format("{} click {} {} 4", name, slot(), draw(2))); break;
    case 7: push(std::format("{} click {} 0 6", name, slot())); break;
    case 8: { // a drag
        const int button = between(0, 1) * 4;
        push(std::format("{} click -999 {} 5", name, button));
        for (int n = between(1, 5); n > 0; --n) push(std::format("{} click {} {} 5", name, slot(), button + 1));
        if (chance(80)) push(std::format("{} click -999 {} 5", name, button + 2));
        break;
    }
    case 9: push(std::format("{} click -999 {} 0", name, draw(2))); break;
    case 10: push(std::format("{} {}", name, chance(40) ? std::format("button {}", draw(12)) : chance(50) ? std::format("trade {}", draw(4)) : "rename Zed")); break;
    default: push(std::format("{} {}", name, chance(40) ? std::format("recipe {} {}", draw(1200), draw(2)) : chance(50) ? std::format("crafter {} {}", draw(9), draw(2)) : std::format("bundle {} {}", slot(), between(-1, 3)))); break;
    }
}

void Wanderer::choose(const Rig& rig) {
    int sum = 0;
    for (const auto w : weights_) sum += w;
    int at = static_cast<int>(draw(static_cast<std::uint64_t>(sum)));
    int deed = 0;
    while ((at -= weights_[static_cast<std::size_t>(deed)]) >= 0) ++deed;
    const auto name = who(rig);
    const auto absent = [&]() -> std::string {
        std::vector<std::string> away;
        for (int i = 0; i < players_; ++i) if (!rig.puppets()[static_cast<std::size_t>(i)].online) away.push_back(rig.puppets()[static_cast<std::size_t>(i)].name);
        return away.empty() ? "" : pick(away);
    };
    if (name.empty() && deed != reopen && deed != idle && deed != freeze) deed = join;
    if (deed != join && !name.empty()) player_ = name;
    const auto& me = *std::ranges::find(rig.puppets(), player_, &Puppet::name);
    const auto body = me.online ? rig.avatar(me) : std::nullopt;
    if (body && body->living.dead && chance(50)) {
        push(player_ + " respawn");
        push("wait 1");
        return;
    }
    if (body) refocus(rig);
    const auto here = body ? block_of(body->position) : BlockPos{8, ground, 8};
    const auto around = [&] { return std::format("{} {} {}", here.x + between(-3, 3), here.y + between(-1, 1), here.z + between(-3, 3)); };
    const auto cell = [&] { return !devices_.empty() && chance(65) ? pick(devices_) : around(); };
    const auto held = [&](Text id) {
        op(std::format("item replace entity {} weapon.{} with {}", player_, chance(85) ? "mainhand" : "offhand", id));
        if (chance(85)) push("wait 1"); // the client learns of it first
    };
    const auto view = [&] { return std::format("{} {}", between(-180, 180), between(-60, 90)); };
    switch (deed) {
    case hit:
        step_up(rig);
        push(std::format("{} hit {} {}", player_, focus_, draw(4) ? 0 : draw(3)));
        rest(12);
        break;
    case quarrel: // somebody hits, somebody leaves or comes soon after
        if (chance(60)) (void)mount_up(rig);
        else step_up(rig);
        if (const auto other = who(rig); chance(70)) player_ = other;
        push(std::format("{} hit {} 0", player_, focus_));
        rest(6);
        if (chance(50)) push(std::format("{} touch {} 0 0 0", who(rig), focus_));
        rest(3);
        push(std::format("{} leave", who(rig)));
        rest(20);
        if (const auto back = absent(); !back.empty()) push(back + " join");
        rest(4);
        break;
    case alone: { // comes back when nobody kept the chunks, and something happens at once
        if (chance(60)) (void)mount_up(rig);
        const bool frozen = chance(20);
        for (const auto& p : rig.puppets()) if (p.online) push(p.name + " leave");
        if (frozen) push("freeze");
        push(std::format("wait {}", chance(70) ? between(1, 4) : between(30, 70)));
        if (chance(10)) push(std::string(any({"crash", "restart"})));
        push(player_ + " join");
        push(std::format("wait {}", between(1, 3)));
        switch (draw(8)) {
        case 0: op(std::format("execute in minecraft:the_{} run tp {} {}", any({"nether", "end"}), player_, any({"10 60 0", "100 60 0"}))); break;
        case 1: op("kill " + selector()); break;
        case 2: op(std::format("tp {} 300 -60 300", player_)); break;
        case 3: push(player_ + " steer 32"); break;
        case 4: op(std::format("gamemode {} {}", any({"spectator", "creative", "survival"}), player_)); break;
        case 5: op(std::format("ride {} dismount", player_)); break;
        case 6: push(std::format("{} hit {} 0", player_, focus_)); break;
        default: op(std::format("tp @e[type=!player,limit=3] {}", player_)); break;
        }
        rest(3);
        if (chance(50)) {
            push(player_ + " leave");
            rest(5);
            push(player_ + " join");
        }
        if (frozen) push("thaw");
        rest(4);
        break;
    }
    case touch:
        step_up(rig);
        if (chance(35)) held("air");
        push(std::format("{} touch {} {} {} {}", player_, focus_, draw(4) ? 0 : draw(3), chance(85) ? 0 : 1, chance(20) ? 1 : 0));
        rest(4);
        break;
    case treat: {
        const auto food = treats(focus_);
        step_up(rig);
        held(chance(80) ? food[draw(food.size())] : Text(item()));
        push(std::format("{} touch {} {} 0 {}", player_, focus_, draw(2), chance(15) ? 1 : 0));
        rest(6);
        break;
    }
    case steer:
        if (mount_up(rig) && chance(40)) break;
        push(std::format("{} steer {}", player_, draw(4) ? 1 + 16 * draw(2) + draw(16) : draw(64)));
        if (chance(30)) push(std::format("{} leap {}", player_, between(1, 100)));
        rest(10);
        break;
    case alight:
        if (chance(70)) (void)mount_up(rig);
        push(player_ + " steer 32");
        rest(3);
        push(player_ + " steer 0");
        rest(3);
        break;
    case drive:
        (void)mount_up(rig);
        for (int n = between(1, 6); n > 0; --n) {
            if (chance(30)) push(std::format("{} paddle {} {}", player_, draw(2), draw(2)));
            push(std::format("{} drive {} {} {} {}", player_, between(-4, 4) / 10., chance(80) ? 0. : between(-3, 3) / 10., between(-4, 4) / 10., between(-180, 180)));
            push("wait 1");
        }
        break;
    case leave:
        push(player_ + " leave");
        rest(20);
        break;
    case join:
        if (const auto back = absent(); !back.empty()) push(back + " join");
        rest(4);
        break;
    case away_and_back:
        push(player_ + " leave");
        rest(8);
        push(player_ + " join");
        rest(4);
        break;
    case use:
        if (chance(60)) held(item());
        push(std::format("{} use {} {}", player_, chance(85) ? 0 : 1, view()));
        rest(chance(20) ? 40 : 5);
        if (chance(40)) push(player_ + " release");
        break;
    case use_on:
        if (chance(60)) held(item());
        push(std::format("{} useon {} {} {}", player_, cell(), chance(60) ? 1 : between(0, 5), chance(90) ? 0 : 1));
        rest(4);
        break;
    case open_menu:
        if (chance(35)) {
            if (body && body->vehicle.value && chance(60)) push(player_ + " stable");
            else push(std::format("{} touch {} 0 0 1", player_, focus_));
        } else {
            if (body && body->vehicle.value) {
                push(player_ + " steer 32");
                push("wait 2");
                push(player_ + " steer 0");
            }
            held("air");
            auto spot = cell();
            if (chance(60)) {
                spot = std::format("{} {} {}", here.x + between(1, 2), here.y, here.z + between(-1, 2));
                op(std::format("setblock {} {}", spot, any({"chest", "crafting_table", "furnace", "anvil", "enchanting_table", "loom", "smithing_table", "brewing_stand", "hopper", "crafter", "grindstone",
                                                            "cartography_table", "stonecutter", "beacon", "ender_chest", "barrel", "shulker_box", "dispenser", "lectern", "chest{Items:[{Slot:0b,id:\"minecraft:oak_boat\",count:1},{Slot:3b,id:\"minecraft:stone\",count:64}]}"})));
                for (int n = between(0, 3); n > 0; --n)
                    op(std::format("item replace entity {} container.{} with {}{}", player_, between(0, 35), item(), chance(30) ? " 3" : ""));
                push("wait 1");
            }
            push(std::format("{} useon {} 1 0", player_, spot));
        }
        push("wait 1");
        for (int n = between(1, 5); n > 0; --n) menu(rig, player_);
        rest(3);
        break;
    case click:
        for (int n = between(1, 3); n > 0; --n) menu(rig, player_);
        rest(2);
        break;
    case close_menu: push(player_ + " close"); break;
    case drop:
        push(std::format("{} {}", player_, chance(70) ? std::format("drop {}", draw(2)) : "swap"));
        rest(3);
        break;
    case dig: {
        const auto at_cell = cell();
        if (chance(15)) op(std::format("gamemode creative {}", player_));
        if (chance(40)) held(any({"diamond_pickaxe", "diamond_shovel", "iron_axe", "shears", "netherite_pickaxe[enchantments={silk_touch:1}]", "diamond_pickaxe[enchantments={fortune:3}]"}));
        push(std::format("{} dig {}", player_, at_cell));
        if (chance(60)) push(std::format("wait {}", between(15, 60)));
        else rest(30);
        push(std::format("{} dug {}", player_, at_cell));
        break;
    }
    case birth:
        focus_ = chance(75) ? pick(cast_) : pick(living_);
        birth_of(focus_);
        rest(3);
        break;
    case travel: {
        // Known defects that would end too many runs (cases/teleport-asleep.soak, fast-glide.soak).
        if (body && body->sleeping_at && chance(95)) {
            push(player_ + " wake");
            push("wait 1");
        }
        if (body && body->vehicle.value && chance(95)) {
            push(player_ + " steer 32");
            push("wait 2");
            push(player_ + " steer 0");
        }
        if (body && body->glide && chance(95)) {
            op("effect give " + player_ + " levitation 1");
            push("wait 2");
        }
        const auto actor = chance(50) ? player_ : selector();
        switch (draw(9)) {
        case 0: op(std::format("tp {} {}", actor, near_spot())); break;
        case 1: op(std::format("tp {} {} {} {}", actor, between(-40, 60), ground + between(0, 30), between(-40, 60))); break;
        case 2: op(std::format("execute in minecraft:the_nether run tp {} 8 {} 8", actor, chance(50) ? 64 : 130)); break;
        case 3: op(std::format("execute in minecraft:the_end run tp {} 100 60 0", actor)); break;
        case 4: op(std::format("execute in minecraft:overworld run tp {} {}", actor, near_spot())); break;
        case 5: op(std::format("tp {} {}", actor, selector())); break;
        case 6: op(std::format("spreadplayers 8 8 1 {} false {}", between(6, 40), actor)); break;
        case 7: op(std::format("tp {} {} {} {}", actor, chance(50) ? 400 : 8, chance(50) ? ground : -200, chance(50) ? 400 : 8)); break;
        default: op(std::format("rotate {} {}", actor, view())); break;
        }
        rest(12);
        break;
    }
    case wound: {
        const auto victim = selector();
        if (chance(35)) { // by what stands in its place
            if (chance(15)) op(std::format("execute at {} run summon lightning_bolt ~ ~ ~", victim));
            else op(std::format("execute at {} run setblock ~ ~{} ~ {}", victim, chance(85) ? "" : "-1", hurting_block()));
        } else if (chance(35)) op("kill " + victim);
        else if (chance(70)) op(std::format("damage {} {} {}", victim, any({"0.5", "1", "4", "30"}), any({"minecraft:magic", "minecraft:explosion", "minecraft:on_fire", "minecraft:fall", "minecraft:cactus", "minecraft:freeze", "minecraft:drown",
            "minecraft:in_fire", "minecraft:lava", "minecraft:hot_floor", "minecraft:campfire", "minecraft:lightning_bolt", "minecraft:wither", "minecraft:starve", "minecraft:dry_out", "minecraft:in_wall", "minecraft:sweet_berry_bush", "minecraft:sonic_boom", "minecraft:stalagmite"})));
        else op(std::format("damage {} {} {} by {}", victim, any({"0.5", "1", "4", "30"}), any({"minecraft:player_attack", "minecraft:mob_attack", "minecraft:arrow", "minecraft:thorns", "minecraft:explosion", "minecraft:trident", "minecraft:indirect_magic", "minecraft:mob_projectile"}),
                            chance(60) ? player_ : selector()));
        rest(4);
        break;
    }
    case seat: {
        const auto rider = chance(40) ? player_ : selector();
        if (chance(70)) op(std::format("ride {} mount {}", rider, selector()));
        else op(std::format("ride {} dismount", rider));
        rest(3);
        break;
    }
    case effect:
        if (chance(15)) op("effect clear " + selector());
        else op(std::format("effect give {} {} {} {}", selector(), any({"speed", "levitation", "invisibility", "poison", "wither", "regeneration", "slow_falling", "resistance", "instant_health", "instant_damage", "absorption",
            "health_boost", "nausea", "jump_boost", "water_breathing", "bad_omen", "raid_omen", "trial_omen", "wind_charged", "weaving", "oozing", "infested", "hunger", "dolphins_grace"}), between(1, 30), between(0, 3)));
        rest(3);
        break;
    case mode: op(std::format("gamemode {} {}", any({"survival", "survival", "creative", "adventure", "spectator"}), player_)); rest(3); break;
    case rules:
        switch (draw(6)) {
        case 0: op(std::format("time {} {}", any({"set", "add"}), any({"0", "6000", "13000", "18000"}))); break;
        case 1: op(std::format("weather {} {}", any({"clear", "rain", "thunder"}), between(1, 600))); break;
        case 2: op(std::format("difficulty {}", any({"peaceful", "easy", "normal", "hard"}))); break;
        case 3: op(std::format("gamerule {} {}", any({"doMobLoot", "mobGriefing", "doEntityDrops", "keepInventory", "doTileDrops", "fallDamage", "forgiveDeadPlayers", "universalAnger", "doInsomnia", "doMobSpawning", "doTraderSpawning"}), any({"true", "false"}))); break;
        case 4: op(std::format("gamerule {} {}", any({"maxEntityCramming", "randomTickSpeed", "playersSleepingPercentage", "spawnRadius", "playersNetherPortalCreativeDelay"}), between(0, 100))); break;
        default: op(std::format("worldborder set {} {}", between(10, 200), between(0, 10))); if (chance(70)) op("worldborder set 59999968"); break;
        }
        rest(3);
        break;
    case build: {
        const int x = std::clamp(here.x + between(-4, 4), -20, 30), z = std::clamp(here.z + between(-4, 4), -20, 30);
        op(device(x, z));
        devices_.push_back(std::format("{} {} {}", x, ground, z));
        rest(3);
        break;
    }
    case die:
        op("kill " + player_);
        rest(8);
        push(player_ + " respawn");
        rest(4);
        break;
    case sleep: {
        const auto spot = std::format("{} {} {}", here.x + 1, here.y, here.z);
        if (body && body->vehicle.value && chance(95)) { // another (cases/sleep-from-*.soak)
            push(player_ + " steer 32");
            push("wait 2");
            push(player_ + " steer 0");
        }
        op("time set midnight");
        op(std::format("setblock {} {} {} red_bed[part=head,facing=east]", here.x + 2, here.y, here.z));
        op(std::format("setblock {} red_bed[part=foot,facing=east]", spot));
        push("wait 1");
        push(std::format("{} useon {} 1 0", player_, spot));
        rest(110);
        if (chance(50)) push(player_ + " wake");
        break;
    }
    case walk:
        if (chance(20)) push(std::format("{} {} {}", player_, any({"sneak", "sprint"}), draw(2)));
        if (chance(30)) push(player_ + " jump");
        for (int n = between(1, 5); n > 0; --n) {
            push(std::format("{} move {} {} {}", player_, between(-9, 9) / 10., chance(90) ? 0. : between(-10, 25) / 10., between(-9, 9) / 10.));
            push("wait 1");
        }
        break;
    case reopen: push(std::string(any({"crash", "crash", "restart", "save"}))); rest(3); break;
    case freeze:
        push("freeze");
        for (int n = between(1, 5); n > 0; --n) {
            switch (draw(5)) {
            case 0: push(std::format("{} hit {} 0", player_, focus_)); break;
            case 1: push(std::format("{} touch {} 0 0 0", player_, focus_)); break;
            case 2: push(std::format("{} use 0 {}", player_, view())); break;
            case 3: push(std::format("step {}", between(1, 5))); break;
            default: push(std::format("{} move 0.3 0 0.2", player_)); break;
            }
            rest(4);
        }
        if (chance(20)) push(std::string(any({"crash", "restart"})));
        push("thaw");
        break;
    case hand:
        if (chance(30)) op(std::format("item replace entity {} {} with {}", player_, any({"armor.chest", "armor.feet", "armor.head", "weapon.offhand", "inventory.3", "container.10"}), item()));
        else held(item());
        if (chance(30)) push(std::format("{} hold {}", player_, draw(9)));
        break;
    case edit: {
        const auto subject = selector();
        switch (draw(12)) {
        case 0: op(std::format("data merge entity {} {{{}}}", subject, creature(focus_))); break;
        case 1: op(std::format("tag {} add b", subject)); break;
        case 2: {
            const auto spot = std::format("{} {} {}", here.x + 1, here.y, here.z + 1);
            switch (draw(5)) {
            case 0: // writes on a new sign
                held("oak_sign");
                push(std::format("{} useon {} {} {} 1 0", player_, here.x + 1, here.y - 1, here.z + 1));
                push("wait 1");
                push(std::format("{} sign {} hello", player_, spot));
                break;
            case 1:
                op(std::format("item replace entity {} hotbar.2 with writable_book", player_));
                push("wait 1");
                push(player_ + " hold 2");
                push(player_ + (chance(50) ? " book 2" : " book 2 Title"));
                break;
            case 2: push(std::format("{} pick {}", player_, focus_)); break;
            case 3:
                op(std::format("gamemode spectator {}", player_));
                push("wait 1");
                push(std::format("{} watch {}", player_, focus_));
                push("wait 3");
                break;
            default:
                op(std::format("gamemode creative {}", player_));
                push("wait 1");
                push(player_ + " fly 1");
                push(std::format("{} move 0.4 {} 0.2", player_, between(1, 30) / 10.));
                push("wait 5");
                break;
            }
            break;
        }
        case 3: op(std::format("enchant {} {}", player_, any({"sharpness", "sweeping_edge 3", "loyalty 3", "riptide 3", "channeling", "unbreaking 3", "mending", "multishot"}))); break;
        case 4: op(std::format("xp add {} {} {}", player_, between(-5, 40), any({"levels", "points"}))); break;
        case 5: op(std::format("item replace entity {} {} with {}", subject, any({"weapon.mainhand", "armor.head", "armor.body", "saddle", "horse.chest", "horse.0", "container.0"}), item())); break;
        case 6: op(std::format("clone {} {} {} {} {} {} {} {} {}", here.x - 2, here.y - 1, here.z - 2, here.x + 2, here.y + 1, here.z + 2, here.x + 4, here.y, here.z - 2)); break;
        case 7: op(std::format("fill {} {} {} {} {} {} air destroy", here.x - 1, here.y, here.z - 1, here.x + 1, here.y + 1, here.z + 1)); break;
        case 8: op(std::format("clear {}", player_)); break;
        case 9: op(std::format("spawnpoint {}", player_)); break;
        case 10: op(std::format("forceload {} {} {}", any({"add", "remove"}), between(-40, 40), between(-40, 40))); break;
        default: op(std::format("loot give {} loot minecraft:chests/{}", player_, any({"simple_dungeon", "end_city_treasure", "village/village_plains_house"}))); break;
        }
        rest(3);
        break;
    }
    case glide:
        op(std::format("item replace entity {} armor.chest with elytra", player_));
        op(std::format("tp {} {} {} {}", player_, here.x, here.y + between(15, 40), here.z));
        push("wait 2");
        push(player_ + " move 0.2 -0.3 0.1");
        push(player_ + " glide");
        push("wait 1");
        for (int n = between(1, 10); n > 0; --n) {
            push(std::format("{} move {} -0.4 0.3", player_, between(-8, 8) / 10.));
            push("wait 1");
        }
        if (chance(50)) { held("firework_rocket"); push(player_ + " use 0 0 0"); }
        break;
    case shoot:
        op(std::format("item replace entity {} weapon.mainhand with {}", player_, any({"bow", "bow[enchantments={infinity:1,flame:1,punch:2}]", "crossbow", "crossbow[enchantments={multishot:1}]", "trident", "trident[enchantments={loyalty:3}]"})));
        op(std::format("item replace entity {} inventory.5 with {} 16", player_, any({"arrow", "spectral_arrow", "tipped_arrow[potion_contents=poison]"})));
        push(std::format("{} look {}", player_, view()));
        push(std::format("{} use 0 {}", player_, view()));
        push(std::format("wait {}", between(5, 30)));
        push(player_ + " release");
        if (chance(50)) { push("wait 1"); push(std::format("{} use 0 {}", player_, view())); }
        rest(10);
        break;
    case fish:
        op(std::format("item replace entity {} weapon.mainhand with fishing_rod", player_));
        push(std::format("{} use 0 {} {}", player_, between(-180, 180), between(0, 50)));
        rest(30);
        push(std::format("{} use 0 0 0", player_));
        break;
    case rope:
        step_up(rig);
        held("lead");
        push(std::format("{} touch {} {} 0 0", player_, focus_, draw(2)));
        rest(5);
        if (chance(50)) {
            const auto post = around();
            op(std::format("setblock {} oak_fence", post));
            push("wait 1");
            push(std::format("{} useon {} 1 0", player_, post));
        } else if (chance(50)) push(std::format("{} touch any {} 0 0", player_, draw(4)));
        rest(5);
        break;
    case shoulder:
        op(std::format("summon parrot {} {} {} {{Owner:[I;0,1,0,{}]}}", here.x, here.y, here.z, me.key.lo));
        if (chance(60)) { rest(3); push(std::format("{} hit parrot 0", player_)); }
        push(std::format("wait {}", between(5, 110)));
        push(player_ + " jump");
        rest(5);
        break;
    default: push(std::format("wait {}", chance(80) ? between(1, 20) : between(20, 160))); break;
    }
}

std::optional<Failure> Wanderer::run(std::uint64_t ticks, Tally& tally) {
    std::unique_ptr<Rig> rig;
    try {
        rig = std::make_unique<Rig>(script, tally);
        const auto start = tally.ticks;
        int same = 0;
        while (tally.ticks - start < ticks) {
            if (next_.empty()) choose(*rig);
            if (next_.empty()) continue;
            auto line = std::move(next_.front());
            next_.pop_front();
            // A world that nobody lets advance has to end as well.
            same = line.starts_with("wait") ? 0 : same + 1;
            if (same > 40) { line = "wait 1"; same = 0; }
            script.lines.push_back(line);
            rig->run(line);
        }
        script.lines.emplace_back("wait 1");
        rig->run(script.lines.back());
        rig->finish();
    } catch (Failure& failure) {
        failure.line = rig ? rig->line() : 0;
        failure.tick = rig ? rig->time() : 0;
        return failure;
    }
    return rig->mismatch();
}

} // namespace circuit::test::soak
