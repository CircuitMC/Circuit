// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/mob_types.hpp>
#include <circuit/contracts/wildlife.hpp>
#include <circuit/contracts/villager.hpp>
#include <algorithm>
#include <utility>
#include <variant>

namespace circuit::contracts {

// Ordered as equipment packets. An equippable component and DisabledSlots
// use their own numbering. In protocol 769 the saddle is a separate item.
enum class GearSlot : std::uint8_t { mainhand, offhand, feet, legs, chest, head, body, saddle };
inline constexpr std::array<std::string_view, 8> gear_names{
    "mainhand", "offhand", "feet", "legs", "chest", "head", "body", "saddle"
};
inline constexpr std::size_t gear_size = gear_names.size();

struct MountData {
    PlayerKey owner{};
    double maximum{53.}, speed{.225f}, jump{.7};
    std::int64_t last_pose{};
    std::uint16_t variant{};
    std::uint8_t temper{};
    // The synchronized tame bit is distinct from the camel's effective
    // tame state. The latter is always true, including on export.
    bool tame{}, bred{}, eating{};
    // Selected by the actor kind and never independently serialized.
    GroundSpecies species{GroundSpecies::horse};
    std::int32_t trap_age{}, despawn{};
    std::uint8_t strength{};
    bool trap{};

    [[nodiscard]] constexpr unsigned columns() const noexcept {
        return llama_species(species) ? strength : pack_species(species) ? 5U : 0U;
    }

    [[nodiscard]] bool valid(bool camel) const noexcept {
        if (camel != (species == GroundSpecies::camel) || (!camel && !horse_family(species))) return false;
        if (llama_species(species)) {
            if (!strength || strength > 5 || variant > 3) return false;
        } else if (strength || (species != GroundSpecies::horse && variant)) return false;
        if ((species != GroundSpecies::trader_llama && despawn) || despawn < 0 ||
            (species != GroundSpecies::skeleton_horse && (trap || trap_age)) || trap_age < 0) return false;
        if (temper > 100 || (variant & 255) > 6 || (variant >> 8) > 4) return false;
        if (camel) return !variant && maximum == 32. && speed == .09f && jump == .42;
        return !last_pose && maximum >= 1. && maximum <= 1024. &&
               speed >= 0. && speed <= 1024. && jump >= 0. && jump <= 32.;
    }
    bool operator==(const MountData&) const = default;
};

inline constexpr std::array<std::string_view, 6> pose_names{
    "Head", "Body", "LeftArm", "RightArm", "LeftLeg", "RightLeg"
};
using StandPose = std::array<std::array<float, 3>, pose_names.size()>;
inline constexpr StandPose resting_pose{{
    {}, {}, {-10.f, 0.f, -10.f}, {-15.f, 0.f, 10.f}, {-1.f, 0.f, -1.f}, {1.f, 0.f, 1.f}
}};

struct StandData {
    StandPose pose{resting_pose};
    std::uint32_t disabled{};
    bool small{}, arms{}, no_base{}, marker{}, invisible{};
    // A legacy structure stored a float converted to double. An ordinary
    // stand starts with a double and retains its extra precision.
    bool legacy_speed{};
    [[nodiscard]] bool valid() const noexcept {
        for (const auto& part : pose)
            for (const auto v : part) if (!std::isfinite(v) || std::abs(v) >= 360.f) return false;
        return true;
    }
    bool operator==(const StandData&) const = default;
};

struct AllayData {
    PlayerKey liked_player{};
    std::optional<VillageSite> note_block{};
    std::int64_t duplication{};
    std::uint16_t note_ticks{}, pickup_delay{};
    bool cage_speed{}, can_duplicate{};
    bool operator==(const AllayData&) const = default;
};

struct NetherData {
    std::optional<VillageSite> home{};
    std::int32_t overworld{};
    bool immune{}, cannot_hunt{}, baby{};
    bool operator==(const NetherData&) const = default;
};

struct HappyGhastData {
    BlockPos home{};
    std::int32_t radius{}, still{};
    [[nodiscard]] bool valid() const noexcept {
        return radius >= 0 && radius <= 32767 && still >= 0 &&
               (radius ? within_border(home) : home == BlockPos{});
    }
    bool operator==(const HappyGhastData&) const = default;
};

// The patrol state belongs to the actor. Raid timers and the list of
// waves live with the dimension. A vex instead retains its summoner and
// the point it defends, even across an unload of the owner.
struct RaiderData {
    std::optional<BlockPos> patrol{};
    std::int32_t raid{}, wave{}, spell{}, attack{}, stun{}, roar{};
    bool can_join{}, leader{}, patrolling{}, johnny{};

