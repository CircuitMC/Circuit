// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/gameplay/animal.hpp>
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
} // namespace
