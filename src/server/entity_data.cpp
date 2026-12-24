// SPDX-License-Identifier: AGPL-3.0-only
#include "entity_data.hpp"
#include "entity_defaults.hpp"
#include "server_data.hpp"
#include <circuit/server/anvil.hpp>
#include "snbt.hpp"
#include <algorithm>
#include <cmath>
#include <map>
#include <stdexcept>
#include <string>

namespace circuit::server {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

struct Defaults {
    std::map<std::string, Tag, std::less<>> kinds;
};

Defaults load(std::string_view text, bool modern) {
    Defaults out;
    std::map<std::string, Tag, std::less<>> groups;
    const auto merge = [&](Tag base, const Tag& own) {
        for (std::size_t i = 0; i < own.keys().size(); ++i) base.set(own.keys()[i], own.items()[i]);
        return base;
    };
    std::string previous;
    while (!text.empty()) {
        const auto end = text.find('\n');
        const auto line = text.substr(0, end);
        text.remove_prefix(end + 1);
        const auto brace = line.find('{');
        const auto parsed = snbt::read(line, brace, modern);
        if (!parsed) throw std::logic_error("malformed entity defaults: " + std::string(line.substr(0, brace)));
        const auto& own = parsed->tag;
        if (line.starts_with('=')) {
            const std::string name(line.substr(1, brace - 2));
            groups.emplace(name, merge(previous.empty() ? Tag::compound() : groups.at(previous), own));
            previous = name;
        } else {
            const auto space = line.find(' ');
            out.kinds.emplace("minecraft:" + std::string(line.substr(0, space)),
                              merge(groups.at(std::string(line.substr(space + 1, brace - space - 2))), own));
        }
    }
    return out;
}

bool numeric(const Tag& t) { return t.type() >= TagType::byte_ && t.type() <= TagType::double_; }

// As the official servers read a number of another type.
Tag as(TagType type, const Tag& from) {
    const bool real = from.type() == TagType::float_ || from.type() == TagType::double_;
    const double value = real ? from.real() : static_cast<double>(from.integer());
    if (type == TagType::float_) return Tag::float_(static_cast<float>(value));
    if (type == TagType::double_) return Tag::double_(value);
    std::int64_t whole = from.integer();
    if (real) {
        const auto low = std::floor(value);
        whole = std::isnan(low) ? 0 : low >= 0x1p63 ? INT64_MAX : low < -0x1p63 ? INT64_MIN : static_cast<std::int64_t>(low);
        if (type != TagType::long_) whole = std::clamp<std::int64_t>(whole, INT32_MIN, INT32_MAX);
    }
    switch (type) {
    case TagType::byte_: return Tag::byte(static_cast<std::int8_t>(whole));
    case TagType::short_: return Tag::short_(static_cast<std::int16_t>(whole));
    case TagType::int_: return Tag::int_(static_cast<std::int32_t>(whole));
    default: return Tag::long_(whole);
    }
}

// Fields that are saved only when they differ from a default.
struct Extra {
    std::string_view name;
    TagType type; // end for a field that keeps its own type
};
constexpr auto any = TagType::end;
constexpr Extra extras[]{
    {"CustomName", any}, {"CustomNameVisible", TagType::byte_}, {"Silent", TagType::byte_}, {"NoGravity", TagType::byte_},
    {"Glowing", TagType::byte_}, {"TicksFrozen", TagType::int_}, {"HasVisualFire", TagType::byte_}, {"Tags", any},
    {"NoAI", TagType::byte_}, {"active_effects", any}, {"leash", any}, {"Team", any}, {"DeathLootTable", any},
    {"DeathLootTableSeed", TagType::long_}, {"SleepingX", TagType::int_}, {"SleepingY", TagType::int_},
    {"SleepingZ", TagType::int_}, {"UUID", any}, {"data", any}, {"home_pos", any}, {"home_radius", TagType::int_},
    {"last_hurt_by_mob", any}, {"last_hurt_by_player", any}, {"last_hurt_by_player_memory_time", TagType::int_},
    {"ticks_since_last_hurt_by_mob", TagType::int_}, {"locator_bar_icon", any}, {"current_explosion_impact_pos", any},
    {"Owner", any}, {"OwnerUUID", any}, {"Thrower", any}, {"LeftOwner", TagType::byte_}, {"Item", any}, {"item", any},
    {"weapon", any}, {"potion_contents", any}, {"potion_duration_scale", TagType::float_}, {"custom_potion_effects", any},
    {"custom_particle", any}, {"Particle", any}, {"Color", any}, {"LootTable", any}, {"LootTableSeed", TagType::long_},
    {"Items", any}, {"ChestedHorse", TagType::byte_}, {"DecorItem", any}, {"SaddleItem", any}, {"ArmorItem", any},
    {"body_armor_item", any}, {"body_armor_drop_chance", TagType::float_}, {"equipment", any}, {"drop_chances", any},
    {"AngryAt", any}, {"angry_at", any}, {"angry_end_time", TagType::long_}, {"Trusted", any}, {"LoveCause", any},
    {"HuntingCooldown", any}, {"powered", TagType::byte_}, {"carriedBlockState", any}, {"BoundX", TagType::int_},
    {"BoundY", TagType::int_}, {"BoundZ", TagType::int_}, {"bound_pos", any}, {"life_ticks", TagType::int_},
    {"LifeTicks", TagType::int_}, {"PatrolTarget", any}, {"patrol_target", any}, {"RaidId", TagType::int_}, {"Wave", TagType::int_},
    {"Offers", any}, {"Gossips", any}, {"ConversionPlayer", any}, {"FlowerPos", any}, {"flower_pos", any}, {"HivePos", any},
    {"hive_pos", any}, {"hidden_gene", any}, {"fuse", TagType::short_}, {"block_state", any}, {"BlockState", any},
    {"DisplayState", any}, {"DisplayOffset", TagType::int_}, {"CustomDisplayTile", TagType::byte_}, {"brightness", any},
    {"start_interpolation", TagType::int_}, {"TileEntityData", any}, {"SkeletonTrap", TagType::byte_}, {"ShotAtAngle", TagType::byte_},
    {"FireworksItem", any}, {"inBlockState", any}, {"Target", any}, {"target", any}, {"owner", any}, {"attack", any},
    {"interaction", any}, {"listener", any}, {"anger", any}, {"DuplicationCooldown", TagType::long_}, {"PuffState", TagType::int_},
    {"wither_target", any}, {"WanderTarget", any}, {"wander_target", any}, {"DespawnDelay", TagType::int_}, {"AttachFace", TagType::byte_},
    {"Peek", TagType::byte_}, {"EggLayTime", TagType::int_}, {"IsChickenJockey", TagType::byte_}, {"stew_effects", any},
    {"Type", any}, {"variant", any}, {"sound_variant", any}, {"beam_target", any}, {"DragonPhase", TagType::int_},
    {"DragonDeathTime", TagType::int_}, {"ShowBottom", TagType::byte_}, {"ignited", TagType::byte_}, {"NoPhysics", TagType::byte_},
};

// A value for a field with a default, or nothing when it does not fit.
std::optional<Tag> fit(std::string_view key, const Tag& normal, const Tag& given) {
    if (numeric(normal)) return numeric(given) ? std::optional(as(normal.type(), given)) : std::nullopt;
    if (key == "Motion" || key == "Rotation") {
        if (given.type() != TagType::list || given.items().size() != normal.items().size()) return {};
        auto out = Tag::list(normal.element());
        for (std::size_t i = 0; i < given.items().size(); ++i) {
            const auto& n = given.items()[i];
            if (!numeric(n)) return {};
            auto value = as(TagType::double_, n).real();
            if (!std::isfinite(value)) value = 0;
            // Recorded: a faster axis stands still, a yaw keeps its rest
            // of a turn and a pitch ends at the vertical.
            if (key == "Motion") out.push(Tag::double_(std::abs(value) > 10 ? 0 : value));
            else out.push(Tag::float_(static_cast<float>(i ? std::clamp(value, -90., 90.) : std::fmod(value, 360.))));
        }
        return out;
    }
    if (given.type() != normal.type()) return {};
    return given;
}
} // namespace

