// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/gameplay/animal.hpp>
#include <circuit/gameplay/physics.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <string_view>

namespace {
using circuit::gameplay::animal::Timers;
using circuit::gameplay::animal::TimerError;
using circuit::gameplay::animal::tick;
using circuit::test::require;

// Official servers, a forced column in a flat world with seed 41. Series
// contain the summon snapshot, three single steps, the restart snapshot
// and three more steps. Between samples 3 and 4 the column was unloaded,
// the world was flushed and the server was restarted. Omitted tails are
// zero. Tags c0 through c9 are in summon order.
using Series = std::array<std::int32_t, 8>;
constexpr auto low = std::numeric_limits<std::int32_t>::min();
constexpr auto high = std::numeric_limits<std::int32_t>::max();
constexpr Series negative_love{-7, -7, -7, -7, -7, -7, -7, -7};
constexpr Series five_ticks{5, 4, 3, 2, 2, 1, 0, 0};
constexpr Series wrapped{low, high, high - 1, high - 2, high - 2, high - 3, high - 4, high - 5};
constexpr Series from_high{high, high - 1, high - 2, high - 3, high - 3, high - 4, high - 5, high - 6};

// Age, InLove, NoAI and the number of minecraft:egg items agreed across
// versions. EggLayTime includes the individual random resets from each run.
struct EggTimes {
    std::size_t laying_sample; // zero if this chicken laid no egg
    Series java_1_21_4;
    Series java_1_21_8;
};
struct Subject {
    std::string_view species;
    bool no_ai;
    Series age;
    Series in_love;
    std::optional<EggTimes> eggs{};
};
using Subjects = std::array<Subject, 10>;

void replay(const Subjects& subjects, const Series& egg_items) {
    for (std::string_view version : {"1.21.4", "1.21.8"}) {
        const auto snapshot = [&](std::size_t sample) {
            std::array<Timers, 10> timers{};
            for (std::size_t i = 0; i < timers.size(); ++i) {
                const auto& tag = subjects[i];
                timers[i] = {tag.age[sample], tag.in_love[sample], {}, tag.no_ai};
                require(tag.eggs.has_value() == (tag.species == "chicken"), "only chickens have EggLayTime");
                if (tag.eggs) {
                    const auto& times = version == "1.21.4" ? tag.eggs->java_1_21_4 : tag.eggs->java_1_21_8;
                    timers[i].egg_lay_time = times[sample];
                }
            }
            return timers;
        };
        auto animals = snapshot(0);
        std::int32_t items = 0;
        unsigned transitions = 0;
        for (std::size_t sample = 1; sample < egg_items.size(); ++sample) {
            const auto expected = snapshot(sample);
            if (sample == 4) {
                require(animals == expected && items == egg_items[sample], "restart preserves timers and egg count");
                animals = expected; // Continue from the observed state after reopening.
                continue;
            }
            for (std::size_t i = 0; i < animals.size(); ++i) {
                const auto& tag = subjects[i];
                const auto label = std::format("{} sample {} {} c{} NoAI={}",
                                               version, sample, tag.species, i, tag.no_ai);
                const bool laying = tag.eggs && tag.eggs->laying_sample == sample;
                auto result = tick(animals[i]);
                if (laying) {
                    require(!result && result.error() == TimerError::egg_delay_required, label + " requests a delay");
                    result = tick(animals[i], expected[i].egg_lay_time);
                }
                require(result && result->timers == expected[i] && result->laid_egg == laying, label);
                animals[i] = result->timers;
                items += result->laid_egg;
                ++transitions;
            }
            require(items == egg_items[sample], "observed number of minecraft:egg items");
        }
        require(transitions == 60, "ten animals and six active steps");
    }
}

CIRCUIT_TEST("animal timers for chickens, cows and sheep across a restart") {
    constexpr Subjects animals{{
        {"chicken", false, {}, {4, 3, 2, 1, 1},
         EggTimes{2, {2, 1, 7108, 7107, 7107, 7106, 7105, 7104},
                     {2, 1, 11752, 11751, 11751, 11750, 11749, 11748}}},
        {"chicken", true, {}, {4, 3, 2, 1, 1},
         EggTimes{2, {2, 1, 10087, 10086, 10086, 10085, 10084, 10083},
                     {2, 1, 9739, 9738, 9738, 9737, 9736, 9735}}},
        {"chicken", false, {-2, -1}, {4},
         EggTimes{3, {2, 2, 1, 9029, 9029, 9028, 9027, 9026},
                     {2, 2, 1, 9798, 9798, 9797, 9796, 9795}}},
        {"chicken", true, {-2, -1}, {4},
         EggTimes{3, {2, 2, 1, 11287, 11287, 11286, 11285, 11284},
                     {2, 2, 1, 8845, 8845, 8844, 8843, 8842}}},
        {"cow", false, {2, 1}, {4}},
        {"cow", true, {2, 1}, {4}},
        {"sheep", false, {-2, -1}, {4}},
        {"sheep", true, {-2, -1}, {4}},
        {"cow", false, {}, {4, 3, 2, 1, 1}},
        {"cow", true, {}, {4, 3, 2, 1, 1}},
    }};
    replay(animals, {0, 0, 2, 4, 4, 4, 4, 4});
}

CIRCUIT_TEST("animal timers at maturity and the end of cooldown, with and without AI") {
    constexpr Subjects animals{{
        {"chicken", false, {}, negative_love,
         EggTimes{1, {0, 11467, 11466, 11465, 11465, 11464, 11463, 11462},
                     {0, 7603, 7602, 7601, 7601, 7600, 7599, 7598}}},
        {"chicken", true, {}, negative_love,
         EggTimes{1, {-1, 10731, 10730, 10729, 10729, 10728, 10727, 10726},
                     {-1, 6651, 6650, 6649, 6649, 6648, 6647, 6646}}},
        {"chicken", false, {}, five_ticks,
         EggTimes{1, {0, 8934, 8933, 8932, 8932, 8931, 8930, 8929},
                     {0, 6093, 6092, 6091, 6091, 6090, 6089, 6088}}},
        {"chicken", true, {}, five_ticks,
         EggTimes{1, {-20, 11076, 11075, 11074, 11074, 11073, 11072, 11071},
                     {-20, 11130, 11129, 11128, 11128, 11127, 11126, 11125}}},
        {"chicken", false, {-1}, {5},
         EggTimes{1, {1, 10974, 10973, 10972, 10972, 10971, 10970, 10969},
                     {1, 9032, 9031, 9030, 9030, 9029, 9028, 9027}}},
        {"chicken", true, {-1}, five_ticks,
         EggTimes{1, {1, 6595, 6594, 6593, 6593, 6592, 6591, 6590},
                     {1, 7419, 7418, 7417, 7417, 7416, 7415, 7414}}},
        {"chicken", false, {1}, {5},
         EggTimes{1, {1, 6421, 6420, 6419, 6419, 6418, 6417, 6416},
                     {1, 9917, 9916, 9915, 9915, 9914, 9913, 9912}}},
        {"chicken", true, {1}, five_ticks,
         EggTimes{1, {1, 10911, 10910, 10909, 10909, 10908, 10907, 10906},
                     {1, 9356, 9355, 9354, 9354, 9353, 9352, 9351}}},
        {"chicken", false, {-2, -1}, {},
         EggTimes{2, {0, 0, 10682, 10681, 10681, 10680, 10679, 10678},
                     {0, 0, 11624, 11623, 11623, 11622, 11621, 11620}}},
        {"chicken", true, {-2, -1}, {},
         EggTimes{2, {-1, -1, 6249, 6248, 6248, 6247, 6246, 6245},
                     {-1, -1, 8907, 8906, 8906, 8905, 8904, 8903}}},
    }};
    replay(animals, {0, 8, 10, 10, 10, 10, 10, 10});
}

CIRCUIT_TEST("animal timers with signed limits and negative love values") {
    constexpr Subjects animals{{
        {"chicken", false, {}, {low, low, low, low, low, low, low, low},
         EggTimes{0, wrapped, wrapped}},
        {"chicken", true, {}, from_high,
         EggTimes{1, {low + 1, 9164, 9163, 9162, 9162, 9161, 9160, 9159},
                     {low + 1, 11843, 11842, 11841, 11841, 11840, 11839, 11838}}},
        {"chicken", false, {}, {},
         EggTimes{1, {0, 11029, 11028, 11027, 11027, 11026, 11025, 11024},
                     {0, 9644, 9643, 9642, 9642, 9641, 9640, 9639}}},
        {"chicken", true, {}, {1},
         EggTimes{0, from_high, from_high}},
        {"chicken", false, {-1}, {-7},
         EggTimes{1, {0, 8699, 8698, 8697, 8697, 8696, 8695, 8694},
                     {0, 11999, 11998, 11997, 11997, 11996, 11995, 11994}}},
        {"chicken", true, {-1}, negative_love,
         EggTimes{1, {0, 7468, 7467, 7466, 7466, 7465, 7464, 7463},
                     {0, 9888, 9887, 9886, 9886, 9885, 9884, 9883}}},
        {"chicken", false, {1}, {-7},
         EggTimes{1, {1, 6635, 6634, 6633, 6633, 6632, 6631, 6630},
                     {1, 10928, 10927, 10926, 10926, 10925, 10924, 10923}}},
        {"chicken", true, {1}, negative_love,
         EggTimes{1, {1, 6054, 6053, 6052, 6052, 6051, 6050, 6049},
                     {1, 7984, 7983, 7982, 7982, 7981, 7980, 7979}}},
        {"chicken", false, {low, low + 1, low + 2, low + 3, low + 3, low + 4, low + 5, low + 6}, {-7},
         EggTimes{0, {1, 1, 1, 1, 1, 1, 1, 1}, {1, 1, 1, 1, 1, 1, 1, 1}}},
        {"chicken", true, from_high, {-7},
         EggTimes{1, {1, 6201, 6200, 6199, 6199, 6198, 6197, 6196},
                     {1, 10907, 10906, 10905, 10905, 10904, 10903, 10902}}},
    }};
    replay(animals, {0, 7, 7, 7, 7, 7, 7, 7});
}

CIRCUIT_TEST("animal timers for hens on cooldown and cows and sheep reaching zero age") {
    constexpr Subjects animals{{
        {"chicken", false, {}, {},
         EggTimes{0, wrapped, wrapped}},
        {"chicken", true, {}, {},
         EggTimes{0, wrapped, wrapped}},
        {"chicken", false, {2, 1}, {-7},
         EggTimes{1, {1, 9679, 9678, 9677, 9677, 9676, 9675, 9674},
                     {1, 6571, 6570, 6569, 6569, 6568, 6567, 6566}}},
        {"chicken", true, {2, 1}, {-7},
         EggTimes{1, {1, 6942, 6941, 6940, 6940, 6939, 6938, 6937},
                     {1, 9168, 9167, 9166, 9166, 9165, 9164, 9163}}},
        {"cow", false, {-1}, {5}},
        {"cow", true, {-1}, five_ticks},
        {"cow", false, {1}, {5}},
        {"cow", true, {1}, five_ticks},
        {"sheep", true, {-1}, five_ticks},
        {"sheep", true, {1}, five_ticks},
    }};
    replay(animals, {0, 2, 2, 2, 2, 2, 2, 2});
}

CIRCUIT_TEST("animal timers request one interval on maturity and preserve it until the next tick") {
    const Timers chick{-1, 5, 1, true};
    const auto due = tick(chick);
    require(!due && due.error() == TimerError::egg_delay_required, "maturation can require a new interval");
    const auto laid = tick(chick, 6595);
    require(laid && laid->laid_egg && laid->timers == Timers{0, 4, 6595, true}, "NoAI preserves love on maturity");
    const auto next = tick(laid->timers);
    require(next && !next->laid_egg && next->timers == Timers{0, 3, 6594, true}, "saved delay resumes without a draw");
}

CIRCUIT_TEST("animal timers reject invalid or unsolicited fresh intervals") {
    const auto rejected = [](Timers before, std::int32_t delay, TimerError error) {
        const auto result = tick(before, delay);
        require(!result && result.error() == error, "invalid interval is explicit");
    };
    rejected({0, 0, 1}, 0, TimerError::invalid_egg_delay);
    rejected({0, 0, 1}, low, TimerError::invalid_egg_delay);
    rejected({0, 0}, 7108, TimerError::unexpected_egg_delay);
    rejected({0, 0, 2}, 7108, TimerError::unexpected_egg_delay);
    rejected({-2, 0, 1}, 7108, TimerError::unexpected_egg_delay);
    rejected({0, 0, low}, 7108, TimerError::unexpected_egg_delay);
}
namespace animal = circuit::gameplay::animal;
using circuit::contracts::AnimalSpecies;
using circuit::contracts::BundleRegistry;
using circuit::contracts::SpawnAnimal;

CIRCUIT_TEST("stationary animal bounds match the two sets of official selector probes") {
    namespace physics = circuit::gameplay::physics;
    // A unit selection cube on the positive X or Y side. The probe starts
    // at the given decimal offset, then at its single-precision value.
    struct Probe {
        AnimalSpecies species;
        double half_width, height;
        std::string_view x_hits;
    };
    constexpr std::array probes{
        Probe{AnimalSpecies::cow, 0.45, 1.4, "100100"},
        Probe{AnimalSpecies::sheep, 0.45, 1.3, "100100"},
        Probe{AnimalSpecies::chicken, 0.2, 0.7, "110100"},
    };
    double x = 4130.5;
    for (const auto& probe : probes) {
        for (int age : {0, -20000}) {
            const auto size = animal::dimensions(probe.species, age);
            require(size.has_value(), "known species");
            const auto box = physics::box_at({x, 66, 0.5}, size->width, size->height);
            for (bool horizontal : {true, false}) {
                const auto d = (horizontal ? probe.half_width : probe.height) * (age < 0 ? 0.5 : 1.0);
                const double f = static_cast<float>(d);
                const auto hits = horizontal ? probe.x_hits : std::string_view{"100100"};
                std::size_t i = 0;
                for (double offset : {d - 1e-5, d, d + 1e-5, f - 1e-8, f, f + 1e-8}) {
                    const auto a = horizontal ? x + offset : x;
                    const auto b = horizontal ? 66.0 : 66.0 + offset;
                    require(box.intersects({a, b, 0.5, a + 1, b + 1, 1.5}) == (hits[i++] == '1'), "selector result");
                }
            }
            x += 2;
        }
    }
    require(!animal::dimensions(static_cast<AnimalSpecies>(255), 0), "unknown species has no bounds");
}

CIRCUIT_TEST("stationary animal state validates type, identity, world and saved stream before use") {
    const auto shape = (**BundleRegistry::select_for_simulation("java-1.21.8")).world;
    const SpawnAnimal hen{AnimalSpecies::chicken, {0, 64, 0}, -1, 5, 1};
    const auto start = [&](SpawnAnimal input) { return animal::initialize(input, {7}, shape); };
    auto state = start(hen);
    require(state && animal::valid(*state) && state->timers == Timers{-1, 5, 1, true}, "stationary hen");
    require(!animal::initialize(hen, {}, shape) && !animal::initialize(hen, {UINT64_MAX}, shape), "identity outside allocation");
    for (auto species : {AnimalSpecies::cow, AnimalSpecies::sheep, AnimalSpecies{}}) {
        auto input = hen;
        input.species = species;
        require(!start(input), "no egg countdown for this type");
        input.egg_lay_time.reset();
        require(start(input).has_value() == (species != AnimalSpecies{}), "known non-layer only");
    }
    auto input = hen;
    input.egg_lay_time.reset();
    require(!start(input), "no implicit chicken countdown");
    using Position = circuit::contracts::Vec3;
    for (auto pos : {Position{0, -64.01, 0}, Position{0, 320, 0}, Position{0, 0, 30000000},
                     Position{std::numeric_limits<double>::infinity(), 1, 0},
                     Position{1, std::numeric_limits<double>::quiet_NaN(), 1}}) {
        input = hen;
        input.position = pos;
        require(!start(input), "outside the world");
    }
    for (auto invalid : {animal::Snapshot{AnimalSpecies::chicken, {-1, 5, 1, false}, 0},
                         animal::Snapshot{AnimalSpecies::chicken, {0, 0, {}, true}, 0},
                         animal::Snapshot{AnimalSpecies::cow, {0, 0, 42, true}, 0},
                         animal::Snapshot{AnimalSpecies::sheep, {0, 0, {}, true}, 1ULL << 48}}) {
        require(!animal::valid(invalid) && !animal::advance(invalid), "malformed state cannot advance");
    }
}

CIRCUIT_TEST("animal advances never consume an interval on passive ticks and commit a rejected draw only once") {
    for (auto species : {AnimalSpecies::cow, AnimalSpecies::sheep}) {
        const animal::Snapshot original{species, {-1, 7, {}, true}, 123};
        const auto result = animal::advance(original);
        require(result && !result->laid_egg && result->after == animal::Snapshot{species, {0, 6, {}, true}, 123},
                "mature without drawing");
    }
    const animal::Snapshot chick{AnimalSpecies::chicken, {-2, 0, 1, true}, 0x817bb27b1744ULL};
    const auto first = animal::advance(chick);
    require(first && !first->laid_egg && first->after.random_state == chick.random_state &&
            first->after.timers == Timers{-1, 0, 1, true}, "baby countdown does not run");
    const auto saved = first->after;
    const auto laid = animal::advance(saved);
    // The first candidate was 2^31-1, outside the last complete group of 6000.
    require(laid && laid->laid_egg && laid->after.random_state == 0xfffa2113199eULL &&
            laid->after.timers == Timers{0, 0, 11273, true}, "maturity and rejection sampling");
    require(first->after == saved && animal::advance(first->after) == laid, "repeat from the saved state");
    const auto next = animal::advance(laid->after);
    require(next && !next->laid_egg && next->after.random_state == laid->after.random_state &&
            next->after.timers == Timers{0, 0, 11272, true}, "no draw while counting down");
    const auto wrap = animal::advance({AnimalSpecies::chicken, {0, 0, low, true}, 0});
    require(wrap && !wrap->laid_egg && wrap->after.random_state == 0 &&
            wrap->after.timers == Timers{0, 0, high, true}, "minimum signed timer wraps before the due test");
}

CIRCUIT_TEST("stationary chicken renewal streams preserve state and satisfy both official distribution checks") {
    // 128 stable identities per version and 1,024 forced renewals per
    // identity, as in the official measurement. Sequence equality checks
    // Circuit's persistence contract independently of the frequency test.
    std::uint64_t id = 0;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto shape = (**BundleRegistry::select_for_simulation(version)).world;
        std::array<int, 6> bins{};
        bool lower = false, upper = false;
        for (int i = 0; i < 128; ++i) {
            const SpawnAnimal spawn{AnimalSpecies::chicken, {4096.5 + 2 * (i % 16), 66, 0.5 + 2 * (i / 16)}, 0, 0, 1};
            auto state = animal::initialize(spawn, {++id}, shape);
            auto reference = id ^ 25214903917ULL;
            require(state && state->random_state == reference, "id seeds the initial stream");
            for (int round = 0; round < 1024; ++round) {
                state->timers.egg_lay_time = 1;
                const auto result = animal::advance(*state);
                std::uint64_t raw;
                do {
                    reference = (reference * 25214903917ULL + 11) % (1ULL << 48);
                    raw = reference >> 17;
                } while (raw >= ((1ULL << 31) / 6000) * 6000);
                const auto interval = static_cast<std::int32_t>(6000 + raw % 6000);
                require(result && result->laid_egg && result->after.random_state == reference &&
                        result->after.timers == Timers{0, 0, interval, true}, "interval and saved state");
                state = result->after;
                lower |= interval == 6000;
                upper |= interval == 11999;
                ++bins[static_cast<std::size_t>((interval - 6000) / 1000)];
            }
        }
        double statistic = 0;
        constexpr auto expected = 131072.0 / 6;
        for (auto frequency : bins) statistic += (frequency - expected) * (frequency - expected) / expected;
        require(lower && upper && statistic < 25, "both endpoints and six equal-width bins");
    }
}

} // namespace
