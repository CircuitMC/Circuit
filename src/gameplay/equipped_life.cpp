// SPDX-License-Identifier: AGPL-3.0-only
#include "nether_mobs.hpp"
#include "gifts.hpp"
#include "equipped_life.hpp"
#include "internal.hpp"
#include "natural_gear.hpp"
#include <circuit/gameplay/equipment.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <algorithm>

namespace circuit::gameplay::detail::equipped {
namespace {
using Attr = contracts::GearAttribute;
using Slot = contracts::GearSlot;
using Profile = contracts::EquipmentProfile;

// Java's attribute lists have different orders across the two releases.
// Leave the order of a loaded list untouched until a new attribute appears.
void expose(Profile& p, Attr tag, bool legacy) {
    auto& attrs = p.attributes;
    if (std::ranges::find(attrs, tag) != attrs.end()) return;
    const auto key = [legacy](Attr a) {
        switch (a) {
        case Attr::follow: return legacy ? -1 : 8;
        case Attr::jump: return 0;
        case Attr::toughness: return 1;
        case Attr::armor: return 2;
        case Attr::health: return 3;
        case Attr::speed: return 4;
        case Attr::damage: return 5;
        default: return 6;
        }
    };
    attrs.insert(std::ranges::find_if(attrs, [&](auto a) { return key(a) > key(tag); }), tag);
}

void dress(Profile& p, Slot slot, std::uint16_t item, bool legacy) {
    p.at(slot) = {item, 1};
    // Legacy HandDropChances/ArmorDropChances are explicitly zero
    // on the two observed untagged summon paths.
    p.drop[std::to_underlying(slot)] = legacy ? 0.f : .085f;
}

// Registry order is shared by the saved names and the wire variants.
std::uint8_t panda_gene(LevelRandom& r) {
    constexpr std::uint8_t options[]{1, 2, 3, 6, 4, 4, 5, 5, 5, 5, 5, 0, 0, 0, 0, 0};
    return options[r.next_int(16)];
}

void regional_traits(Profile& p, EntityKind kind, std::string_view biome, LevelRandom& r) {
    using namespace contracts::wildlife;
    if (biome.starts_with("minecraft:")) biome.remove_prefix(10);
    const bool snow = biome == "snowy_plains" || biome == "ice_spikes" || biome == "frozen_ocean" ||
        biome == "snowy_taiga" || biome == "frozen_river" || biome == "snowy_beach" || biome == "frozen_peaks" ||
        biome == "jagged_peaks" || biome == "snowy_slopes" || biome == "grove";
    if (kind == EntityKind::wolf) {
        as<Wolf>(p).variant = biome == "snowy_taiga" ? 0 : biome == "old_growth_pine_taiga" ? 1 :
            biome == "old_growth_spruce_taiga" ? 2 : biome.ends_with("jungle") ? 4 : biome == "grove" ? 5 :
            biome.find("savanna") != std::string_view::npos ? 6 : biome.ends_with("badlands") ? 7 :
            biome == "forest" ? 8 : 3;
    }
    if (kind == EntityKind::fox) as<Fox>(p).snow = snow;
    if (kind == EntityKind::frog) {
        const bool cold = snow || biome == "deep_frozen_ocean" || biome == "deep_dark" || biome == "the_end" ||
            biome == "end_highlands" || biome == "end_midlands" || biome == "small_end_islands" || biome == "end_barrens";
        const bool warm = biome == "desert" || biome == "warm_ocean" || biome.ends_with("jungle") ||
            biome.find("savanna") != std::string_view::npos || biome.ends_with("badlands") || biome == "mangrove_swamp" ||
            biome == "nether_wastes" || biome == "crimson_forest" || biome == "warped_forest" ||
            biome == "soul_sand_valley" || biome == "basalt_deltas";
        as<Frog>(p).variant = warm ? 2 : cold ? 0 : 1;
    }
    if (kind == EntityKind::rabbit) {
        const auto draw = r.next_int(100);
        as<Rabbit>(p).variant = snow ? (draw < 80 ? 1 : 3) : biome == "desert" ? 4 :
            draw < 50 ? 0 : draw < 90 ? 5 : 2;
    }
    if (kind == EntityKind::panda) {
        auto& panda = as<Panda>(p);
        panda.main = panda_gene(r);
        panda.hidden = panda_gene(r);
        panda.weak_health = panda.main == 5 && panda.hidden == 5;
    }
}

void roll_horse(Profile& p, LevelRandom& r, bool legacy) {
    auto& h = std::get<contracts::MountData>(p.data);
    const auto coat = r.next_int(7);
    h.variant = static_cast<std::uint16_t>(coat | (r.next_int(5) << 8));
    const auto first = r.next_int(8);
    h.maximum = 15 + first + r.next_int(9);
    const auto vary = [&](double value, double step) {
        for (int i = 0; i < 3; ++i) value += r.next_double() * step;
        return value;
    };
    h.jump = vary(.4, .2);
    h.speed = vary(.45, .3) * .25;
    for (auto tag : {Attr::jump, Attr::health, Attr::speed}) expose(p, tag, legacy);
}
} // namespace

// Minecraft Wiki, Horse, breeding statistics. Perturb the parental
// midpoint with three draws and reflect at the limits for this trait.
static double inherit(LevelRandom& r, double a, double b, double lo, double hi) {
    a = std::clamp(a, lo, hi);
    b = std::clamp(b, lo, hi);
    double sum{};
    for (unsigned i = 0; i < 3; ++i) sum += r.next_double();
    const auto spread = std::abs(b - a) + .3 * (hi - lo);
    const auto value = (a + b) * .5 + (sum / 3. - .5) * spread;
    return value > hi ? 2. * hi - value : value < lo ? 2. * lo - value : value;
}

void inherit_wild(Entity& child, const Entity& parent, const Entity& mate, LevelRandom& r, bool legacy) {
    using namespace contracts;
    using namespace contracts::wildlife;
    const auto& first = parent.mob().equipped().profile;
    const auto& second = mate.mob().equipped().profile;
    auto& m = child.mob();
    auto& p = m.edit_equipped().profile;
    const bool single = parent.id == mate.id;
    const auto kind = child.kind;
    p.age = -24000;
    if (kind == EntityKind::wolf) {
        auto& w = as<Wolf>(p);
        const auto& a = as<Wolf>(first);
        const auto& b = as<Wolf>(second);
        w.owner = a.owner;
        w.collar = a.collar;
        w.tamed_health = w.owner != PlayerKey{};
        w.variant = r.next_boolean() ? a.variant : b.variant;
        if (!legacy) w.voice = static_cast<std::uint8_t>(r.next_int(7));
        m.persistent = w.tamed_health;
        m.health = w.tamed_health ? 40.f : 8.f;
        expose(p, Attr::health, legacy);
    }
    if (kind == EntityKind::fox) {
        auto& f = as<Fox>(p);
        f.snow = as<Fox>(r.next_boolean() ? first : second).snow;
        if (!single) {
            f.trusted = first.love_cause == PlayerKey{} ? second.love_cause : first.love_cause;
            if (f.trusted != second.love_cause) f.second = second.love_cause;
        }
        p.pickup = true;
    }
    if (kind == EntityKind::axolotl) {
        auto& a = as<Axolotl>(p);
        a.variant = !single && !r.next_int(1200) ? 4 : as<Axolotl>(r.next_boolean() ? first : second).variant;
        m.persistent = true;
    }
    if (kind == EntityKind::goat) {
        auto& g = as<Goat>(p);
        const bool loud = as<Goat>(r.next_boolean() ? first : second).screaming;
        g.screaming = loud || r.next_float() < .02f;
        g.left = g.right = false;
    }
    if (kind == EntityKind::mooshroom) {
        auto& cow = as<Mooshroom>(p);
        const bool a = as<Mooshroom>(first).brown, b = as<Mooshroom>(second).brown;
        cow.brown = a == b ? (a != (!single && !r.next_int(1024))) : r.next_boolean();
    }
    if (kind == EntityKind::rabbit) {
        as<Rabbit>(p).variant = as<Rabbit>(r.next_boolean() ? first : second).variant;
        expose(p, Attr::damage, legacy);
    }
    if (kind == EntityKind::turtle) as<Turtle>(p).home = block_of(child.position);
    if (kind == EntityKind::armadillo) as<Armadillo>(p).scute_time = 6000 + r.next_int(6000);
    if (kind == EntityKind::panda) {
        const auto gene = [&](const Panda& p) {
            if (single || r.next_int(32)) return r.next_boolean() ? p.main : p.hidden;
            return panda_gene(r);
        };
        auto& panda = as<Panda>(p);
        panda.main = gene(as<Panda>(first));
        panda.hidden = gene(as<Panda>(second));
        if (r.next_boolean()) std::swap(panda.main, panda.hidden);
        if (panda.main == 5 && panda.hidden == 5) {
            panda.weak_health = true;
            m.health = 10.f;
            expose(p, Attr::health, legacy);
        }
    }
}

Entity offspring(const Entity& parent, const Entity& mate, LevelRandom& r, bool legacy) {
    auto kind = parent.kind;
    if (kind != mate.kind && equine(kind))
        kind = llama_kind(kind) ? EntityKind::llama : EntityKind::mule;
    Entity child{kind};
    child.position = parent.position;
    auto& m = child.mob();
    if (wild_kind(kind)) inherit_wild(child, parent, mate, r, legacy);
    else if (kind == EntityKind::cat) {
        auto& cat = m.edit_cat().profile;
        cat = parent.mob().cat().profile;
        cat.age = -24000;
        cat.sitting = false;
        cat.forced_age = cat.in_love = 0;
        cat.love_cause.reset();
    } else {
        auto& p = m.edit_equipped().profile;
        if (legacy && (kind == EntityKind::strider || equine(kind)))
            std::fill_n(p.drop.begin(), 6, .085f);
        if (equine(kind) || kind == EntityKind::camel || kind == EntityKind::hoglin ||
            kind == EntityKind::strider || kind == EntityKind::happy_ghast)
            p.age = -24000;
        else if (kind == EntityKind::piglin || kind == EntityKind::zoglin)
            std::get<contracts::NetherData>(p.data).baby = true;
        else throw std::logic_error("unsupported equipped infant");
        if (equine(kind)) {
            const auto& a = std::get<contracts::MountData>(parent.mob().equipped().profile.data);
            const auto& b = std::get<contracts::MountData>(mate.mob().equipped().profile.data);
            auto& h = std::get<contracts::MountData>(p.data);
            if (kind == EntityKind::horse) {
                const auto color = r.next_int(9);
                const auto mark = r.next_int(5);
                h.variant = color < 4 ? a.variant & 255 : color < 8 ? b.variant & 255 : r.next_int(7);
                h.variant |= mark < 2 ? a.variant & 0xff00 : mark < 4 ? b.variant & 0xff00 : r.next_int(5) << 8;
            } else if (llama_kind(kind)) {
                h.variant = r.next_boolean() ? a.variant : b.variant;
                auto strength = 1 + r.next_int(std::max(a.strength, b.strength));
                if (r.next_float() < .03f) ++strength;
                h.strength = static_cast<std::uint8_t>(std::min(strength, 5));
            }
            h.maximum = inherit(r, a.maximum, b.maximum, 15., 30.);
            h.jump = inherit(r, a.jump, b.jump, .4, 1.);
            h.speed = inherit(r, a.speed, b.speed, .1125, .3375);
            // Both releases expose these three bases before the first turn.
            // The first turn then clamps the newborn's health to its new base.
            p.attributes = {Attr::jump, Attr::health, Attr::speed};
        }
        if (kind == EntityKind::piglin) {
            p.pickup = true;
            p.attributes.push_back(Attr::speed);
        }
        if (kind == EntityKind::hoglin || kind == EntityKind::zoglin) {
            m.persistent = kind == EntityKind::hoglin;
            p.attributes.push_back(Attr::damage);
        }
    }
    keep_random(child, LevelRandom{r.next_long()});
    return child;
}
void prepare(RuleContext& ctx, Entity& body) {
    auto& m = body.mob();
    auto& a = m.edit_equipped();
    auto& p = a.profile;
    const bool legacy = ctx.bundle().protocol == 769;
    const auto kind = body.kind;
    if (kind == EntityKind::armor_stand) {
        m.left_handed = false;
        m.follow_bonus.reset();
        return;
    }
    auto r = own_random(body);
    if (m.follow_bonus) expose(p, Attr::follow, legacy);
    if (wild_kind(kind)) {
        using namespace contracts::wildlife;
        if (kind == EntityKind::wolf || kind == EntityKind::fox || kind == EntityKind::rabbit || kind == EntityKind::panda || kind == EntityKind::frog) {
            regional_traits(p, kind, ctx.biome_at(contracts::block_of(body.position)), r);
            if (kind == EntityKind::panda && as<Panda>(p).weak_health) {
                m.health = 10.f;
                expose(p, Attr::health, legacy);
            }
        }
        if (kind == EntityKind::dolphin) body.air = 4800;
        if (kind == EntityKind::axolotl) body.air = 6000;
        if (kind == EntityKind::bat) as<Bat>(p).hanging = true;
        if (kind == EntityKind::parrot) as<Parrot>(p).variant = static_cast<std::uint8_t>(r.next_int(5));
        if (kind == EntityKind::turtle) as<Turtle>(p).home = contracts::block_of(body.position);
        if (kind == EntityKind::armadillo) as<Armadillo>(p).scute_time = 6000 + r.next_int(6000);
        if (kind == EntityKind::goat) {
            auto& g = as<Goat>(p);
            g.screaming = r.next_float() < .02f;
            g.ram = g.screaming ? 100 + r.next_int(201) : 600 + r.next_int(5401);
            g.jump = 600 + r.next_int(601);
            if (p.age < 0) g.left = g.right = false;
            else if (r.next_float() < .1f) (r.next_boolean() ? g.left : g.right) = false;
        }
        if (kind == EntityKind::wolf) {
            expose(p, Attr::health, legacy);
            if (!legacy) as<Wolf>(p).voice = static_cast<std::uint8_t>(r.next_int(7));
        }
        if (kind == EntityKind::axolotl) as<Axolotl>(p).variant = static_cast<std::uint8_t>(r.next_int(4));
        if (kind == EntityKind::rabbit) expose(p, Attr::damage, legacy);
        if (kind == EntityKind::fox || kind == EntityKind::dolphin) p.pickup = true;
        if (kind == EntityKind::panda) p.pickup = !p.young();
    }
    if (auto* raid = std::get_if<contracts::RaiderData>(&p.data)) {
        raid->can_join = true;
        if (kind == EntityKind::pillager) dress(p, Slot::mainhand, items::crossbow, legacy);
        if (kind == EntityKind::vindicator) dress(p, Slot::mainhand, items::iron_axe, legacy);
        if (kind == EntityKind::illusioner) dress(p, Slot::mainhand, items::bow, legacy);
    }
    if (kind == EntityKind::vex) {
        dress(p, Slot::mainhand, items::iron_sword, legacy);
        p.drop[0] = 0.f;
    }
    if (kind == EntityKind::horse) roll_horse(p, r, legacy);
    if (pack_kind(kind)) {
        auto& h = std::get<contracts::MountData>(p.data);
        const auto first = r.next_int(8);
        h.maximum = 15 + first + r.next_int(9);
        expose(p, Attr::health, legacy);
        if (llama_kind(kind)) {
            const auto limit = r.next_float() < .04f ? 5 : 3;
            h.strength = static_cast<std::uint8_t>(1 + r.next_int(limit));
            h.variant = static_cast<std::uint16_t>(r.next_int(4));
        }
    } else if (undead_horse(kind)) {
        auto& h = std::get<contracts::MountData>(p.data);
        h.jump = .4;
        for (unsigned i = 0; i < 3; ++i) h.jump += r.next_double() * .2;
        expose(p, Attr::jump, legacy);
    }
    if (kind == EntityKind::camel) {
        auto& h = std::get<contracts::MountData>(p.data);
        h.last_pose = static_cast<std::int64_t>(std::min<Tick>(ctx.now(), INT64_MAX));
    }
    if (kind == EntityKind::allay) std::get<contracts::AllayData>(p.data).can_duplicate = !legacy;
    if (auto* n = std::get_if<contracts::NetherData>(&p.data)) {
        if (kind == EntityKind::hoglin && r.next_float() < .2f) p.age = -24000;
        if (kind == EntityKind::zoglin) n->baby = r.next_float() < .2f;
        if ((kind == EntityKind::hoglin || kind == EntityKind::zoglin) && p.young())
            expose(p, Attr::damage, legacy);
        if (kind == EntityKind::piglin_brute) {
            p.pickup = !legacy;
            n->home = contracts::VillageSite{ctx.dimension(), contracts::block_of(body.position)};
            dress(p, Slot::mainhand, items::golden_axe, legacy);
        }
        if (kind == EntityKind::piglin) {
            p.pickup = !legacy;
            a.hunting_delay = static_cast<std::uint16_t>(600 + r.next_int(1801));
            n->baby = r.next_float() < .2f;
            expose(p, Attr::speed, legacy);
            if (!n->baby) {
                dress(p, Slot::mainhand, r.next_boolean() ? items::crossbow : items::golden_sword, legacy);
                if (r.next_float() < .1f) dress(p, Slot::head, items::golden_helmet, legacy);
                if (r.next_float() < .1f) dress(p, Slot::chest, items::golden_chestplate, legacy);
                if (r.next_float() < .1f) dress(p, Slot::legs, items::golden_leggings, legacy);
                if (r.next_float() < .1f) dress(p, Slot::feet, items::golden_boots, legacy);
            }
        }
    }
    if (kind == EntityKind::piglin || kind == EntityKind::pillager || kind == EntityKind::vindicator ||
        kind == EntityKind::illusioner || kind == EntityKind::vex)
        enchant_born(ctx, r, p.gear, special_difficulty(ctx, body.position));
    keep_random(body, r);
}

void advance(RuleContext& ctx, Entity& body) {
    auto& m = body.mob();
    auto& a = m.edit_equipped();
    auto& p = a.profile;
    const auto kind = body.kind;
    const bool legacy = ctx.bundle().protocol == 769;
    a.cooled = legacy && !m.activity.arrow_fire;
    if (a.restored_hurt) --a.restored_hurt;
    if (a.hit_window) --a.hit_window;
    if (!m.health) return;
    expose(p, Attr::speed, legacy);
    if (wild_kind(kind)) {
        using namespace contracts::wildlife;
        if (!m.no_ai && kind == EntityKind::axolotl) {
            auto& a = as<Axolotl>(p);
            if (a.hunting >= 0) --a.hunting;
            if (a.playing) --a.playing;
        }
        if (!m.no_ai && kind == EntityKind::frog) {
            auto& frog = as<Frog>(p);
            frog.in_water = water_at(ctx, entity_box(body)).inside;
            if (frog.jump_delay) --frog.jump_delay;
        }
        if (kind == EntityKind::glow_squid) {
            auto& s = as<GlowSquid>(p);
            if (s.dark_ticks) --s.dark_ticks;
        }
        if (kind == EntityKind::rabbit) {
            auto& bunny = as<Rabbit>(p);
            if (bunny.carrot_ticks && !m.no_ai) {
                auto random = own_random(body);
                bunny.carrot_ticks = std::max(0,bunny.carrot_ticks - static_cast<int>(random.next_int(3)));
                keep_random(body,random);
            }
        }
        if (kind == EntityKind::wolf || kind == EntityKind::polar_bear || (kind == EntityKind::bee && !m.no_ai)) {
            const auto cool = [](auto& a) { if (a.anger && !--a.anger) a.angry_at = {}; };
            if (kind == EntityKind::wolf) cool(as<Wolf>(p));
            else if (kind == EntityKind::bee) cool(as<Bee>(p));
            else if (m.activity.target == contracts::PlayerKey{}) cool(as<PolarBear>(p));
        }
        if (kind == EntityKind::panda && p.age == -1) p.pickup = true;
        if (kind == EntityKind::goat) {
            auto& g = as<Goat>(p);
            if (p.age < -1) g.left = g.right = false;
            if (p.age == -1) g.left = g.right = true;
        }
        if (kind == EntityKind::fox || kind == EntityKind::parrot || kind == EntityKind::dolphin ||
            kind == EntityKind::bee || kind == EntityKind::armadillo || kind == EntityKind::rabbit ||
            kind == EntityKind::ocelot) expose(p, Attr::oxygen, legacy);
    }
    if (kind == EntityKind::piglin || kind == EntityKind::piglin_brute || raid_actor(kind)) {
        if (equipment::weapon(p.gear[0].item)) expose(p, Attr::damage, legacy);
    }
    for (unsigned i = 2; i <= 6; ++i) {
        if (p.gear[i].empty() || (!equipment::wearable(p.gear[i].item) && !horse_armor(p.gear[i].item))) continue;
        expose(p, Attr::toughness, legacy);
        expose(p, Attr::armor, legacy);
        break;
    }
    if (equine(kind) || kind == EntityKind::camel || kind == EntityKind::hoglin ||
        kind == EntityKind::strider || (wild_kind(kind) && kind != EntityKind::tadpole)) {
        if (p.age) p.love = 0;
        if (p.love) --p.love;
        if (!p.love) p.love_cause = {};
        if (p.age < 0) ++p.age;
        else if (p.age > 0) --p.age;
        if (kind == EntityKind::hoglin && p.age < 0) expose(p, Attr::damage, legacy);
    }
    if (auto* h = std::get_if<contracts::MountData>(&p.data)) {
        if (a.graze && !--a.graze) h->eating = false;
        if (a.rear) --a.rear;
        if (a.mouth) --a.mouth;
    }
    if (auto* y = std::get_if<contracts::AllayData>(&p.data)) {
        if (y->duplication) --y->duplication;
        y->can_duplicate = !y->duplication;
        if (!m.no_ai) {
            if (y->pickup_delay) --y->pickup_delay;
            p.pickup = !p.gear[0].empty() && !y->pickup_delay;
            if (y->note_ticks && !--y->note_ticks) y->note_block.reset();
            if (body.tick_count % 10 == 0) m.health = std::min(body.maximum_health(), m.health + 1.f);
            gifts::receive(ctx, body);
        }
    }
    if (!m.no_ai) {
        if (a.flee) --a.flee;
        if (a.refuse) --a.refuse;
        if (nether::pig(kind)) nether::cool(body);
        if (a.celebration) --a.celebration;
        if (a.hunting_delay) --a.hunting_delay;
    }
}
} // namespace circuit::gameplay::detail::equipped
