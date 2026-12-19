// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/equippable.hpp>

namespace {
using namespace circuit::contracts;
using circuit::test::require;
using Bytes = std::vector<std::byte>;

Bytes raw(std::initializer_list<unsigned> values) {
    Bytes bytes;
    for (auto value : values) bytes.push_back(static_cast<std::byte>(value));
    return bytes;
}

void suffix(Bytes& bytes, int version) {
    if (version == 772) bytes.insert(bytes.end(), {std::byte{}, std::byte{}, std::byte{0x92}, std::byte{10}});
}

CIRCUIT_TEST("equippable views survive patch replay and distinguish removal from absence and invalid overrides") {
    require(!equippable({}) && !has_equippable({}) && !removes_equippable({}), "no override");
    for (const int version : {769, 772}) {
        // Gold equip sound on a stone item. The two component fixture rows
        // in tests/fixtures/components differ in damage_on_hurt.
        auto body = raw({4, 72, 0, 0, 0, 1, 1, version == 769 ? 1u : 0u});
        suffix(body, version);
        const auto patch = ComponentPatch::make(version, {{28, body}}, {}, {});
        Bytes encoded;
        write_patch(encoded, patch);
        std::span<const std::byte> input = encoded;
        const auto recovered = read_patch(input).value();
        require(recovered == patch && input.empty() && has_equippable(recovered) && !removes_equippable(recovered),
                "patch content and presence");
        const auto parsed = equippable(recovered).value();
        require(parsed.slot == EquipSlot::head && parsed.swappable && parsed.dispensable &&
                parsed.damage_on_hurt == (version == 769) && parsed.equip_sound.id == 71 &&
                parsed.equip_sound.bytes.data() == recovered.added()[0].value.data() + 1 &&
                parsed.equip_sound.bytes.size() == 1 && parsed.allowed_entities.allows(0) == true, "decoded fields");
        require(parsed.shearing_sound.id == (version == 769 ? -1 : 1297), "version tail");
        const auto removed = ComponentPatch::make(version, {}, {28}, {});
        require(!equippable(removed) && !has_equippable(removed) && removes_equippable(removed), "removed");
        const auto invalid = ComponentPatch::make(version, {{28, {}}}, {}, {});
        require(!equippable(invalid) && has_equippable(invalid) && !removes_equippable(invalid), "invalid override");
        const auto both = ComponentPatch::make(version, {{28, body}}, {28}, {});
        require(!equippable(both) && has_equippable(both) && removes_equippable(both), "conflicting override");
    }
}

CIRCUIT_TEST("equippable preserves inline sound bytes and optional resources and checks the complete holder set") {
    for (const int version : {769, 772}) {
        const unsigned pig = version == 769 ? 94 : 95;
        const unsigned player = version == 769 ? 147 : 149;
        auto body = raw({5, 0, 3, 'x', ':', 'y', 1, 0x41, 0x20, 0, 0,
                         1, 3, 'a', ':', 'b', 1, 3, 'c', ':', 'd',
                         1, 3, pig, player, 1, 0, 0, 1});
        suffix(body, version);
        const auto parsed = equippable_value(version, body).value();
        const auto& sound = parsed.equip_sound;
        require(parsed.slot == EquipSlot::offhand && sound.id == -1 && sound.name == "x:y" && sound.range == 10.f &&
                std::ranges::equal(sound.bytes, std::span{body}.subspan(1, 10)), "inline holder");
        require(parsed.asset_id == "a:b" && parsed.camera_overlay == "c:d" && !parsed.swappable &&
                !parsed.dispensable && parsed.damage_on_hurt, "resource fields and flags");
        require(parsed.allowed_entities.allows(pig) == true && parsed.allowed_entities.allows(player) == true &&
                parsed.allowed_entities.allows(1) == false && parsed.allowed_entities.allows(-1) == false, "literal entity set");
        require(parsed.allowed_entities.allows_player(version) == true &&
                parsed.allowed_entities.allows_player(version == 769 ? 772 : 769) == false &&
                !parsed.allowed_entities.allows_player(999), "versioned player id");
        for (std::size_t size = 0; size < body.size(); ++size)
            require(!equippable_value(version, std::span{body}.first(size)), "truncation");
        auto signed_range = body;
        signed_range[7] = std::byte{0xc1};
        require(equippable_value(version, signed_range).value().equip_sound.range == -10.f,
                "finite signed ranges round trip");
        signed_range[7] = std::byte{0xff};
        require(equippable_value(version, signed_range).value().equip_sound.range < 0, "large finite negative range");
        for (auto high : {std::byte{0x80}, std::byte{0xc0}}) {
            signed_range[8] = high;
            require(!equippable_value(version, signed_range), "infinite and NaN ranges rejected");
        }
        for (const int index : {0, 1, 2, 3, 6, 11, 16, 21, 22, 23, 24, 26, 27, 28}) {
            auto bad = body;
            bad[index] = std::byte{255};
            require(!equippable_value(version, bad), "invalid field");
        }
        body.push_back(std::byte{});
        require(!equippable_value(version, body), "trailing bytes");
        auto tagged = raw({6, 71, 0, 0, 1, 0, 3, 'a', ':', 'b', 1, 1, 1});
        suffix(tagged, version);
        const auto set = equippable_value(version, tagged).value().allowed_entities;
        require(set.tag == "a:b" && !set.allows_player(version).has_value(), "tag requires a registry");
        auto empty = raw({0, 71, 0, 0, 1, 1, 1, 1, 1});
        suffix(empty, version);
        require(equippable_value(version, empty).value().allowed_entities.allows(player) == false, "empty whitelist");
        empty.front() = std::byte{7};
        require(equippable_value(version, empty).has_value() == (version == 772), "only 772 has saddle");
    }
}
} // namespace
