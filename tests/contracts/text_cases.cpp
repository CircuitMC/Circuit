// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/text.hpp>

namespace {
using circuit::contracts::utf16_length;
using circuit::test::require;
using namespace std::literals::string_view_literals;

CIRCUIT_TEST("standard UTF-8 counts exact UTF-16 units without truncating supplementary characters") {
    static_assert(utf16_length("", 0) == 0 && !utf16_length("x", 0));
    require(utf16_length("a\0b"sv, 3) == 3 && utf16_length("é茶💧", 4) == 4, "embedded null, BMP and pair");
    require(!utf16_length("💧", 1) && !utf16_length("茶💧", 2) && utf16_length("💧", 2) == 2,
            "over budget by one unit");
    constexpr auto edges = "\x7f\xc2\x80\xdf\xbf\xe0\xa0\x80\xed\x9f\xbf\xee\x80\x80\xef\xbf\xbf"
                           "\xf0\x90\x80\x80\xf4\x8f\xbf\xbf"sv;
    require(utf16_length(edges, std::numeric_limits<std::size_t>::max()) == 11 &&
            utf16_length(edges, 11) == 11 && !utf16_length(edges, 10), "all scalar range boundaries");
}

CIRCUIT_TEST("UTF-16 unit counting rejects malformed UTF-8 at every width and every partial boundary") {
    for (auto text : {"\x80", "\xbf", "\xc0\x80", "\xc1\xbf", "\xe0\x9f\xbf", "\xed\xa0\x80", "\xed\xbf\xbf",
                      "\xf0\x8f\xbf\xbf", "\xf4\x90\x80\x80", "\xf5\x80\x80\x80", "\xf8", "\xff",
                      "\xc2!", "\xe1!\x80", "\xe1\x80!", "\xf1!\x80\x80", "\xf1\x80!\x80", "\xf1\x80\x80!"})
        require(!utf16_length(text), "non-scalar, overlong encoding or invalid continuation");
    for (auto text : {"é"sv, "茶"sv, "💧"sv})
        for (std::size_t n = 1; n < text.size(); ++n)
            require(!utf16_length("valid" + std::string(text.substr(0, n))), "incomplete final scalar");
}
} // namespace
