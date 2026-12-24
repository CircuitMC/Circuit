// SPDX-License-Identifier: AGPL-3.0-only
#include "fish_summon.hpp"
#include "mob_summon.hpp"
#include <algorithm>

namespace circuit::view {
using namespace contracts;

std::optional<FishSpecies> fish_type(std::string_view name) {
    if (name.starts_with("minecraft:")) name.remove_prefix(10);
    if (name == "cod") return FishSpecies::cod;
    if (name == "salmon") return FishSpecies::salmon;
    if (name == "tropical_fish") return FishSpecies::tropical_fish;
    if (name == "pufferfish") return FishSpecies::pufferfish;
    return {};
}

namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

bool fields(SpawnFish& actor, const server::Wire& wire, const Tag& data) {
    return mob_summon::named_attributes(actor, wire, data, [&](std::string_view key, const Tag& value) {
        using mob_summon::flag;
        if (key == "FromBucket") return flag(value, actor.from_bucket);
        if (actor.species == FishSpecies::salmon && key == "type" && value.type() == TagType::string) {
            if (value.text() == "small") actor.variant = 0;
            else if (value.text() == "medium") actor.variant = 1;
            else if (value.text() == "large") actor.variant = 2;
            else return false;
            return true;
        }
        if (actor.species == FishSpecies::tropical_fish && key == "Variant" && value.type() == TagType::int_) {
            actor.variant = static_cast<std::int32_t>(value.integer());
            if (wire.protocol() == 772) actor.variant = normalized_tropical_variant(actor.variant);
            return true;
        }
        if (actor.species == FishSpecies::pufferfish && key == "PuffState" &&
            value.type() >= TagType::byte_ && value.type() <= TagType::int_ && value.integer() >= 0) {
            actor.puff = static_cast<std::uint8_t>(std::min<std::int64_t>(2, value.integer()));
            return true;
        }
        return false;
    });
}
} // namespace

std::expected<SpawnFish, std::string_view> fish_summon(
        const VersionBundle& bundle, const server::Wire& wire, FishSpecies type, DimensionId level,
        Vec3 source, std::span<const std::string_view> coordinates, std::string_view literal) {
    // An explicit empty compound uses the medium salmon size. Only
    // summons without a compound roll a variant in the simulation.
    const SpawnFish actor{.species = type, .variant = type == FishSpecies::salmon && !literal.empty() ? 1 : 0};
    return mob_summon::parse(bundle, wire, actor, level, source, coordinates, literal, fields);
}

} // namespace circuit::view
