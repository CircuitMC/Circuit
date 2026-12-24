// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <cmath>
#include <concepts>
#include <cstdint>
#include <optional>
#include <ranges>
#include <variant>
#include <vector>

namespace circuit::runtime::detail {

// Two records that compare equal can still be stored differently: a zero has
// a sign, and == does not see it. The positions of the negative zeros in a
// fixed walk over the floating-point fields decide the rest. Almost every
// record has none, so the comparison rarely allocates.
//
// A floating-point field added to a record below belongs in its walk.
class NegativeZeros {
public:
    template <class T>
    [[nodiscard]] static NegativeZeros of(const T& record) {
        NegativeZeros out;
        out.walk(record);
        return out;
    }
    bool operator==(const NegativeZeros& other) const { return found_ == other.found_; }

private:
    std::uint32_t next_{};
    std::vector<std::uint32_t> found_;

    template <class... T>
    void all(const T&... fields) {
        (walk(fields), ...);
    }
    void walk(std::floating_point auto value) {
        if (value == 0 && std::signbit(value)) found_.push_back(next_);
        ++next_;
    }
    void walk(const contracts::Vec3& v) { all(v.x, v.y, v.z); }
    template <class T>
    void walk(const std::optional<T>& value) {
        if (value) walk(*value);
    }
    template <std::ranges::range T>
    void walk(const T& values) {
        for (const auto& value : values) walk(value);
    }
    template <class T>
    void walk(const gameplay::ActorState<T>& state) { walk(state.read()); }

    void walk(const contracts::LocatorSettings& s) { all(s.transmit, s.receive); }
    void walk(const gameplay::vibration::Pending& p) { all(p.signal.origin, p.distance); }
    void walk(const contracts::MerchantOffer& offer) { walk(offer.price_multiplier); }
    void walk(const gameplay::VillageState& s) { walk(s.profile.offers); }

    // Vehicles and projectiles.
    void walk(const gameplay::CartRecord& load) {
        if (!load) return;
        walk(load->damage);
        if (const auto* furnace = std::get_if<contracts::FurnaceCart>(&load->device))
            all(furnace->push_x, furnace->push_y, furnace->push_z);
        else if (const auto* tnt = std::get_if<contracts::ExplosiveCart>(&load->device))
            all(tnt->power, tnt->speed_factor);
    }
    void walk(const gameplay::SnowballThrow& t) { all(t.yaw, t.pitch); }
    void walk(const gameplay::PlayerArrow& a) { all(a.yaw, a.pitch); }
    void walk(const gameplay::FireballPayload& p) {
        all(p.guidance.read().delta, p.acceleration, p.yaw, p.pitch);
    }

    // Mobs.
    void walk(const gameplay::HostileMobPayload& p) {
        all(p.activity.last_hit, p.follow_bonus, p.yaw, p.pitch, p.head_yaw, p.health);
    }
    void walk(const gameplay::AirborneAttack& a) { all(a.destination, a.height_offset); }
    void walk(const contracts::EquipmentProfile& p) {
        walk(p.drop);
        if (const auto* mount = std::get_if<contracts::MountData>(&p.data)) all(mount->maximum, mount->speed, mount->jump);
        else if (const auto* stand = std::get_if<contracts::StandData>(&p.data)) walk(stand->pose);
    }
    void walk(const gameplay::EquipmentState& s) {
        const auto& aim = s.aim.read();
        all(aim.opening, aim.orbit, aim.radius, aim.height, s.market, s.profile, s.flight_goal, s.note);
    }
    void walk(const gameplay::GroundMobPayload& p) {
        walk(static_cast<const gameplay::HostileMobPayload&>(p));
        all(p.airborne(), p.villager(), p.equipped(), p.warden.read().pending);
    }
    void walk(const gameplay::UndeadPayload& p) {
        const auto& profile = p.loadout.get();
        all(p.activity.last_hit, p.yaw, p.pitch, p.head_yaw, p.health, profile.drop_chances, profile.follow_bonus,
            profile.knockback_bonus, profile.reinforcements);
    }
    void walk(const gameplay::DragonState& d) {
        all(d.health, d.yaw, d.pitch, d.turn, d.last_damage, d.perched_damage, d.follow_bonus, d.waypoint);
        for (const auto& sample : d.trail) all(sample.yaw, sample.height);
    }
    void walk(const contracts::DisplayTransform& t) {
        all(t.translation, t.scale, t.left, t.right, t.range, t.shadow, t.strength);
    }

