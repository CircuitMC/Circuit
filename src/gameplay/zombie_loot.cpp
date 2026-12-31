// SPDX-License-Identifier: AGPL-3.0-only
#include "catalyst.hpp"
#include "root_boat.hpp"
#include "zombie_loot.hpp"
#include "patrol_captain.hpp"
#include "wither_rose.hpp"
#include "internal.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <string>
#include <algorithm>
#include <stdexcept>
#include <limits>

namespace circuit::gameplay::detail {
namespace {
struct Pool {
    std::string table;
    SequenceIdHash hash;
};
const std::array<Pool, creature_pool_count> pools{{
    {zombie_table, zombie_hash}, {drowned_table, drowned_hash},
    {"minecraft:entities/skeleton", skeleton_hash},
    {"minecraft:entities/stray", stray_hash},
    {"minecraft:entities/bogged", bogged_hash},
    {"minecraft:entities/zombified_piglin", piglin_hash},
    {"minecraft:entities/cod", fish_hashes[0]},
    {"minecraft:entities/salmon", fish_hashes[1]},
    {"minecraft:entities/tropical_fish", fish_hashes[2]},
    {"minecraft:entities/pufferfish", fish_hashes[3]},
    {"minecraft:entities/creeper", creeper_hash},
    {"minecraft:entities/spider", spider_hash},
    {"minecraft:entities/cave_spider", cave_spider_hash},
    {"minecraft:entities/iron_golem", iron_golem_hash},
    {}, // A silverfish has experience only. No table is materialized.
    {"minecraft:entities/slime", slime_hash},
    {"minecraft:entities/magma_cube", magma_cube_hash},
    {"minecraft:entities/husk", husk_hash},
    {"minecraft:entities/wither_skeleton", wither_skeleton_hash},
    {"minecraft:entities/enderman", enderman_hash},
    {"minecraft:entities/warden", warden_hash},
    {"minecraft:entities/blaze", blaze_hash},
    {"minecraft:entities/ghast", ghast_hash},
    {"minecraft:entities/witch", witch_hash},
    {"minecraft:entities/cat", cat_hash},
    {"minecraft:entities/breeze", breeze_hash},
    {"minecraft:entities/zombie_villager", infected_hash},
    {"minecraft:entities/horse", equipment_hashes[0]},
    {"minecraft:entities/armor_stand", equipment_hashes[1]},
    {"minecraft:entities/camel", equipment_hashes[2]},
    {"minecraft:entities/allay", equipment_hashes[3]},
    {"minecraft:entities/hoglin", equipment_hashes[4]},
    {"minecraft:entities/piglin", equipment_hashes[5]},
    {"minecraft:entities/piglin_brute", equipment_hashes[6]},
    {"minecraft:entities/zoglin", equipment_hashes[7]},
    {"minecraft:entities/strider", equipment_hashes[8]},
    {"minecraft:entities/donkey", equipment_hashes[9]},
    {"minecraft:entities/mule", equipment_hashes[10]},
    {"minecraft:entities/skeleton_horse", equipment_hashes[11]},
    {"minecraft:entities/zombie_horse", equipment_hashes[12]},
    {"minecraft:entities/llama", equipment_hashes[13]},
    {"minecraft:entities/trader_llama", equipment_hashes[14]},
    {"minecraft:entities/happy_ghast", equipment_hashes[15]},
    {"minecraft:entities/pillager", equipment_hashes[16]},
    {"minecraft:entities/vindicator", equipment_hashes[17]},
    {"minecraft:entities/evoker", equipment_hashes[18]},
    {"minecraft:entities/ravager", equipment_hashes[19]},
    {"minecraft:entities/vex", equipment_hashes[20]},
    {"minecraft:entities/illusioner", equipment_hashes[21]},
    {"minecraft:entities/wither", equipment_hashes[22]},
    {"minecraft:entities/snow_golem", equipment_hashes[23]},
    {"minecraft:entities/shulker", equipment_hashes[24]},
    {"minecraft:entities/guardian", equipment_hashes[25]},
    {"minecraft:entities/elder_guardian", equipment_hashes[26]},
    {"minecraft:entities/phantom", equipment_hashes[27]},
    {"minecraft:entities/bat", equipment_hashes[28]},
    {"minecraft:entities/parrot", equipment_hashes[29]},
    {"minecraft:entities/wolf", equipment_hashes[30]},
    {"minecraft:entities/ocelot", equipment_hashes[31]},
    {"minecraft:entities/turtle", equipment_hashes[32]},
    {"minecraft:entities/squid", equipment_hashes[33]},
    {"minecraft:entities/glow_squid", equipment_hashes[34]},
    {"minecraft:entities/dolphin", equipment_hashes[35]},
    {"minecraft:entities/axolotl", equipment_hashes[36]},
    {"minecraft:entities/frog", equipment_hashes[37]},
    {"minecraft:entities/tadpole", equipment_hashes[38]},
    {"minecraft:entities/bee", equipment_hashes[39]},
    {"minecraft:entities/armadillo", equipment_hashes[40]},
    {"minecraft:entities/goat", equipment_hashes[41]},
    {"minecraft:entities/panda", equipment_hashes[42]},
    {"minecraft:entities/fox", equipment_hashes[43]},
    {"minecraft:entities/rabbit", equipment_hashes[44]},
    {"minecraft:entities/polar_bear", equipment_hashes[45]},
    {"minecraft:entities/mooshroom", equipment_hashes[46]},
    {"minecraft:entities/sniffer", equipment_hashes[47]},
    {"minecraft:entities/wandering_trader", equipment_hashes[48]},
    {"minecraft:entities/giant", equipment_hashes[49]},
    {"minecraft:entities/creaking", equipment_hashes[50]},
}};
}

unsigned CreatureDrops::reserve() const noexcept {
    unsigned bound = count + (replacement ? static_cast<unsigned>(replacement->stacks.size()) : 0);
    // One point per size unit for a credited slime, up to 127.
    int left = experience;
    for (const auto value : {73, 37, 17, 7, 3, 1}) {
        bound += static_cast<unsigned>(left / value);
        left %= value;
    }
    return bound;
}

namespace {
int equipped_xp(const Entity& body, LevelRandom& random) {
    const auto kind = body.kind;
    const auto& p = body.mob().equipped().profile;
    if (equine(kind) || kind == EntityKind::camel || kind == EntityKind::strider || kind == EntityKind::happy_ghast)
        return p.young() ? 0 : 1 + random.next_int(3);
    if (kind == EntityKind::hoglin && p.young()) return 1 + random.next_int(3);
    if (kind == EntityKind::wither) return 50;
    if (wild_kind(kind)) {
        if (p.young() || kind == EntityKind::bat || kind == EntityKind::tadpole ||
            kind == EntityKind::wandering_trader) return 0;
        return 1 + random.next_int(3);
    }
    if (kind == EntityKind::snow_golem || kind == EntityKind::creaking) return 0;
    if (kind == EntityKind::guardian || kind == EntityKind::elder_guardian) return 10;
    if (kind < EntityKind::hoglin) return 0;
    if (kind != EntityKind::piglin_brute && !raid_actor(kind)) return 5;
    int xp = kind == EntityKind::piglin_brute || kind == EntityKind::ravager ? 20 :
             kind == EntityKind::evoker ? 10 : kind == EntityKind::vex ? 3 : 5;
    for (std::size_t i = 0; i < 6; ++i)
        if (!p.gear[i].empty() && p.drop[i] <= 1.f) xp += 1 + random.next_int(3);
    return xp;
}

bool equipment_table(const Entity& body) {
    const auto kind = body.kind;
    if (wild_kind(kind))
        return !body.mob().equipped().profile.young() &&
               (kind == EntityKind::parrot || kind == EntityKind::turtle || kind == EntityKind::squid ||
                kind == EntityKind::glow_squid || kind == EntityKind::dolphin || kind == EntityKind::panda ||
                kind == EntityKind::rabbit || kind == EntityKind::polar_bear || kind == EntityKind::mooshroom);
    return kind == EntityKind::snow_golem || kind == EntityKind::shulker || kind == EntityKind::guardian ||
           kind == EntityKind::elder_guardian || kind == EntityKind::phantom ||
           kind == EntityKind::pillager || kind == EntityKind::vindicator || kind == EntityKind::evoker ||
           kind == EntityKind::ravager || kind == EntityKind::zoglin ||
           ((equine(kind) || kind == EntityKind::hoglin || kind == EntityKind::strider) &&
            !body.mob().equipped().profile.young());
}
} // namespace

// Count increases use a uniform float draw, even when the entry rolled
// nothing. Apply the per-entry limit before splitting large stacks.
static int increase(RandomSequence& sequence, int level, int base, bool rods = false) {
    if (level <= 0) return base;
    const auto amount = (rods ? 1.f : 0.f) + sequence.next_float();
    // A table entry that rolled below zero is an empty stack: the bonus
    // starts from none, not from the negative number.
    return std::max(base, 0) + static_cast<int>(std::min(level, 255) * amount + .5f);
}

static void append_count(CreatureDrops& out, std::uint16_t item, int count) {
    const int limit = items::max_stack(item);
    if (!limit) throw std::logic_error("invalid creature drop");
    while (count > 0) {
        const int n = std::min(limit, count);
        out.stacks.at(out.count++) = {item, static_cast<std::uint8_t>(n)};
        count -= n;
    }
}

static void scaled(CreatureDrops& out, int level, std::uint16_t item, int base) {
    append_count(out, item, increase(out.sequence, level, base, item == items::breeze_rod));
}

static bool vanishes(const GameData* data, const contracts::ItemStack& item) {
    return data && data->enchanted_with(item.components, &enchantments::Effects::prevent_equipment_drop);
}

static CreatureDrops roll_equipment(const Entity& body, RandomSequence sequence, bool credited, bool loot, bool legacy,
                                    const GameData* data, int looting, bool smelt, bool from_table = false) {
    CreatureDrops out{sequence};
    out.kind = body.kind;
    const auto kind = body.kind;
    const auto& p = body.mob().equipped().profile;
    auto random = own_random(body);
    const auto add = [&](std::uint16_t what, int count) {
        append_count(out, what, count);
    };
    if (loot && kind == EntityKind::wither) add(items::nether_star, 1);
    if (loot && !from_table && equipment_table(body)) {
        out.named = true;
        if (kind == EntityKind::snow_golem) add(items::snowball, out.sequence.next_int(16));
        if (kind == EntityKind::shulker && out.sequence.next_float() < .5f + looting * .0625f)
            add(items::shulker_shell, 1);
        const auto increased = [&](int base) {
            return increase(out.sequence, looting, base);
        };
        if (wild_kind(kind)) {
            const bool cook = smelt || body.mob().activity.arrow_fire;
            if (kind == EntityKind::parrot) add(items::feather, increased(1 + out.sequence.next_int(2)));
            if (kind == EntityKind::turtle) add(items::seagrass, increased(out.sequence.next_int(3)));
            if (kind == EntityKind::squid || kind == EntityKind::glow_squid)
                add(kind == EntityKind::squid ? items::ink_sac : items::glow_ink_sac,
                    increased(1 + out.sequence.next_int(3)));
            if (kind == EntityKind::dolphin) add(cook ? items::cooked_cod : items::cod, increased(out.sequence.next_int(2)));
            if (kind == EntityKind::panda) add(items::bamboo, 1);
            if (kind == EntityKind::rabbit) {
                add(items::rabbit_hide, increased(out.sequence.next_int(2)));
                add(cook ? items::cooked_rabbit : items::rabbit, increased(1));
                if (credited && out.sequence.next_float() < .1f + .03f * looting) add(items::rabbit_foot, 1);
            }
            if (kind == EntityKind::polar_bear) {
                const bool salmon = out.sequence.next_int(4) == 3;
                add(salmon ? (cook ? items::cooked_salmon : items::salmon) : (cook ? items::cooked_cod : items::cod),
                    increased(out.sequence.next_int(3)));
            }
            if (kind == EntityKind::mooshroom) {
                add(items::leather, increased(out.sequence.next_int(3)));
                add(cook ? items::cooked_beef : items::beef, increased(1 + out.sequence.next_int(3)));
            }
        }
        if (kind == EntityKind::phantom && credited)
            add(items::phantom_membrane, increased(out.sequence.next_int(2)));
        if (kind == EntityKind::guardian || kind == EntityKind::elder_guardian) {
            const bool elder = kind == EntityKind::elder_guardian;
            const bool cook = smelt || body.mob().activity.arrow_fire;
            add(items::prismarine_shard, increased(out.sequence.next_int(3)));
            const int cod = elder ? 3 : 2;
            const int choice = out.sequence.next_int(cod + 3);
            if (choice < cod) add(cook ? items::cooked_cod : items::cod, increased(1));
            else if (choice < cod + 2) add(items::prismarine_crystals, increased(1));
            if (elder && credited) add(items::wet_sponge, 1);
            if (credited && out.sequence.next_float() < .025f + looting * .01f) {
                // A nested fish table consumes the parent's sequence.
                const int fish = out.sequence.next_int(100);
                add(fish < 60 ? (cook ? items::cooked_cod : items::cod) :
                    fish < 85 ? (cook ? items::cooked_salmon : items::salmon) :
                    fish < 87 ? items::tropical_fish : items::pufferfish, 1);
            }
            if (elder && out.sequence.next_int(5) == 4) add(items::tide_armor_trim_smithing_template, 1);
        }

        if (equine(kind)) {
            const auto item = kind == EntityKind::zombie_horse ? items::rotten_flesh :
                              kind == EntityKind::skeleton_horse ? items::bone : items::leather;
            add(item, increased(out.sequence.next_int(3)));
        }
        if (kind == EntityKind::hoglin) {
            add(smelt || body.mob().activity.arrow_fire ? items::cooked_porkchop : items::porkchop,
                increased(2 + out.sequence.next_int(3)));
            add(items::leather, increased(out.sequence.next_int(2)));
        }
        if (drops_omen(body, data)) {
            add(items::ominous_bottle, 1);
            const auto level = out.sequence.next_int(5);
            if (level) {
                const std::uint16_t type = legacy ? 51 : 54;
                out.stacks[out.count-1].components = contracts::ComponentPatch::make(
                    legacy ? 769 : 772, {{type, {static_cast<std::byte>(level)}}}, {}, {});
            }
        }
        if (kind == EntityKind::evoker) add(items::totem_of_undying, 1);
        if ((kind == EntityKind::vindicator || kind == EntityKind::evoker) && credited)
            add(items::emerald, increased(out.sequence.next_int(2)));
        if (kind == EntityKind::ravager) add(items::saddle, 1);
        if (kind == EntityKind::strider) add(items::string, increased(2 + out.sequence.next_int(4)));
        if (kind == EntityKind::zoglin) add(items::rotten_flesh, increased(1 + out.sequence.next_int(3)));
    }
    out.table_first = kind == EntityKind::wither ? 1 : 0;
    out.table_last = out.count;
    // Allays and pack animals release their cargo even without mob loot.
    // A legacy saddle is inventory, not part of the equipment roll.
    if (loot || kind == EntityKind::allay || pack_kind(kind))
        for (const auto& s : p.inventory) if (!s.empty()) out.stacks[out.count++] = s;
    if (pack_kind(kind) && !p.inventory.empty()) add(items::chest, 1);
    for (unsigned i = 0; i < p.gear.size(); ++i) {
        auto item = p.gear[i];
        if (item.empty()) continue;
        const bool kept = (kind == EntityKind::allay && i == 0) ||
                          (legacy && i == std::to_underlying(contracts::GearSlot::saddle));
        if (!kept && (!loot || vanishes(data, item))) continue;
        if (!kept && p.drop[i] <= 1.f) {
            if (!credited || random.next_float() >= p.drop[i] + looting * .01f) continue;
            const int maximum = items::max_damage(item);
            if (item.components.empty() && maximum > 3 && maximum <= std::numeric_limits<std::uint16_t>::max()) {
                const int remaining = 1 + random.next_int(1 + random.next_int(maximum - 2));
                item.damage = static_cast<std::uint16_t>(maximum - remaining);
            }
        }
        out.stacks[out.count++] = std::move(item);
    }
    if (loot && credited) out.experience = equipped_xp(body, random);
    out.launch = random.state();
    return out;
}
CreatureDrops equipment_drops(const Entity& body, RandomSequence sequence, bool credited, bool loot, bool legacy,
                              const GameData* data) {
    return roll_equipment(body, sequence, credited, loot, legacy, data, 0, false);
}

// The enderman's carried block follows the table, independently of its yield.
static void carried_block(CreatureDrops& result, const Entity& body) {
    result.table_last = result.count;
    const auto carried = body.mob().enderman.carried;
    const auto state = physics::registry_state_of(carried);
    if (!state || carried.is_air()) return;
    const auto block = registry::block_of(*state);
    if (!block) return;
    const auto name = registry::game_name(*block);
    if (name == "short_grass" || name == "tall_grass" || name == "fern" || name == "large_fern") return;
    if (const auto item = items::by_name("minecraft:" + std::string(name)))
        result.stacks[result.count++] = {*item, 1};
}

static void ground_experience(CreatureDrops& result, const Entity& body, bool credited) {
    if (body.kind == EntityKind::villager || (body.kind == EntityKind::cat && body.mob().cat().profile.age < 0)) return;
    auto random = own_random(body);
    if (credited) {
        if (body.kind == EntityKind::cat || body.fish_family()) result.experience = 1 + random.next_int(3);
        else if (body.slime_family()) result.experience = body.mob().slime.size;
        else if (body.kind == EntityKind::blaze || body.kind == EntityKind::breeze) result.experience = 10;
        else if (body.kind != EntityKind::iron_golem) result.experience = 5;
    }
    if (body.kind != EntityKind::breeze && body.kind != EntityKind::silverfish) result.launch = random.state();
}

CreatureDrops ground_drops(const Entity& body, RandomSequence sequence, bool credited, int looting) {
    if (equipped_kind(body.kind)) return roll_equipment(body, sequence, credited, true, false, nullptr, looting, false);
    CreatureDrops result{sequence};
    result.kind = body.kind;
    if (body.kind == EntityKind::cat && body.mob().cat().profile.age < 0) return result;
    ground_experience(result, body, credited);
    if (body.kind == EntityKind::villager || body.kind == EntityKind::silverfish) return result;
    if (body.kind == EntityKind::breeze) {
        if (credited) scaled(result, looting, items::breeze_rod, 1 + result.sequence.next_int(2));
        return result;
    }
    if (body.kind == EntityKind::cat) {
        if (const auto count = result.sequence.next_int(3))
            result.stacks[result.count++] = {items::string, static_cast<std::uint8_t>(count)};
        return result;
    }
    if (body.kind == EntityKind::witch) {
        // Resolve the weighted ingredient pool first. Redstone is its
        // own final pool on the same named random sequence.
        constexpr std::array ingredients{items::glowstone_dust, items::sugar, items::spider_eye,
                                         items::glass_bottle, items::gunpowder, items::stick, items::stick};
        const auto rolls = 1 + result.sequence.next_int(3);
        for (int i = 0; i < rolls; ++i) {
            const auto item = ingredients[result.sequence.next_int(static_cast<int>(ingredients.size()))];
            scaled(result, looting, item, result.sequence.next_int(3));
        }
        scaled(result, looting, items::redstone, 4 + result.sequence.next_int(5));
        return result;
    }
    if (body.fire_mob()) {
        const bool blaze = body.kind == EntityKind::blaze;
        if (blaze) {
            if (credited) scaled(result, looting, items::blaze_rod, result.sequence.next_int(2));
        } else {
            scaled(result, looting, items::ghast_tear, result.sequence.next_int(2));
            scaled(result, looting, items::gunpowder, result.sequence.next_int(3));
        }
        return result;
    }
    if (body.kind == EntityKind::warden) {
        result.stacks[result.count++] = {items::sculk_catalyst, 1};
        return result;
    }
    if (body.kind == EntityKind::enderman) {
        scaled(result, looting, items::ender_pearl, result.sequence.next_int(2));
        carried_block(result, body);
        return result;
    }
    if (body.slime_family()) {
        const auto size = body.mob().slime.size;
        if (body.kind == EntityKind::slime && size == 1) {
            scaled(result, looting, items::slime_ball, result.sequence.next_int(3));
        } else if (body.kind == EntityKind::magma_cube && size > 1) {
            scaled(result, looting, items::magma_cream, result.sequence.next_int(4) - 2);
        }
        return result;
    }
    if (body.kind != EntityKind::iron_golem) throw std::invalid_argument("unknown ground loot");
    // The two rolls share one named sequence. The ingot count is
    // always drawn, including when no poppy is emitted.
    if (const auto count = result.sequence.next_int(3))
        result.stacks[result.count++] = {items::poppy, static_cast<std::uint8_t>(count)};
    result.stacks[result.count++] = {items::iron_ingot, static_cast<std::uint8_t>(3 + result.sequence.next_int(3))};
    return result;
}

CreatureDrops spider_drops(const Entity& body, RandomSequence sequence, bool credited, int looting) {
    CreatureDrops result{sequence};
    result.kind = body.kind;
    scaled(result, looting, items::string, result.sequence.next_int(3));
    if (credited) {
        scaled(result, looting, items::spider_eye, result.sequence.next_int(3) - 1);
        result.experience = 5;
    }
    result.launch = own_random(body).state();
    return result;
}

CreatureDrops creeper_drops(const Entity& body, RandomSequence sequence, bool credited, bool archer, int looting) {
    CreatureDrops result{sequence};
    result.kind = EntityKind::creeper;
    scaled(result, looting, items::gunpowder, result.sequence.next_int(3));
    // The second draw follows the gunpowder roll even when the first
    // stack was empty. The disc order is common to both releases.
    if (archer) {
        constexpr std::array records{
            items::music_disc_13, items::music_disc_cat, items::music_disc_blocks, items::music_disc_chirp,
            items::music_disc_far, items::music_disc_mall, items::music_disc_mellohi, items::music_disc_stal,
            items::music_disc_strad, items::music_disc_ward, items::music_disc_11, items::music_disc_wait};
        result.stacks[result.count++] = {records[result.sequence.next_int(12)], 1};
    }
    if (credited) result.experience = 5;
    result.launch = own_random(body).state();
    return result;
}

CreatureDrops fish_drops(const Entity& body, RandomSequence sequence, bool credited, bool smelt) {
    CreatureDrops result{sequence};
    result.kind = body.kind;
    const bool cooking = smelt || body.fish().fire > 0;
    std::uint16_t item{};
    switch (body.kind) {
    case EntityKind::cod: item = cooking ? items::cooked_cod : items::cod; break;
    case EntityKind::salmon: item = cooking ? items::cooked_salmon : items::salmon; break;
    case EntityKind::pufferfish: item = items::pufferfish; break;
    case EntityKind::tropical_fish: item = items::tropical_fish; break;
    default: throw std::logic_error("unknown fish table");
    }
    result.stacks[result.count++] = {item, 1};
    // Each death consumes a single table roll. Experience and the
    // launch directions come from the actor's separate local stream.
    if (result.sequence.next_float() < .05f)
        result.stacks[result.count++] = {items::bone_meal, 1};
    auto local = own_random(body);
    if (credited) result.experience = 1 + local.next_int(3);
    result.launch = local.state();
    return result;
}

static void undead_gear(CreatureDrops& result, const Entity& body, bool credited, int looting, const GameData* data) {
    const auto& z = body.undead();
    result.table_last = result.count;
    auto local = own_random(body);
    if (credited) result.experience = body.zombie_family() && body.zombie().baby ? 12 : 5;
    if (z.loadout.present()) {
        const auto& profile = z.loadout.get();
        for (std::size_t i = 0; i < profile.equipment.size(); ++i) {
            const auto& piece = profile.equipment[i];
            if (piece.empty()) continue;
            const auto chance = profile.drop_chances[i];
            const bool guaranteed = chance > 1.f;
            if (credited && !guaranteed) result.experience += 1 + local.next_int(3);
            if (vanishes(data, piece) || (!guaranteed && (!credited || local.next_float() >= chance + looting * .01f)))
                continue;
            auto drop = piece;
            // The releases return guaranteed gear unchanged. Ordinary
            // durable drops have independently sampled wear. Preserve
            // any explicit raw damage component that the counter cannot
            // represent. The launch and wear stream is local to Circuit.
            const int maximum = items::max_damage(drop);
            if (!guaranteed && drop.components.empty() && maximum > 3 &&
                maximum <= std::numeric_limits<std::uint16_t>::max()) {
                const int remaining = 1 + local.next_int(1 + local.next_int(maximum - 2));
                drop.damage = static_cast<std::uint16_t>(maximum - remaining);
            }
            result.stacks[result.count++] = std::move(drop);
        }
    }
    result.launch = local.state();
}

CreatureDrops zombie_drops(const Entity& body, RandomSequence sequence, bool credited,
                          const contracts::ItemStack& tipped, int looting, bool smelt, const GameData* data) {
    const auto& z = body.undead();
    CreatureDrops result{sequence};
    result.kind = body.kind;
    if (body.kind == EntityKind::wither_skeleton) {
        scaled(result, looting, items::coal, result.sequence.next_int(3) - 1);
        scaled(result, looting, items::bone, result.sequence.next_int(3));
        if (credited && result.sequence.next_float() < (looting ? .035f + (looting - 1) * .01f : .025f))
            append_count(result, items::wither_skeleton_skull, 1);
    } else if (body.skeleton_family()) {
        for (const auto item : {items::arrow, items::bone})
            scaled(result, looting, item, result.sequence.next_int(3));
        if (credited && body.kind != EntityKind::skeleton &&
            increase(result.sequence, looting, result.sequence.next_int(2)) > 0)
            if (!tipped.empty()) result.stacks[result.count++] = tipped; // the table caps tipped arrows at one
    } else if (body.kind == EntityKind::zombified_piglin) {
        for (const auto item : {items::rotten_flesh, items::gold_nugget})
            scaled(result, looting, item, result.sequence.next_int(2));
        if (credited && result.sequence.next_float() < (looting ? .035f + (looting - 1) * .01f : .025f))
            append_count(result, items::gold_ingot, 1);
    } else {
        scaled(result, looting, items::rotten_flesh, result.sequence.next_int(3));
        if (credited && body.kind == EntityKind::drowned) {
            if (result.sequence.next_float() < (looting ? .13f + (looting - 1) * .02f : .11f))
                append_count(result, items::copper_ingot, 1);
        } else if (credited && result.sequence.next_float() < (looting ? .035f + (looting - 1) * .01f : .025f)) {
            const std::array rare{items::iron_ingot, items::carrot,
                                  smelt || z.activity.arrow_fire ? items::baked_potato : items::potato};
            append_count(result, rare[result.sequence.next_int(3)], 1);
        }
    }
    undead_gear(result, body, credited, looting, data);
    return result;
}

std::optional<CreatureDrops> preview_creature_drops(RuleContext& ctx, const Entity& body, bool credited) {
    return preview_weapon_drops(ctx, body, credited, nullptr, false, nullptr, false);
}

static std::optional<CreatureDrops> own_drops(RuleContext& ctx, const Entity& body, bool credited,
                                              const mob_loot::Cursors* cursors, bool archer, int level, bool smelt) {
    if (body.kind == EntityKind::silverfish || body.kind == EntityKind::villager)
        return ground_drops(body, {}, credited);
    const auto* data = ctx.data();
    if (equipped_kind(body.kind) && !equipment_table(body))
        return roll_equipment(body, {}, credited, true, ctx.bundle().protocol == 769, data, level, smelt);
    const auto& key = pools[creature_pool(body.kind)];
    const auto state = mob_loot::preview(ctx, key.table, key.hash, cursors);
    if (!state) return {};
    if (equipped_kind(body.kind))
        return roll_equipment(body, *state, credited, true, ctx.bundle().protocol == 769, data, level, smelt);
    if (body.uses_mob_payload()) return ground_drops(body, *state, credited, level);
    if (body.spider_family()) return spider_drops(body, *state, credited, level);
    if (body.kind == EntityKind::creeper) return creeper_drops(body, *state, credited, archer, level);
    if (body.fish_family()) return fish_drops(body, *state, credited, smelt);
    contracts::ItemStack tipped;
    if (data) {
        if (body.kind == EntityKind::stray) tipped = data->stray_drop;
        if (body.kind == EntityKind::bogged) tipped = data->bogged_drop;
    }
    auto drops = zombie_drops(body, *state, credited, tipped, level, smelt, data);
    for (unsigned i = 0; i < drops.count; ++i)
        if (drops.stacks[i].empty()) return {};
    return drops;
}

// Loaded pools replace the species rolls only. Equipment, cargo and
// experience still use the creature's local stream, in their original order.
static CreatureDrops outside_table(RuleContext& ctx, const Entity& body, bool credited, int level) {
    if (equipped_kind(body.kind))
        return roll_equipment(body, {}, credited, true, ctx.bundle().protocol == 769, ctx.data(), level, false, true);
    CreatureDrops result{};
    result.kind = body.kind;
    if (body.undead_family()) undead_gear(result, body, credited, level, ctx.data());
    else {
        if (body.kind == EntityKind::enderman) carried_block(result, body);
        ground_experience(result, body, credited);
    }
    return result;
}

std::optional<CreatureDrops> preview_weapon_drops(RuleContext& ctx, const Entity& body, bool credited,
                                                 mob_loot::Cursors* cursors, bool archer,
                                                 const contracts::ItemStack* weapon, bool direct, bool returned_fireball) {
    const auto* data = ctx.data();
    int level{};
    bool smelt{};
    if (weapon && !weapon->empty() && data && data->enchantment_level) {
        if (data->looting) level = static_cast<int>(std::clamp(data->enchantment_level(*weapon, *data->looting), 0L, 255L));
        smelt = direct && std::ranges::any_of(data->smelts_loot, [&](auto id) {
            return data->enchantment_level(*weapon, id) > 0;
        });
    }
    const bool from_table = mob_loot::uses_table(ctx, body.kind);
    auto drops = from_table ? std::optional{outside_table(ctx, body, credited, level)}
                            : own_drops(ctx, body, credited, cursors, archer, level, smelt);
    if (!drops) return {};
    auto local = drops->launch ? LevelRandom::from_state(drops->launch) : own_random(body);
    if (from_table) {
        drops->replacement = std::make_shared<mob_loot::Rolled>(mob_loot::roll(
            ctx, body, {credited, weapon, level, smelt, direct, archer, returned_fireball}, cursors, local));
        if (local.draws()) drops->launch = local.state();
    } else if (cursors && (!equipped_kind(body.kind) || drops->named)) {
        const auto& name = pools[creature_pool(body.kind)].table;
        if (!name.empty()) cursors->insert_or_assign(name, drops->sequence);
    }
    if (credited) {
        const auto points = mob_loot::experience(ctx, body.kind, drops->experience, weapon, local);
        if (points != drops->experience) drops->launch = local.state();
        drops->experience = points;
    }
    return drops;
}

static void emit_creature_items(RuleContext& ctx, contracts::Vec3 feet, const CreatureDrops& drops) {
    const auto& key = pools[creature_pool(drops.kind)];
    if (drops.replacement) mob_loot::commit(ctx, *drops.replacement);
    else if (drops.kind == EntityKind::villager) return;
    else if (drops.kind != EntityKind::silverfish && (!equipped_kind(drops.kind) || drops.named))
        ctx.random_sequence(key.table, key.hash) = drops.sequence;
    auto local = LevelRandom::from_state(drops.launch);
    drops.each([&](const contracts::ItemStack& stack) {
        Entity drop;
        drop.position = feet;
        drop.item().stack = stack;
        if (drops.kind == EntityKind::wither && drop.item().stack.item == items::nether_star)
            drop.item().age = -item_despawn_age;
        drop.item().pickup_delay = 10;
        drop.item().fire = ctx.bundle().protocol == 769 ? -1 : 0;
        drop.item().rotation.yaw = local.next_float() * 360.f;
        drop.velocity = {local.next_double() * .2 - .1, .2, local.next_double() * .2 - .1};
        keep_random(drop, local);
        record_spawn(ctx, ctx.spawn_entity(drop), drop);
    });
}

namespace {
void settle_creature_death(RuleContext& ctx, const Entity& body, contracts::Vec3 feet, const CreatureDrops* drops) {
    // A mounted rider falls off as it dies. A passenger of a boat or a
    // minecart keeps its seat until it is removed.
    const auto carrier = ctx.vehicle_of(body.id);
    const auto* mount = carrier.value ? ctx.peek_entity(carrier) : nullptr;
    if ((mount && mount->jockey() == body.id) || body.jockey().value) boats::removed(ctx, body.id);
    const bool kitten = body.kind == EntityKind::cat && body.mob().cat().profile.age < 0;
    if (drops && !kitten) emit_creature_items(ctx, feet, *drops);
    const int award = drops ? drops->experience : 0;
    const auto listener = catalysts::nearest(ctx, feet);
    if (!listener) {
        if (award) award_experience(ctx, feet, award);
        return;
    }
    // An uncredited death has no orb award. Sample only the experience,
    // without crediting a player or advancing any named item loot pool.
    int potential = award;
    if (!potential && !kitten && body.kind != EntityKind::iron_golem && body.kind != EntityKind::villager) {
        auto random = own_random(body);
        if (equipped_kind(body.kind)) potential = equipped_xp(body, random);
        else if (body.fish_family() || body.kind == EntityKind::cat) potential = 1 + random.next_int(3);
        else if (body.slime_family()) potential = body.mob().slime.size;
        else if (body.kind == EntityKind::blaze || body.kind == EntityKind::breeze) potential = 10;
        else {
            potential = body.zombie_family() && body.zombie().baby ? 12 : 5;
            if (body.undead_family() && body.undead().loadout.present()) {
                const auto& gear = body.undead().loadout.get();
                for (std::size_t i = 0; i < gear.equipment.size(); ++i)
                    if (!gear.equipment[i].empty() && gear.drop_chances[i] <= 1.f)
                        potential += 1 + random.next_int(3);
            }
        }
    }
    catalysts::bloom(ctx, *listener, feet, potential);
}
} // namespace

void finish_creature_death(RuleContext& ctx, const Entity& body, contracts::Vec3 feet, const CreatureDrops* drops) {
    const bool claimed = roses::claimed(ctx, body);
    settle_creature_death(ctx, body, feet, drops);
    if (claimed) roses::grow(ctx, feet);
}
} // namespace circuit::gameplay::detail
