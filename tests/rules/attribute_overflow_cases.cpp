// SPDX-License-Identifier: AGPL-3.0-only
// Modifiers that are finite one by one and no number together. Both official
// servers give the minimum then (probe commands/overflow).
#include "../support/check.hpp"
#include <circuit/contracts/saved_attributes.hpp>
#include <circuit/gameplay/attributes.hpp>
#include <algorithm>
#include <cmath>

namespace {
using namespace circuit::gameplay;
using circuit::test::require;
using attributes::Attribute;
using attributes::Operation;

CIRCUIT_TEST("attributes stay numbers when their modifiers overflow and cancel") {
    constexpr double most = 1.7e308;
    for (std::size_t i = 0; i < attributes::count; ++i) {
        const auto a = static_cast<Attribute>(i);
        const auto value = [&](double first, double second, Operation operation, double rest) {
            return attributes::value({a, {{"t:a", first, operation}, {"t:b", second, operation},
                                          {"t:c", rest, Operation::add_multiplied_total}}});
        };
        const auto low = value(-most, -most, Operation::add_value, 0), high = value(most, most, Operation::add_value, 0);
        require(std::isfinite(low) && std::isfinite(high) && low < high, "the ends of the range");
        require(value(most, most, Operation::add_value, -1) == low, "sums that cancel");
        // Each multiple is of the base. Where that stays finite, nothing is
        // lost and the last modifier takes all of it away.
        const auto base = attributes::base(a);
        const auto cancels = std::isfinite(base + base * most + base * most) ? std::clamp(0., low, high) : low;
        require(value(most, most, Operation::add_multiplied_base, -1) == cancels, "multiples that cancel");
    }
}

CIRCUIT_TEST("saved attributes stay numbers when their modifiers overflow and cancel") {
    namespace contracts = circuit::contracts;
    using contracts::AttributeOperation;
    constexpr double most = 1.7e308;
    for (std::size_t i = 0; i < attributes::count; ++i) {
        const auto key = attributes::key(static_cast<Attribute>(i));
        const auto range = contracts::attribute_range(key);
        for (const auto operation : {AttributeOperation::add_value, AttributeOperation::add_multiplied_base}) {
            auto list = contracts::SavedAttributes::make({{key, .5, {{"t:a", most, operation}, {"t:b", most, operation},
                                                                     {"t:c", -1, AttributeOperation::add_multiplied_total}}}});
            require(list.has_value(), "each amount is a number");
            // Half of each amount stays a number, and all of it is taken away.
            const auto left = operation == AttributeOperation::add_value ? range.minimum : std::clamp(0., range.minimum, range.maximum);
            require(list->value(key, .5) == left, "the value of the official servers");
        }
        const auto worn = std::vector<contracts::AttributeModifier>{{"t:a", most, AttributeOperation::add_value},
            {"t:b", most, AttributeOperation::add_value}, {"t:c", -1, AttributeOperation::add_multiplied_total}};
        require(contracts::SavedAttributes{}.value(key, .5, worn) == range.minimum, "the same without a saved one");
    }
}
} // namespace
