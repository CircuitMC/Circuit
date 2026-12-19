// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/components.hpp>

namespace {
using namespace circuit::protocol;
using circuit::test::require;

CIRCUIT_TEST("both consumable animation tables include the bundle action immediately after brush") {
    for (int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto type = codec.type_id("consumable").value();
        // An official 1.21.4 slot for stone[consumable={animation:bundle}]
        // ends in 16 3fcccccd 0a da04 01 00, with component type 0x16.
        for (int animation : {9, 10, 11}) {
            const auto raw = Writer{}.f32(1.6f).varint(animation).varint(version == 769 ? 602 : 615)
                                     .boolean(true).varint(0).take();
            const auto actual = codec.canonical_value(type, raw, {});
            require(animation == 11 ? !actual : actual == raw, "only assigned animation values");
        }
    }
}
} // namespace