    void walk(const gameplay::Entity& e) {
        using enum gameplay::EntityKind;
        all(e.position, e.velocity, e.fall_distance, e.piston_push, e.locator, e.saved_last_dy(), e.saved_yaw());
        if (!e.matches_kind()) return;
        if (e.undead_family()) {
            walk(e.undead());
            if (e.village_family()) walk(e.resident());
            return;
        }
        if (e.uses_mob_payload()) return walk(e.mob());
        if (e.has_ground_body()) return walk(e.hostile_mob());
        if (e.directional_projectile()) return walk(e.fireball());
        if (e.exhibition()) {
            const auto& o = e.exhibit().object;
            return all(o.transform, o.yaw, o.pitch, o.width, o.height);
        }
        if (e.hanging()) return walk(e.wall().object.chance);
        if (e.fish_family()) {
            const auto& f = e.fish();
            return all(f.follow_bonus, f.yaw, f.pitch, f.head_yaw, f.health, f.last_hit, f.activity.speed);
        }
        if (animal_species(e.kind)) {
            // The other extra records of an animal compare their bits.
            return all(e.animal().pig.read().drop, e.animal().activity.yaw, e.animal_effect_profile().high_hit);
        }
        switch (e.kind) {
        case item: return all(e.item().rotation.yaw, e.item().rotation.pitch);
        case arrow: return all(e.arrow_damage(), e.arrow().shot);
        case snowball: return walk(e.snowball().thrown);
        case egg: return walk(e.egg().thrown);
        case experience_bottle: return walk(e.experience_bottle().thrown);
        case ender_pearl: return walk(e.ender_pearl().thrown);
        case splash: return walk(e.splash().thrown);
        case minecart: return all(e.minecart().yaw, e.minecart().pitch, e.minecart().load);
        case boat: return all(e.boat().last_dy, e.boat().yaw, e.boat().fittings.pitch, e.boat().load);
        case endermite: {
            const auto& p = e.endermite();
            return all(p.yaw, p.pitch, p.head_yaw, p.health, p.activity.last_hit);
        }
        case trident: return all(e.trident().yaw, e.trident().pitch);
        case firework_rocket: return all(e.rocket().yaw, e.rocket().pitch);
        case lightning_bolt: return walk(e.lightning().yaw);
        case end_crystal: return all(e.crystal().yaw, e.crystal().pitch);
        case ender_dragon: return walk(e.dragon());
        case fishing_bobber: return all(e.fishing().yaw, e.fishing().pitch, e.fishing().angle);
        case area_effect_cloud: return walk(e.area_cloud().radius);
        case ominous_item_spawner: return all(e.ominous_item().yaw, e.ominous_item().pitch);
        case evoker_fangs: return all(e.fangs().yaw, e.fangs().pitch);
        case eye_of_ender: return all(e.eye().aim, e.eye().yaw, e.eye().pitch);
        default: return;
        }
    }

    // Players.
    void walk(const gameplay::PlayerAvatar& a) {
        all(a.living.health, a.living.absorption, a.living.last_hurt, a.position, a.yaw, a.pitch, a.fall_distance,
            a.saturation, a.exhaustion, a.recent_motion, a.vertical_motion, a.spin_motion, a.stride.distance, a.locator);
        if (a.respawn) walk(a.respawn->angle);
        if (a.glide) walk(a.glide->motion);
    }
    void walk(const gameplay::SavedPearl& p) { all(p.position, p.velocity, p.yaw, p.pitch); }
    void walk(const gameplay::PlayerInventory& p) {
        all(p.xp_progress, p.avatar, p.pearls, p.saved_boat, p.shoulders, p.profile.entered_nether);
        if (const auto* arrival = p.profile.arrival()) walk(arrival->velocity);
    }
    void walk(const gameplay::Raid& raid) {
        walk(raid.total);
        for (const auto& member : raid.members) walk(member.health);
    }
    // The world and level records without their players, maps and columns.
    void walk(const gameplay::Presence& p) { walk(p.position); }
    void walk(const gameplay::WorldDump& w) {
        all(w.weather.rain_level, w.weather.thunder_level);
        if (w.world_spawn) walk(w.world_spawn->angle);
        all(w.border.x, w.border.z, w.border.from, w.border.to, w.border.damage, w.border.buffer);
        for (const auto& level : w.raids.levels) walk(level.events);
    }
};

} // namespace circuit::runtime::detail
