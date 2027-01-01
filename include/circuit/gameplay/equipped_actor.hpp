// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/equipped.hpp>
#include <circuit/gameplay/actor_state.hpp>
#include <circuit/gameplay/village.hpp>
#include <circuit/gameplay/vibration.hpp>
#include <cmath>

namespace circuit::gameplay {

// Resolve targets by persistent identity, never by a previous network
// number. A player and an entity may have the same 128-bit value.
struct AimTarget {
    contracts::PlayerKey identity{};
    bool player{};
    [[nodiscard]] explicit operator bool() const noexcept { return identity != contracts::PlayerKey{}; }
    [[nodiscard]] entity::Uuid mob() const noexcept {
        return player ? entity::Uuid{} : entity::Uuid{identity.hi, identity.lo};
    }
    bool operator==(const AimTarget&) const = default;
};

[[nodiscard]] constexpr bool uses_aim(contracts::GroundSpecies type) {
    using enum contracts::GroundSpecies;
    return type >= wither && type <= phantom;
}

// Kept outside the common mob payload. The central head shares
// slot zero with species that only have a single firing direction.
struct AimState {
    std::array<AimTarget, 3> target{};
    std::array<std::uint16_t, 3> delay{};
    std::array<std::uint8_t, 2> idle{};
    std::uint8_t break_delay{};
    bool swimming{};
    float opening{};
    float orbit{}, radius{}, height{};
    bool clockwise{}, swooping{};

    bool operator==(const AimState&) const = default;
    [[nodiscard]] bool valid(contracts::GroundSpecies type) const noexcept {
        using enum contracts::GroundSpecies;
        if (!uses_aim(type)) return *this == AimState{};
        for (const auto& t : target) if (!t && t.player) return false;
        if (type != wither && (target[1] || target[2] || delay[1] || delay[2] || idle[0] || idle[1] || break_delay))
            return false;
        if (type == wither && (break_delay > 20 || delay[1] > 64 || delay[2] > 64)) return false;
        if (delay[0] > 1200) return false;
        if (type != guardian && type != elder_guardian && swimming) return false;
        if ((type == guardian || type == elder_guardian) &&
            (delay[0] > (type == guardian ? 90 : 70) || (delay[0] && !target[0]))) return false;
        if (type == shulker ? !(opening >= 0.f && opening <= 1.f) : opening != 0.f) return false;
        if (type == phantom)
            return std::isfinite(orbit) && std::abs(orbit) <= 360.f && radius >= 0 && radius <= 32 &&
                   height >= -32 && height <= 32 && (!swooping || target[0]);
        return !(orbit || radius || height || clockwise || swooping);
    }
};

template<class State, class Visit>
bool aim_record(State& state, contracts::GroundSpecies type, Visit visit) {
    using enum contracts::GroundSpecies;
    if (!uses_aim(type)) return true;
    for (int i = 0; i < (type == wither ? 3 : 1); ++i)
        if (!visit(state.target[i].identity) || !visit(state.target[i].player) || !visit(state.delay[i])) return false;
    if (type == shulker) return visit(state.opening);
    if (type == wither) return visit(state.idle[0]) && visit(state.idle[1]) && visit(state.break_delay);
    if (type == guardian || type == elder_guardian) return visit(state.swimming);
    if (type == phantom)
        return visit(state.orbit) && visit(state.radius) && visit(state.height) &&
               visit(state.clockwise) && visit(state.swooping);
    return true;
}

struct EquipmentState {
    ActorState<AimState> aim{};
    // Only wandering traders allocate a merchant state. Their stock
    // persists independently of shop windows and cannot be restocked.
    VillageRecord market{};
    std::uint8_t drink{};
    contracts::EquipmentProfile profile{};
    std::array<contracts::PlayerKey, 4> riders{};
    std::optional<contracts::Vec3> flight_goal{};
    std::uint8_t flight_delay{};
    bool descending{}, standing_player{};
    [[nodiscard]] std::size_t rider_fields() const noexcept {
        return std::holds_alternative<contracts::HappyGhastData>(profile.data) ? 4 : 2;
    }
    contracts::EntityId mate{}, jockey{};
    std::uint16_t admire{}, flee{}, hunting_delay{}, celebration{}, refuse{};
    std::optional<contracts::BlockPos> music{}, repellent{};
    std::uint8_t repellent_ticks{}, shot_delay{};
    std::optional<vibration::Pending> note{};
    std::uint8_t restored_hurt{}, hit_window{}, courtship{}, graze{}, rear{}, mouth{}, dash{}, jump{}, charge{};
    bool cooled{}, dancing{}, charging{}, saddled_jump{};
    std::uint16_t boost{}, remaining{};
    bool shivering{};
    entity::Uuid spit_target{};
    std::uint8_t spit_delay{};
    // In-progress goals are preserved by native checkpoints. The
    // interoperable record only has the remaining casting animation.
    std::uint8_t casting{}, warmup{}, sight{};
    DoorKeeping doors{}; // piglins, piglin brutes and vindicators
    std::uint16_t conjure{}, secondary{}, primary{};
    contracts::PlayerKey last_blind{}, wool_target{};

