// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/animal_health.hpp>
#include <circuit/contracts/animal_strike.hpp>
#include <circuit/contracts/creeper_event.hpp>
#include <circuit/contracts/enderman.hpp>
#include <limits>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("animal melee records preserve one exact impact and the attacker's result flags") {
    static_assert(static_cast<unsigned>(TraceKind::animal_strike) == 59);
    static_assert(static_cast<unsigned>(TraceKind::animal_strike_sound) == 60);
    for (const auto kind : {AnimalSpecies::chicken, AnimalSpecies::cow, AnimalSpecies::sheep, AnimalSpecies::pig}) {
        for (const bool baby : {false, true}) {
            for (const float after : {3.5f, 0.5f, 0.0f}) {
                auto flags = strike::strong;
                if (after != 3.5f) flags |= strike::hit | strike::fresh | (std::uint64_t{6} << 32);
                if (!after) flags |= strike::killed;
                const AnimalStrike hit{{UINT64_C(4294967309)}, kind, baby, 3.5f, after, flags, {-0.125, -60.25, 4.75}};
                const auto pos = block_of(hit.feet);
                const TraceRecord a{{12, Phase::commands, 9, 17}, TraceKind::animal_strike, pos, hit.target.value,
                                    hit.health_bits(), hit.result_bits(), DimensionId::the_end};
                const TraceRecord b{{12, Phase::commands, 9, 18}, TraceKind::animal_strike_sound, pos,
                                    double_bits(hit.feet.x), double_bits(hit.feet.y), double_bits(hit.feet.z),
                                    DimensionId::the_end};
                require(animal_strike_data(a, b) == hit, "hit, immunity or death with full entity identity");
                require((a.b >> 32) == 0x40600000 && std::uint32_t(a.b) == std::bit_cast<std::uint32_t>(after) &&
                            ((a.c >> 16) & 255) == static_cast<unsigned>(kind) && bool(a.c & (1U << 24)) == baby,
                        "the result is independently readable");
            }
        }
    }
}

CIRCUIT_TEST("animal melee rejects mixed roots, invalid health, foreign flags and changed foot cells") {
    const AnimalStrike hit{{2}, AnimalSpecies::cow, false, 10, 9, strike::hit | strike::fresh, {0.5, 0, 0.5}};
    const TraceRecord a{{1, Phase::commands, 1, 1}, TraceKind::animal_strike, {}, 2, hit.health_bits(), hit.result_bits()};
    const TraceRecord b{{1, Phase::commands, 1, 2}, TraceKind::animal_strike_sound, {},
                        double_bits(hit.feet.x), double_bits(hit.feet.y), double_bits(hit.feet.z)};
    require(animal_strike_data(a, b) == hit, "complete pair");
    const auto rejects = [&](const auto& mutate) {
        auto first = a, last = b;
        mutate(first, last);
        require(!animal_strike_data(first, last), "invalid pair rejected");
    };
    rejects([](auto& x, auto&) { x.kind = TraceKind::player_strike; });
    rejects([](auto&, auto& y) { y.kind = TraceKind::player_impulse; });
    rejects([](auto& x, auto&) { x.a = 0; });
    rejects([](auto& x, auto&) { ++x.key.root; });
    rejects([](auto&, auto& y) { ++y.key.seq; });
    rejects([](auto& x, auto& y) { x.key.seq = UINT32_MAX; y.key.seq = 0; });
    rejects([](auto&, auto& y) { y.dimension = DimensionId::the_end; });
    rejects([](auto&, auto& y) { y.a = double_bits(-0.125); });
    rejects([](auto&, auto& y) { y.b = double_bits(1e30); });
    rejects([](auto&, auto& y) { y.c = double_bits(std::numeric_limits<double>::quiet_NaN()); });
    rejects([](auto& x, auto&) { x.b = UINT64_C(0x7fc000003f800000); });
    rejects([](auto& x, auto&) { x.b = UINT64_C(0x3f80000040000000); });
    rejects([](auto& x, auto&) { x.c |= strike::killed; });
    // Bit 512 marks a mace smash on this record. A smash is never a sweep
    // or a secondary hit, and an animal has no shield to disable.
    auto smash = a;
    smash.c |= strike::mob_smash;
    require(animal_strike_data(smash, b).has_value(), "a mace smash");
    rejects([](auto& x, auto&) { x.c |= strike::mob_smash | strike::sweep; });
    rejects([](auto& x, auto&) { x.c |= strike::mob_smash | strike::secondary; });
    rejects([](auto& x, auto&) { x.c |= strike::disabled; });
    rejects([](auto& x, auto&) { x.c |= 255U << 16; });
    rejects([](auto& x, auto&) { x.c |= 1U << 25; });
}

CIRCUIT_TEST("endermite melee uses its own tag and never admits a livestock species") {
    static_assert(static_cast<unsigned>(TraceKind::endermite_hurt) == 75);
    static_assert(static_cast<unsigned>(TraceKind::endermite_attack) == 76);
    const AnimalStrike bite{{UINT64_C(4294967309)}, {}, false, 8, 6.5f, strike::hit | strike::fresh, {.5, 0, .5}};
    const TraceRecord a{{1, Phase::commands, 1, 1}, TraceKind::endermite_hurt, {}, bite.target.value,
                        bite.health_bits(), bite.result_bits()};
    const TraceRecord b{{1, Phase::commands, 1, 2}, TraceKind::animal_strike_sound, {},
                        double_bits(bite.feet.x), double_bits(bite.feet.y), double_bits(bite.feet.z)};
    require(endermite_strike_data(a, b) == bite && !animal_strike_data(a, b), "typed contact");
    const auto rejects = [&](const auto& mutate) {
        auto first = a, last = b;
        mutate(first, last);
        require(!endermite_strike_data(first, last), "not an endermite hit");
    };
    rejects([](auto& x, auto&) { x.kind = TraceKind::animal_strike; });
    rejects([](auto& x, auto&) { x.c |= 1U << 16; });
    rejects([](auto& x, auto&) { x.c |= 1U << 24; });
    rejects([](auto& x, auto&) { ++x.b; x.b += UINT64_C(1) << 32; });
    rejects([](auto& x, auto&) { x.c |= strike::killed; });
    rejects([](auto&, auto& y) { ++y.key.seq; });
}

CIRCUIT_TEST("animal effect profile reads living hits with no health loss") {
    static_assert(strike::resisted == 16384 && animal_arrow_event::resisted == 8192);
    const AnimalStrike hit{{2}, AnimalSpecies::cow, false, 10, 10, strike::hit | strike::fresh | strike::resisted,
                           {0.5, 0, 0.5}};
    const TraceRecord a{{1, Phase::commands, 1, 1}, TraceKind::animal_strike, {}, 2, hit.health_bits(), hit.result_bits()};
    const TraceRecord b{{1, Phase::commands, 1, 2}, TraceKind::animal_strike_sound, {},
                        double_bits(hit.feet.x), double_bits(hit.feet.y), double_bits(hit.feet.z)};
    require(animal_strike_data(a, b) == hit, "fresh contact can be fully resisted");
    const auto reject = [&](auto mutate) {
        auto entry = a;
        mutate(entry);
        require(!animal_strike_data(entry, b), "inconsistent resisted contact");
    };
    auto unmarked = a;
    unmarked.c ^= strike::resisted;
    require(animal_strike_data(unmarked, b).has_value(), "something other than Resistance took the hit");
    reject([](auto& e) { e.c ^= strike::hit | strike::fresh; });
    reject([](auto& e) { e.c |= strike::killed; });
    reject([](auto& e) { e.c |= std::uint64_t{1} << 32; });
    reject([](auto& e) { --e.b; });
    using namespace animal_arrow_event;
    require(valid_source(TraceKind::player_arrow_source, resisted) &&
            valid_source(TraceKind::player_splash_source, resisted) &&
            valid_source(TraceKind::animal_magic_hurt, resisted | wither) &&
            !valid_source(TraceKind::animal_magic_hurt, resisted | wither | instant_damage) &&
            !valid_source(TraceKind::animal_arrow_burn, resisted | 256) &&
            !valid_source(TraceKind::animal_lava_hurt, resisted | (1U << 14)), "a living wound with one source");
}

CIRCUIT_TEST("animal effect profile preserves old fall payloads and rejects forged resistance fields") {
    const auto previous = encode_animal_health(7.25f);
    require(read_fall_health(6, previous) == 6 && read_fall_health(0, 4) == 0 &&
            !read_fall_health(previous, previous) && !read_fall_health(7, 6), "plain falls still require a loss");
    for (const auto amp : {4, 5, 127, 255}) {
        const auto after = encode_resisted_fall(7.25f, static_cast<std::uint8_t>(amp));
        require(read_fall_health(after, previous) == 7.25f && !read_animal_health(after),
                "only a fall can read its source-specific extension");
        for (const auto bit : {0, 32, 33, 47, 56, 62, 63})
            require(!read_fall_health(after ^ (std::uint64_t{1} << bit), previous), "modified life or reserved bit");
        require(!read_fall_health(after, 7) && !read_fall_health(after, 0) &&
                !read_fall_health(after, after), "no changed or missing pre-impact life");
    }
    require(!read_fall_health(resisted_fall | (std::uint64_t{3} << 48) | 9, 9) &&
            !read_fall_health(encode_resisted_fall(0, 4), 0) && !read_fall_health(UINT64_MAX, 10),
            "incomplete resistance and noncanonical encodings do not authorize an equal pair");
}

