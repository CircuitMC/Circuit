// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/animal_health.hpp>
#include <circuit/contracts/animal_strike.hpp>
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
    rejects([](auto& x, auto&) { x.c |= strike::blocked; });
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

CIRCUIT_TEST("animal effect profile accepts only marked living hits with no health loss") {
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
    reject([](auto& e) { e.c ^= strike::resisted; });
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

} // namespace
