// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../../src/server/item_argument.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/server/components.hpp>

namespace circuit::test::nested_fixture {

inline constexpr entity::Uuid space{62, 66};
inline constexpr BlockPos origin{0, 0, 0};

// Build the test stacks using the real registries and component reader.
struct Items {
    const VersionBundle& bundle;
    const protocol::ComponentCodec& codec;
    const protocol::ContentTables& tables;
    protocol::ComponentContext context;

    explicit Items(const char* id)
        : bundle(**BundleRegistry::select_for_replay(id, portal_rules)),
          codec(*protocol::ComponentCodec::for_protocol(bundle.protocol)),
          tables(*protocol::ContentTables::for_protocol(bundle.protocol)), context(server::component_context(bundle)) {}

    ItemStack parse(const std::string& text) const {
        const auto item = server::item_argument(text, tables, codec, {});
        require(item && text.size() == item->consumed, text);
        return item->stack;
    }

    ItemStack attach(std::string_view name, std::string_view key, const protocol::Bytes& value) const {
        auto stack = parse(std::string(name));
        protocol::Writer writer;
        writer.varint(1).varint(0).varint(codec.type_id(key).value()).raw(value);
        protocol::Reader reader(writer.bytes());
        const auto patch = codec.read(reader, context);
        require(patch && !reader.remaining(), patch ? key : patch.error());
        stack.components = patch->rest;
        return stack;
    }

    ItemStack inside(std::string_view name, std::string_view key, std::vector<ItemStack> slots) const {
        protocol::Writer writer;
        if (key != "use_remainder") writer.varint(static_cast<std::int32_t>(slots.size()));
        for (const auto& item : slots) {
            writer.varint(item.count);
            if (item.empty()) continue;
            writer.varint(tables.item_id(items::info(item.item)->name).value());
            const auto parts = items::split_damage(item).value();
            codec.write(writer, parts.damage, parts.rest);
        }
        return attach(name, key, writer.bytes());
    }

    ItemStack charged() const {
        std::vector<ItemStack> shots(257, parse("arrow"));
        shots[0].count = 99;
        shots[1] = parse("tipped_arrow[potion_contents=harming,intangible_projectile={}]");
        shots[2] = parse("stone");
        shots[2].count = 9;
        shots[3] = parse("firework_rocket");
        shots[4] = parse("firework_rocket[fireworks={flight_duration:255,explosions:[{shape:burst,colors:[I;1,-1],"
                         "fade_colors:[5,6],has_trail:true}]},intangible_projectile={}]");
        shots[4].count = 2;
        shots[5] = parse("firework_rocket[!fireworks]");
        shots.back() = parse("spectral_arrow[intangible_projectile={}]");
        return inside("crossbow", "charged_projectiles", std::move(shots));
    }

    ItemStack box() const {
        std::vector<ItemStack> slots(27);
        slots[2] = parse("diamond_pickaxe[damage=17]");
        slots[9] = inside("bundle", "bundle_contents",
            {parse("suspicious_stew[suspicious_stew_effects=[{id:night_vision,duration:100}]]"),
             parse("splash_potion[potion_contents=swiftness]")});
        slots[26] = inside("crossbow", "charged_projectiles", {parse("arrow"), parse("spectral_arrow")});
        return inside("blue_shulker_box", "container", std::move(slots));
    }
};

} // namespace circuit::test::nested_fixture