CIRCUIT_TEST("zombie melee and projectile records keep the hostile identity separate from livestock and endermites") {
    static_assert(static_cast<unsigned>(TraceKind::hostile_hurt) == 97);
    static_assert(static_cast<unsigned>(TraceKind::hostile_attack) == 98);
    static_assert(static_cast<unsigned>(TraceKind::hostile_projectile_hurt) == 99);
    for (const bool baby : {false, true}) {
        const AnimalStrike hit{{UINT64_C(4294967309)}, {}, baby, 20, 19.06f, strike::hit | strike::fresh, {.5, 0, .5}};
        const TraceRecord a{{1, Phase::commands, 1, 1}, TraceKind::hostile_hurt, {}, hit.target.value,
                            hit.health_bits(), hit.result_bits()};
        const TraceRecord b{{1, Phase::commands, 1, 2}, TraceKind::animal_strike_sound, {},
                            double_bits(hit.feet.x), double_bits(hit.feet.y), double_bits(hit.feet.z)};
        require(hostile_strike_data(a, b) == hit && !endermite_strike_data(a, b) && !animal_strike_data(a, b),
                "a zombie strike has a distinct record");
        const auto rejects = [&](const auto& mutate) {
            auto first = a, last = b;
            mutate(first, last);
            require(!hostile_strike_data(first, last), "invalid hostile strike pair");
        };
        rejects([](auto& x, auto&) { x.c |= 1U << 16; });
        rejects([](auto& x, auto&) { x.kind = TraceKind::endermite_hurt; });
        rejects([](auto& x, auto&) { x.b += UINT64_C(1) << 32; });
        rejects([](auto& x, auto&) { x.c |= strike::killed; });
        rejects([](auto&, auto& y) { ++y.key.seq; });
        rejects([](auto&, auto& y) { y.dimension = DimensionId::the_end; });
        require(describe(a).contains(" hostile_hurt "), "melee trace name");
    }
    TraceRecord event{{1, Phase::commands, 1, 1}, TraceKind::hostile_attack, {}, 12, 34, 56};
    require(describe(event).contains(" hostile_attack "), "attack trace name");
    event.kind = TraceKind::hostile_projectile_hurt;
    require(describe(event).contains(" hostile_projectile_hurt "), "projectile trace name");
}

CIRCUIT_TEST("zombie injury fields preserve the earlier health limit and reject noncanonical forms") {
    namespace hit = animal_arrow_event;
    static_assert(hit::zombie == (1U << 19));
    static_assert(hostile_baby == (1ULL << 61) && hostile_fall == (1ULL << 62));
    for (float hp : {0.f, .25f, 1.f, 3.125f, 8.f, 9.75f, 10.f, 10.01f, 19.06f, 20.f}) {
        const auto bits = encode_hostile_health(hp);
        require(read_hostile_health(bits) == hp && (hp <= 10.f) == (encode_animal_health(hp) == bits) &&
                read_animal_health(bits).has_value() == (hp <= 10.f), "health ranges remain distinct");
        for (bool baby : {false, true}) {
            const auto fall = encode_hostile_fall(hp, baby);
            require(bool(fall & hostile_baby) == baby && !read_fall_health(fall, 10) &&
                    read_hostile_fall_health(fall, 20).has_value() == (hp < 20.f) &&
                    !read_hostile_fall_health(fall, bits) && !read_hostile_fall_health(fall & ~hostile_fall, 20) &&
                    !read_hostile_fall_health(fall | resisted_fall, 20), "unambiguous fall with positive loss");
        }
    }
    for (float hp : {20.01f, 21.f, 44.f, 1024.f}) {
        const auto bits = encode_hostile_health(hp);
        require(bits >> 31 == 3 && read_hostile_health(bits) == hp && read_hostile_health(bits & ~(1ULL << 31)) != hp &&
                encode_animal_health(hp) == bits && read_animal_health(encode_animal_health(12.f)) == 12.f &&
                !read_hostile_health(encode_animal_health(12.f)), "health above the limit of the kind has its own form");
    }
    for (float hp : {-0.f, -1.f, 1024.5f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()})
        require(encode_hostile_health(hp) == UINT64_MAX && !read_hostile_health(encode_hostile_health(hp)),
                "finite bounds without negative zero");
    require(!read_hostile_health((1ULL << 32) | std::bit_cast<std::uint32_t>(15.f)) &&
            !read_hostile_health(21), "an integer must use its short representation");
    const auto where = (std::uint64_t{0xfffffff0} << 32) | hit::zombie | 512U;
    for (auto kind : {TraceKind::animal_arrow_burn, TraceKind::player_arrow_source,
                      TraceKind::player_splash_source, TraceKind::animal_lava_hurt})
        require(hit::valid_source(kind, where) && !hit::valid_source(kind, where | 1) &&
                !hit::valid_source(kind, where | (1U << 18)), "only zero species with the new bit");
    require(hit::valid_source(TraceKind::animal_environment_hurt, where | hit::environment_flags(hit::Environment::in_fire)) &&
            hit::valid_source(TraceKind::animal_environment_hurt, where | (9U << 14)) &&
            hit::environment(where | (9U << 14)) == hit::Environment::lightning_bolt &&
            !hit::valid_source(TraceKind::animal_environment_hurt, where | (10U << 14)) &&
            !hit::valid_source(TraceKind::player_arrow_source, where | (9U << 14)),
            "lightning is a dedicated environmental source");
}

CIRCUIT_TEST("drowned identity requires hostile melee, projectile and landing records") {
    namespace hit = animal_arrow_event;
    static_assert(static_cast<unsigned>(TraceKind::drowned_conversion) == 107);
    static_assert(hit::drowned == 1U << 20 && strike::drowned == 1ULL << 15 && hostile_drowned == 1ULL << 60);
    for (const auto source : {TraceKind::firework_damage_source, TraceKind::player_arrow_source,
                              TraceKind::piercing_arrow_source, TraceKind::player_splash_source}) {
        const auto flags = hit::zombie | hit::drowned;
        require(hit::valid_source(source, flags) && hit::valid_source(source, flags | 512) &&
                hit::valid_source(source, 0) && hit::valid_source(source, hit::zombie) &&
                !hit::valid_source(source, hit::drowned) && !hit::valid_source(source, flags | 1) &&
                !hit::valid_source(source, flags | (1U << 22)), "distinct projectile identity");
    }
    for (bool baby : {false, true}) {
        const auto old = encode_hostile_fall(7.f, baby);
        const auto bits = encode_hostile_fall(7.f, baby, true);
        require(bits == (old | hostile_drowned) && read_hostile_fall_health(bits, 8) == 7.f &&
                !read_hostile_fall_health(bits & ~hostile_fall, 8) && !read_fall_health(bits, 8),
                "the drowned bit never authorizes a livestock or malformed fall");
    }
    AnimalStrike hit_data{{7}, {}, false, 8.f, 7.f, strike::hit | strike::fresh | strike::drowned, {.5, 0, .5}};
    TraceRecord first{{1, Phase::commands, 1, 1}, TraceKind::hostile_hurt, {}, 7, hit_data.health_bits(), hit_data.result_bits()};
    const TraceRecord last{{1, Phase::commands, 1, 2}, TraceKind::animal_strike_sound, {},
                           double_bits(.5), double_bits(0.), double_bits(.5)};
    require(hostile_strike_data(first, last) == hit_data, "drowned attack identity");
    first.kind = TraceKind::endermite_hurt;
    require(!endermite_strike_data(first, last), "reject a disguised endermite");
    first.kind = TraceKind::animal_strike;
    hit_data.species = AnimalSpecies::cow;
    first.c = hit_data.result_bits();
    require(!animal_strike_data(first, last), "reject disguised livestock");
    first.kind = TraceKind::drowned_conversion;
    require(describe(first).contains(" drowned_conversion "), "conversion trace name");
}

CIRCUIT_TEST("drowned contact flags preserve the species, cause, age and exact health independently") {
    namespace hit = animal_arrow_event;
    static_assert(hit::submerged == 1U << 21 && strike::submerged == 1ULL << 25 && hostile_submerged == 1ULL << 59);
    constexpr auto aquatic = hit::zombie | hit::drowned | hit::submerged;
    for (const auto source : {TraceKind::firework_damage_source, TraceKind::player_arrow_source,
                              TraceKind::piercing_arrow_source, TraceKind::player_splash_source,
                              TraceKind::animal_arrow_burn, TraceKind::animal_lava_hurt, TraceKind::animal_magic_hurt}) {
        require(hit::valid_source(source, aquatic | 512U) && hit::valid_source(source, aquatic | 256U) &&
                !hit::valid_source(source, aquatic | 1U) && !hit::valid_source(source, aquatic | (1U << 22)) &&
                !hit::valid_source(source, hit::submerged) && !hit::valid_source(source, hit::zombie | hit::submerged) &&
                !hit::valid_source(source, hit::drowned | hit::submerged), "water cannot supply a missing identity");
    }
    for (unsigned cause = 0; cause < 16; ++cause) {
        const auto value = static_cast<hit::Environment>(cause);
        const auto flags = aquatic | hit::environment_flags(value);
        require(hit::valid_source(TraceKind::animal_environment_hurt, flags) == ((cause >= 1 && cause <= 9) ||
                    value == hit::Environment::generic || value == hit::Environment::named /* both by /damage */) &&
                hit::environment(flags) == value && !hit::valid_source(TraceKind::animal_environment_hurt, flags ^ hit::drowned),
                "environment bits are separate from water contact");
    }
    for (bool baby : {false, true}) {
        const auto dry = encode_hostile_fall(7.25f, baby, true);
        const auto wet = encode_hostile_fall(7.25f, baby, true, true);
        require((dry | hostile_submerged) == wet && read_hostile_fall_health(wet, 9) == 7.25f &&
                !read_hostile_fall_health(wet ^ hostile_drowned, 9) && !read_hostile_fall_health(wet ^ hostile_fall, 9) &&
                !read_hostile_fall_health(wet | (1ULL << 58), 9) && !read_fall_health(wet, 9) &&
                encode_hostile_fall(7.25f, baby, false, true) == UINT64_MAX, "only drowned can have a wet landing");
        AnimalStrike event{{41}, {}, baby, 20.f, 16.5f, strike::hit | strike::fresh |
                           strike::drowned | strike::submerged | (3ULL << 32), {.5, 0, .5}};
        TraceRecord first{{1, Phase::commands, 1, 1}, TraceKind::hostile_hurt, {},
                          41, event.health_bits(), event.result_bits()};
        const TraceRecord last{{1, Phase::commands, 1, 2}, TraceKind::animal_strike_sound, {},
                               double_bits(.5), double_bits(0.), double_bits(.5)};
        require(hostile_strike_data(first, last) == event, "contact does not touch the indicator count or baby bit");
        first.c &= ~strike::drowned;
        require(!hostile_strike_data(first, last), "reject a wet ordinary zombie marker");
        first.kind = TraceKind::endermite_hurt;
        require(!endermite_strike_data(first, last), "reject a wet endermite marker");
        first.kind = TraceKind::animal_strike;
        first.c |= static_cast<std::uint64_t>(AnimalSpecies::cow) << 16;
        require(!animal_strike_data(first, last), "reject a wet livestock marker");
    }
}

