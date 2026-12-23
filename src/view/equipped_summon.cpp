// SPDX-License-Identifier: AGPL-3.0-only
#include "equipped_summon.hpp"
#include "../server/anvil_equipped.hpp"
#include "../server/nested_argument.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/protocol/content.hpp>
#include <algorithm>
#include <utility>

namespace circuit::view {
using namespace contracts;
using mob_summon::Tag;
using mob_summon::TagType;
namespace {
bool gear_key(GroundSpecies type, int protocol, std::string_view key, const Tag& value) {
    using enum GroundSpecies;
    const bool mount = horse_family(type) || type == camel;
    const bool stock = type == hoglin || type == piglin || type == piglin_brute;
    const auto flag = [&] { bool bit{}; return mob_summon::flag(value, bit); };
    const auto integer = [&] { return value.type() >= TagType::byte_ && value.type() <= TagType::long_; };
    if (key == "attributes") return value.type() == TagType::list;
    if (key == "CanPickUpLoot") return type != armor_stand && flag();
    if (key == "Brain") return value.type() == TagType::compound;
    if (key == "Inventory") return (type == allay || type == piglin || type == pillager || type == wandering_trader) && value.type() == TagType::list;
    if (protocol == 769) {
        if (key == "HandItems" || key == "ArmorItems") return true;
        if (key == "HandDropChances" || key == "ArmorDropChances") return type != armor_stand;
        if (key == "Saddle") return type == strider && flag();
        if (key == "SaddleItem") return mount && !llama_species(type);
        if (key == "body_armor_item" || key == "body_armor_drop_chance") return type == horse || type == wolf || llama_species(type);
    } else {
        if (key == "equipment") return true;
        if (key == "drop_chances") return type != armor_stand;
    }
    if (wild_species(type)) {
        const bool text = value.type() == TagType::string, coords = value.type() == TagType::int_array;
        if (key == "Age") return wild_age(type) && integer();
        if (key == "ForcedAge") return wild_age(type) && type != tadpole && integer();
        if (key == "LoveCause") return wild_love(type) && coords;
        if (key == "InLove") return wild_love(type) && integer();
        if (key == "AngerTime" || key == "AngryAt")
            return (type == wolf || type == polar_bear || type == bee) && (key == "AngerTime" ? integer() : coords);
        if (key == "Owner") return (type == parrot || type == wolf) && coords;
        if (key == "Sitting") return (type == wolf || type == parrot || type == fox) && flag();
        if (key == "variant") return (type == wolf || type == frog) && text;
        if (key == "Variant") return (type == axolotl || type == parrot) && integer();
        if (key == "FromBucket") return (type == axolotl || type == tadpole) && flag();
        if (type == bat && key == "BatFlags") return integer();
        if (type == wolf) return key == "CollarColor" ? integer() : protocol == 772 && key == "sound_variant" && text;
        if (type == ocelot) return key == "Trusting" && flag();
        if (type == turtle) {
            if (protocol == 772) return key == "has_egg" ? flag() : key == "home_pos" && coords;
            if (key == "HasEgg") return flag();
            return (key == "HomePosX" || key == "HomePosY" || key == "HomePosZ" ||
                    key == "TravelPosX" || key == "TravelPosY" || key == "TravelPosZ") && integer();
        }
        if (type == glow_squid) return key == "DarkTicksRemaining" && integer();
        if (type == dolphin) {
            if (key == "GotFish") return flag();
            return (key == "Moistness" || (protocol == 769 && (key == "TreasurePosX" ||
                    key == "TreasurePosY" || key == "TreasurePosZ"))) && integer();
        }
        if (type == bee) {
            if (key == "flower_pos" || key == "hive_pos") return coords;
            if (key == "HasNectar" || key == "HasStung") return flag();
            return (key == "CropsGrownSincePollination" || key == "TicksSincePollination" ||
                    key == "CannotEnterHiveTicks") && integer();
        }
        if (type == armadillo) return key == "state" ? text : key == "scute_time" && integer();
        if (type == goat) return (key == "IsScreamingGoat" || key == "HasLeftHorn" || key == "HasRightHorn") && flag();
        if (type == panda) return (key == "MainGene" || key == "HiddenGene") && text;
        if (type == fox) {
            if (key == "Trusted") return value.type() == TagType::list;
            return key == "Type" ? text : (key == "Sleeping" || key == "Crouching") && flag();
        }
        if (type == rabbit) return (key == "RabbitType" || key == "MoreCarrotTicks") && integer();
        if (type == mooshroom) {
            if (key == "LastLightningBoltUUID") return coords;
            return key == "Type" ? text : key == "stew_effects" && value.type() == TagType::list;
        }
        if (type == wandering_trader) return key == "DespawnDelay" ? integer() : key == "wander_target" && coords;
        return false;
    }
    if (type == wither && key == "Invul") return integer();
    if (type == snow_golem && key == "Pumpkin") return flag();
    if (type == shulker && (key == "AttachFace" || key == "Peek" || key == "Color")) return integer();
    if (type == elder_guardian && protocol == 772 && key == "home_radius") return integer();
    if (type == elder_guardian && protocol == 772 && key == "home_pos") return value.type() == TagType::int_array;
    if (type == creaking && key == "home_pos") return value.type() == TagType::int_array;
    if (type == phantom) {
        if (protocol == 769 && (key == "Size" || key == "AX" || key == "AY" || key == "AZ")) return integer();
        if (protocol == 772 && key == "size") return integer();
        if (protocol == 772 && key == "anchor_pos") return value.type() == TagType::int_array;
    }
    if (raider_species(type)) {
        if (key == "CanJoinRaid" || key == "Patrolling" || key == "PatrolLeader") return flag();
        if (key == "patrol_target") return value.type() == TagType::int_array;
        if (key == "Wave") return integer();
        if (type == vindicator && key == "Johnny") return flag();
        if (type == ravager && (key == "AttackTick" || key == "StunTick" || key == "RoarTick"))
            return integer();
        if ((type == evoker || type == illusioner) && key == "SpellTicks") return integer();
    }
    if (type == vex) {
        if (protocol == 769 && (key == "LifeTicks" || key == "BoundX" || key == "BoundY" || key == "BoundZ"))
            return integer();
        if (protocol == 772 && (key == "owner" || key == "bound_pos")) return value.type() == TagType::int_array;
        if (protocol == 772 && key == "life_ticks") return integer();
    }
    if (type == happy_ghast && protocol == 772) {
        if (key == "home_pos") return value.type() == TagType::int_array;
        if (key == "home_radius" || key == "still_timeout") return integer();
    }
    if (mount || type == hoglin || type == strider || type == happy_ghast) {
        if (key == "Age" || key == "ForcedAge" || key == "InLove") return integer();
        if (key == "LoveCause") return value.type() == TagType::int_array;
    }
    if (mount) {
        if (pack_species(type)) {
            if (key == "ChestedHorse") return flag();
            if (key == "Items") return value.type() == TagType::list;
        }
        if (key == "Strength" && llama_species(type)) return integer();
        if (key == "DespawnDelay" && type == trader_llama) return integer();
        if (key == "SkeletonTrap" && type == skeleton_horse) return flag();
        if (key == "SkeletonTrapTime" && type == skeleton_horse) return integer();
        if (key == "Owner") return value.type() == TagType::int_array;
        if (key == "Tame" || key == "Bred" || key == "EatingHaystack") return flag();
        if (key == "Temper" || (key == "Variant" && (type == horse || llama_species(type))) ||
            (key == "LastPoseTick" && type == camel)) return integer();
    }
    if (type == armor_stand) {
        if (key == "Marker" || key == "Invisible" || key == "ShowArms" ||
            key == "Small" || key == "NoBasePlate") return flag();
        if (key == "DisabledSlots") return integer() && std::in_range<std::int32_t>(value.integer());
        if (key == "Pose") return value.type() == TagType::compound;
    }
    if (type == allay) {
        if (key == "DuplicationCooldown") return integer();
        if (key == "CanDuplicate" && protocol == 769) return flag();
    }
    if (stock && key == "TimeInOverworld") return integer();
    if ((stock && key == "IsImmuneToZombification") || (type == hoglin && key == "CannotBeHunted") ||
        (type == piglin && key == "CannotHunt") || ((type == piglin || type == zoglin) && key == "IsBaby"))
        return flag();
    return false;
}
} // namespace

bool equipped_fields(SpawnGroundMob& c, const server::Wire& wire, const Tag& data) {
    const auto protocol = wire.protocol();
    const auto* tables = protocol::ContentTables::for_protocol(protocol);
    if (!tables || !equipped_species(c.species)) return false;
    if (!mob_summon::named_attributes(c, wire, data, [&](std::string_view key, const Tag& t) {
            return gear_key(c.species, protocol, key, t);
        })) return false;
    server::nested_argument::Components reader{*tables, wire.components(), wire.component_context()};
    server::anvil::equipped::Stacks items;
    items.load = [&](const Tag& item) { return reader.stack(item); };
    gameplay::Entity actor{gameplay::equipped_entity(c.species)};
    // The command accepts out-of-range sizes. Do not relax the
    // lossless Anvil reader, which also handles already saved data.
    const auto key = protocol == 769 ? "Size" : "size";
    const auto* size = c.species == GroundSpecies::phantom ? data.find(key) : nullptr;
    std::optional<Tag> normalized;
    if (size && (size->integer() < 0 || size->integer() > 64)) {
        normalized = data;
        normalized->set(key, Tag::int_(size->integer() < 0 ? 0 : 64));
    }
    if (!server::anvil::equipped::load_profile(normalized ? *normalized : data, actor, protocol, items) ||
        actor.mob().follow_bonus) return false;
    auto& p = actor.mob().edit_equipped().profile;
    const auto want = [&](GearAttribute attr) {
        if (std::ranges::find(p.attributes, attr) == p.attributes.end()) p.attributes.push_back(attr);
    };
    using enum GroundSpecies;
    if (c.species == wolf && wildlife::as<wildlife::Wolf>(p).owner == PlayerKey{}) want(GearAttribute::health);
    if (c.species == rabbit) {
        if (wildlife::as<wildlife::Rabbit>(p).variant == 99) want(GearAttribute::armor);
        want(GearAttribute::damage);
    }
    if (c.species == phantom) {
        if (std::get<PhantomData>(p.data).size) want(GearAttribute::damage);
        want(GearAttribute::speed);
    }
    if (c.species == piglin || c.species == piglin_brute) {
        if (protocol == 772 && !data.find("CanPickUpLoot")) p.pickup = true;
        if (c.species == piglin) want(GearAttribute::speed);
    }
    if (p.young() && (c.species == hoglin || c.species == zoglin)) want(GearAttribute::damage);
    if (c.species == armor_stand) {
        c.no_ai = false;
        c.persistent = false;
        c.left_handed = false;
    }
    c.health = std::min(c.health, p.maximum(c.species));
    c.equipment = std::move(p);
    return true;
}

} // namespace circuit::view
