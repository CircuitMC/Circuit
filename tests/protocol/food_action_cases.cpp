// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/components.hpp>
#include <limits>

namespace circuit::test {
namespace {
using namespace protocol;
using nbt::Tag;
using nbt::TagType;

ComponentContext names() {
    ComponentContext context;
    context.name_of = [](std::string_view registry, std::uint32_t id) -> std::optional<std::string_view> {
        if (registry != "mob_effect") return {};
        if (id == 0) return "minecraft:speed";
        if (id == 18) return "minecraft:poison";
        return {};
    };
    context.id_of = [](std::string_view registry, std::string_view name) -> std::optional<std::uint32_t> {
        if (registry != "mob_effect") return {};
        if (name == "minecraft:speed") return 0;
        if (name == "minecraft:poison") return 18;
        return {};
    };
    return context;
}

Writer header(int version, int count) {
    Writer w;
    w.f32(1.6f).varint(1).varint(version == 769 ? 602 : 615).boolean(true).varint(count);
    return w;
}

CIRCUIT_TEST("ordered consumption effects preserve probabilities, level flags, removal lists and inline sounds") {
    for (int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto type = codec.type_id("consumable").value();
        const auto ctx = names();
        auto out = header(version, 6);
        out.varint(0).varint(1).varint(0).varint(255).varint(-1).boolean(true).boolean(false).boolean(true).boolean(false)
           .f32(0.5f);
        out.varint(1).varint(2).varint(18);
        out.varint(1).varint(3).varint(18).varint(18);
        out.varint(2);
        out.varint(3).f32(3.f);
        out.varint(4).varint(0).string("x:sip").boolean(true).f32(-2.f);
        const auto bytes = out.take();
        const auto fields = codec.to_save(type, bytes, ctx).value();
        const auto& list = fields.find("on_consume_effects")->items();
        require(list.size() == 6 && list.front().find("probability")->real() == 0.5, "one ordered group");
        const auto& effect = list.front().find("effects")->items().front();
        require(effect.find("amplifier")->integer() == -1 && effect.find("duration")->integer() == -1 &&
                effect.find("show_icon")->integer() == 1 && !effect.find("show_particles")->integer(), "byte flags");
        require(list[1].find("effects")->text() == "minecraft:poison" && list[2].find("effects")->items().size() == 2,
                "single and repeated removal targets");
        require(list[3].keys().size() == 1 && list[4].find("diameter")->real() == 3 &&
                list[5].find("sound")->find("range")->real() == -2, "clear, teleport, play sound");
        require(codec.from_save(type, fields, ctx) == bytes, "exact wire round trip");
        auto special = header(version, 3);
        special.varint(0).varint(0).f32(1.f).varint(1).varint(1)
               .varint(4).varint(0).string("x:wide").boolean(true).f32(std::numeric_limits<float>::infinity());
        const auto kept = codec.to_save(type, special.bytes(), ctx).value();
        const auto& actions = kept.find("on_consume_effects")->items();
        require(actions[0].find("effects")->element() == TagType::end &&
                actions[1].find("effects")->element() == TagType::end &&
                codec.from_save(type, kept, ctx) == special.bytes(), "empty lists and a stored infinite event range");
        require(!codec.to_save(type, bytes, {}) && !codec.from_save(type, fields, {}), "effect names require context");
        for (std::size_t n = 0; n < bytes.size(); ++n)
            require(!codec.to_save(type, std::span(bytes).first(n), ctx), "truncated action");
    }
}

CIRCUIT_TEST("consumption bounds both hidden effect depth and total entries before projection") {
    for (int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto type = codec.type_id("consumable").value();
        const auto ctx = names();
        auto chain = [&](int count) {
            auto out = header(version, 1);
            out.varint(0).varint(1).varint(0);
            for (int i = 0; i < count; ++i)
                out.varint(0).varint(i + 1).boolean(false).boolean(true).boolean(true).boolean(i + 1 < count);
            return out.f32(1.f).take();
        };
        const auto longest = chain(16);
        const auto fields = codec.to_save(type, longest, ctx).value();
        require(codec.from_save(type, fields, ctx) == longest, "a chain repeats details without ids");
        require(!codec.to_save(type, chain(17), ctx) && !codec.canonical_value(type, chain(128), ctx),
                "save and wire recursion limits");
        auto out = header(version, 2);
        for (int n : {1024, 1}) {
            out.varint(1).varint(n + 1);
            for (int i = 0; i < n; ++i) out.varint(0);
        }
        require(!codec.to_save(type, out.bytes(), ctx), "one shared group budget");
        for (float probability : {-0.1f, 1.1f, std::numeric_limits<float>::quiet_NaN()})
            require(!codec.to_save(type, header(version, 1).varint(0).varint(0).f32(probability).bytes(), ctx),
                    "invalid chance");
        auto tag = Tag::compound();
        auto actions = Tag::list(TagType::compound);
        auto clear = Tag::compound();
        clear.set("type", Tag::string("minecraft:clear_all_effects"));
        clear.set("extra", Tag::int_(1));
        actions.push(clear);
        tag.set("on_consume_effects", actions);
        require(!codec.from_save(type, tag, ctx), "unknown saved fields must not disappear");
    }
}
} // namespace
} // namespace circuit::test