CIRCUIT_TEST("trident feedback distinguishes players and drowned independently of their current IDs") {
    static_assert(static_cast<unsigned>(TraceKind::trident_throw_sound) == 108);
    static_assert(static_cast<unsigned>(TraceKind::trident_hit_sound) == 109);
    static_assert(static_cast<unsigned>(TraceKind::trident_damage_source) == 110);
    static_assert(static_cast<unsigned>(TraceKind::drowned_trident_source) == 111);
    namespace hit = animal_arrow_event;
    for (auto source : {TraceKind::trident_damage_source, TraceKind::drowned_trident_source}) {
        require(hit::valid_source(source, 0) && hit::valid_source(source, hit::zombie | hit::drowned | hit::submerged) &&
                !hit::valid_source(source, hit::wither) && !hit::valid_source(source, hit::instant_damage) &&
                !hit::valid_source(source, hit::environment_flags(hit::Environment::in_wall)), "typed impact");
        TraceRecord record{};
        record.kind = source;
        require(describe(record).contains(source == TraceKind::trident_damage_source ?
                                         " trident_damage_source " : " drowned_trident_source "), "source name");
    }
    require(!hit::valid_source(TraceKind::trident_throw_sound, 0) &&
            !hit::valid_source(TraceKind::trident_hit_sound, 0), "a sound cannot identify a projectile owner");
}


CIRCUIT_TEST("creeper cloud fully resisted undead landings require their own proof") {
    constexpr auto none = SkeletonSpecies::none;
    for (auto kind : {none, SkeletonSpecies::skeleton, SkeletonSpecies::stray, SkeletonSpecies::bogged}) {
        for (auto amp : {4, 5, 255}) for (bool baby : {false, true}) for (bool drowned : {false, true}) {
            if (kind != none && (baby || drowned)) continue;
            const auto hp = skeleton_max_health(kind);
            const auto before = encode_hostile_health(hp);
            const auto after = encode_resisted_undead_fall(hp, baby, drowned, drowned, kind,
                                                           static_cast<std::uint8_t>(amp));
            require(read_hostile_fall_health(after, before) == hp && !read_fall_health(after, before) &&
                    !read_hostile_fall_health(after, encode_hostile_health(hp - 1)),
                    "exact health and amplifier on an eligible target");
            for (const auto mask : {hostile_undead_resistance, hostile_zombified_piglin, hostile_creeper,
                                    hostile_creeper_silent, hostile_fall, resisted_fall, std::uint64_t{1} << 43})
                require(!read_hostile_fall_health(after ^ mask, before), "do not reinterpret another species proof");
        }
    }
    require(encode_resisted_undead_fall(3, false, false, false, none, 3) == UINT64_MAX &&
            encode_resisted_undead_fall(3, true, false, false, SkeletonSpecies::stray, 4) == UINT64_MAX &&
            encode_resisted_undead_fall(17, false, false, false, SkeletonSpecies::bogged, 4) == UINT64_MAX &&
            encode_resisted_undead_fall(0, false, false, false, none, 4) == UINT64_MAX,
            "forbid a partial reduction, impossible health and mixed species");
}

CIRCUIT_TEST("zombified piglin resisted landings require the exact amplifier and unchanged health") {
    for (const auto health : {1.f, 7.25f, 15.08f, 20.f}) for (bool baby : {false, true}) {
        const auto before = encode_hostile_health(health);
        for (auto amp : {4, 5, 255}) {
            const auto after = encode_resisted_piglin_fall(health, baby, static_cast<std::uint8_t>(amp));
            require(read_hostile_fall_health(after, before) == health && !read_fall_health(after, before) &&
                    !read_hostile_fall_health(after, before ^ 1) && !read_hostile_fall_health(after, 0),
                    "only unchanged positive health is admissible");
            for (std::uint64_t mask : {resisted_fall, hostile_fall, hostile_drowned, hostile_submerged,
                                       hostile_zombified_piglin, hostile_skeleton_mask, std::uint64_t{1} << 42})
                require(!read_hostile_fall_health(after ^ mask, before), "forged or unrelated species flag");
        }
        const auto ordinary = encode_hostile_fall(health, baby);
        require(!read_hostile_fall_health(ordinary | resisted_fall | (std::uint64_t{4} << 48), before) &&
                !read_hostile_fall_health(ordinary | hostile_zombified_piglin | resisted_fall |
                                          (std::uint64_t{3} << 48), before), "old hostile and weak amplifiers");
    }
    require(encode_resisted_piglin_fall(5, false, 3) == UINT64_MAX &&
            encode_resisted_piglin_fall(0, true, 4) == UINT64_MAX, "bad inputs fail closed");
}

CIRCUIT_TEST("zombified piglin feedback separates undead age from water and arrow ownership") {
    static_assert(static_cast<unsigned>(TraceKind::piglin_angry_sound) == 124);
    static_assert(static_cast<unsigned>(TraceKind::piglin_conversion) == 125);
    namespace hit = animal_arrow_event;
    static_assert(hit::zombified_piglin == (1U << 24) && strike::zombified_piglin == (1ULL << 28) &&
                  hostile_zombified_piglin == (1ULL << 56));
    for (bool baby : {false, true}) {
        const auto bits = hit::zombie | hit::zombified_piglin | (baby ? 512U : 0U);
        for (auto cause : {TraceKind::player_arrow_source, TraceKind::skeleton_arrow_source,
                           TraceKind::drowned_trident_source, TraceKind::firework_damage_source}) {
            require(hit::valid_source(cause, bits) && !hit::valid_source(cause, bits ^ hit::zombie) &&
                    !hit::valid_source(cause, bits | hit::submerged) && !hit::valid_source(cause, bits | hit::drowned) &&
                    !hit::valid_source(cause, bits | hit::skeleton_mask) && !hit::valid_source(cause, bits | (1U << 25)),
                    "piglin is the target of the shot");
        }
        const auto fall = encode_hostile_fall(13.5f, baby, false, false, SkeletonSpecies::none, true);
        require(read_hostile_fall_health(fall, 20) == 13.5f && bool(fall & hostile_baby) == baby &&
                !read_hostile_fall_health(fall | hostile_skeleton_mask, 20) &&
                !read_hostile_fall_health(fall | hostile_drowned, 20) &&
                !read_hostile_fall_health(fall | hostile_submerged, 20) &&
                !read_hostile_fall_health(fall | (1ULL << 55), 20), "strict fall shape");
        const AnimalStrike hit_record{{42}, {}, baby, 20.f, 18.f, strike::hit | strike::fresh |
                                      strike::zombified_piglin | (2ULL << 32), {.5, 0, .5}};
        TraceRecord first{{1, Phase::commands, 1, 1}, TraceKind::hostile_hurt, {},
                          42, hit_record.health_bits(), hit_record.result_bits()};
        const TraceRecord last{{1, Phase::commands, 1, 2}, TraceKind::animal_strike_sound, {},
                               double_bits(.5), double_bits(0.), double_bits(.5)};
        require(hostile_strike_data(first, last) == hit_record, "distinct strike subject");
        for (std::uint64_t other : {strike::submerged, strike::drowned, strike::skeleton_mask, std::uint64_t{1} << 29}) {
            first.c = hit_record.result_bits() | other;
            require(!hostile_strike_data(first, last), "unrelated species or reserved bit");
        }
    }
}

CIRCUIT_TEST("skeleton species survive hostile feedback without aliasing age, water or another damage source") {
    static_assert(static_cast<unsigned>(TraceKind::skeleton_shoot) == 118);
    static_assert(static_cast<unsigned>(TraceKind::skeleton_arrow_source) == 119);
    static_assert(static_cast<unsigned>(TraceKind::skeleton_conversion) == 120);
    namespace hit = animal_arrow_event;
    static_assert(hit::skeleton_mask == (3U << 22) && strike::skeleton_mask == (3ULL << 26) &&
                  hostile_skeleton_mask == (3ULL << 57));
    for (auto kind : {SkeletonSpecies::skeleton, SkeletonSpecies::stray, SkeletonSpecies::bogged}) {
        const auto flags = hit::zombie | hit::skeleton_flags(kind);
        for (auto source : {TraceKind::skeleton_arrow_source, TraceKind::player_arrow_source,
                            TraceKind::trident_damage_source, TraceKind::firework_damage_source}) {
            require(hit::valid_source(source, flags) && hit::skeleton_species(flags) == kind &&
                    !hit::valid_source(source, flags ^ hit::zombie) &&
                    !hit::valid_source(source, flags | 1U) && !hit::valid_source(source, flags | 512U) &&
                    !hit::valid_source(source, flags | hit::drowned) && !hit::valid_source(source, flags | hit::submerged) &&
                    !hit::valid_source(source, flags | (1U << 24)), "arrow and target identities are independent");
        }
        const auto fall = encode_hostile_fall(14.5f, false, false, false, kind);
        require(hostile_fall_species(fall) == kind && read_hostile_fall_health(fall, 16) == 14.5f &&
                !read_hostile_fall_health(fall | hostile_drowned, 16) &&
                !read_hostile_fall_health(fall | hostile_baby, 16) &&
                !read_hostile_fall_health(fall | (1ULL << 56), 16) &&
                encode_hostile_fall(14.5f, true, false, false, kind) == UINT64_MAX &&
                encode_hostile_fall(14.5f, false, true, true, kind) == UINT64_MAX,
                "an adult skeleton has no zombie subtype");
        const AnimalStrike event{{42}, {}, false, 16.f, 14.5f, strike::hit | strike::fresh |
                                 strike::skeleton_flags(kind) | (2ULL << 32), {.5, 0, .5}};
        TraceRecord first{{1, Phase::commands, 1, 1}, TraceKind::hostile_hurt, {},
                          42, event.health_bits(), event.result_bits()};
        const TraceRecord last{{1, Phase::commands, 1, 2}, TraceKind::animal_strike_sound, {},
                               double_bits(.5), double_bits(0.), double_bits(.5)};
        require(hostile_strike_data(first, last) == event && strike::skeleton_species(first.c) == kind,
                "strike identity does not change the indicator count");
        const std::uint64_t invalid[]{strike::drowned, strike::submerged, 1ULL << 24, 1ULL << 28};
        for (auto extra : invalid) {
            first.c = event.result_bits() | extra;
            require(!hostile_strike_data(first, last), "no contradictory species or reserved bit");
        }
        first.c = event.result_bits();
        first.kind = TraceKind::endermite_hurt;
        require(!endermite_strike_data(first, last), "no disguised endermite");
        first.kind = TraceKind::animal_strike;
        first.c |= static_cast<std::uint64_t>(AnimalSpecies::cow) << 16;
        require(!animal_strike_data(first, last), "no disguised animal");
    }
    require(!hit::valid_source(TraceKind::skeleton_shoot, 0) && !hit::valid_source(TraceKind::skeleton_conversion, 0) &&
            hit::valid_source(TraceKind::skeleton_arrow_source, 0), "only an impact identifies the shooter");
    for (auto kind : {TraceKind::skeleton_shoot, TraceKind::skeleton_arrow_source, TraceKind::skeleton_conversion}) {
        TraceRecord record{};
        record.kind = kind;
        require(describe(record).contains(" skeleton_"), "readable skeleton trace");
    }
}

