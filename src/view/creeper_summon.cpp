// SPDX-License-Identifier: AGPL-3.0-only
#include "creeper_summon.hpp"
#include "../server/cat_data.hpp"
#include "../server/enderman_data.hpp"
#include "mob_summon.hpp"
#include "equipped_summon.hpp"
#include <algorithm>
#include <utility>

namespace circuit::view {
using namespace contracts;

namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

// A literal bypasses spawn initialization. Only accept memories whose
// entire contents can be represented by the replay input.
bool dig_memory(const Tag& brain, std::uint16_t& timeout) {
    if (brain.type() != TagType::compound || brain.keys().size() != 1) return false;
    const auto* memories = brain.find("memories");
    if (!memories || memories->type() != TagType::compound) return false;
    if (memories->keys().empty()) return true;
    const auto* memory = memories->find("minecraft:dig_cooldown");
    if (memories->keys().size() != 1 || !memory || memory->type() != TagType::compound ||
        memory->keys().size() != 2) return false;
    const auto* tag = memory->find("value");
    const auto* ttl = memory->find("ttl");
    if (!tag || tag->type() != TagType::compound || !tag->keys().empty() ||
        !ttl || ttl->type() < TagType::byte_ || ttl->type() > TagType::long_ ||
        ttl->integer() < 1 || ttl->integer() > 1200) return false;
    timeout = static_cast<std::uint16_t>(ttl->integer());
    return true;
}

bool fields(SpawnCreeper& actor, const server::Wire& wire, const Tag& data) {
    return mob_summon::named_attributes(actor, wire, data, [&](std::string_view key, const Tag& value) {
        if (key == "powered") return mob_summon::flag(value, actor.powered);
        if (key == "ignited") return mob_summon::flag(value, actor.ignited);
        if (value.type() < TagType::byte_ || value.type() > TagType::long_) return false;
        const auto n = value.integer();
        if (key == "Fuse" && std::in_range<std::int16_t>(n)) {
            actor.fuse = static_cast<std::int16_t>(n);
            return true;
        }
        if (key == "ExplosionRadius" && n >= 0 && n <= max_creeper_radius) {
            actor.explosion_radius = static_cast<std::uint8_t>(n);
            return true;
        }
        return false;
    });
}
} // namespace

std::expected<SpawnCreeper, std::string_view> creeper_summon(
        const VersionBundle& bundle, const server::Wire& wire, DimensionId level,
        Vec3 source, std::span<const std::string_view> coordinates, std::string_view literal) {
    return mob_summon::parse(bundle, wire, SpawnCreeper{}, level, source, coordinates, literal, fields);
}

std::expected<SpawnGroundMob, std::string_view> ground_mob_summon(
        const VersionBundle& bundle, const server::Wire& wire, DimensionId level,
        Vec3 source, std::span<const std::string_view> coordinates, std::string_view literal, GroundSpecies species) {
    if (species == GroundSpecies::happy_ghast && bundle.protocol != 772)
        return std::unexpected("unsupported entity");
    const auto size = static_cast<std::uint8_t>(slime_species(species));
    SpawnGroundMob actor{.species = species, .health = ground_max_health(species, size), .slime_size = size};
    if (equipped_species(species)) {
        actor.equipment = EquipmentProfile::initial(species);
        actor.health = actor.equipment->maximum(species);
        return mob_summon::parse(bundle, wire, std::move(actor), level, source, coordinates, literal, equipped_fields);
    }
    const auto attributes = [&bundle](SpawnGroundMob& body, const server::Wire& codec, const Tag& data) {
        if (body.species == GroundSpecies::ghast) body.ghast_power = 1;
        body.implicit_health = slime_species(body.species);
        if (!mob_summon::named_attributes(body, codec, data, [&](std::string_view key, const Tag& value) {
            if (body.species == GroundSpecies::witch)
                return key == "CanJoinRaid" && mob_summon::flag(value, body.can_join_raid);
            if (body.species == GroundSpecies::cat)
                return server::cat_data::field(body.cat, key, value);
            if (body.species == GroundSpecies::ghast && key == "ExplosionPower" &&
                value.type() >= TagType::byte_ && value.type() <= TagType::long_ &&
                value.integer() >= 0 && value.integer() <= max_creeper_radius) {
                body.ghast_power = static_cast<std::uint8_t>(value.integer());
                return true;
            }
            if (body.species == GroundSpecies::warden)
                return key == "Brain" && dig_memory(value, body.warden_dig);
            if (body.species == GroundSpecies::enderman) {
                if (key == "AngerTime" && value.type() >= TagType::byte_ && value.type() <= TagType::long_ &&
                    std::in_range<std::uint16_t>(value.integer())) {
                    body.anger_time = static_cast<std::uint16_t>(value.integer());
                    return true;
                }
                if (key == "AngryAt") {
                    auto id = server::enderman_data::angry_at(value);
                    if (!id) return false;
                    body.angry_at = *id;
                    return true;
                }
                if (key != "carriedBlockState") return false;
                auto block = server::enderman_data::carried(bundle.schema.content_release, value);
                if (!block) return false;
                body.carried = block->raw();
                return true;
            }
            if (slime_species(body.species)) {
                if (key == "wasOnGround") return mob_summon::flag(value, body.was_on_ground);
                if (key != "Size" || value.type() < TagType::byte_ || value.type() > TagType::int_) return false;
                body.slime_size = static_cast<std::uint8_t>(std::clamp<std::int64_t>(value.integer(), 0, 126) + 1);
                return true;
            }
            return body.species == GroundSpecies::iron_golem && key == "PlayerCreated" &&
                   mob_summon::flag(value, body.player_created);
        })) return false;
        // Size can appear after Health in the compound. Resolve the
        // effective cap once all supplied fields have been validated.
        if (body.slime_size) {
            const auto maximum = ground_max_health(body.species, body.slime_size);
            body.health = body.implicit_health ? maximum : std::min(body.health, maximum);
        }
        return true;
    };
    return mob_summon::parse(bundle, wire, actor, level, source, coordinates, literal, attributes);
}

std::expected<SpawnSpider, std::string_view> spider_summon(
        const VersionBundle& bundle, const server::Wire& wire, DimensionId level,
        Vec3 source, std::span<const std::string_view> coordinates, std::string_view literal, bool cave) {
    const SpawnSpider actor{.health = cave ? 12.f : 16.f, .cave = cave};
    const auto attributes = +[](SpawnSpider& body, const server::Wire& codec, const Tag& data) {
        return mob_summon::named_attributes(body, codec, data, [](std::string_view, const Tag&) { return false; });
    };
    return mob_summon::parse(bundle, wire, actor, level, source, coordinates, literal, attributes);
}

} // namespace circuit::view