std::optional<Tag> saved_entity(std::string_view type, const Tag& data, int protocol) {
    static const Defaults all[]{load(saved_769, false), load(saved_772, true)};
    const auto& known = all[protocol == 772];
    std::string name(type);
    if (!name.contains(':')) name.insert(0, "minecraft:");
    const auto base = known.kinds.find(name);
    if (base == known.kinds.end() || data.type() != TagType::compound) return {};
    auto out = base->second;
    out.set("id", Tag::string(name));
    for (std::size_t i = 0; i < data.keys().size(); ++i) {
        const std::string_view key = data.keys()[i];
        const auto& given = data.items()[i];
        if (key == "id" || key == "Pos" || key == "Passengers") continue;
        if (const auto* normal = base->second.find(key)) {
            if (auto value = fit(key, *normal, given)) out.set(std::string(key), std::move(*value));
            continue;
        }
        const auto extra = std::ranges::find(extras, key, &Extra::name);
        if (extra == std::end(extras)) continue;
        if (extra->type == any) out.set(std::string(key), given);
        else if (numeric(given)) out.set(std::string(key), as(extra->type, given));
    }
    return out;
}

namespace {
constexpr std::size_t max_party = 64;

struct Loader {
    const contracts::VersionBundle& bundle;
    const protocol::ComponentContext& components;
    const gameplay::EntityOrigin& origin;
    contracts::Vec3 at;
    std::vector<gameplay::LoadedEntity> party{};