CIRCUIT_TEST("bogged shearing keeps its own action distinct from sheep and projectile contacts") {
    static_assert(static_cast<unsigned>(TraceKind::sheep_sheared) == 41);
    static_assert(static_cast<unsigned>(TraceKind::bogged_sheared) == 121);
    TraceRecord record{};
    record.kind = TraceKind::bogged_sheared;
    require(describe(record).contains(" bogged_sheared") && !animal_arrow_event::valid_source(record.kind, 0),
            "separate bogged receipt");
}
CIRCUIT_TEST("fish impact identities keep their species separate from land animals and undead") {
    namespace hit = animal_arrow_event;
    static_assert(static_cast<unsigned>(TraceKind::fish_flop) == 134);
    static_assert(pufferfish_sound::valid(1, pufferfish_sound::pack(2, 1.05f)));
    static_assert(pufferfish_sound::valid(1, pufferfish_sound::pack(0, .86f)));
    static_assert(!pufferfish_sound::valid(0, pufferfish_sound::pack(2, 1.f)));
    static_assert(!pufferfish_sound::valid(1, pufferfish_sound::pack(1, 1.f)));
    static_assert(!pufferfish_sound::valid(2, pufferfish_sound::pack(1, 0.f)));
    static_assert(!pufferfish_sound::valid(2, pufferfish_sound::pack(1, 1.f) | 256));
    static_assert(static_cast<unsigned>(TraceKind::fish_captured) == 126);
    static_assert(static_cast<unsigned>(TraceKind::pufferfish_mob_source) == 133);
    static_assert(hit::fish_mask == 7U << 25 && strike::fish_mask == 7ULL << 29);
    static_assert(hit::fish_silent == 1U << 28 && strike::fish_silent == 1ULL << 25);
    for (auto kind : {TraceKind::fish_captured, TraceKind::fish_released, TraceKind::fish_hurt,
                      TraceKind::pufferfish_puff, TraceKind::pufferfish_sting, TraceKind::pufferfish_poison,
                      TraceKind::fish_projectile_hurt, TraceKind::pufferfish_mob_source}) {
        TraceRecord record{};
        record.kind = kind;
        require(describe(record).contains("fish"), "each action has a readable name");
    }
    for (auto kind : {FishSpecies::cod, FishSpecies::salmon, FishSpecies::tropical_fish, FishSpecies::pufferfish}) {
        for (bool silent : {true, false}) {
            const auto flags = hit::fish_flags(kind) | (silent ? hit::fish_silent : 0);
            require(hit::fish_species(flags) == kind && hit::valid_source(TraceKind::trident_damage_source, flags) &&
                    hit::valid_source(TraceKind::animal_environment_hurt, flags | hit::environment_flags(hit::Environment::drown)) &&
                    !hit::valid_source(TraceKind::animal_arrow_burn, flags | hit::zombie) &&
                    !hit::valid_source(TraceKind::player_arrow_source, flags | 1) &&
                    !hit::valid_source(TraceKind::player_arrow_source, flags | 512) &&
                    !hit::valid_source(TraceKind::player_arrow_source, flags | hit::fish_mask), "distinct damage identities");
            AnimalStrike strike_data{{17}, {}, false, 3.f, 2.f, strike::hit | strike::fresh | strike::fish_flags(kind) |
                                    (silent ? strike::fish_silent : 0) | (1ULL << 32), {.5, 0., .5}};
            TraceRecord first{{2, Phase::commands, 1, 1}, TraceKind::fish_hurt, {}, 17, strike_data.health_bits(),
                              strike_data.result_bits()};
            const TraceRecord foot{{2, Phase::commands, 1, 2}, TraceKind::animal_strike_sound, {},
                                   double_bits(.5), double_bits(0.), double_bits(.5)};
            require(fish_strike_data(first, foot) == strike_data && strike::fish_species(strike_data.flags) == kind,
                    "species with an independent damage indicator count");
            for (auto bit : {1ULL << 16, 1ULL << 24, 1ULL << 26, 1ULL << 28, 7ULL << 29}) {
                first.c = strike_data.result_bits() | bit;
                require(!fish_strike_data(first, foot), "foreign flags on a fish contact");
            }
            first.c = strike_data.result_bits() & ~strike::fish_mask;
            require(!fish_strike_data(first, foot), "every contact has a species");
            first.kind = TraceKind::hostile_hurt;
            first.c = strike_data.result_bits();
            require(!hostile_strike_data(first, foot), "high bits cannot hide an undead contact");
        }
    }
    require(hit::valid_source(TraceKind::pufferfish_mob_source, hit::zombie) &&
            !hit::valid_source(TraceKind::pufferfish_sting, 0) &&
            !hit::valid_source(TraceKind::trident_damage_source, hit::fish_silent), "source and silence constraints");
    const auto poison = splash_effect::pack(18, 0, 120, false, true, true, true) | pufferfish_poison::silent;
    require(splash_effect::level{poison}.duration() == 120 && splash_effect::level{poison}.added() &&
            splash_effect::level{poison}.id() == 18, "silence leaves the poison level intact");
}

CIRCUIT_TEST("creeper fuse records retain their signed sound origin and distinguish ignition from countdown") {
    using namespace creeper_event;
    static_assert(static_cast<unsigned>(TraceKind::creeper_fuse) == 136);
    const Vec3 at{-1.e-6, -48.125, 12.75};
    for (auto code : {Action::start, Action::flint, Action::charge, Action::cancel}) {
        TraceRecord e{{}, TraceKind::creeper_fuse, block_of(at), 23, 0, payload(code, at)};
        const bool manual = code == Action::flint || code == Action::charge;
        e.key.phase = manual ? Phase::commands : Phase::entities;
        e.key.root = e.a;
        require((action(e) == code) == !manual && origin(e) == Vec3{0., -48.125, 12.75} && pitch(e) == 0.f,
                "a silent subject can start swelling but an ignition tool still plays its sound");
        e.b = std::bit_cast<std::uint32_t>(.875f);
        require((action(e) == code) == (code != Action::cancel), "no sound on cancel");
        e.b = 0;
        for (const auto bits : {0x80000000ULL, 0x7fc00000ULL, 0x7f800000ULL, 1ULL << 32}) {
            auto bad = e;
            bad.b = bits;
            require(action(bad) == Action{}, "negative zero, nonfinite pitch or foreign bits");
        }
        auto foreign = e;
        foreign.c |= 1ULL << 15;
        require(action(foreign) == Action{}, "reserved action bits");
        foreign = e;
        foreign.a = 0;
        require(action(foreign) == Action{}, "missing subject");
        if (manual) e.b = std::bit_cast<std::uint32_t>(.9f);
        e.key.phase = manual ? Phase::entities : Phase::commands;
        require(action(e) == Action{}, "phase mismatch");
    }
}

CIRCUIT_TEST("creeper fuse pairs manual tool sounds with the user and preserves blast identity") {
    using namespace creeper_event;
    const Vec3 feet{1.5, -60, -2.5};
    TraceRecord source{{}, TraceKind::creeper_igniter, block_of(feet), 9, 17, 32};
    auto e = source;
    e.kind = TraceKind::creeper_fuse;
    ++e.key.seq;
    e.b = std::bit_cast<std::uint32_t>(1.1f) | offhand | broken;
    e.c = payload(Action::flint, feet);
    require(ignition(source, e) && pitch(e) == 1.1f, "offhand tool break");
    e.c = payload(Action::charge, feet);
    require(!ignition(source, e), "a spent fire charge cannot be a broken tool");
    e.b &= ~broken;
    require(ignition(source, e), "offhand charge");
    ++source.key.root;
    require(!ignition(source, e), "different admission");
    source.kind = TraceKind::creeper_blast_source;
    source.key.phase = Phase::entities;
    source.key.root = source.a;
    source.b = 16;
    source.c = 1;
    require(blast(source), "charged radius eight");
    source.b = 15;
    require(!blast(source), "unreachable odd boosted power");
    source.b = 0;
    source.c = 0;
    require(blast(source), "empty detonation");
    source.c = 2;
    require(!blast(source), "foreign effects");
}

