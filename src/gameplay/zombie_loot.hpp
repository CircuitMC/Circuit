// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include "mob_loot.hpp"
#include <array>
#include <climits>
#include <memory>
#include <optional>
#include <string>

namespace circuit::gameplay::detail {
inline const std::string zombie_table{"minecraft:entities/zombie"};
inline constexpr SequenceIdHash zombie_hash{0xf5549fb67eceeb03ULL, 0x4c45b69e40dba4ceULL};
inline const std::string drowned_table{"minecraft:entities/drowned"};
inline constexpr SequenceIdHash drowned_hash{0x0132bb42c4601c8fULL, 0x2aad08fce179e2a7ULL};

inline constexpr SequenceIdHash skeleton_hash{0x4f83dd540fc869c7ULL, 0xe43aa3ca1e7372cfULL};
inline constexpr SequenceIdHash stray_hash{0xd75609c0a6d43b5bULL, 0x9d28e09227eb0d8eULL};
inline constexpr SequenceIdHash bogged_hash{0xc9bdc1ba3e89fb5fULL, 0xc8ec277a67ca729aULL};

inline constexpr SequenceIdHash piglin_hash{0x793941d11bfc05c2ULL, 0x557e817ca51ae2d0ULL};
inline constexpr std::array<SequenceIdHash, 4> fish_hashes{{
    {0xcc10ec546d1f676aULL, 0xf70fe3d70293298bULL}, // cod
    {0x0e8a296f8b93cd8fULL, 0xa96cefee966f31acULL}, // salmon
    {0x545d53b3c344ac34ULL, 0x01ffbae0fc122efaULL}, // tropical_fish
    {0xe5cf4bfff35643edULL, 0xd50b88ce7e872929ULL}, // pufferfish
}};
inline constexpr SequenceIdHash creeper_hash{0x6863479bde978baeULL, 0xea09ca04385aacb4ULL};
inline constexpr SequenceIdHash spider_hash{0xa156e1cbe4b9ddcfULL, 0x06b1d0daf66f4e24ULL};
inline constexpr SequenceIdHash cave_spider_hash{0x0b0d2c0f3c3d3d5bULL, 0xcbd4a636a1c9348dULL};
inline constexpr SequenceIdHash iron_golem_hash{0xfb439a7fbaf5a103ULL, 0x8f964a3b4f2249f7ULL};
inline constexpr SequenceIdHash slime_hash{0x4d3851b616408c8cULL, 0x787aad42dbd42d53ULL};
inline constexpr SequenceIdHash magma_cube_hash{0x1c0ef111aae5ff57ULL, 0xd44d5dbd445993d4ULL};
inline constexpr SequenceIdHash husk_hash{0x3c2b70d12dc2f30dULL, 0xc54f6485a3853c0aULL};
inline constexpr SequenceIdHash wither_skeleton_hash{0x5a9fe82fe5b3dea9ULL, 0x44ac0b3acb5ebf34ULL};
inline constexpr SequenceIdHash enderman_hash{0xa6dd84b6981b3414ULL, 0x4bec48c8de2830b3ULL};
inline constexpr SequenceIdHash warden_hash{0x930bb1beb2e6adedULL, 0xa25d828ce6a5e098ULL};
inline constexpr SequenceIdHash blaze_hash{0xa9ec152f9c889472ULL, 0xcb9b0580c2b91a9eULL};
inline constexpr SequenceIdHash ghast_hash{0x5b1e549b175eb78bULL, 0xfe3108509298ebc6ULL};
inline constexpr SequenceIdHash witch_hash{0x4be9888321dc796fULL, 0xf221b22df3592ddcULL};
inline constexpr SequenceIdHash cat_hash{0xdc5dfb222b5ee77fULL, 0x8e7e13a37e7fe6bbULL};
inline constexpr SequenceIdHash breeze_hash{0x89ecfb4dca170763ULL, 0xb8cbc5ab6d52c6daULL};
inline constexpr SequenceIdHash infected_hash{0x81cf840507349dbaULL, 0x2a6ebd4cf7fd59f3ULL};
inline constexpr std::array<SequenceIdHash, 51> equipment_hashes{{
    {0x763f1e5c2907462eULL, 0x88961b1db84c2cc3ULL}, // horse
    {0x24bf4f94e88f86d2ULL, 0x1c7ac3753736231aULL}, // armor_stand
    {0x256322d7cd25fe64ULL, 0x46738ef57443b071ULL}, // camel
    {0x050f499a2f9a0ccfULL, 0xbc6710f96788baeeULL}, // allay
    {0x9873a1588b440397ULL, 0xdd03278d58efaeadULL}, // hoglin
    {0x3540ab1c79f60c26ULL, 0xb1c8ba54209ab298ULL}, // piglin
    {0xc828fd19562a57b1ULL, 0xeef092217dda5a60ULL}, // piglin_brute
    {0x1c8789866da00538ULL, 0xdf2b825159d9625bULL}, // zoglin
    {0xe7e763a8d3ee683cULL, 0xe6ea2c524c7e0b9fULL}, // strider
    {0xbc25a06cb050f6bfULL, 0x146b9eada6a045a6ULL}, // donkey
    {0x4c679d200080eb9eULL, 0xa3371c4b2e6aa4a6ULL}, // mule
    {0x30e4da18cc9127e1ULL, 0x21c75c3f97aa465cULL}, // skeleton_horse
    {0xd17b8ca491e63c06ULL, 0xe97ef8e5e55bc0c7ULL}, // zombie_horse
    {0x27d1d5ca32afd0e1ULL, 0xfc4082104d0abab9ULL}, // llama
    {0x483fa57e3fd07828ULL, 0x3678e8e5f105e31bULL}, // trader_llama
    {0xf5396918b701b8b0ULL, 0xc032e3982b14cf74ULL}, // happy_ghast
    {0xffa6cadf63ba98d0ULL, 0xdb167127ecaf393eULL}, // pillager
    {0x225629b4261b6cffULL, 0xb9106462b85adcd1ULL}, // vindicator
    {0x408a07c01b664e6fULL, 0xb184bd0563136d14ULL}, // evoker
    {0xf52b478878ba8284ULL, 0xba8fd691a991049aULL}, // ravager
    {0xdb40a4ac3301e3e9ULL, 0x488f7f69a9f0fb5aULL}, // vex
    {0x77c56d4743370d13ULL, 0x5958ad026cbe26d4ULL}, // illusioner
    {0x868a837522ef8786ULL, 0x338caf85c47044f2ULL}, // wither
    {0x151b724962fd1257ULL, 0xc4e9b2afbaf5b9f6ULL}, // snow_golem
    {0x35fb0bc873f271f2ULL, 0xf0bebda4f1d8c137ULL}, // shulker
    {0xe862d54db922510dULL, 0x9219364a4a525ce6ULL}, // guardian
    {0xb29ffa7d6b2d2181ULL, 0x23990926ca2a6adfULL}, // elder_guardian
    {0x0583f503414191b5ULL, 0x7004291589f34d24ULL}, // phantom
    {0x3579b8883ffe30e4ULL, 0xb00d48a328007c02ULL}, // bat
    {0x64d75806e2dec659ULL, 0xdc4dec62df41f9bbULL}, // parrot
    {0xe7b310fba8132949ULL, 0xeebef3b16679afc0ULL}, // wolf
    {0x2069c53f23b48d69ULL, 0x8dd2d2dfc31d5511ULL}, // ocelot
    {0x90c6e96b8ad33bf3ULL, 0xbeb0c424a4f8da37ULL}, // turtle
    {0xd1debecea9b76c48ULL, 0xa17a5280a0ad83beULL}, // squid
    {0xe5e13ed3665c1396ULL, 0xb0576dbfaa16cf2eULL}, // glow_squid
    {0x383c79e8614b0277ULL, 0xf425037b9dafb466ULL}, // dolphin
    {0x24e1067d43f2de70ULL, 0x5dd5a4fb3826a33aULL}, // axolotl
    {0x2f68560267f3e67fULL, 0x8407be3a7398728aULL}, // frog
    {0x03b4238202b95d9bULL, 0x4bf3dc8d63d629e4ULL}, // tadpole
    {0x7b749fde217fb4e6ULL, 0x2b9b7d3827606e7fULL}, // bee
    {0x0952ebaea7ee9c5dULL, 0x23e897913e5c0314ULL}, // armadillo
    {0x22362a6b6ecdd52dULL, 0xc8da3a78979e1836ULL}, // goat
    {0x704be7efefb226d1ULL, 0x2ea37f6a7fb7e7a2ULL}, // panda
    {0xb4a82b08856c8101ULL, 0x2c12a202b11e3c50ULL}, // fox
    {0xeea1524ee8878676ULL, 0x15d6e2b784f14012ULL}, // rabbit
    {0xb068788846f0f928ULL, 0x4750afc5eaa8d142ULL}, // polar_bear
    {0x4588e30d5e7d376aULL, 0x486b61c7427861fbULL}, // mooshroom
    {0x11d46dd5cd305947ULL, 0x535a153244478e97ULL}, // sniffer
    {0xd4529c9431b9c8d5ULL, 0x255faf76e441a31dULL}, // wandering_trader
    {0xa4189ab57a43c415ULL, 0x384e5034e7f8eea8ULL}, // giant
    {0x85077020e4b5605dULL, 0x4bd8f19ee36f19b3ULL}, // creaking
}};
inline constexpr unsigned creature_pool_count = 78;

// A sweep can interleave multiple kills from each independent table.
[[nodiscard]] constexpr unsigned creature_pool(EntityKind kind) noexcept {
    if (const auto fish = fish_species(kind); fish != contracts::FishSpecies::none)
        return 5 + static_cast<unsigned>(fish);
    if (kind == EntityKind::creeper) return 10;
    if (kind == EntityKind::spider) return 11;
    if (kind == EntityKind::cave_spider) return 12;
    if (kind == EntityKind::iron_golem) return 13;
    if (kind == EntityKind::silverfish || kind == EntityKind::villager) return 14;
    if (kind == EntityKind::slime) return 15;
    if (kind == EntityKind::magma_cube) return 16;
    if (kind == EntityKind::husk) return 17;
    if (kind == EntityKind::wither_skeleton) return 18;
    if (kind == EntityKind::enderman) return 19;
    if (kind == EntityKind::warden) return 20;
    if (kind == EntityKind::blaze) return 21;
    if (kind == EntityKind::ghast) return 22;
    if (kind == EntityKind::witch) return 23;
    if (kind == EntityKind::cat) return 24;
    if (kind == EntityKind::breeze) return 25;
    if (kind == EntityKind::zombie_villager) return 26;
    if (wild_kind(kind)) return 55 + std::to_underlying(kind) - std::to_underlying(EntityKind::bat);
    if (kind == EntityKind::giant) return 76;
    if (kind == EntityKind::creaking) return 77;
    if (kind >= EntityKind::wither && equipped_kind(kind))
        return 49 + std::to_underlying(kind) - std::to_underlying(EntityKind::wither);
    if (kind >= EntityKind::happy_ghast && equipped_kind(kind))
        return 42 + std::to_underlying(kind) - std::to_underlying(EntityKind::happy_ghast);
    if (equipped_kind(kind)) return 27 + std::to_underlying(kind) - std::to_underlying(EntityKind::horse);
    if (kind == EntityKind::zombie) return 0;
    if (kind == EntityKind::drowned) return 1;
    if (kind == EntityKind::zombified_piglin) return 5;
    return 1 + static_cast<unsigned>(skeleton_species(kind));
}

// At most fifteen cargo stacks, one chest, eight equipment stacks
// and up to five table stacks for a laden pack animal. Preview rolls
// on a copy so that a refused secondary hit cannot consume the table.
struct CreatureDrops {
    RandomSequence sequence;
    std::array<contracts::ItemStack, 15 + 1 + contracts::gear_size + 5> stacks{};
    unsigned count{};
    int experience{};
    std::uint64_t launch{};
    EntityKind kind{EntityKind::zombie};
    bool named{};
    // Where the stacks of the kind's own table end, and where they begin.
    // The rest is worn, carried or always left.
    unsigned table_first{}, table_last{UINT_MAX};
    // What a pack's table gave instead of them.
    std::shared_ptr<mob_loot::Rolled> replacement{};
    template <typename F>
    void each(F&& f) const {
        for (unsigned i = 0; i < count; ++i) {
            if (replacement && i == table_first) for (const auto& stack : replacement->stacks) f(stack);
            if (!replacement || i < table_first || i >= table_last) f(stacks[i]);
        }
        if (replacement && count <= table_first) for (const auto& stack : replacement->stacks) f(stack);
    }
    [[nodiscard]] unsigned reserve() const noexcept;
    [[nodiscard]] bool can_emit(const RuleContext& ctx) const {
        // The identity allocator rejects a zero-size request. A lethal
        // hit with an empty drop list does not need a new identity.
        const auto needed = reserve();
        return !needed || (ctx.final_ids() && ctx.can_spawn_linked(needed));
    }
};

[[nodiscard]] CreatureDrops equipment_drops(const Entity&, RandomSequence, bool credited, bool loot, bool legacy,
                                            const GameData* data = nullptr);
[[nodiscard]] CreatureDrops ground_drops(const Entity&, RandomSequence, bool credited, int looting = 0);
[[nodiscard]] CreatureDrops spider_drops(const Entity&, RandomSequence, bool credited, int looting = 0);
[[nodiscard]] CreatureDrops creeper_drops(const Entity&, RandomSequence, bool credited, bool archer, int looting = 0);
[[nodiscard]] CreatureDrops fish_drops(const Entity&, RandomSequence, bool credited, bool smelt = false);
[[nodiscard]] CreatureDrops zombie_drops(const Entity&, RandomSequence, bool credited,
                                      const contracts::ItemStack& tipped = {}, int looting = 0, bool smelt = false, const GameData* data = nullptr);
[[nodiscard]] std::optional<CreatureDrops> preview_creature_drops(RuleContext&, const Entity&, bool credited,
                                                              const RandomSequence* previous = nullptr,
                                                              bool archer = false);
[[nodiscard]] std::optional<CreatureDrops> preview_weapon_drops(RuleContext&, const Entity&, bool credited,
                                                              const RandomSequence* previous, bool archer,
                                                              const contracts::ItemStack* weapon, bool direct,
                                                              mob_loot::Cursors* cursors = nullptr, bool returned_fireball = false);
// A death can charge sculk even when no item or experience roll ran.
void finish_creature_death(RuleContext&, const Entity&, contracts::Vec3 feet, const CreatureDrops*);
} // namespace circuit::gameplay::detail
