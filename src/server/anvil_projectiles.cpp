// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_projectiles.hpp"
#include "anvil_tags.hpp"
#include "exhibit_data.hpp"
#include "splash_effects.hpp"
#include <bit>
#include "storage_order.hpp"
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <array>

namespace circuit::server::anvil::projectiles {
namespace {
using gameplay::Entity;
using gameplay::EntityKind;
using contracts::VersionBundle;
using contracts::DimensionId;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

struct Throwable {
    EntityKind kind;
    std::string_view id;
    std::uint16_t item;
};
constexpr std::array throws{
    Throwable{EntityKind::snowball, "minecraft:snowball", gameplay::items::snowball},
    Throwable{EntityKind::egg, "minecraft:egg", gameplay::items::egg},
    Throwable{EntityKind::experience_bottle, "minecraft:experience_bottle", gameplay::items::experience_bottle},
    Throwable{EntityKind::ender_pearl, "minecraft:ender_pearl", gameplay::items::ender_pearl},
    Throwable{EntityKind::splash, "minecraft:splash_potion", gameplay::items::splash_potion},
    Throwable{EntityKind::splash, "minecraft:lingering_potion", gameplay::items::lingering_potion}
};

auto throwable_type(std::string_view id) {
    // Write the version's canonical entity ID below. The final round-trip
    // comparison rejects an ID borrowed from the other release.
    return std::ranges::find(throws, id == "minecraft:potion" ? "minecraft:splash_potion" : id, &Throwable::id);
}

auto& thrown(auto& e) {
    if (e.kind == EntityKind::splash) return e.splash().thrown;
    if (e.kind == EntityKind::egg) return e.egg().thrown;
    if (e.kind == EntityKind::ender_pearl) return e.ender_pearl().thrown;
    if (e.kind == EntityKind::experience_bottle) return e.experience_bottle().thrown;
    return e.snowball().thrown;
}

Tag uuid(std::uint64_t hi, std::uint64_t lo) {
    return Tag::int_array({static_cast<std::int32_t>(hi >> 32), static_cast<std::int32_t>(hi),
                           static_cast<std::int32_t>(lo >> 32), static_cast<std::int32_t>(lo)});
}

Tag vector(contracts::Vec3 point) {
    auto list = Tag::list(TagType::double_);
    for (auto value : {point.x, point.y, point.z}) list.push(Tag::double_(value));
    return list;
}

std::optional<contracts::Vec3> vector(const Tag* data) {
    if (!data || data->type() != TagType::list || data->element() != TagType::double_ || data->items().size() != 3)
        return {};
    const auto& part = data->items();
    return contracts::Vec3{part[0].real(), part[1].real(), part[2].real()};
}

// The stack codec checks each complete burst. The flight payload also
// caches their count for damage. A conflicting count cannot be exported.
std::size_t bursts(const Tag& item) {
    const auto* parts = item.find("components");
    const auto* rocket = parts ? parts->find("minecraft:fireworks") : nullptr;
    const auto* list = rocket ? rocket->find("explosions") : nullptr;
    return list ? list->items().size() : 0;
}

// Command-applied Power and Punch can also be present on a crossbow.
// Their levels are cached on the shot, unlike its current piercing level.
std::int64_t enchantment(const Tag& weapon, const VersionBundle& bundle, std::string_view key) {
    const auto* parts = weapon.find("components");
    const auto* levels = parts ? parts->find("minecraft:enchantments") : nullptr;
    if (levels && bundle.protocol == 769) levels = levels->find("levels");
    const auto* value = levels ? levels->find(key) : nullptr;
    return value ? value->integer() : 0;
}

std::optional<Tag> stack(const Stacks& stacks, const contracts::ItemStack& value) {
    auto saved = stacks.save(value);
    if (!saved || stacks.load(*saved) != value) return {};
    return saved;
}

void ammunition(Tag& actor, const VersionBundle& bundle, Tag item) {
    // In 1.21.8 these projectiles also store the carried item's custom
    // compound on the entity. A different compound fails the full readback.
    if (bundle.protocol == 772) {
        const auto* parts = item.find("components");
        const auto* data = parts ? parts->find("minecraft:custom_data") : nullptr;
        if (data && data->type() == TagType::compound && !data->keys().empty()) actor.set("data", *data);
    }
    actor.set("item", std::move(item));
}

bool save_impact(Tag& actor, gameplay::BlockState impact, const Projection& fields) {
    auto state = fields.block(impact);
    if (!state) return false;
    actor.set("inBlockState", std::move(*state));
    return true;
}

bool read_impact(const Tag& actor, gameplay::BlockState& impact, const Stacks& stacks) {
    const auto* block = actor.find("inBlockState");
    if (!block) return true;
    if (block->type() != TagType::compound) return false;
    const auto state = stacks.block(*block);
    if (!state || state->is_air() || state->is_unloaded()) return false;
    impact = *state;
    return true;
}

Tag header(const Entity& e, const VersionBundle& bundle, std::string name, float yaw, float pitch,
           contracts::PlayerKey owner, bool left, bool launched) {
    auto out = Tag::compound();
    out.set("id", Tag::string(std::move(name)));
    out.set("UUID", uuid(e.uuid.high, e.uuid.low));
    out.set("Pos", vector(e.position));
    out.set("Motion", vector(e.velocity));
    auto rotation = Tag::list(TagType::float_);
    rotation.push(Tag::float_(yaw));
    rotation.push(Tag::float_(pitch));
    out.set("Rotation", std::move(rotation));
    out.set("OnGround", Tag::boolean(e.on_ground));
    if (bundle.protocol == 769) out.set("FallDistance", Tag::float_(static_cast<float>(e.fall_distance)));
    else out.set("fall_distance", Tag::double_(e.fall_distance));
    out.set("Air", Tag::short_(gameplay::damage::max_air));
    out.set("Fire", Tag::short_(bundle.protocol == 769 ? -1 : 0));
    out.set("PortalCooldown", Tag::int_(0));
    out.set("Invulnerable", Tag::boolean(false));
    if (owner != contracts::PlayerKey{}) out.set("Owner", uuid(owner.hi, owner.lo));
    if (left) out.set("LeftOwner", Tag::boolean(true));
    if (e.kind != EntityKind::area_effect_cloud && e.kind != EntityKind::ominous_item_spawner &&
        e.kind != EntityKind::evoker_fangs && !e.hanging() && !e.exhibition() && e.kind != EntityKind::eye_of_ender)
        out.set("HasBeenShot", Tag::boolean(launched));
    write_entity_tags(out, e.exhibition() ? e.exhibit().tags : e.hanging() ? e.wall().tags : e.kind == EntityKind::evoker_fangs ? e.fangs().tags :
                      e.kind == EntityKind::eye_of_ender ? e.eye().tags :
                      e.kind == EntityKind::ominous_item_spawner ? e.ominous_item().tags : e.projectile_tags());
    return out;
}
} // namespace

bool extended_throw(const Tag& source) {
    const auto* id = source.find("id");
    if (!id || id->type() != TagType::string) return false;
    const auto type = throwable_type(id->text());
    return type != throws.end() && (type->kind != EntityKind::snowball || source.find("HasBeenShot") || source.find("Tags"));
}

bool extended_throw(const Entity& e) {
    return std::ranges::find(throws, e.kind, &Throwable::kind) != throws.end() &&
           (e.kind != EntityKind::snowball || (e.matches_kind() && e.snowball().thrown));
}

bool supported(const Entity& e, const VersionBundle& bundle, DimensionId level) {
    const auto& shape = bundle.shape(level);
    const auto floor = shape.min_y - 131072.0;
    const auto ceiling = shape.min_y + shape.height + 4096.0;
    if (!bundle.rules || bundle.rules->id != contracts::portal_rules || (bundle.protocol != 769 && bundle.protocol != 772) ||
        !e.id.value || e.uuid == entity::Uuid{} || !e.seeded || e.own_random > gameplay::LevelRandom::mask ||
        !contracts::within_border(e.position) || e.position.y < floor || e.position.y >= ceiling + e.rocket_ascent() ||
        !gameplay::valid_velocity(e.velocity) || !(e.fall_distance >= 0 && e.fall_distance <= ceiling - floor) ||
        (bundle.protocol == 769 && static_cast<float>(e.fall_distance) != e.fall_distance) ||
        e.returns || e.contact.present() || e.frozen_ticks || e.air != gameplay::damage::max_air ||
        e.piston_tick || e.piston_push != contracts::Vec3{} || gameplay::entity_payload_fault(e)) return false;
    if (e.kind == EntityKind::eye_of_ender) return e.supports_eye(bundle);
    if (e.kind == EntityKind::ominous_item_spawner) return e.supports_ominous_item(bundle);
    if (e.kind == EntityKind::evoker_fangs) return e.fangs().valid();
    if (e.hanging()) return e.supports_hanging(bundle);
    if (e.exhibition()) return e.supports_exhibit(bundle);
    if (e.directional_projectile()) return e.supports_fireball(bundle);
    if (e.kind == EntityKind::area_effect_cloud) {
        const auto& c = e.area_cloud();
        return (c.dragon_breath() || (c.lingering() && e.supports_splash(bundle))) &&
               c.valid() && e.velocity == contracts::Vec3{} && !e.on_ground &&
               e.fall_distance == 0;
    }
    if (extended_throw(e)) {
        const auto& flight = thrown(e);
        // Only the lingering player throw retains HasBeenShot. Anvil
        // has no independent bit for the previous tick's water drag.
        const bool cast = e.throwable_caster() != entity::Uuid{};
        const bool lingering = e.kind == EntityKind::splash && e.splash().lingering;
        if (!flight || (!cast && !lingering && !flight->ownerless) ||
            (e.kind == EntityKind::splash && e.splash().in_water) ||
            (e.kind == EntityKind::ender_pearl && e.ender_pearl().in_water) ||
            (e.kind == EntityKind::experience_bottle && e.experience_bottle().in_water)) return false;
        return e.supports_snowball(bundle) && e.supports_pearl(bundle) &&
               e.supports_egg(bundle) && e.supports_bottle(bundle) && e.supports_splash(bundle);
    }
    if (e.kind == EntityKind::firework_rocket) return e.supports_rocket(bundle);
    if (e.kind == EntityKind::trident) {
        const auto& t = e.trident();
        // An absent Owner is unambiguous in all three pickup modes.
        // When present, its kind must be recoverable from pickup alone.
        return e.supports_trident(bundle) && !t.returning && t.fire >= (bundle.protocol == 769 ? -1 : 0) &&
               (t.ownerless || ((t.mob_owner != entity::Uuid{}) == (t.pickup == 0)));
    }
    if (e.kind != EntityKind::arrow || !e.arrow().shot) return false;
    const auto& a = e.arrow();
    const auto& shot = *a.shot;
    // Legacy saves lack the launch flag and impact history. A block
    // placed around an arrow makes it stick without a direct impact.
    // The official actor has no lists of targets already pierced.
    // Rain can leave the 769 default Fire value on the live arrow.
    if (!shot.has_origin || a.fire < (bundle.protocol == 769 ? -1 : 0) || (!a.in_ground && a.life) ||
        (a.in_ground && !a.life && shot.last_impact == gameplay::BlockState{}) ||
        !shot.pierced.empty() || !shot.pierced_players.empty()) return false;
    return e.supports_crossbow(bundle, 0);
}

namespace {
// Both forms use the dragon breath particle and a single Instant
// Damage II dose. The radius is saved at its current float precision,
// including after bottling. Reapplication guards are runtime-only.
Tag dragon_cloud(const Entity& e, const VersionBundle& bundle) {
    const auto& c = e.area_cloud();
    const auto owner = c.dragon_owner;
    auto out = header(e, bundle, "minecraft:area_effect_cloud", 0.f, 0.f, {owner.high, owner.low}, false, false);
    out.set("Age", Tag::int_(c.age));
    out.set("Duration", Tag::int_(static_cast<int>(c.lifetime() - c.wait_ticks())));
    out.set("WaitTime", Tag::int_(static_cast<int>(c.wait_ticks())));
    out.set("ReapplicationDelay", Tag::int_(gameplay::AreaCloudPayload::cooldown));
    out.set("DurationOnUse", Tag::int_(0));
    out.set("Radius", Tag::float_(c.radius));
    out.set("RadiusOnUse", Tag::float_(0.f));
    out.set("RadiusPerTick", Tag::float_(c.dragon_mode == gameplay::DragonCloud::impact ? 4.f / 600.f : 0.f));
    auto particle = Tag::compound();
    particle.set("type", Tag::string("minecraft:dragon_breath"));
    out.set(bundle.protocol == 769 ? "Particle" : "custom_particle", std::move(particle));
    if (bundle.protocol == 772) out.set("potion_duration_scale", Tag::float_(.25f));
    auto effect = Tag::compound();
    effect.set("duration", Tag::int_(1));
    effect.set("show_icon", Tag::boolean(true));
    effect.set("amplifier", Tag::byte(1));
    effect.set("id", Tag::string("minecraft:instant_damage"));
    auto effects = Tag::list(TagType::compound);
    effects.push(std::move(effect));
    auto contents = Tag::compound();
    contents.set("custom_effects", std::move(effects));
    out.set("potion_contents", std::move(contents));
    return out;
}

std::optional<Tag> potion_cloud(const Entity& e, const VersionBundle& bundle, const Projection& fields) {
    const auto& cloud = e.area_cloud();
    const auto& dose = cloud.potion.read();
    const auto* codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
    if (!codec) return {};
    const auto resolved = thrown_effects(*codec, dose.potion, true);
    if (!resolved || resolved->cloud_item != dose.potion || (resolved->color | 0xff000000U) != dose.color) return {};
    const auto saved = fields.item(dose.potion);
    const auto* components = saved ? saved->find("components") : nullptr;
    const auto* contents = components ? components->find("minecraft:potion_contents") : nullptr;
    if (!contents || contents->type() != TagType::compound) return {};
    auto out = header(e, bundle, "minecraft:area_effect_cloud", 0.f, 0.f, dose.owner, false, false);
    out.set("Age", Tag::int_(cloud.age));
    out.set("Duration", Tag::int_(600));
    out.set("WaitTime", Tag::int_(gameplay::AreaCloudPayload::wait));
    out.set("ReapplicationDelay", Tag::int_(gameplay::AreaCloudPayload::cooldown));
    out.set("DurationOnUse", Tag::int_(0));
    out.set("Radius", Tag::float_(cloud.radius));
    out.set("RadiusOnUse", Tag::float_(gameplay::AreaCloudPayload::on_use));
    out.set("RadiusPerTick", Tag::float_(gameplay::AreaCloudPayload::potion_decay));
    out.set("potion_contents", *contents);
    if (bundle.protocol == 769) {
        auto particle = Tag::compound();
        particle.set("type", Tag::string("minecraft:entity_effect"));
        particle.set("color", Tag::int_(std::bit_cast<std::int32_t>(dose.color)));
        out.set("Particle", std::move(particle));
    } else {
        const auto* scale = components->find("minecraft:potion_duration_scale");
        if (scale && scale->type() != TagType::float_) return {};
        if (!scale || scale->real() != 1.) out.set("potion_duration_scale", scale ? *scale : Tag::float_(.25f));
    }
    return out;
}

std::optional<Tag> record(const Entity& e, const VersionBundle& bundle, const Projection& fields) {
    if (e.exhibition()) {
        const auto type = gameplay::exhibit_type(e.kind);
        const auto& d = e.exhibit().object;
        auto out = header(e,bundle,std::string(contracts::exhibit_types[std::to_underlying(type)]),
                          d.yaw,d.pitch,{},false,false);
        out.set("Fire",Tag::short_(e.exhibit().fire));
        if (!exhibit_data::save(out,d,type,bundle.protocol,fields)) return {};
        return out;
    }
    if (e.hanging()) {
        const auto& j = e.wall();
        const auto& d = j.object;
        const bool art = e.kind == EntityKind::painting;
        const auto name = art ? "minecraft:painting" : e.kind == EntityKind::item_frame ?
                          "minecraft:item_frame" : "minecraft:glow_item_frame";
        auto out = header(e,bundle,name,d.yaw(),d.pitch(),{},false,false);
        out.set("Fire", Tag::short_(j.fire));
        out.set("Invulnerable", Tag::boolean(d.invulnerable));
        if (d.no_gravity) out.set("NoGravity", Tag::boolean(true));
        if (d.silent) out.set("Silent", Tag::boolean(true));
        if (d.glowing) out.set("Glowing", Tag::boolean(true));
        if (bundle.protocol == 769) {
            out.set("TileX",Tag::int_(d.cell.x));
            out.set("TileY",Tag::int_(d.cell.y));
            out.set("TileZ",Tag::int_(d.cell.z));
        } else out.set("block_pos",Tag::int_array({d.cell.x,d.cell.y,d.cell.z}));
        if (art) {
            const auto index = d.face == contracts::Direction::south ? 0 : d.face == contracts::Direction::west ? 1 :
                               d.face == contracts::Direction::north ? 2 : 3;
            out.set("facing",Tag::byte(index));
            const auto variant = fields.painting_name ? fields.painting_name(d.painting()) : std::nullopt;
            if (!variant) return {};
            out.set("variant",Tag::string(*variant));
        } else {
            out.set("Facing",Tag::byte(std::to_underlying(d.face)));
            out.set("Fixed",Tag::boolean(d.fixed));
            out.set("Invisible",Tag::boolean(d.invisible));
            if (!d.item.empty()) {
                auto display = fields.item(d.item);
                if (!display) return {};
                out.set("Item",std::move(*display));
            }
            if (!d.item.empty() || bundle.protocol == 772) {
                out.set("ItemRotation",Tag::byte(d.rotation));
                out.set("ItemDropChance",Tag::float_(d.chance));
            }
        }
        return out;
    }
    if (e.kind == EntityKind::evoker_fangs) {
        const auto& j = e.fangs();
        auto out = header(e, bundle, "minecraft:evoker_fangs", j.yaw, j.pitch,
                          {j.owner.high, j.owner.low}, false, false);
        out.set("Warmup", Tag::int_(j.warmup));
        out.set("Fire", Tag::short_(j.fire));
        out.set("Invulnerable", Tag::boolean(j.invulnerable));
        if (j.no_gravity) out.set("NoGravity", Tag::boolean(true));
        if (j.silent) out.set("Silent", Tag::boolean(true));
        if (j.glowing) out.set("Glowing", Tag::boolean(true));
        return out;
    }
    if (e.kind == EntityKind::eye_of_ender) {
        const auto& o = e.eye();
        auto out = header(e, bundle, "minecraft:eye_of_ender", o.yaw, o.pitch, {}, false, false);
        out.set("Fire", Tag::short_(o.fire));
        out.set("Invulnerable", Tag::boolean(o.invulnerable));
        if (o.no_gravity) out.set("NoGravity", Tag::boolean(true));
        if (o.silent) out.set("Silent", Tag::boolean(true));
        if (o.glowing) out.set("Glowing", Tag::boolean(true));
        if (!o.item.empty()) {
            auto item = fields.item(o.item);
            if (!item) return {};
            out.set("Item", std::move(*item));
        }
        return out;
    }
    if (e.kind == EntityKind::ominous_item_spawner) {
        const auto& o = e.ominous_item();
        auto out = header(e, bundle, "minecraft:ominous_item_spawner", o.yaw, o.pitch, {}, false, false);
        out.set("Fire", Tag::short_(o.fire));
        out.set("Invulnerable", Tag::boolean(o.invulnerable));
        if (o.no_gravity) out.set("NoGravity", Tag::boolean(true));
        if (o.silent) out.set("Silent", Tag::boolean(true));
        if (o.glowing) out.set("Glowing", Tag::boolean(true));
        if (!o.item.empty()) {
            auto item = fields.item(o.item);
            if (!item) return {};
            out.set("item", std::move(*item));
        }
        // The public field holds the original delay. Elapsed age is native-only.
        out.set("spawn_item_after_ticks", Tag::long_(o.after));
        return out;
    }
    if (e.kind == EntityKind::area_effect_cloud && e.area_cloud().lingering()) return potion_cloud(e, bundle, fields);
    if (e.kind == EntityKind::area_effect_cloud && e.area_cloud().dragon_breath()) return dragon_cloud(e, bundle);
    if (e.directional_projectile()) {
        const auto& f = e.fireball();
        auto out = header(e, bundle, std::string(gameplay::entity_kind_name(e.kind)), f.yaw, f.pitch,
                          {f.owner.high, f.owner.low}, f.left_owner, f.launched);
        out.set("Fire", Tag::short_(f.fire));
        out.set("Invulnerable", Tag::boolean(f.invulnerable));
        if (f.no_gravity) out.set("NoGravity", Tag::boolean(true));
        if (f.silent) out.set("Silent", Tag::boolean(true));
        if (f.glowing) out.set("Glowing", Tag::boolean(true));
        if (e.kind == EntityKind::shulker_bullet) {
            const auto& g = f.guidance.read();
            if (g.target != contracts::PlayerKey{}) out.set("Target", uuid(g.target.hi, g.target.lo));
            if (g.direction < 6)
                out.set("Dir", bundle.protocol == 769 ? Tag::int_(g.direction) :
                         Tag::byte(static_cast<std::int8_t>(g.direction)));
            out.set("Steps", Tag::int_(g.steps));
            out.set("TXD", Tag::double_(g.delta.x));
            out.set("TYD", Tag::double_(g.delta.y));
            out.set("TZD", Tag::double_(g.delta.z));
        } else if (e.kind != EntityKind::llama_spit) out.set("acceleration_power", Tag::double_(f.acceleration));
        if (e.kind == EntityKind::wither_skull) out.set("dangerous", Tag::boolean(f.power != 0));
        if (e.fireball_family() && e.kind != EntityKind::dragon_fireball) {
            auto item = fields.item(f.item);
            if (!item) return {};
            out.set("Item", std::move(*item));
        }
        if (e.kind == EntityKind::fireball) out.set("ExplosionPower", Tag::byte(static_cast<std::int8_t>(f.power)));
        return out;
    }
    if (const auto type = std::ranges::find(throws, e.kind, &Throwable::kind); type != throws.end()) {
        const auto& flight = *thrown(e);
        const contracts::ItemStack plain{type->item, 1};
        auto item = fields.item(flight.projectile.empty() ? plain : flight.projectile);
        if (!item) return {};
        const auto id = e.kind == EntityKind::splash && bundle.protocol == 769 ? "minecraft:potion" :
                        e.kind == EntityKind::splash && e.splash().lingering ? "minecraft:lingering_potion" : type->id;
        const auto caster = e.throwable_caster();
        const auto source = caster != entity::Uuid{} ? contracts::PlayerKey{caster.high, caster.low} : flight.owner;
        auto out = header(e, bundle, std::string(id), flight.yaw, flight.pitch, source,
                          flight.left_owner, flight.launched);
        if (!flight.launched || flight.extinguished) out.set("Fire", Tag::short_(0));
        out.set("Item", std::move(*item));
        return out;
    }
    if (e.kind == EntityKind::trident) {
        const auto& t = e.trident();
        auto item = fields.item(t.projectile);
        if (!item) return {};
        const auto owner = t.pickup ? t.owner : contracts::PlayerKey{t.mob_owner.high, t.mob_owner.low};
        auto out = header(e, bundle, "minecraft:trident", t.yaw, t.pitch, owner, t.left_owner, t.launched);
        out.set("Fire", Tag::short_(static_cast<std::int16_t>(t.fire)));
        ammunition(out, bundle, std::move(*item));
        out.set("life", Tag::short_(static_cast<std::int16_t>(t.life)));
        out.set("inGround", Tag::boolean(t.in_ground));
        const bool impact = t.last_impact != gameplay::BlockState{};
        if (impact && !save_impact(out, t.last_impact, fields)) return {};
        out.set("crit", Tag::boolean(false));
        out.set("shake", Tag::byte(static_cast<std::int8_t>(t.shake)));
        out.set("pickup", Tag::byte(static_cast<std::int8_t>(t.pickup)));
        out.set("damage", Tag::double_(2.));
        out.set("PierceLevel", Tag::byte(0));
        out.set("SoundEvent", Tag::string(impact ? "minecraft:entity.arrow.hit" : "minecraft:item.trident.hit_ground"));
        out.set("DealtDamage", Tag::boolean(t.dealt_damage));
        return out;
    }
    if (e.kind == EntityKind::arrow) {
        const auto& a = e.arrow();
        const auto& shot = *a.shot;
        std::optional<Tag> weapon;
        if (!shot.weapon.empty()) {
            weapon = fields.item(shot.weapon);
            if (!weapon || shot.power != enchantment(*weapon, bundle, "minecraft:power") ||
                shot.punch != enchantment(*weapon, bundle, "minecraft:punch")) return {};
        }
        const auto& ammo = shot.projectile;
        auto item = fields.item(ammo.empty() ? contracts::ItemStack{gameplay::items::arrow, 1} : ammo);
        if (!item) return {};
        const bool spectral = ammo.item == gameplay::items::spectral_arrow;
        auto out = header(e, bundle, spectral ? "minecraft:spectral_arrow" : "minecraft:arrow",
                          shot.yaw, shot.pitch, shot.owner, shot.left_owner, shot.launched);
        if (spectral) out.set("Duration", Tag::int_(a.spectral_duration));
        if (a.fire || shot.extinguished) out.set("Fire", Tag::short_(static_cast<std::int16_t>(a.fire)));
        if (weapon) out.set("weapon", std::move(*weapon));
        if (shot.ownerless && !shot.copies_data) out.set("item", std::move(*item));
        else ammunition(out, bundle, std::move(*item));
        if (shot.copies_data && !out.find("data")) return {};
        if (!e.arrow_data().empty()) {
            // A faded tipped arrow keeps its actor data. Use the item
            // codec for the standalone compound without changing pickup.
            const auto source = fields.item({gameplay::items::arrow, 1, 0, e.arrow_data()});
            const auto* parts = source ? source->find("components") : nullptr;
            const auto* custom = parts ? parts->find("minecraft:custom_data") : nullptr;
            if (!custom || custom->type() != TagType::compound || custom->keys().empty() || out.find("data")) return {};
            out.set("data", *custom);
        }
        out.set("life", Tag::short_(static_cast<std::int16_t>(a.life)));
        out.set("inGround", Tag::boolean(a.in_ground));
        const bool impact = shot.last_impact != gameplay::BlockState{};
        if ((impact || shot.recorded_air) && !save_impact(out, shot.last_impact, fields)) return {};
        out.set("crit", Tag::boolean(shot.critical));
        out.set("shake", Tag::byte(static_cast<std::int8_t>(shot.shake)));
        out.set("pickup", Tag::byte(shot.pickup_disabled ? 0 : shot.creative_only ? 2 : 1));
        out.set("damage", Tag::double_(e.arrow_damage()));
        out.set("PierceLevel", Tag::byte(static_cast<std::int8_t>(shot.pierce)));
        const bool bolt = shot.weapon.item == gameplay::items::crossbow && !impact;
        out.set("SoundEvent", Tag::string(bolt ? "minecraft:item.crossbow.hit" : "minecraft:entity.arrow.hit"));
        return out;
    }
    const auto& r = e.rocket();
    // Both releases retain the owner, stack, fuse and velocity here.
    // A cold Anvil load resumes free flight even for a handheld boost.
    auto item = fields.item(r.projectile);
    if (!item || bursts(*item) != r.explosions) return {};
    const auto flight = r.flight(bundle.protocol);
    auto out = header(e, bundle, "minecraft:firework_rocket", r.yaw, r.pitch, r.owner, r.left_owner, flight.launched);
    out.set("Fire", Tag::short_(flight.fire));
    out.set("ShotAtAngle", Tag::boolean(r.angled));
    out.set("Life", Tag::int_(r.life));
    out.set("LifeTime", Tag::int_(r.lifetime));
    out.set("FireworksItem", std::move(*item));
    return out;
}

} // namespace

std::optional<Tag> write(const Entity& e, const VersionBundle& bundle, DimensionId level, const Stacks& stacks) {
    if (!supported(e, bundle, level)) return {};
    return record(e, bundle, {
        [&](const contracts::ItemStack& value) { return stack(stacks, value); },
        [&](gameplay::BlockState state) -> std::optional<Tag> {
            auto out = stacks.state(state);
            if (stacks.block(out) != state) return {};
            return out;
        },
        stacks.painting_name
    });
}

std::optional<Record> inspect(const Entity& e, const VersionBundle& bundle, const Projection& fields) {
    if (!fields.item || !fields.block || !bundle.rules || bundle.rules->id != contracts::portal_rules ||
        (bundle.protocol != 769 && bundle.protocol != 772) || e.returns || !e.matches_kind() || e.uuid == entity::Uuid{})
        return {};
    bool incomplete{};
    if (extended_throw(e)) {
        const auto& shot = thrown(e);
        if (!shot) return {};
        incomplete = !shot->ownerless &&
                     e.throwable_caster() == entity::Uuid{} && (e.kind != EntityKind::splash || !e.splash().lingering);
    } else if (e.kind == EntityKind::arrow) {
        if (!e.arrow().shot || !e.arrow().shot->has_origin) return {};
    } else if (e.kind == EntityKind::eye_of_ender) {
        if (!e.supports_eye(bundle)) return {};
    } else if (e.kind == EntityKind::ominous_item_spawner) {
        if (!e.supports_ominous_item(bundle)) return {};
    } else if (e.kind == EntityKind::evoker_fangs) {
        if (!e.fangs().valid()) return {};
    } else if (e.hanging()) {
        if (!e.supports_hanging(bundle)) return {};
    } else if (e.exhibition()) {
        if (!e.supports_exhibit(bundle)) return {};
    } else if (e.directional_projectile()) {
        if (!e.supports_fireball(bundle)) return {};
    } else if (e.kind == EntityKind::area_effect_cloud) {
        if ((!e.area_cloud().dragon_breath() && !e.area_cloud().lingering()) || !e.area_cloud().valid()) return {};
    } else if (e.kind != EntityKind::trident && e.kind != EntityKind::firework_rocket) return {};
    auto encoded = record(e, bundle, fields);
    if (!encoded) return {};
    encoded->set("Air", Tag::short_(static_cast<std::int16_t>(e.air)));
    if (e.frozen_ticks > 0) encoded->set("TicksFrozen", Tag::int_(e.frozen_ticks));

    // The command omits the region's type id. Ordering is observable in
    // the rendered root, including collisions in a 16-, 32- or 64-bin map.
    // Leave the nested components in the order produced by their codec.
    auto out = Tag::compound();
    constexpr std::array order{
        "Pos", "Motion", "Rotation", "FallDistance", "fall_distance", "Fire", "Air", "OnGround",
        "Invulnerable", "PortalCooldown", "UUID", "TicksFrozen", "Tags", "data",
        "Owner", "LeftOwner", "HasBeenShot", "life", "inBlockState", "shake", "inGround",
        "pickup", "damage", "crit", "PierceLevel", "SoundEvent", "item", "weapon", "Duration",
        "DealtDamage", "Item", "Life", "LifeTime", "FireworksItem", "ShotAtAngle",
        "Silent", "NoGravity", "Glowing", "acceleration_power", "ExplosionPower",
        "dangerous", "Target", "Dir", "Steps", "TXD", "TYD", "TZD",
        "Age", "WaitTime", "ReapplicationDelay", "DurationOnUse", "RadiusOnUse", "RadiusPerTick",
        "Radius", "Particle", "custom_particle", "potion_contents", "potion_duration_scale",
        "spawn_item_after_ticks", "Warmup", "TileX", "TileY", "TileZ", "block_pos", "facing", "variant",
        "Facing", "Fixed", "Invisible", "ItemRotation", "ItemDropChance",
        "width", "height", "response", "attack", "interaction", "transformation", "billboard",
        "shadow_radius", "shadow_strength", "view_range", "glow_color_override", "brightness",
        "interpolation_duration", "teleport_duration", "block_state", "item_display", "text", "line_width",
        "background", "shadow", "see_through", "default_background", "alignment", "text_opacity"};
    std::size_t used = 1;
    for (const auto name : order)
        if (const auto* part = encoded->find(name)) {
            ++used;
            if (incomplete && (std::string_view(name) == "HasBeenShot" || std::string_view(name) == "Fire")) continue;
            out.set(name, *part);
        }
    if (used != encoded->items().size()) return {};
    return Record{storage_order(out, false, false), incomplete};
}

std::optional<Entity> read(const Tag& source, entity::Uuid identity, std::optional<entity::Uuid> owner,
                           contracts::EntityId local, contracts::ChunkPos slot, const VersionBundle& bundle,
                           DimensionId level, const Stacks& stacks, bool defer_caster,
                           const std::function<std::optional<bool>(entity::Uuid)>& known_player) {
    const auto by_player = owner && known_player ? known_player(*owner) : std::nullopt;
    const auto position = vector(source.find("Pos"));
    const auto speed = vector(source.find("Motion"));
    const auto* rotation = source.find("Rotation");
    const auto* fall = source.find(bundle.protocol == 769 ? "FallDistance" : "fall_distance");
    // Check height in supported() after reading the elapsed flight time.
    if (!position || !contracts::within_border(*position) || !speed || !gameplay::valid_velocity(*speed) ||
        contracts::chunk_of(contracts::block_of({position->x, 0., position->z})) != slot ||
        !rotation || rotation->type() != TagType::list || rotation->element() != TagType::float_ ||
        rotation->items().size() != 2 || !fall) return {};
    const auto number = [&](std::string_view key, TagType type) -> std::int32_t {
        const auto* tag = source.find(key);
        return tag && tag->type() == type ? static_cast<std::int32_t>(tag->integer()) : 0;
    };
    const auto* id = source.find("id");
    const bool trident = id && id->type() == TagType::string && id->text() == "minecraft:trident";
    const bool arrow = id && id->type() == TagType::string &&
        (id->text() == "minecraft:arrow" || id->text() == "minecraft:spectral_arrow");
    if (!id || id->type() != TagType::string) return {};
    const auto type = throwable_type(id->text());
    const bool throwable = type != throws.end();
    const auto kind = id->text() == "minecraft:wither_skull" ? EntityKind::wither_skull :
                      id->text() == "minecraft:shulker_bullet" ? EntityKind::shulker_bullet :
                      id->text() == "minecraft:llama_spit" ? EntityKind::llama_spit :
                      id->text() == "minecraft:wind_charge" ? EntityKind::wind_charge :
                      id->text() == "minecraft:breeze_wind_charge" ? EntityKind::breeze_wind_charge :
                      id->text() == "minecraft:dragon_fireball" ? EntityKind::dragon_fireball :
                      id->text() == "minecraft:small_fireball" ? EntityKind::small_fireball :
                      id->text() == "minecraft:fireball" ? EntityKind::fireball :
                      id->text() == "minecraft:item_frame" ? EntityKind::item_frame :
                      id->text() == "minecraft:glow_item_frame" ? EntityKind::glow_item_frame :
                      id->text() == "minecraft:painting" ? EntityKind::painting :
                      id->text() == "minecraft:interaction" ? EntityKind::interaction :
                      id->text() == "minecraft:marker" ? EntityKind::marker :
                      id->text() == "minecraft:block_display" ? EntityKind::block_display :
                      id->text() == "minecraft:item_display" ? EntityKind::item_display :
                      id->text() == "minecraft:text_display" ? EntityKind::text_display :
                      id->text() == "minecraft:evoker_fangs" ? EntityKind::evoker_fangs :
                      id->text() == "minecraft:eye_of_ender" ? EntityKind::eye_of_ender :
                      id->text() == "minecraft:ominous_item_spawner" ? EntityKind::ominous_item_spawner :
                      id->text() == "minecraft:area_effect_cloud" ? EntityKind::area_effect_cloud :
                      throwable ? type->kind : trident ? EntityKind::trident : arrow ? EntityKind::arrow : EntityKind::firework_rocket;
    Entity e(kind);
    e.assign_spawn_id(local);
    e.uuid = identity;
    if (const auto* list = source.find("Tags")) {
        auto tags = read_entity_tags(*list);
        if (!tags) return {};
        if (kind == EntityKind::ominous_item_spawner) e.ominous_item().tags = std::move(*tags);
        else if (kind == EntityKind::eye_of_ender) e.eye().tags = std::move(*tags);
        else if (kind == EntityKind::evoker_fangs) e.fangs().tags = std::move(*tags);
        else if (e.hanging()) e.wall().tags = std::move(*tags);
        else if (e.exhibition()) e.exhibit().tags = std::move(*tags);
        else if (!e.set_projectile_tags(std::move(*tags))) return {};
    }
    e.position = *position;
    e.velocity = *speed;
    e.fall_distance = fall->real();
    e.on_ground = number("OnGround", TagType::byte_) != 0;
    // Anvil has no private random stream. Start the import stream at
    // this logical ID. A rocket keeps the fuse rolled at launch.
    e.seeded = true;
    e.own_random = gameplay::LevelRandom(static_cast<std::int64_t>(local.value)).state();

    const auto player = owner ? contracts::PlayerKey{owner->high, owner->low} : contracts::PlayerKey{};
    const bool left = number("LeftOwner", TagType::byte_) != 0;
    const auto yaw = static_cast<float>(rotation->items()[0].real());
    const auto pitch = static_cast<float>(rotation->items()[1].real());
    if (e.exhibition()) {
        auto& j = e.exhibit();
        auto& d = j.object;
        j.fire = static_cast<std::int16_t>(number("Fire",TagType::short_));
        d.yaw = yaw;
        d.pitch = pitch;
        const auto key = gameplay::exhibit_type(kind);
        constexpr std::string_view common[]{"id","UUID","Pos","Motion","Rotation","Air","Fire","Tags",
                                            "fall_distance","FallDistance","PortalCooldown"};
        for (std::size_t i = 0; i < source.keys().size(); ++i) {
            const auto& name = source.keys()[i];
            if (std::ranges::find(common,name) != std::end(common)) continue;
            if (!exhibit_data::field(d,key,bundle,name,source.items()[i],stacks.load)) return {};
        }
        const auto saved = write(e,bundle,level,stacks);
        if (!saved || protocol::nbt::canonical(*saved) != protocol::nbt::canonical(source)) return {};
        return e;
    }
    if (e.hanging()) {
        auto& j = e.wall();
        auto& d = j.object;
        j.fire = static_cast<std::int16_t>(number("Fire", TagType::short_));
        d.invulnerable = number("Invulnerable",TagType::byte_) != 0;
        d.silent = number("Silent",TagType::byte_) != 0;
        d.no_gravity = number("NoGravity",TagType::byte_) != 0;
        d.glowing = number("Glowing",TagType::byte_) != 0;
        if (bundle.protocol == 769) {
            d.cell = {number("TileX",TagType::int_),number("TileY",TagType::int_),number("TileZ",TagType::int_)};
        } else {
            const auto* pos = source.find("block_pos");
            if (!pos || pos->type() != TagType::int_array || pos->array().size() != 3) return {};
            const auto& a = pos->array();
            d.cell = {static_cast<int>(a[0]),static_cast<int>(a[1]),static_cast<int>(a[2])};
        }
        if (kind == EntityKind::painting) {
            using enum contracts::Direction;
            constexpr contracts::Direction faces[]{south,west,north,east};
            const auto index = number("facing",TagType::byte_);
            const auto* variant = source.find("variant");
            if (index < 0 || index > 3 || !variant || variant->type() != TagType::string) return {};
            if (!stacks.painting || !stacks.painting_name) return {};
            d.hang(stacks.painting(variant->text()));
            // A painting that no pack defines is not replaced by another.
            if (stacks.painting_name(d.painting()) != variant->text()) return {};
            d.face = faces[index];
        } else {
            d.face = static_cast<contracts::Direction>(number("Facing",TagType::byte_));
            d.fixed = number("Fixed",TagType::byte_) != 0;
            d.invisible = number("Invisible",TagType::byte_) != 0;
            if (const auto* item = source.find("Item")) {
                if (item->type() != TagType::compound) return {};
                auto stack = stacks.load(*item);
                if (!stack) return {};
                d.item = std::move(*stack);
            }
            if (const auto* chance = source.find("ItemDropChance")) {
                if (chance->type() != TagType::float_) return {};
                d.chance = static_cast<float>(chance->real());
            }
            d.rotation = static_cast<std::uint8_t>(number("ItemRotation",TagType::byte_));
        }
        const auto saved = write(e,bundle,level,stacks);
        if (!saved || protocol::nbt::canonical(*saved) != protocol::nbt::canonical(source)) return {};
        return e;
    }
    if (kind == EntityKind::evoker_fangs) {
        if (source.find("Owner") && (!owner || *owner == entity::Uuid{})) return {};
        auto& j = e.fangs();
        if (owner) j.owner = *owner;
        j.warmup = number("Warmup", TagType::int_);
        j.fire = static_cast<std::int16_t>(number("Fire", TagType::short_));
        j.yaw = yaw;
        j.pitch = pitch;
        j.invulnerable = number("Invulnerable", TagType::byte_) != 0;
        j.silent = number("Silent", TagType::byte_) != 0;
        j.no_gravity = number("NoGravity", TagType::byte_) != 0;
        j.glowing = number("Glowing", TagType::byte_) != 0;
        const auto saved = write(e, bundle, level, stacks);
        if (!saved || protocol::nbt::canonical(*saved) != protocol::nbt::canonical(source)) return {};
        return e;
    }
    if (kind == EntityKind::eye_of_ender) {
        if (owner || !source.find("Item")) return {};
        auto& o = e.eye();
        o.fire = static_cast<std::int16_t>(number("Fire", TagType::short_));
        o.yaw = yaw;
        o.pitch = pitch;
        o.invulnerable = number("Invulnerable", TagType::byte_) != 0;
        o.silent = number("Silent", TagType::byte_) != 0;
        o.no_gravity = number("NoGravity", TagType::byte_) != 0;
        o.glowing = number("Glowing", TagType::byte_) != 0;
        if (const auto* item = source.find("Item")) {
            if (item->type() != TagType::compound) return {};
            auto loaded = stacks.load(*item);
            if (!loaded) return {};
            o.item = std::move(*loaded);
        }
        const auto saved = write(e, bundle, level, stacks);
        if (!saved || protocol::nbt::canonical(*saved) != protocol::nbt::canonical(source)) return {};
        return e;
    }
    if (kind == EntityKind::ominous_item_spawner) {
        const auto* delay = source.find("spawn_item_after_ticks");
        if (!delay || delay->type() != TagType::long_ || owner) return {};
        auto& o = e.ominous_item();
        o.after = delay->integer();
        o.fire = static_cast<std::int16_t>(number("Fire", TagType::short_));
        o.yaw = yaw;
        o.pitch = pitch;
        o.invulnerable = number("Invulnerable", TagType::byte_) != 0;
        o.silent = number("Silent", TagType::byte_) != 0;
        o.no_gravity = number("NoGravity", TagType::byte_) != 0;
        o.glowing = number("Glowing", TagType::byte_) != 0;
        if (const auto* item = source.find("item")) {
            if (item->type() != TagType::compound) return {};
            auto loaded = stacks.load(*item);
            if (!loaded) return {};
            o.item = std::move(*loaded);
        }
        const auto saved = write(e, bundle, level, stacks);
        if (!saved || protocol::nbt::canonical(*saved) != protocol::nbt::canonical(source)) return {};
        return e;
    }
    if (e.directional_projectile() || kind == EntityKind::area_effect_cloud) {
        if (source.find("Owner") && (!owner || *owner == entity::Uuid{})) return {};
        if (e.directional_projectile()) {
            auto& f = e.fireball();
            const auto* power = source.find("acceleration_power");
            if (kind == EntityKind::llama_spit || kind == EntityKind::shulker_bullet) {
                if (power || source.find("ExplosionPower") || source.find("Item")) return {};
                f.acceleration = 0.;
            } else {
                if (!power || power->type() != TagType::double_) return {};
                f.acceleration = power->real();
            }
            f.owner = owner.value_or(entity::Uuid{});
            f.left_owner = left;
            f.launched = number("HasBeenShot", TagType::byte_) != 0;
            f.yaw = yaw;
            f.pitch = pitch;
            f.fire = static_cast<std::int16_t>(number("Fire", TagType::short_));
            if (kind == EntityKind::wither_skull) {
                if (source.find("ExplosionPower") || source.find("Item")) return {};
                f.power = static_cast<std::uint8_t>(number("dangerous", TagType::byte_));
            } else f.power = static_cast<std::uint8_t>(number("ExplosionPower", TagType::byte_));
            if (kind == EntityKind::shulker_bullet) {
                auto& g = f.guidance.edit();
                if (const auto* target = source.find("Target")) {
                    if (target->type() != TagType::int_array || target->array().size() != 4) return {};
                    const auto half = [&](int n) {
                        return (std::uint64_t{static_cast<std::uint32_t>(target->array()[n])} << 32) |
                               static_cast<std::uint32_t>(target->array()[n+1]);
                    };
                    g.target = {half(0), half(2)};
                    if (g.target == contracts::PlayerKey{}) return {};
                }
                if (const auto* dir = source.find("Dir")) {
                    if (dir->type() != (bundle.protocol == 769 ? TagType::int_ : TagType::byte_) ||
                        dir->integer() < 0 || dir->integer() > 5) return {};
                    g.direction = static_cast<std::uint8_t>(dir->integer());
                }
                g.steps = static_cast<std::int32_t>(number("Steps", TagType::int_));
                const auto* x = source.find("TXD");
                const auto* y = source.find("TYD");
                const auto* z = source.find("TZD");
                if (!x || !y || !z || x->type() != TagType::double_ ||
                    y->type() != TagType::double_ || z->type() != TagType::double_) return {};
                g.delta = {x->real(), y->real(), z->real()};
                if (!g.valid()) return {};
            }
            f.invulnerable = number("Invulnerable", TagType::byte_) != 0;
            f.silent = number("Silent", TagType::byte_) != 0;
            f.no_gravity = number("NoGravity", TagType::byte_) != 0;
            f.glowing = number("Glowing", TagType::byte_) != 0;
            if (e.fireball_family() && kind != EntityKind::dragon_fireball) {
                const auto* item = source.find("Item");
                if (!item || item->type() != TagType::compound) return {};
                auto loaded = stacks.load(*item);
                if (!loaded) return {};
                f.item = std::move(*loaded);
            }
        } else {
            const auto* radius = source.find("Radius");
            if (!radius || radius->type() != TagType::float_) return {};
            auto& cloud = e.area_cloud();
            cloud.radius = static_cast<float>(radius->real());
            cloud.age = static_cast<std::uint16_t>(number("Age", TagType::int_));
            if (number("Duration", TagType::int_) == 600 && number("WaitTime", TagType::int_) == 10) {
                const auto* contents = source.find("potion_contents");
                if (!contents || contents->type() != TagType::compound) return {};
                auto components = Tag::compound();
                components.set("minecraft:potion_contents", *contents);
                if (bundle.protocol == 772) {
                    // Missing scale means 1 on a cloud and .25 on a bottle.
                    const auto* scale = source.find("potion_duration_scale");
                    if (scale && scale->type() != TagType::float_) return {};
                    if (!scale || scale->real() != .25)
                        components.set("minecraft:potion_duration_scale", scale ? *scale : Tag::float_(1.f));
                }
                auto item = Tag::compound();
                item.set("id", Tag::string("minecraft:lingering_potion"));
                item.set("count", Tag::int_(1));
                item.set("components", std::move(components));
                const auto* codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
                const auto stack = stacks.load(item);
                if (!codec || !stack) return {};
                auto resolved = thrown_effects(*codec, *stack, true);
                if (!resolved || resolved->cloud_item.empty()) return {};
                auto& dose = cloud.potion.edit();
                dose.potion = std::move(resolved->cloud_item);
                dose.owner = player;
                dose.color = resolved->color | 0xff000000U;
            } else {
                cloud.dragon_owner = owner.value_or(entity::Uuid{});
                cloud.dragon_mode = number("Duration", TagType::int_) == 200 ?
                    gameplay::DragonCloud::perched : gameplay::DragonCloud::impact;
            }
        }
        // Reconstruct the entire actor. Never silently strip unrelated
        // effects, extra fields, mismatched types or a foreign particle.
        const auto saved = write(e, bundle, level, stacks);
        if (!saved || protocol::nbt::canonical(*saved) != protocol::nbt::canonical(source)) return {};
        return e;
    }
    const auto* item = source.find(throwable ? "Item" : arrow || trident ? "item" : "FireworksItem");
    if (!item || item->type() != TagType::compound) return {};
    auto ammo = stacks.load(*item);
    if (!ammo) return {};
    if (throwable) {
        const bool lingering = kind == EntityKind::splash && (bundle.protocol == 769 ?
            ammo->item == gameplay::items::lingering_potion : id->text() == "minecraft:lingering_potion");
        if (kind == EntityKind::splash) e.splash().lingering = lingering;
        if (owner || source.find("Owner")) {
            if (!owner || *owner == entity::Uuid{}) return {};
            if (!lingering && !by_player.value_or(false)) {
                if (!defer_caster) return {};
                if (kind == EntityKind::splash) e.splash().set_mob_owner(*owner);
                else if (kind == EntityKind::snowball) e.snowball().caster = *owner;
                else return {};
            }
        }
        auto& flight = thrown(e).emplace();
        if (lingering || by_player.value_or(false)) flight.owner = player;
        flight.ownerless = !owner;
        flight.launched = number("HasBeenShot", TagType::byte_) != 0;
        flight.extinguished = bundle.protocol == 769 && flight.launched && number("Fire", TagType::short_) == 0;
        flight.left_owner = left;
        flight.yaw = yaw;
        flight.pitch = pitch;
        if (type->kind == EntityKind::splash || *ammo != contracts::ItemStack{type->item, 1})
            flight.projectile = std::move(*ammo);
    } else if (trident) {
        if (owner && *owner == entity::Uuid{}) return {};
        auto& t = e.trident();
        t.pickup = static_cast<std::uint8_t>(number("pickup", TagType::byte_));
        if (!owner) t.ownerless = true;
        else if (by_player.value_or(t.pickup != 0)) t.owner = player;
        else t.mob_owner = *owner;
        t.projectile = std::move(*ammo);
        t.left_owner = left;
        t.launched = number("HasBeenShot", TagType::byte_) != 0;
        t.yaw = yaw;
        t.pitch = pitch;
        t.in_ground = number("inGround", TagType::byte_) != 0;
        t.life = number("life", TagType::short_);
        t.shake = static_cast<std::uint8_t>(number("shake", TagType::byte_));
        t.dealt_damage = number("DealtDamage", TagType::byte_) != 0;
        t.fire = number("Fire", TagType::short_);
        if (!read_impact(source, t.last_impact, stacks)) return {};
    } else if (arrow) {
        const auto* weapon = source.find("weapon");
        if (owner && (!weapon || *owner == entity::Uuid{})) return {};
        auto& a = e.arrow();
        if (id->text() == "minecraft:spectral_arrow") a.spectral_duration = number("Duration", TagType::int_);
        a.in_ground = number("inGround", TagType::byte_) != 0;
        a.life = number("life", TagType::short_);
        auto& shot = a.shot.emplace();
        shot.has_origin = true;
        shot.launched = number("HasBeenShot", TagType::byte_) != 0;
        shot.ownerless = !owner;
        if (const auto* block = source.find("inBlockState")) {
            if (block->type() != TagType::compound) return {};
            if (shot.ownerless && stacks.block(*block) == gameplay::BlockState{}) shot.recorded_air = true;
            else if (!read_impact(source, shot.last_impact, stacks)) return {};
        }
        shot.owner = player;
        shot.left_owner = left;
        shot.yaw = yaw;
        shot.pitch = pitch;
        if (weapon) {
            if (weapon->type() != TagType::compound) return {};
            auto origin = stacks.load(*weapon);
            if (!origin || (origin->item != gameplay::items::bow && origin->item != gameplay::items::crossbow)) return {};
            shot.weapon = std::move(*origin);
            shot.power = static_cast<std::uint8_t>(enchantment(*weapon, bundle, "minecraft:power"));
            shot.punch = static_cast<std::uint8_t>(enchantment(*weapon, bundle, "minecraft:punch"));
        }
        if (*ammo != contracts::ItemStack{gameplay::items::arrow, 1}) shot.projectile = std::move(*ammo);
        if (const auto* custom = source.find("data")) {
            if (bundle.protocol != 772 || custom->type() != TagType::compound || custom->keys().empty()) return {};
            if (shot.projectile.empty()) {
                auto components = Tag::compound();
                components.set("minecraft:custom_data", *custom);
                auto carrier = *item;
                carrier.set("components", std::move(components));
                auto retained = stacks.load(carrier);
                if (!retained || !e.set_arrow_data(std::move(retained->components))) return {};
            } else if (shot.ownerless) shot.copies_data = true;
        }
        shot.pierce = static_cast<std::uint8_t>(number("PierceLevel", TagType::byte_));
        shot.critical = number("crit", TagType::byte_) != 0;
        shot.shake = static_cast<std::uint8_t>(number("shake", TagType::byte_));
        const auto pickup = number("pickup", TagType::byte_);
        shot.creative_only = pickup == 2;
        shot.pickup_disabled = pickup == 0;
        // A missing Owner is a distinct case even when pickup is disabled.
        // The world identity check rejects a mob UUID reserved by a player.
        if (owner && !by_player.value_or(!shot.pickup_disabled)) shot.set_mob_owner(*owner);
        if (shot.mob || shot.ownerless) {
            const auto* damage = source.find("damage");
            if (!damage || damage->type() != TagType::double_ || !e.set_arrow_damage(damage->real())) return {};
        }
        const auto fire = number("Fire", TagType::short_);
        a.fire = fire < 0 ? 0 : fire;
        shot.extinguished = bundle.protocol == 769 && fire == 0;
    } else {
        auto& r = e.rocket();
        r.projectile = std::move(*ammo);
        if (bursts(*item) > 256) return {};
        r.explosions = static_cast<std::uint16_t>(bursts(*item));
        r.owner = player;
        r.left_owner = left;
        r.yaw = yaw;
        r.pitch = pitch;
        r.angled = number("ShotAtAngle", TagType::byte_) != 0;
        r.life = number("Life", TagType::int_);
        r.lifetime = number("LifeTime", TagType::int_);
        if (!owner) r.set_flight(bundle.protocol, {static_cast<std::int16_t>(number("Fire", TagType::short_)),
                                                  number("HasBeenShot", TagType::byte_) != 0});
    }
    // Compare all keys and numeric widths, including the carried stack.
    // The official compound order can differ after a restart.
    const auto saved = write(e, bundle, level, stacks);
    if (!saved || protocol::nbt::canonical(*saved) != protocol::nbt::canonical(source)) return {};
    return e;
}
} // namespace circuit::server::anvil::projectiles