CIRCUIT_TEST("creeper damage keeps silent variants distinct from undead and fish") {
    namespace hit = animal_arrow_event;
    for (const bool silent : {false, true}) {
        const auto flags = hit::creeper | (silent ? hit::creeper_silent : 0);
        require(!hit::valid_source(TraceKind::creeper_blast_source, flags) &&
                hit::valid_source(TraceKind::creeper_blast_source, flags | hit::zombie), "hostile marker");
        for (auto extra : {512U, hit::zombified_piglin, hit::skeleton_mask, hit::drowned, hit::fish_mask}) {
            require(!hit::valid_source(TraceKind::player_arrow_source, flags | hit::zombie | extra), "alien target");
        }
        const AnimalStrike event{{13}, {}, false, 20.f, 17.f, strike::hit | strike::fresh |
                                 strike::creeper | strike::creeper_guard | (silent ? strike::creeper_silent : 0) |
                                 (1ULL << 32), {.5, 0., .5}};
        TraceRecord first{{3, Phase::commands, 1, 1}, TraceKind::hostile_hurt, {}, 13,
                          event.health_bits(), event.result_bits()};
        const TraceRecord foot{{3, Phase::commands, 1, 2}, TraceKind::animal_strike_sound, {},
                               double_bits(.5), double_bits(0.), double_bits(.5)};
        require(hostile_strike_data(first, foot) == event, "valid guarded pair");
        const std::uint64_t changes[]{strike::creeper, strike::creeper_guard, strike::drowned, 1ULL << 24,
                                      strike::zombified_piglin, strike::skeleton_mask};
        for (auto bits : changes) {
            first.c = event.result_bits() ^ bits;
            require(!hostile_strike_data(first, foot), "partial or mixed contact");
        }
        first.kind = TraceKind::fish_hurt;
        first.c = event.result_bits();
        first.b = (std::uint64_t{std::bit_cast<std::uint32_t>(3.f)} << 32) | std::bit_cast<std::uint32_t>(2.f);
        require(!fish_strike_data(first, foot), "a creeper cannot be read as a fish");
        const auto plain = encode_creeper_fall(7.5f, silent);
        const auto immune = encode_creeper_fall(12, silent, 4);
        require(read_hostile_fall_health(plain, 12) == 7.5f && read_hostile_fall_health(immune, 12) == 12 &&
                !read_hostile_fall_health(plain | hostile_baby, 12) &&
                !read_hostile_fall_health(plain | hostile_zombified_piglin, 12) &&
                !read_hostile_fall_health(immune ^ (1ULL << 50), 12) &&
                !read_hostile_fall_health(immune, 13), "fall damage, resistance and exact species");
    }
    require(!hit::valid_source(TraceKind::player_arrow_source, hit::creeper_silent | hit::zombie) &&
            !read_hostile_fall_health(encode_hostile_fall(10, false) | hostile_creeper_silent, 15), "stray silence");
}

CIRCUIT_TEST("spider injury traces reject relabelled strikes, mixed voices and forged landings") {
    namespace arrow = animal_arrow_event;
    static_assert(static_cast<unsigned>(TraceKind::spider_poison) == 155);
    for (bool cave : {false, true}) for (bool silent : {false, true}) {
        const auto flags = arrow::spider_flags(cave, silent);
        require(arrow::is_spider(flags) && arrow::is_cave_spider(flags) == cave &&
                arrow::valid_source(TraceKind::player_arrow_source, flags) &&
                arrow::valid_source(TraceKind::animal_environment_hurt,
                                    flags | arrow::environment_flags(arrow::Environment::in_wall)), "spider sound");
        for (auto mixed : {1u, 512u, arrow::drowned, arrow::submerged, arrow::skeleton_mask, arrow::zombified_piglin,
                           arrow::creeper, arrow::creeper_silent, arrow::undead_silent, arrow::fish_mask})
            require(!arrow::valid_source(TraceKind::player_arrow_source, flags | mixed), "incompatible actor flags");
        require(!arrow::valid_source(TraceKind::player_arrow_source, flags & ~arrow::zombie), "not a fish");
        const auto bits = strike::spider | (cave ? strike::cave_spider : 0) | (silent ? strike::spider_silent : 0);
        const AnimalStrike hit{{13}, {}, false, 7.f, 6.f, strike::hit | strike::fresh | bits, {.5, 0., .5}};
        TraceRecord event{{3, Phase::commands, 1, 1}, TraceKind::spider_hurt, {}, 13, hit.health_bits(), hit.result_bits()};
        const TraceRecord feet{{3, Phase::commands, 1, 2}, TraceKind::animal_strike_sound, {},
                               double_bits(.5), double_bits(0.), double_bits(.5)};
        require(spider_strike_data(event, feet) == hit, "spider strike");
        for (auto flag : {strike::zombified_piglin, strike::drowned, strike::creeper, strike::undead_silent}) {
            event.c = hit.result_bits() ^ flag;
            require(!spider_strike_data(event, feet), "wrong or missing identity");
        }
        event.c = hit.result_bits();
        event.kind = TraceKind::hostile_hurt;
        require(!hostile_strike_data(event, feet), "old hostile strikes exclude the spider signature");
        const auto fall = encode_spider_fall(7, cave, silent);
        require(read_hostile_fall_health(fall, 8) == 7 && !read_hostile_fall_health(fall, 7) &&
                read_hostile_fall_health(encode_spider_fall(7, cave, silent, 4), 7) == 7 &&
                !read_hostile_fall_health(encode_spider_fall(7, cave, silent, 4), 8) &&
                !read_hostile_fall_health(encode_spider_fall(7, cave, silent, 3), 7) &&
                !read_hostile_fall_health(fall, cave ? 13 : 17), "fall history and resistance");
        for (auto extra : {hostile_baby, hostile_drowned, hostile_undead_silent, hostile_creeper, hostile_creeper_silent})
            require(!read_hostile_fall_health(fall | extra, 8), "mixed landing");
    }
}

CIRCUIT_TEST("hostile spawn eggs preserve silent hits without reusing the creeper or player indicators") {
    namespace arrow = animal_arrow_event;
    static_assert(arrow::undead_silent == 0x80000000U);
    static_assert(strike::thorns == 2048 && strike::undead_silent == 2048);
    const auto sound = std::uint64_t{std::bit_cast<std::uint32_t>(std::int32_t{-480})} << 32;
    const auto muted = sound | arrow::zombie | arrow::undead_silent;
    require(arrow::valid_source(TraceKind::player_arrow_source, muted) &&
            arrow::valid_source(TraceKind::player_splash_source, muted | arrow::drowned | arrow::submerged) &&
            arrow::valid_source(TraceKind::animal_magic_hurt, muted | arrow::skeleton_mask | arrow::wither) &&
            !arrow::valid_source(TraceKind::player_arrow_source, muted | arrow::creeper) &&
            !arrow::valid_source(TraceKind::player_arrow_source, muted | arrow::creeper_silent) &&
            !arrow::valid_source(TraceKind::player_arrow_source, sound | arrow::undead_silent) &&
            !arrow::valid_source(TraceKind::hostile_hurt, muted), "only undead with a valid projectile or environment");
    const AnimalStrike hit{{13}, {}, false, 7.f, 6.f, strike::hit | strike::fresh | strike::undead_silent,
                           {.5, 0., .5}};
    TraceRecord event{{3, Phase::commands, 1, 1}, TraceKind::hostile_hurt, {}, 13,
                      hit.health_bits(), hit.result_bits()};
    const TraceRecord feet{{3, Phase::commands, 1, 2}, TraceKind::animal_strike_sound, {},
                           double_bits(.5), double_bits(0.), double_bits(.5)};
    require(hostile_strike_data(event, feet) == hit, "undead swing");
    event.kind = TraceKind::endermite_hurt;
    require(!endermite_strike_data(event, feet), "wrong target");
    event.kind = TraceKind::hostile_hurt;
    event.c |= strike::creeper | strike::creeper_guard;
    require(!hostile_strike_data(event, feet), "mixed sound fields");
    require(read_hostile_fall_health(encode_hostile_fall(4, false) | hostile_undead_silent, 8) == 4 &&
            read_hostile_fall_health(encode_resisted_piglin_fall(8, true, 4) | hostile_undead_silent, 8) == 8 &&
            !read_hostile_fall_health(encode_creeper_fall(4, true) | hostile_undead_silent, 8) &&
            !read_hostile_fall_health(encode_hostile_fall(4, false) | hostile_undead_silent | hostile_creeper_silent, 8),
            "independent fall indicators");
}

CIRCUIT_TEST("husk and wither skeleton hit markers keep legacy zombies and ground mobs disjoint") {
    namespace cue = animal_arrow_event;
    static_assert(static_cast<unsigned>(TraceKind::undead_variant_hurt) == 187);
    static_assert(static_cast<unsigned>(TraceKind::undead_affliction) == 190);
    for (bool archer : {false, true}) for (bool silent : {false, true}) {
        const auto bits = cue::variant_flags(archer) | (silent ? cue::undead_silent : 0U);
        require(cue::is_variant(bits) && !cue::is_spider(bits) && !cue::is_slime(bits) &&
                cue::valid_source(TraceKind::player_arrow_source, bits) &&
                cue::valid_source(TraceKind::animal_environment_hurt,
                                  bits | cue::environment_flags(cue::Environment::freeze)),
                "an isolated damage cue for the new species");
        for (auto mixed : {1U, 1U << 18, cue::zombie, cue::drowned, cue::zombified_piglin, cue::submerged,
                           1U << 22, 1U << 23, cue::creeper, cue::fish_mask, cue::spider_silent})
            require(!cue::valid_source(TraceKind::player_arrow_source, bits ^ mixed), "mixed projectile signature");
        require(cue::valid_source(TraceKind::player_arrow_source, bits | 512U) == !archer,
                "only husks can be baby targets");
        const auto flags = strike::variant_flags(archer) | (silent ? strike::undead_silent : 0);
        AnimalStrike hit{{13}, {}, !archer, 20.f, 18.25f, strike::hit | strike::fresh | flags, {.5, 0., .5}};
        TraceRecord event{{3, Phase::commands, 1, 1}, TraceKind::undead_variant_hurt, {}, 13,
                          hit.health_bits(), hit.result_bits()};
        const TraceRecord feet{{3, Phase::commands, 1, 2}, TraceKind::animal_strike_sound, {},
                               double_bits(.5), double_bits(0.), double_bits(.5)};
        require(undead_variant_strike_data(event, feet) == hit, "melee signature");
        for (auto other : {TraceKind::silverfish_hurt, TraceKind::iron_golem_hurt, TraceKind::spider_hurt,
                           TraceKind::hostile_hurt, TraceKind::fish_hurt, TraceKind::animal_strike, TraceKind::slime_hurt}) {
            event.kind = other;
            require(!strike::melee_pair(event, feet, other), "retagged variant");
        }
        event.kind = TraceKind::undead_variant_hurt;
        for (auto bit : {15, 26, 27, 28, 29, 30, 31}) {
            event.c = hit.result_bits() ^ (1ULL << bit);
            require(!undead_variant_strike_data(event, feet), "isolated bit corruption");
        }
        for (std::uint8_t amplifier : {0, 4, 255}) {
            const auto prior = encode_hostile_health(20.f);
            const auto hp = amplifier ? 20.f : 7.25f;
            const auto fall = encode_variant_fall(hp, archer, !archer, amplifier) | (silent ? hostile_undead_silent : 0);
            require(variant_fall(fall) && read_hostile_fall_health(fall, prior) == hp &&
                    ground_fall_species(fall) == GroundSpecies{}, "falling or fully resisted");
            for (unsigned bit = 34; bit <= 40; ++bit)
                require(!read_hostile_fall_health(fall ^ (1ULL << bit), prior), "damaged signature");
            require(!read_hostile_fall_health(fall | hostile_drowned, prior), "drowned remains separate");
        }
    }
    require(encode_variant_fall(20, true, true) == UINT64_MAX &&
            !read_hostile_fall_health(encode_variant_fall(21, true, false), encode_hostile_health(20)),
            "no baby archer and no health over twenty");
}

