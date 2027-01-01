// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/arrow_effects.hpp"
#include "../../src/server/item_argument.hpp"
#include <circuit/gameplay/items.hpp>

namespace {
using namespace circuit;
using namespace protocol;
using circuit::test::require;

ComponentContext registry() {
    ComponentContext ctx{};
    ctx.synced = [](std::string_view registry) -> std::optional<std::uint32_t> {
        if (registry == "enchantment") return 32;
        return {};
    };
    ctx.id_of = [](std::string_view reg, std::string_view name) -> std::optional<std::uint32_t> {
        if (reg == "enchantment" && name == "minecraft:power") return 25;
        return {};
    };
    ctx.name_of = [](std::string_view reg, std::uint32_t id) -> std::optional<std::string_view> {
        if (reg == "enchantment" && id == 25) return "minecraft:power";
        return {};
    };
    return ctx;
}

std::string encoded(int protocol, std::string_view text) {
    const auto& codec = *ComponentCodec::for_protocol(protocol);
    const auto& tables = *ContentTables::for_protocol(protocol);
    auto context = registry();
    context.items = tables.item_count();
    const auto item = server::item_argument(text, tables, codec, context);
    require(item && item->consumed == text.size(), text);
    const auto& stack = item->stack;
    Writer w;
    w.varint(stack.count).varint(tables.item_id(gameplay::items::info(stack.item)->name).value());
    const auto parts = gameplay::items::split_damage(stack).value();
    codec.write(w, parts.damage, parts.rest);
    std::string result;
    for (auto x : w.bytes()) {
        const auto n = std::to_integer<unsigned>(x);
        result += "0123456789abcdef"[n >> 4];
        result += "0123456789abcdef"[n & 15];
    }
    return result;
}

CIRCUIT_TEST("command item arguments reproduce the two releases' bow components and respect the active registry") {
    for (int protocol : {769, 772}) {
        const bool modern = protocol == 772;
        const auto& tables = *ContentTables::for_protocol(protocol);
        const auto& codec = *ComponentCodec::for_protocol(protocol);
        const auto power = modern ? "01da0601000a011905" : "01c00601000a01190501";
        require(encoded(protocol, "bow[enchantments={power:5}]") == power &&
                encoded(protocol, R"(minecraft:bow[minecraft:enchantments={"minecraft:power":5}])") == power,
                "shorthand and qualified enchantments");
        const auto legacy = "bow[enchantments={levels:{power:5},show_in_tooltip:false}]";
        if (!modern) require(encoded(protocol, legacy) == "01c00601000a01190500", "769 tooltip flag");
        else require(!server::item_argument(legacy, tables, codec, registry()), "772 rejects legacy levels");
        require(!server::item_argument("bow[enchantments={power:1}]", tables, codec, {}), "no registry");
        require(encoded(protocol, "bow[damage=120]") == (modern ? "01da0601000378" : "01c00601000378") &&
                encoded(protocol, "bow[unbreakable={}]") == (modern ? "01da06010004" : "01c00601000401"),
                "separate durability and version-specific marker");
        require(encoded(protocol, "bow[damage=0,enchantments={}]") == encoded(protocol, "bow"), "default values");
    }
}

CIRCUIT_TEST("command item arguments preserve custom values and produce shootable special arrows") {
    for (int protocol : {769, 772}) {
        const bool modern = protocol == 772;
        const auto& tables = *ContentTables::for_protocol(protocol);
        const auto& codec = *ComponentCodec::for_protocol(protocol);
        require(encoded(protocol, R"(minecraft:arrow[custom_data={tag:"A B",foo:1b}])") ==
                (modern ? "01db060100000a010003666f6f01080003746167000341204200" :
                          "01c1060100000a010003666f6f01080003746167000341204200"), "custom data sorted by key");
        require(encoded(protocol, "arrow[intangible_projectile={}]") ==
                (modern ? "01db060100130a00" : "01c1060100140a00"), "unrecoverable ammunition");
        require(encoded(protocol, "arrow[intangible_projectile={x:1}]") == encoded(protocol, "arrow[intangible_projectile={}]") &&
                encoded(protocol, "bow[intangible_projectile={}]") == encoded(protocol, "bow[intangible_projectile={x:1}]") &&
                encoded(protocol, "bow[!intangible_projectile]") == encoded(protocol, "bow"),
                "empty marker on arrows and other items, absent by default");
        require(encoded(protocol, "bow[intangible_projectile={test:[I;1,2]}]") ==
                encoded(protocol, "bow[intangible_projectile={}]") &&
                encoded(protocol, "crossbow[charged_projectiles=[{id:stone,components:{intangible_projectile:{test:[I;1,2]}}}]]") ==
                encoded(protocol, "crossbow[charged_projectiles=[{id:stone,components:{intangible_projectile:{}}}]]"),
                "array-valued extras in a marker are also ignored");
        const auto regular = server::item_argument("arrow[potion_contents=swiftness]", tables, codec, {});
        require(regular && encoded(protocol, "arrow[potion_contents=swiftness]") ==
                    (modern ? "01db0601002a010d000000" : "01c106010029010d000000"), "ordinary arrow keeps its item id");
        const auto active = server::arrow_effects(codec, regular->stack);
        require(active && active->effects.size() == 1 && active->effects.front().second.duration == (modern ? 3600 : 450),
                "ordinary arrow preset uses the release's duration");
        const auto speed = encoded(protocol, R"(tipped_arrow[potion_contents={potion:"minecraft:swiftness"}])");
        require(speed == encoded(protocol, "tipped_arrow[potion_contents=swiftness]") &&
                speed == (modern ? "01d90901002a010d000000" : "01bc09010029010d000000"), "short and long potion IDs");
        const std::string effect = R"(tipped_arrow[potion_contents={custom_effects:[{id:"minecraft:speed",duration:96,amplifier:1,show_particles:false}]}])";
        require(encoded(protocol, effect) == (modern ? "01d90901002a0000010001600000000000" :
                                                       "01bc090100290000010001600000000000"), "custom effect flags");
        const auto item = server::item_argument(effect + " 12", tables, codec, {});
        require(item && item->consumed == effect.size(), "quantity remains separate");
        const auto resolved = server::arrow_effects(codec, item->stack);
        require(resolved && resolved->effects.size() == 1 &&
                resolved->effects[0].second.duration == (modern ? 12 : 96), "real effect projection");
        require(!server::item_components(item->stack, tables, *ComponentCodec::for_protocol(modern ? 769 : 772), {}),
                "copying between different protocols is not allowed");
    }
}

CIRCUIT_TEST("item commands keep canonical component order and the last custom data value") {
    for (int protocol : {769, 772}) {
        constexpr auto plain = "arrow[custom_data={x:2}]";
        require(encoded(protocol, "arrow[custom_data={x:1,x:2}]") == encoded(protocol, plain),
                "the last supplied custom value wins");
        require(encoded(protocol, "arrow[custom_data={inside:[{x:1,x:2}]}]") ==
                encoded(protocol, "arrow[custom_data={inside:[{x:2}]}]"), "nested compounds");
        require(encoded(protocol, R"(tipped_arrow[potion_contents=swiftness,custom_data={key:"A B"}])") ==
                encoded(protocol, R"(tipped_arrow[custom_data={key:"A B"},potion_contents=swiftness])"),
                "the stack contract canonicalizes component order");
        const auto& tables = *ContentTables::for_protocol(protocol);
        const auto& codec = *ComponentCodec::for_protocol(protocol);
        std::string many = "bow[custom_data={x:0";
        for (int i = 0; i < 1024; ++i) many += ",x:1";
        require(server::item_argument(many + "}]", tables, codec, registry()).has_value(), "the last of many values stays");
    }
}

CIRCUIT_TEST("command item arguments reject malformed nested input before producing a stack") {
    for (int protocol : {769, 772}) {
        const auto& tables = *ContentTables::for_protocol(protocol);
        const auto& codec = *ComponentCodec::for_protocol(protocol);
        const auto reject = [&](std::string_view input) {
            require(!server::item_argument(input, tables, codec, registry()), input);
        };
        // The answers of both servers are in tests/fixtures/commands/talk_odd_items-*.
        for (auto input : {"other:bow", "bow!", "bow[x={}]", "bow[damage=1]tail",
                           "arrow[damage=-1]", "bow[damage=2147483648L]", "bow[damage=-1]", "bow[damage=0,minecraft:damage=2]",
                           "bow[enchantments={unknown:2}]", "bow[enchantments={power:0}]", "bow[enchantments={power:256}]",
                           R"(bow[enchantments={power:1,"minecraft:power":2}])",
                           "bow[custom_data={x:1},custom_data={x:2}]",
                           "bow[custom_data={x:'unterminated}]", R"(arrow[custom_data={x:"a\y"}])",
                           "bow[custom_data=[]]", "arrow[intangible_projectile=1]",
                           "bow[intangible_projectile=[]]", "arrow[intangible_projectile='true']",
                           "arrow[potion_contents=missing]", "tipped_arrow[potion_contents=missing]",
                           "tipped_arrow[potion_contents={custom_effects:[{id:bad,duration:2}]}]"})
            reject(input);
        for (auto input : {"bow[unbreakable={extra:1}]", "bow[enchantments={power:1,power:2}]", "bow[custom_data={x:1},]",
                           "spectral_arrow[potion_contents=swiftness]", "tipped_arrow[potion_contents={bad:5}]",
                           "tipped_arrow[potion_contents={custom_effects:[{id:speed,duration:1,hidden:1b}]}]"})
            require(server::item_argument(input, tables, codec, registry()).has_value(), input);
        // Only the older parser reads a byte out of range as a word, and
        // only the newer one takes lists of several types.
        require(server::item_argument("arrow[custom_data={x:555b}]", tables, codec, registry()).has_value() == (protocol == 769) &&
                server::item_argument("arrow[custom_data={x:[1,2b]}]", tables, codec, registry()).has_value() == (protocol == 772), "the parsers of both");
        reject("bow[custom_data={x:'" + std::string(32767, 'z') + "'}]");
        const auto accept = [&](const std::string& input) {
            require(server::item_argument(input, tables, codec, registry()).has_value(), input);
        };
        accept("bow[custom_data={x:" + std::string(18, '[') + "1" + std::string(18, ']') + "}]");
        std::string list = "bow[custom_data={x:[0";
        for (int i = 0; i != 1024; ++i) list += ",0";
        accept(list + "]}]");
    }
}
} // namespace
