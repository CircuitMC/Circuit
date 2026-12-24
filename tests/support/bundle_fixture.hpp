// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "check.hpp"
#include "scenario.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <memory>

namespace circuit::test::bundle_fixture {
constexpr PlayerKey owner_key{19, 47};
constexpr Vec3 feet{2.5, 64, 2.5};
constexpr Vec3 hand{2.5, 65.32, 2.5};
constexpr Vec3 velocity{0, .1, .3};
constexpr circuit::entity::Uuid ns{27, 65};

inline ContainerClick click(std::int16_t slot, bool secondary = false, int selected = -1) {
    return {owner_key, {}, slot, static_cast<std::uint8_t>(secondary), 0, false, hand, velocity, selected};
}
inline DropItem drop(int selected, std::uint8_t slot = hotbar_first) {
    return {owner_key, slot, true, hand, velocity, selected};
}

// A small dictionary of exact bundle_contents values observed on both
// releases. Rule and storage tests treat the component bytes as opaque.
struct Bags {
    using Contents = std::vector<ItemStack>;
    const VersionBundle& bundle;
    std::shared_ptr<GameData> data = std::make_shared<GameData>();
    std::vector<std::pair<ComponentPatch, Contents>> known{{{}, {}}};

    explicit Bags(const char* id, std::string_view rules = portal_rules)
        : bundle(**BundleRegistry::select_for_replay(id, rules)) {
        data->bundle_of = [this](const ComponentPatch& patch) -> std::optional<Contents> {
            for (const auto& [encoded, stacks] : known)
                if (encoded == patch) return stacks;
            return {};
        };
        data->with_bundle = [this](const ComponentPatch& patch, std::span<const ItemStack> desired)
                -> std::optional<ComponentPatch> {
            if (!data->bundle_of(patch)) return {};
            for (const auto& [encoded, stacks] : known)
                if (std::ranges::equal(desired, stacks)) return encoded;
            return {};
        };
    }
    ItemStack bag(Contents contents, std::uint16_t item = items::bundle) {
        if (contents.empty()) return {item, 1};
        std::vector<std::byte> bytes;
        const auto put = [&](unsigned n) {
            while (n >= 128) {
                bytes.push_back(static_cast<std::byte>((n & 127) | 128));
                n >>= 7;
            }
            bytes.push_back(static_cast<std::byte>(n));
        };
        put(contents.size());
        for (const auto& stack : contents) {
            put(stack.count);
            if (stack.item == items::stone) put(1);
            else if (stack.item == items::dirt) put(28);
            else if (stack.item == items::egg) put(bundle.protocol == 769 ? 960 : 986);
            else if (stack.item == items::bundle) put(bundle.protocol == 769 ? 963 : 991);
            else require(false, "unmapped bundle fixture");
            put(stack.components.added().size());
            put(0);
            for (const auto& field : stack.components.added()) {
                put(field.type);
                bytes.insert(bytes.end(), field.value.begin(), field.value.end());
            }
        }
        const std::uint16_t type = bundle.protocol == 769 ? 40 : 41;
        const auto patch = ComponentPatch::make(bundle.protocol, {{type, std::move(bytes)}}, {}, {});
        known.emplace_back(patch, std::move(contents));
        return {item, 1, 0, patch};
    }
};
} // namespace circuit::test::bundle_fixture