CIRCUIT_TEST("slime trace guards bind sizes to separate contact and health encodings") {
    namespace cue = animal_arrow_event;
    static_assert(static_cast<unsigned>(TraceKind::slime_hurt) == 178);
    static_assert(static_cast<unsigned>(TraceKind::slime_sound) == 181);
    for (bool magma : {false, true}) for (bool silent : {false, true}) for (int n : {1, 2, 32, 127}) {
        const auto size = static_cast<std::uint8_t>(n);
        const auto type = magma ? GroundSpecies::magma_cube : GroundSpecies::slime;
        const float limit = ground_max_health(type, size);
        const auto impact = cue::slime_flags(magma, n == 1, silent);
        require(cue::is_slime(impact) && cue::ground_species(impact) == type &&
                cue::valid_source(TraceKind::player_arrow_source, impact) &&
                cue::valid_source(TraceKind::animal_environment_hurt,
                                  impact | cue::environment_flags(cue::Environment::freeze)), "slime projectile cue");
        for (auto mixed : {1U, 512U, cue::zombified_piglin, cue::creeper, cue::undead_silent,
                           cue::creeper_silent, cue::zombie, 1U << 22, 1U << 23, 1U << 18}) {
            require(!cue::valid_source(TraceKind::player_arrow_source, impact ^ mixed), "mixed source");
        }
        // Without both skeleton bits the same guard names an enderman.
        const auto other = cue::ground_species(impact ^ cue::skeleton_mask);
        require(other != GroundSpecies::slime && other != GroundSpecies::magma_cube, "the skeleton code selects slimes");
        const auto bits = strike::slime_flags(size, magma, silent);
        AnimalStrike hit{{13}, {}, false, limit, limit - .25f, strike::hit | strike::fresh | bits, {.5, 0., .5}};
        TraceRecord event{{3, Phase::commands, 1, 1}, TraceKind::slime_hurt, {}, 13, hit.health_bits(), hit.result_bits()};
        const TraceRecord feet{{3, Phase::commands, 1, 2}, TraceKind::animal_strike_sound, {},
                               double_bits(.5), double_bits(0.), double_bits(.5)};
        require(slime_strike_data(event, feet) == hit, "size-bearing melee record");
        if (size == 1) {
            auto first = hit;
            auto before_cap = event;
            for (const float initial : {1.5f, 14.f, 16.f, 17.f, 20.f, 21.f}) {
                first.before = initial;
                before_cap.b = first.health_bits();
                require(slime_strike_data(before_cap, feet).has_value() == (initial <= 16.f || initial == 20.f),
                        "pre-update egg and summon health bounds");
            }
            first.before = 16.f;
            first.after = 10.f;
            before_cap.b = first.health_bits();
            require(!slime_strike_data(before_cap, feet), "a damaging hit must apply the new size cap");
        }
        for (auto other : {TraceKind::silverfish_hurt, TraceKind::iron_golem_hurt, TraceKind::spider_hurt,
                           TraceKind::hostile_hurt, TraceKind::fish_hurt, TraceKind::animal_strike}) {
            event.kind = other;
            require(!strike::melee_pair(event, feet, other), "retagged slime strike");
        }
        event.kind = TraceKind::slime_hurt;
        for (const auto bit : {15, 23, 24, 27, 28, 29, 30, 31}) {
            event.c = hit.result_bits() ^ (1ULL << bit);
            require(!slime_strike_data(event, feet), "incomplete slime guard");
        }
        event.c = hit.result_bits() & ~strike::slime_size_mask;
        require(!slime_strike_data(event, feet), "zero multiplier");
        const auto fall = encode_ground_fall(type, limit - .25f, silent, 0, size == 1);
        require(ground_fall_species(fall) == type && small_slime_fall(fall) == (size == 1) &&
                read_hostile_fall_health(fall, encode_ground_health(type, limit)) == limit - .25f &&
                !read_hostile_fall_health(fall, 1025), "fall health");
        const auto sound = slime_sound::pack(size, magma, slime_sound::Action::jump);
        require(slime_sound::valid(sound) && !slime_sound::valid(sound | 768) &&
                !slime_sound::valid(sound & ~127ULL), "jump payload");
    }
    require(!read_ground_health(GroundSpecies::iron_golem, 101) &&
            !animal_arrow_event::valid_source(TraceKind::player_arrow_source,
                cue::ground_marker | cue::skeleton_mask), "old reserved markers");
}

CIRCUIT_TEST("equipped actors retain distinct fall and contact identities") {
    using enum GroundSpecies;
    for (auto type : {horse, armor_stand, camel, allay, hoglin, piglin, piglin_brute, zoglin, strider,
                      donkey, mule, skeleton_horse, zombie_horse, llama, trader_llama, happy_ghast,
                      pillager, vindicator, evoker, ravager, vex, illusioner,
                      wither, snow_golem, shulker, guardian, elder_guardian, phantom,
                      bat, parrot, wolf, ocelot, turtle, squid,
                      glow_squid, dolphin, axolotl, frog, tadpole, bee,
                      armadillo, goat, panda, fox, rabbit, polar_bear,
                      mooshroom, sniffer, wandering_trader, giant, creaking}) {
        const auto full = encode_ground_health(type, ground_max_health(type));
        for (bool silent : {false, true}) {
            const auto flags = animal_arrow_event::ground_flags(type, silent);
            require(animal_arrow_event::ground_species(flags) == type &&
                    animal_arrow_event::valid_source(TraceKind::player_arrow_source, flags), "coded arrow");
            const auto hp = type == creaking ? 0.f : 2.f; // it has a single health point
            const auto fall = encode_ground_fall(type, hp, silent);
            if (type == allay || type == happy_ghast || type == vex || type == wither || type == shulker ||
                type == phantom || type == bat || type == parrot || type == bee) {
                require(fall == UINT64_MAX, "airborne actor");
                continue;
            }
            require(ground_fall_species(fall) == type && read_hostile_fall_health(fall, full) == hp,
                    "fall with equipment");
            for (unsigned i = 34; i <= 45; ++i) {
                const auto changed = fall ^ (1ULL << i);
                require(!read_hostile_fall_health(changed, full), "one discriminator bit");
                for (unsigned j = i + 1; j <= 45; ++j)
                    require(!read_hostile_fall_health(changed ^ (1ULL << j), full), "two discriminator bits");
            }
        }
    }
}

CIRCUIT_TEST("fixed ground species traces bind the larger health ceiling to the actor") {
    using enum GroundSpecies;
    namespace arrow = animal_arrow_event;
    static_assert(static_cast<unsigned>(TraceKind::silverfish_hurt) == 158);
    static_assert(static_cast<unsigned>(TraceKind::iron_golem_projectile_hurt) == 163);
    for (const auto species : {silverfish, iron_golem, enderman, warden, blaze, ghast, witch, cat, breeze}) for (bool silent : {false, true}) {
        const auto flags = arrow::ground_flags(species, silent);
        require(arrow::ground_species(flags) == species && !arrow::is_spider(flags) &&
                arrow::valid_source(TraceKind::player_arrow_source, flags) &&
                arrow::valid_source(TraceKind::animal_environment_hurt,
                                    flags | arrow::environment_flags(arrow::Environment::lightning_bolt)), "mob identity");
        for (auto mixed : {1u, 512u, arrow::drowned, arrow::submerged,
                           species == enderman ? (1U << 22) : (airborne_species(species) || resident_species(species) || species == breeze) ? (1U << 18) : arrow::skeleton_mask, arrow::zombified_piglin,
                           arrow::creeper, arrow::creeper_silent, arrow::undead_silent})
            require(!arrow::valid_source(TraceKind::player_arrow_source, (species == warden || airborne_species(species) || resident_species(species) || species == breeze) ?
                                           flags ^ mixed : flags | mixed), "hybrid sound");
        require(!arrow::valid_source(TraceKind::player_arrow_source, flags & ~arrow::zombie) &&
                !arrow::valid_source(TraceKind::player_arrow_source,
                    flags & ~(species == warden ? arrow::submerged : species == enderman ? (1U << 18) : arrow::skeleton_mask)), "missing marker");
        const auto limit = ground_max_health(species);
        const auto kind = species == breeze ? TraceKind::breeze_hurt :
                          species == witch ? TraceKind::witch_hurt :
                          species == cat ? TraceKind::cat_hurt :
                          species == blaze ? TraceKind::blaze_hurt :
                          species == ghast ? TraceKind::ghast_hurt :
                          species == warden ? TraceKind::warden_hurt :
                          species == enderman ? TraceKind::enderman_hurt :
                          species == iron_golem ? TraceKind::iron_golem_hurt : TraceKind::silverfish_hurt;
        const auto bits = strike::ground_flags(species, silent);
        AnimalStrike hit{{13}, {}, false, limit, limit - .25f, strike::hit | strike::fresh | bits, {.5, 0., .5}};
        TraceRecord event{{3, Phase::commands, 1, 1}, kind, {}, 13, hit.health_bits(), hit.result_bits()};
        const TraceRecord feet{{3, Phase::commands, 1, 2}, TraceKind::animal_strike_sound, {},
                               double_bits(.5), double_bits(0.), double_bits(.5)};
        require(ground_strike_data(event, feet) == hit, "melee round trip");
        for (auto other : {TraceKind::breeze_hurt, TraceKind::witch_hurt, TraceKind::cat_hurt, TraceKind::blaze_hurt, TraceKind::ghast_hurt, TraceKind::warden_hurt, TraceKind::enderman_hurt, TraceKind::silverfish_hurt,
                           TraceKind::iron_golem_hurt, TraceKind::spider_hurt,
                           TraceKind::hostile_hurt, TraceKind::fish_hurt, TraceKind::animal_strike}) {
            if (other == kind) continue;
            event.kind = other;
            require(!strike::melee_pair(event, feet, other), "retagged strike");
        }
        event.kind = kind;
        for (auto flag : {strike::warden, strike::drowned, strike::enderman, strike::zombified_piglin, strike::iron_golem, strike::creeper,
                          strike::undead_silent}) {
            event.c = hit.result_bits() ^ flag;
            require(!ground_strike_data(event, feet), "invalid identity");
        }
        event.c = hit.result_bits();
        hit.before += 1;
        event.b = hit.health_bits();
        require(!ground_strike_data(event, feet), "health over maximum");
        const auto full = encode_ground_health(species, limit);
        const auto fall = encode_ground_fall(species, limit - .25f, silent);
        if (airborne_species(species) || species == cat || species == breeze) {
            require(fall == UINT64_MAX && !arrow::is_variant(flags) && !arrow::is_slime(flags) &&
                    read_ground_health(species, full) == limit && !read_ground_health(species, full + 1),
                    "fall-immune targets do not use the fall record");
            continue;
        }
        require(read_ground_health(species, full) == limit && !read_ground_health(species, full + 1) &&
                ground_fall_species(fall) == species && read_hostile_fall_health(fall, full) == limit - .25f &&
                read_hostile_fall_health(encode_ground_fall(species, limit, silent, 4), full) == limit &&
                !read_hostile_fall_health(encode_ground_fall(species, limit, silent, 3), full) &&
                !read_hostile_fall_health(fall, full + 1), "bounded fall health");
        for (const auto mask : {hostile_spider, hostile_baby, hostile_undead_silent, hostile_drowned,
                                hostile_zombified_piglin, hostile_creeper, ground_fall_mask})
            require(!read_hostile_fall_health(fall | mask, full), "mixed fall payload");
    }
    require(!read_hostile_health(100) && !read_ground_health(silverfish, 9) && !read_ground_health({}, 1) &&
            !read_hostile_fall_health(encode_hostile_fall(16, false), 100), "legacy lifetime bounds");
}