    [[nodiscard]] bool valid(contracts::GroundSpecies type) const noexcept {
        using enum contracts::GroundSpecies;
        if (!aim.read().valid(type) || !profile.valid(type) || restored_hurt > 10 || hit_window > 6 || courtship > (type == horse ? 58 : 110) ||
            jump > 100 || charge > 25 || dash > 55 || (courtship && !mate.value)) return false;
        if (type != armor_stand && hit_window) return false;
        if (!doors.valid() || (type != piglin && type != piglin_brute && type != vindicator && !doors.empty())) return false;
        if (type == wandering_trader) {
            const auto& state = market.read();
            if (!state.valid(false) || state.profile.data != contracts::VillagerData{} || state.age ||
                state.sleeping || !state.gossips.empty() || !state.inventory.empty() ||
                state.mate.value || state.promotion || state.work || state.home || state.restock ||
                drink > 32 || (drink && profile.gear[0].empty())) return false;
        } else if (drink || !(market.read() == VillageState{})) return false;
        if (spit_delay > 41 || (spit_delay != 0) != (spit_target != entity::Uuid{}) ||
            (spit_delay && !contracts::llama_species(type))) return false;
        if (type != allay && (dancing || music || note)) return false;
        if (music && !dancing) return false;
        if (note && (note->signal.event != vibration::Event::note_block_play ||
                     note->signal.projectile_owner != entity::Uuid{} ||
                     note->tick > INT64_MAX || !vibration::Sensor{true, 0, note}.valid())) return false;
        const bool bow = type == pillager || type == illusioner;
        const bool caster = type == evoker || type == illusioner;
        if (type != piglin && (refuse || (!bow && shot_delay))) return false;
        if (sight > 20 || (sight && !bow)) return false;
        if (caster) {
            const auto ticks = std::get<contracts::RaiderData>(profile.data).spell;
            if (warmup > 40 || warmup > ticks || (warmup && !casting) || (casting && !ticks) ||
                (type == evoker ? casting > 3 : (casting && casting != 4 && casting != 5))) return false;
        } else if (casting || warmup || conjure || secondary || primary) return false;
        if (type != illusioner && last_blind != contracts::PlayerKey{}) return false;
        if ((casting == 3 && warmup) != (wool_target != contracts::PlayerKey{})) return false;
        if (repellent && type != piglin && type != hoglin) return false;
        if (repellent_ticks > 20 || shot_delay > 40 || (repellent_ticks && type != piglin && type != hoglin))
            return false;
        if (type != piglin && (admire || hunting_delay || (!contracts::raider_species(type) && celebration) ||
            (!bow && charge) || (!bow && type != vex && charging))) return false;
        if (type != hoglin && type != piglin && flee) return false;
        const bool one = riders[0] != contracts::PlayerKey{}, two = riders[1] != contracts::PlayerKey{};
        if (type == happy_ghast) {
            if (one && (profile.young() || profile.at(contracts::GearSlot::body).empty())) return false;
            if (flight_delay > 60 || (flight_goal && (!contracts::finite(*flight_goal) ||
                !contracts::within_border(*flight_goal) || std::abs(flight_goal->y) > 4096.))) return false;
            for (std::size_t i = 1; i < riders.size(); ++i) {
                if (riders[i] == contracts::PlayerKey{}) continue;
                if (riders[i-1] == contracts::PlayerKey{}) return false;
                for (std::size_t j = 0; j < i; ++j) if (riders[j] == riders[i]) return false;
            }
        } else if (riders[2] != contracts::PlayerKey{} || riders[3] != contracts::PlayerKey{} ||
                   descending || standing_player || flight_delay || flight_goal ||
                   (two && (!one || riders[1] == riders[0] || type != camel))) return false;
        if (jockey.value && (jockey.value == UINT64_MAX || one || (type != ravager &&
            (type != skeleton_horse || profile.young() || std::get<contracts::MountData>(profile.data).trap)))) return false;
        if (type != camel && dash) return false;
        if (contracts::llama_species(type) && (jump || saddled_jump)) return false;
        if (type == strider) {
            if (remaining > boost || (boost && (boost < 140 || boost > 980)) ||
                (one && (profile.young() || profile.at(contracts::GearSlot::saddle).empty()))) return false;
        } else if (boost || remaining || shivering) return false;
        if (!contracts::horse_family(type) && type != camel) {
            if ((one && type != strider && type != happy_ghast) || graze || rear || mouth || jump || saddled_jump) return false;
            if (type != hoglin && type != strider && !contracts::wild_love(type) && (mate.value || courtship)) return false;
        }
        return true;
    }
    bool operator==(const EquipmentState&) const = default;
};

using EquipmentRecord = ActorState<EquipmentState>;

} // namespace circuit::gameplay
