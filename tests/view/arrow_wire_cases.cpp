// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <circuit/gameplay/item_ids.hpp>
#include <bit>
#include <stdexcept>

namespace circuit::test {
namespace {

CIRCUIT_TEST("arrow ammunition resolves entity IDs in the selected protocol") {
    using namespace gameplay::items;
    for (int version : {769, 772}) {
        const server::Wire wire(version, {});
        require(wire.arrow_type(0) == 6 && wire.arrow_type(arrow) == 6 && wire.arrow_type(tipped_arrow) == 6,
                "plain, implicit and tipped arrows share an entity type");
        require(wire.arrow_type(spectral_arrow) == (version == 769 ? 116 : 118), "spectral type");
        bool refused = false;
        try { (void)wire.arrow_type(bow); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "unknown ammunition cannot become an ordinary arrow");
    }
}

CIRCUIT_TEST("arrow metadata preserves absent fields, zero values and signed color VarInts") {
    using Data = server::Wire::ArrowData;
    // Two-player captures, including a witness reconnecting at the wall.
    for (int version : {769, 772}) {
        const server::Wire wire(version, {});
        const auto check = [&](int id, Data data, std::string_view body) {
            auto bytes = wire.arrow_metadata(id, data);
            std::string check;
            constexpr std::string_view digits = "0123456789abcdef";
            for (const auto b : bytes) {
                check.push_back(digits[std::to_integer<int>(b) >> 4]);
                check.push_back(digits[std::to_integer<int>(b) & 15]);
            }
            require(check.starts_with(version == 769 ? "5d" : "5c") && check.substr(2) == body, "full metadata bytes");
        };
        check(3, Data{.critical = true}, "03080001ff");
        check(3, Data{.critical = false, .in_ground = true}, "030800000a0801ff");
        check(3, Data{.in_ground = true}, "030a0801ff");
        const auto speed = std::bit_cast<std::int32_t>(0xff33ebffu);
        check(6, Data{.critical = true, .color = speed}, "060800010b01ffd7cff90fff");
        check(6, Data{.in_ground = true, .color = speed}, "060a08010b01ffd7cff90fff");
        check(8, Data{.critical = true, .color = 0x123456}, "080800010b01d6e848ff");
        check(8, Data{.flags = 1}, "08000001ff");
        check(130, Data{.flags = 0, .in_ground = false, .color = -1}, "82010000000a08000b01ffffffff0fff");
        check(8, Data{.color = 0}, "080b0100ff");
    }
}

} // namespace
} // namespace circuit::test