    [[nodiscard]] bool valid(GroundSpecies kind) const noexcept {
        using enum GroundSpecies;
        return raider_species(kind) && (!patrol || within_border(*patrol)) &&
               raid >= 0 && wave >= 0 && spell >= 0 && attack >= 0 && stun >= 0 && roar >= 0 &&
               (!johnny || kind == vindicator) && (!spell || kind == evoker || kind == illusioner) &&
               (kind == ravager || (!attack && !stun && !roar));
    }
    bool operator==(const RaiderData&) const = default;
};

struct VexData {
    PlayerKey owner{};
    std::optional<BlockPos> bound{};
    std::optional<std::int32_t> life{};
    bool operator==(const VexData&) const = default;
};

struct WitherData {
    std::int32_t invulnerable{};
    bool operator==(const WitherData&) const = default;
};
struct SnowGolemData {
    bool pumpkin{true};
    bool operator==(const SnowGolemData&) const = default;
};
struct ShulkerData {
    std::uint8_t face{}, peek{}, color{16};
    // The modifier is installed by a close action. A freshly summoned
    // shulker can have Peek=0 without having acquired that modifier.
    bool covered{};
    bool operator==(const ShulkerData&) const = default;
};
struct ElderHome {
    std::optional<BlockPos> center{};
    std::int32_t radius{};
    bool operator==(const ElderHome&) const = default;
};
struct CreakingData {
    std::optional<BlockPos> home{};
    std::uint8_t recoil{}, crumbling{}, probe{}, trapped{};
    bool active{}, frozen{};
    bool operator==(const CreakingData&) const = default;
    [[nodiscard]] bool valid() const noexcept {
        return (!home || within_border(*home)) && recoil <= 8 && crumbling <= 45 && probe <= 20 && trapped <= 5 &&
               (home || (!recoil && !crumbling && !trapped)) && (active || !frozen);
    }
};

struct PhantomData {
    std::optional<BlockPos> anchor{};
    std::int32_t size{};
    bool operator==(const PhantomData&) const = default;
};

enum class GearAttribute : std::uint8_t {
    health, resistance, speed, armor, toughness, follow, attack_knockback, jump, damage, flight, oxygen, count
};
inline constexpr std::array<std::string_view, static_cast<std::size_t>(GearAttribute::count)> gear_attributes{
    "max_health", "knockback_resistance", "movement_speed", "armor", "armor_toughness", "follow_range",
    "attack_knockback", "jump_strength", "attack_damage", "flying_speed", "oxygen_bonus"
};

// Persist only the native attribute order. Effective values come from
// species defaults, mount heredity, age and equipment.
struct EquipmentProfile {
    std::array<ItemStack, gear_size> gear{};
    std::array<float, gear_size> drop{};
    std::vector<ItemStack> inventory{};
    std::vector<GearAttribute> attributes{};
    std::variant<MountData, StandData, AllayData, NetherData, std::monostate, HappyGhastData,
                 RaiderData, VexData, WitherData, SnowGolemData, ShulkerData, PhantomData, ElderHome,
                 wildlife::Data, CreakingData> data{};
    PlayerKey love_cause{};
    std::int32_t age{}, forced_age{};
    std::uint16_t love{};
    bool pickup{};