CIRCUIT_TEST("ground mob melee source binds both participants, cell, sequence and level") {
    static_assert(static_cast<unsigned>(TraceKind::mob_melee_source) == 169);
    static_assert(static_cast<unsigned>(TraceKind::iron_golem_repair) == 170);
    const TraceRecord sound{{5, Phase::entities, 19, 7}, TraceKind::animal_arrow_sound, {}, 22, 0,
                            animal_arrow_event::ground_flags(GroundSpecies::silverfish, true)};
    const TraceRecord source{{5, Phase::entities, 19, 8}, TraceKind::mob_melee_source, {}, 19, 22};
    const TraceRecord hit{{5, Phase::entities, 19, 9}, TraceKind::silverfish_projectile_hurt, {}, 22, 4, 8};
    require(mob_melee_group(sound, source, hit), "guard attacking silverfish");
    const TraceRecord boom{{5, Phase::entities, 19, 6}, TraceKind::warden_sonic, {1, 0, 2}, 19, 22};
    auto blast = source;
    blast.c = 1;
    require(mob_melee_group(sound, blast, hit, &boom) && !mob_melee_group(sound, source, hit, &boom) &&
            !mob_melee_group(sound, blast, hit), "169 requires an adjacent 212 for a sonic boom");
    for (int i = 0; i < 9; ++i) {
        auto wave = boom;
        if (i == 0) wave.a = 3;
        if (i == 1) wave.b = 2;
        if (i == 2) wave.c = 1;
        if (i == 3) wave.dimension = DimensionId::the_nether;
        if (i == 4) wave.kind = TraceKind::warden_attack;
        if (i == 5) ++wave.key.seq;
        if (i == 6) wave.key.root = 8;
        if (i == 7) wave.key.phase = Phase::commands;
        if (i == 8) wave.kind = TraceKind::warden_beam;
        require(!mob_melee_group(sound, blast, hit, &wave), "one sonic hit cannot borrow another actor or target");
    }
    for (int i = 0; i < 14; ++i) {
        auto voice = sound, actor = source, wound = hit;
        if (i == 0) actor.a = 0;
        if (i == 1) actor.b = actor.a;
        if (i == 2) actor.c = 1;
        if (i == 3) ++wound.key.seq;
        if (i == 4) ++voice.pos.x;
        if (i == 5) actor.dimension = DimensionId::the_nether;
        if (i == 6) actor.kind = TraceKind::player_arrow_source;
        if (i == 7) voice.key.phase = actor.key.phase = wound.key.phase = Phase::commands;
        if (i == 8) voice.a = 23;
        if (i == 9) actor.a = 25;
        if (i == 10) wound.kind = TraceKind::silverfish_hurt;
        if (i == 11) voice.c |= animal_arrow_event::creeper;
        if (i == 12) wound.kind = TraceKind::iron_golem_projectile_hurt;
        if (i == 13) wound.kind = TraceKind::hostile_projectile_hurt;
        require(!mob_melee_group(voice, actor, wound), "no cross-record identity borrowing");
    }
}

CIRCUIT_TEST("any creature is wounded by any cause, with and without damage") {
    namespace cue = animal_arrow_event;
    using enum TraceKind;
    std::vector<std::uint32_t> victims{0, cue::zombie, cue::zombie | cue::drowned, cue::zombie | cue::zombified_piglin,
        cue::zombie | cue::creeper, cue::variant_flags(false), cue::variant_flags(true),
        cue::spider_flags(false, false), cue::spider_flags(true, false)};
    for (auto i = static_cast<unsigned>(AnimalSpecies::chicken); i <= static_cast<unsigned>(AnimalSpecies::pig); ++i)
        victims.push_back(i);
    for (unsigned i = 1; i < 8; ++i) {
        if (valid_fish_species(static_cast<FishSpecies>(i))) victims.push_back(cue::fish_flags(static_cast<FishSpecies>(i)));
        if (skeleton_species_valid(static_cast<SkeletonSpecies>(i)))
            victims.push_back(cue::zombie | cue::skeleton_flags(static_cast<SkeletonSpecies>(i)));
    }
    const auto first = victims.size();
    for (unsigned i = 1; i <= static_cast<unsigned>(GroundSpecies::creaking); ++i) {
        const auto species = static_cast<GroundSpecies>(i);
        victims.push_back(slime_species(species) ? cue::slime_flags(species == GroundSpecies::magma_cube, false, false) :
                                                   cue::ground_flags(species, false));
        require(cue::ground_species(victims.back()) == species, "every ground species has a sound");
    }
    require(first == 9 + 4 + 4 + 3, "every other family");
    for (const auto victim : victims) {
        auto wound = command_applied;
        for (unsigned k = 0; k < 1024; ++k) if (contact_wound(victim, static_cast<TraceKind>(k))) {
            require(wound == command_applied, "one record for each kind");
            wound = static_cast<TraceKind>(k);
        }
        require(wound != command_applied, "a kind that nothing can strike");
        for (const auto taken : {0U, cue::resisted, 1024U}) {
            const TraceRecord sound{{5, Phase::entities, 19, 7}, animal_arrow_sound, {}, 22, 0, victim | taken};
            TraceRecord source{{5, Phase::entities, 19, 8}, mob_melee_source, {}, 19, 22, mob_contact::blow};
            TraceRecord hit{{5, Phase::entities, 19, 9}, wound, {}, 22, 4, taken ? 4U : 8U};
            const TraceRecord ward{{5, Phase::entities, 19, 6}, warden_attack, {}, 19, 22};
            require(mob_melee_group(sound, source, hit), "a blow of any creature");
            require(mob_melee_group(sound, source, hit, &ward) == (wound != warden_projectile_hurt), "a blow of a warden");
            {
                auto voice = sound, spine = source, prick = hit;
                voice.key.root = spine.key.root = prick.key.root = 22;
                require(mob_melee_group(voice, spine, prick) && mob_contact::spikes(spine) && !mob_contact::spikes(source),
                        "the spikes of a guardian");
                voice.key.root = spine.key.root = prick.key.root = 23;
                require(!mob_melee_group(voice, spine, prick), "a blow in a foreign turn");
            }
            source.c = mob_contact::beam;
            require(!mob_melee_group(sound, source, hit), "a beam is magic");
            hit.kind = animal_magic_hurt;
            require(mob_melee_group(sound, source, hit) && !mob_melee_group(sound, source, hit, &ward), "a guardian's beam");
            source.c = mob_contact::blow;
            require(!mob_melee_group(sound, source, hit), "a blow is not magic");
            const auto species = cue::ground_species(victim);
            for (auto cause = cue::Environment::drown; cause <= cue::Environment::named;
                 cause = static_cast<cue::Environment>(static_cast<int>(cause) + 1))
                require(cue::valid_source(animal_environment_hurt, victim | taken | cue::environment_flags(cause)) ==
                        (cause == cue::Environment::starve ? species == GroundSpecies::vex :
                         cause == cue::Environment::dry_out ? species == GroundSpecies::axolotl || species == GroundSpecies::dolphin :
                         true), "what surrounds a creature");
            for (const auto next : {animal_magic_hurt, animal_arrow_burn, animal_lava_hurt, player_arrow_source, piercing_arrow_source,
                     skeleton_arrow_source, trident_damage_source, drowned_trident_source, snowball_mob_source, fireball_source,
                     wind_source, llama_spit_hit, skull_source, bullet_source, fang_strike, player_splash_source, witch_splash_source,
                     dragon_cloud_source, firework_damage_source, creeper_blast_source, wither_blast_source, crystal_blast_source,
                     cart_blast_source, pufferfish_mob_source, mob_melee_source})
                require(cue::valid_source(next, victim | taken), "a cause reaches every creature");
        }
    }
    // A blow that a shell or armor takes whole.
    for (const auto species : {GroundSpecies::armadillo, GroundSpecies::wolf, GroundSpecies::allay}) {
        const auto kind = strike::equipment_hit(species);
        AnimalStrike hit{{13}, {}, false, 8, 8, strike::hit | strike::fresh | strike::ground_flags(species, false), {.5, 0., .5}};
        TraceRecord event{{3, Phase::commands, 1, 1}, kind, {}, 13, hit.health_bits(), hit.result_bits()};
        const TraceRecord feet{{3, Phase::commands, 1, 2}, animal_strike_sound, {},
                               double_bits(.5), double_bits(0.), double_bits(.5)};
        require(ground_strike_data(event, feet) == hit, "a hit without damage");
        hit.after = 7;
        event.b = hit.health_bits();
        event.c = hit.result_bits() & ~(strike::hit | strike::fresh);
        require(!ground_strike_data(event, feet), "damage without a hit");
        const auto life = encode_ground_health(species, 8);
        if (species != GroundSpecies::allay)
            require(read_hostile_fall_health(encode_ground_fall(species, 8, false), life) == 8.f &&
                    !read_hostile_fall_health(encode_ground_fall(species, 8, false), encode_ground_health(species, 7)),
                    "a fall without damage");
    }
}

