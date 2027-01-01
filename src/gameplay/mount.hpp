// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/physics.hpp>
#include <functional>

namespace circuit::gameplay::detail::mounts {
using Plan = contracts::Result<std::function<void()>>;
constexpr bool mount(EntityKind k) noexcept { return equine(k) || k == EntityKind::camel; }
constexpr bool rod_mount(EntityKind k) noexcept { return k == EntityKind::pig || k == EntityKind::strider; }
constexpr bool rideable(EntityKind k) noexcept { return mount(k) || rod_mount(k) || k == EntityKind::happy_ghast; }
using Riders = std::array<contracts::PlayerKey, 4>;
[[nodiscard]] inline Riders passengers(const Entity& e) {
    if (e.kind == EntityKind::pig) return {e.animal().pig.read().rider, contracts::PlayerKey{}};
    return e.mob().equipped().riders;
}
[[nodiscard]] inline bool adult(const Entity& e) {
    if (e.kind == EntityKind::pig) return e.animal().timers.age >= 0 && !e.animal().injury.dead(e.kind);
    return e.mob().health > 0 && !e.mob().equipped().profile.young();
}
inline void set_driver(Entity& e, contracts::PlayerKey key) {
    if (e.kind == EntityKind::pig) e.animal().pig.edit().rider = key;
    else e.mob().edit_equipped().riders[0] = key;
}
[[nodiscard]] inline bool jockey_kinds(EntityKind carrier, const Entity& passenger) {
    if (carrier == EntityKind::ravager)
        return passenger.kind == EntityKind::pillager || passenger.kind == EntityKind::evoker ||
               passenger.kind == EntityKind::vindicator || passenger.kind == EntityKind::illusioner;
    return carrier == EntityKind::skeleton_horse && passenger.skeleton_family();
}
[[nodiscard]] inline bool valid_jockey(const Entity& carrier, const Entity& passenger) {
    return jockey_kinds(carrier.kind, passenger) &&
           (carrier.kind == EntityKind::ravager ? passenger.mob().health : passenger.skeleton().health) > 0.f;
}

// The skeleton's seat offset differs from the player's riding offset.
[[nodiscard]] inline contracts::Vec3 jockey_seat(const Entity& horse) {
    auto p = horse.position;
    p.y += horse.kind == EntityKind::ravager ? 1.662499976158142 : .6187500357627869;
    return p;
}
[[nodiscard]] inline unsigned columns(const Entity& e) {
    if (!pack_kind(e.kind)) return 0;
    return static_cast<unsigned>(e.mob().equipped().profile.inventory.size() / 3);
}
[[nodiscard]] inline unsigned slots(const Entity& e) { return 2 + 3 * columns(e); }
[[nodiscard]] bool carpet(std::uint16_t);
[[nodiscard]] bool harness(std::uint16_t);
bool chest(RuleContext&, Entity&, bool audible = true);
[[nodiscard]] bool steered(RuleContext&, const Entity&);
[[nodiscard]] Plan boost(RuleContext&, const contracts::PlayerMount&, bool creative);
[[nodiscard]] Plan use(RuleContext&, const contracts::PlayerUseAnimal&, const Entity&, std::uint8_t,
                       const contracts::ItemStack&, bool creative);
[[nodiscard]] Plan ride(RuleContext&, const contracts::PlayerMount&);
[[nodiscard]] Plan board(RuleContext&, const Entity&, contracts::PlayerKey);
[[nodiscard]] bool accessible(RuleContext&, contracts::PlayerKey, EntityId, bool creative);
[[nodiscard]] bool fits(EntityKind, unsigned slot, const contracts::ItemStack&);
[[nodiscard]] contracts::ItemStack equipped(const Entity&, unsigned slot);
void equip(RuleContext&, Entity&, unsigned slot, contracts::ItemStack);
void sound(RuleContext&, Entity&, contracts::TraceKind);
void status(RuleContext&, const Entity&, std::uint8_t);
[[nodiscard]] std::optional<contracts::Vec3> herd(RuleContext&, Entity&);
[[nodiscard]] bool storm_trap(RuleContext&, contracts::Vec3);
void spring_trap(RuleContext&, EntityId);
void retaliate(Entity&, entity::Uuid culprit);
[[nodiscard]] std::optional<contracts::Vec3> spit(RuleContext&, Entity&);
[[nodiscard]] bool expires(RuleContext&, Entity&);
void advance(RuleContext&, Entity&);
void sync(RuleContext&, Entity&);
void vacate(Entity&, std::size_t seat);
void leave(RuleContext&, Entity&, contracts::PlayerKey, bool dismount);
void release(RuleContext&, Entity&);
void fall(RuleContext&, Riders riders, double distance, float transferred = 0);
// Where something of this shape gets off, its feet at the origin. A player
// without one, who may have to crouch or crawl.
[[nodiscard]] contracts::Vec3 exit_place(RuleContext&, const Entity& body, const physics::Aabb* shape);
[[nodiscard]] contracts::Vec3 seat(const Entity&);
} // namespace circuit::gameplay::detail::mounts