    [[nodiscard]] static EquipmentProfile initial(GroundSpecies type) {
        EquipmentProfile out;
        if (type == GroundSpecies::camel) {
            auto& a = std::get<MountData>(out.data);
            a.species = type;
            a.maximum = 32.; a.speed = .09f; a.jump = .42;
        } else if (pack_species(type) || undead_mount(type)) {
            auto& a = std::get<MountData>(out.data);
            a.species = type;
            if (undead_mount(type)) {
                a.maximum = 15.;
                a.speed = .2f;
            } else {
                a.speed = .175f;
                a.jump = .5;
            }
            if (llama_species(type)) a.strength = 1;
            if (type == GroundSpecies::trader_llama) a.despawn = 47999;
        } else if (type == GroundSpecies::armor_stand) out.data.emplace<StandData>();
        else if (type == GroundSpecies::allay) out.data.emplace<AllayData>();
        else if (type == GroundSpecies::strider) out.data.emplace<std::monostate>();
        else if (type == GroundSpecies::happy_ghast) out.data.emplace<HappyGhastData>();
        else if (type == GroundSpecies::wither) out.data.emplace<WitherData>();
        else if (type == GroundSpecies::snow_golem) out.data.emplace<SnowGolemData>();
        else if (type == GroundSpecies::shulker) out.data.emplace<ShulkerData>();
        else if (type == GroundSpecies::guardian) out.data.emplace<std::monostate>();
        else if (type == GroundSpecies::elder_guardian) out.data.emplace<ElderHome>();
        else if (type == GroundSpecies::phantom) out.data.emplace<PhantomData>();
        else if (type == GroundSpecies::giant) out.data.emplace<std::monostate>();
        else if (type == GroundSpecies::creaking) out.data.emplace<CreakingData>();
        else if (wild_species(type)) out.data.emplace<wildlife::Data>(wildlife::initial(type));
        else if (type == GroundSpecies::vex) out.data.emplace<VexData>();
        else if (raider_species(type)) {
            out.data.emplace<RaiderData>();
            out.pickup = type == GroundSpecies::pillager;
        }
        else if (type >= GroundSpecies::hoglin) out.data.emplace<NetherData>();
        return out;
    }
    [[nodiscard]] const ItemStack& at(GearSlot s) const noexcept { return gear[static_cast<unsigned>(s)]; }
    [[nodiscard]] ItemStack& at(GearSlot s) noexcept { return gear[static_cast<unsigned>(s)]; }
    [[nodiscard]] bool young() const noexcept {
        const auto* n = std::get_if<NetherData>(&data);
        return age < 0 || (n && n->baby);
    }
    [[nodiscard]] float maximum(GroundSpecies type) const noexcept {
        if (const auto* w = std::get_if<wildlife::Data>(&data)) {
            if (const auto* dog = std::get_if<wildlife::Wolf>(w)) return dog->tamed_health ? 40.f : 8.f;
            if (const auto* panda = std::get_if<wildlife::Panda>(w); panda && panda->weak_health)
                return 10.f;
        }
        const auto* m = std::get_if<MountData>(&data);
        return m ? static_cast<float>(m->maximum) : ground_max_health(type);
    }
    [[nodiscard]] bool valid(GroundSpecies type) const noexcept {
        using enum GroundSpecies;
        const bool mount = horse_family(type) || type == camel;
        if (!equipped_species(type) || (!mount && !wild_age(type) && type != hoglin && type != strider && type != happy_ghast &&
            (age || forced_age || love || love_cause != PlayerKey{})) || love > 600 || forced_age < 0) return false;
        const bool pack = pack_species(type);
        if (pack) {
            const auto* m = std::get_if<MountData>(&data);
            if (!m || (!inventory.empty() && inventory.size() != m->columns() * 3U)) return false;
        } else if (inventory.size() > (type == allay ? 1U : (type == piglin || type == pillager || type == wandering_trader) ? 8U : 0U)) return false;
        const auto valid_item = [](const ItemStack& s) { return !s.empty() && s.count <= max_stack_size; };
        for (const auto& s : inventory) if (!valid_item(s) && (!pack || s != ItemStack{})) return false;
        for (std::size_t i = 0; i < gear.size(); ++i) {
            if ((!valid_item(gear[i]) && gear[i] != ItemStack{}) ||
                !(drop[i] >= 0.f && drop[i] <= 2.f)) return false;
            if ((i == 6 && type != horse && type != wolf && type != happy_ghast && !llama_species(type)) ||
                (i == 7 && ((!mount && type != strider) || llama_species(type))))
                if (!gear[i].empty() || drop[i] != 0.f) return false;
        }
        std::array<bool, gear_attributes.size()> seen{};
        for (auto attr : attributes) {
            const auto i = static_cast<unsigned>(attr);
            if (i >= seen.size() || seen[i]) return false;
            if (attr == GearAttribute::flight && type != happy_ghast && type != parrot && type != bee) return false;
            if (attr == GearAttribute::oxygen && !wild_species(type)) return false;
            seen[i] = true;
        }
        if (wild_species(type)) {
            if (!wild_love(type) && (love || love_cause != PlayerKey{})) return false;
            if (type == tadpole && forced_age) return false;
            const auto* w = std::get_if<wildlife::Data>(&data);
            return w && wildlife::valid(type, *w);
        }
        if (type == wither) {
            const auto* w = std::get_if<WitherData>(&data);
            return w && w->invulnerable >= 0;
        }
        if (type == snow_golem) return std::holds_alternative<SnowGolemData>(data);
        if (type == shulker) {
            const auto* s = std::get_if<ShulkerData>(&data);
            return s && s->face < 6 && s->peek <= 100 && s->color <= 16 &&
                   (!s->covered || seen[std::to_underlying(GearAttribute::armor)]);
        }
        if (type == guardian) return std::holds_alternative<std::monostate>(data);
        if (type == elder_guardian) {
            const auto* h = std::get_if<ElderHome>(&data);
            return h && (h->center ? within_border(*h->center) && h->radius > 0 : h->radius == 0);
        }
        if (type == giant) return std::holds_alternative<std::monostate>(data);
        if (type == creaking) {
            const auto* tree = std::get_if<CreakingData>(&data);
            return tree && tree->valid();
        }
        if (type == phantom) {
            const auto* f = std::get_if<PhantomData>(&data);
            return f && f->size >= 0 && f->size <= 64 && (!f->anchor || within_border(*f->anchor));
        }
        if (type == vex) {
            const auto* v = std::get_if<VexData>(&data);
            return v && (!v->bound || within_border(*v->bound));
        }
        if (raider_species(type)) {
            const auto* r = std::get_if<RaiderData>(&data);
            return r && r->valid(type);
        }
        if (type == strider) return std::holds_alternative<std::monostate>(data);
        if (type == happy_ghast) {
            const auto* h = std::get_if<HappyGhastData>(&data);
            return h && h->valid();
        }
        if (mount) {
            const auto* a = std::get_if<MountData>(&data);
            return a && a->species == type && a->valid(type == camel);
        }
        if (type == armor_stand) {
            const auto* a = std::get_if<StandData>(&data);
            return a && a->valid() && !pickup && std::ranges::all_of(drop, [](float x) { return x == 0.f; });
        }
        if (type == allay) {
            const auto* a = std::get_if<AllayData>(&data);
            return a && a->duplication >= 0 && (!a->note_block || a->note_block->valid());
        }
        const auto* n = std::get_if<NetherData>(&data);
        return n && n->overworld >= 0 && (!n->home || (type == piglin_brute && n->home->valid())) &&
               (!n->cannot_hunt || type == piglin || type == hoglin) && (!n->baby || type == piglin || type == zoglin) &&
               (type != zoglin || (!n->overworld && !n->immune));
    }
    bool operator==(const EquipmentProfile&) const = default;
};

} // namespace circuit::contracts