    // The body and its passengers, or why the summon as a whole is refused.
    std::expected<void, gameplay::OperationFault> add(std::string_view kind, const Tag& data, std::size_t vehicle) {
        using enum gameplay::OperationFault;
        if (party.size() == max_party) return std::unexpected(full);
        auto saved = saved_entity(kind, data, bundle.protocol);
        if (!saved) return std::unexpected(unsupported);
        const auto id = saved->find("id")->text();
        if (id == "minecraft:item") {
            const auto* stack = saved->find("Item");
            if (!stack || stack->type() != TagType::compound) return {};
        }
        if (id == "minecraft:chicken" && !data.find("EggLayTime"))
            saved->set("EggLayTime", Tag::int_(6000 + origin.draw(6000)));
        if (id == "minecraft:armadillo" && !data.find("scute_time"))
            saved->set("scute_time", Tag::int_(6000 + origin.draw(6000)));
        auto pos = Tag::list(TagType::double_);
        for (const auto part : {at.x, at.y, at.z}) pos.push(Tag::double_(part));
        saved->set("Pos", std::move(pos));
        const auto* chosen = data.find("UUID");
        const bool named = chosen && chosen->type() == TagType::int_array && chosen->array().size() == 4;
        if (!named) saved->set("UUID", Tag::int_array({0, 0, 0, static_cast<std::int32_t>(party.size() + 1)}));
        auto body = anvil::read_entity(bundle, components, origin.level, std::move(*saved), origin.now);
        if (!body) return std::unexpected(unsupported);
        if (!named) body->uuid = {};
        body->id = {};
        const auto own = party.size();
        party.push_back({std::move(*body), own ? vehicle : 0});
        const auto* riders = data.find("Passengers");
        if (!riders || riders->type() != TagType::list) return {};
        for (const auto& rider : riders->items()) {
            if (rider.type() != TagType::compound) continue;
            const auto* type = rider.find("id");
            // Without a known kind there is nobody to ride.
            if (!type || type->type() != TagType::string || !saved_entity(type->text(), rider, bundle.protocol)) continue;
            if (auto ok = add(type->text(), rider, own); !ok) return ok;
        }
        return {};
    }
};
} // namespace

gameplay::EntityLoader entity_loader(const ServerData& data) {
    return [&data](const contracts::VersionBundle& bundle, const contracts::SummonData& op, const gameplay::EntityOrigin& origin)
        -> std::expected<std::vector<gameplay::LoadedEntity>, gameplay::OperationFault> {
        protocol::Reader in(std::as_bytes(std::span(op.data)));
        const auto tag = protocol::nbt::read_network(in);
        if (!tag || in.remaining() || tag->type() != TagType::compound) return std::unexpected(gameplay::OperationFault::unsupported);
        Loader loader{bundle, data.components, origin, op.at};
        if (auto ok = loader.add(op.kind, *tag, 0); !ok) return std::unexpected(ok.error());
        return std::move(loader.party);
    };
}

std::optional<Tag> entity_data(const gameplay::Entity& body, std::string_view field, const contracts::VersionBundle& bundle,
                               const protocol::ComponentContext& components, const EntityReader& known,
                               const std::function<std::optional<gameplay::Entity>(contracts::EntityId)>& find) {
    const auto read = [&](const gameplay::Entity& e) -> std::optional<Tag> {
        if (auto own = known(e, field)) return own;
        auto alone = e;
        // Riders are written below, for every kind alike.
        if (e.is_vehicle()) alone.vehicle_ride().edit() = {};
        auto saved = anvil::write_entity(bundle, components, contracts::DimensionId::overworld, {&alone});
        if (!saved) return {};
        auto out = Tag::compound();
        for (std::size_t i = 0; i < saved->keys().size(); ++i)
            if (const auto& key = saved->keys()[i]; key != "id" && key != "Passengers") out.set(key, saved->items()[i]);
        return out;
    };
    auto root = field == "Passengers" ? std::optional(Tag::compound()) : read(body);
    if (!root || (!field.empty() && field != "Passengers")) return root;
    auto riders = Tag::list(TagType::compound);
    const auto add = [&](contracts::EntityId id) {
        const auto rider = id.value ? find(id) : std::nullopt;
        if (!rider) return;
        auto data = entity_data(*rider, {}, bundle, components, known, find);
        if (!data) return;
        data->set("id", Tag::string(std::string(gameplay::entity_kind_name(rider->kind))));
        riders.push(std::move(*data));
    };
    if (body.is_vehicle()) for (const auto& seat : body.vehicle_ride().read().seats) add(seat.creature);
    else add(body.jockey());
    if (!riders.items().empty()) root->set("Passengers", std::move(riders));
    return root;
}
} // namespace circuit::server
