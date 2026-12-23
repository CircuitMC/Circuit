// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/components.hpp>

namespace circuit::test {
namespace {
using namespace protocol;
using nbt::Tag;

CIRCUIT_TEST("tropical fish component ids retain the two noncontiguous pattern bytes across commands and saves") {
    const auto& early = *ComponentCodec::for_protocol(769);
    const auto& later = *ComponentCodec::for_protocol(772);
    for (const auto name : {"salmon/size", "tropical_fish/pattern", "tropical_fish/base_color",
                            "tropical_fish/pattern_color"})
        require(!early.type_id(name), "legacy fish use bucket data");
    require(later.type_id("salmon/size") == 77 && later.type_id("tropical_fish/pattern") == 79 &&
            later.type_id("tropical_fish/base_color") == 80 && later.type_id("tropical_fish/pattern_color") == 81,
            "observed 1.21.8 component ids");
    // Each row comes from the corresponding 1.21.8 item replacement.
    const auto check = [&](std::uint16_t type, std::string name, std::int32_t number) {
        const auto bytes = Writer{}.varint(number).take();
        const auto saved = Tag::string(std::move(name));
        require(later.from_save(type, saved, {}) == bytes && later.to_save(type, bytes, {}) == saved &&
                later.canonical_value(type, bytes, {}) == bytes, "exact variant wire value");
        auto bad = bytes;
        bad.push_back(std::byte{0});
        require(!later.to_save(type, bad, {}) && !later.canonical_value(type, bad, {}), "trailing appearance data");
    };
    check(77, "small", 0);
    check(77, "medium", 1);
    check(77, "large", 2);
    check(79, "kob", 0);
    check(79, "sunstreak", 256);
    check(79, "snooper", 512);
    check(79, "dasher", 768);
    check(79, "brinely", 1024);
    check(79, "spotty", 1280);
    check(79, "flopper", 1);
    check(79, "stripey", 257);
    check(79, "glitter", 513);
    check(79, "blockfish", 769);
    check(79, "betty", 1025);
    check(79, "clayfish", 1281);
    check(80, "red", 14);
    check(81, "lime", 5);
    for (auto n : {-1, 2, 11, 255, 258, 5130, 1536, 65536}) {
        const auto bad = Writer{}.varint(n).take();
        require(!later.canonical_value(79, bad, {}) && !later.to_save(79, bad, {}), "reject unassigned pattern");
    }
    require(!later.from_save(77, Tag::string("huge"), {}) && !later.from_save(79, Tag::int_(1), {}) &&
            !later.from_save(80, Tag::string("scarlet"), {}) && !later.from_save(81, Tag::string(""), {}),
            "unknown names and numeric replacements fail");
}
} // namespace
} // namespace circuit::test
