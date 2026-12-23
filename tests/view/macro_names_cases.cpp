// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/macro_names.hpp"
#include "../support/check.hpp"
#include <string_view>

namespace {
using circuit::server::function_macro::valid_character;
using circuit::test::require;

CIRCUIT_TEST("function macro names use JDK 21 letters and digits per UTF-16 code unit") {
    for (const auto c : std::u16string_view(u"Az_7éµßא中آ٩৪๓힣ї１"))
        require(valid_character(c), "letter, decimal digit or underscore");
    for (const auto c : std::u16string_view(u" .:!×+²Ⅹ€★＿\\\u0301\u00ad\U00010400\U0001d7da"))
        require(!valid_character(c), "punctuation, combining mark, other number or a surrogate");
    unsigned accepted{};
    for (unsigned i = 0; i <= 0xffff; ++i)
        accepted += valid_character(static_cast<char16_t>(i));
    require(accepted == 49336, "complete BMP membership");
}
} // namespace
