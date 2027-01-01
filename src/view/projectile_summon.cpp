// SPDX-License-Identifier: AGPL-3.0-only
#include "projectile_summon.hpp"
#include "../server/cart_data.hpp"
#include "../server/exhibit_data.hpp"
#include "mob_summon.hpp"
#include "../server/item_argument.hpp"
#include "../server/nested_argument.hpp"
#include "../server/wire.hpp"
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace circuit::view {
namespace {
using namespace contracts;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

bool flag(const Tag& value, bool& out) {
    if (value.type() < TagType::byte_ || value.type() > TagType::long_ ||
        (value.integer() != 0 && value.integer() != 1)) return false;
    out = value.integer() != 0;
    return true;
}

template<std::size_t N>
bool numbers(const Tag& list, bool modern, TagType legacy, std::array<double, N>& values) {
    if (list.type() != TagType::list) return false;
    // 769 reads a typed list and defaults missing elements individually.
    // 772 reads a fixed-size vector and accepts mixed numeric elements.
    if (modern ? list.items().size() != N : list.element() != legacy) return true;
    for (std::size_t i = 0; i < std::min(N, list.items().size()); ++i) {
        const auto& entry = server::storage_element(list.items()[i]);
        if (entry.type() < TagType::byte_ || entry.type() > TagType::double_) return false;
        values[i] = entry.type() >= TagType::float_ ? entry.real() : static_cast<double>(entry.integer());
        if (!std::isfinite(values[i])) return false;
    }
    return true;
}

bool item(const server::Wire& wire, gameplay::SummonedThrow type, const Tag& value, ItemStack& stack) {
    const auto* tables = protocol::ContentTables::for_protocol(wire.protocol());
    if (!tables || value.type() != TagType::compound) return false;
    auto one = value;
    // Thrown items always carry one unit. Arrows, tridents and rockets
    // preserve an explicit 1..99 count, even for an uncollectable stack.
    // Decode one unit first to enforce all component and wear rules.
    std::uint8_t units = 1;
    if (const auto* count = value.find("count")) {
        if (count->type() < TagType::byte_ || count->type() > TagType::double_ ||
            (count->type() >= TagType::float_ && !std::isfinite(count->real()))) return false;
        if (type.flight()) {
            if (count->type() > TagType::long_) return false;
            const auto n = count->integer();
            if (n >= 1 && n <= max_stack_size) units = static_cast<std::uint8_t>(n);
        }
        one.set("count", Tag::int_(1));
    }
    server::nested_argument::Components reader{*tables, wire.components(), wire.component_context()};
    auto result = reader.stack(one);
    if (!result || !type.accepts(result->item, wire.protocol())) return false;
    stack = std::move(*result);
    stack.count = units;
    return true;
}

template<class T>
bool integer(const Tag& value, T& out) {
    if (value.type() < TagType::byte_ || value.type() > TagType::long_ || !std::in_range<T>(value.integer()))
        return false;
    out = static_cast<T>(value.integer());
    return true;
}

bool direction_field(gameplay::SummonedThrow type, ProjectileSummon::Directional& d,
                     std::string_view key, const Tag& field) {
    const bool bullet = type.type == "minecraft:shulker_bullet";
    if (key == "Owner" || (bullet && key == "Target")) {
        if (field.type() != TagType::int_array || field.array().size() != 4) return false;
        const auto half = [&](unsigned offset) {
            return (std::uint64_t{static_cast<std::uint32_t>(field.array()[offset])} << 32) |
                   static_cast<std::uint32_t>(field.array()[offset + 1]);
        };
        if (key == "Target") {
            d.guidance.target = {half(0), half(2)};
            return d.guidance.target != contracts::PlayerKey{};
        }
        d.owner_high = half(0);
        d.owner_low = half(2);
        return d.owner_high || d.owner_low;
    }
    if (bullet) {
        auto& g = d.guidance;
        if (key == "Dir") return integer(field, g.direction) && g.direction < 6;
        if (key == "Steps") return integer(field, g.steps) && g.steps >= 0;
        if (key == "TXD" || key == "TYD" || key == "TZD") {
            if (field.type() < TagType::byte_ || field.type() > TagType::double_) return false;
            auto& n = key == "TXD" ? g.delta.x : key == "TYD" ? g.delta.y : g.delta.z;
            n = field.type() >= TagType::float_ ? field.real() : static_cast<double>(field.integer());
            return g.valid();
        }
    }
    if (key == "dangerous" && type.type == "minecraft:wither_skull") {
        bool charged{};
        if (!flag(field, charged)) return false;
        d.power = charged ? 1 : 0;
        return true;
    }
    if (key == "acceleration_power" && !bullet && type.type != "minecraft:llama_spit") {
        if (field.type() < TagType::byte_ || field.type() > TagType::double_) return false;
        d.acceleration = field.type() >= TagType::float_ ? field.real() : static_cast<double>(field.integer());
        return std::abs(d.acceleration) <= 3.;
    }
    if (key == "ExplosionPower" && type.type == "minecraft:fireball")
        return integer(field, d.power) && d.power <= 8;
    if (key == "Fire") return integer(field, d.fire);
    if (key == "NoGravity") return flag(field, d.no_gravity);
    if (key == "Silent") return flag(field, d.silent);
    if (key == "Glowing") return flag(field, d.glowing);
    if (key == "Invulnerable") return flag(field, d.invulnerable);
    return false;
}

bool flight_field(const server::Wire& wire, gameplay::SummonedThrow type, ProjectileSummon::Flight& f,
                  std::string_view key, const Tag& field) {
    if (key == "Fire") return integer(field, f.fire);
    if (type.item == gameplay::items::firework_rocket) {
        if (key == "Life") return integer(field, f.life);
        if (key == "LifeTime") return integer(field, f.lifetime);
        if (key == "ShotAtAngle") return flag(field, f.angled);
        return false;
    }
    if (key == "life") return integer(field, f.life);
    if (key == "inGround") return flag(field, f.in_ground);
    if (key == "pickup") return integer(field, f.pickup);
    if (key == "shake") return integer(field, f.shake);
    if (key == "crit") return flag(field, f.critical);
    if (key == "PierceLevel") {
        std::uint8_t pierce{};
        return integer(field, pierce) && !pierce;
    }
    if (key == "damage") {
        if (field.type() < TagType::byte_ || field.type() > TagType::double_) return false;
        f.damage = field.type() >= TagType::float_ ? field.real() : static_cast<double>(field.integer());
        return std::isfinite(f.damage);
    }
    if (type.item == gameplay::items::trident)
        return key == "DealtDamage" && flag(field, f.dealt_damage);
    if (key == "Duration" && type.item == gameplay::items::spectral_arrow) return integer(field, f.duration);
    if (key != "weapon") return false;
    const auto* tables = protocol::ContentTables::for_protocol(wire.protocol());
    if (!tables) return false;
    server::nested_argument::Components reader{*tables, wire.components(), wire.component_context()};
    auto weapon = reader.stack(field);
    if (!weapon || weapon->item != gameplay::items::bow) return false;
    f.weapon = std::move(*weapon);
    return true;
}

bool attributes(SummonEntity& actor, const server::Wire& wire, gameplay::SummonedThrow type, const Tag& input) {
    if (input.type() != TagType::compound) return false;
    auto& shot = *actor.projectile;
    const bool modern = wire.protocol() == 772;
    const auto item_field = type.item == gameplay::items::firework_rocket ? "FireworksItem" :
                            type.flight() ? "item" : "Item";
    for (std::size_t i = 0; i < input.keys().size(); ++i) {
        const auto& key = input.keys()[i];
        const auto& field = input.items()[i];
        if (key == item_field) {
            if (!item(wire, type, field, shot.item)) return false;
        } else if (key == "Tags") {
            if (!mob_summon::labels(field, shot.tags)) return false;
        } else if (key == "OnGround") {
            if (!flag(field, shot.on_ground)) return false;
        } else if (key == "HasBeenShot") {
            if (!flag(field, shot.launched)) return false;
        } else if (key == "LeftOwner") {
            if (!flag(field, shot.left_owner)) return false;
        } else if (key == "Motion") {
            std::array<double, 3> v{};
            if (!numbers(field, modern, TagType::double_, v)) return false;
            for (auto& part : v) if (std::abs(part) > 10) part = 0;
            actor.velocity = {v[0], v[1], v[2]};
        } else if (key == "Rotation") {
            std::array<double, 2> angles{};
            if (!numbers(field, modern, TagType::float_, angles)) return false;
            for (auto angle : angles) if (std::abs(angle) > std::numeric_limits<float>::max()) return false;
            shot.yaw = std::fmod(static_cast<float>(angles[0]), 360.f);
            shot.pitch = std::clamp(std::fmod(static_cast<float>(angles[1]), 360.f), -90.f, 90.f);
        } else if (shot.directional) {
            if (!direction_field(type, *shot.directional, key, field)) return false;
        } else if (!shot.flight || !flight_field(wire, type, *shot.flight, key, field)) return false;
    }
    if (shot.flight && shot.flight->pickup == 1) {
        const auto raw = gameplay::items::raw_damage(shot.item);
        if (shot.item.count > gameplay::items::max_stack(shot.item) ||
            (raw && *raw > gameplay::items::max_damage(shot.item))) return false;
    }
    return true;
}
} // namespace

std::expected<contracts::SummonEntity, std::string_view> projectile_summon(
        const contracts::VersionBundle& bundle, const server::Wire& wire, gameplay::SummonedThrow type,
        contracts::DimensionId level, contracts::Vec3 source, std::span<const std::string_view> coordinates,
        std::string_view literal) {
    const auto expected = gameplay::summoned_throw(type.type, bundle.protocol);
    if (!bundle.rules || bundle.rules->id != contracts::portal_rules || bundle.protocol != wire.protocol() ||
        !contracts::valid_dimension(static_cast<std::uint8_t>(level)) ||
        !expected || expected->type != type.type || expected->item != type.item)
        return std::unexpected("commands.summon.failed");
    const auto point = summon_arguments::position(coordinates, source);
    if (!point || (!literal.empty() && coordinates.empty())) return std::unexpected("command.unknown.argument");
    if (!contracts::within_border(*point) || !gameplay::entity_level(bundle, bundle.shape(level), point->y))
        return std::unexpected("commands.summon.invalidPosition");
    contracts::SummonEntity actor{std::string(type.type), *point, {}};
    auto& shot = actor.projectile.emplace();
    if (type.item) shot.item = {type.item, 1};
    if (type.directional()) {
        auto& d = shot.directional.emplace();
        d.power = type.type == "minecraft:fireball";
        // The two releases load a missing acceleration tag differently.
        // Item and dispenser launches do not use the summon default.
        if ((type.wind() && bundle.protocol == 769) || type.type == "minecraft:llama_spit" ||
            type.type == "minecraft:shulker_bullet") d.acceleration = 0.;
    }
    if (type.flight()) actor.projectile->flight.emplace();
    if (!literal.empty()) {
        const auto data = server::storage_literal(literal, bundle.protocol == 772);
        if (!data || !attributes(actor, wire, type, *data)) return std::unexpected("command.unknown.argument");
    }
    shot.lingering = type.item == gameplay::items::lingering_potion ||
                     (!type.directional() && shot.item.item == gameplay::items::lingering_potion);
    if (!contracts::supports_extension({0, actor, level}, bundle.rules->id, bundle.id))
        return std::unexpected("commands.summon.failed");
    return actor;
}

std::expected<contracts::SummonEntity, std::string_view> crystal_summon(
        const contracts::VersionBundle& bundle, contracts::DimensionId level, contracts::Vec3 source,
        std::span<const std::string_view> coordinates, std::string_view literal) {
    if (!bundle.rules || bundle.rules->id != contracts::portal_rules ||
        !contracts::valid_dimension(static_cast<std::uint8_t>(level)))
        return std::unexpected("commands.summon.failed");
    const auto point = summon_arguments::position(coordinates, source);
    if (!point || (!literal.empty() && coordinates.empty())) return std::unexpected("command.unknown.argument");
    if (!contracts::within_border(*point) || !gameplay::entity_level(bundle, bundle.shape(level), point->y))
        return std::unexpected("commands.summon.invalidPosition");
    contracts::SummonEntity actor{"minecraft:end_crystal", *point, {}};
    auto& gem = actor.crystal.emplace();
    if (literal.empty()) return actor;
    const bool modern = bundle.protocol == 772;
    const auto input = server::storage_literal(literal, modern);
    constexpr auto invalid = std::unexpected(std::string_view{"command.unknown.argument"});
    if (!input || input->type() != TagType::compound) return invalid;
    for (std::size_t i = 0; i < input->keys().size(); ++i) {
        const auto& key = input->keys()[i];
        const auto& field = input->items()[i];
        if (key == "Invulnerable") {
            if (!flag(field, gem.invulnerable)) return invalid;
        } else if (key == "ShowBottom") {
            if (!flag(field, gem.bottom)) return invalid;
        } else if (key == "beam_target") {
            if (field.type() != TagType::int_array || field.array().size() != 3) return invalid;
            const auto& a = field.array();
            gem.beam = BlockPos{static_cast<int>(a[0]), static_cast<int>(a[1]), static_cast<int>(a[2])};
        } else if (key == "Motion") {
            std::array<double, 3> v{};
            if (!numbers(field, modern, TagType::double_, v)) return invalid;
            for (auto& part : v) if (std::abs(part) > 10) part = 0;
            actor.velocity = {v[0], v[1], v[2]};
        } else if (key == "Rotation") {
            std::array<double, 2> angles{};
            if (!numbers(field, modern, TagType::float_, angles)) return invalid;
            for (auto angle : angles) if (std::abs(angle) > std::numeric_limits<float>::max()) return invalid;
            gem.yaw = std::fmod(static_cast<float>(angles[0]), 360.f);
            gem.pitch = std::clamp(std::fmod(static_cast<float>(angles[1]), 360.f), -90.f, 90.f);
        } else return invalid;
    }
    if (!gem.valid()) return invalid;
    return actor;
}

std::expected<contracts::SummonEntity, std::string_view> exhibit_summon(
        const contracts::VersionBundle& bundle, const server::Wire& wire, std::string_view type,
        contracts::DimensionId level, contracts::Vec3 source, std::span<const std::string_view> coordinates,
        std::string_view literal) {
    const auto kind = contracts::exhibit_type(type);
    if (!kind || !bundle.rules || bundle.rules->id != contracts::portal_rules ||
        !contracts::valid_dimension(static_cast<std::uint8_t>(level)))
        return std::unexpected("commands.summon.failed");
    const auto point = summon_arguments::position(coordinates,source);
    constexpr auto invalid = std::unexpected(std::string_view{"command.unknown.argument"});
    if (!point || (!literal.empty() && coordinates.empty())) return invalid;
    if (!contracts::within_border(*point) || !gameplay::entity_level(bundle, bundle.shape(level), point->y))
        return std::unexpected("commands.summon.invalidPosition");
    contracts::SummonEntity actor{std::string(exhibit_types[std::to_underlying(*kind)]),*point,{}};
    auto& entry = actor.exhibit.emplace();
    auto& d = entry.object;
    if (*kind == ExhibitType::interaction) d.width = d.height = 1.f;
    if (literal.empty()) return actor;
    const bool modern = bundle.protocol == 772;
    const auto input = server::storage_literal(literal,modern);
    if (!input || input->type() != TagType::compound) return invalid;
    const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
    if (!tables) return invalid;
    server::nested_argument::Components reader{*tables,wire.components(),wire.component_context()};
    const server::exhibit_data::StackReader load = [&](const Tag& t) { return reader.stack(t); };
    for (std::size_t i = 0; i < input->keys().size(); ++i) {
        const auto& key = input->keys()[i];
        const auto& field = input->items()[i];
        if (key == "Tags") {
            if (!mob_summon::labels(field,entry.tags)) return invalid;
        } else if (key == "Fire") {
            if (field.type() < TagType::byte_ || field.type() > TagType::long_ ||
                field.integer() < INT16_MIN || field.integer() > INT16_MAX) return invalid;
            actor.fire = static_cast<std::int32_t>(field.integer());
        } else if (key == "Motion") {
            std::array<double,3> v{};
            if (!numbers(field,modern,TagType::double_,v)) return invalid;
            for (auto& part : v) if (std::abs(part) > 10) part = 0;
            actor.velocity = {v[0],v[1],v[2]};
        } else if (key == "Rotation") {
            std::array<double,2> angles{};
            if (!numbers(field,modern,TagType::float_,angles)) return invalid;
            d.yaw = static_cast<float>(std::fmod(angles[0],360.));
            d.pitch = static_cast<float>(std::clamp(std::fmod(angles[1],360.),-90.,90.));
        } else if (!server::exhibit_data::field(d,*kind,bundle,key,field,load)) return invalid;
    }
    if (!d.valid(*kind)) return invalid;
    return actor;
}

std::expected<contracts::SummonEntity, std::string_view> wall_summon(
        const contracts::VersionBundle& bundle, const server::Wire& wire, std::string_view type,
        contracts::DimensionId level, contracts::Vec3 source, std::span<const std::string_view> coordinates,
        std::string_view literal) {
    if (type.starts_with("minecraft:")) type.remove_prefix(10);
    const bool art = type == "painting";
    if (!bundle.rules || bundle.rules->id != contracts::portal_rules ||
        !contracts::valid_dimension(static_cast<std::uint8_t>(level)) ||
        (!art && type != "item_frame" && type != "glow_item_frame"))
        return std::unexpected("commands.summon.failed");
    const auto point = summon_arguments::position(coordinates,source);
    constexpr auto invalid = std::unexpected(std::string_view{"command.unknown.argument"});
    if (!point || (!literal.empty() && coordinates.empty())) return invalid;
    if (!contracts::within_border(*point) || !gameplay::entity_level(bundle, bundle.shape(level), point->y))
        return std::unexpected("commands.summon.invalidPosition");
    contracts::SummonEntity actor{"minecraft:"+std::string(type),*point,{}};
    auto& mount = actor.hanging.emplace();
    auto& d = mount.object;
    d.cell = block_of(*point);
    d.face = art ? Direction::south : Direction::down;
    if (literal.empty()) return actor;
    const auto input = server::storage_literal(literal,bundle.protocol == 772);
    if (!input || input->type() != TagType::compound) return invalid;
    for (std::size_t i = 0; i < input->keys().size(); ++i) {
        const auto& key = input->keys()[i];
        const auto& field = input->items()[i];
        const bool integer = field.type() >= TagType::byte_ && field.type() <= TagType::long_;
        if (key == "Invulnerable") {
            if (!flag(field,d.invulnerable)) return invalid;
        } else if (key == "Silent") {
            if (!flag(field,d.silent)) return invalid;
        } else if (key == "NoGravity") {
            if (!flag(field,d.no_gravity)) return invalid;
        } else if (!art && key == "NoAI") {
            // progress/interaction_items summons both frame types with this mob flag.
            bool ignored{};
            if (!flag(field,ignored)) return invalid;
        } else if (key == "Glowing") {
            if (!flag(field,d.glowing)) return invalid;
        } else if (key == "Tags") {
            if (!mob_summon::labels(field,mount.tags)) return invalid;
        } else if (key == "Fire") {
            if (!integer || field.integer() < INT16_MIN || field.integer() > INT16_MAX) return invalid;
            actor.fire = static_cast<std::int32_t>(field.integer());
        } else if (art && key == "variant") {
            if (field.type() != TagType::string) return invalid;
            const auto& context = wire.component_context();
            if (!context.painting) return invalid;
            d.hang(context.painting(field.text()));
        } else if (art && key == "facing") {
            constexpr Direction faces[]{Direction::south,Direction::west,Direction::north,Direction::east};
            if (!integer || field.integer() < 0 || field.integer() > 3) return invalid;
            d.face = faces[field.integer()];
        } else if (!art && key == "Facing") {
            if (!integer || field.integer() < 0 || field.integer() > 5) return invalid;
            d.face = static_cast<Direction>(field.integer());
        } else if (!art && key == "Item") {
            const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
            if (!tables) return invalid;
            server::nested_argument::Components reader{*tables,wire.components(),wire.component_context()};
            const auto value = reader.stack(field);
            if (!value || value->empty()) return invalid;
            d.item = *value;
            d.item.count = 1;
        } else if (!art && key == "ItemRotation") {
            if (!integer || field.integer() < 0 || field.integer() > INT8_MAX) return invalid;
            d.rotation = static_cast<std::uint8_t>(field.integer()%8);
        } else if (!art && key == "ItemDropChance") {
            if (field.type() == TagType::float_ || field.type() == TagType::double_)
                d.chance = static_cast<float>(field.real());
            else if (integer) d.chance = static_cast<float>(field.integer());
            else return invalid;
        } else if (!art && key == "Fixed") {
            if (!flag(field,d.fixed)) return invalid;
        } else if (!art && key == "Invisible") {
            if (!flag(field,d.invisible)) return invalid;
        } else return invalid;
    }
    if (!d.valid(art)) return invalid;
    return actor;
}

static std::expected<contracts::SummonEntity, std::string_view> stationary_summon(
        const contracts::VersionBundle& bundle, const server::Wire* wire, contracts::DimensionId level, contracts::Vec3 source,
        std::span<const std::string_view> coordinates, std::string_view literal, bool eye = false) {
    if (!bundle.rules || bundle.rules->id != contracts::portal_rules ||
        !contracts::valid_dimension(static_cast<std::uint8_t>(level)))
        return std::unexpected("commands.summon.failed");
    const auto point = summon_arguments::position(coordinates, source);
    if (!point || (!literal.empty() && coordinates.empty())) return std::unexpected("command.unknown.argument");
    if (!contracts::within_border(*point) || !gameplay::entity_level(bundle, bundle.shape(level), point->y))
        return std::unexpected("commands.summon.invalidPosition");
    contracts::SummonEntity actor{wire ? "minecraft:ominous_item_spawner" : "minecraft:evoker_fangs", *point, {}};
    if (eye) {
        actor.type = "minecraft:eye_of_ender";
        actor.eye.emplace();
    } else if (wire) actor.ominous_item.emplace();
    else actor.fangs.emplace();
    if (literal.empty()) return actor;
    const bool modern = bundle.protocol == 772;
    const auto input = server::storage_literal(literal, modern);
    constexpr auto invalid = std::unexpected(std::string_view{"command.unknown.argument"});
    if (!input || input->type() != TagType::compound) return invalid;
    const auto parse = [&](auto& body) -> bool {
        for (std::size_t i = 0; i < input->keys().size(); ++i) {
            const auto& key = input->keys()[i];
            const auto& field = input->items()[i];
            if (key == "Invulnerable") {
                if (!flag(field, body.invulnerable)) return false;
            } else if (key == "Silent") {
                if (!flag(field, body.silent)) return false;
            } else if (key == "NoGravity") {
                if (!flag(field, body.no_gravity)) return false;
            } else if (key == "OnGround") {
                if (!flag(field, body.on_ground)) return false;
            } else if (key == "Glowing") {
                if (!flag(field, body.glowing)) return false;
            } else if (key == "Tags") {
                if (!mob_summon::labels(field, body.tags)) return false;
            } else if ((wire && !eye && key == "spawn_item_after_ticks") || key == "Fire") {
                if (field.type() < TagType::byte_ || field.type() > TagType::long_) return false;
                if (key == "Fire") {
                    if (field.integer() < INT16_MIN || field.integer() > INT16_MAX) return false;
                    actor.fire = static_cast<std::int32_t>(field.integer());
                } else actor.ominous_item->after = field.integer();
            } else if (!wire && key == "Warmup") {
                if (field.type() < TagType::byte_ || field.type() > TagType::long_ ||
                    field.integer() < INT32_MIN || field.integer() > INT32_MAX) return false;
                actor.fangs->warmup = static_cast<std::int32_t>(field.integer());
            } else if (!wire && key == "Owner") {
                if (field.type() != TagType::int_array || field.array().size() != 4) return false;
                const auto half = [&](unsigned offset) {
                    return (std::uint64_t{static_cast<std::uint32_t>(field.array()[offset])} << 32) |
                           static_cast<std::uint32_t>(field.array()[offset + 1]);
                };
                actor.fangs->owner = {half(0), half(2)};
                if (actor.fangs->owner == contracts::PlayerKey{}) return false;
            } else if (wire && key == (eye ? "Item" : "item")) {
                const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
                if (!tables) return false;
                server::nested_argument::Components reader{*tables, wire->components(), wire->component_context()};
                const auto value = reader.stack(field);
                if (!value) return false;
                if (eye) {
                    actor.eye->item = *value;
                    actor.eye->item.count = 1;
                } else actor.ominous_item->item = *value;
            } else if (key == "Motion") {
                std::array<double, 3> v{};
                if (!numbers(field, modern, TagType::double_, v)) return false;
                for (auto& part : v) if (std::abs(part) > 10) part = 0;
                actor.velocity = {v[0], v[1], v[2]};
            } else if (key == "Rotation") {
                std::array<double, 2> angles{};
                if (!numbers(field, modern, TagType::float_, angles)) return false;
                for (auto angle : angles) if (std::abs(angle) > std::numeric_limits<float>::max()) return false;
                body.yaw = std::fmod(static_cast<float>(angles[0]), 360.f);
                body.pitch = std::clamp(std::fmod(static_cast<float>(angles[1]), 360.f), -90.f, 90.f);
            } else return false;
        }
        return body.valid();
    };
    if (!(eye ? parse(*actor.eye) : wire ? parse(*actor.ominous_item) : parse(*actor.fangs))) return invalid;
    return actor;
}

std::expected<contracts::SummonEntity, std::string_view> eye_summon(
        const contracts::VersionBundle& bundle, const server::Wire& wire, contracts::DimensionId level, contracts::Vec3 source,
        std::span<const std::string_view> coordinates, std::string_view literal) {
    return stationary_summon(bundle, &wire, level, source, coordinates, literal, true);
}

std::expected<contracts::SummonEntity, std::string_view> ominous_item_summon(
        const contracts::VersionBundle& bundle, const server::Wire& wire, contracts::DimensionId level, contracts::Vec3 source,
        std::span<const std::string_view> coordinates, std::string_view literal) {
    return stationary_summon(bundle, &wire, level, source, coordinates, literal);
}

std::expected<contracts::SummonEntity, std::string_view> fang_summon(
        const contracts::VersionBundle& bundle, contracts::DimensionId level, contracts::Vec3 source,
        std::span<const std::string_view> coordinates, std::string_view literal) {
    return stationary_summon(bundle, nullptr, level, source, coordinates, literal);
}

std::expected<contracts::SummonEntity, std::string_view> dragon_summon(
        const contracts::VersionBundle& bundle, contracts::DimensionId level, contracts::Vec3 source,
        std::span<const std::string_view> coordinates, std::string_view literal) {
    if (!bundle.rules || bundle.rules->id != contracts::portal_rules ||
        !contracts::valid_dimension(static_cast<std::uint8_t>(level)))
        return std::unexpected("commands.summon.failed");
    const auto point = summon_arguments::position(coordinates, source);
    if (!point || (!literal.empty() && coordinates.empty())) return std::unexpected("command.unknown.argument");
    if (!contracts::within_border(*point) || !gameplay::entity_level(bundle, bundle.shape(level), point->y))
        return std::unexpected("commands.summon.invalidPosition");
    contracts::SummonEntity actor{"minecraft:ender_dragon", *point, {}};
    auto& dragon = actor.dragon.emplace();
    if (literal.empty()) return actor;
    const bool modern = bundle.protocol == 772;
    const auto input = server::storage_literal(literal, modern);
    constexpr auto invalid = std::unexpected(std::string_view{"command.unknown.argument"});
    if (!input || input->type() != TagType::compound) return invalid;
    for (std::size_t i = 0; i < input->keys().size(); ++i) {
        const auto& key = input->keys()[i];
        const auto& field = input->items()[i];
        if (key == "Invulnerable") {
            if (!flag(field, dragon.invulnerable)) return invalid;
        } else if (key == "Silent") {
            if (!flag(field, dragon.silent)) return invalid;
        } else if (key == "NoAI") {
            if (!flag(field, dragon.no_ai)) return invalid;
        } else if (key == "DragonPhase") {
            if (field.type() < TagType::byte_ || field.type() > TagType::long_ ||
                field.integer() < 0 || field.integer() > 10) return invalid;
            dragon.phase = static_cast<std::uint8_t>(field.integer());
        } else if (key == "Health") {
            if (field.type() < TagType::byte_ || field.type() > TagType::double_) return invalid;
            const auto hp = field.type() >= TagType::float_ ? field.real() : static_cast<double>(field.integer());
            if (!std::isfinite(hp) || hp <= 0) return invalid;
            dragon.health = static_cast<float>(std::min(hp, 200.));
        } else if (key == "Motion") {
            std::array<double, 3> v{};
            if (!numbers(field, modern, TagType::double_, v)) return invalid;
            for (auto& part : v) if (std::abs(part) > 10) part = 0;
            actor.velocity = {v[0], v[1], v[2]};
        } else if (key == "Rotation") {
            std::array<double, 2> angles{};
            if (!numbers(field, modern, TagType::float_, angles)) return invalid;
            for (auto angle : angles) if (std::abs(angle) > std::numeric_limits<float>::max()) return invalid;
            dragon.yaw = std::fmod(static_cast<float>(angles[0]), 360.f);
            dragon.pitch = std::clamp(std::fmod(static_cast<float>(angles[1]), 360.f), -90.f, 90.f);
        } else return invalid;
    }
    if (!dragon.valid()) return invalid;
    return actor;
}


std::expected<contracts::SummonEntity, std::string_view> cart_summon(
        const contracts::VersionBundle& bundle, const server::Wire& wire, std::string_view type,
        contracts::DimensionId level, contracts::Vec3 source,
        std::span<const std::string_view> coordinates, std::string_view literal) {
    using namespace server::cart_data;
    const auto boat = vessel_id(type);
    const auto kind = std::ranges::find(contracts::chest_boat_types, boat) != contracts::chest_boat_types.end()
                    ? gameplay::CartType::chest : server::cart_data::type(type);
    if (!bundle.rules || bundle.rules->id != contracts::portal_rules ||
        (boat.empty() && kind == gameplay::CartType::passenger) ||
        !contracts::valid_dimension(static_cast<std::uint8_t>(level)))
        return std::unexpected("commands.summon.failed");
    const auto point = summon_arguments::position(coordinates, source);
    if (!point || (!literal.empty() && coordinates.empty())) return std::unexpected("command.unknown.argument");
    if (!contracts::within_border(*point) || !gameplay::entity_level(bundle, bundle.shape(level), point->y))
        return std::unexpected("commands.summon.invalidPosition");
    contracts::SummonEntity actor{std::string(boat.empty() ? id(kind) : boat), *point, {}};
    contracts::CartSummon cart;
    if (!boat.empty()) actor.boat.emplace();
    const bool modern = bundle.protocol == 772;
    const auto input = server::storage_literal(literal.empty() ? "{}" : literal, modern);
    constexpr auto invalid = std::unexpected(std::string_view{"command.unknown.argument"});
    if (!input || input->type() != TagType::compound) return invalid;
    for (std::size_t i = 0; i < input->keys().size(); ++i) {
        const auto& key = input->keys()[i];
        if (key == "Motion") {
            std::array<double, 3> v{};
            if (!numbers(input->items()[i], modern, TagType::double_, v)) return invalid;
            for (auto& value : v) if (std::abs(value) > 10.) value = 0;
            actor.velocity = {v[0], v[1], v[2]};
            continue;
        }
        if (key == "Items" || key == "CustomName" || key == "LootTable" || key == "LootTableSeed") continue;
        if (actor.boat) {
            auto& h = *actor.boat;
            const auto& value = input->items()[i];
            if (key == "Rotation") {
                std::array<double, 2> angles{};
                if (!numbers(value, modern, TagType::float_, angles)) return invalid;
                h.yaw = static_cast<float>(std::fmod(angles[0], 360.));
                h.pitch = static_cast<float>(std::clamp(angles[1], -90., 90.));
                continue;
            }
            auto* bit = key == "CustomNameVisible" ? &h.name_visible : key == "OnGround" ? &h.on_ground :
                        key == "Silent" ? &h.silent : key == "NoGravity" ? &h.no_gravity :
                        key == "Glowing" ? &h.glowing : key == "Invulnerable" ? &h.invulnerable : nullptr;
            if (!bit || !flag(value, *bit)) return invalid;
            continue;
        }
        if (key == "Enabled" || device_key(kind, key)) continue;
        if (kind == gameplay::CartType::spawner &&
            (key == "SpawnData" || key == "SpawnPotentials" ||
             std::ranges::any_of(timing, [&](const Field& field) { return key == field.first; }))) continue;
        return invalid;
    }
    const auto* tables = protocol::ContentTables::for_protocol(wire.protocol());
    if (!tables) return invalid;
    server::nested_argument::Components reader{*tables, wire.components(), wire.component_context()};
    if (!load(cart, kind, *input, bundle.protocol, [&](const Tag& value) { return reader.stack(value); },
              [&](const Tag& value) -> std::optional<contracts::ComponentPatch> {
                  constexpr auto name = gameplay::AnimalName::custom_name;
                  auto text = server::item_metadata::text_value(wire.components(), name, value, wire.component_context());
                  if (!text) return {};
                  return contracts::ComponentPatch::make(wire.protocol(), {{name, std::move(*text)}}, {}, {});
              })) return invalid;
    if (auto* card = std::get_if<contracts::CommandCart>(&cart.device); card && !card->program->command.empty()) {
        // A new command is installed after the summon data has been
        // loaded. Replacing the initially empty command clears its count.
        auto memory = *card->program;
        memory.success = 0;
        card->program = contracts::CommandRecord(std::move(memory));
    }
    if (actor.boat) {
        actor.boat->slots = std::move(cart.slots);
        actor.boat->loot = std::move(cart.loot);
        actor.boat->name = std::move(cart.name);
        if (!actor.boat->valid(actor.type)) return invalid;
    } else actor.cart = std::move(cart);
    return actor;
}
} // namespace circuit::view
