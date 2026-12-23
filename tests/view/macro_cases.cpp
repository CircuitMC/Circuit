// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/function_macro.hpp"
#include "../../src/server/item_argument.hpp"
#include "../support/check.hpp"
#include <array>
#include <limits>

namespace {
using namespace circuit;
using test::require;
using namespace server::function_macro;
using protocol::nbt::Tag;

CIRCUIT_TEST("macro substitutions preserve signed numbers, compact SNBT, raw strings and repeated names") {
    const auto render = [](Tag value, bool modern = false) {
        Budget budget;
        auto arguments = Tag::compound();
        arguments.set("item", std::move(value));
        Bindings bound(budget, modern);
        require(bound.bind(arguments), "one argument");
        return bound.expand(*compile("$return $(item)"));
    };
    require(*render(Tag::byte(-7)) == "return -7" && *render(Tag::short_(17)) == "return 17" &&
            *render(Tag::long_(INT64_MAX)) == "return 9223372036854775807" &&
            *render(Tag::boolean(true)) == "return 1", "integer arguments have no suffix");
    require(*render(Tag::float_(0.1f)) == "return .100000001490116" &&
            *render(Tag::float_(1.2345678f)) == "return 1.234567761421204" &&
            *render(Tag::float_(2e13f)) == "return 19999999655936" &&
            *render(Tag::float_(1e20f)) == "return 100000002004087730000" &&
            *render(Tag::double_(1.2345678901234567)) == "return 1.234567890123457" &&
            *render(Tag::double_(1.2345678901234565)) == "return 1.234567890123456" &&
            *render(Tag::double_(1.2345678901234555)) == "return 1.234567890123456" &&
            *render(Tag::double_(1.25e-6)) == "return .00000125" && *render(Tag::double_(-0.125)) == "return -.125" &&
            *render(Tag::double_(-1e-20)) == "return -0" && *render(Tag::double_(-0.0)) == "return 0",
            "15-place decimal formatting follows the promoted value");
    require(!render(Tag::double_(std::numeric_limits<double>::infinity())) &&
            !render(Tag::float_(std::numeric_limits<float>::quiet_NaN())), "reject nonfinite values");
    for (const auto modern : {false, true}) {
        const auto record = server::storage_literal(R"({z:1,d:-1.2e-5f,"a b":2,aa:[3b,4b]})", modern);
        require(record && *render(*record, modern) == R"(return {"a b":2,aa:[3b,4b],d:-1.2E-5f,z:1})",
                "compound arguments use compact sorted SNBT");
        require(*render(Tag::byte_array({-1, 2}), modern) == "return [B;-1B,2B]" &&
                *render(Tag::long_array({1, 3}), modern) == "return [L;1L,3L]", "array type markers");
    }
    const auto mixed = server::storage_literal(R"([1,"x"])", true);
    require(mixed && *render(*mixed, true) == R"(return [1,"x"])", "unwrap modern list carriers");
    Budget budget;
    auto params = Tag::compound();
    params.set("n", Tag::string("$(m)"));
    params.set("m", Tag::string("yes"));
    Bindings bound(budget, true);
    require(bound.bind(params) && *bound.expand(*compile("$$$(n)/$(m)/$$/$(n)")) == "$$(m)/yes/$$/$(m)",
            "a raw replacement is never scanned again");
}

CIRCUIT_TEST("macro parameters, substitutions and expansion work are bounded before admission") {
    for (const auto text : {"return $(n)", "$return 7", "$return $(a b)", "$return $(a.b)",
                           "$return $(a-b)", "$return $(a", "$return $(é) $(b", "$return $(\xf0\x90\x90\x80)",
                           "$return $(e\xcc\x81)", "$return $(\xff)", "$return $(a)\nreturn 1"})
        require(!compile(text), "reject a malformed placeholder or invalid source");
    require(compile("$return $(1)$(_abc9)$(é)$(中)").has_value(), "letters, digits and underscores");
    auto data = Tag::compound();
    data.set("n", Tag::int_(3));
    data.set("line", Tag::string("a\nreturn 8"));
    data.set("empty", Tag::string(std::string("x\0y", 3)));
    data.set("long", Tag::string(std::string(8193, 'x')));
    Budget budget;
    Bindings bound(budget, false);
    require(bound.bind(data), "bind one compound");
    auto error = bound.expand(*compile("$return $()"));
    require(!error && error.error().kind == Error::missing && error.error().name.empty(),
            "an empty parameter is diagnosed during argument binding");
    error = bound.expand(*compile("$return $(missing)"));
    require(!error && error.error().kind == Error::missing && error.error().name == "missing", "named missing argument");
    require(!bound.expand(*compile("$return $(line)")) && !bound.expand(*compile("$return $(empty)")),
            "no inserted line or NUL can create another command");
    require(bound.expand(*compile("$$(long)$(long)$(long)$(long)"))->size() == 32772,
            "the input line limit does not truncate an expanded command");
    error = bound.expand(*compile("$$(long)$(long)$(long)$(long)$(long)$(long)$(long)$(long)"));
    require(!error && error.error().kind == Error::limit, "expanded line limit is checked before concatenation");
    budget.bytes = 1;
    require(bound.expand(*compile("$$(n)")).has_value() && !bound.expand(*compile("$$(n)")),
            "repeat substitutions count toward the shared byte budget");
    budget.bytes = 128;
    budget.slots = 1;
    require(!bound.expand(*compile("$$(n)$(n)")), "substitution budget");
    budget.bindings = 3;
    Bindings sibling(budget, true);
    require(!sibling.bind(data), "sibling bindings share the same budget");
}
} // namespace