CIRCUIT_TEST("structure appearances distinguish direct builders, automation and silverfish smoke") {
    static_assert(static_cast<unsigned>(TraceKind::silverfish_smoke) == 171);
    static_assert(static_cast<unsigned>(TraceKind::iron_golem_built) == 172);
    std::array<TraceRecord, 4> group{{
        {{2, Phase::commands, 18, 41}, TraceKind::entity_spawned, {}, 23, 0, 37},
        {{2, Phase::commands, 18, 42}, TraceKind::entity_spawn_position, {}},
        {{2, Phase::commands, 18, 43}, TraceKind::entity_spawn_velocity, {}},
        {{2, Phase::commands, 18, 44}, TraceKind::iron_golem_built, {}, 23, 33, 77},
    }};
    require(structure_appearance(group), "player put the head on a valid body");
    for (const auto axis : {Direction::east, Direction::south}) {
        std::array<TraceRecord, 13> full{};
        for (int i = 0; i < 9; ++i) {
            const auto pos = BlockPos{}.relative(axis, 1 - i / 3).relative(Direction::up, 2 - i % 3);
            full[i] = {{2, Phase::commands, 18, static_cast<std::uint32_t>(32 + i)}, TraceKind::level_event,
                       pos, 2001, 0, 2};
        }
        for (int i = 0; i < 4; ++i) full[i + 9] = group[i];
        require(golem_assembly(full) && !golem_assembly(std::span{full}.first(12)), "all nine positions then builder");
        for (int k = 0; k < 9; ++k) {
            auto bad = full;
            if (k == 0) ++bad[0].pos.x;
            if (k == 1) ++bad[1].key.seq;
            if (k == 2) ++bad[2].key.root;
            if (k == 3) bad[3].dimension = DimensionId::the_nether;
            if (k == 4) bad[4].c = 0;
            if (k == 5) bad[5].b = UINT64_MAX;
            if (k == 6) bad[6].a = 1500;
            if (k == 7) bad[7].kind = TraceKind::block_changed;
            if (k == 8) bad[8].key.phase = Phase::block_ticks;
            require(!golem_assembly(bad), "only the complete ordered pattern has four air corners");
        }
    }
    for (auto& event : group) event.key.phase = Phase::block_ticks;
    require(!structure_appearance(group), "an automatic update has no builder");
    auto& cue = group[3];
    cue.b = cue.c = 0;
    require(structure_appearance(group), "automatic build");
    cue.kind = TraceKind::silverfish_smoke;
    require(!structure_appearance(group), "wrong species");
    group[0].c = 36;
    require(structure_appearance(group), "released from an infested block");
    for (int k = 0; k < 7; ++k) {
        auto bad = group;
        if (k == 0) ++bad[3].a;
        if (k == 1) ++bad[3].c;
        if (k == 2) ++bad[3].b;
        if (k == 3) ++bad[2].key.seq;
        if (k == 4) ++bad[1].pos.y;
        if (k == 5) bad[2].dimension = DimensionId::the_nether;
        if (k == 6) bad[0].kind = TraceKind::entity_loaded;
        require(!structure_appearance(bad), "no cross-pairing");
    }
    const TraceRecord smoke{{2, Phase::entities, 23, 18}, TraceKind::silverfish_smoke, {}, 23, 1};
    TraceRecord remove{{2, Phase::entities, 23, 19}, TraceKind::entity_removed, {}, 23, 1};
    require(silverfish_retired(smoke, remove), "hide before retirement");
    remove.b = 6;
    require(!silverfish_retired(smoke, remove), "unload is not hiding");
    remove.b = 1;
    ++remove.a;
    require(!silverfish_retired(smoke, remove), "no replacement actor");
}


CIRCUIT_TEST("enderman teleport records are consecutive in one dimension and cannot lose an endpoint") {
    const Vec3 start{2.5, 12, -3.5}, final{-11.38, 10.25, -2.125};
    const TraceRecord a{{12, Phase::entities, 9, 17}, TraceKind::enderman_teleport, block_of(start),
                        18, 1, contact_position::encode(1, start), DimensionId::the_end};
    const TraceRecord b{{12, Phase::entities, 9, 18}, TraceKind::enderman_teleport, block_of(final),
                        18, 1, contact_position::encode(2, final), DimensionId::the_end};
    require(enderman::teleport(a, b) && !enderman::teleport(b, a), "same source and ordered endpoints");
    auto bad = b;
    bad.b = 0;
    require(!enderman::teleport(a, bad), "silent bit mismatch");
    bad = b;
    bad.dimension = DimensionId::overworld;
    require(!enderman::teleport(a, bad), "cross-level pair");
    bad = b;
    ++bad.key.seq;
    require(!enderman::teleport(a, bad), "missing record");
    bad = b;
    bad.c |= 1U << 8;
    require(!enderman::teleport(a, bad), "noncanonical endpoint");
}

CIRCUIT_TEST("directional sources separate live owners, player keys and missing attribution") {
    using enum TraceKind;
    for (auto kind : {fireball_source, player_fireball_source, fireball_blast_source,
                      player_fireball_blast_source, dragon_cloud_source, player_dragon_cloud_source}) {
        TraceRecord e{{1, Phase::entities, 42, 0}, kind, {}, 5, 0, 42};
        require(fireball_event::valid(e) && animal_arrow_event::valid_source(kind, 0), "registered source");
        e.b = 2;
        require(fireball_event::valid(e) == fireball_event::player(kind), "the low half belongs to a player");
        e.a = e.b = 0;
        require(fireball_event::valid(e) != fireball_event::player(kind), "absent mob or player");
        e.a = e.c;
        require(fireball_event::valid(e) == fireball_event::player(kind), "not its own shooter");
        e.a = 5;
        e.key.root++;
        require(!fireball_event::valid(e), "another root");
        e.key.root--;
        e.key.phase = Phase::commands;
        require(!fireball_event::valid(e), "not a command");
    }
    require(!fireball_event::source(player_arrow_source), "legacy arrow");
}

CIRCUIT_TEST("large fireball detonation has one matching explosion before the impulse list") {
    using enum TraceKind;
    const TraceRecord source{{9, Phase::entities, 80, 1}, fireball_detonation, {7, 8, 9}, 80, 1, 0};
    const TraceRecord blast{{9, Phase::entities, 80, 2}, explosion, source.pos};
    require(fireball_event::detonation(source, blast), "power one without terrain damage");
    auto invalid = source;
    invalid.b = 9;
    require(!fireball_event::detonation(invalid, blast), "unsafe power");
    invalid = source;
    invalid.c = 2;
    require(!fireball_event::detonation(invalid, blast), "invalid flag");
    auto second = blast;
    ++second.key.seq;
    require(!fireball_event::detonation(source, second), "interleaved effect");
    second = blast;
    ++second.pos.x;
    require(!fireball_event::detonation(source, second), "different center");
}

CIRCUIT_TEST("wind charges keep direct source and pressure separate") {
    const TraceRecord source{{42, Phase::entities, 29, 3}, TraceKind::wind_source, {}, 8, 0, 29};
    require(wind_event::valid(source) && !fireball_event::valid(source), "live shooter");
    auto hit = source;
    hit.a = 0;
    require(wind_event::valid(hit), "absent shooter");
    hit.kind = TraceKind::player_wind_source;
    require(!wind_event::valid(hit), "empty player");
    hit.b = 47;
    require(wind_event::valid(hit), "real player key");
    hit.key.root = 18;
    require(!wind_event::valid(hit), "wrong shot");
    const TraceRecord cue{{42, Phase::entities, 29, 4}, TraceKind::wind_burst, {}, 29, 1, 0};
    TraceRecord explosion{{42, Phase::entities, 29, 5}, TraceKind::explosion, {}};
    require(wind_event::burst(cue, explosion) && !fireball_event::detonation(cue, explosion), "breeze burst");
    ++explosion.key.seq;
    require(!wind_event::burst(cue, explosion), "out of order");
}

CIRCUIT_TEST("witch and husk falls remain distinct even at the same health") {
    const auto old = encode_hostile_health(20.f);
    for (const bool silent : {false, true}) {
        const auto husk = encode_variant_fall(10.f, false, false) | (silent ? hostile_undead_silent : 0);
        const auto witch = encode_ground_fall(GroundSpecies::witch, 10.f, silent);
        require(variant_fall(husk) && !variant_fall(witch) &&
                ground_fall_species(husk) == GroundSpecies{} && ground_fall_species(witch) == GroundSpecies::witch &&
                read_hostile_fall_health(husk, old) == 10.f && read_hostile_fall_health(witch, old) == 10.f,
                "separate identity and voice flags");
        for (const auto record : {husk, witch})
            for (unsigned bit = 34; bit <= 40; ++bit)
                require(!read_hostile_fall_health(record ^ (1ULL << bit), old), "one-bit fall tag corruption");
    }
}

} // namespace
